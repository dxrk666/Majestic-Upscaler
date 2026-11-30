#pragma once
#include "common.h"
#include "config.h"
#include "camera_tracker.h"
#include "d3d12_interop.h"
#include "sdk/ffx_abi.h"

namespace gtav_up {

class BackendFSR3 {
public:
    bool init(D3D12Interop& interop, const std::filesystem::path& addon_dir);
    void release_context(D3D12Interop& interop);
    void reset_failure_state() { clear_fail_latch(); }
    void shutdown(D3D12Interop& interop);

    bool is_available() const { return loaded_ && ffx_create_ != nullptr; }
    bool init_failed() const { return init_attempted_ && !is_available(); }
    const std::string& status_text() const { return status_; }

    // Pre-allocate shared D3D11/D3D12 textures so motion_vectors.hlsl can write directly into their UAVs
    bool prepare_targets(
        ID3D11Device* dev11,
        D3D12Interop& interop,
        uint32_t render_w, uint32_t render_h,
        uint32_t display_w, uint32_t display_h,
        DXGI_FORMAT color_fmt,
        bool use_reactive);

    ID3D11Texture2D*           mv_tex()       const { return sh_mv_.d3d11.Get(); }
    ID3D11UnorderedAccessView* mv_uav()       const { return sh_mv_.uav11.Get(); }
    ID3D11ShaderResourceView*  mv_srv()       const { return sh_mv_.srv11.Get(); }
    ID3D11UnorderedAccessView* reactive_uav() const { return sh_reactive_.uav11.Get(); }
    ID3D11UnorderedAccessView* depth_uav()    const { return sh_depth_.uav11.Get(); }

    bool evaluate(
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
        ID3D11ShaderResourceView** out_srv);

private:
    void clear_fail_latch();
    bool ensure_context_and_textures(
        ID3D11Device* dev11,
        D3D12Interop& interop,
        uint32_t render_w, uint32_t render_h,
        uint32_t display_w, uint32_t display_h,
        DXGI_FORMAT color_fmt,
        bool use_reactive);

    HMODULE ffx_mod_ = nullptr;
    PFN_ffxCreateContext  ffx_create_    = nullptr;
    PFN_ffxDestroyContext ffx_destroy_   = nullptr;
    PFN_ffxConfigure      ffx_configure_ = nullptr;
    PFN_ffxQuery          ffx_query_     = nullptr;
    PFN_ffxDispatch       ffx_dispatch_  = nullptr;

    bool        init_attempted_ = false;
    bool        loaded_         = false;
    std::string status_         = "Not initialized";

    ffxContext  ctx_ = nullptr;
    uint32_t    ctx_rw_ = 0, ctx_rh_ = 0;
    uint32_t    ctx_dw_ = 0, ctx_dh_ = 0;
    DXGI_FORMAT ctx_fmt_ = DXGI_FORMAT_UNKNOWN;
    bool        logged_first_ = false;
    bool        cfg_dirty_ = true;
    bool        logged_cfg_warn_ = false;
    float       last_stability_ = -1.0f;
    float       last_reactiveness_ = -1.0f;

    bool        fail_latched_ = false;
    uint32_t    fail_rw_ = 0, fail_rh_ = 0;
    uint32_t    fail_dw_ = 0, fail_dh_ = 0;
    DXGI_FORMAT fail_fmt_ = DXGI_FORMAT_UNKNOWN;

    SharedTexture sh_color_;
    SharedTexture sh_depth_;
    SharedTexture sh_mv_;
    SharedTexture sh_reactive_;
    SharedTexture sh_out_;

    ComPtr<ID3D11ComputeShader> depth_copy_cs_;
    ComPtr<ID3D11Buffer>        cb_copy_;
};

} // namespace gtav_up
