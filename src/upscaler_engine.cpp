#include "upscaler_engine.h"
#include "device_gate.h"
#include "gtav_hashes.h"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <sstream>

namespace gtav_up {

static thread_local float tls_created_sampler_bias_delta = 0.0f;
static thread_local bool  tls_in_clone_sampler = false;

struct ScopedCloneSamplerGuard {
    bool prev;
    ScopedCloneSamplerGuard() noexcept : prev(tls_in_clone_sampler) { tls_in_clone_sampler = true; }
    ~ScopedCloneSamplerGuard() noexcept { tls_in_clone_sampler = prev; }
    ScopedCloneSamplerGuard(const ScopedCloneSamplerGuard&) = delete;
    ScopedCloneSamplerGuard& operator=(const ScopedCloneSamplerGuard&) = delete;
};

static inline uint32_t hash_ptr64(uint64_t x) noexcept {
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    return static_cast<uint32_t>(x);
}

static inline bool is_hdr_float_format(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
        case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        case DXGI_FORMAT_R11G11B10_FLOAT:
            return true;
        default:
            return false;
    }
}

static inline bool is_ldr_unorm_format(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        case DXGI_FORMAT_R10G10B10A2_UNORM:
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:
            return true;
        default:
            return false;
    }
}

UpscalerEngine& UpscalerEngine::instance() {
    // Intentionally heap-allocated without static destructor so process termination
    // (DLL_PROCESS_DETACH with lpReserved != nullptr) NEVER releases D3D11/D3D12 COM objects under OS loader lock.
    static UpscalerEngine* const inst = new UpscalerEngine();
    return *inst;
}

bool UpscalerEngine::is_immediate_context(reshade::api::command_list* cmd) noexcept {
    if (!cmd) return false;
    const uint64_t nat = cmd->get_native();
    if (nat == 0) return false;
    const uint64_t cached = imm_cmd_native_.load(std::memory_order_acquire);
    if (cached != 0)
        return nat == cached;
    if (!device_gate::is_game_device(cmd->get_device()))
        return false;
    auto* ctx = reinterpret_cast<ID3D11DeviceContext*>(nat);
    if (ctx->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE) {
        imm_cmd_native_.store(nat, std::memory_order_release);
        return true;
    }
    return false;
}

void UpscalerEngine::push_toast(const std::string& msg, float duration_s) {
    std::lock_guard<std::mutex> lock(mutex_);
    toast_text_ = msg;
    toast_remaining_s_ = duration_s;
}

#ifdef MAJESTIC_DEV_CAPTURE
void UpscalerEngine::request_dev_capture() {
    capture_.request_capture();
    const bool ru = (config_get().ui_language == 0);
    push_toast(ru ? "Захват 4 сырых кадров (HDR/Depth/MV)..." : "Capturing 4 raw frames (HDR/Depth/MV)...", 2.8f);
}
#endif

void UpscalerEngine::init_gpu_timers() {
    if (!dev11_) return;
    D3D11_QUERY_DESC dq{};
    dq.Query = D3D11_QUERY_TIMESTAMP_DISJOINT;
    D3D11_QUERY_DESC tq{};
    tq.Query = D3D11_QUERY_TIMESTAMP;
    for (auto& s : timer_ring_) {
        dev11_->CreateQuery(&dq, &s.disjoint);
        dev11_->CreateQuery(&tq, &s.ts_start);
        dev11_->CreateQuery(&tq, &s.ts_end);
        s.in_flight = false;
    }
    timer_idx_ = 0;
    upscaler_gpu_ms_ = 0.0f;
    gpu_ms_window_cnt_ = 0;
    gpu_ms_window_head_ = 0;
}

void UpscalerEngine::release_gpu_timers() {
    for (auto& s : timer_ring_) {
        s.ts_end.Reset();
        s.ts_start.Reset();
        s.disjoint.Reset();
        s.in_flight = false;
    }
    upscaler_gpu_ms_ = 0.0f;
    gpu_ms_window_cnt_ = 0;
    gpu_ms_window_head_ = 0;
}

