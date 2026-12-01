#pragma once
#include "common.h"
#include "config.h"
#include "camera_tracker.h"
#include "d3d12_interop.h"
#include "backend_taa.h"
#include "backend_dlss.h"
#include "backend_fsr3.h"
#ifdef MAJESTIC_DEV_CAPTURE
#include "frame_capture.h"
#endif

namespace gtav_up {

struct EngineStatus {
    bool        device_ready       = false;
    bool        camera_ok          = false;
    bool        msaa_detected      = false;
    uint32_t    render_w           = 0;
    uint32_t    render_h           = 0;
    uint32_t    display_w          = 0;
    uint32_t    display_h          = 0;
    AAMode      active_backend     = AAMode::Off;
    bool        fallback_to_taa    = false;
    bool        dlss_available     = false;
    bool        fsr_available      = false;
    bool        dlss_init_failed   = false;
    bool        fsr_init_failed    = false;
    float       applied_lod_bias   = 0.0f;
    uint32_t    biased_samplers    = 0;
    uint64_t    resolves_total     = 0;
    uint64_t    camera_captures    = 0;
    uint32_t    known_pipelines    = 0;
    uint32_t    moving_objects     = 0;
    uint32_t    secondary_cbs      = 0;
    uint32_t    jitter_phase       = 1;
    uint32_t    jitter_phase_count = 16;
    uint32_t    vram_used_mb       = 0;
    uint32_t    vram_budget_mb     = 0;
    uint32_t    vram_shared_mb     = 0;
    float       fps                = 0.0f;
    float       frame_time_ms      = 0.0f;
    float       upscaler_gpu_ms    = 0.0f;
    std::array<float, 60> frametime_history{};
    uint32_t    frametime_head     = 0;
    std::string toast_text;
    float       toast_remaining_s  = 0.0f;
    std::string dlss_status;
    std::string fsr_status;
#ifdef MAJESTIC_DEV_CAPTURE
    bool        capture_active     = false;
    std::string last_capture_dir;
#endif
};

#pragma warning(push)
#pragma warning(disable: 4324) // structure padded due to explicit alignas(64) cache-line isolation
class UpscalerEngine {
public:
    static UpscalerEngine& instance();

    void set_addon_dir(const std::filesystem::path& dir) {
        addon_dir_ = dir;
#ifdef MAJESTIC_DEV_CAPTURE
        capture_.set_output_root(addon_dir_ / L"majestic_captures");
#endif
    }
    void push_toast(const std::string& msg, float duration_s = 2.2f);
#ifdef MAJESTIC_DEV_CAPTURE
    void request_dev_capture();
#endif

    // ReShade callbacks (all gated by device_gate except init/destroy/swapchain)
    void on_init_device(reshade::api::device* dev);
    void on_destroy_device(reshade::api::device* dev);
    void on_init_swapchain(reshade::api::swapchain* swapchain, bool resize);
    void on_destroy_swapchain(reshade::api::swapchain* swapchain, bool resize);
    void on_destroy_resource(reshade::api::device* dev, reshade::api::resource res);
    void on_destroy_resource_view(reshade::api::device* dev, reshade::api::resource_view view);

    bool on_create_sampler(reshade::api::device* dev, reshade::api::sampler_desc& desc);
    void on_init_sampler(reshade::api::device* dev, const reshade::api::sampler_desc& desc, reshade::api::sampler sampler);
    void on_destroy_sampler(reshade::api::device* dev, reshade::api::sampler sampler);
    void on_init_pipeline(reshade::api::device* dev, reshade::api::pipeline_layout layout,
                          uint32_t subobject_count, const reshade::api::pipeline_subobject* subobjects,
                          reshade::api::pipeline pipeline);
    void on_destroy_pipeline(reshade::api::device* dev, reshade::api::pipeline pipeline);

