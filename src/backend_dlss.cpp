#include "backend_dlss.h"
#include "backend_taa.h"
#include "generated/exposure_copy_cs.h"
#include <shlobj.h>
#include <sstream>
#include <winver.h>

namespace gtav_up {

static std::wstring resolve_ngx_data_dir(const std::filesystem::path& fallback_dir) {
    PWSTR local_app_data = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local_app_data)) && local_app_data) {
        std::filesystem::path p = std::filesystem::path(local_app_data) / L"MajesticUpscaler" / L"ngx";
        CoTaskMemFree(local_app_data);
        std::error_code ec;
        std::filesystem::create_directories(p, ec);
        if (!ec) return p.wstring();
    } else if (local_app_data) {
        CoTaskMemFree(local_app_data);
    }

    wchar_t tmp_buf[MAX_PATH + 1] = {};
    DWORD tlen = GetTempPathW(MAX_PATH, tmp_buf);
    if (tlen > 0 && tlen < MAX_PATH) {
        std::filesystem::path p = std::filesystem::path(tmp_buf) / L"MajesticUpscaler" / L"ngx";
        std::error_code ec;
        std::filesystem::create_directories(p, ec);
        if (!ec) return p.wstring();
    }
    return fallback_dir.wstring();
}

static std::string query_module_version(const wchar_t* module_name) {
    HMODULE mod = GetModuleHandleW(module_name);
    if (!mod) return {};
    wchar_t path[1024] = {};
    DWORD plen = GetModuleFileNameW(mod, path, 1024);
    if (plen == 0 || plen >= 1024) return {};
    DWORD handle = 0;
    DWORD sz = GetFileVersionInfoSizeW(path, &handle);
    if (sz == 0) return {};
    std::vector<uint8_t> buf(sz);
    if (!GetFileVersionInfoW(path, 0, sz, buf.data())) return {};
    VS_FIXEDFILEINFO* ffi = nullptr;
    UINT len = 0;
    if (!VerQueryValueW(buf.data(), L"\\", reinterpret_cast<void**>(&ffi), &len) || !ffi)
        return {};
    std::ostringstream oss;
    oss << HIWORD(ffi->dwFileVersionMS) << "."
        << LOWORD(ffi->dwFileVersionMS) << "."
        << HIWORD(ffi->dwFileVersionLS);
    uint16_t rev = LOWORD(ffi->dwFileVersionLS);
    if (rev != 0) oss << "." << rev;
    return oss.str();
}

static std::wstring read_reg_wstring(HKEY root, const wchar_t* subkey, const wchar_t* value) {
    HKEY hk = nullptr;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ | KEY_WOW64_64KEY, &hk) != ERROR_SUCCESS)
        return {};
    wchar_t buf[1024] = {};
    DWORD sz = sizeof(buf) - sizeof(wchar_t);
    DWORD type = 0;
    LONG r = RegQueryValueExW(hk, value, nullptr, &type, reinterpret_cast<LPBYTE>(buf), &sz);
    RegCloseKey(hk);
    if (r == ERROR_SUCCESS && type == REG_SZ)
        return std::wstring(buf);
    if (r == ERROR_SUCCESS && type == REG_EXPAND_SZ) {
        wchar_t expanded[1024] = {};
        DWORD n = ExpandEnvironmentStringsW(buf, expanded, 1024);
        if (n > 0 && n <= 1024)
            return std::wstring(expanded);
        return std::wstring(buf);
    }
    return {};
}