void UpscalerEngine::poll_gpu_timers(ID3D11DeviceContext* ctx) {
    if (!ctx) return;
    // Poll all in-flight slots (oldest first) so a slow GPU frame can never deadlock the ring
    for (uint32_t step = 0; step < kTimerRing; ++step) {
        uint32_t idx = (timer_idx_ + step) % kTimerRing;
        auto& s = timer_ring_[idx];
        if (!s.in_flight || !s.disjoint || !s.ts_start || !s.ts_end)
            continue;

        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disj{};
        if (ctx->GetData(s.disjoint.Get(), &disj, sizeof(disj), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK)
            continue;

        uint64_t t0 = 0, t1 = 0;
        if (ctx->GetData(s.ts_start.Get(), &t0, sizeof(t0), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK ||
            ctx->GetData(s.ts_end.Get(),   &t1, sizeof(t1), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK)
            continue;

        s.in_flight = false;
        if (!disj.Disjoint && disj.Frequency > 0 && t1 >= t0) {
            float ms = static_cast<float>(double(t1 - t0) * 1000.0 / double(disj.Frequency));
            // Discard impossible queue-drain / screenshot / driver-preemption spikes (> frame time)
            const float max_plausible = std::clamp(frame_time_ms_ * 1.15f, 8.0f, 35.0f);
            if (ms > 0.0f && ms <= max_plausible) {
                gpu_ms_window_[gpu_ms_window_head_] = ms;
                gpu_ms_window_head_ = (gpu_ms_window_head_ + 1) % 5;
                if (gpu_ms_window_cnt_ < 5) gpu_ms_window_cnt_++;

                float sorted[5];
                for (uint32_t i = 0; i < gpu_ms_window_cnt_; ++i) sorted[i] = gpu_ms_window_[i];
                std::sort(sorted, sorted + gpu_ms_window_cnt_);
                float med = sorted[gpu_ms_window_cnt_ / 2];
                upscaler_gpu_ms_ = (upscaler_gpu_ms_ < 0.001f) ? med : (upscaler_gpu_ms_ * 0.85f + med * 0.15f);
            }
        }
    }
}

void UpscalerEngine::on_init_device(reshade::api::device* dev) {
    config_ensure_initialized();
    if (!device_gate::on_init_device(dev))
        return;

    std::lock_guard<std::mutex> lock(mutex_);
    if (ready_.load(std::memory_order_relaxed)) return;

    dev11_ = reinterpret_cast<ID3D11Device*>(dev->get_native());
    if (!dev11_) return;
    dev11_->GetImmediateContext(&imm_ctx11_);

    QueryPerformanceFrequency(&qpc_freq_);
    QueryPerformanceCounter(&last_present_qpc_);
    last_vram_qpc_.QuadPart = 0;

    ComPtr<IDXGIDevice> dxgi_dev;
    if (SUCCEEDED(dev11_->QueryInterface(IID_PPV_ARGS(&dxgi_dev))) && dxgi_dev) {
        ComPtr<IDXGIAdapter> adapter;
        if (SUCCEEDED(dxgi_dev->GetAdapter(&adapter)) && adapter) {
            adapter->QueryInterface(IID_PPV_ARGS(&adapter3_));
        }
    }

    {
        ScopedCloneSamplerGuard clone_guard;
        if (!taa_.init(dev11_)) {
            log_error("Core TAA/MotionVectors compute initialization failed.");
            imm_ctx11_.Reset();
            adapter3_.Reset();
            dev11_ = nullptr;
            return;
        }
    }

    init_gpu_timers();
    ready_.store(true, std::memory_order_release);
    log_info("Upscaler engine ready on GTA V D3D11 device.");
}

void UpscalerEngine::on_destroy_device(reshade::api::device* dev) {
    if (!device_gate::is_game_device(dev)) return;

    // Extract sampler maps/rings and clear shared UI strings under mutex_, then release ALL D3D11/NGX/D3D12
    // COM objects OUTSIDE mutex_ so synchronous ReShade destroy_sampler / destroy_pipeline callbacks can NEVER
    // re-enter mutex_ on the same thread (MSVC std::mutex recursive lock -> std::terminate / abort()).
    std::unordered_map<uint64_t, AnisoSamplerEntry> old_samplers;
    std::vector<ComPtr<ID3D11SamplerState>> old_retired[kRetiredSamplerRings];
    ID3D11Device*                old_dev11 = nullptr;
    ComPtr<ID3D11DeviceContext>  old_ctx11;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        ready_.store(false, std::memory_order_release);
        old_dev11 = dev11_;
        old_ctx11 = std::move(imm_ctx11_);
        dev11_    = nullptr;

        old_samplers.swap(aniso_samplers_);
        for (auto& tbl : sampler_tables_) {
            for (auto& s : tbl) {
                s.orig_handle.store(0, std::memory_order_relaxed);
                s.biased_ptr.store(nullptr, std::memory_order_relaxed);
            }
        }
        active_sampler_table_.store(0, std::memory_order_release);
        for (uint32_t i = 0; i < kRetiredSamplerRings; ++i) {
            old_retired[i].swap(retired_samplers_[i]);
        }
        retired_sampler_idx_ = 0;
        live_bias_active_.store(false, std::memory_order_release);
        applied_bias_bucket_ = 0;
        samplers_dirty_.store(false, std::memory_order_relaxed);
        biased_samplers_.store(0, std::memory_order_relaxed);
        applied_lod_bias_.store(0.0f, std::memory_order_relaxed);

        pipelines_.clear();
        unknown_ps_hashes_.clear();
        for (auto& tbl : pipe_tables_) {
            for (auto& s : tbl) {
                s.handle.store(0, std::memory_order_relaxed);
                s.payload.store(0, std::memory_order_relaxed);
            }
        }
        active_pipe_table_.store(0, std::memory_order_release);
        known_pipe_count_.store(0, std::memory_order_release);

        cached_dlss_status_ = "Not initialized";
        cached_fsr_status_  = "Not initialized";
    }

    // Disengage device_gate immediately after clearing ready_/live_bias_active_ so no ReShade
    // callbacks can re-enter UpscalerEngine during COM / backend teardown.
    device_gate::on_destroy_device(dev);

    {
        ScopedCloneSamplerGuard clone_guard;
        old_samplers.clear();
        for (auto& ring : old_retired) ring.clear();
    }

    {
        std::lock_guard<std::mutex> dlock(destroy_mutex_);
        pending_destroyed_res_.clear();
        pending_destroyed_views_.clear();
        invalidate_all_caches_.store(false, std::memory_order_relaxed);
    }

    release_gpu_timers();
#ifdef MAJESTIC_DEV_CAPTURE
    capture_.release();
#endif
    {
        ScopedCloneSamplerGuard clone_guard;
        fsr3_.shutdown(d3d12_);
        dlss_.shutdown(old_dev11, old_ctx11.Get());
        d3d12_.shutdown();
        taa_.shutdown();
    }
    camera_.reset();

    clear_view_res_cache();
    release_redirect_targets();
    last_scene_tex_.Reset();
    upscaled_srv_.Reset();
    upscaled_tex_.Reset();
    has_upscaled_this_frame_ = false;
    upscale_redirect_active_ = false;
    logged_upscale_redirect_ = false;
    logged_upscale_deliver_  = false;
    for (int i = 0; i < 2; ++i) {
        cached_depth_srv_[i].Reset();
        cached_depth_src_[i].Reset();
    }
    exposure_tex_.Reset();
    pre_glass_depth_.Reset();
    scene_depth_.Reset();
    cur_ps_handle_ = 0;
    cur_ps_is_trigger_ = false;
    cur_ps_is_composite_ = false;
    cur_ps_hash_ = 0;
    candidate_ps_count_ = 0;
    composite_scene_slot_ = 5;
    auto_learned_count_ = 0;
    auto_learned_postfx_ = false;
    auto_reprobe_miss_ = 0;
    last_present_cam_cap_ = 0;
    first_resolve_done_.store(false, std::memory_order_release);
    probe_candidate_shaders_.store(false, std::memory_order_release);
    update_draw_hook_mask();
    scene_dsv_handle_ = 0;
    scene_depth_handle_ = 0;
    pre_glass_depth_handle_ = 0;
    confirmed_scene_depth_.store(0, std::memory_order_release);
    confirmed_scene_color_[0] = 0;
    confirmed_scene_color_[1] = 0;
    imm_cmd_native_.store(0, std::memory_order_release);
    last_imm_dsv_handle_.store(0, std::memory_order_relaxed);
    last_imm_dsv_res_.store(0, std::memory_order_relaxed);
    last_imm_rtv0_handle_.store(0, std::memory_order_relaxed);
    last_imm_rtv0_res_.store(0, std::memory_order_relaxed);
    main_render_tid_.store(0, std::memory_order_release);
    missed_confirmed_frames_ = 0;
    triggers_this_frame_ = 0;
    expected_triggers_per_frame_ = 1;
    logged_rain_mid_trigger_ = false;
    reflection_dsv_count_ = 0;
    logged_reflection_dsv_ = false;
    in_scene_window_.store(false, std::memory_order_release);
    on_scene_depth_.store(false, std::memory_order_relaxed);
    on_scene_color_.store(false, std::memory_order_relaxed);
    resolved_this_frame_.store(false, std::memory_order_relaxed);
    msaa_detected_.store(false, std::memory_order_relaxed);

    old_ctx11.Reset();
    adapter3_.Reset();
    vram_used_mb_ = vram_budget_mb_ = vram_shared_mb_ = 0;
    last_vram_qpc_.QuadPart = 0;
    render_w_ = render_h_ = 0;
    display_w_ = display_h_ = 0;
    expected_aspect_.store(0.0f, std::memory_order_relaxed);
    first_trigger_logged_ = false;
    first_resolve_logged_ = false;
    attempted_resolve_this_frame_ = false;
    last_upscaling_active_ = false;
    logged_missing_shaders_.store(false, std::memory_order_relaxed);
    consecutive_failures_.store(0, std::memory_order_relaxed);
    active_backend_ = AAMode::Off;
    last_mode_ = AAMode::Off;
    fallback_to_taa_ = false;
}

void UpscalerEngine::on_init_swapchain(reshade::api::swapchain* swapchain, bool resize) {
    (void)resize;
    config_ensure_initialized();
    if (!device_gate::on_init_swapchain(swapchain))
        return;

    reshade::api::device* dev = swapchain->get_device();
    if (!ready_.load(std::memory_order_acquire)) {
        on_init_device(dev);
    }

    if (auto bb = swapchain->get_back_buffer(0); bb.handle != 0) {
        auto desc = dev->get_resource_desc(bb);
        const bool dim_changed = (display_w_ != desc.texture.width || display_h_ != desc.texture.height);
        if (dim_changed) {
            release_redirect_targets();
            clear_view_res_cache();
            taa_.release_scene_rtv_cache();
        }
        display_w_ = desc.texture.width;
        display_h_ = desc.texture.height;
        expected_aspect_.store(
            display_h_ > 0 ? (static_cast<float>(display_w_) / static_cast<float>(display_h_)) : 0.0f,
            std::memory_order_release);
        main_render_tid_.store(GetCurrentThreadId(), std::memory_order_release);
        std::ostringstream oss;
        oss << "swapchain ready: " << display_w_ << "x" << display_h_
            << " (settings.xml FrameScaling=" << config_get().detected_frame_scaling << ")";
        log_info(oss.str());
    }
}

void UpscalerEngine::on_destroy_swapchain(reshade::api::swapchain* swapchain, bool resize) {
    if (!swapchain || !device_gate::is_game_swapchain(swapchain))
        return;

    in_scene_window_.store(false, std::memory_order_release);
    on_scene_depth_.store(false, std::memory_order_relaxed);
    on_scene_color_.store(false, std::memory_order_relaxed);
    resolved_this_frame_.store(false, std::memory_order_relaxed);
    attempted_resolve_this_frame_ = false;
    last_upscaling_active_        = false;
    msaa_detected_.store(false, std::memory_order_relaxed);
    has_upscaled_this_frame_ = false;
    upscale_redirect_active_ = false;
    cur_ps_handle_           = 0;
    cur_ps_is_trigger_       = false;
    cur_ps_is_composite_     = false;
    cur_ps_hash_             = 0;
    update_draw_hook_mask();

    // Flush & release resolution-dependent backend features/targets OUTSIDE mutex_ so NGX/D3D11
    // internal sampler/shader releases never race with ResizeBuffers or re-enter mutex_.
    if (imm_ctx11_) {
        imm_ctx11_->Flush();
    }
#ifdef MAJESTIC_DEV_CAPTURE
    capture_.release();
#endif
    {
        ScopedCloneSamplerGuard clone_guard;
        dlss_.release_feature(dev11_, imm_ctx11_.Get());
        dlss_.reset_failure_state();
        fsr3_.release_context(d3d12_);
        fsr3_.reset_failure_state();
        taa_.release_targets();
    }
    camera_.mark_cut();

    {
        std::lock_guard<std::mutex> dlock(destroy_mutex_);
        pending_destroyed_res_.clear();
        pending_destroyed_views_.clear();
        invalidate_all_caches_.store(false, std::memory_order_relaxed);
    }

    clear_view_res_cache();
    release_redirect_targets();
    last_scene_tex_.Reset();
    upscaled_srv_.Reset();
    upscaled_tex_.Reset();
    for (int i = 0; i < 2; ++i) {
        cached_depth_srv_[i].Reset();
        cached_depth_src_[i].Reset();
    }
    exposure_tex_.Reset();
    pre_glass_depth_.Reset();
    scene_depth_.Reset();
    render_w_ = render_h_ = 0;
    scene_dsv_handle_ = 0;
    scene_depth_handle_ = 0;
    pre_glass_depth_handle_ = 0;
    confirmed_scene_depth_.store(0, std::memory_order_release);
    confirmed_scene_color_[0] = 0;
    confirmed_scene_color_[1] = 0;
    last_imm_dsv_handle_.store(0, std::memory_order_relaxed);
    last_imm_dsv_res_.store(0, std::memory_order_relaxed);
    last_imm_rtv0_handle_.store(0, std::memory_order_relaxed);
    last_imm_rtv0_res_.store(0, std::memory_order_relaxed);
    missed_confirmed_frames_ = 0;
    triggers_this_frame_ = 0;
    expected_triggers_per_frame_ = 1;
    reflection_dsv_count_ = 0;
    logged_upscale_redirect_ = false;
    logged_upscale_deliver_  = false;
    sync_cached_statuses();

    device_gate::on_destroy_swapchain(swapchain, resize);
}

void UpscalerEngine::invalidate_resource_on_main_thread(uint64_t res_handle) {
    if (res_handle == 0) return;
    auto* raw_res = reinterpret_cast<ID3D11Resource*>(res_handle);
    taa_.invalidate_scene_rtv(raw_res);
    for (int i = 0; i < 2; ++i) {
        if (static_cast<ID3D11Resource*>(cached_depth_src_[i].Get()) == raw_res) {
            cached_depth_srv_[i].Reset();
            cached_depth_src_[i].Reset();
        }
    }
    for (auto& rt : redirect_targets_) {
        if (static_cast<ID3D11Resource*>(rt.orig_tex) == raw_res) {
            rt.reset();
        }
    }
    if (res_handle == confirmed_scene_depth_.load(std::memory_order_relaxed) || res_handle == scene_depth_handle_) {
        confirmed_scene_depth_.store(0, std::memory_order_release);
        scene_depth_handle_ = 0;
        scene_dsv_handle_   = 0;
        scene_depth_.Reset();
    }
    if (res_handle == pre_glass_depth_handle_ || static_cast<ID3D11Resource*>(pre_glass_depth_.Get()) == raw_res) {
        pre_glass_depth_handle_ = 0;
        pre_glass_depth_.Reset();
    }
    if (static_cast<ID3D11Resource*>(exposure_tex_.Get()) == raw_res) {
        exposure_tex_.Reset();
    }
    dlss_.invalidate_exposure_source(raw_res);
    taa_.invalidate_exposure_source(raw_res);
    if (res_handle == confirmed_scene_color_[0]) confirmed_scene_color_[0] = 0;
    if (res_handle == confirmed_scene_color_[1]) confirmed_scene_color_[1] = 0;
}

void UpscalerEngine::invalidate_view_on_main_thread(uint64_t view_handle) {
    if (view_handle == 0) return;
    if (scene_dsv_handle_ == view_handle) {
        scene_dsv_handle_ = 0;
    }
    for (uint32_t i = 0; i < reflection_dsv_count_; ) {
        if (reflection_dsvs_[i] == view_handle) {
            reflection_dsvs_[i] = reflection_dsvs_[--reflection_dsv_count_];
        } else {
            ++i;
        }
    }
}

void UpscalerEngine::flush_pending_destroyed_resources() {
    if (invalidate_all_caches_.exchange(false, std::memory_order_acq_rel)) {
        taa_.release_scene_rtv_cache();
        release_redirect_targets();
        for (int i = 0; i < 2; ++i) {
            cached_depth_srv_[i].Reset();
            cached_depth_src_[i].Reset();
        }
        if (exposure_tex_) {
            dlss_.invalidate_exposure_source(exposure_tex_.Get());
            taa_.invalidate_exposure_source(exposure_tex_.Get());
            exposure_tex_.Reset();
        }
        pre_glass_depth_.Reset();
        scene_depth_.Reset();
        confirmed_scene_depth_.store(0, std::memory_order_release);
        confirmed_scene_color_[0] = 0;
        confirmed_scene_color_[1] = 0;
        scene_dsv_handle_         = 0;
        scene_depth_handle_       = 0;
        pre_glass_depth_handle_   = 0;
        reflection_dsv_count_     = 0;
        clear_view_res_cache();
    }

    std::vector<uint64_t> local_res;
    std::vector<uint64_t> local_views;
    {
        std::lock_guard<std::mutex> dlock(destroy_mutex_);
        if (!pending_destroyed_res_.empty())   local_res.swap(pending_destroyed_res_);
        if (!pending_destroyed_views_.empty()) local_views.swap(pending_destroyed_views_);
    }
    for (uint64_t h : local_res) {
        invalidate_resource_on_main_thread(h);
    }
    for (uint64_t vh : local_views) {
        invalidate_view_on_main_thread(vh);
    }
}

void UpscalerEngine::sync_cached_statuses() {
    const std::string& ds = dlss_.status_text();
    const std::string& fs = fsr3_.status_text();
    std::lock_guard<std::mutex> lock(mutex_);
    if (ds != cached_dlss_status_) cached_dlss_status_ = ds;
    if (fs != cached_fsr_status_)  cached_fsr_status_  = fs;
}

void UpscalerEngine::on_destroy_resource(reshade::api::device* dev, reshade::api::resource res) {
    if (res.handle == 0 || !device_gate::is_game_device(dev))
        return;

    camera_.on_destroy_buffer(res.handle);

    for (auto& v : view_res_cache_) {
        if (v.res_handle.load(std::memory_order_relaxed) == res.handle) {
            // Clear only view_handle so a concurrent reader that already matched a live view never reads 0
            v.view_handle.store(0, std::memory_order_release);
        }
    }

    const DWORD mtid = main_render_tid_.load(std::memory_order_acquire);
    if (mtid != 0 && GetCurrentThreadId() == mtid) {
        invalidate_resource_on_main_thread(res.handle);
    } else {
        std::lock_guard<std::mutex> dlock(destroy_mutex_);
        if (pending_destroyed_res_.size() < 4096) {
            pending_destroyed_res_.push_back(res.handle);
        } else {
            invalidate_all_caches_.store(true, std::memory_order_release);
        }
    }
}

void UpscalerEngine::on_destroy_resource_view(reshade::api::device* dev, reshade::api::resource_view view) {
    if (view.handle == 0 || !device_gate::is_game_device(dev))
        return;

    uint32_t idx = hash_ptr64(view.handle) & kViewCacheMask;
    for (uint32_t step = 0; step < 8; ++step) {
        auto& slot = view_res_cache_[(idx + step) & kViewCacheMask];
        if (slot.view_handle.load(std::memory_order_relaxed) == view.handle) {
            slot.view_handle.store(0, std::memory_order_release);
        }
    }
    // Clear ONLY the handle via CAS so we never race with the immediate thread writing *_res_
    uint64_t expected_dsv = view.handle;
    last_imm_dsv_handle_.compare_exchange_strong(expected_dsv, 0, std::memory_order_acq_rel);
    uint64_t expected_rtv = view.handle;
    last_imm_rtv0_handle_.compare_exchange_strong(expected_rtv, 0, std::memory_order_acq_rel);

    const DWORD mtid = main_render_tid_.load(std::memory_order_acquire);
    if (mtid != 0 && GetCurrentThreadId() == mtid) {
        invalidate_view_on_main_thread(view.handle);
    } else {
        std::lock_guard<std::mutex> dlock(destroy_mutex_);
        if (pending_destroyed_views_.size() < 4096) {
            pending_destroyed_views_.push_back(view.handle);
        } else {
            invalidate_all_caches_.store(true, std::memory_order_release);
        }
    }
}

bool UpscalerEngine::on_create_sampler(reshade::api::device* dev, reshade::api::sampler_desc& desc) {
    tls_created_sampler_bias_delta = 0.0f;
    if (tls_in_clone_sampler || !dev || !device_gate::is_game_device(dev))
        return false;

    const Config& cfg = config_get();
    // When Live LOD Bias is enabled, keep original samplers unbiased so live slider / Frame Scaling
    // can freely move bias up and down (including back to 0.00) without restarting GTA V!
    if (cfg.live_lod_bias || cfg.mode == AAMode::Off)
        return false;

    if (desc.filter != reshade::api::filter_mode::anisotropic) {
        return false;
    }

    float bias = cfg.active_lod_bias();
    if (cfg.mode != AAMode::TAA && cfg.detected_frame_scaling > 0.1f && cfg.detected_frame_scaling < 0.999f) {
        bias += std::log2(cfg.detected_frame_scaling);
    }

    if (std::fabs(bias) < 0.001f)
        return false;

    float orig_bias = desc.mip_lod_bias;
    desc.mip_lod_bias = std::clamp(desc.mip_lod_bias + bias, -15.99f, 15.99f);
    tls_created_sampler_bias_delta = desc.mip_lod_bias - orig_bias;
    applied_lod_bias_.store(bias, std::memory_order_relaxed);
    biased_samplers_.fetch_add(1, std::memory_order_relaxed);
    return true;
}

void UpscalerEngine::on_init_sampler(
    reshade::api::device* dev,
    const reshade::api::sampler_desc& desc,
    reshade::api::sampler sampler) {

    const float created_delta = tls_created_sampler_bias_delta;
    tls_created_sampler_bias_delta = 0.0f;

    if (tls_in_clone_sampler || sampler.handle == 0 || !device_gate::is_game_device(dev))
        return;

    if (desc.filter != reshade::api::filter_mode::anisotropic) {
        return;
    }

    auto* native = reinterpret_cast<ID3D11SamplerState*>(sampler.handle);
    D3D11_SAMPLER_DESC d3d_desc{};
    native->GetDesc(&d3d_desc);
    // Recover true unbiased game MipLODBias if startup on_create_sampler modified it (prevents 2x bias on 0->1 toggle)
    d3d_desc.MipLODBias -= created_delta;

    std::lock_guard<std::mutex> lock(mutex_);
    auto& entry = aniso_samplers_[sampler.handle];
    entry.orig_desc = d3d_desc;
    if (entry.biased_clone) {
        retired_samplers_[retired_sampler_idx_].push_back(std::move(entry.biased_clone));
    }
    samplers_dirty_.store(true, std::memory_order_release);
}

void UpscalerEngine::on_destroy_sampler(reshade::api::device* dev, reshade::api::sampler sampler) {
    if (tls_in_clone_sampler || sampler.handle == 0 || !device_gate::is_game_device(dev))
        return;
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = aniso_samplers_.find(sampler.handle);
    if (it != aniso_samplers_.end()) {
        // Retire old COM sampler to the 3-frame ring and defer table rebuild to on_present()
        // so batch sampler destruction never flips sampler_tables_[0 <-> 1] under deferred readers.
        if (it->second.biased_clone) {
            retired_samplers_[retired_sampler_idx_].push_back(std::move(it->second.biased_clone));
        }
        aniso_samplers_.erase(it);
        samplers_dirty_.store(true, std::memory_order_release);
    }
}

void UpscalerEngine::rebuild_sampler_table_locked() {
    // Double-buffered swap: build into the inactive table and atomically publish so deferred
    // worker threads reading sampler_tables_[active] never observe an empty or partially-built table
    const uint32_t cur_active = active_sampler_table_.load(std::memory_order_relaxed);
    const uint32_t next_idx   = 1u - cur_active;
    auto& next_tbl = sampler_tables_[next_idx];

    for (auto& s : next_tbl) {
        s.orig_handle.store(0, std::memory_order_relaxed);
        s.biased_ptr.store(nullptr, std::memory_order_relaxed);
    }
    uint32_t active_cnt = 0;
    for (const auto& kv : aniso_samplers_) {
        if (!kv.second.biased_clone) continue;
        uint32_t idx = hash_ptr64(kv.first) & kSamplerTableMask;
        for (uint32_t step = 0; step < kSamplerTableSize; ++step) {
            auto& slot = next_tbl[(idx + step) & kSamplerTableMask];
            if (slot.orig_handle.load(std::memory_order_relaxed) == 0) {
                slot.biased_ptr.store(kv.second.biased_clone.Get(), std::memory_order_relaxed);
                slot.orig_handle.store(kv.first, std::memory_order_release);
                active_cnt++;
                break;
            }
        }
    }
    biased_samplers_.store(active_cnt, std::memory_order_relaxed);
    active_sampler_table_.store(next_idx, std::memory_order_release);
    live_bias_active_.store(active_cnt > 0, std::memory_order_release);
}

void UpscalerEngine::update_live_lod_bias() {
    if (!dev11_) return;
    const Config& cfg = config_get();

    float desired = 0.0f;
    if (cfg.live_lod_bias && cfg.mode != AAMode::Off && !msaa_detected_.load(std::memory_order_relaxed)) {
        desired = cfg.active_lod_bias();
        float live_scale = (display_w_ > 0 && render_w_ > 0)
            ? (static_cast<float>(render_w_) / static_cast<float>(display_w_))
            : cfg.detected_frame_scaling;
        const AAMode eff_mode = (resolves_total_ > 0) ? active_backend_ : cfg.mode;
        const bool aspect_ok = (render_h_ == 0 || display_h_ == 0) ||
            (std::fabs((static_cast<float>(render_w_) / static_cast<float>(render_h_)) -
                       (static_cast<float>(display_w_) / static_cast<float>(display_h_))) < 0.08f);
        const bool upscaling_effective = (resolves_total_ > 0)
            ? last_upscaling_active_
            : (eff_mode != AAMode::TAA && live_scale > 0.1f && live_scale < 0.995f && aspect_ok);
        if (upscaling_effective && live_scale > 0.1f && live_scale < 0.995f) {
            desired += std::log2(live_scale);
        }
    }

    int bucket = static_cast<int>(std::lround(desired * 20.0f)); // 0.05 step granularity
    if (bucket == applied_bias_bucket_ && !samplers_dirty_.load(std::memory_order_acquire))
        return;

    float quantized = static_cast<float>(bucket) * 0.05f;
    std::vector<std::pair<uint64_t, D3D11_SAMPLER_DESC>> to_clone;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        applied_bias_bucket_ = bucket;
        samplers_dirty_.store(false, std::memory_order_release);
        applied_lod_bias_.store(quantized, std::memory_order_relaxed);

        if (!cfg.live_lod_bias || std::fabs(quantized) < 0.01f || aniso_samplers_.empty()) {
            for (auto& kv : aniso_samplers_) {
                if (kv.second.biased_clone) {
                    retired_samplers_[retired_sampler_idx_].push_back(std::move(kv.second.biased_clone));
                }
            }
            // Rebuild inactive table to purge retired sampler pointers before any worker can read them
            rebuild_sampler_table_locked();
            return;
        }

        to_clone.reserve(aniso_samplers_.size());
        for (const auto& kv : aniso_samplers_) {
            to_clone.emplace_back(kv.first, kv.second.orig_desc);
        }
    }

    // Create cloned D3D11 samplers OUTSIDE mutex_ (guarded against re-registering our own clones)
    std::vector<std::pair<uint64_t, ComPtr<ID3D11SamplerState>>> created;
    created.reserve(to_clone.size());
    {
        ScopedCloneSamplerGuard clone_guard;
        for (const auto& item : to_clone) {
            D3D11_SAMPLER_DESC cd = item.second;
            cd.MipLODBias = std::clamp(cd.MipLODBias + quantized, -15.99f, 15.99f);
            ComPtr<ID3D11SamplerState> clone;
            if (SUCCEEDED(dev11_->CreateSamplerState(&cd, &clone)) && clone) {
                created.emplace_back(item.first, std::move(clone));
            }
        }
    }

    std::vector<ComPtr<ID3D11SamplerState>> unused_clones;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto& item : created) {
            auto it = aniso_samplers_.find(item.first);
            if (it != aniso_samplers_.end()) {
                // Keep old sampler COM object alive for 3 frames so concurrent worker threads never UAF
                if (it->second.biased_clone) {
                    retired_samplers_[retired_sampler_idx_].push_back(std::move(it->second.biased_clone));
                }
                it->second.biased_clone = std::move(item.second);
            } else if (item.second) {
                unused_clones.push_back(std::move(item.second));
            }
        }
        rebuild_sampler_table_locked();
    }

    if (!unused_clones.empty()) {
        ScopedCloneSamplerGuard clone_guard;
        unused_clones.clear();
    }
}