    void on_bind_pipeline(reshade::api::command_list* cmd, reshade::api::pipeline_stage stages,
                          reshade::api::pipeline pipeline);
    void on_bind_render_targets_and_depth_stencil(reshade::api::command_list* cmd,
                          uint32_t count, const reshade::api::resource_view* rtvs,
                          reshade::api::resource_view dsv);
    void on_push_descriptors(reshade::api::command_list* cmd, reshade::api::shader_stage stages,
                             reshade::api::pipeline_layout layout, uint32_t layout_param,
                             const reshade::api::descriptor_table_update& update);
    void on_map_buffer_region(reshade::api::device* dev, reshade::api::resource resource,
                              uint64_t offset, uint64_t size, reshade::api::map_access access,
                              void** data);
    void on_unmap_buffer_region(reshade::api::device* dev, reshade::api::resource resource);
    bool on_copy_resource(reshade::api::command_list* cmd, reshade::api::resource source,
                          reshade::api::resource dest);
    bool on_draw(reshade::api::command_list* cmd,
                 uint32_t vertex_or_index_count, uint32_t instance_count,
                 uint32_t first_vertex_or_index, int32_t vertex_offset,
                 uint32_t first_instance, bool is_indexed);
    void on_present(reshade::api::command_queue* queue, reshade::api::swapchain* swapchain);

    EngineStatus get_status() const;

private:
    UpscalerEngine() = default;

    struct PipelineInfo {
        uint32_t hash         = 0;
        bool     is_trigger   = false;
        bool     is_composite = false;
    };

    void handle_postfx_trigger(ID3D11DeviceContext* ctx);
    void probe_candidate_postfx_draw(ID3D11DeviceContext* ctx);
    void resolve_scene_color(ID3D11DeviceContext* ctx,
                             ID3D11Texture2D* scene_tex,
                             ID3D11ShaderResourceView* t5_srv,
                             const D3D11_TEXTURE2D_DESC& scene_desc,
                             bool from_composite_fallback);
    bool handle_upscale_chain(ID3D11DeviceContext* ctx, bool is_composite,
                              uint32_t count, uint32_t instance_count,
                              uint32_t first_vertex_or_index, int32_t vertex_offset,
                              uint32_t first_instance, bool is_indexed);
    ID3D11ShaderResourceView* get_or_create_depth_srv(ID3D11Texture2D* depth_tex, int cache_slot);
    void update_backend_vram_for_mode(AAMode mode);
    void update_live_lod_bias();
    void rebuild_sampler_table_locked();
    void invalidate_resource_on_main_thread(uint64_t res_handle);
    void invalidate_view_on_main_thread(uint64_t view_handle);
    void flush_pending_destroyed_resources();
    void sync_cached_statuses();
    void init_gpu_timers();
    void release_gpu_timers();
    void poll_gpu_timers(ID3D11DeviceContext* ctx);
    void poll_hotkeys();
    bool is_immediate_context(reshade::api::command_list* cmd) noexcept;

    struct RedirectTarget {
        ID3D11Texture2D*                 orig_tex = nullptr;
        DXGI_FORMAT                      tex_fmt  = DXGI_FORMAT_UNKNOWN;
        DXGI_FORMAT                      view_fmt = DXGI_FORMAT_UNKNOWN;
        uint32_t                         w = 0, h = 0;
        ComPtr<ID3D11Texture2D>          tex;
        ComPtr<ID3D11RenderTargetView>   rtv;
        ComPtr<ID3D11ShaderResourceView> srv;

        void reset() {
            orig_tex = nullptr;
            tex_fmt = view_fmt = DXGI_FORMAT_UNKNOWN;
            w = h = 0;
            srv.Reset();
            rtv.Reset();
            tex.Reset();
        }
    };
    RedirectTarget* get_or_create_redirect_target(ID3D11Texture2D* orig_tex, DXGI_FORMAT tex_fmt, DXGI_FORMAT view_fmt);
    void release_redirect_targets();

    std::filesystem::path addon_dir_;
    mutable std::mutex    mutex_;

    ID3D11Device*                dev11_     = nullptr;
    ComPtr<ID3D11DeviceContext>  imm_ctx11_;
    std::atomic<bool>            ready_{false};

