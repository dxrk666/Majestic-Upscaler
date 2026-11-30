#pragma once
#include "common.h"
#include "config.h"
#include "camera_tracker.h"

namespace gtav_up {

struct D3D11StateGuard {
    ID3D11DeviceContext* ctx = nullptr;
    bool owns_state = false;
    bool pushed_depth = false;
    ComPtr<ID3D11ComputeShader>       cs;
    ComPtr<ID3D11ShaderResourceView>  srvs[16];
    ComPtr<ID3D11UnorderedAccessView> uavs[8];
    ComPtr<ID3D11Buffer>              cbs[14];
    ComPtr<ID3D11SamplerState>        samplers[16];
    ComPtr<ID3D11RenderTargetView>    rtvs[8];
    ComPtr<ID3D11DepthStencilView>    dsv;

    explicit D3D11StateGuard(ID3D11DeviceContext* c);
    ~D3D11StateGuard();
    D3D11StateGuard(const D3D11StateGuard&) = delete;
    D3D11StateGuard& operator=(const D3D11StateGuard&) = delete;
    D3D11StateGuard(D3D11StateGuard&&) = delete;
    D3D11StateGuard& operator=(D3D11StateGuard&&) = delete;
};

// Full graphics + compute D3D11 state guard used around direct-to-RTV passes and NGX DLSS calls.
struct D3D11GraphicsGuard {
    ID3D11DeviceContext* ctx = nullptr;
    D3D11StateGuard      om_cs_guard;
    ComPtr<ID3D11VertexShader>       vs;
    ComPtr<ID3D11PixelShader>        ps;
    ComPtr<ID3D11GeometryShader>     gs;
    ComPtr<ID3D11HullShader>         hs;
    ComPtr<ID3D11DomainShader>       ds;
    ComPtr<ID3D11InputLayout>        il;
    D3D11_PRIMITIVE_TOPOLOGY         topo = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
    ComPtr<ID3D11RasterizerState>    rs;
    UINT                             num_vp = 16;
    D3D11_VIEWPORT                   vps[16]{};
    UINT                             num_sc = 16;
    D3D11_RECT                       scs[16]{};
    ComPtr<ID3D11BlendState>         bs;
    FLOAT                            blend_factor[4]{};
    UINT                             sample_mask = 0xFFFFFFFFu;
    ComPtr<ID3D11DepthStencilState>  dss;
    UINT                             stencil_ref = 0;
    ComPtr<ID3D11ShaderResourceView> ps_srvs[16];
    ComPtr<ID3D11Buffer>             ps_cbs[14];
    ComPtr<ID3D11SamplerState>       ps_smps[16];

    explicit D3D11GraphicsGuard(ID3D11DeviceContext* c);
    ~D3D11GraphicsGuard();
    D3D11GraphicsGuard(const D3D11GraphicsGuard&) = delete;
    D3D11GraphicsGuard& operator=(const D3D11GraphicsGuard&) = delete;
    D3D11GraphicsGuard(D3D11GraphicsGuard&&) = delete;
    D3D11GraphicsGuard& operator=(D3D11GraphicsGuard&&) = delete;
};

class BackendTAA {
public:
    bool init(ID3D11Device* dev);
    void shutdown();
    void release_targets();
    void release_motion_targets();
    void release_taa_color_targets();
    void release_sharpen_target();
    void release_downsample_target();
    void release_scene_rtv_cache();
    void invalidate_scene_rtv(ID3D11Resource* res);
    void invalidate_exposure_source(ID3D11Resource* res);

    bool is_ready() const { return ready_; }

    // Ensure motion vector + optional reactive + optional geometric disocclusion targets
    bool ensure_motion_target(ID3D11Device* dev, uint32_t render_w, uint32_t render_h,
                              bool need_reactive, bool need_disocc = false);

    // Ensure TAA history/resolved color targets (only allocated when TAA or Debug View runs)
    bool ensure_taa_targets(ID3D11Device* dev, uint32_t render_w, uint32_t render_h, DXGI_FORMAT color_fmt);

    // Step 1 (shared by DLSS / FSR 3.1 / TAA): camera + 3D vehicle/ped MVs + optional reactive + optional depth copy + optional disocclusion
    bool generate_motion_vectors(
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
        bool compute_disocc = false,
        ID3D11UnorderedAccessView* override_mv_uav = nullptr,
        ID3D11UnorderedAccessView* override_reactive_uav = nullptr,
        ID3D11UnorderedAccessView* override_depth_uav = nullptr,
        ID3D11Texture2D* exposure_tex = nullptr);

