#pragma once
#include "common.h"
#include <memory>

namespace gtav_up {

struct CameraFrame {
    bool   valid = false;
    Mat4d  view{};
    Mat4d  proj{};
    Mat4d  view_proj{};      // Unjittered View * Proj
    Mat4d  inv_view_proj{};  // Unjittered inverse(View * Proj)
    float  vp_row_f[16] = {};
    float  vp_col_f[16] = {};
    double cam_pos[3] = {};
    float  near_plane = 0.15f;
    float  far_plane  = 10000.0f;
    float  fov_y_rad  = 0.8726646f; // ~50 deg fallback
};

struct alignas(16) MovingObjectGPU {
    float cur_rel_to_prev_clip[16];
    float center_rel_radius_sq[4];
    float axis_x_ext_x[4];
    float axis_y_ext_y[4];
    float axis_z_ext_z[4];
    float screen_uv_bounds[4]; // xy = minUV, zw = maxUV (conservative 2D screen AABB)
};
static_assert(sizeof(MovingObjectGPU) == 144, "MovingObjectGPU must match HLSL MovingObject");

enum class UnmapResult : uint8_t {
    None     = 0,
    Mirrored = 1, // Mirrored planar reflection camera detected (rain/puddle/water scene)
};

class CameraTracker {
public:
    static constexpr uint32_t kMaxMovingObjectsGPU = 16;
    static constexpr uint32_t kInFlightStripes     = 16;

    // Constant buffer classification kinds stored in FastCbSlot::meta [0..2]
    static constexpr uint32_t kCbKindMask       = 7u;
    static constexpr uint32_t kCbKindEmpty      = 0u;
    static constexpr uint32_t kCbKindPrimaryB1  = 1u;
    static constexpr uint32_t kCbKindSecActive  = 2u;
    static constexpr uint32_t kCbKindSecIgnored = 3u;
    static constexpr uint32_t kCbKindNotB1Only  = 4u; // 64..4096 B seen at b1 (not 256..512 B); still eligible at b0,b2..b13

    CameraTracker();
    ~CameraTracker();
    CameraTracker(const CameraTracker&) = delete;
    CameraTracker& operator=(const CameraTracker&) = delete;

    void reset();
    void mark_cut() noexcept;

    void advance_frame(uint32_t render_w, uint32_t render_h, uint32_t display_w, uint32_t display_h, bool active);

    // O(1) lock-free constant buffer metadata lookup (reads active double-buffered table)
    uint32_t lookup_cb_meta(uint64_t buffer_handle) const noexcept {
        if (buffer_handle == 0 || cb_table_count_.load(std::memory_order_relaxed) == 0)
            return kCbKindEmpty;
        const auto& tbl = cb_tables_[cb_active_table_.load(std::memory_order_acquire)];
        uint32_t idx = hash_cb_handle(buffer_handle) & kCbTableMask;
        for (uint32_t step = 0; step < 64; ++step) {
            const auto& slot = tbl[(idx + step) & kCbTableMask];
            uint64_t h = slot.handle.load(std::memory_order_acquire);
            if (h == 0) return kCbKindEmpty;
            if (h == buffer_handle) {
                uint32_t m = slot.meta.load(std::memory_order_acquire);
                if (slot.handle.load(std::memory_order_acquire) == buffer_handle)
                    return m;
                return kCbKindEmpty;
            }
        }
        return kCbKindEmpty;
    }

    bool is_known_b1(uint64_t buffer_handle) const noexcept {
        return (lookup_cb_meta(buffer_handle) & kCbKindMask) == kCbKindPrimaryB1;
    }

    uint32_t cb_generation() const noexcept {
        return cb_gen_.load(std::memory_order_acquire);
    }

    static bool has_tls_mapped() noexcept;

    void track_b1_buffer(uint64_t buffer_handle, uint64_t size_bytes);
    void track_secondary_buffer(uint64_t buffer_handle, uint64_t size_bytes, uint32_t vs_slot);
    void record_rejected_cb(uint64_t buffer_handle, uint64_t size_bytes, bool only_not_b1);
    void on_destroy_buffer(uint64_t buffer_handle) noexcept;

#ifdef MAJESTIC_L1_SHADOW
    void on_map_buffer_if_tracked(uint64_t buffer_handle, uint64_t offset, uint64_t size,
                                  bool is_write_discard, void** data_inout, bool allow_shadow);
#else
    void on_map_buffer_if_tracked(uint64_t buffer_handle, uint64_t offset, uint64_t size,
                                  void* mapped_ptr);
#endif
    UnmapResult on_unmap_buffer(uint64_t buffer_handle, bool in_scene_window, bool jitter_enabled,
                                bool track_objects, float expected_aspect);

    uint32_t build_moving_objects(MovingObjectGPU out[kMaxMovingObjectsGPU], float out_union_uv[4], float frame_time_ms = 16.67f) const;

    void commit_frame(float frame_time_ms = 16.67f);

