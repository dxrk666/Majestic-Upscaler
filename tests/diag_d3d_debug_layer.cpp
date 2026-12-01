// Local D3D11 + D3D12 Standard Debug Layer & COM Leak Diagnostic Runner
// Exercises full backend lifecycle: DLSS -> FSR 3.1 -> TAA -> Off -> DLSS + resizes +
// SRV/RTV/DSV hazard stress + ReportLiveDeviceObjects(DETAIL | IGNORE_INTERNAL).
// Optional local CMake target (MAJESTIC_BUILD_GPU_DIAG=ON); disabled by default in CI.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include "backend_dlss.h"
#include "backend_fsr3.h"
#include "backend_taa.h"
#include "camera_tracker.h"
#include "config.h"
#include "d3d12_interop.h"

#include <d3d11sdklayers.h>
#include <d3d12sdklayers.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

extern "C" __declspec(dllexport) void ReShadeLogMessage(void*, int level, const char* msg) {
    if (level <= 2 && msg) std::printf("  [ADDON-WARN] %s\n", msg);
}

using namespace gtav_up;

namespace {

struct BucketStats {
    int corrupt = 0;
    int errors  = 0;
    int warns   = 0;
    int infos   = 0;

    int severe_total() const noexcept { return corrupt + errors + warns; }
};

const char* sev11_str(D3D11_MESSAGE_SEVERITY s) {
    switch (s) {
        case D3D11_MESSAGE_SEVERITY_CORRUPTION: return "CORRUPT";
        case D3D11_MESSAGE_SEVERITY_ERROR:      return "ERROR";
        case D3D11_MESSAGE_SEVERITY_WARNING:    return "WARNING";
        case D3D11_MESSAGE_SEVERITY_INFO:       return "INFO";
        default:                                return "MSG";
    }
}

const char* sev12_str(D3D12_MESSAGE_SEVERITY s) {
    switch (s) {
        case D3D12_MESSAGE_SEVERITY_CORRUPTION: return "CORRUPT";
        case D3D12_MESSAGE_SEVERITY_ERROR:      return "ERROR";
        case D3D12_MESSAGE_SEVERITY_WARNING:    return "WARNING";
        case D3D12_MESSAGE_SEVERITY_INFO:       return "INFO";
        default:                                return "MSG";
    }
}

void drain11(ID3D11InfoQueue* iq, const char* tag, BucketStats& b) {
    if (!iq) return;
    const UINT64 n = iq->GetNumStoredMessagesAllowedByRetrievalFilter();
    for (UINT64 i = 0; i < n; ++i) {
        SIZE_T len = 0;
        iq->GetMessage(i, nullptr, &len);
        if (!len) continue;
        std::vector<uint8_t> buf(len);
        auto* m = reinterpret_cast<D3D11_MESSAGE*>(buf.data());
        if (SUCCEEDED(iq->GetMessage(i, m, &len))) {
            if (m->Severity == D3D11_MESSAGE_SEVERITY_CORRUPTION) b.corrupt++;
            else if (m->Severity == D3D11_MESSAGE_SEVERITY_ERROR) b.errors++;
            else if (m->Severity == D3D11_MESSAGE_SEVERITY_WARNING) b.warns++;
            else b.infos++;
            if (m->Severity <= D3D11_MESSAGE_SEVERITY_WARNING) {
                std::printf("  [D3D11 %s][%s] (ID=%d): %s\n",
                            sev11_str(m->Severity), tag, int(m->ID), m->pDescription ? m->pDescription : "");
            }
        }
    }
    iq->ClearStoredMessages();
}

void drain12(ID3D12InfoQueue* iq, const char* tag, BucketStats& b) {
    if (!iq) return;
    const UINT64 n = iq->GetNumStoredMessagesAllowedByRetrievalFilter();
    for (UINT64 i = 0; i < n; ++i) {
        SIZE_T len = 0;
        iq->GetMessage(i, nullptr, &len);
        if (!len) continue;
        std::vector<uint8_t> buf(len);
        auto* m = reinterpret_cast<D3D12_MESSAGE*>(buf.data());
        if (SUCCEEDED(iq->GetMessage(i, m, &len))) {
            if (m->Severity == D3D12_MESSAGE_SEVERITY_CORRUPTION) b.corrupt++;
            else if (m->Severity == D3D12_MESSAGE_SEVERITY_ERROR) b.errors++;
            else if (m->Severity == D3D12_MESSAGE_SEVERITY_WARNING) b.warns++;
            else b.infos++;
            if (m->Severity <= D3D12_MESSAGE_SEVERITY_WARNING) {
                std::printf("  [D3D12 %s][%s] (ID=%d): %s\n",
                            sev12_str(m->Severity), tag, int(m->ID), m->pDescription ? m->pDescription : "");
            }
        }
    }
    iq->ClearStoredMessages();
}

void feed_camera(CameraTracker& cam, uint32_t rw, uint32_t rh, uint32_t ow, uint32_t oh, float cam_x, float obj_x) {
    cam.advance_frame(rw, rh, ow, oh, true);
    Mat4d w{}; w.at(0, 0) = 1.0; w.at(1, 1) = 1.0; w.at(2, 2) = 1.0; w.at(3, 3) = 1.0;
    w.at(3, 0) = obj_x; w.at(3, 1) = 0.0; w.at(3, 2) = 12.0;
    Mat4d vinv{}; vinv.at(0, 0) = 1.0; vinv.at(1, 1) = 1.0; vinv.at(2, 2) = 1.0; vinv.at(3, 3) = 1.0;
    vinv.at(3, 0) = cam_x; vinv.at(3, 2) = 25.0;
    Mat4d view{};
    invert_mat4(vinv, view);
    Mat4d proj{};
    proj.at(0, 0) = 1.34032; proj.at(1, 1) = 2.14451;
    proj.at(2, 2) = 1.15633e-5; proj.at(2, 3) = -1.0; proj.at(3, 2) = 0.100001;
    Mat4d wv  = mul_mat4(w, view);
    Mat4d wvp = mul_mat4(wv, proj);
    alignas(16) float buf[64]{};
    alignas(16) float src[64]{};
    w.to_float(src + 0); wv.to_float(src + 16); wvp.to_float(src + 32); vinv.to_float(src + 48);
    constexpr uint64_t kB1 = 0xDEADBEEF0001ull;
    cam.track_b1_buffer(kB1, 256);
    void* mp = buf;
    cam.on_map_buffer_if_tracked(kB1, 0, sizeof(buf), mp);
    std::memcpy(mp, src, sizeof(src));
    cam.on_unmap_buffer(kB1, true, true, true, static_cast<float>(rw) / static_cast<float>(rh));
}

struct DummyScene {
    ComPtr<ID3D11Texture2D>          color_tex;
    ComPtr<ID3D11ShaderResourceView> color_srv;
    ComPtr<ID3D11RenderTargetView>   color_rtv;
    ComPtr<ID3D11Texture2D>          bloom_tex;
    ComPtr<ID3D11RenderTargetView>   bloom_rtv;
    ComPtr<ID3D11Texture2D>          depth_pre;
    ComPtr<ID3D11ShaderResourceView> depth_pre_srv;
    ComPtr<ID3D11Texture2D>          depth_post;
    ComPtr<ID3D11ShaderResourceView> depth_post_srv;
    ComPtr<ID3D11DepthStencilView>   depth_post_dsv;
    ComPtr<ID3D11Texture2D>          exp_tex;
    uint32_t w = 0, h = 0;