    // Step 2 (Reference TAA backend): resolve current jittered color with ping-pong Catmull-Rom history
    bool resolve(
        ID3D11DeviceContext* ctx,
        ID3D11Texture2D* scene_color,
        ID3D11ShaderResourceView* scene_srv,
        ID3D11ShaderResourceView* depth_srv,
        const CameraTracker& cam,
        const Config& cfg,
        bool reset);

    // Optional final RCAS sharpening + fused HDR LED energy guard pass (CS to intermediate texture)
    bool sharpen(
        ID3D11Device* dev,
        ID3D11DeviceContext* ctx,
        ID3D11ShaderResourceView* input_srv,
        uint32_t width, uint32_t height,
        DXGI_FORMAT format,
        float sharpness,
        ID3D11Texture2D** out_tex,
        ID3D11ShaderResourceView** out_srv,
        ID3D11ShaderResourceView* orig_color_srv = nullptr,
        uint32_t render_w = 0, uint32_t render_h = 0,
        float hdr_restore = 0.0f,
        ID3D11Texture2D* exposure_tex = nullptr);

    // Zero-copy direct-to-RTV RCAS sharpening into GTA V's scene_tex (used when hdr_restore == 0)
    bool sharpen_to_rtv(
        ID3D11Device* dev,
        ID3D11DeviceContext* ctx,
        ID3D11ShaderResourceView* input_srv,
        ID3D11Texture2D* dst_scene_tex,
        uint32_t width, uint32_t height,
        DXGI_FORMAT format,
        float sharpness);

    // Bilinear display-to-scene downsample into GTA V's scene_tex when Frame Scaling < 1.0 (CS fallback)
    bool downsample_to_scene(
        ID3D11Device* dev,
        ID3D11DeviceContext* ctx,
        ID3D11ShaderResourceView* src_srv,
        ID3D11Texture2D* dst_scene_tex,
        uint32_t dst_w, uint32_t dst_h,
        DXGI_FORMAT format);

    // Zero-copy direct-to-RTV bilinear downsample into GTA V's scene_tex
    bool downsample_to_rtv(
        ID3D11Device* dev,
        ID3D11DeviceContext* ctx,
        ID3D11ShaderResourceView* src_srv,
        ID3D11Texture2D* dst_scene_tex,
        uint32_t dst_w, uint32_t dst_h,
        DXGI_FORMAT format);

    ID3D11Texture2D*          motion_tex()   const { return motion_tex_.Get(); }
    ID3D11ShaderResourceView* motion_srv()   const { return motion_srv_.Get(); }
    ID3D11Texture2D*          reactive_tex() const { return reactive_tex_.Get(); }
    ID3D11ShaderResourceView* reactive_srv() const { return reactive_srv_.Get(); }
    ID3D11Texture2D*          disocc_tex()   const { return disocc_tex_.Get(); }
    ID3D11ShaderResourceView* disocc_srv()   const { return disocc_srv_.Get(); }
    ID3D11Texture2D*          resolved_tex() const { return taa_tex_[taa_last_out_].Get(); }
    ID3D11ShaderResourceView* resolved_srv() const { return taa_srv_[taa_last_out_].Get(); }

    static DXGI_FORMAT to_uav_compatible_format(DXGI_FORMAT fmt);
    static DXGI_FORMAT to_rtv_compatible_format(DXGI_FORMAT fmt);
    static DXGI_FORMAT to_depth_srv_format(DXGI_FORMAT fmt);
    static bool is_hdr_format(DXGI_FORMAT fmt) noexcept;
    static bool is_copy_compatible_format(DXGI_FORMAT a, DXGI_FORMAT b) noexcept;

private:
    ID3D11RenderTargetView* get_or_create_scene_rtv(ID3D11Device* dev, ID3D11Texture2D* tex, uint32_t w, uint32_t h, DXGI_FORMAT fmt);

    bool ready_ = false;