static HMODULE load_dll_safe(const std::filesystem::path& p, bool system32_only = false) {
    if (system32_only) {
        return LoadLibraryExW(p.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    }
    if (p.is_absolute()) {
        HMODULE m = LoadLibraryExW(p.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (m) return m;
        return LoadLibraryW(p.c_str());
    }
    return LoadLibraryW(p.c_str());
}

void BackendDLSS::unload_ngx_core() {
    pInitProjectID_ = nullptr;
    pInitExt_       = nullptr;
    pShutdown1_     = nullptr;
    pShutdown0_     = nullptr;
    pGetCapParams_  = nullptr;
    pAllocParams_   = nullptr;
    pDestroyParams_ = nullptr;
    pCreateFeat_    = nullptr;
    pReleaseFeat_   = nullptr;
    pEvalFeat_      = nullptr;
    if (ngx_mod_) {
        FreeLibrary(ngx_mod_);
        ngx_mod_ = nullptr;
    }
}

void BackendDLSS::clear_fail_latch() {
    fail_latched_ = false;
    fail_rw_ = fail_rh_ = fail_dw_ = fail_dh_ = 0;
    fail_fmt_ = DXGI_FORMAT_UNKNOWN;
    fail_preset_ = DlssPreset::Default;
    fail_auto_exp_ = true;
}

bool BackendDLSS::load_ngx_core(const std::filesystem::path& addon_dir) {
    if (ngx_mod_) return true;

    std::vector<std::pair<std::filesystem::path, bool>> candidates;
    // 1. Standard NVIDIA driver NGXCore paths in registry
    std::wstring reg_path = read_reg_wstring(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\nvlddmkm\\NGXCore", L"NGXPath");
    if (!reg_path.empty()) candidates.emplace_back(std::filesystem::path(reg_path) / L"_nvngx.dll", false);
    reg_path = read_reg_wstring(HKEY_LOCAL_MACHINE, L"SOFTWARE\\NVIDIA Corporation\\Global\\NGXCore", L"FullPath");
    if (!reg_path.empty()) candidates.emplace_back(std::filesystem::path(reg_path) / L"_nvngx.dll", false);

    // 2. Local overrides next to addon (including DLSS/ subfolder)
    candidates.emplace_back(addon_dir / L"DLSS" / L"_nvngx.dll", false);
    candidates.emplace_back(addon_dir / L"_nvngx.dll", false);
    candidates.emplace_back(addon_dir / L"Upscaler" / L"_nvngx.dll", false);

    // 3. System32 default search
    candidates.emplace_back(L"_nvngx.dll", true);

    for (const auto& [p, sys32] : candidates) {
        HMODULE m = load_dll_safe(p, sys32);
        if (m) {
            ngx_mod_ = m;
            break;
        }
    }

    if (!ngx_mod_) {
        status_ = "NVIDIA NGX core (_nvngx.dll) not found (requires RTX GPU + NVIDIA driver)";
        return false;
    }

    // Verified direct _nvngx.dll export name is NVSDK_NGX_D3D11_Init_ProjectID (NOT ..._with_ProjectID)
    pInitProjectID_ = reinterpret_cast<PFN_NVSDK_NGX_D3D11_Init_ProjectID>(GetProcAddress(ngx_mod_, "NVSDK_NGX_D3D11_Init_ProjectID"));
    pInitExt_       = reinterpret_cast<PFN_NVSDK_NGX_D3D11_Init_Ext>(GetProcAddress(ngx_mod_, "NVSDK_NGX_D3D11_Init_Ext"));
    pShutdown1_     = reinterpret_cast<PFN_NVSDK_NGX_D3D11_Shutdown1>(GetProcAddress(ngx_mod_, "NVSDK_NGX_D3D11_Shutdown1"));
    pShutdown0_     = reinterpret_cast<PFN_NVSDK_NGX_D3D11_Shutdown>(GetProcAddress(ngx_mod_, "NVSDK_NGX_D3D11_Shutdown"));
    pGetCapParams_  = reinterpret_cast<PFN_NVSDK_NGX_D3D11_GetCapabilityParameters>(GetProcAddress(ngx_mod_, "NVSDK_NGX_D3D11_GetCapabilityParameters"));
    pAllocParams_   = reinterpret_cast<PFN_NVSDK_NGX_D3D11_AllocateParameters>(GetProcAddress(ngx_mod_, "NVSDK_NGX_D3D11_AllocateParameters"));
    pDestroyParams_ = reinterpret_cast<PFN_NVSDK_NGX_D3D11_DestroyParameters>(GetProcAddress(ngx_mod_, "NVSDK_NGX_D3D11_DestroyParameters"));
    pCreateFeat_    = reinterpret_cast<PFN_NVSDK_NGX_D3D11_CreateFeature>(GetProcAddress(ngx_mod_, "NVSDK_NGX_D3D11_CreateFeature"));
    pReleaseFeat_   = reinterpret_cast<PFN_NVSDK_NGX_D3D11_ReleaseFeature>(GetProcAddress(ngx_mod_, "NVSDK_NGX_D3D11_ReleaseFeature"));
    pEvalFeat_      = reinterpret_cast<PFN_NVSDK_NGX_D3D11_EvaluateFeature>(GetProcAddress(ngx_mod_, "NVSDK_NGX_D3D11_EvaluateFeature"));

    if ((!pInitProjectID_ && !pInitExt_) || !pGetCapParams_ || !pCreateFeat_ || !pReleaseFeat_ || !pEvalFeat_) {
        unload_ngx_core();
        status_ = "_nvngx.dll missing required D3D11 entry points";
        return false;
    }
    return true;
}

bool BackendDLSS::init(ID3D11Device* dev, const std::filesystem::path& addon_dir) {
    if (init_attempted_) return is_available();
    init_attempted_ = true;
    clear_fail_latch();

    if (!dev) {
        status_ = "Null D3D11 device";
        return false;
    }

    if (!load_ngx_core(addon_dir)) {
        log_warn("dlss: " + status_);
        return false;
    }

    // Build feature search path list for nvngx_dlss.dll
    std::vector<std::wstring> search_dirs;
    search_dirs.push_back((addon_dir / L"DLSS").wstring());
    search_dirs.push_back((addon_dir / L"dlss").wstring());
    search_dirs.push_back(addon_dir.wstring());
    search_dirs.push_back((addon_dir / L"Upscaler").wstring());
    std::vector<const wchar_t*> path_ptrs;
    for (const auto& s : search_dirs) path_ptrs.push_back(s.c_str());

    NVSDK_NGX_FeatureCommonInfo common_info{};
    common_info.PathListInfo.Path   = path_ptrs.data();
    common_info.PathListInfo.Length = static_cast<unsigned int>(path_ptrs.size());

    std::wstring data_path = resolve_ngx_data_dir(addon_dir);
    NVSDK_NGX_Result res = NVSDK_NGX_Result_Fail;
    if (pInitProjectID_) {
        res = pInitProjectID_("a0f57b54-1daf-4934-90ae-c4035c19df04",
                              NVSDK_NGX_ENGINE_TYPE_CUSTOM, "1.0.0",
                              data_path.c_str(), dev, NVSDK_NGX_Version_API, &common_info);
    }
    if (!NVSDK_NGX_SUCCEED(res) && pInitExt_) {
        res = pInitExt_(0x23131313ull, data_path.c_str(), dev, NVSDK_NGX_Version_API, &common_info);
    }

    if (!NVSDK_NGX_SUCCEED(res)) {
        std::ostringstream oss;
        oss << "NGX D3D11 init failed (0x" << std::hex << res << ")";
        status_ = oss.str();
        log_warn("dlss: " + status_);
        unload_ngx_core();
        return false;
    }
    ngx_initialized_ = true;
    dev_ = dev;

    auto fail_ngx = [&]() -> bool {
        if (eval_params_ && eval_params_ != cap_params_ && pDestroyParams_) {
            pDestroyParams_(eval_params_);
        }
        eval_params_ = nullptr;
        if (cap_params_ && pDestroyParams_) {
            pDestroyParams_(cap_params_);
        }
        cap_params_ = nullptr;
        if (ngx_initialized_) {
            if (pShutdown1_) {
                unsigned int ref_count = 0;
                pShutdown1_(dev, &ref_count);
            } else if (pShutdown0_) {
                pShutdown0_();
            }
        }
        ngx_initialized_ = false;
        dev_ = nullptr;
        unload_ngx_core();
        return false;
    };

    res = pGetCapParams_(&cap_params_);
    if (!NVSDK_NGX_SUCCEED(res) || !cap_params_) {
        status_ = "NGX GetCapabilityParameters failed";
        log_warn("dlss: " + status_);
        return fail_ngx();
    }

    int available = 0;
    cap_params_->Get("SuperSampling.Available", &available);
    if (!available) {
        status_ = "DLSS SuperSampling not available on this GPU/driver (place nvngx_dlss.dll next to addon)";
        log_warn("dlss: " + status_);
        return fail_ngx();
    }

    if (pAllocParams_) {
        NVSDK_NGX_Parameter* allocated = nullptr;
        if (NVSDK_NGX_SUCCEED(pAllocParams_(&allocated)) && allocated) {
            eval_params_ = allocated;
        }
    }
    if (!eval_params_) eval_params_ = cap_params_;

    dlss_supported_ = true;
    status_ = "Ready (NVIDIA NGX D3D11)";
    log_info("dlss: NGX D3D11 initialized, SuperSampling available.");
    return true;
}

static uint32_t preset_to_ngx(DlssPreset p) {
    switch (p) {
        case DlssPreset::E: return NVSDK_NGX_DLSS_Hint_Render_Preset_E;
        case DlssPreset::J: return NVSDK_NGX_DLSS_Hint_Render_Preset_J;
        case DlssPreset::K: return NVSDK_NGX_DLSS_Hint_Render_Preset_K;
        case DlssPreset::L: return NVSDK_NGX_DLSS_Hint_Render_Preset_L;
        case DlssPreset::M: return NVSDK_NGX_DLSS_Hint_Render_Preset_M;
        default:            return NVSDK_NGX_DLSS_Hint_Render_Preset_Default;
    }
}

static NVSDK_NGX_PerfQuality_Value pick_dlss_quality_fallback(uint32_t rw, uint32_t dw) {
    if (rw >= dw) return NVSDK_NGX_PerfQuality_Value_DLAA;
    float ratio = static_cast<float>(dw) / static_cast<float>(rw);
    if (ratio <= 1.60f) return NVSDK_NGX_PerfQuality_Value_MaxQuality;
    if (ratio <= 1.85f) return NVSDK_NGX_PerfQuality_Value_Balanced;
    if (ratio <= 2.30f) return NVSDK_NGX_PerfQuality_Value_MaxPerf;
    return NVSDK_NGX_PerfQuality_Value_UltraPerformance;
}

NVSDK_NGX_PerfQuality_Value BackendDLSS::select_quality_mode(
    uint32_t render_w, uint32_t render_h,
    uint32_t display_w, uint32_t display_h) const {
    if (render_w >= display_w && render_h >= display_h) {
        return NVSDK_NGX_PerfQuality_Value_DLAA;
    }

    if (cap_params_) {
        using PFN_OptimalSettingsCb = NVSDK_NGX_Result(__cdecl*)(NVSDK_NGX_Parameter*);
        void* cb_raw = nullptr;
        if (NVSDK_NGX_SUCCEED(cap_params_->Get("DLSSOptimalSettingsCallback", &cb_raw)) && cb_raw) {
            auto opt_cb = reinterpret_cast<PFN_OptimalSettingsCb>(cb_raw);
            constexpr NVSDK_NGX_PerfQuality_Value kCandidates[] = {
                NVSDK_NGX_PerfQuality_Value_UltraQuality,
                NVSDK_NGX_PerfQuality_Value_MaxQuality,
                NVSDK_NGX_PerfQuality_Value_Balanced,
                NVSDK_NGX_PerfQuality_Value_MaxPerf,
                NVSDK_NGX_PerfQuality_Value_UltraPerformance,
            };

            bool found = false;
            NVSDK_NGX_PerfQuality_Value best_q = NVSDK_NGX_PerfQuality_Value_MaxQuality;
            uint32_t best_diff = 0xFFFFFFFFu;

            for (NVSDK_NGX_PerfQuality_Value q : kCandidates) {
                cap_params_->Set("Width",                              static_cast<unsigned int>(display_w));
                cap_params_->Set("Height",                             static_cast<unsigned int>(display_h));
                cap_params_->Set("PerfQualityValue",                   static_cast<int>(q));
                cap_params_->Set("RTXValue",                           0);
                cap_params_->Set("OutWidth",                           0u);
                cap_params_->Set("OutHeight",                          0u);
                cap_params_->Set("DLSS.Get.Dynamic.Min.Render.Width",  0u);
                cap_params_->Set("DLSS.Get.Dynamic.Min.Render.Height", 0u);
                cap_params_->Set("DLSS.Get.Dynamic.Max.Render.Width",  0u);
                cap_params_->Set("DLSS.Get.Dynamic.Max.Render.Height", 0u);

                if (!NVSDK_NGX_SUCCEED(opt_cb(cap_params_)))
                    continue;

                unsigned int opt_w = 0, opt_h = 0;
                cap_params_->Get("OutWidth",  &opt_w);
                cap_params_->Get("OutHeight", &opt_h);
                if (opt_w == 0 || opt_h == 0)
                    continue;

                unsigned int min_w = 0, min_h = 0;
                unsigned int max_w = 0, max_h = 0;
                cap_params_->Get("DLSS.Get.Dynamic.Min.Render.Width",  &min_w);
                cap_params_->Get("DLSS.Get.Dynamic.Min.Render.Height", &min_h);
                cap_params_->Get("DLSS.Get.Dynamic.Max.Render.Width",  &max_w);
                cap_params_->Get("DLSS.Get.Dynamic.Max.Render.Height", &max_h);
                if (min_w == 0) min_w = opt_w;
                if (min_h == 0) min_h = opt_h;
                if (max_w == 0) max_w = opt_w;
                if (max_h == 0) max_h = opt_h;

                if (render_w >= min_w && render_w <= max_w &&
                    render_h >= min_h && render_h <= max_h) {
                    const uint32_t dw_diff = (render_w >= opt_w) ? (render_w - opt_w) : (opt_w - render_w);
                    const uint32_t dh_diff = (render_h >= opt_h) ? (render_h - opt_h) : (opt_h - render_h);
                    const uint32_t diff    = dw_diff + dh_diff;
                    if (diff < best_diff) {
                        best_diff = diff;
                        best_q    = q;
                        found     = true;
                    }
                }
            }
            if (found) {
                return best_q;
            }
        }
    }

    return pick_dlss_quality_fallback(render_w, display_w);
}

void BackendDLSS::invalidate_exposure_source(ID3D11Resource* res) {
    if (res && static_cast<ID3D11Resource*>(exp_src_cached_.Get()) == res) {
        exp_src_srv_.Reset();
        exp_src_cached_.Reset();
    }
}

bool BackendDLSS::prepare_exposure_texture(
    ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* exposure_in) {
    if (!dev || !ctx || !exposure_in) return false;

    if (!exp_copy_cs_) {
        if (FAILED(dev->CreateComputeShader(g_ExposureCopyCS, sizeof(g_ExposureCopyCS), nullptr, &exp_copy_cs_)))
            return false;
    }

    if (!exp_tex_ || !exp_uav_) {
        exp_uav_.Reset();
        exp_tex_.Reset();
        D3D11_TEXTURE2D_DESC td{};
        td.Width            = 1;
        td.Height           = 1;
        td.MipLevels        = 1;
        td.ArraySize        = 1;
        td.Format           = DXGI_FORMAT_R16_FLOAT;
        td.SampleDesc.Count = 1;
        td.Usage            = D3D11_USAGE_DEFAULT;
        td.BindFlags        = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &exp_tex_)) ||
            FAILED(dev->CreateUnorderedAccessView(exp_tex_.Get(), nullptr, &exp_uav_))) {
            exp_uav_.Reset();
            exp_tex_.Reset();
            return false;
        }
    }

    if (exp_src_cached_.Get() != exposure_in || !exp_src_srv_) {
        exp_src_srv_.Reset();
        exp_src_cached_.Reset();
        D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format                    = DXGI_FORMAT_R32G32B32A32_FLOAT;
        sd.ViewDimension             = D3D11_SRV_DIMENSION_TEXTURE2D;
        sd.Texture2D.MostDetailedMip = 0;
        sd.Texture2D.MipLevels       = 1;
        if (FAILED(dev->CreateShaderResourceView(exposure_in, &sd, &exp_src_srv_))) {
            if (FAILED(dev->CreateShaderResourceView(exposure_in, nullptr, &exp_src_srv_)))
                return false;
        }
        exp_src_cached_ = exposure_in;
    }

    {
        D3D11StateGuard guard(ctx);
        ID3D11ShaderResourceView*  srvs[1] = { exp_src_srv_.Get() };
        ID3D11UnorderedAccessView* uavs[1] = { exp_uav_.Get() };
        ctx->CSSetShader(exp_copy_cs_.Get(), nullptr, 0);
        ctx->CSSetShaderResources(0, 1, srvs);
        ctx->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
        ctx->Dispatch(1, 1, 1);
    }
    return true;
}