void UpscalerEngine::clear_view_res_cache() {
    for (auto& v : view_res_cache_) {
        v.view_handle.store(0, std::memory_order_relaxed);
        v.res_handle.store(0, std::memory_order_relaxed);
    }
    last_imm_dsv_handle_.store(0, std::memory_order_relaxed);
    last_imm_dsv_res_.store(0, std::memory_order_relaxed);
    last_imm_rtv0_handle_.store(0, std::memory_order_relaxed);
    last_imm_rtv0_res_.store(0, std::memory_order_relaxed);
}

uint64_t UpscalerEngine::resolve_view_resource(reshade::api::device* dev, reshade::api::resource_view view) {
    if (view.handle == 0) return 0;

    uint32_t idx = hash_ptr64(view.handle) & kViewCacheMask;
    int32_t first_empty = -1;
    for (uint32_t step = 0; step < 8; ++step) {
        uint32_t pos = (idx + step) & kViewCacheMask;
        auto& slot = view_res_cache_[pos];
        uint64_t vh = slot.view_handle.load(std::memory_order_acquire);
        if (vh == view.handle) {
            uint64_t rh = slot.res_handle.load(std::memory_order_relaxed);
            if (rh != 0) return rh;
            rh = dev ? dev->get_resource_from_view(view).handle : 0;
            if (rh != 0) slot.res_handle.store(rh, std::memory_order_relaxed);
            return rh;
        }
        if (vh == 0 && first_empty < 0) {
            first_empty = static_cast<int32_t>(pos);
        }
    }

    uint64_t rh = dev ? dev->get_resource_from_view(view).handle : 0;
    uint32_t dst = (first_empty >= 0) ? static_cast<uint32_t>(first_empty) : idx;
    view_res_cache_[dst].res_handle.store(rh, std::memory_order_relaxed);
    view_res_cache_[dst].view_handle.store(view.handle, std::memory_order_release);
    return rh;
}

void UpscalerEngine::rebuild_fast_pipe_table_locked() {
    // Double-buffered swap: build cleanly into inactive table offline (zero tombstones, atomic packed payload)
    const uint32_t cur_active = active_pipe_table_.load(std::memory_order_relaxed);
    const uint32_t next_idx   = 1u - cur_active;
    auto& next_tbl = pipe_tables_[next_idx];

    for (auto& s : next_tbl) {
        s.handle.store(0, std::memory_order_relaxed);
        s.payload.store(0, std::memory_order_relaxed);
    }
    uint32_t cnt = 0;
    for (const auto& kv : pipelines_) {
        uint32_t idx = hash_ptr64(kv.first) & kPipeTableMask;
        for (uint32_t step = 0; step < kPipeTableSize; ++step) {
            auto& slot = next_tbl[(idx + step) & kPipeTableMask];
            if (slot.handle.load(std::memory_order_relaxed) == 0) {
                const uint64_t flags = (kv.second.is_trigger ? 1ull : 0ull) | (kv.second.is_composite ? 2ull : 0ull);
                const uint64_t pl    = (flags << 32) | static_cast<uint64_t>(kv.second.hash);
                slot.payload.store(pl, std::memory_order_relaxed);
                slot.handle.store(kv.first, std::memory_order_release);
                cnt++;
                break;
            }
        }
    }
    active_pipe_table_.store(next_idx, std::memory_order_release);
    known_pipe_count_.store(cnt, std::memory_order_release);
}

void UpscalerEngine::on_init_pipeline(
    reshade::api::device* dev,
    reshade::api::pipeline_layout layout,
    uint32_t subobject_count,
    const reshade::api::pipeline_subobject* subobjects,
    reshade::api::pipeline pipeline) {

    (void)layout;
    if (!device_gate::is_game_device(dev) || pipeline.handle == 0 || !subobjects)
        return;

    for (uint32_t i = 0; i < subobject_count; ++i) {
        if (subobjects[i].type == reshade::api::pipeline_subobject_type::pixel_shader &&
            subobjects[i].data != nullptr) {
            const auto* sh = static_cast<const reshade::api::shader_desc*>(subobjects[i].data);
            if (sh->code && sh->code_size > 0) {
                uint32_t h = compute_crc32(static_cast<const uint8_t*>(sh->code), sh->code_size);
                bool trig = is_postfx_trigger_shader(h);
                bool comp = is_composite_shader(h);
                if (trig || comp) {
                    std::lock_guard<std::mutex> lock(mutex_);
                    pipelines_[pipeline.handle] = PipelineInfo{ h, trig, comp };
                    rebuild_fast_pipe_table_locked();
                    if (!first_resolve_done_.load(std::memory_order_relaxed) &&
                        !logged_missing_shaders_.load(std::memory_order_relaxed) &&
                        unknown_ps_hashes_.size() < kMaxUnknownPsTrack) {
                        unknown_ps_hashes_[pipeline.handle] = UnknownPsInfo{ h, static_cast<uint32_t>(sh->code_size) };
                    }
                    static bool logged_trig_init = false;
                    static bool logged_comp_init = false;
                    if (trig && !logged_trig_init) {
                        logged_trig_init = true;
                        std::ostringstream oss;
                        oss << "registered post-FX trigger PS 0x" << std::hex << h;
                        log_info(oss.str());
                    }
                    if (comp && !logged_comp_init) {
                        logged_comp_init = true;
                        std::ostringstream oss;
                        oss << "registered composite PS 0x" << std::hex << h;
                        log_info(oss.str());
                    }
                } else if (!first_resolve_done_.load(std::memory_order_relaxed) &&
                           !logged_missing_shaders_.load(std::memory_order_relaxed) &&
                           sh->code_size >= 128 && sh->code_size <= 262144) {
                    // Record PS hashes until the first successful resolve (freed immediately on frame 1 on normal installs)
                    std::lock_guard<std::mutex> lock(mutex_);
                    if (!first_resolve_done_.load(std::memory_order_relaxed) &&
                        !logged_missing_shaders_.load(std::memory_order_relaxed) &&
                        unknown_ps_hashes_.size() < kMaxUnknownPsTrack) {
                        unknown_ps_hashes_[pipeline.handle] = UnknownPsInfo{ h, static_cast<uint32_t>(sh->code_size) };
                    }
                }
            }
        }
    }
}

void UpscalerEngine::on_destroy_pipeline(reshade::api::device* dev, reshade::api::pipeline pipeline) {
    if (!device_gate::is_game_device(dev) || pipeline.handle == 0)
        return;
    std::lock_guard<std::mutex> lock(mutex_);
    if (pipelines_.erase(pipeline.handle) > 0) {
        rebuild_fast_pipe_table_locked();
    }
    if (!unknown_ps_hashes_.empty()) {
        unknown_ps_hashes_.erase(pipeline.handle);
    }
}

void UpscalerEngine::on_bind_pipeline(
    reshade::api::command_list* cmd,
    reshade::api::pipeline_stage stages,
    reshade::api::pipeline pipeline) {

    if ((stages & reshade::api::pipeline_stage::pixel_shader) == static_cast<reshade::api::pipeline_stage>(0))
        return;
    const uint32_t known_cnt = known_pipe_count_.load(std::memory_order_relaxed);
    const bool probing = probe_candidate_shaders_.load(std::memory_order_relaxed);
    if (known_cnt == 0 && !probing)
        return;
    // Post-FX trigger and composite tonemap only run on the immediate context; filtering out
    // deferred worker contexts prevents data races on cur_ps_* and cuts ~75% of calls.
    if (!is_immediate_context(cmd) || !device_gate::is_game_device(cmd->get_device()))
        return;

    const uint64_t ph = pipeline.handle;
    if (ph == cur_ps_handle_)
        return;
    cur_ps_handle_ = ph;

    if (known_cnt == 0 || ph == 0) {
        cur_ps_is_trigger_   = false;
        cur_ps_is_composite_ = false;
        cur_ps_hash_         = 0;
        update_draw_hook_mask();
        return;
    }

    const auto& active_tbl = pipe_tables_[active_pipe_table_.load(std::memory_order_acquire)];
    uint32_t idx = hash_ptr64(ph) & kPipeTableMask;
    for (uint32_t step = 0; step < kPipeTableSize; ++step) {
        const auto& slot = active_tbl[(idx + step) & kPipeTableMask];
        uint64_t h = slot.handle.load(std::memory_order_acquire);
        if (h == 0) {
            cur_ps_is_trigger_   = false;
            cur_ps_is_composite_ = false;
            cur_ps_hash_         = 0;
            update_draw_hook_mask();
            return;
        }
        if (h == ph) {
            const uint64_t pl = slot.payload.load(std::memory_order_acquire);
            cur_ps_hash_         = static_cast<uint32_t>(pl & 0xFFFFFFFFull);
            cur_ps_is_trigger_   = ((pl >> 32) & 1ull) != 0;
            cur_ps_is_composite_ = ((pl >> 32) & 2ull) != 0;
            update_draw_hook_mask();
            return;
        }
    }

    cur_ps_is_trigger_   = false;
    cur_ps_is_composite_ = false;
    cur_ps_hash_         = 0;
    update_draw_hook_mask();
}