    uint32_t display_w_ = 0;
    uint32_t display_h_ = 0;
    uint32_t render_w_  = 0;
    uint32_t render_h_  = 0;

    // Lock-free O(1) pipeline hash table (double-buffered, packed atomic payload)
    static constexpr uint32_t kPipeTableSize = 512;
    static constexpr uint32_t kPipeTableMask = kPipeTableSize - 1;
    struct FastPipeSlot {
        std::atomic<uint64_t> handle{0};
        std::atomic<uint64_t> payload{0}; // [0..31] hash, [32..39] flags (bit 0 = trigger, bit 1 = composite)
    };
    void rebuild_fast_pipe_table_locked();

    struct UnknownPsInfo {
        uint32_t hash      = 0;
        uint32_t code_size = 0;
    };
    struct CandidatePsLog {
        uint64_t handle        = 0;
        uint32_t hash          = 0;
        uint32_t rtv_w         = 0;
        uint32_t rtv_h         = 0;
        uint32_t code_size     = 0;
        uint32_t in_fmt        = 0;
        uint32_t out_fmt       = 0;
        uint8_t  srv_slot      = 5;
        bool     is_half_res   = false;
        bool     is_hdr_to_ldr = false;
        bool     is_known_trig = false;
        bool     is_known_comp = false;
        bool     has_vs_t1     = false;
    };
    static constexpr size_t   kMaxUnknownPsTrack   = 4096;
    static constexpr size_t   kMaxCandidatePsLog   = 5;
    static constexpr uint32_t kMaxAutoLearnedPipes = 16;

    std::unordered_map<uint64_t, PipelineInfo>     pipelines_;
    std::unordered_map<uint64_t, UnknownPsInfo>    unknown_ps_hashes_;
    std::array<CandidatePsLog, kMaxCandidatePsLog> candidate_ps_{};
    uint32_t candidate_ps_count_   = 0;
    uint8_t  composite_scene_slot_ = 5;
    uint32_t auto_learned_count_   = 0;
    bool     auto_learned_postfx_  = false;
    uint32_t auto_reprobe_miss_    = 0;
    uint64_t last_present_cam_cap_ = 0;
    std::array<FastPipeSlot, kPipeTableSize>    pipe_tables_[2]{};
    uint64_t cur_ps_handle_       = 0;
    bool     cur_ps_is_trigger_   = false;
    bool     cur_ps_is_composite_ = false;
    uint32_t cur_ps_hash_         = 0;

    void update_draw_hook_mask() noexcept {
        const uint8_t m = (cur_ps_is_trigger_ ? 1u : 0u) |
                          (cur_ps_is_composite_ ? 2u : 0u) |
                          (upscale_redirect_active_ ? 4u : 0u) |
                          (probe_candidate_shaders_.load(std::memory_order_relaxed) ? 8u : 0u);
        if (draw_hook_mask_.load(std::memory_order_relaxed) != m) {
            draw_hook_mask_.store(m, std::memory_order_relaxed);
        }
    }

    // Lock-free O(1) view-to-resource cache for immediate-context texture-identity tracking
    static constexpr uint32_t kViewCacheSize = 64;
    static constexpr uint32_t kViewCacheMask = kViewCacheSize - 1;
    struct ViewResSlot {
        std::atomic<uint64_t> view_handle{0};
        std::atomic<uint64_t> res_handle{0};
    };
    std::array<ViewResSlot, kViewCacheSize> view_res_cache_{};
    void clear_view_res_cache();
    uint64_t resolve_view_resource(reshade::api::device* dev, reshade::api::resource_view view);

