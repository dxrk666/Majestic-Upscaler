#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include "backend_taa.h"
#include "camera_tracker.h"
#include "config.h"
#include "gtav_hashes.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <string>

// ReShade log hook stub for standalone pure-CPU unit test executable (no ReShade host required)
extern "C" __declspec(dllexport) void ReShadeLogMessage(void*, int, const char*) {
}

using namespace gtav_up;

namespace {

int g_failures = 0;

#define CHECK(expr)                                                                                 \
    do {                                                                                            \
        if (!(expr)) {                                                                              \
            std::fprintf(stderr, "  [FAIL] %s:%d: %s\n", __FILE__, __LINE__, #expr);                \
            ++g_failures;                                                                           \
            return false;                                                                           \
        }                                                                                           \
    } while (false)

void make_b1_matrix(float out[64], double cam_x, double cam_y, double cam_z,
                    double obj_x, double obj_y, double obj_z,
                    double aspect = 1920.0 / 1200.0, bool mirrored = false) {
    Mat4d w{};
    w.at(0, 0) = 1.0; w.at(1, 1) = 1.0; w.at(2, 2) = 1.0; w.at(3, 3) = 1.0;
    w.at(3, 0) = obj_x; w.at(3, 1) = obj_y; w.at(3, 2) = obj_z;

    Mat4d vinv{};
    vinv.at(0, 0) = mirrored ? -1.0 : 1.0;
    vinv.at(1, 1) = 1.0;
    vinv.at(2, 2) = 1.0;
    vinv.at(3, 3) = 1.0;
    vinv.at(3, 0) = cam_x; vinv.at(3, 1) = cam_y; vinv.at(3, 2) = cam_z;

    Mat4d view{};
    const bool ok = invert_mat4(vinv, view);
    if (!ok) std::abort();

    Mat4d proj{};
    proj.at(1, 1) = 2.14451;
    proj.at(0, 0) = proj.at(1, 1) / aspect;
    proj.at(2, 2) = 1.15633e-5; // Reversed-Z far/near
    proj.at(2, 3) = -1.0;
    proj.at(3, 2) = 0.100001;   // Reversed-Z near plane ~0.10 m

    Mat4d wv  = mul_mat4(w, view);
    Mat4d wvp = mul_mat4(wv, proj);

    w.to_float(out + 0);
    wv.to_float(out + 16);
    wvp.to_float(out + 32);
    vinv.to_float(out + 48);
}

// 1. Matrix inversion, multiplication, determinant, Halton sequence, and CRC32 hash tables
bool test_math_and_crc32() {
    Mat4d a{};
    a.at(0, 0) =  2.0; a.at(0, 1) =  0.5; a.at(0, 2) = -0.25; a.at(0, 3) = 0.0;
    a.at(1, 0) = -0.5; a.at(1, 1) =  3.0; a.at(1, 2) =  1.25; a.at(1, 3) = 0.0;
    a.at(2, 0) =  0.1; a.at(2, 1) = -0.4; a.at(2, 2) =  1.5;  a.at(2, 3) = 0.0;
    a.at(3, 0) = 1234.5; a.at(3, 1) = -2456.25; a.at(3, 2) = 89.75; a.at(3, 3) = 1.0;

    Mat4d inv{};
    CHECK(invert_mat4(a, inv));
    Mat4d id = mul_mat4(a, inv);
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            const double exp_v = (r == c) ? 1.0 : 0.0;
            CHECK(std::fabs(id.at(r, c) - exp_v) < 1e-11);
        }
    }

    // Singular matrix must be rejected
    Mat4d singular{};
    singular.at(0, 0) = 1.0;
    singular.at(1, 1) = 1.0;
    CHECK(!invert_mat4(singular, inv));

    // NaN matrix must be rejected
    Mat4d nan_m = a;
    nan_m.at(2, 2) = std::numeric_limits<double>::quiet_NaN();
    CHECK(!invert_mat4(nan_m, inv));