    ComPtr<ID3D11ComputeShader>     motion_cs_;
    ComPtr<ID3D11ComputeShader>     taa_cs_;
    ComPtr<ID3D11ComputeShader>     sharpen_cs_;
    ComPtr<ID3D11ComputeShader>     downsample_cs_;
    ComPtr<ID3D11VertexShader>      fullscreen_vs_;
    ComPtr<ID3D11PixelShader>       sharpen_ps_;
    ComPtr<ID3D11PixelShader>       downsample_ps_;
    ComPtr<ID3D11RasterizerState>   rs_nocull_;
    ComPtr<ID3D11BlendState>        bs_opaque_;
    ComPtr<ID3D11DepthStencilState> ds_disabled_;
    ComPtr<ID3D11SamplerState>      linear_clamp_;

    ComPtr<ID3D11Buffer> cb_motion_;
    ComPtr<ID3D11Buffer> cb_objects_;
    ComPtr<ID3D11Buffer> cb_taa_;
    ComPtr<ID3D11Buffer> cb_sharpen_;
    ComPtr<ID3D11Buffer> cb_down_;

    uint32_t    motion_w_  = 0;
    uint32_t    motion_h_  = 0;
    uint32_t    render_w_  = 0;
    uint32_t    render_h_  = 0;
    DXGI_FORMAT color_fmt_ = DXGI_FORMAT_UNKNOWN;

    ComPtr<ID3D11Texture2D>           motion_tex_;
    ComPtr<ID3D11ShaderResourceView>  motion_srv_;
    ComPtr<ID3D11UnorderedAccessView> motion_uav_;

    ComPtr<ID3D11Texture2D>           reactive_tex_;
    ComPtr<ID3D11ShaderResourceView>  reactive_srv_;
    ComPtr<ID3D11UnorderedAccessView> reactive_uav_;

    // TAA geometric depth disocclusion mask + ping-pong R32F depth archive (allocated ONLY for TAA / Disocc debug)
    ComPtr<ID3D11Texture2D>           disocc_tex_;
    ComPtr<ID3D11ShaderResourceView>  disocc_srv_;
    ComPtr<ID3D11UnorderedAccessView> disocc_uav_;
    ComPtr<ID3D11Texture2D>           depth_hist_tex_[2];
    ComPtr<ID3D11ShaderResourceView>  depth_hist_srv_[2];
    ComPtr<ID3D11UnorderedAccessView> depth_hist_uav_[2];
    uint32_t                          depth_write_idx_  = 0;
    bool                              depth_hist_valid_ = false;
    bool                              last_glass_depth_ = true;

    ComPtr<ID3D11Texture2D>           taa_tex_[2];
    ComPtr<ID3D11ShaderResourceView>  taa_srv_[2];
    ComPtr<ID3D11UnorderedAccessView> taa_uav_[2];
    uint32_t                          taa_write_idx_     = 0;
    uint32_t                          taa_last_out_      = 0;
    bool                              taa_history_valid_ = false;
    TaaDebugView                      last_debug_view_   = TaaDebugView::Off;

    struct CachedSceneRtv {
        ID3D11Texture2D*               src = nullptr;
        uint32_t                       w   = 0;
        uint32_t                       h   = 0;
        DXGI_FORMAT                    fmt = DXGI_FORMAT_UNKNOWN;
        ComPtr<ID3D11RenderTargetView> rtv;
    };
    CachedSceneRtv scene_rtv_cache_[2]{};
    uint32_t       scene_rtv_next_ = 0;

    uint32_t    sharp_w_   = 0;
    uint32_t    sharp_h_   = 0;
    DXGI_FORMAT sharp_fmt_ = DXGI_FORMAT_UNKNOWN;
    ComPtr<ID3D11Texture2D>           sharp_tex_;
    ComPtr<ID3D11ShaderResourceView>  sharp_srv_;
    ComPtr<ID3D11UnorderedAccessView> sharp_uav_;

    // Cached SRV for GTA V composite exposure texture (t4 in motion_vectors.hlsl & t2 in rcas_sharpen.hlsl)
    ID3D11ShaderResourceView* get_or_create_exposure_srv(ID3D11Device* dev, ID3D11Texture2D* exposure_tex);
    ComPtr<ID3D11Texture2D>           exp_src_cached_;
    ComPtr<ID3D11ShaderResourceView>  exp_src_srv_;

    uint32_t    down_w_    = 0;
    uint32_t    down_h_    = 0;
    DXGI_FORMAT down_fmt_  = DXGI_FORMAT_UNKNOWN;
    ComPtr<ID3D11Texture2D>           down_tex_;
    ComPtr<ID3D11UnorderedAccessView> down_uav_;
};

} // namespace gtav_up