    const CameraFrame& current() const { return cur_; }
    const CameraFrame& previous() const { return prev_; }
    bool current_valid() const noexcept { return cur_valid_.load(std::memory_order_acquire); }
    bool has_previous() const { return prev_.valid; }
    bool cut_detected() const { return cut_detected_; }

    uint32_t jitter_phase() const noexcept { return jitter_phase_; }
    uint32_t jitter_phase_count() const noexcept { return jitter_phase_count_; }
    float jitter_px_x() const { return jitter_px_x_; }
    float jitter_px_y() const { return jitter_px_y_; }
    float prev_jitter_px_x() const { return prev_jitter_px_x_; }
    float prev_jitter_px_y() const { return prev_jitter_px_y_; }
    float jitter_ndc_x() const noexcept { return jitter_ndc_x_.load(std::memory_order_relaxed); }
    float jitter_ndc_y() const noexcept { return jitter_ndc_y_.load(std::memory_order_relaxed); }

    uint64_t total_captures() const { return total_captures_.load(std::memory_order_relaxed); }
    uint64_t total_jittered() const { return total_jittered_.load(std::memory_order_relaxed); }
    uint32_t last_moving_objects() const noexcept { return last_moving_objects_.load(std::memory_order_relaxed); }
    uint32_t confirmed_secondary_count() const { return confirmed_sec_count_.load(std::memory_order_relaxed); }

private:
    // Compact 80-byte candidate record (defers double-precision & sqrt work exclusively to moving entities)
    struct TrackedObject {
        float world_f[16] = {};
        float pos[3]      = {};
        float dist_sq_cam = 0.0f;
    };

    // Compact 12-byte instanced wheel position (from secondary b4 World+WVP) for exact car/bike/ped sizing
    struct TrackedWheel {
        float pos[3] = {};
    };

    void record_wheel_pos(float px, float py, float pz);

    static constexpr int32_t kSecUnprobed     = -1;
    static constexpr int32_t kSecIgnored      = -2;
    static constexpr int32_t kSecColMajorBit  = 0x10000;
    static constexpr int32_t kSecWorldWvpMode = 0x20000; // World @ 0x00 + WorldViewProj @ 0x40 (instanced wheels)

    struct SecondaryCB {
        std::atomic<uint64_t> handle{0};
        std::atomic<int32_t>  vp_offset{kSecUnprobed};
        std::atomic<uint32_t> probes_left{0};
        std::atomic<uint32_t> last_probe_frame{0};
        std::atomic<uint32_t> frame_probes{0};
        std::atomic<uint32_t> size_bytes{0};
        std::atomic<uint32_t> vs_slot{0};
    };

    enum class ExtractStatus : uint8_t { Rejected = 0, Captured = 1, Mirrored = 2 };

    __declspec(noinline) int32_t probe_secondary_cb(
        uint64_t buffer_handle, uint32_t sec_idx, uint32_t slot_size_bytes,
        const float* data, bool is_cached);

#ifdef MAJESTIC_L1_SHADOW
    ExtractStatus extract_camera_once(const float* data, float expected_aspect, bool is_cached);
    void apply_jitter_inplace(float* data, float jx, float jy, bool is_cached);
    void handle_secondary_unmap(uint64_t buffer_handle, uint32_t sec_idx, uint32_t slot_size_bytes,
                                float* data, bool jitter_enabled, bool track_objects, bool is_cached);
    void record_object_if_dynamic(const float* data, bool is_cached);
#else
    ExtractStatus extract_camera_once(const float* data, float expected_aspect);
    void apply_jitter_inplace(float* data, float jx, float jy);
    void handle_secondary_unmap(uint64_t buffer_handle, uint32_t sec_idx, uint32_t slot_size_bytes,
                                float* data, bool jitter_enabled, bool track_objects);
    void record_object_if_dynamic(const float* data);
#endif

    static constexpr uint32_t kMaxKnownB1        = 32;
    static constexpr uint32_t kMaxSecondaryCB    = 128;
    static constexpr uint32_t kMaxTrackedObjects = 2048;
    static constexpr uint32_t kMaxTrackedWheels  = 256;

    // Lock-free O(1) constant buffer lookup table (caches both active and rejected CBs like gBoneMtx)
    // meta bit layout: [0..2] kind, [3..9] sec_idx (0..127), [10..23] size_bytes (0..16383), [24] confirmed, [25] not_b1
    static constexpr uint32_t kCbTableSize    = 4096;
    static constexpr uint32_t kCbTableMask    = kCbTableSize - 1;
    static constexpr uint64_t kCbTombstone    = ~0ull;
    static constexpr uint32_t kCbSecIdxShift  = 3u;
    static constexpr uint32_t kCbSecIdxMask   = 0x7Fu;
    static constexpr uint32_t kCbSizeShift    = 10u;
    static constexpr uint32_t kCbSizeMask     = 0x3FFFu;
    static constexpr uint32_t kCbConfirmedBit = (1u << 24);
    static constexpr uint32_t kCbNotB1Bit     = (1u << 25);