    // det3x3 right-handed vs mirrored reflection
    Mat4d rh{};
    rh.at(0, 0) = 1.0; rh.at(1, 1) = 1.0; rh.at(2, 2) = 1.0; rh.at(3, 3) = 1.0;
    CHECK(std::fabs(det3x3(rh) - 1.0) < 1e-12);
    rh.at(0, 0) = -1.0;
    CHECK(std::fabs(det3x3(rh) + 1.0) < 1e-12);

    // Halton sequence exact low-discrepancy checks
    CHECK(std::fabs(halton(1, 2) - 0.5) < 1e-12);
    CHECK(std::fabs(halton(2, 2) - 0.25) < 1e-12);
    CHECK(std::fabs(halton(3, 2) - 0.75) < 1e-12);
    CHECK(std::fabs(halton(1, 3) - (1.0 / 3.0)) < 1e-12);
    CHECK(std::fabs(halton(2, 3) - (2.0 / 3.0)) < 1e-12);

    // IEEE 802.3 CRC32 standard test vector ("123456789" -> 0xCBF43926)
    const uint8_t vec[] = { '1', '2', '3', '4', '5', '6', '7', '8', '9' };
    CHECK(compute_crc32(vec, sizeof(vec)) == 0xCBF43926u);

    // Built-in GTA V Post-FX & Composite shader hash tables (High+ and PostFX=Normal / ShaderQuality=Normal)
    CHECK(is_postfx_trigger_shader(kPostFxTriggerPsHashes[0]));
    CHECK(is_postfx_trigger_shader(0x847418F4u));
    CHECK(!is_postfx_trigger_shader(0x00000000u));
    CHECK(is_composite_shader(kCompositePsHashes[0]));
    CHECK(is_composite_shader(0xFE590FEFu));
    CHECK(is_composite_shader(0x4F571028u));
    CHECK(is_composite_shader(kCompositePsHashes.back()));
    CHECK(!is_composite_shader(0xDEADBEEFu));

    std::printf("  [PASS] test_math_and_crc32\n");
    return true;
}

// 2. CB hash table compaction, tombstoning, survival, and secondary b4 wheel probing
bool test_cb_table_and_secondary_b4() {
    auto ct = std::make_unique<CameraTracker>();
    constexpr uint64_t kB1 = 0x10000001ull;
    constexpr uint64_t kB4 = 0x10000044ull;

    ct->track_b1_buffer(kB1, 256);
    CHECK(ct->is_known_b1(kB1));
    CHECK((ct->lookup_cb_meta(kB1) & CameraTracker::kCbKindMask) == CameraTracker::kCbKindPrimaryB1);

    // Saturate rejected CB cache past compaction threshold (3200 entries)
    for (uint64_t h = 0x20000000ull; h < 0x20000C80ull; ++h) {
        ct->record_rejected_cb(h, 64, false);
    }
    CHECK(ct->is_known_b1(kB1));

    // Destroy an unrelated CB and confirm live b1 still resolves cleanly
    ct->on_destroy_buffer(0x20000010ull);
    CHECK(ct->is_known_b1(kB1));
    CHECK(!CameraTracker::has_tls_mapped());

    // Capture a valid camera frame first so secondary b4 World+WVP probing can verify against ViewProj
    ct->advance_frame(1920, 1200, 1920, 1200, true);
    alignas(16) float b1_buf[64]{};
    alignas(16) float b1_src[64]{};
    make_b1_matrix(b1_src, 0.0, 0.0, 30.0, 0.0, 0.0, 18.0);
    void* mp = b1_buf;
    ct->on_map_buffer_if_tracked(kB1, 0, sizeof(b1_buf), mp);
    CHECK(CameraTracker::has_tls_mapped());
    std::memcpy(mp, b1_src, sizeof(b1_src));
    CHECK(ct->on_unmap_buffer(kB1, true, true, true, 1920.0f / 1200.0f) == UnmapResult::None);
    CHECK(!CameraTracker::has_tls_mapped());
    CHECK(ct->current_valid());

    // Register a 128-byte secondary CB on slot b4 containing [World @ 0x00, WorldViewProj @ 0x40] (instanced wheels)
    ct->track_secondary_buffer(kB4, 128, 4);
    CHECK((ct->lookup_cb_meta(kB4) & CameraTracker::kCbKindMask) == CameraTracker::kCbKindSecActive);

    Mat4d wheel_w{};
    wheel_w.at(0, 0) = 1.0; wheel_w.at(1, 1) = 1.0; wheel_w.at(2, 2) = 1.0; wheel_w.at(3, 3) = 1.0;
    wheel_w.at(3, 0) = 1.2; wheel_w.at(3, 1) = 2.0; wheel_w.at(3, 2) = 17.6;
    Mat4d wheel_wvp = mul_mat4(wheel_w, ct->current().view_proj);
    alignas(16) float b4_buf[32]{};
    wheel_w.to_float(b4_buf + 0);
    wheel_wvp.to_float(b4_buf + 16);

    void* mp4 = b4_buf;
    ct->on_map_buffer_if_tracked(kB4, 0, sizeof(b4_buf), mp4);
    ct->on_unmap_buffer(kB4, true, true, true, 1920.0f / 1200.0f);
    CHECK(ct->confirmed_secondary_count() == 1u);

    ct->on_destroy_buffer(kB1);
    CHECK(!ct->is_known_b1(kB1));

    std::printf("  [PASS] test_cb_table_and_secondary_b4\n");
    return true;
}

