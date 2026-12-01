#include "backend_taa.h"
#include "generated/motion_vectors_cs.h"
#include "generated/taa_resolve_cs.h"
#include "generated/rcas_sharpen_cs.h"
#include "generated/downsample_copy_cs.h"
#include "generated/fullscreen_vs.h"
#include "generated/rcas_sharpen_ps.h"
#include "generated/downsample_copy_ps.h"

namespace gtav_up {

namespace {

thread_local uint32_t             g_state_guard_depth = 0;
thread_local ID3D11DeviceContext* g_state_guard_ctx   = nullptr;

} // namespace

D3D11GraphicsGuard::D3D11GraphicsGuard(ID3D11DeviceContext* c) : ctx(c), om_cs_guard(c) {
    if (!ctx) return;
    ctx->VSGetShader(&vs, nullptr, nullptr);
    ctx->PSGetShader(&ps, nullptr, nullptr);
    ctx->GSGetShader(&gs, nullptr, nullptr);
    ctx->HSGetShader(&hs, nullptr, nullptr);
    ctx->DSGetShader(&ds, nullptr, nullptr);
    ctx->HSSetShader(nullptr, nullptr, 0);
    ctx->DSSetShader(nullptr, nullptr, 0);
    ctx->IAGetInputLayout(&il);
    ctx->IAGetPrimitiveTopology(&topo);
    ctx->RSGetState(&rs);
    ctx->RSGetViewports(&num_vp, vps);
    ctx->RSGetScissorRects(&num_sc, scs);
    ctx->OMGetBlendState(&bs, blend_factor, &sample_mask);
    ctx->OMGetDepthStencilState(&dss, &stencil_ref);

    ID3D11ShaderResourceView* srvs[16] = {};
    ctx->PSGetShaderResources(0, 16, srvs);
    for (int i = 0; i < 16; ++i) ps_srvs[i].Attach(srvs[i]);

    ID3D11Buffer* cbs[14] = {};
    ctx->PSGetConstantBuffers(0, 14, cbs);
    for (int i = 0; i < 14; ++i) ps_cbs[i].Attach(cbs[i]);

    ID3D11SamplerState* smps[16] = {};
    ctx->PSGetSamplers(0, 16, smps);
    for (int i = 0; i < 16; ++i) ps_smps[i].Attach(smps[i]);

    // Unbind all 16 PS SRV slots to prevent RTV/SRV hazard on any slot
    ID3D11ShaderResourceView* null_srvs[16] = {};
    ctx->PSSetShaderResources(0, 16, null_srvs);
}

D3D11GraphicsGuard::~D3D11GraphicsGuard() {
    if (!ctx) return;
    // Unbind our RTV before restoring PS SRVs
    ID3D11RenderTargetView* null_rtv = nullptr;
    ctx->OMSetRenderTargets(1, &null_rtv, nullptr);

    ID3D11ShaderResourceView* srvs[16] = {};
    for (int i = 0; i < 16; ++i) srvs[i] = ps_srvs[i].Get();
    ctx->PSSetShaderResources(0, 16, srvs);

    ID3D11Buffer* cbs[14] = {};
    for (int i = 0; i < 14; ++i) cbs[i] = ps_cbs[i].Get();
    ctx->PSSetConstantBuffers(0, 14, cbs);

    ID3D11SamplerState* smps[16] = {};
    for (int i = 0; i < 16; ++i) smps[i] = ps_smps[i].Get();
    ctx->PSSetSamplers(0, 16, smps);

    ctx->OMSetBlendState(bs.Get(), blend_factor, sample_mask);
    ctx->OMSetDepthStencilState(dss.Get(), stencil_ref);
    ctx->RSSetState(rs.Get());
    ctx->RSSetViewports(num_vp, num_vp ? vps : nullptr);
    ctx->RSSetScissorRects(num_sc, num_sc ? scs : nullptr);
    ctx->IASetInputLayout(il.Get());
    ctx->IASetPrimitiveTopology(topo);
    ctx->DSSetShader(ds.Get(), nullptr, 0);
    ctx->HSSetShader(hs.Get(), nullptr, 0);
    ctx->GSSetShader(gs.Get(), nullptr, 0);
    ctx->PSSetShader(ps.Get(), nullptr, 0);
    ctx->VSSetShader(vs.Get(), nullptr, 0);
}

D3D11StateGuard::D3D11StateGuard(ID3D11DeviceContext* c) : ctx(c) {
    if (!ctx) return;
    if (g_state_guard_depth > 0 && g_state_guard_ctx == ctx) {
        g_state_guard_depth++;
        pushed_depth = true;
        owns_state   = false;
        return;
    }
    if (g_state_guard_depth == 0) {
        g_state_guard_ctx   = ctx;
        g_state_guard_depth = 1;
        pushed_depth        = true;
    }
    owns_state = true;
    ctx->CSGetShader(&cs, nullptr, nullptr);
    ID3D11ShaderResourceView* s[16] = {};
    ctx->CSGetShaderResources(0, 16, s);
    for (int i = 0; i < 16; ++i) srvs[i].Attach(s[i]);

    ID3D11UnorderedAccessView* u[8] = {};
    ctx->CSGetUnorderedAccessViews(0, 8, u);
    for (int i = 0; i < 8; ++i) uavs[i].Attach(u[i]);

    ID3D11Buffer* b[14] = {};
    ctx->CSGetConstantBuffers(0, 14, b);
    for (int i = 0; i < 14; ++i) cbs[i].Attach(b[i]);

    ID3D11SamplerState* smp[16] = {};
    ctx->CSGetSamplers(0, 16, smp);
    for (int i = 0; i < 16; ++i) samplers[i].Attach(smp[i]);

    ID3D11RenderTargetView* r[8] = {};
    ID3D11DepthStencilView* d = nullptr;
    ctx->OMGetRenderTargets(8, r, &d);
    for (int i = 0; i < 8; ++i) rtvs[i].Attach(r[i]);
    dsv.Attach(d);

    ID3D11RenderTargetView* null_rtvs[8] = {};
    ctx->OMSetRenderTargets(8, null_rtvs, nullptr);
    ID3D11UnorderedAccessView* null_uavs[8] = {};
    ctx->CSSetUnorderedAccessViews(0, 8, null_uavs, nullptr);
}

D3D11StateGuard::~D3D11StateGuard() {
    if (!ctx) return;
    if (pushed_depth && g_state_guard_depth > 0) {
        --g_state_guard_depth;
        if (g_state_guard_depth == 0) {
            g_state_guard_ctx = nullptr;
        }
    }

    if (!owns_state) {
        // Unbind all 8 CS UAVs and 16 CS SRVs so nested passes (including DLSS Transformer Preset J/K/L/M
        // which can bind u3..u7) never cause D3D11 UAV->SRV hazards on subsequent RCAS passes
        ID3D11UnorderedAccessView* null_uav[8]  = {};
        ID3D11ShaderResourceView*  null_srv[16] = {};
        ctx->CSSetUnorderedAccessViews(0, 8, null_uav, nullptr);
        ctx->CSSetShaderResources(0, 16, null_srv);
        return;
    }

    ID3D11UnorderedAccessView* null_uav[8]  = {};
    ID3D11ShaderResourceView*  null_srv[16] = {};
    ctx->CSSetUnorderedAccessViews(0, 8, null_uav, nullptr);
    ctx->CSSetShaderResources(0, 16, null_srv);

    ID3D11RenderTargetView* r[8] = {};
    for (int i = 0; i < 8; ++i) r[i] = rtvs[i].Get();
    ctx->OMSetRenderTargets(8, r, dsv.Get());

    ID3D11ShaderResourceView* s[16] = {};
    for (int i = 0; i < 16; ++i) s[i] = srvs[i].Get();
    ID3D11UnorderedAccessView* u[8] = {};
    for (int i = 0; i < 8; ++i) u[i] = uavs[i].Get();
    ID3D11Buffer* b[14] = {};
    for (int i = 0; i < 14; ++i) b[i] = cbs[i].Get();
    ID3D11SamplerState* smp[16] = {};
    for (int i = 0; i < 16; ++i) smp[i] = samplers[i].Get();

    ctx->CSSetShader(cs.Get(), nullptr, 0);
    ctx->CSSetShaderResources(0, 16, s);
    ctx->CSSetUnorderedAccessViews(0, 8, u, nullptr);
    ctx->CSSetConstantBuffers(0, 14, b);
    ctx->CSSetSamplers(0, 16, smp);
}

struct alignas(16) MotionCB {
    float cur_clip_to_prev_clip[16];
    float cur_clip_to_cam_rel_world[16];
    float render_size[2];
    float inv_render_size[2];
    float jitter_px[2];
    float prev_jitter_px[2];
    float objects_uv_bounds[4];
    uint32_t reset;
    uint32_t object_count;
    uint32_t reactive_enabled;
    uint32_t has_pre_glass_depth;
    uint32_t copy_depth;
    uint32_t disocc_enabled;
    uint32_t has_prev_depth;
    float    disocc_sensitivity;
};
static_assert(sizeof(MotionCB) == 208, "MotionCB must match HLSL MotionParams");

struct alignas(16) ObjectsCB {
    MovingObjectGPU objects[CameraTracker::kMaxMovingObjectsGPU];
};
static_assert(sizeof(ObjectsCB) == 32u * sizeof(MovingObjectGPU), "ObjectsCB must match HLSL g_Objects[32]");

struct alignas(16) TaaCB {
    float render_size[2];
    float inv_render_size[2];
    float jitter_px[2];
    float strength;
    float anti_ghost;
    float anti_flicker;
    uint32_t reset;
    uint32_t debug_view;
    uint32_t aux_flags;
};
static_assert(sizeof(TaaCB) == 48, "TaaCB must match HLSL TaaParams");

struct alignas(16) SharpenCB {
    uint32_t size[2];
    float sharpness;
    float hdr_restore;
    uint32_t render_size[2];
    uint32_t has_exposure;
    float pad;
};
static_assert(sizeof(SharpenCB) == 32, "SharpenCB must match HLSL SharpenParams");

struct alignas(16) DownsampleCB {
    uint32_t dst_size[2];
    float inv_dst_size[2];
};

DXGI_FORMAT BackendTAA::to_uav_compatible_format(DXGI_FORMAT fmt) {
    switch (fmt) {
        case DXGI_FORMAT_R32G32B32A32_TYPELESS:
        case DXGI_FORMAT_R32G32B32A32_FLOAT:   return DXGI_FORMAT_R32G32B32A32_FLOAT;
        case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        case DXGI_FORMAT_R16G16B16A16_FLOAT:   return DXGI_FORMAT_R16G16B16A16_FLOAT;
        case DXGI_FORMAT_R16G16B16A16_UNORM:   return DXGI_FORMAT_R16G16B16A16_UNORM;
        case DXGI_FORMAT_R11G11B10_FLOAT:      return DXGI_FORMAT_R11G11B10_FLOAT;
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        case DXGI_FORMAT_R10G10B10A2_UNORM:    return DXGI_FORMAT_R10G10B10A2_UNORM;
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_R8G8B8A8_UNORM:       return DXGI_FORMAT_R8G8B8A8_UNORM;
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8A8_UNORM:       return DXGI_FORMAT_B8G8R8A8_UNORM;
        default:                               return DXGI_FORMAT_R16G16B16A16_FLOAT;
    }
}

DXGI_FORMAT BackendTAA::to_rtv_compatible_format(DXGI_FORMAT fmt) {
    switch (fmt) {
        case DXGI_FORMAT_R32G32B32A32_TYPELESS: return DXGI_FORMAT_R32G32B32A32_FLOAT;
        case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:  return DXGI_FORMAT_R10G10B10A2_UNORM;
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:     return DXGI_FORMAT_R8G8B8A8_UNORM;
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:     return DXGI_FORMAT_B8G8R8A8_UNORM;
        default:                                return fmt; // Preserve _SRGB and concrete native formats
    }
}

bool BackendTAA::is_hdr_format(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
        case DXGI_FORMAT_R32G32B32A32_FLOAT:
        case DXGI_FORMAT_R32G32B32A32_TYPELESS:
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
        case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        case DXGI_FORMAT_R11G11B10_FLOAT:
        case DXGI_FORMAT_R10G10B10A2_UNORM:
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:
            return true;
        default:
            return false;
    }
}

