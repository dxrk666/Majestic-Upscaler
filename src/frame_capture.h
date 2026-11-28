#pragma once
#ifdef MAJESTIC_DEV_CAPTURE
#include "common.h"
#include "config.h"
#include "camera_tracker.h"

namespace gtav_up {

// Dev-only raw frame sequence dumper (captures 4 consecutive GTA V frames:
// raw HDR input color, R32F depth, R16G16F motion vectors, upscaler output,
// GTA V exposure texture value, and camera/jitter/config metadata) for offline
// pixel-exact lab testing on the user's RTX GPU.
class FrameCapture {
public:
    static constexpr uint32_t kSequenceLength = 4;

    void set_output_root(const std::filesystem::path& root) { output_root_ = root; }
    void request_capture();
    bool is_capturing() const noexcept { return remaining_ > 0; }
    uint32_t captured_count() const noexcept { return frame_idx_; }
    std::string last_capture_dir() const;

    // Called inside handle_postfx_trigger after backend evaluation (and before scene_tex overwrite)
    // Returns true on the final frame when a full 4-frame sequence finishes.
    bool capture_frame(
        ID3D11Device* dev,
        ID3D11DeviceContext* ctx,
        ID3D11Texture2D* input_color,
        ID3D11Texture2D* output_color,
        ID3D11ShaderResourceView* depth_srv,
        ID3D11ShaderResourceView* post_alpha_depth_srv,
        ID3D11Texture2D* motion_tex,
        ID3D11Texture2D* exposure_tex,
        uint32_t render_w, uint32_t render_h,
        uint32_t out_w, uint32_t out_h,
        AAMode active_backend,
        const CameraTracker& cam,
        const Config& cfg,
        float frame_time_ms,
        bool reset);

    void release();

private:
    bool dump_tex_to_bin(ID3D11Device* dev, ID3D11DeviceContext* ctx,
                         ID3D11Texture2D* src, const std::filesystem::path& out_path);
    bool dump_depth_srv_to_bin(ID3D11Device* dev, ID3D11DeviceContext* ctx,
                               ID3D11ShaderResourceView* srv, uint32_t w, uint32_t h,
                               const std::filesystem::path& out_path);
    bool read_exposure_rgba(ID3D11Device* dev, ID3D11DeviceContext* ctx,
                            ID3D11Texture2D* exp_tex, float out_rgba[4]);

    std::atomic<bool>     armed_{false};
    uint32_t              remaining_ = 0;
    uint32_t              frame_idx_ = 0;
    std::filesystem::path output_root_;
    std::filesystem::path cur_dir_;
    mutable std::mutex    dir_mutex_;
    std::string           last_dir_str_;

    ComPtr<ID3D11ComputeShader>       depth_copy_cs_;
    ComPtr<ID3D11Buffer>              cb_copy_;
    ComPtr<ID3D11Texture2D>           depth_uav_tex_;
    ComPtr<ID3D11UnorderedAccessView> depth_uav_;
    uint32_t                          depth_w_ = 0;
    uint32_t                          depth_h_ = 0;
};

} // namespace gtav_up
#endif