void UpscalerEngine::on_bind_render_targets_and_depth_stencil(
    reshade::api::command_list* cmd,
    uint32_t count,
    const reshade::api::resource_view* rtvs,
    reshade::api::resource_view dsv) {

    if (resolved_this_frame_.load(std::memory_order_relaxed) || !cmd)
        return;

    // Immediate-context only (prevents deferred worker contexts from racing on scene_depth_ / target caches)
    if (!is_immediate_context(cmd))
        return;

    const uint64_t confirmed_depth = confirmed_scene_depth_.load(std::memory_order_acquire);

    if (confirmed_depth != 0) {
        // Track current DSV's underlying ID3D11Texture2D*
        uint64_t dsv_res = 0;
        if (dsv.handle == 0) {
            last_imm_dsv_handle_.store(0, std::memory_order_release);
        } else if (dsv.handle == last_imm_dsv_handle_.load(std::memory_order_acquire)) {
            dsv_res = last_imm_dsv_res_.load(std::memory_order_relaxed);
        } else {
            dsv_res = resolve_view_resource(cmd->get_device(), dsv);
            last_imm_dsv_res_.store(dsv_res, std::memory_order_relaxed);
            last_imm_dsv_handle_.store(dsv.handle, std::memory_order_release);
        }
        const bool on_depth = (dsv_res != 0) &&
                              (dsv_res == confirmed_depth ||
                               (pre_glass_depth_handle_ != 0 && dsv_res == pre_glass_depth_handle_));
        if (on_scene_depth_.load(std::memory_order_relaxed) != on_depth) {
            on_scene_depth_.store(on_depth, std::memory_order_relaxed);
        }
        if (on_depth) {
            if (!in_scene_window_.load(std::memory_order_relaxed)) {
                in_scene_window_.store(true, std::memory_order_relaxed);
            }
            missed_confirmed_frames_ = 0;
        }

        // Track RTV0's underlying texture against both ping-pong HDR scene color targets
        const uint64_t rtv0_h = (count > 0 && rtvs) ? rtvs[0].handle : 0;
        uint64_t rtv0_res = 0;
        if (rtv0_h == 0) {
            last_imm_rtv0_handle_.store(0, std::memory_order_release);
        } else if (rtv0_h == last_imm_rtv0_handle_.load(std::memory_order_acquire)) {
            rtv0_res = last_imm_rtv0_res_.load(std::memory_order_relaxed);
        } else {
            rtv0_res = resolve_view_resource(cmd->get_device(), rtvs[0]);
            last_imm_rtv0_res_.store(rtv0_res, std::memory_order_relaxed);
            last_imm_rtv0_handle_.store(rtv0_h, std::memory_order_release);
        }
        const bool on_color = (rtv0_res != 0) &&
                              (rtv0_res == confirmed_scene_color_[0] ||
                               rtv0_res == confirmed_scene_color_[1]);
        if (on_scene_color_.load(std::memory_order_relaxed) != on_color) {
            on_scene_color_.store(on_color, std::memory_order_relaxed);
        }
        return;
    }

    // Initial discovery before first post-FX confirmation (immediate context only)
    if (in_scene_window_.load(std::memory_order_relaxed) || dsv.handle == 0 || count < 2)
        return;
    if (is_reflection_dsv(dsv.handle))
        return;
    if (dsv.handle == scene_dsv_handle_ && scene_depth_handle_ != 0 && render_w_ > 0) {
        in_scene_window_.store(true, std::memory_order_relaxed);
        on_scene_depth_.store(true, std::memory_order_relaxed);
        return;
    }
    if (!device_gate::is_game_device(cmd->get_device()))
        return;

    auto* dev = cmd->get_device();
    auto depth_res = dev->get_resource_from_view(dsv);
    if (depth_res.handle != 0) {
        auto desc = dev->get_resource_desc(depth_res);
        if (desc.type == reshade::api::resource_type::texture_2d &&
            desc.texture.width >= 640 && desc.texture.height >= 360) {

            float aspect_d = (display_h_ > 0) ? (float(display_w_) / float(display_h_)) : 1.777f;
            float aspect_r = float(desc.texture.width) / float(desc.texture.height);
            // Accept native aspect and stretched aspect modes (e.g. 5:4 / 4:3 on 16:9) while rejecting ~1.0 square auxiliary targets
            if (std::fabs(aspect_r - aspect_d) < 0.25f || (aspect_d > 1.15f && aspect_r >= 1.12f && aspect_r <= 4.50f)) {
                auto* tex = reinterpret_cast<ID3D11Texture2D*>(depth_res.handle);
                if (scene_depth_.Get() != tex) {
                    scene_depth_ = tex;
                }
                if (render_w_ != desc.texture.width || render_h_ != desc.texture.height) {
                    release_redirect_targets();
                    clear_view_res_cache();
                    taa_.release_scene_rtv_cache();
                }
                scene_dsv_handle_   = dsv.handle;
                scene_depth_handle_ = depth_res.handle;
                render_w_           = desc.texture.width;
                render_h_           = desc.texture.height;
                msaa_detected_.store(desc.texture.samples > 1, std::memory_order_relaxed);
                in_scene_window_.store(true, std::memory_order_relaxed);
                on_scene_depth_.store(true, std::memory_order_relaxed);
            }
        }
    }
}

void UpscalerEngine::on_push_descriptors(
    reshade::api::command_list* cmd,
    reshade::api::shader_stage stages,
    reshade::api::pipeline_layout layout,
    uint32_t layout_param,
    const reshade::api::descriptor_table_update& update) {

    (void)layout; (void)layout_param;
    if (update.descriptors == nullptr)
        return;

    const bool is_ps_sampler =
        (update.type == reshade::api::descriptor_type::sampler) &&
        ((stages & reshade::api::shader_stage::pixel) != static_cast<reshade::api::shader_stage>(0));
    const bool is_vs_cb =
        (update.type == reshade::api::descriptor_type::constant_buffer) &&
        ((stages & reshade::api::shader_stage::vertex) != static_cast<reshade::api::shader_stage>(0));
    if (!is_ps_sampler && !is_vs_cb)
        return;

    if (resolved_this_frame_.load(std::memory_order_relaxed) ||
        msaa_detected_.load(std::memory_order_relaxed) ||
        config_mode_atomic() == AAMode::Off)
        return;

    // 1. Live Texture LOD Bias: override bound anisotropic PS samplers in O(1) lock-free lookup
    if (is_ps_sampler) {
        if (!live_bias_active_.load(std::memory_order_acquire) ||
            !in_scene_window_.load(std::memory_order_relaxed) ||
            update.count == 0 || update.count > 16 ||
            update.binding >= 16 || update.binding + update.count > 16)
            return;

        const auto* smps = static_cast<const reshade::api::sampler*>(update.descriptors);
        const auto& active_tbl = sampler_tables_[active_sampler_table_.load(std::memory_order_acquire)];
        ID3D11SamplerState* patched[16];
        bool any_replaced = false;

        for (uint32_t i = 0; i < update.count; ++i) {
            uint64_t sh = smps[i].handle;
            ID3D11SamplerState* out_ptr = reinterpret_cast<ID3D11SamplerState*>(sh);
            if (sh != 0) {
                uint32_t idx = hash_ptr64(sh) & kSamplerTableMask;
                for (uint32_t step = 0; step < kSamplerTableSize; ++step) {
                    const auto& slot = active_tbl[(idx + step) & kSamplerTableMask];
                    uint64_t oh = slot.orig_handle.load(std::memory_order_acquire);
                    if (oh == 0) break;
                    if (oh == sh) {
                        ID3D11SamplerState* bp = slot.biased_ptr.load(std::memory_order_relaxed);
                        if (bp && slot.orig_handle.load(std::memory_order_acquire) == sh) {
                            out_ptr = bp;
                            any_replaced = true;
                        }
                        break;
                    }
                }
            }
            patched[i] = out_ptr;
        }

        if (any_replaced && cmd && device_gate::is_game_device(cmd->get_device())) {
            auto* ctx = reinterpret_cast<ID3D11DeviceContext*>(cmd->get_native());
            if (ctx) {
                ctx->PSSetSamplers(update.binding, update.count, patched);
            }
        }
        return;
    }

    // 2. Track VS constant buffers: primary b1 (g_rage_matrices) + secondary b0..b13 (cables/wheels/decals)
    thread_local uint64_t tls_last_vs_cb[14][2] = {};
    thread_local uint32_t tls_cb_gen = 0;
    const uint32_t cur_gen = camera_.cb_generation();
    if (tls_cb_gen != cur_gen) {
        std::memset(tls_last_vs_cb, 0, sizeof(tls_last_vs_cb));
        tls_cb_gen = cur_gen;
    }

    const auto* ranges = static_cast<const reshade::api::buffer_range*>(update.descriptors);
    reshade::api::device* dev = nullptr;

    for (uint32_t i = 0; i < update.count; ++i) {
        uint32_t slot = update.binding + i;
        if (slot > 13) break;
        auto buf = ranges[i].buffer;
        if (buf.handle == 0 || buf.handle == tls_last_vs_cb[slot][0] || buf.handle == tls_last_vs_cb[slot][1])
            continue;
        tls_last_vs_cb[slot][1] = tls_last_vs_cb[slot][0];
        tls_last_vs_cb[slot][0] = buf.handle;

        const uint32_t meta = camera_.lookup_cb_meta(buf.handle);
        const uint32_t kind = meta & CameraTracker::kCbKindMask;

        if (slot == 1) {
            if (kind != CameraTracker::kCbKindEmpty)
                continue;
            if (!dev) {
                if (!cmd || !device_gate::is_game_device(cmd->get_device())) return;
                dev = cmd->get_device();
            }
            auto desc = dev->get_resource_desc(buf);
            if (desc.buffer.size >= 256 && desc.buffer.size <= 512) {
                camera_.track_b1_buffer(buf.handle, desc.buffer.size);
            } else {
                camera_.record_rejected_cb(buf.handle, desc.buffer.size,
                                           desc.buffer.size >= 64 && desc.buffer.size <= 4096);
            }
        } else {
            if (kind != CameraTracker::kCbKindEmpty && kind != CameraTracker::kCbKindNotB1Only)
                continue;
            if (!dev) {
                if (!cmd || !device_gate::is_game_device(cmd->get_device())) return;
                dev = cmd->get_device();
            }
            auto desc = dev->get_resource_desc(buf);
            if (desc.buffer.size >= 64 && desc.buffer.size <= 4096) {
                camera_.track_secondary_buffer(buf.handle, desc.buffer.size, slot);
            } else {
                camera_.record_rejected_cb(buf.handle, desc.buffer.size, false);
            }
        }
    }
}

void UpscalerEngine::on_map_buffer_region(
    reshade::api::device* dev,
    reshade::api::resource resource,
    uint64_t offset, uint64_t size,
    reshade::api::map_access access,
    void** data) {

    if (offset != 0 ||
        resolved_this_frame_.load(std::memory_order_relaxed) ||
        msaa_detected_.load(std::memory_order_relaxed) ||
        access == reshade::api::map_access::read_only ||
        !data || !*data || config_mode_atomic() == AAMode::Off)
        return;
    if (!device_gate::is_game_device(dev))
        return;
    camera_.on_map_buffer_if_tracked(resource.handle, offset, size, *data);
}

void UpscalerEngine::on_unmap_buffer_region(
    reshade::api::device* dev,
    reshade::api::resource resource) {

    // Ultra-fast 1-instruction TLS check: skips 95%+ of unmaps (vertex/index/staging/ignored CBs)
    if (!CameraTracker::has_tls_mapped())
        return;
    if (!device_gate::is_game_device(dev)) {
        // Still clear any active TLS mapped-buffer entry if device_gate was cleared while a Map() was in flight
        camera_.on_unmap_buffer(resource.handle, false, false, false, 0.0f);
        return;
    }
    const bool mode_on = (config_mode_atomic() != AAMode::Off);
    // Strict scene-target gate:
    // On the immediate render thread once confirmed, gate strictly on (on_scene_depth_ || on_scene_color_)
    // so offscreen rain heightmaps, puddle planar reflections, water reflections, and shadows never jitter.
    // On deferred worker threads (tid != main_render_tid_), allow jitter throughout the active scene window.
    const DWORD mtid = main_render_tid_.load(std::memory_order_acquire);
    const bool on_main_tid = (mtid != 0 && GetCurrentThreadId() == mtid);
    const uint64_t confirmed_depth = confirmed_scene_depth_.load(std::memory_order_relaxed);
    bool active_target = (confirmed_depth != 0 && on_main_tid)
        ? (on_scene_depth_.load(std::memory_order_relaxed) || on_scene_color_.load(std::memory_order_relaxed))
        : in_scene_window_.load(std::memory_order_relaxed);
    const bool msaa = msaa_detected_.load(std::memory_order_relaxed);
    bool window_open = mode_on && active_target && !resolved_this_frame_.load(std::memory_order_relaxed);
    bool jitter_on   = window_open && !msaa &&
                       !logged_missing_shaders_.load(std::memory_order_relaxed) &&
                       (consecutive_failures_.load(std::memory_order_relaxed) < 5u);
    bool track_objs  = window_open && config_vehicle_mv_atomic() && !msaa;
    float expected_aspect = expected_aspect_.load(std::memory_order_relaxed);

    UnmapResult ur = camera_.on_unmap_buffer(resource.handle, window_open, jitter_on, track_objs, expected_aspect);
    if (ur == UnmapResult::Mirrored && on_main_tid && scene_dsv_handle_ != 0 && confirmed_depth == 0) {
        blacklist_reflection_dsv(scene_dsv_handle_);
        in_scene_window_.store(false, std::memory_order_relaxed);
        on_scene_depth_.store(false, std::memory_order_relaxed);
        scene_dsv_handle_   = 0;
        scene_depth_handle_ = 0;
        scene_depth_.Reset();
        if (!logged_reflection_dsv_) {
            logged_reflection_dsv_ = true;
            log_info("rain/reflection guard: rejected mirrored reflection DSV; awaiting main camera G-buffer.");
        }
    }
}

bool UpscalerEngine::on_copy_resource(
    reshade::api::command_list* cmd,
    reshade::api::resource source,
    reshade::api::resource dest) {

    // Capture ONLY the FIRST full-res depth copy per frame on the immediate context (pre-glass opaque depth)
    if (!in_scene_window_.load(std::memory_order_relaxed) ||
        resolved_this_frame_.load(std::memory_order_relaxed) ||
        scene_depth_handle_ == 0 || source.handle != scene_depth_handle_ || dest.handle == 0)
        return false;

    if (!is_immediate_context(cmd) || !device_gate::is_game_device(cmd->get_device()))
        return false;
    if (pre_glass_depth_)
        return false;

    auto* dst_tex = reinterpret_cast<ID3D11Texture2D*>(dest.handle);
    D3D11_TEXTURE2D_DESC d{};
    dst_tex->GetDesc(&d);
    if (d.Width == render_w_ && d.Height == render_h_ && d.SampleDesc.Count == 1) {
        pre_glass_depth_        = dst_tex;
        pre_glass_depth_handle_ = dest.handle;
    }
    return false;
}

ID3D11ShaderResourceView* UpscalerEngine::get_or_create_depth_srv(ID3D11Texture2D* depth_tex, int cache_slot) {
    if (!depth_tex || !dev11_ || cache_slot < 0 || cache_slot > 1) return nullptr;
    if (cached_depth_src_[cache_slot].Get() == depth_tex && cached_depth_srv_[cache_slot])
        return cached_depth_srv_[cache_slot].Get();

    cached_depth_srv_[cache_slot].Reset();
    cached_depth_src_[cache_slot].Reset();

    D3D11_TEXTURE2D_DESC d{};
    depth_tex->GetDesc(&d);
    if (d.SampleDesc.Count > 1) return nullptr;

    DXGI_FORMAT srv_fmt = BackendTAA::to_depth_srv_format(d.Format);
    if (srv_fmt == DXGI_FORMAT_UNKNOWN) return nullptr;

    D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
    sd.Format                    = srv_fmt;
    sd.ViewDimension             = D3D11_SRV_DIMENSION_TEXTURE2D;
    sd.Texture2D.MostDetailedMip = 0;
    sd.Texture2D.MipLevels       = 1;

    if (FAILED(dev11_->CreateShaderResourceView(depth_tex, &sd, &cached_depth_srv_[cache_slot])))
        return nullptr;

    cached_depth_src_[cache_slot] = depth_tex;
    return cached_depth_srv_[cache_slot].Get();
}

