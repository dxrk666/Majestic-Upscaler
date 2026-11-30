#pragma once
#include "common.h"
#include "config.h"
#include "camera_tracker.h"
#include "sdk/ngx_abi.h"

namespace gtav_up {

class BackendDLSS {
public:
    bool init(ID3D11Device* dev, const std::filesystem::path& addon_dir);
    void release_feature(ID3D11Device* dev = nullptr, ID3D11DeviceContext* ctx = nullptr);
    void reset_failure_state() { clear_fail_latch(); game_exp_failed_ = false; }
    void shutdown(ID3D11Device* dev, ID3D11DeviceContext* ctx = nullptr);
    void invalidate_exposure_source(ID3D11Resource* res);

    bool is_available() const { return ngx_initialized_ && dlss_supported_; }
    bool init_failed() const { return init_attempted_ && !is_available(); }
    const std::string& status_text() const { return status_; }

    bool evaluate(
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
        ID3D11ShaderResourceView** out_srv);

private:
    bool load_ngx_core(const std::filesystem::path& addon_dir);
    bool prepare_exposure_texture(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* exposure_in);
    NVSDK_NGX_PerfQuality_Value select_quality_mode(
        uint32_t render_w, uint32_t render_h,
        uint32_t display_w, uint32_t display_h) const;
    bool ensure_feature(
        ID3D11Device* dev, ID3D11DeviceContext* ctx,
        uint32_t render_w, uint32_t render_h,
        uint32_t display_w, uint32_t display_h,
        DXGI_FORMAT color_fmt, DlssPreset preset,
        bool use_auto_exposure, bool& just_created);

    void unload_ngx_core();
    void clear_fail_latch();

    HMODULE ngx_mod_ = nullptr;
    ID3D11Device* dev_ = nullptr; // non-owning; valid between init() and shutdown()
    PFN_NVSDK_NGX_D3D11_Init_ProjectID          pInitProjectID_ = nullptr;
    PFN_NVSDK_NGX_D3D11_Init_Ext                pInitExt_       = nullptr;
    PFN_NVSDK_NGX_D3D11_Shutdown1               pShutdown1_     = nullptr;
    PFN_NVSDK_NGX_D3D11_Shutdown                pShutdown0_     = nullptr;
    PFN_NVSDK_NGX_D3D11_GetCapabilityParameters pGetCapParams_  = nullptr;
    PFN_NVSDK_NGX_D3D11_AllocateParameters      pAllocParams_   = nullptr;
    PFN_NVSDK_NGX_D3D11_DestroyParameters       pDestroyParams_ = nullptr;
    PFN_NVSDK_NGX_D3D11_CreateFeature           pCreateFeat_    = nullptr;
    PFN_NVSDK_NGX_D3D11_ReleaseFeature          pReleaseFeat_   = nullptr;
    PFN_NVSDK_NGX_D3D11_EvaluateFeature         pEvalFeat_      = nullptr;

    bool        ngx_initialized_ = false;
    bool        dlss_supported_  = false;
    bool        init_attempted_  = false;
    std::string status_          = "Not initialized";
    std::string dll_version_;

    NVSDK_NGX_Parameter* cap_params_  = nullptr;
    NVSDK_NGX_Parameter* eval_params_ = nullptr;
    NVSDK_NGX_Handle*    dlss_handle_ = nullptr;

    uint32_t    feat_rw_ = 0, feat_rh_ = 0;
    uint32_t    feat_dw_ = 0, feat_dh_ = 0;
    DXGI_FORMAT feat_fmt_ = DXGI_FORMAT_UNKNOWN;
    DlssPreset  feat_preset_ = DlssPreset::Default;
    bool        feat_auto_exp_ = true;
    bool        game_exp_failed_ = false;
    bool        logged_first_frame_ = false;

    // Latched failed feature key to prevent per-frame CreateFeature/Evaluate thrashing
    bool        fail_latched_  = false;
    uint32_t    fail_rw_ = 0, fail_rh_ = 0;
    uint32_t    fail_dw_ = 0, fail_dh_ = 0;
    DXGI_FORMAT fail_fmt_ = DXGI_FORMAT_UNKNOWN;
    DlssPreset  fail_preset_ = DlssPreset::Default;
    bool        fail_auto_exp_ = true;

    ComPtr<ID3D11Texture2D>           out_tex_;
    ComPtr<ID3D11ShaderResourceView>  out_srv_;
    ComPtr<ID3D11UnorderedAccessView> out_uav_;

    ComPtr<ID3D11ComputeShader>       exp_copy_cs_;
    ComPtr<ID3D11Texture2D>           exp_tex_;
    ComPtr<ID3D11UnorderedAccessView> exp_uav_;
    ComPtr<ID3D11Texture2D>           exp_src_cached_;
    ComPtr<ID3D11ShaderResourceView>  exp_src_srv_;
};

} // namespace gtav_up