static bool is_typeless_format(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
        case DXGI_FORMAT_R32G32B32A32_TYPELESS:
        case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:
            return true;
        default:
            return false;
    }
}

static DXGI_FORMAT format_copy_family(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
        case DXGI_FORMAT_R32G32B32A32_TYPELESS:
        case DXGI_FORMAT_R32G32B32A32_FLOAT:
            return DXGI_FORMAT_R32G32B32A32_TYPELESS;
        case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
        case DXGI_FORMAT_R16G16B16A16_UNORM:
            return DXGI_FORMAT_R16G16B16A16_TYPELESS;
        case DXGI_FORMAT_R11G11B10_FLOAT:
            return DXGI_FORMAT_R11G11B10_FLOAT;
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        case DXGI_FORMAT_R10G10B10A2_UNORM:
            return DXGI_FORMAT_R10G10B10A2_TYPELESS;
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
            return DXGI_FORMAT_R8G8B8A8_TYPELESS;
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
            return DXGI_FORMAT_B8G8R8A8_TYPELESS;
        default:
            return fmt;
    }
}

bool BackendTAA::is_copy_compatible_format(DXGI_FORMAT a, DXGI_FORMAT b) noexcept {
    if (a == b) return true;
    const DXGI_FORMAT fa = format_copy_family(a);
    const DXGI_FORMAT fb = format_copy_family(b);
    if (fa == DXGI_FORMAT_UNKNOWN || fa != fb)
        return false;
    // Allow raw CopyResource only when one side is TYPELESS, or between identical-bit-layout UNORM/UNORM_SRGB.
    // Never bit-copy FLOAT <-> UNORM (e.g. R16G16B16A16_FLOAT vs R16G16B16A16_UNORM).
    if (is_typeless_format(a) || is_typeless_format(b))
        return true;
    return (fa == DXGI_FORMAT_R8G8B8A8_TYPELESS || fa == DXGI_FORMAT_B8G8R8A8_TYPELESS);
}