void UpscalerEngine::update_backend_vram_for_mode(AAMode mode) {
    if (mode == last_mode_) return;
    upscaler_gpu_ms_ = 0.0f;
    gpu_ms_window_cnt_ = 0;
    gpu_ms_window_head_ = 0;
    if (mode != AAMode::Off) {
        last_nonzero_mode_ = mode;
    }
    dlss_.reset_failure_state();
    fsr3_.reset_failure_state();

    {
        ScopedCloneSamplerGuard clone_guard;
        if (last_mode_ == AAMode::DLSS && mode != AAMode::DLSS) dlss_.release_feature(dev11_, imm_ctx11_.Get());
        if (last_mode_ == AAMode::FSR3 && mode != AAMode::FSR3) fsr3_.release_context(d3d12_);

        bool need_d3d12 = (mode == AAMode::FSR3);
        if (!need_d3d12 && d3d12_.has_state()) {
            fsr3_.shutdown(d3d12_);
            d3d12_.shutdown();
        }

        if (mode != AAMode::TAA) {
            taa_.release_taa_color_targets();
        }
        if (mode == AAMode::FSR3 || mode == AAMode::Off) {
            taa_.release_sharpen_target();
        }
        if (mode == AAMode::Off) {
            taa_.release_targets();
            taa_.release_scene_rtv_cache();
            release_redirect_targets();
            clear_view_res_cache();
            last_scene_tex_.Reset();
            upscaled_srv_.Reset();
            upscaled_tex_.Reset();
            for (int i = 0; i < 2; ++i) {
                cached_depth_srv_[i].Reset();
                cached_depth_src_[i].Reset();
            }
            if (exposure_tex_) {
                dlss_.invalidate_exposure_source(exposure_tex_.Get());
                taa_.invalidate_exposure_source(exposure_tex_.Get());
                exposure_tex_.Reset();
            }
            pre_glass_depth_.Reset();
            scene_depth_.Reset();
            confirmed_scene_depth_.store(0, std::memory_order_release);
            confirmed_scene_color_[0] = 0;
            confirmed_scene_color_[1] = 0;
            scene_dsv_handle_         = 0;
            scene_depth_handle_       = 0;
            pre_glass_depth_handle_   = 0;
            missed_confirmed_frames_  = 0;
            has_upscaled_this_frame_  = false;
            upscale_redirect_active_  = false;
            last_upscaling_active_    = false;
            update_draw_hook_mask();
            upscaler_gpu_ms_ = 0.0f;
        }
    }
    last_mode_ = mode;
}

void UpscalerEngine::release_redirect_targets() {
    for (auto& rt : redirect_targets_) {
        rt.reset();
    }
}

UpscalerEngine::RedirectTarget* UpscalerEngine::get_or_create_redirect_target(
    ID3D11Texture2D* orig_tex, DXGI_FORMAT tex_fmt, DXGI_FORMAT view_fmt) {

    if (!dev11_ || !orig_tex || display_w_ == 0 || display_h_ == 0)
        return nullptr;

    DXGI_FORMAT effective_view = (view_fmt != DXGI_FORMAT_UNKNOWN) ? view_fmt : tex_fmt;
    DXGI_FORMAT effective_tex  = (tex_fmt != DXGI_FORMAT_UNKNOWN)  ? tex_fmt  : effective_view;

    for (auto& rt : redirect_targets_) {
        if (rt.orig_tex == orig_tex &&
            rt.tex_fmt == effective_tex &&
            rt.view_fmt == effective_view &&
            rt.w == display_w_ && rt.h == display_h_ &&
            rt.rtv && rt.srv) {
            return &rt;
        }
    }

    RedirectTarget* dst = nullptr;
    for (auto& rt : redirect_targets_) {
        if (rt.orig_tex == nullptr || !rt.tex) {
            dst = &rt;
            break;
        }
    }
    if (!dst) {
        dst = &redirect_targets_[redirect_evict_idx_];
        redirect_evict_idx_ = (redirect_evict_idx_ + 1u) % static_cast<uint32_t>(redirect_targets_.size());
    }
    dst->reset();

    auto try_create = [&](DXGI_FORMAT t_fmt, DXGI_FORMAT v_fmt) -> bool {
        D3D11_TEXTURE2D_DESC td{};
        td.Width            = display_w_;
        td.Height           = display_h_;
        td.MipLevels        = 1;
        td.ArraySize        = 1;
        td.Format           = t_fmt;
        td.SampleDesc.Count = 1;
        td.Usage            = D3D11_USAGE_DEFAULT;
        td.BindFlags        = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

        ComPtr<ID3D11Texture2D> tex;
        if (FAILED(dev11_->CreateTexture2D(&td, nullptr, &tex)))
            return false;

        D3D11_RENDER_TARGET_VIEW_DESC rvd{};
        rvd.Format        = v_fmt;
        rvd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        ComPtr<ID3D11RenderTargetView> rtv;
        if (FAILED(dev11_->CreateRenderTargetView(tex.Get(), &rvd, &rtv)))
            return false;

        D3D11_SHADER_RESOURCE_VIEW_DESC svd{};
        svd.Format              = v_fmt;
        svd.ViewDimension       = D3D11_SRV_DIMENSION_TEXTURE2D;
        svd.Texture2D.MipLevels = 1;
        ComPtr<ID3D11ShaderResourceView> srv;
        if (FAILED(dev11_->CreateShaderResourceView(tex.Get(), &svd, &srv)))
            return false;

        dst->tex = tex;
        dst->rtv = rtv;
        dst->srv = srv;
        return true;
    };

    if (!try_create(effective_tex, effective_view)) {
        if (!try_create(effective_view, effective_view)) {
            if (!try_create(DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT)) {
                return nullptr;
            }
        }
    }

    dst->orig_tex = orig_tex;
    dst->tex_fmt  = effective_tex;
    dst->view_fmt = effective_view;
    dst->w        = display_w_;
    dst->h        = display_h_;
    return dst;
}

void UpscalerEngine::handle_postfx_trigger(ID3D11DeviceContext* ctx) {
    flush_pending_destroyed_resources();
    const Config& cfg = config_get();
    if (cfg.mode == AAMode::Off || !ready_.load(std::memory_order_acquire) || render_w_ == 0 || render_h_ == 0)
        return;

    ComPtr<ID3D11RenderTargetView> rtv0;
    ctx->OMGetRenderTargets(1, &rtv0, nullptr);
    if (!rtv0) return;

    ComPtr<ID3D11Resource> rtv_res;
    rtv0->GetResource(&rtv_res);
    ComPtr<ID3D11Texture2D> rtv_tex;
    if (!rtv_res || FAILED(rtv_res.As(&rtv_tex))) return;

    D3D11_TEXTURE2D_DESC rtv_desc{};
    rtv_tex->GetDesc(&rtv_desc);
    // Symmetric half-res check (handles odd widths/heights such as 2560x1440 @ 5/6 = 2133x1200 -> 1066x600)
    if (rtv_desc.Width * 2 + 2 < render_w_ || rtv_desc.Width * 2 > render_w_ + 2 ||
        rtv_desc.Height * 2 + 2 < render_h_ || rtv_desc.Height * 2 > render_h_ + 2)
        return;

    ComPtr<ID3D11ShaderResourceView> t5_srv;
    ctx->PSGetShaderResources(5, 1, &t5_srv);
    if (!t5_srv) return;

    ComPtr<ID3D11Resource> t5_res;
    t5_srv->GetResource(&t5_res);
    ComPtr<ID3D11Texture2D> scene_tex;
    if (!t5_res || FAILED(t5_res.As(&scene_tex))) return;

    D3D11_TEXTURE2D_DESC scene_desc{};
    scene_tex->GetDesc(&scene_desc);
    if (scene_desc.SampleDesc.Count > 1) {
        msaa_detected_.store(true, std::memory_order_relaxed);
        return;
    }
    if (scene_desc.Width != render_w_ || scene_desc.Height != render_h_)
        return;

    if (resolved_this_frame_.load(std::memory_order_relaxed) || !in_scene_window_.load(std::memory_order_relaxed))
        return;

    // Rain / sub-sample-alpha mid-scene trigger guard:
    // Count only in-scene half-res triggers so stray pre-scene passes cannot inflate expected_triggers_per_frame_.
    const uint32_t trig_idx = ++triggers_this_frame_;

    if (expected_triggers_per_frame_ > 1 && trig_idx < expected_triggers_per_frame_) {
        if (!logged_rain_mid_trigger_) {
            logged_rain_mid_trigger_ = true;
            log_info("rain/sub-sample-alpha guard: skipped mid-scene post-FX trigger; waiting for final scene trigger.");
        }
        return;
    }

    resolve_scene_color(ctx, scene_tex.Get(), t5_srv.Get(), scene_desc, false);
}