// 3. Reversed-Z camera extraction, mirror reflection rejection, and stretched aspect acceptance
bool test_camera_reversed_z_mirror_and_aspect() {
    auto test_aspect = [](double cam_aspect, float disp_aspect, bool expect_ok) -> bool {
        auto ct = std::make_unique<CameraTracker>();
        constexpr uint64_t kBuf = 0x55550001ull;
        ct->track_b1_buffer(kBuf, 256);
        ct->advance_frame(1920, 1080, 1920, 1080, true);
        alignas(16) float buf[64]{};
        alignas(16) float src[64]{};
        make_b1_matrix(src, 0.0, 0.0, 25.0, 0.0, 0.0, 10.0, cam_aspect, false);
        void* m = buf;
        ct->on_map_buffer_if_tracked(kBuf, 0, sizeof(buf), m);
        std::memcpy(m, src, sizeof(src));
        auto ur = ct->on_unmap_buffer(kBuf, true, true, false, disp_aspect);
        if (ur != UnmapResult::None) return false;
        return ct->current_valid() == expect_ok;
    };

    // On 16:9 display: 5:4, 4:3, 16:9, 21:9 must pass; 1:1 square shadow/cubemap must reject
    CHECK(test_aspect(1.250, 1.7778f, true));
    CHECK(test_aspect(1.333, 1.7778f, true));
    CHECK(test_aspect(1.778, 1.7778f, true));
    CHECK(test_aspect(2.370, 1.7778f, true));
    CHECK(test_aspect(1.000, 1.7778f, false));

    // Planar mirrored reflection camera (det3x3 < 0) must return UnmapResult::Mirrored and NOT corrupt camera
    {
        auto ct = std::make_unique<CameraTracker>();
        constexpr uint64_t kBuf = 0x55550009ull;
        ct->track_b1_buffer(kBuf, 256);
        ct->advance_frame(1920, 1200, 1920, 1200, true);
        alignas(16) float buf[64]{};
        alignas(16) float src[64]{};
        make_b1_matrix(src, 10.0, 20.0, 30.0, 10.0, 20.0, 18.0, 1.6, true);
        void* m = buf;
        ct->on_map_buffer_if_tracked(kBuf, 0, sizeof(buf), m);
        std::memcpy(m, src, sizeof(src));
        auto ur = ct->on_unmap_buffer(kBuf, true, true, true, 1.6f);
        CHECK(ur == UnmapResult::Mirrored);
        CHECK(!ct->current_valid());
    }

    std::printf("  [PASS] test_camera_reversed_z_mirror_and_aspect\n");
    return true;
}