static void wait_d3d11_gpu_idle(ID3D11Device* dev, ID3D11DeviceContext* ctx) {
    if (!dev || !ctx) return;
    D3D11_QUERY_DESC qd{};
    qd.Query = D3D11_QUERY_EVENT;
    ComPtr<ID3D11Query> q;
    if (FAILED(dev->CreateQuery(&qd, &q)) || !q) {
        ctx->Flush();
        return;
    }
    ctx->End(q.Get());
    ctx->Flush();
    BOOL done = FALSE;
    const ULONGLONG start = GetTickCount64();
    while (ctx->GetData(q.Get(), &done, sizeof(done), 0) == S_FALSE) {
        if (GetTickCount64() - start > 1000) break;
        Sleep(1);
    }
}

void BackendDLSS::release_feature(ID3D11Device* dev, ID3D11DeviceContext* ctx) {
    if (dlss_handle_ && pReleaseFeat_) {
        ID3D11Device* wait_dev = dev ? dev : dev_;
        if (wait_dev && ctx) {
            wait_d3d11_gpu_idle(wait_dev, ctx);
        } else if (ctx) {
            ctx->Flush();
        }
        pReleaseFeat_(dlss_handle_);
        dlss_handle_ = nullptr;
    }
    if (eval_params_) {
        if (eval_params_ != cap_params_) {
            eval_params_->Reset();
        } else {
            eval_params_->Set("Color",           static_cast<ID3D11Resource*>(nullptr));
            eval_params_->Set("Output",          static_cast<ID3D11Resource*>(nullptr));
            eval_params_->Set("Depth",           static_cast<ID3D11Resource*>(nullptr));
            eval_params_->Set("MotionVectors",   static_cast<ID3D11Resource*>(nullptr));
            eval_params_->Set("ExposureTexture", static_cast<ID3D11Resource*>(nullptr));
        }
    }
    out_uav_.Reset();
    out_srv_.Reset();
    out_tex_.Reset();
    exp_uav_.Reset();
    exp_tex_.Reset();
    exp_src_srv_.Reset();
    exp_src_cached_.Reset();
    feat_rw_ = feat_rh_ = feat_dw_ = feat_dh_ = 0;
    feat_fmt_ = DXGI_FORMAT_UNKNOWN;
    feat_auto_exp_ = true;
    logged_first_frame_ = false;
}