void UpscalerEngine::resolve_scene_color(
    ID3D11DeviceContext* ctx,
    ID3D11Texture2D* scene_tex,
    ID3D11ShaderResourceView* t5_srv,
    const D3D11_TEXTURE2D_DESC& scene_desc,
    bool from_composite_fallback) {

    const Config& cfg = config_get();
    attempted_resolve_this_frame_ = true;

    if (!first_trigger_logged_) {
        first_trigger_logged_ = true;
        std::ostringstream oss;
        oss << (from_composite_fallback ? "first composite-fallback trigger (Post FX Normal): shader 0x"
                                        : "first post-FX trigger: shader 0x")
            << std::hex << cur_ps_hash_ << std::dec
            << " scene=" << render_w_ << "x" << render_h_
            << " display=" << display_w_ << "x" << display_h_;
        log_info(oss.str());
    }

    if (!camera_.current_valid()) {
        consecutive_failures_.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    ID3D11Texture2D* depth_tex = (cfg.glass_depth && pre_glass_depth_) ? pre_glass_depth_.Get() : scene_depth_.Get();
    ID3D11ShaderResourceView* depth_srv = get_or_create_depth_srv(depth_tex, 0);
    ID3D11ShaderResourceView* post_depth_srv = (scene_depth_ && scene_depth_.Get() != depth_tex)
        ? get_or_create_depth_srv(scene_depth_.Get(), 1)
        : depth_srv;

    if (!depth_srv) {
        consecutive_failures_.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    update_backend_vram_for_mode(cfg.mode);

    bool debug_active  = (cfg.debug_view != TaaDebugView::Off);
    bool need_reactive = (cfg.debug_view == TaaDebugView::Reactive) ||
                         (!debug_active && cfg.reactive_mask && (cfg.mode == AAMode::FSR3 || cfg.mode == AAMode::TAA));
    bool need_disocc   = (cfg.debug_view == TaaDebugView::Disocclusion) ||
                         (!debug_active && cfg.depth_disocclusion && cfg.mode == AAMode::TAA);

    const float render_aspect  = static_cast<float>(render_w_) / static_cast<float>(render_h_);
    const float display_aspect = (display_h_ > 0) ? (static_cast<float>(display_w_) / static_cast<float>(display_h_)) : render_aspect;
    const bool can_upscale = (!debug_active && cfg.mode != AAMode::TAA &&
                              display_w_ > 0 && display_h_ > 0 &&
                              render_w_ <= display_w_ && render_h_ <= display_h_ &&
                              (render_w_ < display_w_ || render_h_ < display_h_) &&
                              std::fabs(render_aspect - display_aspect) < 0.08f);
    uint32_t out_w = can_upscale ? display_w_ : render_w_;
    uint32_t out_h = can_upscale ? display_h_ : render_h_;
    last_upscaling_active_ = can_upscale;

    ID3D11UnorderedAccessView* direct_mv_uav       = nullptr;
    ID3D11Texture2D*           active_mv_tex       = nullptr;
    ID3D11UnorderedAccessView* direct_reactive_uav = nullptr;
    ID3D11UnorderedAccessView* direct_depth_uav    = nullptr;
    bool direct_d3d12_inputs   = false;
    bool d3d12_prepare_failed  = false;

    if (!debug_active && cfg.mode == AAMode::FSR3) {
        if (d3d12_.init(dev11_, ctx) && fsr3_.init(d3d12_, addon_dir_)) {
            if (fsr3_.prepare_targets(dev11_, d3d12_, render_w_, render_h_, out_w, out_h, scene_desc.Format, need_reactive) &&
                fsr3_.mv_uav() && fsr3_.depth_uav()) {
                direct_mv_uav       = fsr3_.mv_uav();
                active_mv_tex       = fsr3_.mv_tex();
                direct_reactive_uav = need_reactive ? fsr3_.reactive_uav() : nullptr;
                direct_depth_uav    = fsr3_.depth_uav();
                direct_d3d12_inputs = true;
                taa_.release_motion_targets();
            } else {
                d3d12_prepare_failed = true;
            }
        } else {
            d3d12_prepare_failed = true;
        }
    }

    if (!direct_d3d12_inputs) {
        if (!taa_.ensure_motion_target(dev11_, render_w_, render_h_, need_reactive, need_disocc)) {
            consecutive_failures_.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        active_mv_tex = taa_.motion_tex();
    }

    D3D11StateGuard outer_guard(ctx);

    auto& tslot = timer_ring_[timer_idx_];
    bool timed = (!tslot.in_flight && tslot.disjoint && tslot.ts_start && tslot.ts_end);
    if (timed) {
        ctx->Begin(tslot.disjoint.Get());
        ctx->End(tslot.ts_start.Get());
    }

    bool reset = camera_.cut_detected() || !camera_.has_previous();

    // Step 1: Generate camera + 3D vehicle/ped motion vectors + optional exposure-normalized reactive + optional depth copy + optional disocclusion
    if (!taa_.generate_motion_vectors(ctx, depth_srv, post_depth_srv, t5_srv,
                                      camera_, cfg, render_w_, render_h_, frame_time_ms_, reset,
                                      need_reactive, need_disocc,
                                      direct_mv_uav, direct_reactive_uav, direct_depth_uav,
                                      exposure_tex_.Get())) {
        if (timed) { ctx->End(tslot.ts_end.Get()); ctx->End(tslot.disjoint.Get()); }
        consecutive_failures_.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    ID3D11Texture2D*          final_tex = nullptr;
    ID3D11ShaderResourceView* final_srv = nullptr;
    bool backend_ok = false;
    fallback_to_taa_ = false;
    active_backend_  = cfg.mode;

    // Step 2: Dispatch selected backend
    if (!debug_active && cfg.mode == AAMode::DLSS) {
        ScopedCloneSamplerGuard clone_guard;
        if (dlss_.init(dev11_, addon_dir_)) {
            backend_ok = dlss_.evaluate(
                dev11_, ctx, scene_tex, depth_tex, taa_.motion_tex(), exposure_tex_.Get(),
                render_w_, render_h_, out_w, out_h, scene_desc.Format,
                camera_, cfg, reset, &final_tex, &final_srv);
        }
    } else if (!debug_active && cfg.mode == AAMode::FSR3 && !d3d12_prepare_failed) {
        if (d3d12_.is_ready() && fsr3_.is_available()) {
            const bool direct_reactive_written = direct_d3d12_inputs && (direct_reactive_uav != nullptr);
            backend_ok = fsr3_.evaluate(
                dev11_, ctx, d3d12_, scene_tex, depth_srv, taa_.motion_tex(), taa_.reactive_tex(),
                render_w_, render_h_, out_w, out_h, scene_desc.Format,
                camera_, cfg, frame_time_ms_, reset, direct_d3d12_inputs, direct_reactive_written,
                &final_tex, &final_srv);
        }
    }

    if (backend_ok) {
        taa_.release_taa_color_targets();
    } else {
        if (!debug_active && cfg.mode != AAMode::TAA) fallback_to_taa_ = true;
        active_backend_ = AAMode::TAA;
        out_w = render_w_;
        out_h = render_h_;
        const bool taa_reactive = cfg.reactive_mask || cfg.debug_view == TaaDebugView::Reactive;
        const bool taa_disocc   = cfg.depth_disocclusion || cfg.debug_view == TaaDebugView::Disocclusion;
        if (direct_d3d12_inputs || (taa_disocc && !need_disocc) || (taa_reactive && !need_reactive)) {
            if (!taa_.ensure_motion_target(dev11_, render_w_, render_h_, taa_reactive, taa_disocc) ||
                !taa_.generate_motion_vectors(ctx, depth_srv, post_depth_srv, t5_srv,
                                              camera_, cfg, render_w_, render_h_, frame_time_ms_, reset,
                                              taa_reactive, taa_disocc,
                                              nullptr, nullptr, nullptr, exposure_tex_.Get())) {
                if (timed) { ctx->End(tslot.ts_end.Get()); ctx->End(tslot.disjoint.Get()); }
                consecutive_failures_.fetch_add(1, std::memory_order_relaxed);
                return;
            }
            active_mv_tex = taa_.motion_tex();
        }
        if (taa_.ensure_taa_targets(dev11_, render_w_, render_h_, scene_desc.Format)) {
            backend_ok = taa_.resolve(ctx, scene_tex, t5_srv, depth_srv, camera_, cfg, reset);
            if (backend_ok) {
                final_tex = taa_.resolved_tex();
                final_srv = taa_.resolved_srv();
            }
        }
    }

    if (!backend_ok || !final_tex || !final_srv) {
        sync_cached_statuses();
        if (timed) { ctx->End(tslot.ts_end.Get()); ctx->End(tslot.disjoint.Get()); }
        consecutive_failures_.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    sync_cached_statuses();

#ifdef MAJESTIC_DEV_CAPTURE
    if (capture_.capture_frame(dev11_, ctx, scene_tex, final_tex,
                               depth_srv, post_depth_srv, active_mv_tex, exposure_tex_.Get(),
                               render_w_, render_h_, out_w, out_h,
                               active_backend_, camera_, cfg, frame_time_ms_, reset)) {
        const bool ru = (cfg.ui_language == 0);
        push_toast(ru ? "Готово! 4 кадра сохранены в majestic_captures"
                      : "Done! 4 frames saved to majestic_captures", 3.5f);
    }
#else
    (void)active_mv_tex;
#endif

    // Step 3 & Step 4: Optional RCAS + Fused Night-Only HDR LED Guard, and delivery back to GTA V
    const bool need_rcas      = (active_backend_ != AAMode::FSR3) && (cfg.active_sharpness() > 0.001f) && !debug_active;
    const bool need_hdr_guard = (active_backend_ == AAMode::DLSS) &&
                                cfg.hdr_led_guard && !debug_active && (t5_srv != nullptr);
    const float rcas_amt      = need_rcas ? cfg.active_sharpness() : 0.0f;

    if (out_w == render_w_ && out_h == render_h_) {
        bool delivered_directly = false;
        if (need_rcas && !need_hdr_guard) {
            // Zero-copy direct-to-RTV RCAS straight into GTA V's scene_tex (only when t5_srv is not read)
            delivered_directly = taa_.sharpen_to_rtv(
                dev11_, ctx, final_srv, scene_tex, render_w_, render_h_,
                scene_desc.Format, rcas_amt);
            if (delivered_directly) {
                taa_.release_sharpen_target();
            }
        }

        if (!delivered_directly) {
            if (need_rcas || need_hdr_guard) {
                ID3D11Texture2D* sharp_tex = nullptr;
                ID3D11ShaderResourceView* sharp_srv = nullptr;
                if (taa_.sharpen(dev11_, ctx, final_srv, out_w, out_h, scene_desc.Format,
                                 rcas_amt, &sharp_tex, &sharp_srv,
                                 need_hdr_guard ? t5_srv : nullptr,
                                 render_w_, render_h_,
                                 need_hdr_guard ? 1.0f : 0.0f,
                                 need_hdr_guard ? exposure_tex_.Get() : nullptr)) {
                    final_tex = sharp_tex;
                    final_srv = sharp_srv;
                }
            } else {
                taa_.release_sharpen_target();
            }

            D3D11_TEXTURE2D_DESC final_desc{};
            final_tex->GetDesc(&final_desc);
            if (BackendTAA::is_copy_compatible_format(scene_desc.Format, final_desc.Format)) {
                ctx->CopyResource(scene_tex, final_tex);
            } else {
                taa_.downsample_to_rtv(dev11_, ctx, final_srv, scene_tex, render_w_, render_h_, scene_desc.Format);
            }
        }

        taa_.release_downsample_target();
        last_scene_tex_.Reset();
        upscaled_srv_.Reset();
        upscaled_tex_.Reset();
        release_redirect_targets();
        has_upscaled_this_frame_ = false;
        upscale_redirect_active_ = false;
        update_draw_hook_mask();
    } else {
        if (need_rcas || need_hdr_guard) {
            ID3D11Texture2D* sharp_tex = nullptr;
            ID3D11ShaderResourceView* sharp_srv = nullptr;
            if (taa_.sharpen(dev11_, ctx, final_srv, out_w, out_h, scene_desc.Format,
                             rcas_amt, &sharp_tex, &sharp_srv,
                             need_hdr_guard ? t5_srv : nullptr,
                             render_w_, render_h_,
                             need_hdr_guard ? 1.0f : 0.0f,
                             need_hdr_guard ? exposure_tex_.Get() : nullptr)) {
                final_tex = sharp_tex;
                final_srv = sharp_srv;
            }
        } else {
            taa_.release_sharpen_target();
        }

        // Zero-copy direct-to-RTV bilinear downsample into GTA V's render-res scene_tex:
        // Eliminates down_tex allocation and CopyResource while keeping GPU timing & bloom/DOF dejittering exact
        if (taa_.downsample_to_rtv(dev11_, ctx, final_srv, scene_tex, render_w_, render_h_, scene_desc.Format)) {
            taa_.release_downsample_target();
        } else {
            taa_.downsample_to_scene(dev11_, ctx, final_srv, scene_tex, render_w_, render_h_, scene_desc.Format);
        }
        last_scene_tex_          = scene_tex;
        upscaled_tex_            = final_tex;
        upscaled_srv_            = final_srv;
        last_scene_t5_w_         = render_w_;
        last_scene_t5_h_         = render_h_;
        has_upscaled_this_frame_ = true;
        upscale_redirect_active_ = false;
        update_draw_hook_mask();
    }

    if (timed) {
        ctx->End(tslot.ts_end.Get());
        ctx->End(tslot.disjoint.Get());
        tslot.in_flight = true;
        timer_idx_ = (timer_idx_ + 1) % kTimerRing;
    }

    in_scene_window_.store(false, std::memory_order_relaxed);
    on_scene_depth_.store(false, std::memory_order_relaxed);
    on_scene_color_.store(false, std::memory_order_relaxed);
    resolved_this_frame_.store(true, std::memory_order_relaxed);
    consecutive_failures_.store(0, std::memory_order_relaxed);
    resolves_total_++;
    main_render_tid_.store(GetCurrentThreadId(), std::memory_order_release);
    if (imm_cmd_native_.load(std::memory_order_relaxed) == 0 && ctx->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE) {
        imm_cmd_native_.store(reinterpret_cast<uint64_t>(ctx), std::memory_order_release);
    }
    if (scene_depth_handle_ != 0) {
        const uint64_t sc_h = reinterpret_cast<uint64_t>(scene_tex);
        if (sc_h != 0 && sc_h != confirmed_scene_color_[0]) {
            confirmed_scene_color_[1] = confirmed_scene_color_[0];
            confirmed_scene_color_[0] = sc_h;
        }
        confirmed_scene_depth_.store(scene_depth_handle_, std::memory_order_release);
        missed_confirmed_frames_ = 0;
    }

    if (!first_resolve_logged_) {
        first_resolve_logged_ = true;
        first_resolve_done_.store(true, std::memory_order_release);
        probe_candidate_shaders_.store(false, std::memory_order_release);
        logged_missing_shaders_.store(false, std::memory_order_release);
        if (!auto_learned_postfx_) {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!unknown_ps_hashes_.empty()) {
                std::unordered_map<uint64_t, UnknownPsInfo>().swap(unknown_ps_hashes_);
            }
        }
        log_info("first resolve succeeded.");
    }
}

bool UpscalerEngine::handle_upscale_chain(
    ID3D11DeviceContext* ctx, bool is_composite,
    uint32_t count, uint32_t instance_count,
    uint32_t first_vertex_or_index, int32_t vertex_offset,
    uint32_t first_instance, bool is_indexed) {

    flush_pending_destroyed_resources();

    if (is_composite) {
        ComPtr<ID3D11ShaderResourceView> vs_t1;
        ctx->VSGetShaderResources(1, 1, &vs_t1);
        if (vs_t1) {
            ComPtr<ID3D11Resource> res;
            vs_t1->GetResource(&res);
            if (res && static_cast<ID3D11Resource*>(exposure_tex_.Get()) != res.Get()) {
                ComPtr<ID3D11Texture2D> tex;
                if (SUCCEEDED(res.As(&tex))) {
                    D3D11_TEXTURE2D_DESC ed{};
                    tex->GetDesc(&ed);
                    if (ed.Width * ed.Height <= 4 && ed.Format == DXGI_FORMAT_R32G32B32A32_FLOAT) {
                        const bool first_learn = !exposure_tex_;
                        exposure_tex_ = tex;
                        if (first_learn) {
                            std::ostringstream oss;
                            oss << "exposure texture learned from composite VS t1: " << ed.Width << "x" << ed.Height;
                            log_info(oss.str());
                        }
                    }
                }
            }
        }

        // Post FX = Normal / Shader Quality = Normal (or rain-stop transition) fallback: if the half-res
        // bloom trigger did not fire this frame, resolve directly before GTA V's composite tonemap draw.
        if (!resolved_this_frame_.load(std::memory_order_relaxed) &&
            !attempted_resolve_this_frame_ &&
            in_scene_window_.load(std::memory_order_relaxed) &&
            ready_.load(std::memory_order_acquire) &&
            render_w_ > 0 && render_h_ > 0 &&
            config_get().mode != AAMode::Off) {

            ComPtr<ID3D11ShaderResourceView> scene_srv;
            ComPtr<ID3D11Texture2D>          scene_tex;
            D3D11_TEXTURE2D_DESC             scene_desc{};
            bool                             found_scene = false;

            auto try_slot = [&](UINT slot, bool require_hdr) -> bool {
                ComPtr<ID3D11ShaderResourceView> srv;
                ctx->PSGetShaderResources(slot, 1, &srv);
                if (!srv) return false;
                ComPtr<ID3D11Resource> res;
                srv->GetResource(&res);
                ComPtr<ID3D11Texture2D> tex;
                if (!res || FAILED(res.As(&tex)) ||
                    tex.Get() == scene_depth_.Get() ||
                    tex.Get() == pre_glass_depth_.Get())
                    return false;
                D3D11_TEXTURE2D_DESC td{};
                tex->GetDesc(&td);
                if (td.SampleDesc.Count > 1) {
                    msaa_detected_.store(true, std::memory_order_relaxed);
                    return false;
                }
                if (td.Width != render_w_ || td.Height != render_h_ ||
                    BackendTAA::to_depth_srv_format(td.Format) != DXGI_FORMAT_UNKNOWN)
                    return false;
                if (require_hdr && !is_hdr_float_format(td.Format))
                    return false;
                scene_srv  = std::move(srv);
                scene_tex  = std::move(tex);
                scene_desc = td;
                return true;
            };

            const UINT pref_slot = (composite_scene_slot_ < 16u) ? static_cast<UINT>(composite_scene_slot_) : 5u;
            found_scene = try_slot(pref_slot, false);
            if (!found_scene && pref_slot != 5u) {
                found_scene = try_slot(5u, false);
            }
            if (!found_scene) {
                for (UINT s = 0; s < 16u; ++s) {
                    if (s == pref_slot || s == 5u) continue;
                    if (try_slot(s, true)) {
                        composite_scene_slot_ = static_cast<uint8_t>(s);
                        found_scene = true;
                        break;
                    }
                }
            }
            if (found_scene && scene_tex && scene_srv) {
                resolve_scene_color(ctx, scene_tex.Get(), scene_srv.Get(), scene_desc, true);
            }
        }
    }

    if (!has_upscaled_this_frame_ || !upscaled_srv_)
        return false;

    // Inspect PS SRVs without mutating D3D11 state yet so we can bail cleanly with zero state leaks
    ComPtr<ID3D11ShaderResourceView> orig_srvs_ref[16];
    ID3D11ShaderResourceView* raw_srvs[16]     = {};
    ID3D11ShaderResourceView* patched_srvs[16] = {};
    ctx->PSGetShaderResources(0, 16, raw_srvs);
    for (UINT slot = 0; slot < 16; ++slot) {
        orig_srvs_ref[slot].Attach(raw_srvs[slot]);
        patched_srvs[slot] = raw_srvs[slot];
    }

    bool replaced_any = false;
    int first_replaced_slot = -1;
    ID3D11Resource* const last_scene_res = static_cast<ID3D11Resource*>(last_scene_tex_.Get());

    for (UINT slot = 0; slot < 16; ++slot) {
        if (!raw_srvs[slot]) continue;
        ComPtr<ID3D11Resource> res;
        raw_srvs[slot]->GetResource(&res);
        ID3D11Resource* res_ptr = res.Get();
        if (!res_ptr) continue;

        if (is_composite && last_scene_res && res_ptr == last_scene_res) {
            patched_srvs[slot] = upscaled_srv_.Get();
            replaced_any = true;
            if (first_replaced_slot < 0) first_replaced_slot = static_cast<int>(slot);
        } else if (upscale_redirect_active_) {
            for (const auto& rt : redirect_targets_) {
                if (rt.orig_tex && static_cast<ID3D11Resource*>(rt.orig_tex) == res_ptr && rt.srv) {
                    patched_srvs[slot] = rt.srv.Get();
                    replaced_any = true;
                    if (first_replaced_slot < 0) first_replaced_slot = static_cast<int>(slot);
                    break;
                }
            }
        }
    }

    // Fallback for composite when DOF/post-FX replaced scene_tex at PS composite scene slot (t5 or auto-learned)
    const UINT comp_slot = (composite_scene_slot_ < 16u) ? static_cast<UINT>(composite_scene_slot_) : 5u;
    if (is_composite && !replaced_any && raw_srvs[comp_slot] && render_w_ > 0 && render_h_ > 0) {
        ComPtr<ID3D11Resource> res;
        raw_srvs[comp_slot]->GetResource(&res);
        ComPtr<ID3D11Texture2D> tex;
        if (res && SUCCEEDED(res.As(&tex))) {
            ID3D11Texture2D* tex_ptr = tex.Get();
            if (tex_ptr != scene_depth_.Get() && tex_ptr != pre_glass_depth_.Get()) {
                D3D11_TEXTURE2D_DESC td{};
                tex_ptr->GetDesc(&td);
                if (td.Width == render_w_ && td.Height == render_h_ && td.SampleDesc.Count == 1 &&
                    BackendTAA::to_depth_srv_format(td.Format) == DXGI_FORMAT_UNKNOWN) {
                    patched_srvs[comp_slot] = upscaled_srv_.Get();
                    replaced_any = true;
                    first_replaced_slot = static_cast<int>(comp_slot);
                }
            }
        }
    }

    if (!replaced_any)
        return false;

    // Save current OM RTVs + DSV and validate output target BEFORE modifying any state
    ComPtr<ID3D11RenderTargetView> orig_rtvs_ref[8];
    ID3D11RenderTargetView* orig_rtvs[8] = {};
    ComPtr<ID3D11DepthStencilView> orig_dsv;
    ctx->OMGetRenderTargets(8, orig_rtvs, &orig_dsv);
    for (UINT i = 0; i < 8; ++i) orig_rtvs_ref[i].Attach(orig_rtvs[i]);
    if (!orig_rtvs[0])
        return false;

    D3D11_RENDER_TARGET_VIEW_DESC rvd{};
    orig_rtvs[0]->GetDesc(&rvd);
    ComPtr<ID3D11Resource> rtv_res;
    orig_rtvs[0]->GetResource(&rtv_res);
    ComPtr<ID3D11Texture2D> rtv_tex;
    if (!rtv_res || FAILED(rtv_res.As(&rtv_tex)))
        return false;

    D3D11_TEXTURE2D_DESC rtv_desc{};
    rtv_tex->GetDesc(&rtv_desc);

    bool do_redirect = false;
    RedirectTarget* rt = nullptr;
    if (rtv_desc.Width == display_w_ && rtv_desc.Height == display_h_) {
        upscale_redirect_active_ = false;
        update_draw_hook_mask();
        if (!logged_upscale_deliver_) {
            logged_upscale_deliver_ = true;
            std::ostringstream oss;
            oss << "upscale delivered to display RTV " << display_w_ << "x" << display_h_
                << " via slot t" << first_replaced_slot;
            log_info(oss.str());
        }
    } else if (rtv_desc.Width == render_w_ && rtv_desc.Height == render_h_ && rtv_desc.SampleDesc.Count == 1) {
        rt = get_or_create_redirect_target(rtv_tex.Get(), rtv_desc.Format, rvd.Format);
        if (!rt || !rt->rtv)
            return false;
        do_redirect = true;
        upscale_redirect_active_ = true;
        update_draw_hook_mask();
        if (!logged_upscale_redirect_) {
            logged_upscale_redirect_ = true;
            std::ostringstream oss;
            oss << "upscale redirected composite RTV " << render_w_ << "x" << render_h_
                << " -> " << display_w_ << "x" << display_h_
                << " (slot t" << first_replaced_slot << ")";
            log_info(oss.str());
        }
    } else {
        return false;
    }

    // Save viewport/scissor if redirecting, apply temporary overrides, execute the exact draw ourselves,
    // and immediately restore ALL D3D11 state so zero modified bindings leak to GTA V or ReShade!
    UINT num_vp = 16;
    D3D11_VIEWPORT orig_vps[16]{};
    UINT num_sc = 16;
    D3D11_RECT orig_scs[16]{};
    if (do_redirect) {
        ctx->RSGetViewports(&num_vp, orig_vps);
        ctx->RSGetScissorRects(&num_sc, orig_scs);

        ID3D11RenderTargetView* new_rtv = rt->rtv.Get();
        ctx->OMSetRenderTargets(1, &new_rtv, nullptr);

        D3D11_VIEWPORT vp{};
        vp.Width    = static_cast<float>(display_w_);
        vp.Height   = static_cast<float>(display_h_);
        vp.MaxDepth = 1.0f;
        ctx->RSSetViewports(1, &vp);

        D3D11_RECT sc{};
        sc.right  = static_cast<LONG>(display_w_);
        sc.bottom = static_cast<LONG>(display_h_);
        ctx->RSSetScissorRects(1, &sc);
    }

    ctx->PSSetShaderResources(0, 16, patched_srvs);

    {
        ScopedUpscaleDrawGuard draw_guard;
        if (is_indexed) {
            if (instance_count > 1 || first_instance != 0) {
                ctx->DrawIndexedInstanced(count, instance_count, first_vertex_or_index, vertex_offset, first_instance);
            } else {
                ctx->DrawIndexed(count, first_vertex_or_index, vertex_offset);
            }
        } else {
            if (instance_count > 1 || first_instance != 0) {
                ctx->DrawInstanced(count, instance_count, first_vertex_or_index, first_instance);
            } else {
                ctx->Draw(count, first_vertex_or_index);
            }
        }
    }

    // Restore original D3D11 bindings cleanly (unbind redirected RTV before restoring PS SRVs)
    if (do_redirect) {
        ctx->OMSetRenderTargets(8, orig_rtvs, orig_dsv.Get());
        ctx->RSSetViewports(num_vp, num_vp ? orig_vps : nullptr);
        ctx->RSSetScissorRects(num_sc, num_sc ? orig_scs : nullptr);
    }
    ctx->PSSetShaderResources(0, 16, raw_srvs);
    return true;
}

void UpscalerEngine::probe_candidate_postfx_draw(ID3D11DeviceContext* ctx) {
    if (!ctx || cur_ps_handle_ == 0 || candidate_ps_count_ >= kMaxCandidatePsLog ||
        render_w_ == 0 || render_h_ == 0)
        return;

    // Genuine Post-FX & Composite passes NEVER bind a Depth-Stencil View (filters out SSAO, deferred lighting, sky, glass)
    ComPtr<ID3D11RenderTargetView> rtv0;
    ComPtr<ID3D11DepthStencilView> dsv;
    ctx->OMGetRenderTargets(1, &rtv0, &dsv);
    if (!rtv0 || dsv) return;

    ComPtr<ID3D11Resource> rtv_res;
    rtv0->GetResource(&rtv_res);
    ComPtr<ID3D11Texture2D> rtv_tex;
    if (!rtv_res || FAILED(rtv_res.As(&rtv_tex))) return;

    D3D11_TEXTURE2D_DESC rtv_desc{};
    rtv_tex->GetDesc(&rtv_desc);

    const bool is_half_res =
        (rtv_desc.Width * 2 + 2 >= render_w_ && rtv_desc.Width * 2 <= render_w_ + 2 &&
         rtv_desc.Height * 2 + 2 >= render_h_ && rtv_desc.Height * 2 <= render_h_ + 2);
    const bool is_full_res =
        (rtv_desc.Width == render_w_ && rtv_desc.Height == render_h_) ||
        (display_w_ > 0 && display_h_ > 0 && rtv_desc.Width == display_w_ && rtv_desc.Height == display_h_);

    const bool is_half_hdr = is_half_res && is_hdr_float_format(rtv_desc.Format);
    const bool is_full_ldr = is_full_res && is_ldr_unorm_format(rtv_desc.Format);
    if (!is_half_hdr && !is_full_ldr) return;

    // Scan PS t0..t15 (preferring t5 first) strictly for full-res HDR float scene color (R16G16B16A16F / R11G11B10F)
    ComPtr<ID3D11ShaderResourceView> srvs_ref[16];
    ID3D11ShaderResourceView* raw_srvs[16] = {};
    ctx->PSGetShaderResources(0, 16, raw_srvs);
    for (UINT s = 0; s < 16; ++s) srvs_ref[s].Attach(raw_srvs[s]);

    int matched_slot = -1;
    DXGI_FORMAT matched_in_fmt = DXGI_FORMAT_UNKNOWN;
    auto check_slot = [&](UINT s) -> bool {
        if (!raw_srvs[s]) return false;
        ComPtr<ID3D11Resource> res;
        raw_srvs[s]->GetResource(&res);
        ComPtr<ID3D11Texture2D> tex;
        if (!res || FAILED(res.As(&tex))) return false;
        if (tex.Get() == scene_depth_.Get() || tex.Get() == pre_glass_depth_.Get()) return false;
        D3D11_TEXTURE2D_DESC td{};
        tex->GetDesc(&td);
        if (td.SampleDesc.Count > 1 || td.Width != render_w_ || td.Height != render_h_)
            return false;
        if (!is_hdr_float_format(td.Format))
            return false;
        matched_in_fmt = td.Format;
        return true;
    };

    if (check_slot(5)) {
        matched_slot = 5;
    } else {
        for (UINT s = 0; s < 16; ++s) {
            if (s != 5 && check_slot(s)) {
                matched_slot = static_cast<int>(s);
                break;
            }
        }
    }
    if (matched_slot < 0) return;

    bool has_vs_t1 = false;
    {
        ComPtr<ID3D11ShaderResourceView> vs_t1;
        ctx->VSGetShaderResources(1, 1, &vs_t1);
        if (vs_t1) {
            ComPtr<ID3D11Resource> vres;
            vs_t1->GetResource(&vres);
            ComPtr<ID3D11Texture2D> vtex;
            if (vres && SUCCEEDED(vres.As(&vtex))) {
                D3D11_TEXTURE2D_DESC vd{};
                vtex->GetDesc(&vd);
                has_vs_t1 = (vd.Width * vd.Height <= 4 && vd.Format == DXGI_FORMAT_R32G32B32A32_FLOAT);
            }
        }
    }

    UnknownPsInfo info{};
    bool known_trig = false;
    bool known_comp = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = unknown_ps_hashes_.find(cur_ps_handle_);
        if (it != unknown_ps_hashes_.end()) {
            info = it->second;
        }
        auto pit = pipelines_.find(cur_ps_handle_);
        if (pit != pipelines_.end()) {
            if (info.hash == 0) info.hash = pit->second.hash;
            known_trig = pit->second.is_trigger;
            known_comp = pit->second.is_composite;
        }
    }

    uint32_t same_kind_cnt = 0;
    for (uint32_t i = 0; i < candidate_ps_count_; ++i) {
        if (candidate_ps_[i].handle == cur_ps_handle_ &&
            candidate_ps_[i].srv_slot == static_cast<uint8_t>(matched_slot))
            return;
        if (candidate_ps_[i].is_half_res == is_half_hdr) same_kind_cnt++;
    }
    // Keep at most 3 of each kind (half-res HDR trigger / full-res HDR->LDR composite)
    if (same_kind_cnt >= 3u) return;
    candidate_ps_[candidate_ps_count_++] = CandidatePsLog{
        cur_ps_handle_, info.hash, rtv_desc.Width, rtv_desc.Height, info.code_size,
        static_cast<uint32_t>(matched_in_fmt), static_cast<uint32_t>(rtv_desc.Format),
        static_cast<uint8_t>(matched_slot), is_half_hdr, is_full_ldr, known_trig, known_comp, has_vs_t1
    };
}

bool UpscalerEngine::on_draw(
    reshade::api::command_list* cmd,
    uint32_t vertex_or_index_count, uint32_t instance_count,
    uint32_t first_vertex_or_index, int32_t vertex_offset,
    uint32_t first_instance, bool is_indexed) {

    if (tls_upscale_draw_flag())
        return false;
    const uint8_t mask = draw_hook_mask_.load(std::memory_order_relaxed);
    if (mask == 0)
        return false;
    if ((mask & 3u) == 0 && vertex_or_index_count > 6)
        return false;
    if (!is_immediate_context(cmd) || !device_gate::is_game_device(cmd->get_device()))
        return false;

    auto* ctx = reinterpret_cast<ID3D11DeviceContext*>(cmd->get_native());
    if (!ctx) return false;

    if (probe_candidate_shaders_.load(std::memory_order_relaxed) && vertex_or_index_count <= 6) {
        probe_candidate_postfx_draw(ctx);
    }

    if (cur_ps_is_trigger_) {
        handle_postfx_trigger(ctx);
        return false;
    }
    if (cur_ps_is_composite_ || upscale_redirect_active_) {
        return handle_upscale_chain(ctx, cur_ps_is_composite_,
                                    vertex_or_index_count, instance_count,
                                    first_vertex_or_index, vertex_offset,
                                    first_instance, is_indexed);
    }
    return false;
}

void UpscalerEngine::poll_hotkeys() {
    Config& cfg = config_get();
    if (!cfg.hotkeys_enabled) {
        f9_was_down_ = false;
#ifdef MAJESTIC_DEV_CAPTURE
        f11_was_down_ = false;
#endif
        return;
    }

    // Only react when GTA V window is focused
    HWND fg = GetForegroundWindow();
    DWORD fg_pid = 0;
    if (fg) GetWindowThreadProcessId(fg, &fg_pid);
    if (fg_pid != GetCurrentProcessId()) {
        f9_was_down_ = false;
#ifdef MAJESTIC_DEV_CAPTURE
        f11_was_down_ = false;
#endif
        return;
    }

    const bool f9_down = (GetAsyncKeyState(VK_F9) & 0x8000) != 0;

    if (f9_down && !f9_was_down_) {
        if (cfg.mode == AAMode::Off) {
            cfg.mode = (last_nonzero_mode_ != AAMode::Off) ? last_nonzero_mode_ : AAMode::DLSS;
            const char* name = (cfg.mode == AAMode::DLSS) ? "DLSS" :
                               (cfg.mode == AAMode::FSR3) ? "FSR 3.1" : "TAA";
            push_toast(cfg.ui_language == 0
                ? (std::string("Majestic Upscaler: ") + name + " ВКЛ")
                : (std::string("Majestic Upscaler: ") + name + " ON"));
        } else {
            last_nonzero_mode_ = cfg.mode;
            cfg.mode = AAMode::Off;
            push_toast(cfg.ui_language == 0 ? "Majestic Upscaler: ВЫКЛ" : "Majestic Upscaler: OFF");
        }
        config_save();
    }

#ifdef MAJESTIC_DEV_CAPTURE
    const bool f11_down = (GetAsyncKeyState(VK_F11) & 0x8000) != 0;
    if (f11_down && !f11_was_down_ && cfg.mode != AAMode::Off) {
        request_dev_capture();
    }
    f11_was_down_ = f11_down;
#endif

    f9_was_down_ = f9_down;
}

void UpscalerEngine::on_present(reshade::api::command_queue* queue, reshade::api::swapchain* swapchain) {
    (void)queue;
    if (!swapchain || !device_gate::is_game_swapchain(swapchain))
        return;

    main_render_tid_.store(GetCurrentThreadId(), std::memory_order_release);

    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    if (qpc_freq_.QuadPart > 0 && last_present_qpc_.QuadPart > 0) {
        double dt = double(now.QuadPart - last_present_qpc_.QuadPart) * 1000.0 / double(qpc_freq_.QuadPart);
        frame_time_ms_ = static_cast<float>(std::clamp(dt, 0.5, 250.0));
        float inst_fps = 1000.0f / frame_time_ms_;
        fps_smoothed_ = (fps_smoothed_ < 1.0f) ? inst_fps : (fps_smoothed_ * 0.92f + inst_fps * 0.08f);
        frametime_history_[frametime_head_] = frame_time_ms_;
        frametime_head_ = (frametime_head_ + 1) % static_cast<uint32_t>(frametime_history_.size());
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (toast_remaining_s_ > 0.0f) {
                toast_remaining_s_ = std::max(0.0f, toast_remaining_s_ - frame_time_ms_ * 0.001f);
            }
        }
    }
    last_present_qpc_ = now;

    flush_pending_destroyed_resources();

    if (imm_ctx11_) {
        poll_gpu_timers(imm_ctx11_.Get());
    }

    poll_hotkeys();

    if (adapter3_ && qpc_freq_.QuadPart > 0) {
        const bool should_poll = (last_vram_qpc_.QuadPart == 0) ||
            ((now.QuadPart - last_vram_qpc_.QuadPart) * 2 >= qpc_freq_.QuadPart);
        if (should_poll) {
            last_vram_qpc_ = now;
            DXGI_QUERY_VIDEO_MEMORY_INFO local_info{};
            if (SUCCEEDED(adapter3_->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &local_info))) {
                vram_used_mb_   = static_cast<uint32_t>(local_info.CurrentUsage >> 20);
                vram_budget_mb_ = static_cast<uint32_t>(local_info.Budget >> 20);
            }
            DXGI_QUERY_VIDEO_MEMORY_INFO shared_info{};
            if (SUCCEEDED(adapter3_->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &shared_info))) {
                vram_shared_mb_ = static_cast<uint32_t>(shared_info.CurrentUsage >> 20);
            }
        }
    }

    const Config& cfg = config_get();
    if (cfg.mode != last_mode_) {
        update_backend_vram_for_mode(cfg.mode);
    }
    update_live_lod_bias();

    // Advance 3-frame sampler retirement ring and release displaced clones OUTSIDE mutex_ under
    // ScopedCloneSamplerGuard (releasing ID3D11SamplerState while holding mutex_ synchronously fires
    // ReShade destroy_sampler -> on_destroy_sampler -> recursive std::mutex lock -> abort()).
    std::vector<ComPtr<ID3D11SamplerState>> samplers_to_release;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        retired_sampler_idx_ = (retired_sampler_idx_ + 1u) % kRetiredSamplerRings;
        samplers_to_release.swap(retired_samplers_[retired_sampler_idx_]);
    }
    if (!samplers_to_release.empty()) {
        ScopedCloneSamplerGuard clone_guard;
        samplers_to_release.clear();
    }

    // Close scene window BEFORE committing camera/object ping-pong buffers so late deferred unmaps
    // on non-resolved frames (pause/menu/cutscene) never race with commit_frame()
    in_scene_window_.store(false, std::memory_order_release);
    on_scene_depth_.store(false, std::memory_order_relaxed);
    on_scene_color_.store(false, std::memory_order_relaxed);

    camera_.commit_frame(frame_time_ms_);
    const bool msaa_now = msaa_detected_.load(std::memory_order_relaxed);
    bool active = (cfg.mode != AAMode::Off) && !msaa_now;
    camera_.advance_frame(render_w_, render_h_, display_w_, display_h_, active);

    const bool was_resolved = resolved_this_frame_.load(std::memory_order_relaxed);
    const uint64_t cam_caps_now = camera_.total_captures();
    const bool cam_active_this_frame = (cam_caps_now > last_present_cam_cap_);
    last_present_cam_cap_ = cam_caps_now;

    if (probe_candidate_shaders_.load(std::memory_order_relaxed)) {
        // Completed 1-frame surgical HDR Post-FX / Composite probe (dsv == nullptr, HDR float -> half-res HDR or full-res LDR)
        probe_candidate_shaders_.store(false, std::memory_order_release);

        // Prefer canonical PS t5 composites when present so post-tonemap draws with stale HDR SRVs on t6..t15 are ignored
        bool has_t5_comp = false;
        for (uint32_t i = 0; i < candidate_ps_count_; ++i) {
            if (candidate_ps_[i].is_hdr_to_ldr && candidate_ps_[i].srv_slot == 5u) {
                has_t5_comp = true;
                break;
            }
        }

        uint32_t newly_learned = 0;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (uint32_t i = 0; i < candidate_ps_count_ && auto_learned_count_ < kMaxAutoLearnedPipes; ++i) {
                const auto& c = candidate_ps_[i];
                if (c.handle == 0) continue;
                const bool comp_slot_ok = (!has_t5_comp || c.srv_slot == 5u);
                const bool learn_comp = c.is_hdr_to_ldr && comp_slot_ok && !c.is_known_comp;
                const bool learn_trig = c.is_half_res && c.has_vs_t1 && c.srv_slot == 5u && !c.is_known_trig;
                if (!learn_comp && !learn_trig) continue;

                auto& pi = pipelines_[c.handle];
                if (pi.hash == 0) pi.hash = c.hash;
                if (learn_trig) pi.is_trigger   = true;
                if (learn_comp) {
                    pi.is_composite = true;
                    if (c.srv_slot == 5u || !has_t5_comp) {
                        composite_scene_slot_ = c.srv_slot;
                    }
                }
                auto_learned_count_++;
                newly_learned++;
            }
            if (newly_learned > 0) {
                rebuild_fast_pipe_table_locked();
                if (auto_learned_count_ >= kMaxAutoLearnedPipes && !unknown_ps_hashes_.empty()) {
                    std::unordered_map<uint64_t, UnknownPsInfo>().swap(unknown_ps_hashes_);
                }
            }
        }

        if (newly_learned > 0) {
            auto_learned_postfx_ = true;
            auto_reprobe_miss_   = 0;
            logged_missing_shaders_.store(false, std::memory_order_release);
            std::ostringstream oss;
            oss << "upscaler: auto-learned " << newly_learned << " Post-FX/Composite PS (Post FX Normal / custom pack): ";
            bool first_logged = true;
            for (uint32_t i = 0; i < candidate_ps_count_; ++i) {
                const auto& c = candidate_ps_[i];
                const bool comp_slot_ok = (!has_t5_comp || c.srv_slot == 5u);
                if (!((c.is_hdr_to_ldr && comp_slot_ok) || (c.is_half_res && c.has_vs_t1 && c.srv_slot == 5u))) continue;
                if (!first_logged) oss << ", ";
                first_logged = false;
                oss << "0x" << std::hex << std::setw(8) << std::setfill('0') << c.hash << std::dec
                    << " [" << (c.is_half_res ? "trigger" : "composite")
                    << " t" << static_cast<unsigned>(c.srv_slot)
                    << " fmt=" << c.in_fmt << "->" << c.out_fmt
                    << " rtv=" << c.rtv_w << "x" << c.rtv_h
                    << " vs_t1=" << (c.has_vs_t1 ? 1 : 0)
                    << " " << c.code_size << "B]";
            }
            log_info(oss.str());
        } else if (resolves_total_ == 0) {
            logged_missing_shaders_.store(true, std::memory_order_release);
            {
                std::lock_guard<std::mutex> lock(mutex_);
                std::unordered_map<uint64_t, UnknownPsInfo>().swap(unknown_ps_hashes_);
            }
            std::ostringstream hdr;
            hdr << "upscaler: 60+ camera frames captured with 0 resolves (known_pipes="
                << known_pipe_count_.load(std::memory_order_relaxed)
                << " render=" << render_w_ << "x" << render_h_
                << " display=" << display_w_ << "x" << display_h_
                << ") — no HDR Post-FX/Composite pass detected (check GTA V Post FX / Shader Quality = High+, custom postfx.fxc, or ENB); pausing jitter.";
            log_warn(hdr.str());
        }
    } else if (!logged_missing_shaders_.load(std::memory_order_relaxed) && cfg.mode != AAMode::Off && !msaa_now &&
               cam_caps_now > 60 && resolves_total_ == 0) {
        // Arm a single diagnostic & auto-learning probe frame for Post FX = Normal / Shader Quality = Normal / custom postfx.fxc
        candidate_ps_count_ = 0;
        probe_candidate_shaders_.store(true, std::memory_order_release);
    } else if (auto_learned_postfx_ && cfg.mode != AAMode::Off && !msaa_now &&
               auto_learned_count_ < kMaxAutoLearnedPipes) {
        if (was_resolved) {
            auto_reprobe_miss_ = 0;
        } else if (cam_active_this_frame) {
            if (++auto_reprobe_miss_ >= 6u) {
                auto_reprobe_miss_  = 0;
                candidate_ps_count_ = 0;
                probe_candidate_shaders_.store(true, std::memory_order_release);
            }
        }
    }

    // Update expected post-FX triggers per frame (1 in clear weather, 2+ in rain with mid-scene rain-drop copy)
    const bool rain_stop_transition = (!was_resolved && triggers_this_frame_ > 0 &&
                                       triggers_this_frame_ < expected_triggers_per_frame_);
    if (triggers_this_frame_ > 0) {
        expected_triggers_per_frame_ = triggers_this_frame_;
    }
    triggers_this_frame_ = 0;

    // If user changed Frame Scaling live in GTA V settings, the old confirmed depth/color textures are destroyed;
    // release held game COM references after 8 missed frames (~0.1s) so brief menu flashes don't churn caches.
    if (confirmed_scene_depth_.load(std::memory_order_relaxed) != 0 && !was_resolved && !rain_stop_transition && cfg.mode != AAMode::Off) {
        missed_confirmed_frames_++;
        if (missed_confirmed_frames_ >= 8) {
            confirmed_scene_depth_.store(0, std::memory_order_release);
            confirmed_scene_color_[0]    = 0;
            confirmed_scene_color_[1]    = 0;
            missed_confirmed_frames_     = 0;
            expected_triggers_per_frame_ = 1;
            reflection_dsv_count_        = 0;
            scene_dsv_handle_            = 0;
            scene_depth_handle_          = 0;
            pre_glass_depth_handle_      = 0;
            scene_depth_.Reset();
            pre_glass_depth_.Reset();
            for (int i = 0; i < 2; ++i) {
                cached_depth_srv_[i].Reset();
                cached_depth_src_[i].Reset();
            }
            if (exposure_tex_) {
                dlss_.invalidate_exposure_source(exposure_tex_.Get());
                taa_.invalidate_exposure_source(exposure_tex_.Get());
                exposure_tex_.Reset();
            }
            taa_.release_scene_rtv_cache();
            release_redirect_targets();
            clear_view_res_cache();
        }
    }

    last_imm_dsv_handle_.store(0, std::memory_order_relaxed);
    last_imm_dsv_res_.store(0, std::memory_order_relaxed);
    last_imm_rtv0_handle_.store(0, std::memory_order_relaxed);
    last_imm_rtv0_res_.store(0, std::memory_order_relaxed);
    cur_ps_handle_           = 0;
    cur_ps_is_trigger_       = false;
    cur_ps_is_composite_     = false;
    cur_ps_hash_             = 0;
    resolved_this_frame_.store(false, std::memory_order_relaxed);
    attempted_resolve_this_frame_ = false;
    has_upscaled_this_frame_ = false;
    upscale_redirect_active_ = false;
    update_draw_hook_mask();
    last_scene_tex_.Reset();
    upscaled_srv_.Reset();
    upscaled_tex_.Reset();
    pre_glass_depth_.Reset();
    pre_glass_depth_handle_  = 0;
}