DXGI_FORMAT BackendTAA::to_depth_srv_format(DXGI_FORMAT fmt) {
    switch (fmt) {
        case DXGI_FORMAT_R32G8X24_TYPELESS:
        case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
        case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
            return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
        case DXGI_FORMAT_R32_TYPELESS:
        case DXGI_FORMAT_D32_FLOAT:
        case DXGI_FORMAT_R32_FLOAT:
            return DXGI_FORMAT_R32_FLOAT;
        case DXGI_FORMAT_R24G8_TYPELESS:
        case DXGI_FORMAT_D24_UNORM_S8_UINT:
        case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
            return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
        case DXGI_FORMAT_R16_TYPELESS:
        case DXGI_FORMAT_D16_UNORM:
        case DXGI_FORMAT_R16_UNORM:
            return DXGI_FORMAT_R16_UNORM;
        default:
            return DXGI_FORMAT_UNKNOWN;
    }
}

bool BackendTAA::init(ID3D11Device* dev) {
    if (ready_) return true;
    if (!dev) return false;

    if (dev->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0) {
        log_error("TAA requires D3D11 feature level 11_0+ (Shader Model 5.0).");
        return false;
    }

    if (FAILED(dev->CreateComputeShader(g_MotionVectorsCS, sizeof(g_MotionVectorsCS), nullptr, &motion_cs_)) ||
        FAILED(dev->CreateComputeShader(g_TaaResolveCS, sizeof(g_TaaResolveCS), nullptr, &taa_cs_)) ||
        FAILED(dev->CreateComputeShader(g_RcasSharpenCS, sizeof(g_RcasSharpenCS), nullptr, &sharpen_cs_)) ||
        FAILED(dev->CreateComputeShader(g_DownsampleCopyCS, sizeof(g_DownsampleCopyCS), nullptr, &downsample_cs_))) {
        log_error("Failed to create TAA/Motion/Sharpen/Downsample compute shaders.");
        return false;
    }

    // Optional direct-to-RTV fullscreen PS passes (gracefully falls back to CS+CopyResource if creation fails)
    if (SUCCEEDED(dev->CreateVertexShader(g_FullscreenVS, sizeof(g_FullscreenVS), nullptr, &fullscreen_vs_)) &&
        SUCCEEDED(dev->CreatePixelShader(g_RcasSharpenPS, sizeof(g_RcasSharpenPS), nullptr, &sharpen_ps_)) &&
        SUCCEEDED(dev->CreatePixelShader(g_DownsampleCopyPS, sizeof(g_DownsampleCopyPS), nullptr, &downsample_ps_))) {
        D3D11_RASTERIZER_DESC rsd{};
        rsd.FillMode        = D3D11_FILL_SOLID;
        rsd.CullMode        = D3D11_CULL_NONE;
        rsd.DepthClipEnable = FALSE;
        rsd.ScissorEnable   = FALSE;
        dev->CreateRasterizerState(&rsd, &rs_nocull_);

        D3D11_BLEND_DESC bsd{};
        bsd.RenderTarget[0].BlendEnable           = FALSE;
        // Preserve GTA V's scene_tex alpha channel (write RGB only) so upscaler output alpha never clobbers post-FX
        bsd.RenderTarget[0].RenderTargetWriteMask =
            D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
        dev->CreateBlendState(&bsd, &bs_opaque_);

        D3D11_DEPTH_STENCIL_DESC dsd{};
        dsd.DepthEnable   = FALSE;
        dsd.StencilEnable = FALSE;
        dev->CreateDepthStencilState(&dsd, &ds_disabled_);
    }

    D3D11_SAMPLER_DESC sdesc{};
    sdesc.Filter         = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sdesc.AddressU       = D3D11_TEXTURE_ADDRESS_CLAMP;
    sdesc.AddressV       = D3D11_TEXTURE_ADDRESS_CLAMP;
    sdesc.AddressW       = D3D11_TEXTURE_ADDRESS_CLAMP;
    sdesc.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sdesc.MaxLOD         = D3D11_FLOAT32_MAX;
    if (FAILED(dev->CreateSamplerState(&sdesc, &linear_clamp_)))
        return false;

    auto make_cb = [&](UINT size, ComPtr<ID3D11Buffer>& out) {
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth      = size;
        bd.Usage          = D3D11_USAGE_DYNAMIC;
        bd.BindFlags      = D3D11_BIND_CONSTANT_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        return SUCCEEDED(dev->CreateBuffer(&bd, nullptr, &out));
    };

    if (!make_cb(sizeof(MotionCB), cb_motion_) ||
        !make_cb(sizeof(ObjectsCB), cb_objects_) ||
        !make_cb(sizeof(TaaCB), cb_taa_) ||
        !make_cb(sizeof(SharpenCB), cb_sharpen_) ||
        !make_cb(sizeof(DownsampleCB), cb_down_)) {
        log_error("Failed to create TAA constant buffers.");
        return false;
    }

    ready_ = true;
    return true;
}

void BackendTAA::release_motion_targets() {
    motion_uav_.Reset(); motion_srv_.Reset(); motion_tex_.Reset();
    reactive_uav_.Reset(); reactive_srv_.Reset(); reactive_tex_.Reset();
    disocc_uav_.Reset(); disocc_srv_.Reset(); disocc_tex_.Reset();
    for (int i = 0; i < 2; ++i) {
        depth_hist_uav_[i].Reset();
        depth_hist_srv_[i].Reset();
        depth_hist_tex_[i].Reset();
    }
    depth_write_idx_  = 0;
    depth_hist_valid_ = false;
    motion_w_ = motion_h_ = 0;
}