// 4. 441 km/h + 95 ms hitch multi-part rigid-body consensus (0.00 px sub-mesh cross-match)
bool test_441kmh_and_hitch_rigid_consensus() {
    auto ct = std::make_unique<CameraTracker>();
    constexpr uint64_t kB1 = 0x55550011ull;
    ct->track_b1_buffer(kB1, 256);

    alignas(16) float b1_buf[64]{};
    alignas(16) float expected[64]{};
    const double step_y[4] = { 0.0, 1.06, 1.06, 6.70 }; // warmup -> 441 km/h -> 441 km/h -> 95ms hitch
    const float  dt_ms[4]  = { 8.6f, 8.6f, 8.6f, 95.0f };
    double car_y = 100.0;

    for (int f = 0; f < 4; ++f) {
        car_y += step_y[f];
        ct->advance_frame(1600, 1000, 1920, 1200, true);
        CHECK(ct->jitter_phase_count() >= 8u);
        CHECK(ct->jitter_phase() < ct->jitter_phase_count());

        const double offs[3][3] = {
            { 0.0, 0.00,  0.00 }, // chassis
            { 0.0, 0.90,  0.14 }, // hood (at 1.06m step, prev_hood is only 0.16m from cur_chassis!)
            { 0.0, 1.80, -0.05 }, // front bumper
        };
        for (int p = 0; p < 3; ++p) {
            make_b1_matrix(expected, 0.0, car_y, 30.0, offs[p][0], car_y + offs[p][1], 18.0 + offs[p][2]);
            void* mapped = b1_buf;
            ct->on_map_buffer_if_tracked(kB1, 0, sizeof(b1_buf), mapped);
            std::memcpy(mapped, expected, sizeof(expected));
            CHECK(ct->on_unmap_buffer(kB1, true, true, true, 1600.0f / 1000.0f) == UnmapResult::None);
        }
        if (f >= 2) {
            MovingObjectGPU objs[CameraTracker::kMaxMovingObjectsGPU]{};
            float uv[4]{};
            const uint32_t cnt = ct->build_moving_objects(objs, uv, dt_ms[f]);
            CHECK(cnt == 1u);
            CHECK(uv[0] < uv[2] && uv[1] < uv[3]);

            const float* M = objs[0].cur_rel_to_prev_clip;
            const float px = 0.0f, py = 0.0f, pz = -12.0f;
            const float cx = px * M[0] + py * M[4] + pz * M[8]  + M[12];
            const float cy = px * M[1] + py * M[5] + pz * M[9]  + M[13];
            const float cw = px * M[3] + py * M[7] + pz * M[11] + M[15];
            CHECK(cw > 0.1f);
            const float mv_px_x = (cx / cw) * 0.5f * 1600.0f;
            const float mv_px_y = -(cy / cw) * 0.5f * 1000.0f;
            CHECK(std::fabs(mv_px_x) < 0.05f && std::fabs(mv_px_y) < 0.05f);
        }
        ct->commit_frame(dt_ms[f]);
    }

    std::printf("  [PASS] test_441kmh_and_hitch_rigid_consensus\n");
    return true;
}