    // Live Texture LOD Bias sampler cloning & double-buffered lock-free O(1) override table
    static constexpr uint32_t kSamplerTableSize    = 256;
    static constexpr uint32_t kSamplerTableMask    = kSamplerTableSize - 1;
    static constexpr uint32_t kRetiredSamplerRings = 3;
    struct AnisoSamplerEntry {
        D3D11_SAMPLER_DESC         orig_desc{};
        ComPtr<ID3D11SamplerState> biased_clone;
    };
    struct FastSamplerSlot {
        std::atomic<uint64_t>            orig_handle{0};
        std::atomic<ID3D11SamplerState*> biased_ptr{nullptr};
    };
    std::unordered_map<uint64_t, AnisoSamplerEntry> aniso_samplers_;
    std::array<FastSamplerSlot, kSamplerTableSize>  sampler_tables_[2]{};
    std::vector<ComPtr<ID3D11SamplerState>>         retired_samplers_[kRetiredSamplerRings];
    uint32_t                                        retired_sampler_idx_ = 0;
    int               applied_bias_bucket_ = 0;
    std::atomic<bool> samplers_dirty_{false};

    // Cross-thread deferred resource/view destruction queue
    std::mutex            destroy_mutex_;
    std::vector<uint64_t> pending_destroyed_res_;
    std::vector<uint64_t> pending_destroyed_views_;
    std::atomic<bool>     invalidate_all_caches_{false};

    // Dedicated cache line for read-mostly cross-thread atomics (eliminates false sharing with main-thread state)
    alignas(64) std::atomic<uint32_t> active_pipe_table_{0};
    std::atomic<uint32_t>             known_pipe_count_{0};
    std::atomic<uint32_t>             active_sampler_table_{0};
    std::atomic<bool>                 live_bias_active_{false};
    std::atomic<bool>                 msaa_detected_{false};
    std::atomic<uint8_t>              draw_hook_mask_{0}; // bit 0 = trigger, bit 1 = composite, bit 2 = upscale redirect, bit 3 = candidate PS probe
    std::atomic<bool>                 first_resolve_done_{false};
    std::atomic<bool>                 probe_candidate_shaders_{false};
    std::atomic<bool>                 logged_missing_shaders_{false};
    std::atomic<uint64_t>             confirmed_scene_depth_{0};
    std::atomic<uint64_t>             imm_cmd_native_{0};
    std::atomic<DWORD>                main_render_tid_{0};
    std::atomic<float>                expected_aspect_{0.0f};
    std::atomic<uint32_t>             consecutive_failures_{0};

    // Separate cache line for per-frame cross-thread scene-window flags
    alignas(64) std::atomic<bool>     in_scene_window_{false};
    std::atomic<bool>                 on_scene_depth_{false};
    std::atomic<bool>                 on_scene_color_{false};
    std::atomic<bool>                 resolved_this_frame_{false};
    std::atomic<uint64_t>             last_imm_dsv_handle_{0};
    std::atomic<uint64_t>             last_imm_dsv_res_{0};
    std::atomic<uint64_t>             last_imm_rtv0_handle_{0};
    std::atomic<uint64_t>             last_imm_rtv0_res_{0};

    // Main-render-thread-only hot-path state (isolated on its own cache line)
    alignas(64) uint64_t              scene_dsv_handle_       = 0;
    uint64_t                          scene_depth_handle_     = 0;
    uint64_t                          pre_glass_depth_handle_ = 0; // First full-res depth copy this frame
    uint64_t                          confirmed_scene_color_[2] = { 0, 0 }; // Dual ping-pong HDR scene color targets
    uint32_t                          missed_confirmed_frames_     = 0;
    uint32_t                          triggers_this_frame_         = 0;
    uint32_t                          expected_triggers_per_frame_ = 1;
    bool                              logged_rain_mid_trigger_     = false;
    std::array<uint64_t, 16>          reflection_dsvs_{};
    uint32_t                          reflection_dsv_count_        = 0;
    bool                              logged_reflection_dsv_       = false;
    bool                              first_trigger_logged_        = false;
    bool                              first_resolve_logged_        = false;
    bool                              attempted_resolve_this_frame_= false;
    bool                              last_upscaling_active_       = false;