    bool create(ID3D11Device* dev, uint32_t W, uint32_t H) {
        reset();
        w = W; h = H;
        D3D11_TEXTURE2D_DESC cd{};
        cd.Width = W; cd.Height = H; cd.MipLevels = 1; cd.ArraySize = 1;
        cd.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; cd.SampleDesc.Count = 1;
        cd.Usage = D3D11_USAGE_DEFAULT;
        cd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        if (FAILED(dev->CreateTexture2D(&cd, nullptr, &color_tex)) ||
            FAILED(dev->CreateShaderResourceView(color_tex.Get(), nullptr, &color_srv)) ||
            FAILED(dev->CreateRenderTargetView(color_tex.Get(), nullptr, &color_rtv)))
            return false;

        D3D11_TEXTURE2D_DESC bd = cd;
        bd.Width = std::max(1u, W / 2); bd.Height = std::max(1u, H / 2);
        bd.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (FAILED(dev->CreateTexture2D(&bd, nullptr, &bloom_tex)) ||
            FAILED(dev->CreateRenderTargetView(bloom_tex.Get(), nullptr, &bloom_rtv)))
            return false;

        D3D11_TEXTURE2D_DESC dd{};
        dd.Width = W; dd.Height = H; dd.MipLevels = 1; dd.ArraySize = 1;
        dd.Format = DXGI_FORMAT_R32_TYPELESS; dd.SampleDesc.Count = 1;
        dd.Usage = D3D11_USAGE_DEFAULT;
        dd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_DEPTH_STENCIL;
        D3D11_SHADER_RESOURCE_VIEW_DESC dsrv{};
        dsrv.Format = DXGI_FORMAT_R32_FLOAT; dsrv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        dsrv.Texture2D.MipLevels = 1;
        D3D11_DEPTH_STENCIL_VIEW_DESC dsv{};
        dsv.Format = DXGI_FORMAT_D32_FLOAT; dsv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;

        if (FAILED(dev->CreateTexture2D(&dd, nullptr, &depth_pre)) ||
            FAILED(dev->CreateShaderResourceView(depth_pre.Get(), &dsrv, &depth_pre_srv)) ||
            FAILED(dev->CreateTexture2D(&dd, nullptr, &depth_post)) ||
            FAILED(dev->CreateShaderResourceView(depth_post.Get(), &dsrv, &depth_post_srv)) ||
            FAILED(dev->CreateDepthStencilView(depth_post.Get(), &dsv, &depth_post_dsv)))
            return false;

        float exp_val[4] = { 1.5f, 1.5f, 1.5f, 0.08f };
        D3D11_TEXTURE2D_DESC ed{}; ed.Width = 1; ed.Height = 1; ed.MipLevels = 1; ed.ArraySize = 1;
        ed.Format = DXGI_FORMAT_R32G32B32A32_FLOAT; ed.SampleDesc.Count = 1;
        ed.Usage = D3D11_USAGE_DEFAULT; ed.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA esd{ exp_val, 16, 0 };
        return SUCCEEDED(dev->CreateTexture2D(&ed, &esd, &exp_tex));
    }
    void reset() {
        exp_tex.Reset(); depth_post_dsv.Reset(); depth_post_srv.Reset(); depth_post.Reset();
        depth_pre_srv.Reset(); depth_pre.Reset(); bloom_rtv.Reset(); bloom_tex.Reset();
        color_rtv.Reset(); color_srv.Reset(); color_tex.Reset();
    }
};

int check_d3d12_live_objects(ID3D12DebugDevice* dbg12, ID3D12InfoQueue* iq12, const char* label) {
    if (!dbg12 || !iq12) return 0;
    std::printf("\n=== D3D12 ReportLiveDeviceObjects (DETAIL | IGNORE_INTERNAL) [%s] ===\n", label);
    iq12->ClearStoredMessages();
    dbg12->ReportLiveDeviceObjects(D3D12_RLDO_DETAIL | D3D12_RLDO_IGNORE_INTERNAL);
    const UINT64 n = iq12->GetNumStoredMessagesAllowedByRetrievalFilter();
    int leaked_non_device = 0;
    for (UINT64 i = 0; i < n; ++i) {
        SIZE_T len = 0;
        iq12->GetMessage(i, nullptr, &len);
        if (!len) continue;
        std::vector<uint8_t> buf(len);
        auto* m = reinterpret_cast<D3D12_MESSAGE*>(buf.data());
        if (SUCCEEDED(iq12->GetMessage(i, m, &len)) && m->pDescription) {
            std::printf("  [D3D12-LIVE] %s\n", m->pDescription);
            if (std::strstr(m->pDescription, "Refcount: ") && !std::strstr(m->pDescription, "Live ID3D12Device")) {
                leaked_non_device++;
            }
        }
    }
    iq12->ClearStoredMessages();
    std::printf("  -> D3D12 leaked non-device objects: %d\n", leaked_non_device);
    return leaked_non_device;
}

std::filesystem::path resolve_dll_dir(int argc, char** argv) {
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::strcmp(argv[i], "--dll-dir") == 0) {
            return std::filesystem::path(argv[i + 1]);
        }
    }
    const auto exe_dir = get_addon_directory(GetModuleHandleW(nullptr));
    std::error_code ec;
    if (std::filesystem::exists(exe_dir / L"DLSS", ec) || std::filesystem::exists(exe_dir / L"FSR", ec)) {
        return exe_dir;
    }
    if (std::filesystem::exists(std::filesystem::path(L"C:\\readdon\\DLSS"), ec) ||
        std::filesystem::exists(std::filesystem::path(L"C:\\readdon\\FSR"), ec)) {
        return std::filesystem::path(L"C:\\readdon");
    }
    return exe_dir;
}

} // namespace

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    reshade::internal::get_reshade_module_handle(GetModuleHandleW(nullptr));
    const bool com_init = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));

    const std::filesystem::path dll_dir = resolve_dll_dir(argc, argv);
    std::printf("DLL root directory: %ls\n", dll_dir.c_str());

    // 1. Standard D3D12 Debug Layer (NO GBV)
    bool d3d12_dbg_on = false;
    HMODULE d3d12_mod = LoadLibraryExW(L"d3d12.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (d3d12_mod) {
        using PFN_D3D12GetDebugInterface = HRESULT(WINAPI*)(REFIID, void**);
        auto pGetDbg = reinterpret_cast<PFN_D3D12GetDebugInterface>(GetProcAddress(d3d12_mod, "D3D12GetDebugInterface"));
        if (pGetDbg) {
            ComPtr<ID3D12Debug> dbg12;
            if (SUCCEEDED(pGetDbg(IID_PPV_ARGS(&dbg12))) && dbg12) {
                dbg12->EnableDebugLayer();
                d3d12_dbg_on = true;
            }
        }
    }
    std::printf("D3D12 Standard Debug Layer (no GBV): %s\n", d3d12_dbg_on ? "ENABLED" : "OFF");

    // 2. Standard D3D11 Debug Layer
    ComPtr<IDXGIFactory1> fac;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&fac))) || !fac) {
        std::printf("CreateDXGIFactory1 failed!\n");
        if (d3d12_mod) FreeLibrary(d3d12_mod);
        if (com_init) CoUninitialize();
        return 1;
    }
    ComPtr<IDXGIAdapter1> nv;
    for (UINT i = 0; ; ++i) {
        ComPtr<IDXGIAdapter1> a;
        if (fac->EnumAdapters1(i, &a) == DXGI_ERROR_NOT_FOUND) break;
        DXGI_ADAPTER_DESC1 d{};
        a->GetDesc1(&d);
        if (d.VendorId == 0x10DE) { nv = a; break; }
    }
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    HRESULT hr = D3D11CreateDevice(nv.Get(), nv ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE,
                                   nullptr, D3D11_CREATE_DEVICE_DEBUG, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx);
    if (FAILED(hr)) {
        std::printf("D3D11CreateDevice(DEBUG) failed hr=0x%08lx\n", hr);
        if (d3d12_mod) FreeLibrary(d3d12_mod);
        if (com_init) CoUninitialize();
        return 1;
    }
    ComPtr<ID3D11InfoQueue> iq11;
    ComPtr<ID3D11Debug> dbg11;
    dev.As(&iq11);
    dev.As(&dbg11);
    std::printf("D3D11 Standard Debug Layer + InfoQueue: %s\n", (iq11 && dbg11) ? "ENABLED" : "OFF");

    BucketStats ours11{}, ngx11{}, ffx11{};
    BucketStats ours12{}, ffx12{};
    int leaked_d3d12 = 0;
    int leaked_d3d11 = 0;

    {
        BackendTAA taa;
        BackendDLSS dlss;
        D3D12Interop interop;
        BackendFSR3 fsr3;
        auto cam_ptr = std::make_unique<CameraTracker>();
        CameraTracker& cam = *cam_ptr;
        DummyScene sc;
        Config cfg{};
        cfg.reactive_mask      = true;
        cfg.depth_disocclusion = true;
        cfg.dlss_game_exposure = true;
        cfg.hdr_led_guard      = true;

        if (!taa.init(dev.Get())) { std::printf("taa.init failed!\n"); return 2; }
        drain11(iq11.Get(), "Our:TAA-init", ours11);

        auto bind_gtav_postfx_state = [&]() {
            ID3D11RenderTargetView* brtv = sc.bloom_rtv.Get();
            ctx->OMSetRenderTargets(1, &brtv, nullptr);
            ID3D11ShaderResourceView* t5 = sc.color_srv.Get();
            ctx->PSSetShaderResources(5, 1, &t5);
        };
        auto clear_gtav_state = [&]() {
            ID3D11RenderTargetView* nr[1] = {};
            ID3D11ShaderResourceView* ns[1] = {};
            ctx->OMSetRenderTargets(1, nr, nullptr);
            ctx->PSSetShaderResources(5, 1, ns);
        };

        // STEP 1: DLSS (1920x1200 DLAA -> Resize 1600x1000->1920x1200 Upscaling)
        std::printf("\n=== STEP 1: DLSS (1920x1200 DLAA -> Resize 1600x1000->1920x1200 Upscaling) ===\n");
        sc.create(dev.Get(), 1920, 1200);
        if (!dlss.init(dev.Get(), dll_dir)) { std::printf("DLSS init failed!\n"); return 3; }
        drain11(iq11.Get(), "NGX:DLSS-init", ngx11);

        const uint32_t dlss_res[2][4] = {
            { 1920, 1200, 1920, 1200 },
            { 1600, 1000, 1920, 1200 }
        };
        for (int r = 0; r < 2; ++r) {
            const uint32_t rw = dlss_res[r][0], rh = dlss_res[r][1], ow = dlss_res[r][2], oh = dlss_res[r][3];
            if (r > 0) {
                clear_gtav_state();
                taa.invalidate_scene_rtv(sc.color_tex.Get());
                taa.invalidate_exposure_source(sc.exp_tex.Get());
                dlss.invalidate_exposure_source(sc.exp_tex.Get());
                sc.create(dev.Get(), rw, rh);
            }
            taa.ensure_motion_target(dev.Get(), rw, rh, false, false);
            bind_gtav_postfx_state();
            for (int f = 0; f < 3; ++f) {
                feed_camera(cam, rw, rh, ow, oh, 0.2f * static_cast<float>(f), 5.0f + 0.4f * static_cast<float>(f));
                taa.generate_motion_vectors(ctx.Get(), sc.depth_pre_srv.Get(), sc.depth_post_srv.Get(), sc.color_srv.Get(),
                                            cam, cfg, rw, rh, 16.67f, f == 0, false, false);
                drain11(iq11.Get(), "Our:Step1-MV", ours11);

                ID3D11Texture2D* ot = nullptr;
                ID3D11ShaderResourceView* os = nullptr;
                dlss.evaluate(dev.Get(), ctx.Get(), sc.color_tex.Get(), sc.depth_pre.Get(), taa.motion_tex(),
                              sc.exp_tex.Get(), rw, rh, ow, oh, DXGI_FORMAT_R16G16B16A16_FLOAT,
                              cam, cfg, f == 0, &ot, &os);
                drain11(iq11.Get(), "NGX:Step1-DLSS-eval", ngx11);

                ID3D11Texture2D* st = nullptr;
                ID3D11ShaderResourceView* ss = nullptr;
                taa.sharpen(dev.Get(), ctx.Get(), os, ow, oh, DXGI_FORMAT_R16G16B16A16_FLOAT,
                            0.15f, &st, &ss, sc.color_srv.Get(), rw, rh, 1.0f, sc.exp_tex.Get());
                if (ow == rw && oh == rh) {
                    ctx->CopyResource(sc.color_tex.Get(), st);
                } else {
                    taa.downsample_to_rtv(dev.Get(), ctx.Get(), ss, sc.color_tex.Get(), rw, rh, DXGI_FORMAT_R16G16B16A16_FLOAT);
                }
                drain11(iq11.Get(), "Our:Step1-RCAS+Deliver", ours11);
                cam.commit_frame(16.67f);
            }
        }
        clear_gtav_state();

        // STEP 2: Switch DLSS -> FSR 3.1 (1600x1000->1920x1200 -> Resize 1280x720 Native AA)
        std::printf("\n=== STEP 2: Switch DLSS -> FSR 3.1 (Direct + Resize 1600x1000->1920x1200 & 1280x720) ===\n");
        dlss.release_feature(dev.Get(), ctx.Get());
        taa.release_motion_targets();
        drain11(iq11.Get(), "NGX:DLSS-release_feature", ngx11);

        if (!interop.init(dev.Get(), ctx.Get())) { std::printf("D3D12Interop init failed!\n"); return 4; }
        ComPtr<ID3D12InfoQueue> iq12;
        ComPtr<ID3D12DebugDevice> dbg12_dev;
        interop.device12()->QueryInterface(IID_PPV_ARGS(&iq12));
        interop.device12()->QueryInterface(IID_PPV_ARGS(&dbg12_dev));
        drain11(iq11.Get(), "Our:D3D12Interop-init", ours11);
        drain12(iq12.Get(), "Our:D3D12Interop-init", ours12);

        if (!fsr3.init(interop, dll_dir)) { std::printf("FSR3 init failed!\n"); return 5; }
        drain12(iq12.Get(), "FFX:FSR3-init", ffx12);

        const uint32_t fsr_res[2][4] = {
            { 1600, 1000, 1920, 1200 },
            { 1280,  720, 1280,  720 }
        };
        for (int r = 0; r < 2; ++r) {
            const uint32_t rw = fsr_res[r][0], rh = fsr_res[r][1], ow = fsr_res[r][2], oh = fsr_res[r][3];
            if (r > 0) {
                clear_gtav_state();
                taa.invalidate_scene_rtv(sc.color_tex.Get());
                taa.invalidate_exposure_source(sc.exp_tex.Get());
                sc.create(dev.Get(), rw, rh);
            }
            fsr3.prepare_targets(dev.Get(), interop, rw, rh, ow, oh, DXGI_FORMAT_R16G16B16A16_FLOAT, true);
            drain11(iq11.Get(), "Our:Step2-FSR3-prepare", ours11);
            drain12(iq12.Get(), "FFX:Step2-FSR3-prepare", ffx12);

            bind_gtav_postfx_state();
            for (int f = 0; f < 4; ++f) {
                feed_camera(cam, rw, rh, ow, oh, 2.0f + 0.15f * static_cast<float>(f), 8.0f + 0.3f * static_cast<float>(f));
                taa.generate_motion_vectors(ctx.Get(), sc.depth_pre_srv.Get(), sc.depth_post_srv.Get(), sc.color_srv.Get(),
                                            cam, cfg, rw, rh, 16.67f, f == 0, true, false,
                                            fsr3.mv_uav(), fsr3.reactive_uav(), fsr3.depth_uav(), sc.exp_tex.Get());
                drain11(iq11.Get(), "Our:Step2-MV-direct12", ours11);

                ID3D11Texture2D* ot = nullptr;
                ID3D11ShaderResourceView* os = nullptr;
                fsr3.evaluate(dev.Get(), ctx.Get(), interop, sc.color_tex.Get(), sc.depth_pre_srv.Get(),
                              nullptr, nullptr, rw, rh, ow, oh, DXGI_FORMAT_R16G16B16A16_FLOAT,
                              cam, cfg, 16.67f, f == 0, true, true, &ot, &os);
                drain11(iq11.Get(), "FFX/Bridge:Step2-FSR3-eval11", ffx11);
                drain12(iq12.Get(), "FFX/Bridge:Step2-FSR3-eval12", ffx12);

                if (ow == rw && oh == rh) {
                    ctx->CopyResource(sc.color_tex.Get(), ot);
                } else {
                    taa.downsample_to_rtv(dev.Get(), ctx.Get(), os, sc.color_tex.Get(), rw, rh, DXGI_FORMAT_R16G16B16A16_FLOAT);
                }
                drain11(iq11.Get(), "Our:Step2-Deliver", ours11);
                cam.commit_frame(16.67f);
            }
        }
        clear_gtav_state();

        // STEP 3: Switch FSR 3.1 -> TAA (D3D12 teardown + Live Objects + TAA 1280x720 -> 1920x1200 + DSV Hazard)
        std::printf("\n=== STEP 3: Switch FSR 3.1 -> TAA (D3D12 teardown + TAA 1280x720 -> 1920x1200 + DSV Hazard) ===\n");
        fsr3.shutdown(interop);
        drain12(iq12.Get(), "FFX:Step3-fsr3-shutdown", ffx12);
        interop.shutdown();
        drain11(iq11.Get(), "Our:Step3-interop-shutdown11", ours11);
        drain12(iq12.Get(), "Our:Step3-interop-shutdown12", ours12);

        leaked_d3d12 = check_d3d12_live_objects(dbg12_dev.Get(), iq12.Get(), "AFTER fsr3.shutdown() + interop.shutdown()");
        iq12.Reset();
        dbg12_dev.Reset();

        const uint32_t taa_res[2][2] = { { 1280, 720 }, { 1920, 1200 } };
        for (int r = 0; r < 2; ++r) {
            const uint32_t rw = taa_res[r][0], rh = taa_res[r][1];
            if (r > 0) {
                clear_gtav_state();
                taa.invalidate_scene_rtv(sc.color_tex.Get());
                taa.invalidate_exposure_source(sc.exp_tex.Get());
                sc.create(dev.Get(), rw, rh);
            }
            taa.ensure_motion_target(dev.Get(), rw, rh, true, true);
            taa.ensure_taa_targets(dev.Get(), rw, rh, DXGI_FORMAT_R16G16B16A16_FLOAT);
            bind_gtav_postfx_state();
            for (int f = 0; f < 4; ++f) {
                feed_camera(cam, rw, rh, rw, rh, 4.0f + 0.1f * static_cast<float>(f), 10.0f + 0.3f * static_cast<float>(f));
                taa.generate_motion_vectors(ctx.Get(), sc.depth_pre_srv.Get(), sc.depth_post_srv.Get(), sc.color_srv.Get(),
                                            cam, cfg, rw, rh, 16.67f, f == 0, true, true,
                                            nullptr, nullptr, nullptr, sc.exp_tex.Get());
                taa.resolve(ctx.Get(), sc.color_tex.Get(), sc.color_srv.Get(), sc.depth_pre_srv.Get(), cam, cfg, f == 0);
                taa.sharpen_to_rtv(dev.Get(), ctx.Get(), taa.resolved_srv(), sc.color_tex.Get(), rw, rh,
                                   DXGI_FORMAT_R16G16B16A16_FLOAT, 0.20f);
                cam.commit_frame(16.67f);
            }
            // DSV + SRV hazard stress test
            {
                D3D11_TEXTURE2D_DESC sd2{};
                sd2.Width = rw; sd2.Height = rh; sd2.MipLevels = 1; sd2.ArraySize = 1;
                sd2.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; sd2.SampleDesc.Count = 1;
                sd2.Usage = D3D11_USAGE_DEFAULT; sd2.BindFlags = D3D11_BIND_RENDER_TARGET;
                ComPtr<ID3D11Texture2D> ft;
                ComPtr<ID3D11RenderTargetView> frtv;
                dev->CreateTexture2D(&sd2, nullptr, &ft);
                dev->CreateRenderTargetView(ft.Get(), nullptr, &frtv);
                ID3D11RenderTargetView* r0 = frtv.Get();
                ctx->OMSetRenderTargets(1, &r0, sc.depth_post_dsv.Get());
                feed_camera(cam, rw, rh, rw, rh, 5.5f, 11.0f);
                taa.generate_motion_vectors(ctx.Get(), sc.depth_pre_srv.Get(), sc.depth_post_srv.Get(), sc.color_srv.Get(),
                                            cam, cfg, rw, rh, 16.67f, false, true, true,
                                            nullptr, nullptr, nullptr, sc.exp_tex.Get());
                cam.commit_frame(16.67f);
            }
            drain11(iq11.Get(), "Our:Step3-TAA+RTV+DsvHazard", ours11);
        }
        clear_gtav_state();

        // STEP 4: Switch TAA -> Off
        std::printf("\n=== STEP 4: Switch TAA -> Off ===\n");
        taa.release_targets();
        taa.invalidate_scene_rtv(sc.color_tex.Get());
        taa.invalidate_exposure_source(sc.exp_tex.Get());
        dlss.invalidate_exposure_source(sc.exp_tex.Get());
        dlss.reset_failure_state();
        fsr3.reset_failure_state();
        drain11(iq11.Get(), "Our:Step4-Off-release", ours11);

        // STEP 5: Switch Off -> DLSS (1920x1200 DLAA + HDR LED Guard)
        std::printf("\n=== STEP 5: Switch Off -> DLSS (1920x1200 DLAA + HDR LED Guard) ===\n");
        taa.ensure_motion_target(dev.Get(), 1920, 1200, false, false);
        bind_gtav_postfx_state();
        for (int f = 0; f < 3; ++f) {
            feed_camera(cam, 1920, 1200, 1920, 1200, 6.0f + 0.1f * static_cast<float>(f), 12.0f);
            taa.generate_motion_vectors(ctx.Get(), sc.depth_pre_srv.Get(), sc.depth_post_srv.Get(), sc.color_srv.Get(),
                                        cam, cfg, 1920, 1200, 16.67f, f == 0, false, false);
            drain11(iq11.Get(), "Our:Step5-MV", ours11);

            ID3D11Texture2D* ot = nullptr;
            ID3D11ShaderResourceView* os = nullptr;
            dlss.evaluate(dev.Get(), ctx.Get(), sc.color_tex.Get(), sc.depth_pre.Get(), taa.motion_tex(),
                          sc.exp_tex.Get(), 1920, 1200, 1920, 1200, DXGI_FORMAT_R16G16B16A16_FLOAT,
                          cam, cfg, f == 0, &ot, &os);
            drain11(iq11.Get(), "NGX:Step5-DLSS-eval", ngx11);

            ID3D11Texture2D* st = nullptr;
            ID3D11ShaderResourceView* ss = nullptr;
            taa.sharpen(dev.Get(), ctx.Get(), os, 1920, 1200, DXGI_FORMAT_R16G16B16A16_FLOAT,
                        0.15f, &st, &ss, sc.color_srv.Get(), 1920, 1200, 1.0f, sc.exp_tex.Get());
            ctx->CopyResource(sc.color_tex.Get(), st);
            drain11(iq11.Get(), "Our:Step5-RCAS+Copy", ours11);
            cam.commit_frame(16.67f);
        }
        clear_gtav_state();

        // STEP 6: Full shutdown() of ALL backends + scene teardown
        std::printf("\n=== STEP 6: Full shutdown() of DLSS, FSR3, D3D12Interop, TAA ===\n");
        dlss.shutdown(dev.Get(), ctx.Get());
        drain11(iq11.Get(), "NGX:Step6-dlss-shutdown", ngx11);
        fsr3.shutdown(interop);
        interop.shutdown();
        taa.shutdown();
        sc.reset();
        ctx->ClearState();
        ctx->Flush();
        drain11(iq11.Get(), "Our:Step6-full-shutdown", ours11);
    }

    // D3D11 ReportLiveDeviceObjects (DETAIL | IGNORE_INTERNAL) after full shutdown()
    std::printf("\n=== D3D11 ReportLiveDeviceObjects (DETAIL | IGNORE_INTERNAL) [AFTER FULL shutdown()] ===\n");
    if (dbg11 && iq11) {
        iq11->ClearStoredMessages();
        dbg11->ReportLiveDeviceObjects(D3D11_RLDO_DETAIL | D3D11_RLDO_IGNORE_INTERNAL);
        const UINT64 n = iq11->GetNumStoredMessagesAllowedByRetrievalFilter();
        for (UINT64 i = 0; i < n; ++i) {
            SIZE_T len = 0;
            iq11->GetMessage(i, nullptr, &len);
            if (!len) continue;
            std::vector<uint8_t> buf(len);
            auto* m = reinterpret_cast<D3D11_MESSAGE*>(buf.data());
            if (SUCCEEDED(iq11->GetMessage(i, m, &len)) && m->pDescription) {
                std::printf("  [D3D11-LIVE] %s\n", m->pDescription);
                if (std::strstr(m->pDescription, "Refcount: ") &&
                    !std::strstr(m->pDescription, "Live ID3D11Device") &&
                    !std::strstr(m->pDescription, "Live ID3D11Context")) {
                    leaked_d3d11++;
                }
            }
        }
        iq11->ClearStoredMessages();
        std::printf("  -> D3D11 leaked non-device objects: %d\n", leaked_d3d11);
    }

    std::printf("\n=== FINAL DEBUG LAYER ATTRIBUTION SUMMARY (DLSS -> FSR3 -> TAA -> Off -> DLSS) ===\n");
    std::printf("  [OUR CODE / BRIDGE] D3D11: CORRUPT=%d  ERROR=%d  WARNING=%d  (INFO=%d)\n",
                ours11.corrupt, ours11.errors, ours11.warns, ours11.infos);
    std::printf("  [OUR CODE / BRIDGE] D3D12: CORRUPT=%d  ERROR=%d  WARNING=%d  (INFO=%d)\n",
                ours12.corrupt, ours12.errors, ours12.warns, ours12.infos);
    std::printf("  [VENDOR NGX / DLSS] D3D11: CORRUPT=%d  ERROR=%d  WARNING=%d  (INFO=%d)\n",
                ngx11.corrupt, ngx11.errors, ngx11.warns, ngx11.infos);
    std::printf("  [VENDOR FFX / FSR3] D3D11: CORRUPT=%d  ERROR=%d  WARNING=%d  (INFO=%d)\n",
                ffx11.corrupt, ffx11.errors, ffx11.warns, ffx11.infos);
    std::printf("  [VENDOR FFX / FSR3] D3D12: CORRUPT=%d  ERROR=%d  WARNING=%d  (INFO=%d)\n",
                ffx12.corrupt, ffx12.errors, ffx12.warns, ffx12.infos);
    std::printf("  [COM LEAK CHECK]    D3D11=%d  D3D12=%d\n", leaked_d3d11, leaked_d3d12);

    iq11.Reset();
    dbg11.Reset();
    ctx.Reset();
    dev.Reset();
    if (d3d12_mod) FreeLibrary(d3d12_mod);
    if (com_init) CoUninitialize();

    const int total_issues = ours11.severe_total() + ours12.severe_total() +
                             ngx11.severe_total() + ffx11.severe_total() + ffx12.severe_total() +
                             leaked_d3d11 + leaked_d3d12;
    return (total_issues == 0) ? 0 : 10;
}