// 5. Adaptive camera cut threshold (125ms hitch vs teleport) + 24-part vehicle consensus
bool test_24part_vehicle_and_adaptive_cut() {
    auto ct = std::make_unique<CameraTracker>();
    constexpr uint64_t kBuf = 0x55550002ull;
    ct->track_b1_buffer(kBuf, 256);
    alignas(16) float buf[64]{};
    alignas(16) float src[64]{};

    auto push_parts = [&](double cam_x, int num_parts, double car_x) {
        ct->advance_frame(1920, 1080, 1920, 1080, true);
        for (int p = 0; p < num_parts; ++p) {
            const double ox = car_x + (p % 4) * 0.30;
            const double oy = (p / 4) * 0.45 - 1.0;
            const double oz = 10.0;
            make_b1_matrix(src, cam_x, 0.0, 25.0, ox, oy, oz, 16.0 / 9.0);
            void* m = buf;
            ct->on_map_buffer_if_tracked(kBuf, 0, sizeof(buf), m);
            std::memcpy(m, src, sizeof(src));
            ct->on_unmap_buffer(kBuf, true, true, true, 16.0f / 9.0f);
        }
    };

    push_parts(0.0, 24, 5.0);
    ct->commit_frame(16.67f);
    push_parts(0.5, 24, 5.5);
    ct->commit_frame(16.67f);
    CHECK(!ct->cut_detected());

    // 125ms hitch moving +18.0m (< max(15, 160*0.125)=20m) -> must NOT cut, must emit rigid vehicle OBB
    push_parts(18.5, 24, 8.0);
    MovingObjectGPU objs[CameraTracker::kMaxMovingObjectsGPU]{};
    float uv[4]{};
    const uint32_t mv_cnt = ct->build_moving_objects(objs, uv, 125.0f);
    CHECK(mv_cnt >= 1u);
    ct->commit_frame(125.0f);
    CHECK(!ct->cut_detected());

    // Normal 16.67ms frame teleporting +16.0m (> 15.0m) -> MUST detect cut
    push_parts(34.5, 1, 8.0);
    ct->commit_frame(16.67f);
    CHECK(ct->cut_detected());

    // 125ms hitch teleporting +50.0m (> 40.0m cap) -> MUST detect cut
    push_parts(84.5, 1, 8.0);
    ct->commit_frame(125.0f);
    CHECK(ct->cut_detected());

    std::printf("  [PASS] test_24part_vehicle_and_adaptive_cut\n");
    return true;
}

// 6. v2.1.0 32-OBB moving-object capacity & spatial clustering stress test (36 distinct cars -> 32 GPU OBBs)
bool test_32_moving_objects_capacity() {
    static_assert(CameraTracker::kMaxMovingObjectsGPU == 32u, "v2.1.0 expects 32 GPU moving-object OBB slots");

    auto ct = std::make_unique<CameraTracker>();
    constexpr uint64_t kBuf = 0x55550032ull;
    ct->track_b1_buffer(kBuf, 256);
    alignas(16) float buf[64]{};
    alignas(16) float src[64]{};

    // Place 36 well-separated moving vehicles (6x6 grid on ground plane, 24m..49m in front of camera,
    // spacing 5.2m X x 5.0m Z so all 36 stay within the 60m tracking radius, inside FOV, and unmerged)
    constexpr int kNumCars = 36;
    for (int f = 0; f < 3; ++f) {
        ct->advance_frame(1920, 1200, 1920, 1200, true);
        for (int i = 0; i < kNumCars; ++i) {
            const int col = i % 6;
            const int row = i / 6;
            const double base_x = (col - 2.5) * 5.2;
            const double base_y = 0.0;
            const double base_z = 6.0 - row * 5.0; // 24m..49m in front of cam at z=+30 (max corner dist ~50.7m < 60m)
            const double move_x = 0.65 * static_cast<double>(f);
            make_b1_matrix(src, 0.0, 0.0, 30.0, base_x + move_x, base_y, base_z);
            void* m = buf;
            ct->on_map_buffer_if_tracked(kBuf, 0, sizeof(buf), m);
            std::memcpy(m, src, sizeof(src));
            CHECK(ct->on_unmap_buffer(kBuf, true, true, true, 1.6f) == UnmapResult::None);
        }

        if (f == 2) {
            MovingObjectGPU objs[CameraTracker::kMaxMovingObjectsGPU]{};
            float uv[4]{};
            const uint32_t cnt = ct->build_moving_objects(objs, uv, 16.67f);
            CHECK(cnt == 32u);
            CHECK(ct->last_moving_objects() == 32u);
            CHECK(uv[0] < uv[2] && uv[1] < uv[3]);
            for (uint32_t i = 0; i < cnt; ++i) {
                CHECK(objs[i].center_rel_radius_sq[3] > 0.5f);
                CHECK(objs[i].screen_uv_bounds[0] < objs[i].screen_uv_bounds[2]);
                CHECK(objs[i].screen_uv_bounds[1] < objs[i].screen_uv_bounds[3]);
                for (int k = 0; k < 16; ++k) {
                    CHECK(std::isfinite(objs[i].cur_rel_to_prev_clip[k]));
                }
            }
        }
        ct->commit_frame(16.67f);
    }

    std::printf("  [PASS] test_32_moving_objects_capacity\n");
    return true;
}