void BackendTAA::release_taa_color_targets() {
    for (int i = 0; i < 2; ++i) {
        taa_uav_[i].Reset();
        taa_srv_[i].Reset();
        taa_tex_[i].Reset();
    }
    taa_write_idx_ = 0;
    taa_last_out_  = 0;
    taa_history_valid_ = false;
    last_debug_view_ = TaaDebugView::Off;
    render_w_ = render_h_ = 0;
    color_fmt_ = DXGI_FORMAT_UNKNOWN;
}

void BackendTAA::release_sharpen_target() {
    sharp_uav_.Reset(); sharp_srv_.Reset(); sharp_tex_.Reset();
    sharp_w_ = sharp_h_ = 0;
    sharp_fmt_ = DXGI_FORMAT_UNKNOWN;
}

void BackendTAA::release_downsample_target() {
    down_uav_.Reset(); down_tex_.Reset();
    down_w_ = down_h_ = 0;
    down_fmt_ = DXGI_FORMAT_UNKNOWN;
}

void BackendTAA::release_scene_rtv_cache() {
    for (auto& c : scene_rtv_cache_) {
        c.rtv.Reset();
        c.src = nullptr;
        c.w   = 0;
        c.h   = 0;
        c.fmt = DXGI_FORMAT_UNKNOWN;
    }
    scene_rtv_next_ = 0;
}

void BackendTAA::invalidate_scene_rtv(ID3D11Resource* res) {
    if (!res) return;
    for (auto& c : scene_rtv_cache_) {
        if (static_cast<ID3D11Resource*>(c.src) == res) {
            c.rtv.Reset();
            c.src = nullptr;
            c.w   = 0;
            c.h   = 0;
            c.fmt = DXGI_FORMAT_UNKNOWN;
        }
    }
}

void BackendTAA::invalidate_exposure_source(ID3D11Resource* res) {
    if (res && static_cast<ID3D11Resource*>(exp_src_cached_.Get()) == res) {
        exp_src_srv_.Reset();
        exp_src_cached_.Reset();
    }
}

void BackendTAA::release_targets() {
    release_motion_targets();
    release_taa_color_targets();
    release_sharpen_target();
    release_downsample_target();
    release_scene_rtv_cache();
    exp_src_srv_.Reset();
    exp_src_cached_.Reset();
}

void BackendTAA::shutdown() {
    release_targets();
    cb_down_.Reset();
    cb_sharpen_.Reset();
    cb_taa_.Reset();
    cb_objects_.Reset();
    cb_motion_.Reset();
    linear_clamp_.Reset();
    ds_disabled_.Reset();
    bs_opaque_.Reset();
    rs_nocull_.Reset();
    downsample_ps_.Reset();
    sharpen_ps_.Reset();
    fullscreen_vs_.Reset();
    downsample_cs_.Reset();
    sharpen_cs_.Reset();
    taa_cs_.Reset();
    motion_cs_.Reset();
    ready_ = false;
}

bool BackendTAA::ensure_motion_target(ID3D11Device* dev, uint32_t render_w, uint32_t render_h,
                                      bool need_reactive, bool need_disocc) {
    if (!dev || render_w == 0 || render_h == 0) return false;
    bool size_match = (motion_w_ == render_w && motion_h_ == render_h && motion_tex_);
    if (!size_match) {
        release_motion_targets();

        D3D11_TEXTURE2D_DESC td{};
        td.Width            = render_w;
        td.Height           = render_h;
        td.MipLevels        = 1;
        td.ArraySize        = 1;
        td.Format           = DXGI_FORMAT_R16G16_FLOAT;
        td.SampleDesc.Count = 1;
        td.Usage            = D3D11_USAGE_DEFAULT;
        td.BindFlags        = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;

        if (FAILED(dev->CreateTexture2D(&td, nullptr, &motion_tex_)) ||
            FAILED(dev->CreateShaderResourceView(motion_tex_.Get(), nullptr, &motion_srv_)) ||
            FAILED(dev->CreateUnorderedAccessView(motion_tex_.Get(), nullptr, &motion_uav_))) {
            release_motion_targets();
            return false;
        }
        motion_w_ = render_w;
        motion_h_ = render_h;
    }

    if (need_reactive) {
        if (!reactive_tex_) {
            D3D11_TEXTURE2D_DESC rtd{};
            rtd.Width            = render_w;
            rtd.Height           = render_h;
            rtd.MipLevels        = 1;
            rtd.ArraySize        = 1;
            rtd.Format           = DXGI_FORMAT_R8_UNORM;
            rtd.SampleDesc.Count = 1;
            rtd.Usage            = D3D11_USAGE_DEFAULT;
            rtd.BindFlags        = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;

            if (FAILED(dev->CreateTexture2D(&rtd, nullptr, &reactive_tex_)) ||
                FAILED(dev->CreateShaderResourceView(reactive_tex_.Get(), nullptr, &reactive_srv_)) ||
                FAILED(dev->CreateUnorderedAccessView(reactive_tex_.Get(), nullptr, &reactive_uav_))) {
                reactive_uav_.Reset(); reactive_srv_.Reset(); reactive_tex_.Reset();
            }
        }
    } else if (reactive_tex_) {
        reactive_uav_.Reset(); reactive_srv_.Reset(); reactive_tex_.Reset();
    }

    if (need_disocc) {
        if (!disocc_tex_ || !depth_hist_tex_[0] || !depth_hist_tex_[1]) {
            disocc_uav_.Reset(); disocc_srv_.Reset(); disocc_tex_.Reset();
            for (int i = 0; i < 2; ++i) {
                depth_hist_uav_[i].Reset(); depth_hist_srv_[i].Reset(); depth_hist_tex_[i].Reset();
            }
            D3D11_TEXTURE2D_DESC dtd{};
            dtd.Width            = render_w;
            dtd.Height           = render_h;
            dtd.MipLevels        = 1;
            dtd.ArraySize        = 1;
            dtd.Format           = DXGI_FORMAT_R8_UNORM;
            dtd.SampleDesc.Count = 1;
            dtd.Usage            = D3D11_USAGE_DEFAULT;
            dtd.BindFlags        = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
            bool ok = SUCCEEDED(dev->CreateTexture2D(&dtd, nullptr, &disocc_tex_)) &&
                      SUCCEEDED(dev->CreateShaderResourceView(disocc_tex_.Get(), nullptr, &disocc_srv_)) &&
                      SUCCEEDED(dev->CreateUnorderedAccessView(disocc_tex_.Get(), nullptr, &disocc_uav_));

            dtd.Format = DXGI_FORMAT_R32_FLOAT;
            for (int i = 0; i < 2 && ok; ++i) {
                ok = SUCCEEDED(dev->CreateTexture2D(&dtd, nullptr, &depth_hist_tex_[i])) &&
                     SUCCEEDED(dev->CreateShaderResourceView(depth_hist_tex_[i].Get(), nullptr, &depth_hist_srv_[i])) &&
                     SUCCEEDED(dev->CreateUnorderedAccessView(depth_hist_tex_[i].Get(), nullptr, &depth_hist_uav_[i]));
            }
            if (!ok) {
                disocc_uav_.Reset(); disocc_srv_.Reset(); disocc_tex_.Reset();
                for (int i = 0; i < 2; ++i) {
                    depth_hist_uav_[i].Reset(); depth_hist_srv_[i].Reset(); depth_hist_tex_[i].Reset();
                }
            }
            depth_write_idx_  = 0;
            depth_hist_valid_ = false;
        }
    } else if (disocc_tex_ || depth_hist_tex_[0]) {
        disocc_uav_.Reset(); disocc_srv_.Reset(); disocc_tex_.Reset();
        for (int i = 0; i < 2; ++i) {
            depth_hist_uav_[i].Reset(); depth_hist_srv_[i].Reset(); depth_hist_tex_[i].Reset();
        }
        depth_write_idx_  = 0;
        depth_hist_valid_ = false;
    }

    return true;
}