    static inline uint32_t pack_cb_meta(uint32_t kind, uint32_t sec_idx, uint32_t size_bytes, bool confirmed, bool not_b1 = false) noexcept {
        const uint32_t clamped_sz = (size_bytes > kCbSizeMask) ? kCbSizeMask : size_bytes;
        return (kind & kCbKindMask) |
               ((sec_idx & kCbSecIdxMask) << kCbSecIdxShift) |
               (clamped_sz << kCbSizeShift) |
               (confirmed ? kCbConfirmedBit : 0u) |
               (not_b1 ? kCbNotB1Bit : 0u);
    }

    struct FastCbSlot {
        std::atomic<uint64_t> handle{0};
        std::atomic<uint32_t> meta{0};
    };

    static inline uint32_t hash_cb_handle(uint64_t x) noexcept {
        x ^= x >> 33;
        x *= 0xff51afd7ed558ccdULL;
        x ^= x >> 33;
        return static_cast<uint32_t>(x);
    }

    bool insert_cb_slot_locked(std::array<FastCbSlot, kCbTableSize>& tbl, uint32_t& slots_used,
                               uint64_t buffer_handle, uint32_t meta, bool allow_tombstone_reuse) noexcept;
    void insert_cb_table_locked(uint64_t buffer_handle, uint32_t meta) noexcept;
    void rebuild_cb_table_locked() noexcept;
    void update_cb_meta(uint64_t buffer_handle, uint32_t new_meta) noexcept;
    void advance_cell_gen() noexcept;
    bool wait_in_flight_unmaps(uint32_t timeout_ms = 50) const noexcept;

    struct BuildScratch;

    std::mutex mutex_;
    std::mutex cam_mutex_;
    std::mutex obj_mutex_;
    std::array<FastCbSlot, kCbTableSize> cb_tables_[2]{};
    std::atomic<uint32_t> cb_active_table_{0};
    std::atomic<uint32_t> cb_table_count_{0};
    uint32_t              cb_table_slots_used_ = 0;
    std::atomic<uint32_t> cb_gen_{1};

    std::array<std::atomic<uint64_t>, kMaxKnownB1> known_b1_{};
    std::array<uint32_t, kMaxKnownB1>              known_b1_size_{};
    std::atomic<uint32_t> known_b1_count_{0};

    std::array<SecondaryCB, kMaxSecondaryCB> sec_cbs_{};
    std::atomic<uint32_t> sec_count_{0};
    std::atomic<uint32_t> confirmed_sec_count_{0};

    struct InFlightStripe {
        std::atomic<uint32_t> count{0};
        uint8_t               pad[64 - sizeof(std::atomic<uint32_t>)]{};
    };
    static_assert(sizeof(InFlightStripe) == 64, "InFlightStripe must occupy a full 64-byte cache line");

    CameraFrame cur_{};
    CameraFrame prev_{};
    std::atomic<bool> cur_valid_{false};
    std::atomic<bool> commit_pending_{false};
    InFlightStripe    in_flight_stripes_[kInFlightStripes]{};
    bool        cut_detected_ = true;
    bool        logged_first_ = false;

    // Double-buffered ping-pong tracked objects & instanced wheels (zero per-frame copy in commit_frame)
    static constexpr uint32_t kObjDedupSize = 4096;
    static constexpr uint32_t kObjDedupMask = kObjDedupSize - 1;
    static constexpr uint32_t kWhlDedupSize = 512;
    static constexpr uint32_t kWhlDedupMask = kWhlDedupSize - 1;
    struct SpatialDedupSlot {
        uint64_t key = 0;
        uint32_t gen = 0;
    };
    std::array<TrackedObject, kMaxTrackedObjects>   objs_[2]{};
    std::array<TrackedWheel, kMaxTrackedWheels>     wheels_[2]{};
    std::array<SpatialDedupSlot, kObjDedupSize>     obj_dedup_{};
    std::array<SpatialDedupSlot, kWhlDedupSize>     whl_dedup_{};
    uint32_t cur_buf_idx_ = 0;
    std::atomic<uint32_t> cur_obj_count_{0};
    std::atomic<uint32_t> cur_wheel_count_{0};
    uint32_t prev_obj_count_   = 0;
    uint32_t prev_wheel_count_ = 0;
    mutable std::atomic<uint32_t> last_moving_objects_{0};
    std::unique_ptr<BuildScratch> scratch_;

    std::atomic<uint32_t> frame_index_{0};
    std::atomic<uint32_t> cell_gen_{1};
    uint32_t jitter_phase_       = 1;
    uint32_t jitter_phase_count_ = 16;
    float jitter_px_x_ = 0.0f;
    float jitter_px_y_ = 0.0f;
    float prev_jitter_px_x_ = 0.0f;
    float prev_jitter_px_y_ = 0.0f;
    std::atomic<float> jitter_ndc_x_{0.0f};
    std::atomic<float> jitter_ndc_y_{0.0f};

    std::atomic<uint64_t> total_captures_{0};
    std::atomic<uint64_t> total_jittered_{0};
};

} // namespace gtav_up