// 7. Config v6 migration (legacy XeSS->FSR3, AdaptiveExp, HdrLedGuard, taa_mip_bias=0.00) + 4 quick profiles
bool test_config_v6_migration_and_profiles() {
    const std::wstring dir_name = L"majestic_cpu_cfg_test_" + std::to_wstring(GetCurrentProcessId());
    const auto tmp_dir = std::filesystem::temp_directory_path() / dir_name;
    std::error_code ec;
    std::filesystem::remove_all(tmp_dir, ec);
    std::filesystem::create_directories(tmp_dir, ec);

    {
        std::ofstream f(tmp_dir / "Majestic_Upscaler.ini", std::ios::trunc);
        f << "ConfigVersion=5\n"
          << "AntiAliasing=4\n"       // Legacy XeSS -> must migrate to FSR3
          << "DlssGameExposure=0\n"   // v2.0.1/v2.0.2 AutoExp -> must migrate to true on ConfigVersion=6
          << "HdrLedGuard=0\n"        // must migrate to true on ConfigVersion=6
          << "TaaStrength=0.85junk\n" // Invalid trailing junk -> must reject and keep default 0.90
          << "TaaAntiGhost=0.65\n"
          << "TaaAntiFlicker=0.35\n"
          << "DepthDisocclusion=0\n";
    }

    config_init(tmp_dir);
    const Config& c = config_get();
    CHECK(c.mode == AAMode::FSR3);
    CHECK(c.dlss_game_exposure == true);
    CHECK(c.hdr_led_guard == true);
    CHECK(std::fabs(c.taa_strength - 0.90f) < 1e-5f);
    CHECK(std::fabs(c.taa_anti_ghost - 0.65f) < 1e-5f);
    CHECK(std::fabs(c.taa_anti_flicker - 0.35f) < 1e-5f);
    CHECK(std::fabs(c.taa_mip_bias - 0.00f) < 1e-5f);
    CHECK(c.depth_disocclusion == false);

    // Explicit user override saved on ConfigVersion=6 must survive reload
    config_get().dlss_game_exposure = false;
    config_get().hdr_led_guard = false;
    config_get().depth_disocclusion = true;
    config_save();
    config_init(tmp_dir);
    CHECK(config_get().dlss_game_exposure == false);
    CHECK(config_get().hdr_led_guard == false);
    CHECK(config_get().depth_disocclusion == true);

    // Quick profile round-trip & live detection
    const QuickProfile profiles[] = {
        QuickProfile::Quality, QuickProfile::Balanced,
        QuickProfile::NightRain, QuickProfile::MaxFps
    };
    for (QuickProfile p : profiles) {
        config_apply_profile(p, false, true, true);
        CHECK(config_get().dlss_game_exposure == true);
        CHECK(config_get().hdr_led_guard == true);
        CHECK(config_matching_profile(config_get()) == static_cast<int>(p));
    }

    // Non-RTX fallback -> FSR3; TAA-only fallback -> TAA
    config_apply_profile(QuickProfile::Quality, false, false, true);
    CHECK(config_get().mode == AAMode::FSR3);
    CHECK(config_matching_profile(config_get()) == static_cast<int>(QuickProfile::Quality));

    config_apply_profile(QuickProfile::Quality, true, false, false);
    CHECK(config_get().mode == AAMode::TAA);
    CHECK(config_matching_profile(config_get()) == static_cast<int>(QuickProfile::Quality));

    // Mutating sharpness breaks profile match -> -1 (Custom)
    config_get().taa_sharpness = 0.77f;
    CHECK(config_matching_profile(config_get()) == -1);

    config_reset_defaults();
    CHECK(config_get().mode == AAMode::DLSS);
    CHECK(config_get().dlss_game_exposure == true);
    CHECK(config_get().hdr_led_guard == true);
    CHECK(config_get().depth_disocclusion == true);
    CHECK(std::fabs(config_get().taa_mip_bias - 0.00f) < 1e-5f);

    std::filesystem::remove_all(tmp_dir, ec);
    std::printf("  [PASS] test_config_v6_migration_and_profiles\n");
    return true;
}