    bool is_reflection_dsv(uint64_t h) const noexcept {
        for (uint32_t i = 0; i < reflection_dsv_count_; ++i) {
            if (reflection_dsvs_[i] == h) return true;
        }
        return false;
    }
    void blacklist_reflection_dsv(uint64_t h) noexcept {
        if (h == 0 || is_reflection_dsv(h)) return;
        if (reflection_dsv_count_ < reflection_dsvs_.size()) {
            reflection_dsvs_[reflection_dsv_count_++] = h;
        }
    }

    ComPtr<ID3D11Texture2D>          scene_depth_;
    ComPtr<ID3D11Texture2D>          pre_glass_depth_;
    ComPtr<ID3D11Texture2D>          exposure_tex_;
    ComPtr<ID3D11Texture2D>          cached_depth_src_[2];
    ComPtr<ID3D11ShaderResourceView> cached_depth_srv_[2];

    // Upscaled output for Frame Scaling < 1.000
    ComPtr<ID3D11Texture2D>          last_scene_tex_;
    ComPtr<ID3D11Texture2D>          upscaled_tex_;
    ComPtr<ID3D11ShaderResourceView> upscaled_srv_;
    std::array<RedirectTarget, 4>    redirect_targets_{};
    uint32_t                         redirect_evict_idx_ = 0;
    bool                             has_upscaled_this_frame_ = false;
    bool                             upscale_redirect_active_ = false;
    bool                             logged_upscale_redirect_ = false;
    bool                             logged_upscale_deliver_  = false;
    uint32_t                         last_scene_t5_w_ = 0;
    uint32_t                         last_scene_t5_h_ = 0;

    // Sampler LOD bias stats (atomic for safe UI reads)
    std::atomic<float>    applied_lod_bias_{0.0f};
    std::atomic<uint32_t> biased_samplers_{0};

    // Triple-buffered non-blocking D3D11 GPU timer
    static constexpr uint32_t kTimerRing = 3;
    struct GpuTimerSlot {
        ComPtr<ID3D11Query> disjoint;
        ComPtr<ID3D11Query> ts_start;
        ComPtr<ID3D11Query> ts_end;
        bool in_flight = false;
    };
    GpuTimerSlot timer_ring_[kTimerRing]{};
    uint32_t     timer_idx_          = 0;
    float        upscaler_gpu_ms_    = 0.0f;
    float        gpu_ms_window_[5]   = {};
    uint32_t     gpu_ms_window_cnt_  = 0;
    uint32_t     gpu_ms_window_head_ = 0;

    // Timing, VRAM, Hotkeys & Toast diagnostics
    LARGE_INTEGER         qpc_freq_{};
    LARGE_INTEGER         last_present_qpc_{};
    LARGE_INTEGER         last_vram_qpc_{};
    ComPtr<IDXGIAdapter3> adapter3_;
    uint32_t              vram_used_mb_   = 0;
    uint32_t              vram_budget_mb_ = 0;
    uint32_t              vram_shared_mb_ = 0;
    float                 frame_time_ms_  = 16.67f;
    float                 fps_smoothed_   = 60.0f;
    std::array<float, 60> frametime_history_{};
    uint32_t              frametime_head_ = 0;
    uint64_t              resolves_total_ = 0;
    AAMode                active_backend_ = AAMode::Off;
    AAMode                last_mode_      = AAMode::Off;
    AAMode                last_nonzero_mode_ = AAMode::DLSS;
    bool                  fallback_to_taa_= false;

    bool                  f9_was_down_  = false;
#ifdef MAJESTIC_DEV_CAPTURE
    bool                  f11_was_down_ = false;
#endif
    std::string           toast_text_;
    float                 toast_remaining_s_ = 0.0f;
    std::string           cached_dlss_status_ = "Not initialized";
    std::string           cached_fsr_status_  = "Not initialized";

    // Subsystems
    CameraTracker camera_;
    D3D12Interop  d3d12_;
    BackendTAA    taa_;
    BackendDLSS   dlss_;
    BackendFSR3   fsr3_;
#ifdef MAJESTIC_DEV_CAPTURE
    FrameCapture  capture_;
#endif
};
#pragma warning(pop)

} // namespace gtav_up
