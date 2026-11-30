#include "camera_tracker.h"
#include <algorithm>
#include <cmath>
#include <intrin.h>
#include <smmintrin.h>
#include <sstream>

namespace gtav_up {

namespace {

inline bool detect_sse41() noexcept {
    int regs[4] = {};
    __cpuid(regs, 1);
    return (regs[2] & (1 << 19)) != 0;
}

const bool g_has_sse41 = detect_sse41();

#ifdef MAJESTIC_L1_SHADOW
inline void read_4f(float* dst_aligned16, const float* src, bool is_cached) noexcept {
    if (is_cached) {
        std::memcpy(dst_aligned16, src, 16);
    } else if (g_has_sse41 && (reinterpret_cast<uintptr_t>(src) & 15u) == 0) {
        auto* s = reinterpret_cast<const __m128i*>(src);
        auto* d = reinterpret_cast<__m128i*>(dst_aligned16);
        _mm_store_si128(d, _mm_stream_load_si128(const_cast<__m128i*>(s)));
    } else {
        std::memcpy(dst_aligned16, src, 16);
    }
}

inline void read_16f(float* dst_aligned16, const float* src, bool is_cached) noexcept {
    if (is_cached) {
        std::memcpy(dst_aligned16, src, 64);
    } else if (g_has_sse41 && (reinterpret_cast<uintptr_t>(src) & 15u) == 0) {
        auto* s = reinterpret_cast<const __m128i*>(src);
        auto* d = reinterpret_cast<__m128i*>(dst_aligned16);
        _mm_store_si128(d + 0, _mm_stream_load_si128(const_cast<__m128i*>(s + 0)));
        _mm_store_si128(d + 1, _mm_stream_load_si128(const_cast<__m128i*>(s + 1)));
        _mm_store_si128(d + 2, _mm_stream_load_si128(const_cast<__m128i*>(s + 2)));
        _mm_store_si128(d + 3, _mm_stream_load_si128(const_cast<__m128i*>(s + 3)));
    } else {
        std::memcpy(dst_aligned16, src, 64);
    }
}
#endif

inline void stream_read_4f(float* dst_aligned16, const float* src) noexcept {
    if (g_has_sse41 && (reinterpret_cast<uintptr_t>(src) & 15u) == 0) {
        auto* s = reinterpret_cast<const __m128i*>(src);
        auto* d = reinterpret_cast<__m128i*>(dst_aligned16);
        _mm_store_si128(d, _mm_stream_load_si128(const_cast<__m128i*>(s)));
    } else {
        std::memcpy(dst_aligned16, src, 16);
    }
}

inline void stream_read_16f(float* dst_aligned16, const float* src) noexcept {
    if (g_has_sse41 && (reinterpret_cast<uintptr_t>(src) & 15u) == 0) {
        auto* s = reinterpret_cast<const __m128i*>(src);
        auto* d = reinterpret_cast<__m128i*>(dst_aligned16);
        _mm_store_si128(d + 0, _mm_stream_load_si128(const_cast<__m128i*>(s + 0)));
        _mm_store_si128(d + 1, _mm_stream_load_si128(const_cast<__m128i*>(s + 1)));
        _mm_store_si128(d + 2, _mm_stream_load_si128(const_cast<__m128i*>(s + 2)));
        _mm_store_si128(d + 3, _mm_stream_load_si128(const_cast<__m128i*>(s + 3)));
    } else {
        std::memcpy(dst_aligned16, src, 64);
    }
}

inline void stream_read_block(float* dst_aligned16, const float* src, uint32_t num_bytes) noexcept {
    uint32_t chunks = num_bytes / 64;
    for (uint32_t c = 0; c < chunks; ++c) {
        stream_read_16f(dst_aligned16 + c * 16, src + c * 16);
    }
    uint32_t rem = num_bytes - chunks * 64;
    if (rem > 0) {
        std::memcpy(dst_aligned16 + chunks * 16, src + chunks * 16, rem);
    }
}

inline void mul_mat4f(const float* a, const float* b, float* out) noexcept {
    for (int r = 0; r < 4; ++r) {
        const float a0 = a[r * 4 + 0];
        const float a1 = a[r * 4 + 1];
        const float a2 = a[r * 4 + 2];
        const float a3 = a[r * 4 + 3];
        for (int c = 0; c < 4; ++c) {
            out[r * 4 + c] = a0 * b[0 + c] + a1 * b[4 + c] + a2 * b[8 + c] + a3 * b[12 + c];
        }
    }
}

inline bool is_finite_mat(const float* m, int count) noexcept {
    for (int i = 0; i < count; ++i)
        if (!std::isfinite(m[i])) return false;
    return true;
}

inline bool matches_mat4(const float* cand, const float* ref, float rel_tol) noexcept {
    for (int i = 0; i < 16; ++i) {
        float c = cand[i];
        float r = ref[i];
        if (!std::isfinite(c) || !std::isfinite(r)) return false;
        float scale = std::max(1.0f, std::fabs(r));
        if (!(std::fabs(c - r) <= rel_tol * scale))
            return false;
    }
    return true;
}

inline void compute_unit_axes_f(const float* w, float ax[3], float ay[3], float az[3]) noexcept {
    const float il0 = 1.0f / std::sqrt(std::max(1e-8f, w[0]*w[0] + w[1]*w[1] + w[2]*w[2]));
    const float il1 = 1.0f / std::sqrt(std::max(1e-8f, w[4]*w[4] + w[5]*w[5] + w[6]*w[6]));
    const float il2 = 1.0f / std::sqrt(std::max(1e-8f, w[8]*w[8] + w[9]*w[9] + w[10]*w[10]));
    ax[0] = w[0] * il0; ax[1] = w[1] * il0; ax[2] = w[2] * il0;
    ay[0] = w[4] * il1; ay[1] = w[5] * il1; ay[2] = w[6] * il1;
    az[0] = w[8] * il2; az[1] = w[9] * il2; az[2] = w[10] * il2;
}

constexpr size_t   kMaxMappedSlots = 16;
constexpr uint32_t kTlsCellSize    = 2048; // 2048 * 8 B = 16 KB (fits inside 32-48 KB L1d cache)
constexpr uint32_t kTlsCellMask    = kTlsCellSize - 1;

#ifdef MAJESTIC_L1_SHADOW
constexpr uint32_t kMaxShadowBytes = 512;

struct MappedSlot {
    uint64_t handle     = 0;
    void*    ptr        = nullptr;
    uint8_t* shadow_ptr = nullptr;
    uint32_t size_bytes = 0;
    uint32_t meta       = 0;
    uint32_t cb_gen     = 0;
    int8_t   shadow_idx = -1;
};
#else
struct MappedSlot {
    uint64_t handle = 0;
    void*    ptr    = nullptr;
    uint32_t meta   = 0;
    uint32_t cb_gen = 0;
};
#endif

// Lazily heap-allocated per active render/worker thread so PE static .tls stays < 128 B
// (down from 66-75 KB per thread across all GTA V / CEF / audio / network threads) and fits in L1d.
#pragma warning(push)
#pragma warning(disable: 4324) // structure padded due to explicit alignas(64) cache-line isolation
struct alignas(64) ThreadLocalState {
    MappedSlot mapped[kMaxMappedSlots]{};
    uint32_t   mapped_count = 0;
    uint32_t   cells_epoch  = 0;
    uint32_t   stripe_idx   = 0;
#ifdef MAJESTIC_L1_SHADOW
    uint16_t   shadow_used_mask = 0;
    alignas(64) uint8_t shadows[kMaxMappedSlots][kMaxShadowBytes]{};
#endif
    // Packed 8-byte spatial dedup entries: [63..48] = gen_lo (1..65535; 0 = empty), [47..0] = cell key
    uint64_t   cells[kTlsCellSize]{};
};
#pragma warning(pop)

std::atomic<uint32_t>                          g_next_stripe_idx{0};
thread_local uint32_t                          tls_mapped_count_fast = 0;
thread_local std::unique_ptr<ThreadLocalState> tls_state;

inline ThreadLocalState* get_tls_state() noexcept {
    ThreadLocalState* st = tls_state.get();
    if (!st) {
        try {
            tls_state = std::make_unique<ThreadLocalState>();
            st = tls_state.get();
            if (st) {
                st->stripe_idx = g_next_stripe_idx.fetch_add(1, std::memory_order_relaxed) &
                                 (CameraTracker::kInFlightStripes - 1u);
            }
        } catch (...) {
            return nullptr;
        }
    }
    return st;
}

inline ThreadLocalState* peek_tls_state() noexcept {
    return tls_state.get();
}

#ifdef MAJESTIC_L1_SHADOW
inline int8_t tls_alloc_shadow(ThreadLocalState* st) noexcept {
    uint16_t free_mask = static_cast<uint16_t>(~st->shadow_used_mask);
    for (uint32_t i = 0; i < kMaxMappedSlots; ++i) {
        if (free_mask & (1u << i)) {
            st->shadow_used_mask |= static_cast<uint16_t>(1u << i);
            return static_cast<int8_t>(i);
        }
    }
    return -1;
}

inline void tls_free_shadow(ThreadLocalState* st, int8_t idx) noexcept {
    if (st && idx >= 0 && idx < static_cast<int8_t>(kMaxMappedSlots)) {
        st->shadow_used_mask &= static_cast<uint16_t>(~(1u << idx));
    }
}

struct ShadowFlushGuard {
    ThreadLocalState* st;
    void*             dst;
    void*             src;
    uint32_t          sz;
    int8_t            shadow_idx;
    ~ShadowFlushGuard() {
        if (src && dst && sz) {
            std::memcpy(dst, src, sz);
        }
        tls_free_shadow(st, shadow_idx);
    }
};

inline bool tls_record_map(ThreadLocalState* st, const MappedSlot& slot) noexcept {
    for (uint32_t i = 0; i < st->mapped_count; ++i) {
        if (st->mapped[i].handle == slot.handle) {
            if (st->mapped[i].shadow_idx != slot.shadow_idx) {
                tls_free_shadow(st, st->mapped[i].shadow_idx);
            }
            st->mapped[i] = slot;
            return true;
        }
    }
    // Never evict an active live slot (evicting a shadowed slot drops its VRAM flush and aliases memory)
    if (st->mapped_count >= kMaxMappedSlots) {
        return false;
    }
    st->mapped[st->mapped_count++] = slot;
    tls_mapped_count_fast = st->mapped_count;
    return true;
}

inline bool tls_take_map(ThreadLocalState* st, uint64_t handle, MappedSlot& out) noexcept {
    for (uint32_t i = 0; i < st->mapped_count; ++i) {
        if (st->mapped[i].handle == handle) {
            out = st->mapped[i];
            st->mapped[i] = st->mapped[--st->mapped_count];
            tls_mapped_count_fast = st->mapped_count;
            return true;
        }
    }
    return false;
}
#else
inline bool tls_record_map(ThreadLocalState* st, uint64_t handle, void* ptr, uint32_t meta, uint32_t cb_gen) noexcept {
    for (uint32_t i = 0; i < st->mapped_count; ++i) {
        if (st->mapped[i].handle == handle) {
            st->mapped[i].ptr    = ptr;
            st->mapped[i].meta   = meta;
            st->mapped[i].cb_gen = cb_gen;
            return true;
        }
    }
    if (st->mapped_count >= kMaxMappedSlots) {
        return false;
    }
    st->mapped[st->mapped_count++] = { handle, ptr, meta, cb_gen };
    tls_mapped_count_fast = st->mapped_count;
    return true;
}

inline bool tls_take_map(ThreadLocalState* st, uint64_t handle, MappedSlot& out) noexcept {
    for (uint32_t i = 0; i < st->mapped_count; ++i) {
        if (st->mapped[i].handle == handle) {
            out = st->mapped[i];
            st->mapped[i] = st->mapped[--st->mapped_count];
            tls_mapped_count_fast = st->mapped_count;
            return true;
        }
    }
    return false;
}
#endif

inline uint64_t pack_spatial_cell(float x, float y, float z, float inv_cell) noexcept {
    int32_t cx = static_cast<int32_t>(std::floor(x * inv_cell));
    int32_t cy = static_cast<int32_t>(std::floor(y * inv_cell));
    int32_t cz = static_cast<int32_t>(std::floor(z * inv_cell));
    return (static_cast<uint64_t>(static_cast<uint16_t>(cx)) << 32) |
           (static_cast<uint64_t>(static_cast<uint16_t>(cy)) << 16) |
            static_cast<uint64_t>(static_cast<uint16_t>(cz));
}

inline uint32_t hash_cell_key(uint64_t k) noexcept {
    k ^= k >> 33;
    k *= 0xff51afd7ed558ccdULL;
    k ^= k >> 33;
    return static_cast<uint32_t>(k);
}

inline bool tls_cell_contains(ThreadLocalState* st, uint64_t key48, uint32_t gen) noexcept {
    if (!st) return false;
    const uint32_t epoch  = gen >> 16;
    const uint16_t gen_lo = static_cast<uint16_t>(gen & 0xFFFFu);
    if (st->cells_epoch != epoch) {
        std::memset(st->cells, 0, sizeof(st->cells));
        st->cells_epoch = epoch;
        return false;
    }
    const uint64_t target = (static_cast<uint64_t>(gen_lo) << 48) | (key48 & 0x0000FFFFFFFFFFFFull);
    const uint32_t idx    = hash_cell_key(key48) & kTlsCellMask;
    for (uint32_t step = 0; step < 8; ++step) {
        const uint64_t e = st->cells[(idx + step) & kTlsCellMask];
        if (static_cast<uint16_t>(e >> 48) != gen_lo) return false;
        if (e == target) return true;
    }
    return false;
}

inline void tls_cell_insert(ThreadLocalState* st, uint64_t key48, uint32_t gen) noexcept {
    if (!st) return;
    const uint32_t epoch  = gen >> 16;
    const uint16_t gen_lo = static_cast<uint16_t>(gen & 0xFFFFu);
    if (st->cells_epoch != epoch) {
        std::memset(st->cells, 0, sizeof(st->cells));
        st->cells_epoch = epoch;
    }
    const uint64_t entry = (static_cast<uint64_t>(gen_lo) << 48) | (key48 & 0x0000FFFFFFFFFFFFull);
    const uint32_t idx   = hash_cell_key(key48) & kTlsCellMask;
    for (uint32_t step = 0; step < 8; ++step) {
        uint64_t& e = st->cells[(idx + step) & kTlsCellMask];
        if (static_cast<uint16_t>(e >> 48) != gen_lo || e == entry) {
            e = entry;
            return;
        }
    }
    st->cells[idx] = entry;
}

inline uint32_t hash_grid_3i(int32_t gx, int32_t gy, int32_t gz) noexcept {
    return (static_cast<uint32_t>(gx) * 73856093u) ^
           (static_cast<uint32_t>(gy) * 19349663u) ^
           (static_cast<uint32_t>(gz) * 83492791u);
}

inline Mat4d make_translation(double tx, double ty, double tz) noexcept {
    Mat4d t{};
    t.at(0, 0) = 1.0; t.at(1, 1) = 1.0; t.at(2, 2) = 1.0; t.at(3, 3) = 1.0;
    t.at(3, 0) = tx;  t.at(3, 1) = ty;  t.at(3, 2) = tz;
    return t;
}

struct UnmapInFlightGuard {
    std::atomic<uint32_t>& counter;
    explicit UnmapInFlightGuard(std::atomic<uint32_t>& c) noexcept : counter(c) {
        counter.fetch_add(1, std::memory_order_seq_cst);
    }
    ~UnmapInFlightGuard() noexcept {
        counter.fetch_sub(1, std::memory_order_release);
    }
    UnmapInFlightGuard(const UnmapInFlightGuard&) = delete;
    UnmapInFlightGuard& operator=(const UnmapInFlightGuard&) = delete;
};

} // namespace

struct CameraTracker::BuildScratch {
    static constexpr uint32_t kGridBuckets    = 1024;
    static constexpr uint32_t kMaxClusters    = 64;
    static constexpr uint32_t kMaxRigidGroups = 256;
    static constexpr uint32_t kMaxGroupParts  = 24;