bool BackendTAA::ensure_taa_targets(ID3D11Device* dev, uint32_t render_w, uint32_t render_h, DXGI_FORMAT color_fmt) {
    if (!dev || render_w == 0 || render_h == 0) return false;
    DXGI_FORMAT uav_fmt = to_uav_compatible_format(color_fmt);
    if (render_w_ == render_w && render_h_ == render_h && color_fmt_ == uav_fmt &&
        taa_tex_[0] && taa_tex_[1]) {
        return true;
    }

    release_taa_color_targets();

    D3D11_TEXTURE2D_DESC td{};
    td.Width            = render_w;
    td.Height           = render_h;
    td.MipLevels        = 1;
    td.ArraySize        = 1;
    td.Format           = uav_fmt;
    td.SampleDesc.Count = 1;
    td.Usage            = D3D11_USAGE_DEFAULT;
    td.BindFlags        = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;

    for (int i = 0; i < 2; ++i) {
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &taa_tex_[i])) ||
            FAILED(dev->CreateShaderResourceView(taa_tex_[i].Get(), nullptr, &taa_srv_[i])) ||
            FAILED(dev->CreateUnorderedAccessView(taa_tex_[i].Get(), nullptr, &taa_uav_[i]))) {
            release_taa_color_targets();
            return false;
        }
    }

    taa_write_idx_ = 0;
    taa_last_out_  = 0;
    render_w_      = render_w;
    render_h_      = render_h;
    color_fmt_     = uav_fmt;
    return true;
}