EngineStatus UpscalerEngine::get_status() const {
    EngineStatus st{};
    st.device_ready      = ready_.load(std::memory_order_acquire);
    st.camera_ok         = camera_.total_captures() > 0;
    st.msaa_detected     = msaa_detected_.load(std::memory_order_relaxed);
    st.render_w          = render_w_;
    st.render_h          = render_h_;
    st.display_w         = display_w_;
    st.display_h         = display_h_;
    st.active_backend    = active_backend_;
    st.fallback_to_taa   = fallback_to_taa_;
    st.dlss_available     = dlss_.is_available();
    st.fsr_available      = fsr3_.is_available();
    st.dlss_init_failed   = dlss_.init_failed();
    st.fsr_init_failed    = fsr3_.init_failed();
    st.applied_lod_bias   = applied_lod_bias_.load(std::memory_order_relaxed);
    st.biased_samplers    = biased_samplers_.load(std::memory_order_relaxed);
    st.resolves_total     = resolves_total_;
    st.camera_captures    = camera_.total_captures();
    st.known_pipelines    = known_pipe_count_.load(std::memory_order_relaxed);
    st.moving_objects     = camera_.last_moving_objects();
    st.secondary_cbs      = camera_.confirmed_secondary_count();
    st.jitter_phase       = camera_.jitter_phase();
    st.jitter_phase_count = camera_.jitter_phase_count();
    st.vram_used_mb       = vram_used_mb_;
    st.vram_budget_mb     = vram_budget_mb_;
    st.vram_shared_mb     = vram_shared_mb_;
    st.fps                = fps_smoothed_;
    st.frame_time_ms      = frame_time_ms_;
    st.upscaler_gpu_ms    = upscaler_gpu_ms_;
    st.frametime_history  = frametime_history_;
    st.frametime_head     = frametime_head_;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        st.toast_text        = toast_text_;
        st.toast_remaining_s = toast_remaining_s_;
        st.dlss_status       = cached_dlss_status_;
        st.fsr_status        = cached_fsr_status_;
    }
#ifdef MAJESTIC_DEV_CAPTURE
    st.capture_active   = capture_.is_capturing();
    st.last_capture_dir = capture_.last_capture_dir();
#endif
    return st;
}

} // namespace gtav_up