    struct RigidGroup {
        uint32_t parts[kMaxGroupParts];
        uint32_t count;
        uint32_t root_part;
        float    center[3];
        float    ax[3];
        float    ay[3];
        float    az[3];
        double   obb_ax[3];
        double   obb_ay[3];
        double   obb_az[3];
        float    min_dist_sq;
    };

    struct EntityCluster {
        uint32_t cur_idx        = 0;
        uint32_t prev_idx       = 0;
        float    min_dist_sq    = 1e9f;
        uint32_t member_count   = 0;
        float    vel[3]         = {};
        float    vel_d2         = 0.0f;
        float    speed_mps      = 0.0f;
        float    az_z           = 1.0f;
        float    sub_min_lx = 0.0f, sub_max_lx = 0.0f;
        float    sub_min_ly = 0.0f, sub_max_ly = 0.0f;
        float    sub_min_lz = 0.0f, sub_max_lz = 0.0f;
        double   obb_ax[3] = {}, obb_ay[3] = {}, obb_az[3] = {};
    };

    int16_t       head[kGridBuckets];
    int16_t       next[kMaxTrackedObjects];
    bool          cur_static[kMaxTrackedObjects];
    bool          prev_used[kMaxTrackedObjects];
    bool          part_assigned[kMaxTrackedObjects];
    bool          prev_group_used[kMaxRigidGroups];
    RigidGroup    cur_groups[kMaxRigidGroups];
    RigidGroup    prev_groups[kMaxRigidGroups];
    uint32_t      cur_order[kMaxRigidGroups];
    EntityCluster clusters[kMaxClusters];
};

CameraTracker::CameraTracker()
    : scratch_(std::make_unique<BuildScratch>()) {}
CameraTracker::~CameraTracker() = default;

bool CameraTracker::has_tls_mapped() noexcept {
    return tls_mapped_count_fast != 0;
}

bool CameraTracker::wait_in_flight_unmaps(uint32_t timeout_ms) const noexcept {
    const ULONGLONG deadline = GetTickCount64() + timeout_ms;
    for (uint32_t spin = 0; ; ++spin) {
        bool any_active = false;
        for (uint32_t s = 0; s < kInFlightStripes; ++s) {
            if (in_flight_stripes_[s].count.load(std::memory_order_acquire) != 0) {
                any_active = true;
                break;
            }
        }
        if (!any_active)
            return true;
        if (spin < 256u) {
            _mm_pause();
        } else if (spin < 1024u) {
            SwitchToThread();
        } else {
            if (GetTickCount64() >= deadline)
                return false;
            Sleep((spin & 15u) == 0u ? 1u : 0u);
        }
    }
}

void CameraTracker::advance_cell_gen() noexcept {
    uint32_t next = cell_gen_.fetch_add(1, std::memory_order_acq_rel) + 1u;
    if ((next & 0xFFFFu) == 0u) {
        next = cell_gen_.fetch_add(1, std::memory_order_acq_rel) + 1u;
    }
    if (next < 2u) {
        obj_dedup_.fill({});
        whl_dedup_.fill({});
        cell_gen_.store(1u, std::memory_order_release);
    }
}

bool CameraTracker::insert_cb_slot_locked(
    std::array<FastCbSlot, kCbTableSize>& tbl,
    uint32_t& slots_used,
    uint64_t buffer_handle,
    uint32_t meta,
    bool allow_tombstone_reuse) noexcept {

    if (buffer_handle == 0) return false;

    uint32_t idx = hash_cb_handle(buffer_handle) & kCbTableMask;
    int32_t first_tombstone = -1;

    for (uint32_t step = 0; step < 64; ++step) {
        uint32_t pos = (idx + step) & kCbTableMask;
        auto& slot = tbl[pos];
        uint64_t cur = slot.handle.load(std::memory_order_relaxed);
        if (cur == buffer_handle) {
            slot.meta.store(meta, std::memory_order_release);
            return false;
        }
        if (cur == kCbTombstone) {
            if (allow_tombstone_reuse && first_tombstone < 0)
                first_tombstone = static_cast<int32_t>(pos);
            continue;
        }
        if (cur == 0) {
            uint32_t dst = (allow_tombstone_reuse && first_tombstone >= 0) ? static_cast<uint32_t>(first_tombstone) : pos;
            tbl[dst].meta.store(meta, std::memory_order_relaxed);
            tbl[dst].handle.store(buffer_handle, std::memory_order_release);
            if (!(allow_tombstone_reuse && first_tombstone >= 0)) slots_used++;
            return true;
        }
    }

    if (allow_tombstone_reuse && first_tombstone >= 0) {
        uint32_t dst = static_cast<uint32_t>(first_tombstone);
        tbl[dst].meta.store(meta, std::memory_order_relaxed);
        tbl[dst].handle.store(buffer_handle, std::memory_order_release);
        return true;
    }
    return false;
}

void CameraTracker::rebuild_cb_table_locked() noexcept {
    // Double-buffered compaction: populate the inactive table offline and atomically swap
    // BEFORE updating cb_table_count_ so lock-free readers NEVER observe a zero-count gap
    const uint32_t cur_active = cb_active_table_.load(std::memory_order_relaxed);
    const uint32_t next_idx   = 1u - cur_active;
    auto& next_tbl = cb_tables_[next_idx];

    for (auto& slot : next_tbl) {
        slot.handle.store(0, std::memory_order_relaxed);
        slot.meta.store(kCbKindEmpty, std::memory_order_relaxed);
    }

    uint32_t next_slots_used = 0;
    uint32_t next_live_count = 0;

    const uint32_t b1_n = known_b1_count_.load(std::memory_order_relaxed);
    for (uint32_t i = 0; i < b1_n; ++i) {
        uint64_t h = known_b1_[i].load(std::memory_order_relaxed);
        if (h != 0) {
            uint32_t bsz = known_b1_size_[i];
            if (bsz < 256u || bsz > 512u) bsz = 256u;
            if (insert_cb_slot_locked(next_tbl, next_slots_used, h, pack_cb_meta(kCbKindPrimaryB1, 0u, bsz, true, false), true)) {
                next_live_count++;
            }
        }
    }

    const uint32_t sec_n = sec_count_.load(std::memory_order_relaxed);
    for (uint32_t i = 0; i < sec_n; ++i) {
        const auto& s = sec_cbs_[i];
        uint64_t h = s.handle.load(std::memory_order_relaxed);
        if (h == 0) continue;
        int32_t off = s.vp_offset.load(std::memory_order_relaxed);
        uint32_t kind = (off == kSecIgnored) ? kCbKindSecIgnored : kCbKindSecActive;
        bool conf = (off >= 0 || off == kSecWorldWvpMode);
        uint32_t ssz = s.size_bytes.load(std::memory_order_relaxed);
        if (insert_cb_slot_locked(next_tbl, next_slots_used, h, pack_cb_meta(kind, i, ssz, conf, true), true)) {
            next_live_count++;
        }
    }

    cb_table_slots_used_ = next_slots_used;
    cb_active_table_.store(next_idx, std::memory_order_release);
    cb_table_count_.store(next_live_count, std::memory_order_release);
}

void CameraTracker::insert_cb_table_locked(uint64_t buffer_handle, uint32_t meta) noexcept {
    if (buffer_handle == 0) return;

    if (cb_table_slots_used_ >= (kCbTableSize * 3) / 4) {
        rebuild_cb_table_locked();
    }

    auto& tbl = cb_tables_[cb_active_table_.load(std::memory_order_relaxed)];
    // Never overwrite tombstones in-place on the live table (eliminates torn-read/ABA window with lock-free lookup_cb_meta)
    if (insert_cb_slot_locked(tbl, cb_table_slots_used_, buffer_handle, meta, false)) {
        cb_table_count_.fetch_add(1, std::memory_order_release);
    } else if (lookup_cb_meta(buffer_handle) == kCbKindEmpty) {
        // Probe chain full of tombstones: compact offline and retry
        rebuild_cb_table_locked();
        auto& fresh_tbl = cb_tables_[cb_active_table_.load(std::memory_order_relaxed)];
        if (insert_cb_slot_locked(fresh_tbl, cb_table_slots_used_, buffer_handle, meta, false)) {
            cb_table_count_.fetch_add(1, std::memory_order_release);
        }
    }
}

void CameraTracker::update_cb_meta(uint64_t buffer_handle, uint32_t new_meta) noexcept {
    if (buffer_handle == 0) return;
    std::lock_guard<std::mutex> lock(mutex_);
    auto& tbl = cb_tables_[cb_active_table_.load(std::memory_order_relaxed)];
    uint32_t idx = hash_cb_handle(buffer_handle) & kCbTableMask;
    for (uint32_t step = 0; step < 64; ++step) {
        auto& slot = tbl[(idx + step) & kCbTableMask];
        uint64_t h = slot.handle.load(std::memory_order_relaxed);
        if (h == 0) return;
        if (h == buffer_handle) {
            slot.meta.store(new_meta, std::memory_order_release);
            return;
        }
    }
}

void CameraTracker::on_destroy_buffer(uint64_t buffer_handle) noexcept {
    if (buffer_handle == 0) return;
    if (lookup_cb_meta(buffer_handle) == kCbKindEmpty)
        return;

    std::lock_guard<std::mutex> lock(mutex_);
    auto& tbl = cb_tables_[cb_active_table_.load(std::memory_order_relaxed)];
    uint32_t idx = hash_cb_handle(buffer_handle) & kCbTableMask;
    bool removed = false;
    uint32_t locked_meta = kCbKindEmpty;
    for (uint32_t step = 0; step < 64; ++step) {
        auto& slot = tbl[(idx + step) & kCbTableMask];
        uint64_t h = slot.handle.load(std::memory_order_relaxed);
        if (h == 0) break;
        if (h == buffer_handle) {
            locked_meta = slot.meta.load(std::memory_order_relaxed);
            slot.handle.store(kCbTombstone, std::memory_order_release);
            slot.meta.store(kCbKindEmpty, std::memory_order_relaxed);
            if (cb_table_count_.load(std::memory_order_relaxed) > 0) {
                cb_table_count_.fetch_sub(1, std::memory_order_release);
            }
            removed = true;
            break;
        }
    }

    if (!removed)
        return;

    const uint32_t kind = locked_meta & kCbKindMask;
    if (kind == kCbKindPrimaryB1) {
        uint32_t n = known_b1_count_.load(std::memory_order_relaxed);
        for (uint32_t i = 0; i < n; ++i) {
            if (known_b1_[i].load(std::memory_order_relaxed) == buffer_handle) {
                known_b1_[i].store(0, std::memory_order_release);
            }
        }
    } else if (kind == kCbKindSecActive || kind == kCbKindSecIgnored) {
        uint32_t sec_idx = (locked_meta >> kCbSecIdxShift) & kCbSecIdxMask;
        if (sec_idx < sec_count_.load(std::memory_order_relaxed)) {
            auto& s = sec_cbs_[sec_idx];
            if (s.handle.load(std::memory_order_relaxed) == buffer_handle) {
                int32_t prev_off = s.vp_offset.exchange(kSecIgnored, std::memory_order_release);
                if (prev_off >= 0 || prev_off == kSecWorldWvpMode) {
                    if (confirmed_sec_count_.load(std::memory_order_relaxed) > 0) {
                        confirmed_sec_count_.fetch_sub(1, std::memory_order_relaxed);
                    }
                }
                s.handle.store(0, std::memory_order_release);
            }
        }
    }

    cb_gen_.fetch_add(1, std::memory_order_release);
}

void CameraTracker::reset() {
    commit_pending_.store(true, std::memory_order_seq_cst);
    wait_in_flight_unmaps();

    {
        std::lock_guard<std::mutex> lock(mutex_);
        std::lock_guard<std::mutex> clock(cam_mutex_);
        std::lock_guard<std::mutex> olock(obj_mutex_);
        cb_table_count_.store(0, std::memory_order_release);
        cb_table_slots_used_ = 0;
        cb_active_table_.store(0, std::memory_order_release);
        cb_gen_.fetch_add(1, std::memory_order_release);
        for (auto& tbl : cb_tables_) {
            for (auto& slot : tbl) {
                slot.handle.store(0, std::memory_order_relaxed);
                slot.meta.store(kCbKindEmpty, std::memory_order_relaxed);
            }
        }
        known_b1_count_.store(0, std::memory_order_release);
        for (auto& a : known_b1_) a.store(0, std::memory_order_relaxed);
        known_b1_size_.fill(0);
        sec_count_.store(0, std::memory_order_release);
        confirmed_sec_count_.store(0, std::memory_order_release);
        for (auto& s : sec_cbs_) {
            s.handle.store(0, std::memory_order_relaxed);
            s.vp_offset.store(kSecUnprobed, std::memory_order_relaxed);
            s.probes_left.store(0, std::memory_order_relaxed);
            s.last_probe_frame.store(0, std::memory_order_relaxed);
            s.frame_probes.store(0, std::memory_order_relaxed);
            s.size_bytes.store(0, std::memory_order_relaxed);
            s.vs_slot.store(0, std::memory_order_relaxed);
        }
        // NOTE: Do NOT zero TLS mapped slots or shadow masks here — any live Map() on any thread
        // MUST still execute ShadowFlushGuard in on_unmap_buffer; cb_gen_ bump rejects stale metadata safely.
        cur_ = {};
        prev_ = {};
        cur_valid_.store(false, std::memory_order_release);
        cur_buf_idx_ = 0;
        cur_obj_count_.store(0, std::memory_order_relaxed);
        cur_wheel_count_.store(0, std::memory_order_relaxed);
        prev_obj_count_   = 0;
        prev_wheel_count_ = 0;
        last_moving_objects_.store(0, std::memory_order_relaxed);
        cut_detected_ = true;
        logged_first_ = false;
        frame_index_.store(0, std::memory_order_relaxed);
        advance_cell_gen();
        jitter_phase_ = 1;
        jitter_px_x_ = jitter_px_y_ = 0.0f;
        prev_jitter_px_x_ = prev_jitter_px_y_ = 0.0f;
        jitter_ndc_x_.store(0.0f, std::memory_order_relaxed);
        jitter_ndc_y_.store(0.0f, std::memory_order_relaxed);
    }

    commit_pending_.store(false, std::memory_order_release);
}

void CameraTracker::mark_cut() noexcept {
    commit_pending_.store(true, std::memory_order_seq_cst);
    wait_in_flight_unmaps();
    {
        std::lock_guard<std::mutex> clock(cam_mutex_);
        std::lock_guard<std::mutex> olock(obj_mutex_);
        cur_valid_.store(false, std::memory_order_release);
        cur_.valid        = false;
        prev_.valid       = false;
        cut_detected_     = true;
        cur_obj_count_.store(0, std::memory_order_relaxed);
        cur_wheel_count_.store(0, std::memory_order_relaxed);
        prev_obj_count_   = 0;
        prev_wheel_count_ = 0;
        last_moving_objects_.store(0, std::memory_order_relaxed);
        advance_cell_gen();
    }
    commit_pending_.store(false, std::memory_order_release);
}

void CameraTracker::advance_frame(
    uint32_t render_w, uint32_t render_h,
    uint32_t display_w, uint32_t display_h,
    bool active) {

    prev_jitter_px_x_ = jitter_px_x_;
    prev_jitter_px_y_ = jitter_px_y_;

    if (!active || render_w == 0 || render_h == 0) {
        jitter_phase_ = 1;
        jitter_px_x_ = jitter_px_y_ = 0.0f;
        jitter_ndc_x_.store(0.0f, std::memory_order_relaxed);
        jitter_ndc_y_.store(0.0f, std::memory_order_relaxed);
        return;
    }

    float scale_x = (display_w > render_w && render_w > 0)
        ? static_cast<float>(display_w) / static_cast<float>(render_w)
        : 1.0f;
    float scale_y = (display_h > render_h && render_h > 0)
        ? static_cast<float>(display_h) / static_cast<float>(render_h)
        : 1.0f;
    float scale = std::max(scale_x, scale_y);
    // Minimum 16 Halton phases at native 1:1 (eliminates low-period shimmer on wet surfaces)
    uint32_t phase_count = static_cast<uint32_t>(std::round(16.0f * scale * scale));
    phase_count = std::clamp(phase_count, 16u, 64u);
    jitter_phase_count_ = phase_count;

    const uint32_t cur_frame = frame_index_.fetch_add(1, std::memory_order_relaxed);
    uint32_t idx = (cur_frame % phase_count) + 1;
    jitter_phase_ = idx;

    jitter_px_x_ = static_cast<float>(halton(idx, 2) - 0.5);
    jitter_px_y_ = static_cast<float>(halton(idx, 3) - 0.5);

    jitter_ndc_x_.store( 2.0f * jitter_px_x_ / static_cast<float>(render_w), std::memory_order_relaxed);
    jitter_ndc_y_.store(-2.0f * jitter_px_y_ / static_cast<float>(render_h), std::memory_order_relaxed);
}

void CameraTracker::record_rejected_cb(uint64_t buffer_handle, uint64_t size_bytes, bool only_not_b1) {
    if (buffer_handle == 0) return;
    std::lock_guard<std::mutex> lock(mutex_);
    const uint32_t cur_meta = lookup_cb_meta(buffer_handle);
    if ((cur_meta & kCbKindMask) != kCbKindEmpty)
        return;

    const uint32_t kind = only_not_b1 ? kCbKindNotB1Only : kCbKindSecIgnored;
    insert_cb_table_locked(buffer_handle, pack_cb_meta(kind, 0u, static_cast<uint32_t>(size_bytes), false, true));
}

void CameraTracker::track_b1_buffer(uint64_t buffer_handle, uint64_t size_bytes) {
    if (buffer_handle == 0 || size_bytes < 256 || size_bytes > 512)
        return;
    if (is_known_b1(buffer_handle))
        return;

    std::lock_guard<std::mutex> lock(mutex_);
    if (is_known_b1(buffer_handle))
        return;

    const uint32_t n = known_b1_count_.load(std::memory_order_relaxed);
    for (uint32_t i = 0; i < n; ++i) {
        if (known_b1_[i].load(std::memory_order_relaxed) == 0) {
            known_b1_size_[i] = static_cast<uint32_t>(size_bytes);
            known_b1_[i].store(buffer_handle, std::memory_order_release);
            insert_cb_table_locked(buffer_handle, pack_cb_meta(kCbKindPrimaryB1, 0u, static_cast<uint32_t>(size_bytes), true, false));
            return;
        }
    }
    if (n < kMaxKnownB1) {
        known_b1_size_[n] = static_cast<uint32_t>(size_bytes);
        known_b1_[n].store(buffer_handle, std::memory_order_relaxed);
        known_b1_count_.store(n + 1, std::memory_order_release);
        insert_cb_table_locked(buffer_handle, pack_cb_meta(kCbKindPrimaryB1, 0u, static_cast<uint32_t>(size_bytes), true, false));
    }
}

void CameraTracker::track_secondary_buffer(uint64_t buffer_handle, uint64_t size_bytes, uint32_t vs_slot) {
    // Secondary VS constant buffers carrying ViewProj (cables, wires, instanced wheels, wet decals).
    // Strictly cap size <= 4096 B to exclude gBoneMtx[255] (~16 KB) and huge instancing buffers.
    if (buffer_handle == 0 || size_bytes < 64 || size_bytes > 4096)
        return;

    const uint32_t fast_kind = lookup_cb_meta(buffer_handle) & kCbKindMask;
    if (fast_kind != kCbKindEmpty && fast_kind != kCbKindNotB1Only)
        return;

    std::lock_guard<std::mutex> lock(mutex_);
    const uint32_t locked_kind = lookup_cb_meta(buffer_handle) & kCbKindMask;
    if (locked_kind != kCbKindEmpty && locked_kind != kCbKindNotB1Only)
        return;

    uint32_t slot_idx = kMaxSecondaryCB;
    const uint32_t n = sec_count_.load(std::memory_order_relaxed);
    bool append_new = false;
    for (uint32_t i = 0; i < n; ++i) {
        if (sec_cbs_[i].handle.load(std::memory_order_relaxed) == 0) {
            slot_idx = i;
            break;
        }
    }
    if (slot_idx == kMaxSecondaryCB && n < kMaxSecondaryCB) {
        slot_idx = n;
        append_new = true;
    }

    if (slot_idx < kMaxSecondaryCB) {
        auto& s = sec_cbs_[slot_idx];
        s.size_bytes.store(static_cast<uint32_t>(size_bytes), std::memory_order_relaxed);
        s.vs_slot.store(vs_slot, std::memory_order_relaxed);
        s.vp_offset.store(kSecUnprobed, std::memory_order_relaxed);
        s.probes_left.store(240, std::memory_order_relaxed);
        s.last_probe_frame.store(0xFFFFFFFFu, std::memory_order_relaxed);
        s.frame_probes.store(0, std::memory_order_relaxed);
        s.handle.store(buffer_handle, std::memory_order_release);
        if (append_new) {
            sec_count_.store(n + 1, std::memory_order_release);
        }
        insert_cb_table_locked(buffer_handle, pack_cb_meta(kCbKindSecActive, slot_idx, static_cast<uint32_t>(size_bytes), false, true));
    } else {
        insert_cb_table_locked(buffer_handle, pack_cb_meta(kCbKindSecIgnored, 0u, static_cast<uint32_t>(size_bytes), false, true));
    }
}

#ifdef MAJESTIC_L1_SHADOW
void CameraTracker::on_map_buffer_if_tracked(
    uint64_t buffer_handle, uint64_t offset, uint64_t size,
    bool is_write_discard, void** data_inout, bool allow_shadow) {

    if (buffer_handle == 0 || offset != 0 || !data_inout || !*data_inout) return;
    const uint32_t meta = lookup_cb_meta(buffer_handle);
    const uint32_t kind = meta & kCbKindMask;
    if (kind != kCbKindPrimaryB1 && kind != kCbKindSecActive) return;

    const uint32_t sz = (meta >> kCbSizeShift) & kCbSizeMask;
    if (sz < 64u || (size != UINT64_MAX && size < sz)) return;

    ThreadLocalState* st = get_tls_state();
    if (!st) return;

    MappedSlot slot{};
    slot.handle     = buffer_handle;
    slot.ptr        = *data_inout;
    slot.size_bytes = sz;
    slot.meta       = meta;
    slot.cb_gen     = cb_gen_.load(std::memory_order_acquire);

    bool already_mapped = false;
    for (uint32_t i = 0; i < st->mapped_count; ++i) {
        if (st->mapped[i].handle == buffer_handle) {
            already_mapped = true;
            break;
        }
    }
    if (!already_mapped && st->mapped_count >= kMaxMappedSlots) {
        return;
    }

    if (allow_shadow && is_write_discard && !already_mapped &&
        (meta & kCbConfirmedBit) != 0 && sz <= kMaxShadowBytes) {
        int8_t sidx = tls_alloc_shadow(st);
        if (sidx >= 0) {
            uint8_t* shadow = st->shadows[sidx];
            std::memset(shadow, 0, sz);
            slot.shadow_ptr = shadow;
            slot.shadow_idx = sidx;
            *data_inout     = shadow;
        }
    }

    if (!tls_record_map(st, slot) && slot.shadow_idx >= 0) {
        *data_inout = slot.ptr;
        tls_free_shadow(st, slot.shadow_idx);
    }
}
#else
void CameraTracker::on_map_buffer_if_tracked(
    uint64_t buffer_handle, uint64_t offset, uint64_t size, void* mapped_ptr) {

    if (buffer_handle == 0 || offset != 0 || !mapped_ptr) return;
    const uint32_t meta = lookup_cb_meta(buffer_handle);
    const uint32_t kind = meta & kCbKindMask;
    if (kind != kCbKindPrimaryB1 && kind != kCbKindSecActive) return;

    const uint32_t sz = (meta >> kCbSizeShift) & kCbSizeMask;
    if (sz < 64u || (size != UINT64_MAX && size < sz)) return;

    ThreadLocalState* st = get_tls_state();
    if (!st) return;
    tls_record_map(st, buffer_handle, mapped_ptr, meta, cb_gen_.load(std::memory_order_acquire));
}
#endif

UnmapResult CameraTracker::on_unmap_buffer(
    uint64_t buffer_handle, bool in_scene_window, bool jitter_enabled,
    bool track_objects, float expected_aspect) {

    if (tls_mapped_count_fast == 0) return UnmapResult::None;
    ThreadLocalState* st = peek_tls_state();
    if (!st) return UnmapResult::None;

    MappedSlot slot{};
    if (!tls_take_map(st, buffer_handle, slot))
        return UnmapResult::None;

#ifdef MAJESTIC_L1_SHADOW
    ShadowFlushGuard flush_guard{ st, slot.ptr, slot.shadow_ptr, slot.size_bytes, slot.shadow_idx };
#endif

    if (!slot.ptr || !in_scene_window)
        return UnmapResult::None;

    UnmapInFlightGuard in_flight_guard(in_flight_stripes_[st->stripe_idx].count);
    if (commit_pending_.load(std::memory_order_seq_cst))
        return UnmapResult::None;
    if (slot.cb_gen != cb_gen_.load(std::memory_order_acquire))
        return UnmapResult::None;

#ifdef MAJESTIC_L1_SHADOW
    const bool is_cached = (slot.shadow_ptr != nullptr);
    auto* data = static_cast<float*>(is_cached ? static_cast<void*>(slot.shadow_ptr) : slot.ptr);
#else
    auto* data = static_cast<float*>(slot.ptr);
#endif
    const uint32_t meta = slot.meta;
    const uint32_t kind = meta & kCbKindMask;
    const uint32_t slot_sz = (meta >> kCbSizeShift) & kCbSizeMask;

    // Secondary VS constant buffer path (cables, instanced wheels, wet decals) — O(1) direct index
    if (kind != kCbKindPrimaryB1) {
        if (kind == kCbKindSecActive && slot_sz >= 64u && cur_valid_.load(std::memory_order_acquire)) {
            uint32_t sec_idx = (meta >> kCbSecIdxShift) & kCbSecIdxMask;
            if (sec_idx < sec_count_.load(std::memory_order_acquire)) {
#ifdef MAJESTIC_L1_SHADOW
                handle_secondary_unmap(buffer_handle, sec_idx, slot_sz, data, jitter_enabled, track_objects, is_cached);
#else
                handle_secondary_unmap(buffer_handle, sec_idx, slot_sz, data, jitter_enabled, track_objects);
#endif
            }
        }
        return UnmapResult::None;
    }

    if (slot_sz < 256u)
        return UnmapResult::None;

    // Primary b1 (g_rage_matrices) path
    alignas(16) float cam_row[4];
#ifdef MAJESTIC_L1_SHADOW
    read_4f(cam_row, data + 60, is_cached);
#else
    stream_read_4f(cam_row, data + 60);
#endif
    const float pos_sum = std::fabs(cam_row[0]) + std::fabs(cam_row[1]) + std::fabs(cam_row[2]);

    bool cam_ready = cur_valid_.load(std::memory_order_acquire);
    if (!cam_ready) {
        if (std::isfinite(pos_sum) && pos_sum >= 1e-3f) {
#ifdef MAJESTIC_L1_SHADOW
            ExtractStatus es = extract_camera_once(data, expected_aspect, is_cached);
#else
            ExtractStatus es = extract_camera_once(data, expected_aspect);
#endif
            if (es == ExtractStatus::Mirrored) {
                return UnmapResult::Mirrored;
            }
            cam_ready = (es == ExtractStatus::Captured) || cur_valid_.load(std::memory_order_acquire);
        }
    }

    if (cam_ready) {
        if (std::isfinite(pos_sum) && pos_sum >= 1e-3f) {
            const float cdx = std::fabs(cam_row[0] - static_cast<float>(cur_.cam_pos[0]));
            const float cdy = std::fabs(cam_row[1] - static_cast<float>(cur_.cam_pos[1]));
            const float cdz = std::fabs(cam_row[2] - static_cast<float>(cur_.cam_pos[2]));
            if (!(cdx + cdy + cdz <= 10.0f))
                return UnmapResult::None;
        }

        if (track_objects && cur_obj_count_.load(std::memory_order_relaxed) < kMaxTrackedObjects) {
#ifdef MAJESTIC_L1_SHADOW
            record_object_if_dynamic(data, is_cached);
#else
            record_object_if_dynamic(data);
#endif
        }
        const float jx = jitter_ndc_x_.load(std::memory_order_relaxed);
        const float jy = jitter_ndc_y_.load(std::memory_order_relaxed);
        if (jitter_enabled && (jx != 0.0f || jy != 0.0f)) {
#ifdef MAJESTIC_L1_SHADOW
            apply_jitter_inplace(data, jx, jy, is_cached);
#else
            apply_jitter_inplace(data, jx, jy);
#endif
        }
    }
    return UnmapResult::None;
}

static bool is_valid_world_matrix_for_wheels(const float* w) noexcept {
    if (!is_finite_mat(w, 16))
        return false;
    if (!(w[15] > 0.99f && w[15] < 1.01f))
        return false;
    if (!(std::fabs(w[12]) <= 20000.0f && std::fabs(w[13]) <= 20000.0f))
        return false;
    if (!(w[14] >= -2000.0f && w[14] <= 5000.0f))
        return false;
    for (int r = 0; r < 3; ++r) {
        float l2 = w[r * 4 + 0] * w[r * 4 + 0] +
                   w[r * 4 + 1] * w[r * 4 + 1] +
                   w[r * 4 + 2] * w[r * 4 + 2];
        if (!(l2 >= 0.0025f && l2 <= 10000.0f))
            return false;
    }
    return true;
}

__declspec(noinline) int32_t CameraTracker::probe_secondary_cb(
    uint64_t buffer_handle, uint32_t sec_idx, uint32_t slot_size_bytes,
    const float* data, bool is_cached) {

    auto& s = sec_cbs_[sec_idx];
    if (s.handle.load(std::memory_order_acquire) != buffer_handle || slot_size_bytes < 64u)
        return kSecIgnored;

    // Allow up to 8 probes per frame so shadow/reflection passes earlier in the frame cannot starve
    // the main wheel/cable draw, while decrementing probes_left only once per frame (240 frames budget).
    constexpr uint32_t kMaxProbesPerFrame = 8u;
    const uint32_t cur_f = frame_index_.load(std::memory_order_relaxed);
    if (s.last_probe_frame.exchange(cur_f, std::memory_order_acq_rel) != cur_f) {
        s.frame_probes.store(1u, std::memory_order_relaxed);
        uint32_t left = s.probes_left.load(std::memory_order_relaxed);
        while (left > 0 && !s.probes_left.compare_exchange_weak(left, left - 1u, std::memory_order_acq_rel, std::memory_order_relaxed)) {}
        if (left == 0) {
            int32_t expected = kSecUnprobed;
            if (s.handle.load(std::memory_order_acquire) == buffer_handle &&
                s.vp_offset.compare_exchange_strong(expected, kSecIgnored, std::memory_order_acq_rel)) {
                update_cb_meta(buffer_handle, pack_cb_meta(kCbKindSecIgnored, sec_idx, slot_size_bytes, false, true));
            }
            return s.vp_offset.load(std::memory_order_acquire);
        }
    } else if (s.frame_probes.fetch_add(1u, std::memory_order_relaxed) >= kMaxProbesPerFrame) {
        return s.vp_offset.load(std::memory_order_acquire);
    }

    const uint32_t sz = std::min(slot_size_bytes, 4096u);
    alignas(16) float buf[1024];
    if (is_cached) {
        std::memcpy(buf, data, sz);
    } else {
        stream_read_block(buf, data, sz);
    }

    int32_t off = kSecUnprobed;
    const uint32_t vs_slot = s.vs_slot.load(std::memory_order_relaxed);

    // 1. Scan for raw ViewProj (cables, wires, wet decals, props)
    const uint32_t max_off = sz - 64u;
    for (uint32_t bo = 0; bo <= max_off; bo += 16) {
        const float* m = buf + (bo / 4);
        if (matches_mat4(m, cur_.vp_row_f, 2e-3f)) {
            int32_t expected = kSecUnprobed;
            if (s.handle.load(std::memory_order_acquire) == buffer_handle &&
                s.vp_offset.compare_exchange_strong(expected, static_cast<int32_t>(bo), std::memory_order_acq_rel)) {
                confirmed_sec_count_.fetch_add(1, std::memory_order_relaxed);
                update_cb_meta(buffer_handle, pack_cb_meta(kCbKindSecActive, sec_idx, slot_size_bytes, true, true));
                std::ostringstream oss;
                oss << "secondary VS b" << vs_slot << " (" << slot_size_bytes
                    << " B) carries ViewProj at byte " << bo << " (row-major); jitter enabled";
                log_info(oss.str());
                off = static_cast<int32_t>(bo);
            } else {
                off = expected;
            }
            break;
        }
        if (matches_mat4(m, cur_.vp_col_f, 2e-3f)) {
            int32_t encoded = static_cast<int32_t>(bo) | kSecColMajorBit;
            int32_t expected = kSecUnprobed;
            if (s.handle.load(std::memory_order_acquire) == buffer_handle &&
                s.vp_offset.compare_exchange_strong(expected, encoded, std::memory_order_acq_rel)) {
                confirmed_sec_count_.fetch_add(1, std::memory_order_relaxed);
                update_cb_meta(buffer_handle, pack_cb_meta(kCbKindSecActive, sec_idx, slot_size_bytes, true, true));
                std::ostringstream oss;
                oss << "secondary VS b" << vs_slot << " (" << slot_size_bytes
                    << " B) carries ViewProj at byte " << bo << " (col-major); jitter enabled";
                log_info(oss.str());
                off = encoded;
            } else {
                off = expected;
            }
            break;
        }
    }

    // 2. Instanced vehicle wheels detector: World matrix at byte 0 + WorldViewProj at byte 64
    if (off == kSecUnprobed && sz >= 128u && is_valid_world_matrix_for_wheels(buf)) {
        float exp_wvp_f[16];
        mul_mat4f(buf, cur_.vp_row_f, exp_wvp_f);
        if (matches_mat4(buf + 16, exp_wvp_f, 2e-2f)) {
            int32_t expected = kSecUnprobed;
            if (s.handle.load(std::memory_order_acquire) == buffer_handle &&
                s.vp_offset.compare_exchange_strong(expected, kSecWorldWvpMode, std::memory_order_acq_rel)) {
                confirmed_sec_count_.fetch_add(1, std::memory_order_relaxed);
                update_cb_meta(buffer_handle, pack_cb_meta(kCbKindSecActive, sec_idx, slot_size_bytes, true, true));
                std::ostringstream oss;
                oss << "secondary VS b" << vs_slot << " (" << slot_size_bytes
                    << " B) carries instanced World+WVP (wheels) at byte 64; jitter enabled";
                log_info(oss.str());
                off = kSecWorldWvpMode;
            } else {
                off = expected;
            }
        }
    }

    if (off == kSecUnprobed &&
        s.probes_left.load(std::memory_order_relaxed) == 0u &&
        s.frame_probes.load(std::memory_order_relaxed) >= kMaxProbesPerFrame) {
        int32_t expected = kSecUnprobed;
        if (s.handle.load(std::memory_order_acquire) == buffer_handle &&
            s.vp_offset.compare_exchange_strong(expected, kSecIgnored, std::memory_order_acq_rel)) {
            update_cb_meta(buffer_handle, pack_cb_meta(kCbKindSecIgnored, sec_idx, slot_size_bytes, false, true));
            return kSecIgnored;
        }
        return expected;
    }
    return off;
}

#ifdef MAJESTIC_L1_SHADOW
void CameraTracker::handle_secondary_unmap(
    uint64_t buffer_handle, uint32_t sec_idx, uint32_t slot_size_bytes,
    float* data, bool jitter_enabled, bool track_objects, bool is_cached) {
#else
void CameraTracker::handle_secondary_unmap(
    uint64_t buffer_handle, uint32_t sec_idx, uint32_t slot_size_bytes,
    float* data, bool jitter_enabled, bool track_objects) {
    constexpr bool is_cached = false;
#endif
    auto& s = sec_cbs_[sec_idx];
    if (s.handle.load(std::memory_order_acquire) != buffer_handle)
        return;

    int32_t off = s.vp_offset.load(std::memory_order_acquire);
    if (off == kSecIgnored)
        return;

    if (off == kSecUnprobed) {
        off = probe_secondary_cb(buffer_handle, sec_idx, slot_size_bytes, data, is_cached);
        if (off == kSecUnprobed || off == kSecIgnored)
            return;
    }

    // Instanced vehicle wheels path (World @ 0x00, WVP @ 0x40)
    const float jx = jitter_ndc_x_.load(std::memory_order_relaxed);
    const float jy = jitter_ndc_y_.load(std::memory_order_relaxed);
    if (off == kSecWorldWvpMode) {
        if (slot_size_bytes < 128u) return;
        const bool do_jitter = jitter_enabled && (jx != 0.0f || jy != 0.0f);
        if (!do_jitter && !track_objects)
            return;

#ifdef MAJESTIC_L1_SHADOW
        alignas(16) float ww_buf[32];
        float* ww = data;
        if (!is_cached) {
            read_16f(ww_buf, data, false);
            read_16f(ww_buf + 16, data + 16, false);
            ww = ww_buf;
        }
#else
        alignas(16) float ww[32];
        stream_read_16f(ww, data);
        stream_read_16f(ww + 16, data + 16);
#endif
        if (!is_valid_world_matrix_for_wheels(ww))
            return;

        float exp_wvp_f[16];
        mul_mat4f(ww, cur_.vp_row_f, exp_wvp_f);
        if (!matches_mat4(ww + 16, exp_wvp_f, 2e-2f))
            return;

        // Record wheel hub world position for exact vehicle wheelbase/ground-height sizing
        if (track_objects && cur_wheel_count_.load(std::memory_order_relaxed) < kMaxTrackedWheels) {
            record_wheel_pos(ww[12], ww[13], ww[14]);
        }

        if (!do_jitter)
            return;

        float* wvp = ww + 16;
        wvp[0]  += jx * wvp[3];  wvp[1]  += jy * wvp[3];
        wvp[4]  += jx * wvp[7];  wvp[5]  += jy * wvp[7];
        wvp[8]  += jx * wvp[11]; wvp[9]  += jy * wvp[11];
        wvp[12] += jx * wvp[15]; wvp[13] += jy * wvp[15];
#ifdef MAJESTIC_L1_SHADOW
        if (!is_cached) {
            std::memcpy(data + 16, wvp, 64);
        }
#else
        std::memcpy(data + 16, wvp, 64);
#endif
        total_jittered_.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    if (!jitter_enabled || (jx == 0.0f && jy == 0.0f))
        return;

    const bool col_major = (off & kSecColMajorBit) != 0;
    const uint32_t byte_off = static_cast<uint32_t>(off & ~kSecColMajorBit);
    if (byte_off + 64u > slot_size_bytes)
        return;

    float* target = data + (byte_off / 4);
#ifdef MAJESTIC_L1_SHADOW
    alignas(16) float vp_buf[16];
    float* vp = target;
    if (!is_cached) {
        read_16f(vp_buf, target, false);
        vp = vp_buf;
    }
#else
    alignas(16) float vp[16];
    stream_read_16f(vp, target);
#endif

    // Safety check: only jitter when this upload actually carries the main camera's ViewProj
    if (!matches_mat4(vp, col_major ? cur_.vp_col_f : cur_.vp_row_f, 2e-2f))
        return;

    if (!col_major) {
        vp[0]  += jx * vp[3];  vp[1]  += jy * vp[3];
        vp[4]  += jx * vp[7];  vp[5]  += jy * vp[7];
        vp[8]  += jx * vp[11]; vp[9]  += jy * vp[11];
        vp[12] += jx * vp[15]; vp[13] += jy * vp[15];
    } else {
        vp[0]  += jx * vp[12]; vp[1]  += jx * vp[13]; vp[2]  += jx * vp[14]; vp[3]  += jx * vp[15];
        vp[4]  += jy * vp[12]; vp[5]  += jy * vp[13]; vp[6]  += jy * vp[14]; vp[7]  += jy * vp[15];
    }
#ifdef MAJESTIC_L1_SHADOW
    if (!is_cached) {
        std::memcpy(target, vp, 64);
    }
#else
    std::memcpy(target, vp, 64);
#endif
    total_jittered_.fetch_add(1, std::memory_order_relaxed);
}

#ifdef MAJESTIC_L1_SHADOW
CameraTracker::ExtractStatus CameraTracker::extract_camera_once(const float* data, float expected_aspect, bool is_cached) {
    alignas(16) float local[48];
    read_16f(local + 0,  data + 16, is_cached);
    read_16f(local + 16, data + 32, is_cached);
    read_16f(local + 32, data + 48, is_cached);
#else
CameraTracker::ExtractStatus CameraTracker::extract_camera_once(const float* data, float expected_aspect) {
    alignas(16) float local[48];
    stream_read_16f(local + 0,  data + 16);
    stream_read_16f(local + 16, data + 32);
    stream_read_16f(local + 32, data + 48);
#endif

    if (!is_finite_mat(local, 48))
        return ExtractStatus::Rejected;

    const float* f_wv       = local + 0;
    const float* f_wvp      = local + 16;
    const float* f_view_inv = local + 32;

    Mat4d wv  = Mat4d::from_float(f_wv);
    Mat4d wvp = Mat4d::from_float(f_wvp);
    Mat4d inv_wv{};
    if (!invert_mat4(wv, inv_wv))
        return ExtractStatus::Rejected;

    Mat4d proj = mul_mat4(inv_wv, wvp);

    double p00 = proj.at(0, 0);
    double p11 = proj.at(1, 1);
    double p22 = proj.at(2, 2);
    double p23 = proj.at(2, 3);
    double p32 = proj.at(3, 2);
    double p33 = proj.at(3, 3);

    if (!std::isfinite(p00) || !std::isfinite(p11) || !std::isfinite(p22) ||
        !std::isfinite(p23) || !std::isfinite(p32) || !std::isfinite(p33))
        return ExtractStatus::Rejected;
    if (!(p00 >= 0.1 && p00 <= 50.0 && p11 >= 0.1 && p11 <= 50.0))
        return ExtractStatus::Rejected;
    if (!(std::fabs(std::fabs(p23) - 1.0) <= 0.05))
        return ExtractStatus::Rejected;
    if (!(std::fabs(p33) <= 0.02))
        return ExtractStatus::Rejected;
    if (!(std::fabs(p32) >= 1e-4))
        return ExtractStatus::Rejected;

    // Detect mirrored planar reflection camera (rain puddles / water reflection G-buffer)
    Mat4d view_inv = Mat4d::from_float(f_view_inv);
    double det = det3x3(view_inv);
    if (!std::isfinite(det))
        return ExtractStatus::Rejected;
    if (det < -0.1)
        return ExtractStatus::Mirrored;
    if (!(det >= 0.5))
        return ExtractStatus::Rejected;

    // Reject square rain-collision / cubemap / shadow passes (whose P11/P00 is ~1.0).
    // Accept stretched GTA V aspect overrides (e.g. 5:4 = 1.25 or 4:3 = 1.333 on a 16:9 display,
    // as well as 16:10, 16:9, 21:9, 32:9) while still rejecting square auxiliary cameras.
    if (expected_aspect > 1.15f) {
        double cam_aspect = p11 / p00;
        if (!(cam_aspect >= 1.12 && cam_aspect <= 4.50))
            return ExtractStatus::Rejected;
    }

    Mat4d view{};
    if (!invert_mat4(view_inv, view))
        return ExtractStatus::Rejected;

    Mat4d vp = mul_mat4(view, proj);
    Mat4d inv_vp{};
    if (!invert_mat4(vp, inv_vp))
        return ExtractStatus::Rejected;

    std::lock_guard<std::mutex> clock(cam_mutex_);
    if (cur_valid_.load(std::memory_order_relaxed))
        return ExtractStatus::Captured;

    cur_.view          = view;
    cur_.proj          = proj;
    cur_.view_proj     = vp;
    cur_.inv_view_proj = inv_vp;
    vp.to_float(cur_.vp_row_f);
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            cur_.vp_col_f[c * 4 + r] = cur_.vp_row_f[r * 4 + c];

    cur_.cam_pos[0]    = static_cast<double>(f_view_inv[12]);
    cur_.cam_pos[1]    = static_cast<double>(f_view_inv[13]);
    cur_.cam_pos[2]    = static_cast<double>(f_view_inv[14]);

    const double denom_near = p23 - p22;
    const double near_d = (std::fabs(denom_near) > 1e-6) ? std::fabs(p32 / denom_near) : 0.15;
    const double far_d  = (std::fabs(p22) > 1e-6) ? std::fabs(p32 / p22) : 10000.0;
    cur_.near_plane = static_cast<float>(std::clamp(std::isfinite(near_d) ? near_d : 0.15, 0.01, 10.0));
    cur_.far_plane  = static_cast<float>(std::clamp(std::isfinite(far_d) ? far_d : 10000.0, 100.0, 50000.0));
    cur_.fov_y_rad  = static_cast<float>(2.0 * std::atan(1.0 / std::fabs(p11)));

    // Publish valid flag ONLY after all camera matrices & cam_pos are fully written (release/acquire)
    cur_.valid = true;
    cur_valid_.store(true, std::memory_order_release);

    total_captures_.fetch_add(1, std::memory_order_relaxed);

    if (!logged_first_) {
        logged_first_ = true;
        std::ostringstream oss;
        oss << "camera captured: P00=" << p00 << " P11=" << p11
            << " P22=" << p22 << " P23=" << p23 << " P32=" << p32
            << " near=" << cur_.near_plane << " far=" << cur_.far_plane
            << " fovY=" << (cur_.fov_y_rad * 57.29578f) << " deg";
        log_info(oss.str());
    }
    return ExtractStatus::Captured;
}

void CameraTracker::record_wheel_pos(float px, float py, float pz) {
    if (!std::isfinite(px) || !std::isfinite(py) || !std::isfinite(pz))
        return;
    const float fx = px - static_cast<float>(cur_.cam_pos[0]);
    const float fy = py - static_cast<float>(cur_.cam_pos[1]);
    const float fz = pz - static_cast<float>(cur_.cam_pos[2]);
    const float dist_sq = fx * fx + fy * fy + fz * fz;
    if (dist_sq < 0.25f || dist_sq > 4225.0f) // <= 65 m
        return;

    const uint32_t cur_gen  = cell_gen_.load(std::memory_order_acquire);
    const uint64_t whl_key  = pack_spatial_cell(px, py, pz, 1.0f / 0.15f);

    std::lock_guard<std::mutex> olock(obj_mutex_);
    if (cur_gen != cell_gen_.load(std::memory_order_acquire))
        return;
    auto& cur_whls = wheels_[cur_buf_idx_];
    uint32_t cnt = cur_wheel_count_.load(std::memory_order_relaxed);
    if (cnt >= kMaxTrackedWheels)
        return;

    // O(1) generation-stamped spatial hash dedup (eliminates O(N) linear scan under obj_mutex_)
    const uint32_t widx = hash_cell_key(whl_key) & kWhlDedupMask;
    int32_t free_slot = -1;
    for (uint32_t step = 0; step < 8; ++step) {
        uint32_t pos = (widx + step) & kWhlDedupMask;
        auto& e = whl_dedup_[pos];
        if (e.gen != cur_gen) {
            if (free_slot < 0) free_slot = static_cast<int32_t>(pos);
            break;
        }
        if (e.key == whl_key)
            return;
    }
    const uint32_t dst_slot = (free_slot >= 0) ? static_cast<uint32_t>(free_slot) : widx;
    whl_dedup_[dst_slot] = { whl_key, cur_gen };

    cur_whls[cnt].pos[0] = px;
    cur_whls[cnt].pos[1] = py;
    cur_whls[cnt].pos[2] = pz;
    cur_wheel_count_.store(cnt + 1, std::memory_order_release);
}

#ifdef MAJESTIC_L1_SHADOW
void CameraTracker::record_object_if_dynamic(const float* data, bool is_cached) {
    alignas(16) float w_pos[4];
    read_4f(w_pos, data + 12, is_cached);
#else
void CameraTracker::record_object_if_dynamic(const float* data) {
    // Fast pre-filter: read only the 16-byte translation row (w[12..15]) first
    alignas(16) float w_pos[4];
    stream_read_4f(w_pos, data + 12);
#endif

    const float px = w_pos[0], py = w_pos[1], pz = w_pos[2];
    if (!std::isfinite(px) || !std::isfinite(py) || !std::isfinite(pz) || !std::isfinite(w_pos[3]))
        return;
    if (!(w_pos[3] > 0.99f && w_pos[3] < 1.01f))
        return;
    if (std::fabs(px) + std::fabs(py) + std::fabs(pz) < 0.25f)
        return;

    const float fx = px - static_cast<float>(cur_.cam_pos[0]);
    const float fy = py - static_cast<float>(cur_.cam_pos[1]);
    const float fz = pz - static_cast<float>(cur_.cam_pos[2]);
    const float dist_sq_f = fx * fx + fy * fy + fz * fz;
    if (!(dist_sq_f >= 0.35f && dist_sq_f <= 3600.0f))
        return;

    // Tight 0.06 m per-thread spatial cell filter: collapses multi-material draws of the EXACT same
    // bone/chassis (0.000 m apart) without letting nearby vehicle sub-meshes/driver bones (15-30 cm apart)
    // steal each other's slot across worker threads and cause fake vertical (cyan) MV jumps
    constexpr float kDedupCell    = 0.06f;
    constexpr float kInvDedupCell = 1.0f / kDedupCell;

    ThreadLocalState* st    = peek_tls_state();
    const uint32_t cur_gen  = cell_gen_.load(std::memory_order_acquire);
    const uint64_t cell_key = pack_spatial_cell(px, py, pz, kInvDedupCell);
    if (tls_cell_contains(st, cell_key, cur_gen))
        return;

#ifdef MAJESTIC_L1_SHADOW
    alignas(16) float w_local[16];
    const float* w = data;
    if (!is_cached) {
        read_4f(w_local + 0, data + 0, false);
        read_4f(w_local + 4, data + 4, false);
        read_4f(w_local + 8, data + 8, false);
        w_local[12] = w_pos[0]; w_local[13] = w_pos[1]; w_local[14] = w_pos[2]; w_local[15] = w_pos[3];
        w = w_local;
    }
#else
    alignas(16) float w[16];
    stream_read_4f(w + 0, data + 0);
    stream_read_4f(w + 4, data + 4);
    stream_read_4f(w + 8, data + 8);
    w[12] = w_pos[0]; w[13] = w_pos[1]; w[14] = w_pos[2]; w[15] = w_pos[3];
#endif

    if (!is_finite_mat(w, 12))
        return;

    const float l0 = w[0]*w[0] + w[1]*w[1] + w[2]*w[2];
    const float l1 = w[4]*w[4] + w[5]*w[5] + w[6]*w[6];
    const float l2 = w[8]*w[8] + w[9]*w[9] + w[10]*w[10];
    if (!(l0 >= 0.75f && l0 <= 1.35f && l1 >= 0.75f && l1 <= 1.35f && l2 >= 0.75f && l2 <= 1.35f))
        return;

    // Upright orientation check without sqrt: allows motorcycle cornering lean up to ~42 deg
    // (cos^2 >= 0.55) while rejecting strongly tilted/upside-down bones and spinning wheels
    if (!(w[10] > 0.0f && (w[10] * w[10]) >= 0.55f * l2))
        return;

    // Pitch check without sqrt: rejects raked motorcycle front forks (~25-32 deg) and angled props
    // while passing vehicles climbing steep San Andreas hills (<= 20 deg: sin^2(20) = 0.117)
    if (!((w[6] * w[6]) <= 0.12f * l1))
        return;

    {
        std::lock_guard<std::mutex> olock(obj_mutex_);
        if (cur_gen != cell_gen_.load(std::memory_order_acquire))
            return;
        auto& cur_objs = objs_[cur_buf_idx_];
        uint32_t cnt = cur_obj_count_.load(std::memory_order_relaxed);
        if (cnt >= kMaxTrackedObjects)
            return;

        // O(1) generation-stamped global spatial hash dedup (~15 ns vs O(N) 80KB scan under obj_mutex_)
        const uint32_t oidx = hash_cell_key(cell_key) & kObjDedupMask;
        int32_t free_slot = -1;
        for (uint32_t step = 0; step < 8; ++step) {
            uint32_t pos = (oidx + step) & kObjDedupMask;
            auto& e = obj_dedup_[pos];
            if (e.gen != cur_gen) {
                if (free_slot < 0) free_slot = static_cast<int32_t>(pos);
                break;
            }
            if (e.key == cell_key) {
                tls_cell_insert(st, cell_key, cur_gen);
                return;
            }
        }
        const uint32_t dst_slot = (free_slot >= 0) ? static_cast<uint32_t>(free_slot) : oidx;
        obj_dedup_[dst_slot] = { cell_key, cur_gen };

        TrackedObject& obj = cur_objs[cnt];
        std::memcpy(obj.world_f, w, sizeof(obj.world_f));
        obj.pos[0]      = px;
        obj.pos[1]      = py;
        obj.pos[2]      = pz;
        obj.dist_sq_cam = dist_sq_f;
        cur_obj_count_.store(cnt + 1, std::memory_order_release);
    }

    tls_cell_insert(st, cell_key, cur_gen);
}

static void build_horizon_axes(
    const double ax[3], const double ay[3],
    double obb_ax[3], double obb_ay[3], double obb_az[3]) noexcept {

    // Clamp forward pitch to +-12.7 deg (gentle hills) so OBB bottom plane never plunges into asphalt
    const double ayz    = std::clamp(ay[2], -0.22, 0.22);
    const double ay_len = std::sqrt(std::max(1e-12, ay[0]*ay[0] + ay[1]*ay[1] + ayz*ayz));
    obb_ay[0] = ay[0] / ay_len;
    obb_ay[1] = ay[1] / ay_len;
    obb_ay[2] = ayz   / ay_len;

    // Strictly horizontal right axis (obb_ax.z == 0): prevents leaning motorcycles from slicing into road
    double hx = obb_ay[1];
    double hy = -obb_ay[0];
    const double h_len = std::sqrt(std::max(1e-12, hx*hx + hy*hy));
    hx /= h_len;
    hy /= h_len;
    if (hx * ax[0] + hy * ax[1] < 0.0) {
        hx = -hx;
        hy = -hy;
    }
    obb_ax[0] = hx;
    obb_ax[1] = hy;
    obb_ax[2] = 0.0;

    // Road-normal up axis (always obb_az.z >= +0.975)
    double zx = obb_ax[1] * obb_ay[2] - obb_ax[2] * obb_ay[1];
    double zy = obb_ax[2] * obb_ay[0] - obb_ax[0] * obb_ay[2];
    double zz = obb_ax[0] * obb_ay[1] - obb_ax[1] * obb_ay[0];
    if (zz < 0.0) {
        zx = -zx; zy = -zy; zz = -zz;
    }
    const double z_len = std::sqrt(std::max(1e-12, zx*zx + zy*zy + zz*zz));
    obb_az[0] = zx / z_len;
    obb_az[1] = zy / z_len;
    obb_az[2] = zz / z_len;
}

uint32_t CameraTracker::build_moving_objects(
    MovingObjectGPU out[kMaxMovingObjectsGPU],
    float out_union_uv[4],
    float frame_time_ms) const {

    out_union_uv[0] = 1.0f; out_union_uv[1] = 1.0f;
    out_union_uv[2] = 0.0f; out_union_uv[3] = 0.0f;

    const uint32_t cur_cnt = cur_obj_count_.load(std::memory_order_acquire);
    if (!cur_valid_.load(std::memory_order_acquire) || !prev_.valid || cur_cnt == 0 || prev_obj_count_ == 0 || cut_detected_ || !scratch_) {
        last_moving_objects_.store(0, std::memory_order_relaxed);
        return 0;
    }

    using RigidGroup    = BuildScratch::RigidGroup;
    using EntityCluster = BuildScratch::EntityCluster;

    const auto& cur_objs  = objs_[cur_buf_idx_];
    const auto& prev_objs = objs_[1u - cur_buf_idx_];

    // Framerate-independent displacement thresholds (consistent across 30..240 FPS, handles 450+ km/h
    // hypercars even across a 2x frame-time spike or GTA V double physics tick without white-flash dropout)
    const float dt_sec      = std::clamp(frame_time_ms * 0.001f, 0.003f, 0.100f);
    const float inv_dt      = 1.0f / dt_sec;
    const float static_dist = std::clamp(0.30f * dt_sec, 0.005f, 0.025f);
    const float static_d2   = static_dist * static_dist;
    const float min_move    = std::clamp(0.55f * dt_sec, 0.008f, 0.040f);
    const float min_move_d2 = min_move * min_move;
    const float max_move    = std::clamp(260.0f * dt_sec, 3.0f, 9.5f);
    const float max_move_d2 = max_move * max_move;

    // Build O(N) spatial hash grid over prev_objs (cell size 9.6 m > 9.5 m max motion/frame)
    constexpr uint32_t kGridBuckets = BuildScratch::kGridBuckets;
    constexpr uint32_t kGridMask    = kGridBuckets - 1;
    constexpr float    kCellSize    = 9.6f;
    constexpr float    kInvCell     = 1.0f / kCellSize;

    int16_t* head = scratch_->head;
    int16_t* next = scratch_->next;
    std::memset(head, -1, sizeof(scratch_->head));

    for (uint32_t j = 0; j < prev_obj_count_; ++j) {
        const auto& po = prev_objs[j];
        int32_t gx = static_cast<int32_t>(std::floor(po.pos[0] * kInvCell));
        int32_t gy = static_cast<int32_t>(std::floor(po.pos[1] * kInvCell));
        int32_t gz = static_cast<int32_t>(std::floor(po.pos[2] * kInvCell));
        uint32_t b = hash_grid_3i(gx, gy, gz) & kGridMask;
        next[j] = head[b];
        head[b] = static_cast<int16_t>(j);
    }

    bool* cur_static = scratch_->cur_static;
    bool* prev_used  = scratch_->prev_used;
    std::memset(cur_static, 0, cur_cnt * sizeof(bool));
    std::memset(prev_used,  0, prev_obj_count_ * sizeof(bool));

    // Pass 1 (O(N)): eliminate static objects (buildings, streetlamps, parked cars, standing peds)
    const float border_eps = static_dist + 0.005f;
    for (uint32_t i = 0; i < cur_cnt; ++i) {
        const auto& co = cur_objs[i];
        const float cx = co.pos[0];
        const float cy = co.pos[1];
        const float cz = co.pos[2];

        const float fx = std::floor(cx * kInvCell);
        const float fy = std::floor(cy * kInvCell);
        const float fz = std::floor(cz * kInvCell);
        const int32_t gx = static_cast<int32_t>(fx);
        const int32_t gy = static_cast<int32_t>(fy);
        const int32_t gz = static_cast<int32_t>(fz);

        const float rx = cx - fx * kCellSize;
        const float ry = cy - fy * kCellSize;
        const float rz = cz - fz * kCellSize;
        const int32_t x0 = (rx < border_eps) ? (gx - 1) : gx;
        const int32_t x1 = (rx > kCellSize - border_eps) ? (gx + 1) : gx;
        const int32_t y0 = (ry < border_eps) ? (gy - 1) : gy;
        const int32_t y1 = (ry > kCellSize - border_eps) ? (gy + 1) : gy;
        const int32_t z0 = (rz < border_eps) ? (gz - 1) : gz;
        const int32_t z1 = (rz > kCellSize - border_eps) ? (gz + 1) : gz;

        bool found = false;
        for (int32_t bx = x0; bx <= x1 && !found; ++bx) {
            for (int32_t by = y0; by <= y1 && !found; ++by) {
                for (int32_t bz = z0; bz <= z1 && !found; ++bz) {
                    uint32_t b = hash_grid_3i(bx, by, bz) & kGridMask;
                    for (int16_t j = head[b]; j >= 0; j = next[j]) {
                        if (prev_used[j]) continue;
                        const auto& po = prev_objs[j];
                        float dx = cx - po.pos[0];
                        float dy = cy - po.pos[1];
                        float dz = cz - po.pos[2];
                        if (dx * dx + dy * dy + dz * dz < static_d2) {
                            cur_static[i] = true;
                            prev_used[j]  = true;
                            found = true;
                            break;
                        }
                    }
                }
            }
        }
    }

    // Pass 1.5: Pre-cluster non-static objects in cur and prev into rigid multi-part entities BEFORE
    // cross-frame matching. Prevents high-speed (300-450+ km/h) or frame-hitch sub-mesh cross-matches
    // where cur_chassis greedily matches prev_hood/prev_bumper simply because it is closer in world space.
    auto build_rigid_groups = [&](const std::array<TrackedObject, kMaxTrackedObjects>& objs,
                                  uint32_t obj_cnt,
                                  const bool* skip,
                                  const float* bbox_min,
                                  const float* bbox_max,
                                  RigidGroup* out_groups,
                                  uint32_t& out_count) {
        out_count = 0;
        bool* assigned = scratch_->part_assigned;
        std::memset(assigned, 0, obj_cnt * sizeof(bool));

        for (uint32_t i = 0; i < obj_cnt && out_count < BuildScratch::kMaxRigidGroups; ++i) {
            if (skip[i] || assigned[i]) continue;
            const auto& seed = objs[i];
            if (bbox_min && bbox_max) {
                if (seed.pos[0] < bbox_min[0] || seed.pos[0] > bbox_max[0] ||
                    seed.pos[1] < bbox_min[1] || seed.pos[1] > bbox_max[1] ||
                    seed.pos[2] < bbox_min[2] || seed.pos[2] > bbox_max[2]) {
                    continue;
                }
            }
            assigned[i] = true;

            float s_ax[3], s_ay[3], s_az[3];
            compute_unit_axes_f(seed.world_f, s_ax, s_ay, s_az);
            const double ds_ax[3] = { s_ax[0], s_ax[1], s_ax[2] };
            const double ds_ay[3] = { s_ay[0], s_ay[1], s_ay[2] };
            double h_ax[3], h_ay[3], h_az[3];
            build_horizon_axes(ds_ax, ds_ay, h_ax, h_ay, h_az);

            RigidGroup& g = out_groups[out_count++];
            g.count       = 0;
            g.parts[g.count++] = i;
            g.min_dist_sq = seed.dist_sq_cam;

            float best_az = s_az[2];
            uint32_t root_local = 0;
            float root_ax[3] = { s_ax[0], s_ax[1], s_ax[2] };
            float root_ay[3] = { s_ay[0], s_ay[1], s_ay[2] };
            float root_az[3] = { s_az[0], s_az[1], s_az[2] };

            for (uint32_t j = i + 1; j < obj_cnt && g.count < BuildScratch::kMaxGroupParts; ++j) {
                if (skip[j] || assigned[j]) continue;
                const auto& cand = objs[j];
                const float rx = cand.pos[0] - seed.pos[0];
                const float ry = cand.pos[1] - seed.pos[1];
                const float rz = cand.pos[2] - seed.pos[2];
                if (std::fabs(rx) > 4.6f || std::fabs(ry) > 4.6f || std::fabs(rz) > 2.2f)
                    continue;

                float c_ax[3], c_ay[3], c_az[3];
                compute_unit_axes_f(cand.world_f, c_ax, c_ay, c_az);
                const float dx_dot = s_ax[0]*c_ax[0] + s_ax[1]*c_ax[1] + s_ax[2]*c_ax[2];
                const float dy_dot = s_ay[0]*c_ay[0] + s_ay[1]*c_ay[1] + s_ay[2]*c_ay[2];
                const float dz_dot = s_az[0]*c_az[0] + s_az[1]*c_az[1] + s_az[2]*c_az[2];
                if (dx_dot < 0.95f || dy_dot < 0.95f || dz_dot < 0.95f)
                    continue;

                const double lx = rx * h_ax[0] + ry * h_ax[1] + rz * h_ax[2];
                const double ly = rx * h_ay[0] + ry * h_ay[1] + rz * h_ay[2];
                const double lz = rx * h_az[0] + ry * h_az[1] + rz * h_az[2];
                if (std::fabs(lx) < 1.65 && std::fabs(ly) < 4.20 && std::fabs(lz) < 1.85) {
                    assigned[j] = true;
                    const uint32_t slot = g.count++;
                    g.parts[slot] = j;
                    if (cand.dist_sq_cam < g.min_dist_sq) g.min_dist_sq = cand.dist_sq_cam;
                    if (c_az[2] > best_az + 0.015f) {
                        best_az    = c_az[2];
                        root_local = slot;
                        for (int a = 0; a < 3; ++a) {
                            root_ax[a] = c_ax[a];
                            root_ay[a] = c_ay[a];
                            root_az[a] = c_az[a];
                        }
                    }
                }
            }

            g.root_part = g.parts[root_local];
            const auto& ro = objs[g.root_part];
            g.center[0] = ro.pos[0];
            g.center[1] = ro.pos[1];
            g.center[2] = ro.pos[2];
            for (int a = 0; a < 3; ++a) {
                g.ax[a] = root_ax[a];
                g.ay[a] = root_ay[a];
                g.az[a] = root_az[a];
            }
            const double dr_ax[3] = { root_ax[0], root_ax[1], root_ax[2] };
            const double dr_ay[3] = { root_ay[0], root_ay[1], root_ay[2] };
            build_horizon_axes(dr_ax, dr_ay, g.obb_ax, g.obb_ay, g.obb_az);
        }
    };

    uint32_t cur_group_count  = 0;
    uint32_t prev_group_count = 0;
    build_rigid_groups(cur_objs, cur_cnt, cur_static, nullptr, nullptr, scratch_->cur_groups, cur_group_count);
    cur_group_count = std::min(cur_group_count, BuildScratch::kMaxRigidGroups);
    if (cur_group_count == 0) {
        last_moving_objects_.store(0, std::memory_order_relaxed);
        return 0;
    }

    // Bounding box of active cur groups expanded by max_move + vehicle radius so far-away culled
    // prev objects cannot exhaust kMaxRigidGroups
    float bbox_min[3] = {  1e9f,  1e9f,  1e9f };
    float bbox_max[3] = { -1e9f, -1e9f, -1e9f };
    const float bbox_pad = max_move + 5.0f;
    for (uint32_t gi = 0; gi < cur_group_count; ++gi) {
        const auto& g = scratch_->cur_groups[gi];
        for (int a = 0; a < 3; ++a) {
            bbox_min[a] = std::min(bbox_min[a], g.center[a] - bbox_pad);
            bbox_max[a] = std::max(bbox_max[a], g.center[a] + bbox_pad);
        }
    }
    build_rigid_groups(prev_objs, prev_obj_count_, prev_used, bbox_min, bbox_max, scratch_->prev_groups, prev_group_count);
    prev_group_count = std::min(prev_group_count, BuildScratch::kMaxRigidGroups);
    if (prev_group_count == 0) {
        last_moving_objects_.store(0, std::memory_order_relaxed);
        return 0;
    }

    // Sort cur_groups closest-to-camera first so the player vehicle & foreground traffic claim matches first
    uint32_t* cur_order = scratch_->cur_order;
    for (uint32_t i = 0; i < cur_group_count; ++i) cur_order[i] = i;
    std::sort(cur_order, cur_order + cur_group_count, [&](uint32_t a, uint32_t b) {
        return scratch_->cur_groups[a].min_dist_sq < scratch_->cur_groups[b].min_dist_sq;
    });

    // Camera displacement vector (used ONLY as a gentle tie-breaker for the player's own nearby vehicle)
    const float cam_dv[3] = {
        static_cast<float>(cur_.cam_pos[0] - prev_.cam_pos[0]),
        static_cast<float>(cur_.cam_pos[1] - prev_.cam_pos[1]),
        static_cast<float>(cur_.cam_pos[2] - prev_.cam_pos[2])
    };
    const float cam_dv_d2 = cam_dv[0]*cam_dv[0] + cam_dv[1]*cam_dv[1] + cam_dv[2]*cam_dv[2];

    // Pass 2: Match rigid entities via pairwise multi-part velocity consensus + road-slope height guard
    constexpr uint32_t kMaxClusters = BuildScratch::kMaxClusters;
    EntityCluster* clusters = scratch_->clusters;
    uint32_t cluster_count = 0;

    bool* prev_group_used = scratch_->prev_group_used;
    std::memset(prev_group_used, 0, sizeof(scratch_->prev_group_used));

    const float coarse_max_d  = max_move + 4.5f;
    const float coarse_max_d2 = coarse_max_d * coarse_max_d;

    for (uint32_t oi = 0; oi < cur_group_count && cluster_count < kMaxClusters; ++oi) {
        const RigidGroup& cg = scratch_->cur_groups[cur_order[oi]];
        const bool is_near_cam = (cg.min_dist_sq < 64.0f) && (cam_dv_d2 > min_move_d2);

        int      best_pg      = -1;
        uint32_t best_c_idx   = 0;
        uint32_t best_p_idx   = 0;
        uint32_t best_inliers = 0;
        float    best_err     = 1e30f;
        float    best_vel[3]  = {};
        float    best_d2      = 0.0f;

        for (uint32_t pj = 0; pj < prev_group_count; ++pj) {
            if (prev_group_used[pj]) continue;
            const RigidGroup& pg = scratch_->prev_groups[pj];

            const float cdx = cg.center[0] - pg.center[0];
            const float cdy = cg.center[1] - pg.center[1];
            const float cdz = cg.center[2] - pg.center[2];
            if (cdx*cdx + cdy*cdy + cdz*cdz > coarse_max_d2)
                continue;

            const float dot_x = cg.ax[0]*pg.ax[0] + cg.ax[1]*pg.ax[1] + cg.ax[2]*pg.ax[2];
            const float dot_y = cg.ay[0]*pg.ay[0] + cg.ay[1]*pg.ay[1] + cg.ay[2]*pg.ay[2];
            const float dot_z = cg.az[0]*pg.az[0] + cg.az[1]*pg.az[1] + cg.az[2]*pg.az[2];
            if (dot_x < 0.94f || dot_y < 0.94f || dot_z < 0.94f)
                continue;

            // Pick up to 4 anchor sub-meshes per group (always starting with root_part) to bound
            // hypothesis pairs to <= 16 instead of 24x24, with immediate early-out on full rigid consensus.
            auto select_anchors = [](const RigidGroup& grp, uint32_t out_local[4]) -> uint32_t {
                uint32_t root_loc = 0;
                for (uint32_t k = 0; k < grp.count; ++k) {
                    if (grp.parts[k] == grp.root_part) { root_loc = k; break; }
                }
                uint32_t n = 0;
                out_local[n++] = root_loc;
                if (grp.count <= 4u) {
                    for (uint32_t k = 0; k < grp.count; ++k) {
                        if (k != root_loc) out_local[n++] = k;
                    }
                } else {
                    const uint32_t step = grp.count / 3u;
                    for (uint32_t s = 1; s <= 3u && n < 4u; ++s) {
                        uint32_t loc = (root_loc + s * step) % grp.count;
                        bool dup = false;
                        for (uint32_t q = 0; q < n; ++q) {
                            if (out_local[q] == loc) { dup = true; break; }
                        }
                        if (!dup) out_local[n++] = loc;
                    }
                }
                return n;
            };

            uint32_t c_anchors[4], p_anchors[4];
            const uint32_t c_anc_cnt = select_anchors(cg, c_anchors);
            const uint32_t p_anc_cnt = select_anchors(pg, p_anchors);
            const uint32_t max_possible_inliers = std::min(cg.count, pg.count);
            bool exact_consensus_found = false;

            for (uint32_t ai = 0; ai < c_anc_cnt && !exact_consensus_found; ++ai) {
                const uint32_t a     = c_anchors[ai];
                const uint32_t c_idx = cg.parts[a];
                const auto& co = cur_objs[c_idx];
                for (uint32_t bi = 0; bi < p_anc_cnt && !exact_consensus_found; ++bi) {
                    const uint32_t b     = p_anchors[bi];
                    const uint32_t p_idx = pg.parts[b];
                    const auto& po = prev_objs[p_idx];

                    const float vx = co.pos[0] - po.pos[0];
                    const float vy = co.pos[1] - po.pos[1];
                    const float vz = co.pos[2] - po.pos[2];
                    const float d2 = vx*vx + vy*vy + vz*vz;
                    if (d2 >= max_move_d2 || d2 <= min_move_d2)
                        continue;

                    // Project candidate displacement into vehicle's horizon-aligned local frame
                    const float v_lat = static_cast<float>(vx * cg.obb_ax[0] + vy * cg.obb_ax[1] + vz * cg.obb_ax[2]);
                    const float v_fwd = static_cast<float>(vx * cg.obb_ay[0] + vy * cg.obb_ay[1] + vz * cg.obb_ay[2]);
                    const float v_up  = static_cast<float>(vx * cg.obb_az[0] + vy * cg.obb_az[1] + vz * cg.obb_az[2]);

                    // Physical road-slope & vertical jump guard (eliminates chassis->hood/roof cross-matches
                    // even on 1-part vehicles while preserving steep San Andreas hills & jumps)
                    const float abs_up = std::fabs(v_up);
                    const float max_up = 0.08f + 0.16f * std::fabs(v_fwd) + 0.12f * std::fabs(v_lat);
                    if (abs_up > max_up)
                        continue;

                    // Count rigid-body consensus inliers across all other sub-meshes in cg & pg
                    uint32_t inliers = 1;
                    float residual_sum = 0.0f;
                    if (cg.count > 1u && pg.count > 1u) {
                        for (uint32_t m = 0; m < cg.count; ++m) {
                            if (m == a) continue;
                            const auto& cm = cur_objs[cg.parts[m]];
                            const float epx = cm.pos[0] - vx;
                            const float epy = cm.pos[1] - vy;
                            const float epz = cm.pos[2] - vz;
                            float best_r2 = 0.0064f; // 8 cm rigid twin tolerance
                            for (uint32_t n = 0; n < pg.count; ++n) {
                                const auto& pn = prev_objs[pg.parts[n]];
                                const float rx = pn.pos[0] - epx;
                                const float ry = pn.pos[1] - epy;
                                const float rz = pn.pos[2] - epz;
                                const float r2 = rx*rx + ry*ry + rz*rz;
                                if (r2 < best_r2) best_r2 = r2;
                            }
                            if (best_r2 < 0.0064f) {
                                inliers++;
                                residual_sum += best_r2;
                            }
                        }
                    }

                    // Lower score is better among equal inlier counts
                    float err = residual_sum * 25.0f + 10.0f * (v_up * v_up) + 0.15f * (v_lat * v_lat);
                    if (is_near_cam) {
                        const float dcx = vx - cam_dv[0];
                        const float dcy = vy - cam_dv[1];
                        const float dcz = vz - cam_dv[2];
                        err += 0.30f * (dcx*dcx + dcy*dcy + dcz*dcz);
                    } else {
                        err += 0.05f * d2;
                    }
                    if (c_idx == cg.root_part && p_idx == pg.root_part) {
                        err -= 0.005f;
                    }

                    if (inliers > best_inliers || (inliers == best_inliers && err < best_err)) {
                        best_inliers = inliers;
                        best_err     = err;
                        best_pg      = static_cast<int>(pj);
                        best_c_idx   = c_idx;
                        best_p_idx   = p_idx;
                        best_vel[0]  = vx;
                        best_vel[1]  = vy;
                        best_vel[2]  = vz;
                        best_d2      = d2;
                    }

                    if (inliers == max_possible_inliers &&
                        (max_possible_inliers == 1u || residual_sum < 0.0004f * static_cast<float>(inliers))) {
                        exact_consensus_found = true;
                    }
                }
            }
        }

        if (best_pg < 0)
            continue;

        prev_group_used[best_pg] = true;

        EntityCluster& cl = clusters[cluster_count++];
        cl = EntityCluster{};
        cl.cur_idx      = best_c_idx;
        cl.prev_idx     = best_p_idx;
        cl.min_dist_sq  = cg.min_dist_sq;
        cl.member_count = cg.count;
        cl.vel[0]       = best_vel[0];
        cl.vel[1]       = best_vel[1];
        cl.vel[2]       = best_vel[2];
        cl.vel_d2       = best_d2;
        cl.speed_mps    = std::sqrt(best_d2) * inv_dt;
        cl.az_z         = cg.az[2];
        for (int a = 0; a < 3; ++a) {
            cl.obb_ax[a] = cg.obb_ax[a];
            cl.obb_ay[a] = cg.obb_ay[a];
            cl.obb_az[a] = cg.obb_az[a];
        }

        const auto& ro = cur_objs[best_c_idx];
        for (uint32_t m = 0; m < cg.count; ++m) {
            const auto& mo = cur_objs[cg.parts[m]];
            const double rx = static_cast<double>(mo.pos[0] - ro.pos[0]);
            const double ry = static_cast<double>(mo.pos[1] - ro.pos[1]);
            const double rz = static_cast<double>(mo.pos[2] - ro.pos[2]);
            const float lx = static_cast<float>(rx * cl.obb_ax[0] + ry * cl.obb_ax[1] + rz * cl.obb_ax[2]);
            const float ly = static_cast<float>(rx * cl.obb_ay[0] + ry * cl.obb_ay[1] + rz * cl.obb_ay[2]);
            const float lz = static_cast<float>(rx * cl.obb_az[0] + ry * cl.obb_az[1] + rz * cl.obb_az[2]);
            cl.sub_min_lx = std::min(cl.sub_min_lx, lx);
            cl.sub_max_lx = std::max(cl.sub_max_lx, lx);
            cl.sub_min_ly = std::min(cl.sub_min_ly, ly);
            cl.sub_max_ly = std::max(cl.sub_max_ly, ly);
            cl.sub_min_lz = std::min(cl.sub_min_lz, lz);
            cl.sub_max_lz = std::max(cl.sub_max_lz, lz);
        }
    }

    if (cluster_count == 0) {
        last_moving_objects_.store(0, std::memory_order_relaxed);
        return 0;
    }

    const uint32_t cur_whl_cnt = cur_wheel_count_.load(std::memory_order_acquire);
    const auto& cur_whls  = wheels_[cur_buf_idx_];
    const auto& prev_whls = wheels_[1u - cur_buf_idx_];

    const Mat4d t_cam = make_translation(cur_.cam_pos[0], cur_.cam_pos[1], cur_.cam_pos[2]);
    uint32_t out_count = 0;

    for (uint32_t k = 0; k < cluster_count && out_count < kMaxMovingObjectsGPU; ++k) {
        const EntityCluster& cl = clusters[k];
        const auto&  co = cur_objs[cl.cur_idx];
        const auto&  po = prev_objs[cl.prev_idx];

        Mat4d co_world = Mat4d::from_float(co.world_f);
        Mat4d inv_cur_world{};
        if (!invert_mat4(co_world, inv_cur_world))
            continue;

        // Match ONLY genuinely moving b4 instanced wheels whose frame displacement agrees with this
        // entity's velocity (prevents parked cars' wheels from misclassifying nearby walking players)
        uint32_t whl_count = 0;
        float min_wlx =  1e9f, max_wlx = -1e9f;
        float min_wly =  1e9f, max_wly = -1e9f;
        float min_wlz =  1e9f;
        const float whl_vel_tol_d2 = std::max(0.0324f, 0.25f * cl.vel_d2); // >= 0.18 m tolerance

        for (uint32_t wi = 0; wi < cur_whl_cnt; ++wi) {
            const auto& wcur = cur_whls[wi];
            const float dx = wcur.pos[0] - co.pos[0];
            const float dy = wcur.pos[1] - co.pos[1];
            const float dz = wcur.pos[2] - co.pos[2];
            if (dx * dx + dy * dy + dz * dz > 20.25f) // 4.5 m
                continue;

            const float wlx = static_cast<float>(dx * cl.obb_ax[0] + dy * cl.obb_ax[1] + dz * cl.obb_ax[2]);
            const float wly = static_cast<float>(dx * cl.obb_ay[0] + dy * cl.obb_ay[1] + dz * cl.obb_ay[2]);
            const float wlz = static_cast<float>(dx * cl.obb_az[0] + dy * cl.obb_az[1] + dz * cl.obb_az[2]);
            if (std::fabs(wlx) > 1.55f || std::fabs(wly) > 3.80f || wlz < -1.25f || wlz > 0.65f)
                continue;

            // Verify this wheel moved with this vehicle (not stationary on a nearby parked car)
            bool wheel_is_static = false;
            bool wheel_matches_vel = (prev_wheel_count_ == 0);
            const float exp_px = wcur.pos[0] - cl.vel[0];
            const float exp_py = wcur.pos[1] - cl.vel[1];
            const float exp_pz = wcur.pos[2] - cl.vel[2];
            for (uint32_t pj = 0; pj < prev_wheel_count_; ++pj) {
                const auto& wprev = prev_whls[pj];
                const float sx = wcur.pos[0] - wprev.pos[0];
                const float sy = wcur.pos[1] - wprev.pos[1];
                const float sz = wcur.pos[2] - wprev.pos[2];
                if (sx * sx + sy * sy + sz * sz < static_d2) {
                    wheel_is_static = true;
                    break;
                }
                const float vx = exp_px - wprev.pos[0];
                const float vy = exp_py - wprev.pos[1];
                const float vz = exp_pz - wprev.pos[2];
                if (vx * vx + vy * vy + vz * vz <= whl_vel_tol_d2) {
                    wheel_matches_vel = true;
                }
            }
            if (wheel_is_static || !wheel_matches_vel)
                continue;

            whl_count++;
            min_wlx = std::min(min_wlx, wlx);
            max_wlx = std::max(max_wlx, wlx);
            min_wly = std::min(min_wly, wly);
            max_wly = std::max(max_wly, wly);
            min_wlz = std::min(min_wlz, wlz);
        }

        // Classify entity: Vehicle (car/truck/bike) vs On-Foot Player/Ped
        // GTA V human sprint peaks at ~6.7-7.2 m/s and can lean >15 deg when accelerating/turning.
        // Require matched moving wheels, >9.2 m/s (~33 km/h), >1.25 m sub-mesh span, or fast bike lean
        // so running/turning/armed players NEVER misclassify as a vehicle and clip their legs at the waist!
        const float sub_horiz_span = std::max(cl.sub_max_lx - cl.sub_min_lx, cl.sub_max_ly - cl.sub_min_ly);
        const bool is_vehicle = (whl_count > 0) || (cl.speed_mps > 9.2f) ||
                                (sub_horiz_span > 1.25f) ||
                                (cl.speed_mps > 5.5f && cl.az_z < 0.94f);

        float lx_min, lx_max, ly_min, ly_max, lz_min, lz_max;
        if (is_vehicle) {
            const bool narrow_wheel_track = (whl_count >= 2) &&
                                            ((max_wlx - min_wlx) < 0.55f) &&
                                            ((max_wly - min_wly) > 0.65f);
            const bool is_bike = narrow_wheel_track || (whl_count == 0 && cl.az_z < 0.94f);

            if (is_bike) {
                lx_min = -0.65f;
                lx_max =  0.65f;
                const float bike_y0 = (whl_count > 0) ? (min_wly - 0.55f) : (cl.sub_min_ly - 0.75f);
                const float bike_y1 = (whl_count > 0) ? (max_wly + 0.55f) : (cl.sub_max_ly + 0.75f);
                ly_min = std::clamp(std::min(-1.45f, bike_y0), -2.20f, -1.45f);
                ly_max = std::clamp(std::max( 1.45f, bike_y1),  1.45f,  2.20f);
                // Strictly above asphalt (~18-30 cm clearance) while covering full bike fairing + rider helmet
                lz_min = (whl_count > 0) ? (min_wlz - 0.14f) : -0.24f;
                lz_max = (whl_count > 0) ? std::max(min_wlz + 1.68f, 1.50f) : 1.58f;
            } else {
                // Car / SUV / Van / Truck: auto-center and expand from matched wheels + chassis sub-meshes
                // so front/rear bumpers of long vehicles never clip out of the OBB
                const float x0 = (whl_count > 0) ? std::min(cl.sub_min_lx, min_wlx) - 0.30f : (cl.sub_min_lx - 0.30f);
                const float x1 = (whl_count > 0) ? std::max(cl.sub_max_lx, max_wlx) + 0.30f : (cl.sub_max_lx + 0.30f);
                lx_min = std::clamp(std::min(-1.12f, x0), -1.70f, -1.12f);
                lx_max = std::clamp(std::max( 1.12f, x1),  1.12f,  1.70f);

                const float y0 = (whl_count > 0) ? std::min(cl.sub_min_ly - 0.85f, min_wly - 1.25f) : (cl.sub_min_ly - 1.00f);
                const float y1 = (whl_count > 0) ? std::max(cl.sub_max_ly + 0.85f, max_wly + 1.25f) : (cl.sub_max_ly + 1.00f);
                ly_min = std::clamp(std::min(-2.65f, y0), -4.80f, -2.65f);
                ly_max = std::clamp(std::max( 2.65f, y1),  2.65f,  4.80f);

                // Consistent lower-bumper coverage (~16-25 cm above asphalt) whether wheels are matched
                // or briefly occluded so lower bumpers never flicker when wheel count toggles
                lz_min = (whl_count > 0) ? (min_wlz - 0.18f) : -0.32f;
                lz_max = (whl_count > 0) ? std::max(min_wlz + 1.72f, 1.55f) : 1.60f;
            }
        } else {
            // Moving Player / Ped: in GTA V, ped root b1 gWorld origin sits at the pelvis (~0.98 m above ground).
            // Cover full body from head/hat (+0.88 m) down to ankles (-0.82 m, ~16 cm above ground for stair clearance).
            lx_min = -0.48f;
            lx_max =  0.48f;
            ly_min = -0.48f;
            ly_max =  0.48f;
            lz_min = -0.82f;
            lz_max =  0.88f;
        }

        const float cx_off = 0.5f * (lx_min + lx_max);
        const float cy_off = 0.5f * (ly_min + ly_max);
        const float cz_off = 0.5f * (lz_min + lz_max);
        const float ext_x  = 0.5f * (lx_max - lx_min);
        const float ext_y  = 0.5f * (ly_max - ly_min);
        const float ext_z  = 0.5f * (lz_max - lz_min);
        const float rad_sq = ext_x * ext_x + ext_y * ext_y + ext_z * ext_z;

        const double cx = static_cast<double>(co.pos[0]) +
                          cl.obb_ax[0] * cx_off + cl.obb_ay[0] * cy_off + cl.obb_az[0] * cz_off;
        const double cy = static_cast<double>(co.pos[1]) +
                          cl.obb_ax[1] * cx_off + cl.obb_ay[1] * cy_off + cl.obb_az[1] * cz_off;
        const double cz = static_cast<double>(co.pos[2]) +
                          cl.obb_ax[2] * cx_off + cl.obb_ay[2] * cy_off + cl.obb_az[2] * cz_off;

        // Project all 8 OBB corners BEFORE claiming an output GPU slot so behind-camera and
        // off-screen entities are culled cleanly without poisoning g_ObjectsUvBounds to [0,0,1,1].
        constexpr float kPad = 0.015f;
        float min_u =  1e9f, min_v =  1e9f;
        float max_u = -1e9f, max_v = -1e9f;
        uint32_t in_front = 0;
        const Mat4d& vp = cur_.view_proj;

        for (int sx = -1; sx <= 1; sx += 2) {
            for (int sy = -1; sy <= 1; sy += 2) {
                for (int sz = -1; sz <= 1; sz += 2) {
                    double wx = cx + cl.obb_ax[0] * (sx * ext_x) + cl.obb_ay[0] * (sy * ext_y) + cl.obb_az[0] * (sz * ext_z);
                    double wy = cy + cl.obb_ax[1] * (sx * ext_x) + cl.obb_ay[1] * (sy * ext_y) + cl.obb_az[1] * (sz * ext_z);
                    double wz = cz + cl.obb_ax[2] * (sx * ext_x) + cl.obb_ay[2] * (sy * ext_y) + cl.obb_az[2] * (sz * ext_z);

                    double clip_x = wx * vp.at(0, 0) + wy * vp.at(1, 0) + wz * vp.at(2, 0) + vp.at(3, 0);
                    double clip_y = wx * vp.at(0, 1) + wy * vp.at(1, 1) + wz * vp.at(2, 1) + vp.at(3, 1);
                    double clip_w = wx * vp.at(0, 3) + wy * vp.at(1, 3) + wz * vp.at(2, 3) + vp.at(3, 3);
                    if (clip_w > 0.05) {
                        in_front++;
                        float u = static_cast<float>((clip_x / clip_w) * 0.5 + 0.5);
                        float v = static_cast<float>(0.5 - (clip_y / clip_w) * 0.5);
                        if (std::isfinite(u) && std::isfinite(v)) {
                            if (u < min_u) min_u = u;
                            if (v < min_v) min_v = v;
                            if (u > max_u) max_u = u;
                            if (v > max_v) max_v = v;
                        }
                    }
                }
            }
        }

        if (in_front == 0u) {
            // Completely behind camera
            continue;
        }

        float uv_b[4];
        if (in_front == 8u) {
            if (!(min_u <= 1.0f + kPad && max_u >= -kPad && min_v <= 1.0f + kPad && max_v >= -kPad)) {
                // Completely outside screen frustum
                continue;
            }
            uv_b[0] = std::clamp(min_u - kPad, 0.0f, 1.0f);
            uv_b[1] = std::clamp(min_v - kPad, 0.0f, 1.0f);
            uv_b[2] = std::clamp(max_u + kPad, 0.0f, 1.0f);
            uv_b[3] = std::clamp(max_v + kPad, 0.0f, 1.0f);
        } else {
            // Genuinely straddling the near plane (some corners in front, some behind)
            uv_b[0] = 0.0f; uv_b[1] = 0.0f;
            uv_b[2] = 1.0f; uv_b[3] = 1.0f;
        }

        Mat4d po_world     = Mat4d::from_float(po.world_f);
        Mat4d rel_to_local = mul_mat4(t_cam, inv_cur_world);
        Mat4d rel_to_prevw = mul_mat4(rel_to_local, po_world);
        Mat4d rel_to_prevc = mul_mat4(rel_to_prevw, prev_.view_proj);

        MovingObjectGPU& g = out[out_count++];
        rel_to_prevc.to_float(g.cur_rel_to_prev_clip);

        g.center_rel_radius_sq[0] = static_cast<float>(cx - cur_.cam_pos[0]);
        g.center_rel_radius_sq[1] = static_cast<float>(cy - cur_.cam_pos[1]);
        g.center_rel_radius_sq[2] = static_cast<float>(cz - cur_.cam_pos[2]);
        g.center_rel_radius_sq[3] = rad_sq;

        g.axis_x_ext_x[0] = static_cast<float>(cl.obb_ax[0]);
        g.axis_x_ext_x[1] = static_cast<float>(cl.obb_ax[1]);
        g.axis_x_ext_x[2] = static_cast<float>(cl.obb_ax[2]);
        g.axis_x_ext_x[3] = ext_x;

        g.axis_y_ext_y[0] = static_cast<float>(cl.obb_ay[0]);
        g.axis_y_ext_y[1] = static_cast<float>(cl.obb_ay[1]);
        g.axis_y_ext_y[2] = static_cast<float>(cl.obb_ay[2]);
        g.axis_y_ext_y[3] = ext_y;

        g.axis_z_ext_z[0] = static_cast<float>(cl.obb_az[0]);
        g.axis_z_ext_z[1] = static_cast<float>(cl.obb_az[1]);
        g.axis_z_ext_z[2] = static_cast<float>(cl.obb_az[2]);
        g.axis_z_ext_z[3] = ext_z;

        g.screen_uv_bounds[0] = uv_b[0];
        g.screen_uv_bounds[1] = uv_b[1];
        g.screen_uv_bounds[2] = uv_b[2];
        g.screen_uv_bounds[3] = uv_b[3];

        if (uv_b[0] < out_union_uv[0]) out_union_uv[0] = uv_b[0];
        if (uv_b[1] < out_union_uv[1]) out_union_uv[1] = uv_b[1];
        if (uv_b[2] > out_union_uv[2]) out_union_uv[2] = uv_b[2];
        if (uv_b[3] > out_union_uv[3]) out_union_uv[3] = uv_b[3];
    }

    last_moving_objects_.store(out_count, std::memory_order_relaxed);
    return out_count;
}

#ifdef MAJESTIC_L1_SHADOW
void CameraTracker::apply_jitter_inplace(float* data, float jx, float jy, bool is_cached) {
    alignas(16) float wvp_buf[16];
    float* wvp = data + 32;
    if (!is_cached) {
        read_16f(wvp_buf, data + 32, false);
        wvp = wvp_buf;
    }
#else
void CameraTracker::apply_jitter_inplace(float* data, float jx, float jy) {
    alignas(16) float wvp[16];
    stream_read_16f(wvp, data + 32);
#endif

    const float persp_w = std::fabs(wvp[3]) + std::fabs(wvp[7]) + std::fabs(wvp[11]);
    if (!(persp_w >= 1e-4f))
        return;

    wvp[0]  += jx * wvp[3];  wvp[1]  += jy * wvp[3];
    wvp[4]  += jx * wvp[7];  wvp[5]  += jy * wvp[7];
    wvp[8]  += jx * wvp[11]; wvp[9]  += jy * wvp[11];
    wvp[12] += jx * wvp[15]; wvp[13] += jy * wvp[15];

#ifdef MAJESTIC_L1_SHADOW
    if (!is_cached) {
        std::memcpy(data + 32, wvp, 64);
    }
#else
    std::memcpy(data + 32, wvp, 64);
#endif
    total_jittered_.fetch_add(1, std::memory_order_relaxed);
}

void CameraTracker::commit_frame(float frame_time_ms) {
    commit_pending_.store(true, std::memory_order_seq_cst);
    if (!wait_in_flight_unmaps(50)) {
        // Rare preempted worker timeout: never mutate cur_ or flip cur_buf_idx_ while a worker
        // holds an in-flight stripe; invalidate cur_valid_ and force clean cut on next frame.
        cur_valid_.store(false, std::memory_order_release);
        cut_detected_ = true;
        commit_pending_.store(false, std::memory_order_release);
        return;
    }
    {
        std::lock_guard<std::mutex> clock(cam_mutex_);
        std::lock_guard<std::mutex> olock(obj_mutex_);
        const bool had_cur = cur_valid_.exchange(false, std::memory_order_acq_rel);
        if (had_cur) {
            if (prev_.valid) {
                double dx = cur_.cam_pos[0] - prev_.cam_pos[0];
                double dy = cur_.cam_pos[1] - prev_.cam_pos[1];
                double dz = cur_.cam_pos[2] - prev_.cam_pos[2];
                double dist2 = dx * dx + dy * dy + dz * dz;
                const double dt_sec = std::clamp(static_cast<double>(frame_time_ms) * 0.001, 0.003, 0.250);
                const double max_cam_step = std::clamp(std::max(15.0, 160.0 * dt_sec), 15.0, 40.0);
                cut_detected_ = !(dist2 <= max_cam_step * max_cam_step);
            } else {
                cut_detected_ = true;
            }
            prev_ = cur_;
            prev_.valid = true;
            prev_obj_count_   = cur_obj_count_.load(std::memory_order_relaxed);
            prev_wheel_count_ = cur_wheel_count_.load(std::memory_order_relaxed);
            cur_buf_idx_ ^= 1u;
        } else {
            cut_detected_ = true;
            prev_obj_count_   = 0;
            prev_wheel_count_ = 0;
        }
        cur_.valid = false;
        cur_obj_count_.store(0, std::memory_order_relaxed);
        cur_wheel_count_.store(0, std::memory_order_relaxed);
        advance_cell_gen();
    }
    commit_pending_.store(false, std::memory_order_release);
}

} // namespace gtav_up