void BackendDLSS::shutdown(ID3D11Device* dev, ID3D11DeviceContext* ctx) {
    ID3D11Device* target_dev = dev ? dev : dev_;
    const bool had_feature = (dlss_handle_ != nullptr);
    release_feature(target_dev, ctx);
    if (ngx_initialized_ && !had_feature) {
        wait_d3d11_gpu_idle(target_dev, ctx);
    }
    exp_copy_cs_.Reset();
    game_exp_failed_ = false;
    clear_fail_latch();
    if (eval_params_ && eval_params_ != cap_params_ && pDestroyParams_) {
        pDestroyParams_(eval_params_);
    }
    eval_params_ = nullptr;
    if (cap_params_ && pDestroyParams_) {
        pDestroyParams_(cap_params_);
    }
    cap_params_ = nullptr;
    if (ngx_initialized_) {
        if (pShutdown1_) {
            unsigned int ref_count = 0;
            pShutdown1_(target_dev, &ref_count);
        } else if (pShutdown0_) {
            pShutdown0_();
        }
    }
    ngx_initialized_ = false;
    dlss_supported_  = false;
    init_attempted_  = false;
    dev_             = nullptr;
    dll_version_.clear();
    status_          = "Not initialized";
    unload_ngx_core();
}

bool BackendDLSS::ensure_feature(
    ID3D11Device* dev, ID3D11DeviceContext* ctx,
    uint32_t render_w, uint32_t render_h,
    uint32_t display_w, uint32_t display_h,
    DXGI_FORMAT color_fmt, DlssPreset preset,
    bool use_auto_exposure, bool& just_created) {

    just_created = false;
    if (!dev || !ctx || render_w == 0 || render_h == 0 || display_w == 0 || display_h == 0)
        return false;
    if (render_w > display_w || render_h > display_h)
        return false;

    DXGI_FORMAT uav_fmt = BackendTAA::to_uav_compatible_format(color_fmt);
    if (dlss_handle_ && feat_rw_ == render_w && feat_rh_ == render_h &&
        feat_dw_ == display_w && feat_dh_ == display_h &&
        feat_fmt_ == uav_fmt && feat_preset_ == preset &&
        feat_auto_exp_ == use_auto_exposure && out_tex_) {
        return true;
    }

    if (fail_latched_ && fail_rw_ == render_w && fail_rh_ == render_h &&
        fail_dw_ == display_w && fail_dh_ == display_h &&
        fail_fmt_ == uav_fmt && fail_preset_ == preset &&
        fail_auto_exp_ == use_auto_exposure) {
        return false;
    }

    release_feature(dev, ctx);

    // Create UAV-capable output texture at display resolution
    D3D11_TEXTURE2D_DESC td{};
    td.Width            = display_w;
    td.Height           = display_h;
    td.MipLevels        = 1;
    td.ArraySize        = 1;
    td.Format           = uav_fmt;
    td.SampleDesc.Count = 1;
    td.Usage            = D3D11_USAGE_DEFAULT;
    td.BindFlags        = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;

    if (FAILED(dev->CreateTexture2D(&td, nullptr, &out_tex_)) ||
        FAILED(dev->CreateShaderResourceView(out_tex_.Get(), nullptr, &out_srv_)) ||
        FAILED(dev->CreateUnorderedAccessView(out_tex_.Get(), nullptr, &out_uav_))) {
        status_ = "Failed to create DLSS output texture";
        release_feature(dev, ctx);
        return false;
    }

    // Purge any resource pointers from prior evaluate calls before creating a new feature
    if (eval_params_ && eval_params_ != cap_params_) {
        eval_params_->Reset();
    }

    // Configure NGX creation parameters
    uint32_t ngx_preset = preset_to_ngx(preset);
    eval_params_->Set("DLSS.Hint.Render.Preset.DLAA",             ngx_preset);
    eval_params_->Set("DLSS.Hint.Render.Preset.Quality",          ngx_preset);
    eval_params_->Set("DLSS.Hint.Render.Preset.Balanced",         ngx_preset);
    eval_params_->Set("DLSS.Hint.Render.Preset.Performance",      ngx_preset);
    eval_params_->Set("DLSS.Hint.Render.Preset.UltraPerformance", ngx_preset);
    eval_params_->Set("DLSS.Hint.Render.Preset.UltraQuality",     ngx_preset);

    auto quality = select_quality_mode(render_w, render_h, display_w, display_h);
    int flags = NVSDK_NGX_DLSS_Feature_Flags_MVLowRes |
                NVSDK_NGX_DLSS_Feature_Flags_DepthInverted;
    if (BackendTAA::is_hdr_format(uav_fmt)) {
        flags |= NVSDK_NGX_DLSS_Feature_Flags_IsHDR;
    }
    if (use_auto_exposure) {
        flags |= NVSDK_NGX_DLSS_Feature_Flags_AutoExposure;
    }

    eval_params_->Set("Width",                     static_cast<unsigned int>(render_w));
    eval_params_->Set("Height",                    static_cast<unsigned int>(render_h));
    eval_params_->Set("OutWidth",                  static_cast<unsigned int>(display_w));
    eval_params_->Set("OutHeight",                 static_cast<unsigned int>(display_h));
    eval_params_->Set("PerfQualityValue",          static_cast<int>(quality));
    eval_params_->Set("DLSS.Feature.Create.Flags", flags);
    eval_params_->Set("DLSS.Enable.Output.Subrects", 0);

    NVSDK_NGX_Result res = NVSDK_NGX_Result_Fail;
    {
        D3D11GraphicsGuard guard(ctx);
        res = pCreateFeat_(ctx, NVSDK_NGX_Feature_SuperSampling, eval_params_, &dlss_handle_);
        if ((!NVSDK_NGX_SUCCEED(res) || !dlss_handle_) &&
            quality != NVSDK_NGX_PerfQuality_Value_MaxQuality) {
            eval_params_->Set("PerfQualityValue", static_cast<int>(NVSDK_NGX_PerfQuality_Value_MaxQuality));
            res = pCreateFeat_(ctx, NVSDK_NGX_Feature_SuperSampling, eval_params_, &dlss_handle_);
        }
    }
    if (!NVSDK_NGX_SUCCEED(res) || !dlss_handle_) {
        std::ostringstream oss;
        oss << "DLSS CreateFeature failed (0x" << std::hex << res << ")";
        status_ = oss.str();
        log_warn("dlss: " + status_);
        fail_latched_  = true;
        fail_rw_ = render_w; fail_rh_ = render_h;
        fail_dw_ = display_w; fail_dh_ = display_h;
        fail_fmt_ = uav_fmt;
        fail_preset_ = preset;
        fail_auto_exp_ = use_auto_exposure;
        release_feature(dev, ctx);
        return false;
    }

    clear_fail_latch();
    feat_rw_ = render_w; feat_rh_ = render_h;
    feat_dw_ = display_w; feat_dh_ = display_h;
    feat_fmt_ = uav_fmt;
    feat_preset_ = preset;
    feat_auto_exp_ = use_auto_exposure;
    just_created = true;

    if (dll_version_.empty()) {
        dll_version_ = query_module_version(L"nvngx_dlss.dll");
    }

    std::ostringstream oss;
    oss << (render_w == display_w ? "DLAA " : "DLSS Upscaling ")
        << render_w << "x" << render_h << " -> " << display_w << "x" << display_h;
    if (!dll_version_.empty()) {
        oss << "  (v" << dll_version_ << ")";
    }
    oss << (use_auto_exposure ? "  [AutoExp]" : "  [AdaptiveExp]");
    status_ = oss.str();
    log_info("dlss: feature created: " + status_);
    return true;
}