bool BackendTAA::generate_motion_vectors(
    ID3D11DeviceContext* ctx,
    ID3D11ShaderResourceView* depth_srv,
    ID3D11ShaderResourceView* post_alpha_depth_srv,
    ID3D11ShaderResourceView* scene_srv,
    const CameraTracker& cam,
    const Config& cfg,
    uint32_t render_w, uint32_t render_h,
    float frame_time_ms,
    bool reset,
    bool compute_reactive,
    bool compute_disocc,
    ID3D11UnorderedAccessView* override_mv_uav,
    ID3D11UnorderedAccessView* override_reactive_uav,
    ID3D11UnorderedAccessView* override_depth_uav,
    ID3D11Texture2D* exposure_tex) {

    ID3D11UnorderedAccessView* mv_uav = override_mv_uav ? override_mv_uav : motion_uav_.Get();
    if (!ready_ || !ctx || !mv_uav || !depth_srv || render_w == 0 || render_h == 0) return false;

    if (cfg.glass_depth != last_glass_depth_) {
        depth_hist_valid_ = false;
        last_glass_depth_ = cfg.glass_depth;
    }

    uint32_t obj_count = 0;
    float union_uv[4] = { 1.0f, 1.0f, 0.0f, 0.0f };
    if (cfg.vehicle_mv && !reset && cam.has_previous()) {
        MovingObjectGPU local_objs[CameraTracker::kMaxMovingObjectsGPU];
        obj_count = cam.build_moving_objects(local_objs, union_uv, frame_time_ms);
        if (obj_count > 0) {
            D3D11_MAPPED_SUBRESOURCE om{};
            if (SUCCEEDED(ctx->Map(cb_objects_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &om))) {
                std::memcpy(om.pData, local_objs, static_cast<size_t>(obj_count) * sizeof(MovingObjectGPU));
                ctx->Unmap(cb_objects_.Get(), 0);
            } else {
                obj_count = 0;
            }
        }
    }

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(ctx->Map(cb_motion_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
        return false;

    auto* cb = static_cast<MotionCB*>(mapped.pData);
    Mat4d cur_to_prev{};
    if (cam.has_previous()) {
        cur_to_prev = mul_mat4(cam.current().inv_view_proj, cam.previous().view_proj);
    } else {
        for (int i = 0; i < 4; ++i) cur_to_prev.at(i, i) = 1.0;
    }
    cur_to_prev.to_float(cb->cur_clip_to_prev_clip);

    // Double-precision CurInvVP * T(-camPosCur) so large +/-4000m world coords cancel in double!
    Mat4d neg_cam{};
    neg_cam.at(0, 0) = 1.0; neg_cam.at(1, 1) = 1.0; neg_cam.at(2, 2) = 1.0; neg_cam.at(3, 3) = 1.0;
    neg_cam.at(3, 0) = -cam.current().cam_pos[0];
    neg_cam.at(3, 1) = -cam.current().cam_pos[1];
    neg_cam.at(3, 2) = -cam.current().cam_pos[2];
    Mat4d cur_to_rel = mul_mat4(cam.current().inv_view_proj, neg_cam);
    cur_to_rel.to_float(cb->cur_clip_to_cam_rel_world);

    const uint32_t cur_d_idx  = depth_write_idx_;
    const uint32_t prev_d_idx = 1u - cur_d_idx;

    ID3D11UnorderedAccessView* react_uav = override_reactive_uav ? override_reactive_uav : reactive_uav_.Get();
    const bool reactive_on   = compute_reactive && (react_uav != nullptr) && (scene_srv != nullptr);
    const bool has_pre_glass = (post_alpha_depth_srv != nullptr && post_alpha_depth_srv != depth_srv);
    const bool disocc_on     = compute_disocc && (disocc_uav_ != nullptr) && (depth_hist_uav_[cur_d_idx] != nullptr) && (override_depth_uav == nullptr);
    const bool has_prev_d    = disocc_on && depth_hist_valid_ && !reset && cam.has_previous() && (depth_hist_srv_[prev_d_idx] != nullptr);
    ID3D11UnorderedAccessView* depth_uav = override_depth_uav ? override_depth_uav : (disocc_on ? depth_hist_uav_[cur_d_idx].Get() : nullptr);

    ID3D11ShaderResourceView* exp_srv = nullptr;
    if (reactive_on && exposure_tex) {
        if (exp_src_cached_.Get() == exposure_tex && exp_src_srv_) {
            exp_srv = exp_src_srv_.Get();
        } else {
            ComPtr<ID3D11Device> dev;
            ctx->GetDevice(&dev);
            if (dev) {
                exp_srv = get_or_create_exposure_srv(dev.Get(), exposure_tex);
            }
        }
    }

    cb->render_size[0]       = static_cast<float>(render_w);
    cb->render_size[1]       = static_cast<float>(render_h);
    cb->inv_render_size[0]   = 1.0f / static_cast<float>(render_w);
    cb->inv_render_size[1]   = 1.0f / static_cast<float>(render_h);
    cb->jitter_px[0]         = cam.jitter_px_x();
    cb->jitter_px[1]         = cam.jitter_px_y();
    cb->prev_jitter_px[0]    = cam.prev_jitter_px_x();
    cb->prev_jitter_px[1]    = cam.prev_jitter_px_y();
    cb->objects_uv_bounds[0] = union_uv[0];
    cb->objects_uv_bounds[1] = union_uv[1];
    cb->objects_uv_bounds[2] = union_uv[2];
    cb->objects_uv_bounds[3] = union_uv[3];
    cb->reset                = (reset || !cam.has_previous()) ? 1u : 0u;
    cb->object_count         = obj_count;
    cb->reactive_enabled     = (reactive_on ? 1u : 0u) | ((reactive_on && exp_srv != nullptr) ? 2u : 0u);
    cb->has_pre_glass_depth  = has_pre_glass ? 1u : 0u;
    cb->copy_depth           = (depth_uav != nullptr) ? 1u : 0u;
    cb->disocc_enabled       = disocc_on ? 1u : 0u;
    cb->has_prev_depth       = has_prev_d ? 1u : 0u;
    cb->disocc_sensitivity   = cfg.taa_anti_ghost;
    ctx->Unmap(cb_motion_.Get(), 0);

    {
        D3D11StateGuard guard(ctx);
        ID3D11Buffer* cbs[] = { cb_motion_.Get(), cb_objects_.Get() };
        ID3D11ShaderResourceView* srvs[] = {
            depth_srv,
            post_alpha_depth_srv ? post_alpha_depth_srv : depth_srv,
            scene_srv,
            has_prev_d ? depth_hist_srv_[prev_d_idx].Get() : nullptr,
            exp_srv
        };
        ID3D11UnorderedAccessView* uavs[] = {
            mv_uav,
            reactive_on ? react_uav : nullptr,
            depth_uav,
            disocc_on ? disocc_uav_.Get() : nullptr
        };

        ctx->CSSetShader(motion_cs_.Get(), nullptr, 0);
        ctx->CSSetConstantBuffers(0, 2, cbs);
        ctx->CSSetShaderResources(0, 5, srvs);
        ctx->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
        ctx->Dispatch((render_w + 7) / 8, (render_h + 7) / 8, 1);
    }

    if (disocc_on) {
        depth_write_idx_  = prev_d_idx;
        depth_hist_valid_ = true;
    }
    return true;
}

bool BackendTAA::resolve(
    ID3D11DeviceContext* ctx,
    ID3D11Texture2D* scene_color,
    ID3D11ShaderResourceView* scene_srv,
    ID3D11ShaderResourceView* depth_srv,
    const CameraTracker& cam,
    const Config& cfg,
    bool reset) {

    const uint32_t out_idx  = taa_write_idx_;
    const uint32_t hist_idx = 1u - out_idx;
    if (!ready_ || !ctx || !taa_uav_[out_idx] || !taa_srv_[hist_idx] || !scene_srv || !depth_srv || render_w_ == 0 || render_h_ == 0) return false;
    (void)scene_color;

    if (cfg.debug_view != last_debug_view_) {
        taa_history_valid_ = false;
        last_debug_view_   = cfg.debug_view;
    }

    const bool reactive_on = (cfg.reactive_mask || cfg.debug_view == TaaDebugView::Reactive) && (reactive_srv_ != nullptr);
    const bool disocc_on   = (cfg.depth_disocclusion || cfg.debug_view == TaaDebugView::Disocclusion) && (disocc_srv_ != nullptr);
    const uint32_t aux_flags = (reactive_on ? 1u : 0u) | (disocc_on ? 2u : 0u);

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(ctx->Map(cb_taa_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
        return false;

    const bool effective_reset = reset || !cam.has_previous() || !taa_history_valid_;

    auto* cb = static_cast<TaaCB*>(mapped.pData);
    cb->render_size[0]     = static_cast<float>(render_w_);
    cb->render_size[1]     = static_cast<float>(render_h_);
    cb->inv_render_size[0] = 1.0f / static_cast<float>(render_w_);
    cb->inv_render_size[1] = 1.0f / static_cast<float>(render_h_);
    cb->jitter_px[0]       = cam.jitter_px_x();
    cb->jitter_px[1]       = cam.jitter_px_y();
    cb->strength           = cfg.taa_strength;
    cb->anti_ghost         = cfg.taa_anti_ghost;
    cb->anti_flicker       = cfg.taa_anti_flicker;
    cb->reset              = effective_reset ? 1u : 0u;
    cb->debug_view         = static_cast<uint32_t>(cfg.debug_view);
    cb->aux_flags          = aux_flags;
    ctx->Unmap(cb_taa_.Get(), 0);

    {
        D3D11StateGuard guard(ctx);
        ID3D11Buffer* cbs[] = { cb_taa_.Get() };
        ID3D11ShaderResourceView* srvs[] = {
            scene_srv,
            taa_srv_[hist_idx].Get(),
            motion_srv_.Get(),
            depth_srv,
            reactive_on ? reactive_srv_.Get() : nullptr,
            disocc_on   ? disocc_srv_.Get()   : nullptr
        };
        ID3D11UnorderedAccessView* uavs[] = { taa_uav_[out_idx].Get() };
        ID3D11SamplerState* smps[] = { linear_clamp_.Get() };

        ctx->CSSetShader(taa_cs_.Get(), nullptr, 0);
        ctx->CSSetConstantBuffers(0, 1, cbs);
        ctx->CSSetShaderResources(0, 6, srvs);
        ctx->CSSetSamplers(0, 1, smps);
        ctx->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
        ctx->Dispatch((render_w_ + 7) / 8, (render_h_ + 7) / 8, 1);
    }

    taa_last_out_ = out_idx;
    if (cfg.debug_view == TaaDebugView::Off || cfg.debug_view == TaaDebugView::History) {
        taa_write_idx_     = hist_idx;
        taa_history_valid_ = true;
    }
    return true;
}

ID3D11ShaderResourceView* BackendTAA::get_or_create_exposure_srv(ID3D11Device* dev, ID3D11Texture2D* exposure_tex) {
    if (!dev || !exposure_tex) return nullptr;
    if (exp_src_cached_.Get() != exposure_tex || !exp_src_srv_) {
        exp_src_srv_.Reset();
        exp_src_cached_.Reset();
        D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format                    = DXGI_FORMAT_R32G32B32A32_FLOAT;
        sd.ViewDimension             = D3D11_SRV_DIMENSION_TEXTURE2D;
        sd.Texture2D.MostDetailedMip = 0;
        sd.Texture2D.MipLevels       = 1;
        if (SUCCEEDED(dev->CreateShaderResourceView(exposure_tex, &sd, &exp_src_srv_)) ||
            SUCCEEDED(dev->CreateShaderResourceView(exposure_tex, nullptr, &exp_src_srv_))) {
            exp_src_cached_ = exposure_tex;
        }
    }
    return exp_src_srv_.Get();
}

bool BackendTAA::sharpen(
    ID3D11Device* dev,
    ID3D11DeviceContext* ctx,
    ID3D11ShaderResourceView* input_srv,
    uint32_t width, uint32_t height,
    DXGI_FORMAT format,
    float sharpness,
    ID3D11Texture2D** out_tex,
    ID3D11ShaderResourceView** out_srv,
    ID3D11ShaderResourceView* orig_color_srv,
    uint32_t render_w, uint32_t render_h,
    float hdr_restore,
    ID3D11Texture2D* exposure_tex) {

    const bool do_hdr = (hdr_restore > 0.001f) && (orig_color_srv != nullptr) && render_w > 0 && render_h > 0;
    if (!ready_ || !dev || !ctx || !input_srv || width == 0 || height == 0 || (sharpness <= 0.001f && !do_hdr))
        return false;
    DXGI_FORMAT uav_fmt = to_uav_compatible_format(format);

    if (sharp_w_ != width || sharp_h_ != height || sharp_fmt_ != uav_fmt || !sharp_tex_) {
        sharp_uav_.Reset(); sharp_srv_.Reset(); sharp_tex_.Reset();
        D3D11_TEXTURE2D_DESC td{};
        td.Width            = width;
        td.Height           = height;
        td.MipLevels        = 1;
        td.ArraySize        = 1;
        td.Format           = uav_fmt;
        td.SampleDesc.Count = 1;
        td.Usage            = D3D11_USAGE_DEFAULT;
        td.BindFlags        = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &sharp_tex_)) ||
            FAILED(dev->CreateShaderResourceView(sharp_tex_.Get(), nullptr, &sharp_srv_)) ||
            FAILED(dev->CreateUnorderedAccessView(sharp_tex_.Get(), nullptr, &sharp_uav_))) {
            release_sharpen_target();
            return false;
        }
        sharp_w_ = width; sharp_h_ = height; sharp_fmt_ = uav_fmt;
    }

    ID3D11ShaderResourceView* exp_srv = (do_hdr && exposure_tex)
        ? get_or_create_exposure_srv(dev, exposure_tex)
        : nullptr;

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(ctx->Map(cb_sharpen_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
        return false;
    auto* cb = static_cast<SharpenCB*>(mapped.pData);
    cb->size[0]        = width;
    cb->size[1]        = height;
    cb->sharpness      = sharpness;
    cb->hdr_restore    = do_hdr ? hdr_restore : 0.0f;
    cb->render_size[0] = do_hdr ? render_w : width;
    cb->render_size[1] = do_hdr ? render_h : height;
    cb->has_exposure   = (exp_srv != nullptr) ? 1u : 0u;
    cb->pad            = 0.0f;
    ctx->Unmap(cb_sharpen_.Get(), 0);

    D3D11StateGuard guard(ctx);
    ID3D11Buffer* cbs[] = { cb_sharpen_.Get() };
    ID3D11ShaderResourceView* srvs[] = { input_srv, do_hdr ? orig_color_srv : nullptr, exp_srv };
    ID3D11UnorderedAccessView* uavs[] = { sharp_uav_.Get() };
    ID3D11SamplerState* smps[] = { linear_clamp_.Get() };

    ctx->CSSetShader(sharpen_cs_.Get(), nullptr, 0);
    ctx->CSSetConstantBuffers(0, 1, cbs);
    ctx->CSSetShaderResources(0, 3, srvs);
    ctx->CSSetSamplers(0, 1, smps);
    ctx->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
    ctx->Dispatch((width + 7) / 8, (height + 7) / 8, 1);

    if (out_tex) *out_tex = sharp_tex_.Get();
    if (out_srv) *out_srv = sharp_srv_.Get();
    return true;
}

bool BackendTAA::downsample_to_scene(
    ID3D11Device* dev,
    ID3D11DeviceContext* ctx,
    ID3D11ShaderResourceView* src_srv,
    ID3D11Texture2D* dst_scene_tex,
    uint32_t dst_w, uint32_t dst_h,
    DXGI_FORMAT format) {

    if (!ready_ || !dev || !ctx || !src_srv || !dst_scene_tex || !downsample_cs_ || !cb_down_ || dst_w == 0 || dst_h == 0)
        return false;

    DXGI_FORMAT uav_fmt = to_uav_compatible_format(format);
    if (down_w_ != dst_w || down_h_ != dst_h || down_fmt_ != uav_fmt || !down_tex_ || !down_uav_) {
        release_downsample_target();
        D3D11_TEXTURE2D_DESC td{};
        td.Width            = dst_w;
        td.Height           = dst_h;
        td.MipLevels        = 1;
        td.ArraySize        = 1;
        td.Format           = uav_fmt;
        td.SampleDesc.Count = 1;
        td.Usage            = D3D11_USAGE_DEFAULT;
        td.BindFlags        = D3D11_BIND_UNORDERED_ACCESS;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &down_tex_)) ||
            FAILED(dev->CreateUnorderedAccessView(down_tex_.Get(), nullptr, &down_uav_))) {
            release_downsample_target();
            return false;
        }
        down_w_ = dst_w; down_h_ = dst_h; down_fmt_ = uav_fmt;
    }

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(ctx->Map(cb_down_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
        return false;
    auto* cb = static_cast<DownsampleCB*>(mapped.pData);
    cb->dst_size[0]     = dst_w;
    cb->dst_size[1]     = dst_h;
    cb->inv_dst_size[0] = 1.0f / static_cast<float>(dst_w);
    cb->inv_dst_size[1] = 1.0f / static_cast<float>(dst_h);
    ctx->Unmap(cb_down_.Get(), 0);

    {
        D3D11StateGuard guard(ctx);
        ID3D11Buffer* cbs[] = { cb_down_.Get() };
        ID3D11ShaderResourceView* srvs[] = { src_srv };
        ID3D11UnorderedAccessView* uavs[] = { down_uav_.Get() };
        ID3D11SamplerState* smps[] = { linear_clamp_.Get() };

        ctx->CSSetShader(downsample_cs_.Get(), nullptr, 0);
        ctx->CSSetConstantBuffers(0, 1, cbs);
        ctx->CSSetShaderResources(0, 1, srvs);
        ctx->CSSetSamplers(0, 1, smps);
        ctx->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
        ctx->Dispatch((dst_w + 7) / 8, (dst_h + 7) / 8, 1);
    }

    ctx->CopyResource(dst_scene_tex, down_tex_.Get());
    return true;
}

ID3D11RenderTargetView* BackendTAA::get_or_create_scene_rtv(
    ID3D11Device* dev, ID3D11Texture2D* tex, uint32_t w, uint32_t h, DXGI_FORMAT fmt) {
    if (!dev || !tex || w == 0 || h == 0) return nullptr;
    DXGI_FORMAT rtv_fmt = to_rtv_compatible_format(fmt);
    for (const auto& c : scene_rtv_cache_) {
        if (c.src == tex && c.w == w && c.h == h && c.fmt == rtv_fmt && c.rtv)
            return c.rtv.Get();
    }

    D3D11_TEXTURE2D_DESC td{};
    tex->GetDesc(&td);
    if ((td.BindFlags & D3D11_BIND_RENDER_TARGET) == 0 || td.SampleDesc.Count > 1 ||
        td.Width != w || td.Height != h)
        return nullptr;

    D3D11_RENDER_TARGET_VIEW_DESC rvd{};
    rvd.Format        = rtv_fmt;
    rvd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    ComPtr<ID3D11RenderTargetView> rtv;
    if (FAILED(dev->CreateRenderTargetView(tex, &rvd, &rtv)) || !rtv)
        return nullptr;

    auto& slot = scene_rtv_cache_[scene_rtv_next_];
    scene_rtv_next_ = (scene_rtv_next_ + 1) & 1u;
    slot.src = tex;
    slot.w   = w;
    slot.h   = h;
    slot.fmt = rtv_fmt;
    slot.rtv = rtv;
    return slot.rtv.Get();
}

bool BackendTAA::sharpen_to_rtv(
    ID3D11Device* dev,
    ID3D11DeviceContext* ctx,
    ID3D11ShaderResourceView* input_srv,
    ID3D11Texture2D* dst_scene_tex,
    uint32_t width, uint32_t height,
    DXGI_FORMAT format,
    float sharpness) {

    if (!ready_ || !dev || !ctx || !input_srv || !dst_scene_tex || width == 0 || height == 0 ||
        sharpness <= 0.001f || !fullscreen_vs_ || !sharpen_ps_ || !rs_nocull_ || !bs_opaque_ || !ds_disabled_) {
        return false;
    }

    ID3D11RenderTargetView* rtv = get_or_create_scene_rtv(dev, dst_scene_tex, width, height, format);
    if (!rtv) return false;

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(ctx->Map(cb_sharpen_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
        return false;
    auto* cb = static_cast<SharpenCB*>(mapped.pData);
    cb->size[0]        = width;
    cb->size[1]        = height;
    cb->sharpness      = sharpness;
    cb->hdr_restore    = 0.0f;
    cb->render_size[0] = width;
    cb->render_size[1] = height;
    cb->has_exposure   = 0u;
    cb->pad            = 0.0f;
    ctx->Unmap(cb_sharpen_.Get(), 0);

    D3D11GraphicsGuard gguard(ctx);
    D3D11_VIEWPORT vp{};
    vp.Width    = static_cast<float>(width);
    vp.Height   = static_cast<float>(height);
    vp.MaxDepth = 1.0f;

    const float blend_f[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    ctx->OMSetBlendState(bs_opaque_.Get(), blend_f, 0xFFFFFFFFu);
    ctx->OMSetDepthStencilState(ds_disabled_.Get(), 0);
    ctx->RSSetState(rs_nocull_.Get());
    ctx->RSSetViewports(1, &vp);
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->GSSetShader(nullptr, nullptr, 0);
    ctx->VSSetShader(fullscreen_vs_.Get(), nullptr, 0);
    ctx->PSSetShader(sharpen_ps_.Get(), nullptr, 0);
    ID3D11Buffer* cb0 = cb_sharpen_.Get();
    ctx->PSSetConstantBuffers(0, 1, &cb0);
    ctx->PSSetShaderResources(0, 1, &input_srv);
    {
        ScopedUpscaleDrawGuard draw_guard;
        ctx->Draw(3, 0);
    }
    return true;
}

bool BackendTAA::downsample_to_rtv(
    ID3D11Device* dev,
    ID3D11DeviceContext* ctx,
    ID3D11ShaderResourceView* src_srv,
    ID3D11Texture2D* dst_scene_tex,
    uint32_t dst_w, uint32_t dst_h,
    DXGI_FORMAT format) {

    if (!ready_ || !dev || !ctx || !src_srv || !dst_scene_tex || dst_w == 0 || dst_h == 0 ||
        !fullscreen_vs_ || !downsample_ps_ || !rs_nocull_ || !bs_opaque_ || !ds_disabled_) {
        return false;
    }

    ID3D11RenderTargetView* rtv = get_or_create_scene_rtv(dev, dst_scene_tex, dst_w, dst_h, format);
    if (!rtv) return false;

    D3D11GraphicsGuard gguard(ctx);
    D3D11_VIEWPORT vp{};
    vp.Width    = static_cast<float>(dst_w);
    vp.Height   = static_cast<float>(dst_h);
    vp.MaxDepth = 1.0f;

    const float blend_f[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    ctx->OMSetBlendState(bs_opaque_.Get(), blend_f, 0xFFFFFFFFu);
    ctx->OMSetDepthStencilState(ds_disabled_.Get(), 0);
    ctx->RSSetState(rs_nocull_.Get());
    ctx->RSSetViewports(1, &vp);
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->GSSetShader(nullptr, nullptr, 0);
    ctx->VSSetShader(fullscreen_vs_.Get(), nullptr, 0);
    ctx->PSSetShader(downsample_ps_.Get(), nullptr, 0);
    ID3D11SamplerState* smp0 = linear_clamp_.Get();
    ctx->PSSetSamplers(0, 1, &smp0);
    ctx->PSSetShaderResources(0, 1, &src_srv);
    {
        ScopedUpscaleDrawGuard draw_guard;
        ctx->Draw(3, 0);
    }
    return true;
}

} // namespace gtav_up