// 8. DXGI copy compatibility & depth SRV format mapping
bool test_dxgi_format_compatibility() {
    CHECK(!BackendTAA::is_copy_compatible_format(DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_UNORM));
    CHECK(!BackendTAA::is_copy_compatible_format(DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_SNORM));
    CHECK( BackendTAA::is_copy_compatible_format(DXGI_FORMAT_R16G16B16A16_TYPELESS, DXGI_FORMAT_R16G16B16A16_FLOAT));
    CHECK( BackendTAA::is_copy_compatible_format(DXGI_FORMAT_R16G16B16A16_TYPELESS, DXGI_FORMAT_R16G16B16A16_UNORM));
    CHECK( BackendTAA::is_copy_compatible_format(DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB));
    CHECK( BackendTAA::is_copy_compatible_format(DXGI_FORMAT_R8G8B8A8_TYPELESS, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB));
    CHECK(!BackendTAA::is_copy_compatible_format(DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_SNORM));
    CHECK(!BackendTAA::is_copy_compatible_format(DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_FORMAT_R10G10B10A2_UINT));
    CHECK( BackendTAA::is_copy_compatible_format(DXGI_FORMAT_R10G10B10A2_TYPELESS, DXGI_FORMAT_R10G10B10A2_UNORM));
    CHECK(!BackendTAA::is_copy_compatible_format(DXGI_FORMAT_R11G11B10_FLOAT, DXGI_FORMAT_R8G8B8A8_UNORM));

    CHECK(BackendTAA::to_depth_srv_format(DXGI_FORMAT_R32_TYPELESS) == DXGI_FORMAT_R32_FLOAT);
    CHECK(BackendTAA::to_depth_srv_format(DXGI_FORMAT_D32_FLOAT) == DXGI_FORMAT_R32_FLOAT);
    CHECK(BackendTAA::to_depth_srv_format(DXGI_FORMAT_R24G8_TYPELESS) == DXGI_FORMAT_R24_UNORM_X8_TYPELESS);
    CHECK(BackendTAA::to_depth_srv_format(DXGI_FORMAT_R32G8X24_TYPELESS) == DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS);
    CHECK(BackendTAA::to_depth_srv_format(DXGI_FORMAT_R16G16B16A16_FLOAT) == DXGI_FORMAT_UNKNOWN);

    std::printf("  [PASS] test_dxgi_format_compatibility\n");
    return true;
}

// 9. Nesting-safe ScopedUpscaleDrawGuard
bool test_scoped_upscale_draw_guard() {
    CHECK(!tls_upscale_draw_flag());
    {
        ScopedUpscaleDrawGuard g1;
        CHECK(tls_upscale_draw_flag());
        {
            ScopedUpscaleDrawGuard g2;
            CHECK(tls_upscale_draw_flag());
        }
        CHECK(tls_upscale_draw_flag());
    }
    CHECK(!tls_upscale_draw_flag());

    std::printf("  [PASS] test_scoped_upscale_draw_guard\n");
    return true;
}

} // namespace

int main() {
    reshade::internal::get_reshade_module_handle(GetModuleHandleW(nullptr));
    std::printf("=== Majestic Upscaler v2.1.0 CPU Unit Test Suite ===\n");

    test_math_and_crc32();
    test_cb_table_and_secondary_b4();
    test_camera_reversed_z_mirror_and_aspect();
    test_441kmh_and_hitch_rigid_consensus();
    test_24part_vehicle_and_adaptive_cut();
    test_32_moving_objects_capacity();
    test_config_v6_migration_and_profiles();
    test_dxgi_format_compatibility();
    test_scoped_upscale_draw_guard();

    if (g_failures != 0) {
        std::fprintf(stderr, "=== FAILED (%d failure(s)) ===\n", g_failures);
        return 1;
    }
    std::printf("=== ALL 9 CPU UNIT TESTS PASSED ===\n");
    return 0;
}