bool BackendDLSS::evaluate(
    ID3D11Device* dev,
    ID3D11DeviceContext* ctx,
    ID3D11Texture2D* color_in,
    ID3D11Texture2D* depth_in,
    ID3D11Texture2D* mv_in,
    ID3D11Texture2D* exposure_in,
    uint32_t render_w, uint32_t render_h,
    uint32_t display_w, uint32_t display_h,
    DXGI_FORMAT color_fmt,
    const CameraTracker& cam,
    const Config& cfg,
    bool reset,
    ID3D11Texture2D** out_tex,
    ID3D11ShaderResourceView** out_srv) {

    if (!is_available() || !dev || !ctx || !color_in || !depth_in || !mv_in) return false;

    bool want_game_exp = cfg.dlss_game_exposure && (exposure_in != nullptr) && !game_exp_failed_;
    bool use_auto_exp  = !want_game_exp;
    bool just_created  = false;

    if (!ensure_feature(dev, ctx, render_w, render_h, display_w, display_h, color_fmt,
                        cfg.dlss_preset, use_auto_exp, just_created)) {
        if (!use_auto_exp) {
            log_warn("dlss: CreateFeature without AutoExposure failed; falling back to DLSS AutoExposure.");
            game_exp_failed_ = true;
            use_auto_exp = true;
            if (!ensure_feature(dev, ctx, render_w, render_h, display_w, display_h, color_fmt,
                                cfg.dlss_preset, true, just_created)) {
                return false;
            }
        } else {
            return false;
        }
    }

    if (!use_auto_exp && !prepare_exposure_texture(dev, ctx, exposure_in)) {
        log_warn("dlss: prepare_exposure_texture failed; falling back to DLSS AutoExposure.");
        game_exp_failed_ = true;
        use_auto_exp = true;
        if (!ensure_feature(dev, ctx, render_w, render_h, display_w, display_h, color_fmt,
                            cfg.dlss_preset, true, just_created)) {
            return false;
        }
    }

    auto dispatch_eval = [&](bool auto_exp, bool force_reset) -> NVSDK_NGX_Result {
        D3D11GraphicsGuard guard(ctx);

        eval_params_->Set("Color",           static_cast<ID3D11Resource*>(color_in));
        eval_params_->Set("Output",          static_cast<ID3D11Resource*>(out_tex_.Get()));
        eval_params_->Set("Depth",           static_cast<ID3D11Resource*>(depth_in));
        eval_params_->Set("MotionVectors",   static_cast<ID3D11Resource*>(mv_in));
        eval_params_->Set("ExposureTexture", auto_exp ? static_cast<ID3D11Resource*>(nullptr)
                                                      : static_cast<ID3D11Resource*>(exp_tex_.Get()));

        // NGX positive pixel jitter offset convention + official NGX_D3D11_EVALUATE_DLSS_EXT defaults
        eval_params_->Set("Jitter.Offset.X",     cam.jitter_px_x());
        eval_params_->Set("Jitter.Offset.Y",     cam.jitter_px_y());
        eval_params_->Set("MV.Scale.X",          1.0f);
        eval_params_->Set("MV.Scale.Y",          1.0f);
        eval_params_->Set("Sharpness",           0.0f);
        eval_params_->Set("Reset",               (reset || force_reset) ? 1 : 0);
        eval_params_->Set("TonemapperType",      0u);
        eval_params_->Set("DLSS.Pre.Exposure",   1.0f);
        eval_params_->Set("DLSS.Exposure.Scale", 1.0f);
        eval_params_->Set("DLSS.Input.Color.Subrect.Base.X", 0u);
        eval_params_->Set("DLSS.Input.Color.Subrect.Base.Y", 0u);
        eval_params_->Set("DLSS.Input.Depth.Subrect.Base.X", 0u);
        eval_params_->Set("DLSS.Input.Depth.Subrect.Base.Y", 0u);
        eval_params_->Set("DLSS.Input.MV.Subrect.Base.X",    0u);
        eval_params_->Set("DLSS.Input.MV.Subrect.Base.Y",    0u);
        eval_params_->Set("DLSS.Output.Subrect.Base.X",      0u);
        eval_params_->Set("DLSS.Output.Subrect.Base.Y",      0u);
        eval_params_->Set("DLSS.Render.Subrect.Dimensions.Width",  static_cast<unsigned int>(render_w));
        eval_params_->Set("DLSS.Render.Subrect.Dimensions.Height", static_cast<unsigned int>(render_h));

        return pEvalFeat_(ctx, dlss_handle_, eval_params_, nullptr);
    };

    NVSDK_NGX_Result res = dispatch_eval(use_auto_exp, just_created);
    if (!NVSDK_NGX_SUCCEED(res) && !use_auto_exp) {
        log_warn("dlss: EvaluateFeature with GTA V ExposureTexture failed; falling back to DLSS AutoExposure.");
        game_exp_failed_ = true;
        use_auto_exp = true;
        bool fb_created = false;
        if (ensure_feature(dev, ctx, render_w, render_h, display_w, display_h, color_fmt,
                           cfg.dlss_preset, true, fb_created)) {
            res = dispatch_eval(true, true);
        }
    }

    if (!NVSDK_NGX_SUCCEED(res)) {
        std::ostringstream oss;
        oss << "DLSS EvaluateFeature failed (0x" << std::hex << res << ")";
        status_ = oss.str();
        log_warn("dlss: " + status_);
        fail_latched_  = true;
        fail_rw_ = render_w; fail_rh_ = render_h;
        fail_dw_ = display_w; fail_dh_ = display_h;
        fail_fmt_ = BackendTAA::to_uav_compatible_format(color_fmt);
        fail_preset_ = cfg.dlss_preset;
        fail_auto_exp_ = use_auto_exp;
        release_feature(dev, ctx);
        return false;
    }

    if (!logged_first_frame_) {
        logged_first_frame_ = true;
        log_info("dlss: first frame evaluated successfully.");
    }

    if (out_tex) *out_tex = out_tex_.Get();
    if (out_srv) *out_srv = out_srv_.Get();
    return true;
}

} // namespace gtav_up
