#include "backend_fsr3.h"
#include "backend_taa.h"
#include "generated/depth_copy_cs.h"
#include <sstream>

namespace gtav_up {

void BackendFSR3::clear_fail_latch() {
    fail_latched_ = false;
    fail_rw_ = fail_rh_ = fail_dw_ = fail_dh_ = 0;
    fail_fmt_ = DXGI_FORMAT_UNKNOWN;
}

bool BackendFSR3::init(D3D12Interop& interop, const std::filesystem::path& addon_dir) {
    if (init_attempted_) return is_available();
    init_attempted_ = true;
    clear_fail_latch();

    if (!interop.is_ready()) {
        status_ = "D3D12 interop unavailable: " + interop.last_error();
        log_warn("fsr3: " + status_);
        return false;
    }

    if (!ffx_mod_) {
        std::vector<std::filesystem::path> candidates = {
            addon_dir / L"FSR" / L"amd_fidelityfx_dx12.dll",
            addon_dir / L"FSR" / L"amd_fidelityfx_loader_dx12.dll",
            addon_dir / L"FSR" / L"amd_fidelityfx_upscaler_dx12.dll",
            addon_dir / L"FSR3" / L"amd_fidelityfx_dx12.dll",
            addon_dir / L"amd_fidelityfx_dx12.dll",
            addon_dir / L"amd_fidelityfx_loader_dx12.dll",
            addon_dir / L"amd_fidelityfx_upscaler_dx12.dll",
            addon_dir / L"Upscaler" / L"amd_fidelityfx_dx12.dll",
            L"amd_fidelityfx_dx12.dll",
        };

        for (const auto& p : candidates) {
            HMODULE m = nullptr;
            if (p.is_absolute()) {
                m = LoadLibraryExW(p.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
                if (!m) m = LoadLibraryW(p.c_str());
            } else {
                m = LoadLibraryW(p.c_str());
            }
            if (m) {
                ffx_mod_ = m;
                break;
            }
        }
    }

    if (!ffx_mod_) {
        status_ = "amd_fidelityfx_dx12.dll not found (place next to addon or in FSR\\)";
        log_warn("fsr3: " + status_);
        return false;
    }

    ffx_create_    = reinterpret_cast<PFN_ffxCreateContext>(GetProcAddress(ffx_mod_, "ffxCreateContext"));
    ffx_destroy_   = reinterpret_cast<PFN_ffxDestroyContext>(GetProcAddress(ffx_mod_, "ffxDestroyContext"));
    ffx_configure_ = reinterpret_cast<PFN_ffxConfigure>(GetProcAddress(ffx_mod_, "ffxConfigure"));
    ffx_query_     = reinterpret_cast<PFN_ffxQuery>(GetProcAddress(ffx_mod_, "ffxQuery"));
    ffx_dispatch_  = reinterpret_cast<PFN_ffxDispatch>(GetProcAddress(ffx_mod_, "ffxDispatch"));

    if (!ffx_create_ || !ffx_destroy_ || !ffx_dispatch_) {
        ffx_create_    = nullptr;
        ffx_destroy_   = nullptr;
        ffx_configure_ = nullptr;
        ffx_query_     = nullptr;
        ffx_dispatch_  = nullptr;
        FreeLibrary(ffx_mod_);
        ffx_mod_ = nullptr;
        status_ = "amd_fidelityfx_dx12.dll lacks required ffx-api entry points";
        log_warn("fsr3: " + status_);
        return false;
    }

    loaded_ = true;
    status_ = "Ready (AMD FSR 3.1 D3D12)";
    log_info("fsr3: amd_fidelityfx_dx12.dll loaded.");
    return true;
}

void BackendFSR3::release_context(D3D12Interop& interop) {
    interop.wait_idle();
    if (ctx_ && ffx_destroy_) {
        ffx_destroy_(&ctx_, nullptr);
        ctx_ = nullptr;
    }
    sh_color_.reset();
    sh_depth_.reset();
    sh_mv_.reset();
    sh_reactive_.reset();
    sh_out_.reset();
    ctx_rw_ = ctx_rh_ = ctx_dw_ = ctx_dh_ = 0;
    ctx_fmt_ = DXGI_FORMAT_UNKNOWN;
    logged_first_ = false;
    cfg_dirty_ = true;
    last_stability_ = -1.0f;
    last_reactiveness_ = -1.0f;
}

void BackendFSR3::shutdown(D3D12Interop& interop) {
    release_context(interop);
    cb_copy_.Reset();
    depth_copy_cs_.Reset();
    ffx_create_    = nullptr;
    ffx_destroy_   = nullptr;
    ffx_configure_ = nullptr;
    ffx_query_     = nullptr;
    ffx_dispatch_  = nullptr;
    if (ffx_mod_) {
        FreeLibrary(ffx_mod_);
        ffx_mod_ = nullptr;
    }
    loaded_          = false;
    init_attempted_  = false;
    logged_cfg_warn_ = false;
    status_          = "Not initialized";
    clear_fail_latch();
}

bool BackendFSR3::ensure_context_and_textures(
    ID3D11Device* dev11,
    D3D12Interop& interop,
    uint32_t render_w, uint32_t render_h,
    uint32_t display_w, uint32_t display_h,
    DXGI_FORMAT color_fmt,
    bool use_reactive) {

    if (!dev11 || !interop.is_ready() || render_w == 0 || render_h == 0 || display_w == 0 || display_h == 0)
        return false;
    if (render_w > display_w || render_h > display_h)
        return false;

    DXGI_FORMAT uav_fmt = BackendTAA::to_uav_compatible_format(color_fmt);

    if (!depth_copy_cs_) {
        if (FAILED(dev11->CreateComputeShader(g_DepthCopyCS, sizeof(g_DepthCopyCS), nullptr, &depth_copy_cs_)))
            return false;
    }
    if (!cb_copy_) {
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth      = 16;
        bd.Usage          = D3D11_USAGE_DYNAMIC;
        bd.BindFlags      = D3D11_BIND_CONSTANT_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(dev11->CreateBuffer(&bd, nullptr, &cb_copy_)))
            return false;
    }

    if (ctx_ && ctx_rw_ == render_w && ctx_rh_ == render_h &&
        ctx_dw_ == display_w && ctx_dh_ == display_h &&
        ctx_fmt_ == uav_fmt && sh_out_.d3d12) {
        if (use_reactive && !sh_reactive_.d3d12) {
            if (!interop.create_shared_texture(render_w, render_h, DXGI_FORMAT_R8_UNORM, true, sh_reactive_)) {
                sh_reactive_.reset();
            }
        } else if (!use_reactive && sh_reactive_.d3d12) {
            interop.wait_idle();
            sh_reactive_.reset();
        }
        return true;
    }

    if (fail_latched_ && fail_rw_ == render_w && fail_rh_ == render_h &&
        fail_dw_ == display_w && fail_dh_ == display_h && fail_fmt_ == uav_fmt) {
        return false;
    }

    release_context(interop);

    if (!interop.create_shared_texture(render_w, render_h, uav_fmt, false, sh_color_) ||
        !interop.create_shared_texture(render_w, render_h, DXGI_FORMAT_R32_FLOAT, true, sh_depth_) ||
        !interop.create_shared_texture(render_w, render_h, DXGI_FORMAT_R16G16_FLOAT, true, sh_mv_) ||
        (use_reactive && !interop.create_shared_texture(render_w, render_h, DXGI_FORMAT_R8_UNORM, true, sh_reactive_)) ||
        !interop.create_shared_texture(display_w, display_h, uav_fmt, true, sh_out_)) {
        status_ = "Failed to allocate D3D11/D3D12 shared textures for FSR 3.1";
        log_warn("fsr3: " + status_);
        fail_latched_ = true;
        fail_rw_ = render_w; fail_rh_ = render_h;
        fail_dw_ = display_w; fail_dh_ = display_h;
        fail_fmt_ = uav_fmt;
        release_context(interop);
        return false;
    }

    ffxCreateBackendDX12Desc backend{};
    backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
    backend.header.pNext = nullptr;
    backend.device = interop.device12();

    ffxCreateContextDescUpscale up_desc{};
    up_desc.header.type  = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
    up_desc.header.pNext = &backend.header;
    up_desc.flags = FFX_UPSCALE_ENABLE_DEPTH_INVERTED |
                    FFX_UPSCALE_ENABLE_AUTO_EXPOSURE;
    if (BackendTAA::is_hdr_format(uav_fmt)) {
        up_desc.flags |= FFX_UPSCALE_ENABLE_HIGH_DYNAMIC_RANGE;
    }
    up_desc.maxRenderSize  = { render_w, render_h };
    up_desc.maxUpscaleSize = { display_w, display_h };
    up_desc.fpMessage      = nullptr;

    ffxReturnCode_t rc = ffx_create_(&ctx_, &up_desc.header, nullptr);
    if (rc != FFX_API_RETURN_OK || !ctx_) {
        std::ostringstream oss;
        oss << "ffxCreateContext failed (code " << rc << ")";
        status_ = oss.str();
        log_warn("fsr3: " + status_);
        fail_latched_ = true;
        fail_rw_ = render_w; fail_rh_ = render_h;
        fail_dw_ = display_w; fail_dh_ = display_h;
        fail_fmt_ = uav_fmt;
        release_context(interop);
        return false;
    }

    clear_fail_latch();
    ctx_rw_ = render_w; ctx_rh_ = render_h;
    ctx_dw_ = display_w; ctx_dh_ = display_h;
    ctx_fmt_ = uav_fmt;

    std::ostringstream oss;
    oss << (render_w == display_w ? "FSR 3.1 Native AA " : "FSR 3.1 Upscaling ")
        << render_w << "x" << render_h << " -> " << display_w << "x" << display_h;
    status_ = oss.str();
    log_info("fsr3: " + status_);
    return true;
}

bool BackendFSR3::prepare_targets(
    ID3D11Device* dev11,
    D3D12Interop& interop,
    uint32_t render_w, uint32_t render_h,
    uint32_t display_w, uint32_t display_h,
    DXGI_FORMAT color_fmt,
    bool use_reactive) {
    if (!is_available() || !interop.is_ready()) return false;
    return ensure_context_and_textures(dev11, interop, render_w, render_h, display_w, display_h, color_fmt, use_reactive);
}

bool BackendFSR3::evaluate(
    ID3D11Device* dev11,
    ID3D11DeviceContext* ctx11,
    D3D12Interop& interop,
    ID3D11Texture2D* color_in,
    ID3D11ShaderResourceView* depth_srv,
    ID3D11Texture2D* mv_in,
    ID3D11Texture2D* reactive_in,
    uint32_t render_w, uint32_t render_h,
    uint32_t display_w, uint32_t display_h,
    DXGI_FORMAT color_fmt,
    const CameraTracker& cam,
    const Config& cfg,
    float frame_time_ms,
    bool reset,
    bool inputs_populated_directly,
    bool reactive_populated_directly,
    ID3D11Texture2D** out_tex,
    ID3D11ShaderResourceView** out_srv) {

    if (!is_available() || !interop.is_ready() || !dev11 || !ctx11 || !color_in) return false;
    if (!ensure_context_and_textures(dev11, interop, render_w, render_h, display_w, display_h, color_fmt, cfg.reactive_mask))
        return false;

    if (!BackendTAA::is_copy_compatible_format(color_fmt, ctx_fmt_)) {
        status_ = "FSR 3.1 unsupported scene color format for CopyResource";
        log_warn("fsr3: " + status_);
        fail_latched_ = true;
        fail_rw_ = render_w; fail_rh_ = render_h;
        fail_dw_ = display_w; fail_dh_ = display_h;
        fail_fmt_ = ctx_fmt_;
        release_context(interop);
        return false;
    }

    // 1. Copy scene color into shared D3D12 texture; skip MV/Reactive/Depth copies when written directly by motion_vectors.hlsl
    ctx11->CopyResource(sh_color_.d3d11.Get(), color_in);
    const bool use_reactive = cfg.reactive_mask && sh_reactive_.d3d11 &&
                              (reactive_populated_directly || reactive_in != nullptr);
    if (!inputs_populated_directly) {
        if (!depth_srv || !mv_in) return false;
        ctx11->CopyResource(sh_mv_.d3d11.Get(), mv_in);
        D3D11_MAPPED_SUBRESOURCE m{};
        if (SUCCEEDED(ctx11->Map(cb_copy_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            auto* u = static_cast<uint32_t*>(m.pData);
            u[0] = render_w; u[1] = render_h; u[2] = 0; u[3] = 0;
            ctx11->Unmap(cb_copy_.Get(), 0);
        }
        D3D11StateGuard guard(ctx11);
        ID3D11Buffer* cbs[] = { cb_copy_.Get() };
        ID3D11ShaderResourceView* srvs[] = { depth_srv };
        ID3D11UnorderedAccessView* uavs[] = { sh_depth_.uav11.Get() };
        ctx11->CSSetShader(depth_copy_cs_.Get(), nullptr, 0);
        ctx11->CSSetConstantBuffers(0, 1, cbs);
        ctx11->CSSetShaderResources(0, 1, srvs);
        ctx11->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
        ctx11->Dispatch((render_w + 7) / 8, (render_h + 7) / 8, 1);
    }
    if (use_reactive && !reactive_populated_directly && reactive_in) {
        ctx11->CopyResource(sh_reactive_.d3d11.Get(), reactive_in);
    }

    // 2. Apply FSR 3.1 tuning keys ONLY when sliders actually change
    // FFX_API_CONFIGURE_UPSCALE_KEY_FVELOCITYFACTOR: lower value = higher bright-pixel stability (default 1.0)
    if (ffx_configure_ && (cfg_dirty_ || cfg.fsr_stability != last_stability_ || cfg.fsr_reactiveness != last_reactiveness_)) {
        auto apply_kv = [&](uint64_t key, float val) -> ffxReturnCode_t {
            ffxConfigureDescUpscaleKeyValue kv{};
            kv.header.type = FFX_API_CONFIGURE_DESC_TYPE_UPSCALE_KEYVALUE;
            kv.key         = key;
            kv.ptr         = &val;
            ffxReturnCode_t r = ffx_configure_(&ctx_, &kv.header);
            if (r != FFX_API_RETURN_OK) {
                kv.header.type = FFX_API_CONFIGURE_DESC_TYPE_UPSCALE_KEYVALUE_V2;
                r = ffx_configure_(&ctx_, &kv.header);
            }
            return r;
        };

        const float vel_factor = std::clamp(1.0f - cfg.fsr_stability, 0.0f, 1.0f);
        const float react      = std::clamp(cfg.fsr_reactiveness, 0.0f, 1.0f);
        const ffxReturnCode_t rc1 = apply_kv(FFX_API_CONFIGURE_UPSCALE_KEY_FVELOCITYFACTOR, vel_factor);
        const ffxReturnCode_t rc2 = apply_kv(FFX_API_CONFIGURE_UPSCALE_KEY_FREACTIVENESSFACTOR, react);
        if ((rc1 != FFX_API_RETURN_OK || rc2 != FFX_API_RETURN_OK) && !logged_cfg_warn_) {
            logged_cfg_warn_ = true;
            std::ostringstream oss;
            oss << "fsr3: ffxConfigure tuning keys returned rc1=" << rc1 << " rc2=" << rc2;
            log_warn(oss.str());
        }

        last_stability_    = cfg.fsr_stability;
        last_reactiveness_ = cfg.fsr_reactiveness;
        cfg_dirty_         = false;
    }

    // 3. Hand off to D3D12 sidecar & dispatch FSR 3.1 with explicit COMMON <-> SRV/UAV interop barriers
    if (!interop.begin_d3d12_work(ctx11)) {
        status_ = "D3D12 interop error: " + interop.last_error();
        log_warn("fsr3: " + status_);
        release_context(interop);
        return false;
    }

    auto* cl = interop.cmdlist12();
    auto make_barrier = [](ID3D12Resource* r, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
        D3D12_RESOURCE_BARRIER b{};
        b.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource   = r;
        b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        b.Transition.StateBefore = before;
        b.Transition.StateAfter  = after;
        return b;
    };

    D3D12_RESOURCE_BARRIER pre[5]{};
    UINT pre_cnt = 4;
    pre[0] = make_barrier(sh_color_.d3d12.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    pre[1] = make_barrier(sh_depth_.d3d12.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    pre[2] = make_barrier(sh_mv_.d3d12.Get(),    D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    pre[3] = make_barrier(sh_out_.d3d12.Get(),   D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    if (use_reactive && sh_reactive_.d3d12) {
        pre[pre_cnt++] = make_barrier(sh_reactive_.d3d12.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    cl->ResourceBarrier(pre_cnt, pre);

    ffxDispatchDescUpscale dd{};
    dd.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
    dd.commandList = cl;
    dd.color         = make_ffx_dx12_resource(sh_color_.d3d12.Get(), FFX_API_RESOURCE_STATE_COMPUTE_READ, ctx_fmt_);
    dd.depth         = make_ffx_dx12_resource(sh_depth_.d3d12.Get(), FFX_API_RESOURCE_STATE_COMPUTE_READ, DXGI_FORMAT_R32_FLOAT);
    dd.motionVectors = make_ffx_dx12_resource(sh_mv_.d3d12.Get(),    FFX_API_RESOURCE_STATE_COMPUTE_READ, DXGI_FORMAT_R16G16_FLOAT);
    if (use_reactive) {
        dd.reactive  = make_ffx_dx12_resource(sh_reactive_.d3d12.Get(), FFX_API_RESOURCE_STATE_COMPUTE_READ, DXGI_FORMAT_R8_UNORM);
    }
    dd.output        = make_ffx_dx12_resource(sh_out_.d3d12.Get(),   FFX_API_RESOURCE_STATE_UNORDERED_ACCESS, ctx_fmt_);

    dd.jitterOffset            = { cam.jitter_px_x(), cam.jitter_px_y() };
    dd.motionVectorScale       = { 1.0f, 1.0f };
    dd.renderSize              = { render_w, render_h };
    dd.upscaleSize             = { display_w, display_h };
    dd.enableSharpening        = (cfg.fsr_sharpness > 0.001f);
    dd.sharpness               = cfg.fsr_sharpness;
    dd.frameTimeDelta          = std::clamp(frame_time_ms, 0.5f, 250.0f);
    dd.preExposure             = 1.0f;
    dd.reset                   = reset;
    dd.cameraNear              = cam.current().far_plane;  // Reversed-Z: FSR expects far in cameraNear when DEPTH_INVERTED
    dd.cameraFar               = cam.current().near_plane;
    dd.cameraFovAngleVertical  = cam.current().fov_y_rad;
    dd.viewSpaceToMetersFactor = 1.0f;

    ffxReturnCode_t rc = ffx_dispatch_(&ctx_, &dd.header);
    if (rc != FFX_API_RETURN_OK) {
        interop.abort_d3d12_work();
        std::ostringstream oss;
        oss << "FSR 3.1 dispatch failed (code " << rc << ")";
        status_ = oss.str();
        log_warn("fsr3: " + status_);
        fail_latched_ = true;
        fail_rw_ = render_w; fail_rh_ = render_h;
        fail_dw_ = display_w; fail_dh_ = display_h;
        fail_fmt_ = ctx_fmt_;
        release_context(interop);
        return false;
    }

    D3D12_RESOURCE_BARRIER post[5]{};
    UINT post_cnt = 4;
    post[0] = make_barrier(sh_color_.d3d12.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
    post[1] = make_barrier(sh_depth_.d3d12.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
    post[2] = make_barrier(sh_mv_.d3d12.Get(),    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
    post[3] = make_barrier(sh_out_.d3d12.Get(),   D3D12_RESOURCE_STATE_UNORDERED_ACCESS,          D3D12_RESOURCE_STATE_COMMON);
    if (use_reactive && sh_reactive_.d3d12) {
        post[post_cnt++] = make_barrier(sh_reactive_.d3d12.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
    }
    cl->ResourceBarrier(post_cnt, post);

    if (!interop.end_d3d12_work(ctx11)) {
        status_ = "FSR 3.1 D3D12 interop submit failed";
        log_warn("fsr3: " + status_);
        release_context(interop);
        return false;
    }

    if (!logged_first_) {
        logged_first_ = true;
        log_info("fsr3: first frame dispatched successfully.");
    }

    if (out_tex) *out_tex = sh_out_.d3d11.Get();
    if (out_srv) *out_srv = sh_out_.srv11.Get();
    return true;
}

} // namespace gtav_up
