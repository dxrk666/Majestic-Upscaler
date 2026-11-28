#include "config.h"
#include "common.h"

#include <ShlObj.h>
#include <algorithm>
#include <atomic>
#include <charconv>
#include <cmath>
#include <fstream>
#include <locale>
#include <mutex>

namespace gtav_up {

static Config                g_cfg{};
static std::filesystem::path g_addon_dir;
static std::filesystem::path g_ini_path;
static std::mutex            g_cfg_mutex;
static std::once_flag        g_cfg_once;

static std::atomic<int>  g_atomic_mode{static_cast<int>(AAMode::DLSS)};
static std::atomic<bool> g_atomic_vehicle_mv{true};
static std::atomic<bool> g_atomic_live_lod_bias{true};

void config_sync_atomics() noexcept {
    g_atomic_mode.store(static_cast<int>(g_cfg.mode), std::memory_order_relaxed);
    g_atomic_vehicle_mv.store(g_cfg.vehicle_mv, std::memory_order_relaxed);
    g_atomic_live_lod_bias.store(g_cfg.live_lod_bias, std::memory_order_relaxed);
}

AAMode config_mode_atomic() noexcept {
    return static_cast<AAMode>(g_atomic_mode.load(std::memory_order_relaxed));
}

bool config_vehicle_mv_atomic() noexcept {
    return g_atomic_vehicle_mv.load(std::memory_order_relaxed);
}

bool config_live_lod_bias_atomic() noexcept {
    return g_atomic_live_lod_bias.load(std::memory_order_relaxed);
}

static float sanitize_float(float v, float vmin, float vmax, float fallback) noexcept {
    if (!std::isfinite(v)) return fallback;
    return std::clamp(v, vmin, vmax);
}

static bool parse_float_classic(const std::string& s, float& out) noexcept {
    if (s.empty()) return false;
    float v = 0.0f;
    const char* const end = s.data() + s.size();
    auto res = std::from_chars(s.data(), end, v);
    if (res.ec != std::errc{} || res.ptr != end || !std::isfinite(v)) return false;
    out = v;
    return true;
}

static bool parse_int_classic(const std::string& s, int& out) noexcept {
    if (s.empty()) return false;
    int v = 0;
    const char* const end = s.data() + s.size();
    auto res = std::from_chars(s.data(), end, v);
    if (res.ec != std::errc{} || res.ptr != end) return false;
    out = v;
    return true;
}

float Config::active_lod_bias() const {
    switch (mode) {
        case AAMode::TAA:  return taa_mip_bias;
        case AAMode::DLSS: return dlss_lod_bias;
        case AAMode::FSR3: return fsr_lod_bias;
        default:           return 0.0f;
    }
}

float Config::active_sharpness() const {
    switch (mode) {
        case AAMode::TAA:  return taa_sharpness;
        case AAMode::DLSS: return dlss_sharpness;
        case AAMode::FSR3: return fsr_sharpness;
        default:           return 0.0f;
    }
}

float read_gtav_frame_scaling() {
    PWSTR docs_path = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &docs_path)) || !docs_path)
        return 1.0f;

    std::filesystem::path xml_path = std::filesystem::path(docs_path) / L"Rockstar Games" / L"GTA V" / L"settings.xml";
    CoTaskMemFree(docs_path);

    std::ifstream in(xml_path);
    if (!in.is_open()) return 1.0f;

    std::string line;
    bool in_comment = false;
    while (std::getline(in, line)) {
        std::string clean;
        clean.reserve(line.size());
        size_t i = 0;
        while (i < line.size()) {
            if (in_comment) {
                auto end_c = line.find("-->", i);
                if (end_c == std::string::npos) {
                    i = line.size();
                } else {
                    in_comment = false;
                    i = end_c + 3;
                }
            } else {
                auto start_c = line.find("<!--", i);
                if (start_c == std::string::npos) {
                    clean.append(line, i, line.size() - i);
                    i = line.size();
                } else {
                    clean.append(line, i, start_c - i);
                    in_comment = true;
                    i = start_c + 4;
                }
            }
        }

        size_t search = 0;
        while ((search = clean.find("<FrameScaling", search)) != std::string::npos) {
            const size_t after = search + 13;
            if (after < clean.size() &&
                clean[after] != ' ' && clean[after] != '\t' &&
                clean[after] != '/' && clean[after] != '>') {
                search = after;
                continue;
            }
            const auto tag_end = clean.find('>', after);
            const auto vpos = clean.find("value=\"", after);
            if (vpos == std::string::npos || (tag_end != std::string::npos && vpos > tag_end)) {
                search = after;
                continue;
            }
            const size_t val_start = vpos + 7;
            const auto vend = clean.find('"', val_start);
            if (vend == std::string::npos || (tag_end != std::string::npos && vend > tag_end)) {
                search = after;
                continue;
            }
            float v = 1.0f;
            if (parse_float_classic(clean.substr(val_start, vend - val_start), v) && v >= 0.25f && v <= 2.5f) {
                return v;
            }
            search = vend + 1;
        }
    }
    return 1.0f;
}

static constexpr int kCurrentConfigVersion = 6;

static int parse_ini(const std::filesystem::path& path, Config& cfg) {
    std::ifstream in(path);
    if (!in.is_open()) return kCurrentConfigVersion;
    int cfg_version = 1;
    std::string line;
    while (std::getline(in, line)) {
        auto hash = line.find(';');
        if (hash != std::string::npos) line.erase(hash);
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = line.substr(0, eq);
        std::string val = line.substr(eq + 1);
        auto trim = [](std::string& s) {
            while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r')) s.erase(s.begin());
            while (!s.empty() && (s.back()  == ' ' || s.back()  == '\t' || s.back()  == '\r')) s.pop_back();
        };
        trim(key); trim(val);
        float fv = 0.0f;
        int   iv = 0;
        if      (key == "ConfigVersion"     && parse_int_classic(val, iv))   cfg_version            = iv;
        else if (key == "AntiAliasing"      && parse_int_classic(val, iv))   cfg.mode               = (iv == 4) ? AAMode::FSR3 : static_cast<AAMode>(std::clamp(iv, 0, 3));
        else if (key == "TaaStrength"       && parse_float_classic(val, fv)) cfg.taa_strength       = std::clamp(fv, 0.50f, 0.97f);
        else if (key == "TaaAntiGhost"      && parse_float_classic(val, fv)) cfg.taa_anti_ghost     = std::clamp(fv, 0.0f, 1.0f);
        else if (key == "TaaAntiFlicker"    && parse_float_classic(val, fv)) cfg.taa_anti_flicker   = std::clamp(fv, 0.0f, 1.0f);
        else if (key == "TaaSharpness"      && parse_float_classic(val, fv)) cfg.taa_sharpness      = std::clamp(fv, 0.0f, 1.0f);
        else if (key == "TaaMipBias"        && parse_float_classic(val, fv)) cfg.taa_mip_bias       = std::clamp(fv, -3.0f, 0.5f);
        else if (key == "DlssPreset"        && parse_int_classic(val, iv))   cfg.dlss_preset        = static_cast<DlssPreset>(std::clamp(iv, 0, 5));
        else if (key == "DlssSharpness"     && parse_float_classic(val, fv)) cfg.dlss_sharpness     = std::clamp(fv, 0.0f, 1.0f);
        else if (key == "DlssLodBias"       && parse_float_classic(val, fv)) cfg.dlss_lod_bias      = std::clamp(fv, -3.0f, 0.5f);
        else if (key == "DlssGameExposure"  && parse_int_classic(val, iv))   cfg.dlss_game_exposure = (iv != 0);
        else if (key == "FsrStability"      && parse_float_classic(val, fv)) cfg.fsr_stability      = std::clamp(fv, 0.0f, 1.0f);
        else if (key == "FsrReactiveness"   && parse_float_classic(val, fv)) cfg.fsr_reactiveness   = std::clamp(fv, 0.0f, 1.0f);
        else if (key == "FsrSharpness"      && parse_float_classic(val, fv)) cfg.fsr_sharpness      = std::clamp(fv, 0.0f, 1.0f);
        else if (key == "FsrLodBias"        && parse_float_classic(val, fv)) cfg.fsr_lod_bias       = std::clamp(fv, -3.0f, 0.5f);
        else if (key == "HdrLedGuard"       && parse_int_classic(val, iv))   cfg.hdr_led_guard      = (iv != 0);
        else if (key == "DepthDisocclusion" && parse_int_classic(val, iv))   cfg.depth_disocclusion = (iv != 0);
        else if (key == "TaaGlassDepth"     && parse_int_classic(val, iv))   cfg.glass_depth        = (iv != 0);
        else if (key == "VehicleMV"         && parse_int_classic(val, iv))   cfg.vehicle_mv         = (iv != 0);
        else if (key == "ReactiveMask"      && parse_int_classic(val, iv))   cfg.reactive_mask      = (iv != 0);
        else if (key == "LiveLodBias"       && parse_int_classic(val, iv))   cfg.live_lod_bias      = (iv != 0);
        else if (key == "HotkeysEnabled"    && parse_int_classic(val, iv))   cfg.hotkeys_enabled    = (iv != 0);
        else if (key == "Language"          && parse_int_classic(val, iv))   cfg.ui_language        = std::clamp(iv, 0, 1);
        else if (key == "MiniHud"           && parse_int_classic(val, iv))   cfg.mini_hud           = (iv != 0);
        else if (key == "MiniHudOnlyWarn"   && parse_int_classic(val, iv))   cfg.mini_hud_only_warn = (iv != 0);
    }
    return cfg_version;
}

static void config_save_locked() {
    if (g_ini_path.empty()) return;

    g_cfg.taa_strength     = sanitize_float(g_cfg.taa_strength,     0.50f, 0.97f,  0.90f);
    g_cfg.taa_anti_ghost   = sanitize_float(g_cfg.taa_anti_ghost,   0.00f, 1.00f,  0.50f);
    g_cfg.taa_anti_flicker = sanitize_float(g_cfg.taa_anti_flicker, 0.00f, 1.00f,  0.45f);
    g_cfg.taa_sharpness    = sanitize_float(g_cfg.taa_sharpness,    0.00f, 1.00f,  0.25f);
    g_cfg.taa_mip_bias     = sanitize_float(g_cfg.taa_mip_bias,    -3.00f, 0.50f, -0.25f);
    g_cfg.dlss_sharpness   = sanitize_float(g_cfg.dlss_sharpness,   0.00f, 1.00f,  0.15f);
    g_cfg.dlss_lod_bias    = sanitize_float(g_cfg.dlss_lod_bias,   -3.00f, 0.50f,  0.00f);
    g_cfg.fsr_stability    = sanitize_float(g_cfg.fsr_stability,    0.00f, 1.00f,  0.05f);
    g_cfg.fsr_reactiveness = sanitize_float(g_cfg.fsr_reactiveness, 0.00f, 1.00f,  1.00f);
    g_cfg.fsr_sharpness    = sanitize_float(g_cfg.fsr_sharpness,    0.00f, 1.00f,  0.15f);
    g_cfg.fsr_lod_bias     = sanitize_float(g_cfg.fsr_lod_bias,    -3.00f, 0.50f,  0.00f);
    g_cfg.ui_language      = std::clamp(g_cfg.ui_language, 0, 1);
    config_sync_atomics();

    std::filesystem::path tmp_path = g_ini_path;
    tmp_path += L".tmp";
    {
        std::ofstream out(tmp_path, std::ios::trunc);
        if (!out.is_open()) {
            log_warn("config_save: failed to open temporary ini file for writing.");
            return;
        }
        out.imbue(std::locale::classic());
        out << "; Majestic Upscaler v2.0 settings (DLSS / FSR 3.1 / Reference TAA)\n"
            << "[Majestic_Upscaler]\n"
            << "ConfigVersion="     << kCurrentConfigVersion << "\n"
            << "AntiAliasing="      << static_cast<int>(g_cfg.mode) << "\n"
            << "TaaStrength="       << g_cfg.taa_strength << "\n"
            << "TaaAntiGhost="      << g_cfg.taa_anti_ghost << "\n"
            << "TaaAntiFlicker="    << g_cfg.taa_anti_flicker << "\n"
            << "TaaSharpness="      << g_cfg.taa_sharpness << "\n"
            << "TaaMipBias="        << g_cfg.taa_mip_bias << "\n"
            << "DlssPreset="        << static_cast<int>(g_cfg.dlss_preset) << "\n"
            << "DlssSharpness="     << g_cfg.dlss_sharpness << "\n"
            << "DlssLodBias="       << g_cfg.dlss_lod_bias << "\n"
            << "DlssGameExposure="  << (g_cfg.dlss_game_exposure ? 1 : 0) << "\n"
            << "FsrStability="      << g_cfg.fsr_stability << "\n"
            << "FsrReactiveness="   << g_cfg.fsr_reactiveness << "\n"
            << "FsrSharpness="      << g_cfg.fsr_sharpness << "\n"
            << "FsrLodBias="        << g_cfg.fsr_lod_bias << "\n"
            << "HdrLedGuard="       << (g_cfg.hdr_led_guard ? 1 : 0) << "\n"
            << "DepthDisocclusion=" << (g_cfg.depth_disocclusion ? 1 : 0) << "\n"
            << "TaaGlassDepth="     << (g_cfg.glass_depth ? 1 : 0) << "\n"
            << "VehicleMV="         << (g_cfg.vehicle_mv ? 1 : 0) << "\n"
            << "ReactiveMask="      << (g_cfg.reactive_mask ? 1 : 0) << "\n"
            << "LiveLodBias="       << (g_cfg.live_lod_bias ? 1 : 0) << "\n"
            << "HotkeysEnabled="    << (g_cfg.hotkeys_enabled ? 1 : 0) << "\n"
            << "Language="          << g_cfg.ui_language << "\n"
            << "MiniHud="           << (g_cfg.mini_hud ? 1 : 0) << "\n"
            << "MiniHudOnlyWarn="   << (g_cfg.mini_hud_only_warn ? 1 : 0) << "\n";
        out.flush();
        if (!out.good()) {
            out.close();
            std::error_code ec;
            std::filesystem::remove(tmp_path, ec);
            log_warn("config_save: failed while flushing temporary ini file.");
            return;
        }
    }
    if (!MoveFileExW(tmp_path.c_str(), g_ini_path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::error_code ec;
        std::filesystem::remove(tmp_path, ec);
        log_warn("config_save: MoveFileExW failed to replace Majestic_Upscaler.ini.");
    }
}

static void config_load_from_disk_locked(const std::filesystem::path& dir) {
    g_ini_path = dir / L"Majestic_Upscaler.ini";
    Config loaded{};
    bool migrated = false;
    std::error_code ec;
    int loaded_ver = kCurrentConfigVersion;
    if (std::filesystem::exists(g_ini_path, ec)) {
        loaded_ver = parse_ini(g_ini_path, loaded);
    } else {
        auto legacy_ini = dir / L"GTAV_Upscaler.ini";
        if (std::filesystem::exists(legacy_ini, ec)) {
            loaded_ver = parse_ini(legacy_ini, loaded);
            migrated = true;
        }
    }
    if (loaded_ver < 6) {
        // v2.0.3: Bounded Scene-Adaptive Exposure (cap 16x from GTA V VS t1.r/t1.a) + HDR LED Guard
        // eliminates 340+ km/h deep-night bumper ghosting while preserving 1:1 static & spinning LED wheels.
        loaded.dlss_game_exposure = true;
        loaded.hdr_led_guard      = true;
        migrated = true;
    }
    loaded.detected_frame_scaling = read_gtav_frame_scaling();
    g_cfg = loaded;
    config_sync_atomics();
    if (migrated) {
        config_save_locked();
    }
}

void config_set_addon_dir(const std::filesystem::path& addon_dir) {
    g_addon_dir = addon_dir;
}

void config_ensure_initialized() {
    std::call_once(g_cfg_once, []() {
        std::lock_guard<std::mutex> lock(g_cfg_mutex);
        if (!g_addon_dir.empty()) {
            config_load_from_disk_locked(g_addon_dir);
        } else {
            config_sync_atomics();
        }
    });
}

void config_init(const std::filesystem::path& addon_dir) {
    g_addon_dir = addon_dir;
    config_ensure_initialized();
}

Config& config_get() {
    config_ensure_initialized();
    return g_cfg;
}

void config_save() {
    config_ensure_initialized();
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    config_save_locked();
}

void config_reset_defaults() {
    config_ensure_initialized();
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    const Config def{};
    g_cfg.mode               = def.mode;
    g_cfg.taa_strength       = def.taa_strength;
    g_cfg.taa_anti_ghost     = def.taa_anti_ghost;
    g_cfg.taa_anti_flicker   = def.taa_anti_flicker;
    g_cfg.taa_sharpness      = def.taa_sharpness;
    g_cfg.taa_mip_bias       = def.taa_mip_bias;
    g_cfg.dlss_preset        = def.dlss_preset;
    g_cfg.dlss_sharpness     = def.dlss_sharpness;
    g_cfg.dlss_lod_bias      = def.dlss_lod_bias;
    g_cfg.dlss_game_exposure = def.dlss_game_exposure;
    g_cfg.fsr_stability      = def.fsr_stability;
    g_cfg.fsr_reactiveness   = def.fsr_reactiveness;
    g_cfg.fsr_sharpness      = def.fsr_sharpness;
    g_cfg.fsr_lod_bias       = def.fsr_lod_bias;
    g_cfg.hdr_led_guard      = def.hdr_led_guard;
    g_cfg.depth_disocclusion = def.depth_disocclusion;
    g_cfg.glass_depth        = def.glass_depth;
    g_cfg.vehicle_mv         = def.vehicle_mv;
    g_cfg.reactive_mask      = def.reactive_mask;
    g_cfg.live_lod_bias      = def.live_lod_bias;
    g_cfg.hotkeys_enabled    = def.hotkeys_enabled;
    g_cfg.mini_hud           = def.mini_hud;
    g_cfg.mini_hud_only_warn = def.mini_hud_only_warn;
    g_cfg.debug_view         = def.debug_view;
    config_save_locked();
}

struct ProfilePreset {
    DlssPreset dlss_preset;
    float dlss_sharp, dlss_lod;
    float fsr_stab, fsr_react, fsr_sharp, fsr_lod;
    float taa_str, taa_ghost, taa_flick, taa_sharp, taa_lod;
    bool  disocc, glass, vehicle, reactive;
};

static constexpr ProfilePreset kProfiles[4] = {
    // 0: Quality
    { DlssPreset::K, 0.15f,  0.00f,  0.05f, 1.00f, 0.15f,  0.00f,  0.92f, 0.45f, 0.55f, 0.20f, -0.15f,  true, true, true,  true  },
    // 1: Balanced
    { DlssPreset::K, 0.22f, -0.25f,  0.15f, 1.00f, 0.22f, -0.25f,  0.90f, 0.55f, 0.45f, 0.25f, -0.25f,  true, true, true,  true  },
    // 2: Night & Rain
    { DlssPreset::K, 0.10f,  0.00f,  0.35f, 1.00f, 0.10f,  0.00f,  0.86f, 0.75f, 0.65f, 0.15f,  0.00f,  true, true, true,  true  },
    // 3: Max FPS
    { DlssPreset::E, 0.00f, -0.35f,  0.10f, 0.85f, 0.25f, -0.35f,  0.88f, 0.55f, 0.35f, 0.00f, -0.35f,  true, true, false, false },
};

void config_apply_profile(QuickProfile profile, bool fallback_to_taa, bool dlss_eligible, bool fsr_eligible) {
    config_ensure_initialized();
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    AAMode preferred = g_cfg.mode;
    if (preferred == AAMode::Off || fallback_to_taa) {
        preferred = dlss_eligible ? AAMode::DLSS
                  : (fsr_eligible ? AAMode::FSR3 : AAMode::TAA);
    }
    const int idx = std::clamp(static_cast<int>(profile), 0, 3);
    const ProfilePreset& p = kProfiles[idx];

    g_cfg.mode               = preferred;
    g_cfg.debug_view         = TaaDebugView::Off;
    g_cfg.dlss_preset        = p.dlss_preset;
    g_cfg.dlss_sharpness     = p.dlss_sharp;
    g_cfg.dlss_lod_bias      = p.dlss_lod;
    g_cfg.dlss_game_exposure = true;
    g_cfg.hdr_led_guard      = true;
    g_cfg.fsr_stability      = p.fsr_stab;
    g_cfg.fsr_reactiveness   = p.fsr_react;
    g_cfg.fsr_sharpness      = p.fsr_sharp;
    g_cfg.fsr_lod_bias       = p.fsr_lod;
    g_cfg.taa_strength       = p.taa_str;
    g_cfg.taa_anti_ghost     = p.taa_ghost;
    g_cfg.taa_anti_flicker   = p.taa_flick;
    g_cfg.taa_sharpness      = p.taa_sharp;
    g_cfg.taa_mip_bias       = p.taa_lod;
    g_cfg.depth_disocclusion = p.disocc;
    g_cfg.glass_depth        = p.glass;
    g_cfg.vehicle_mv         = p.vehicle;
    g_cfg.reactive_mask      = p.reactive;
    g_cfg.live_lod_bias      = true;
    config_save_locked();
}

int config_matching_profile(const Config& cfg) noexcept {
    if (cfg.mode == AAMode::Off) return -1;
    auto eqf = [](float a, float b) noexcept { return std::fabs(a - b) < 0.005f; };
    for (int i = 0; i < 4; ++i) {
        const ProfilePreset& p = kProfiles[i];
        if (cfg.glass_depth != p.glass || cfg.vehicle_mv != p.vehicle || cfg.reactive_mask != p.reactive)
            continue;
        if (cfg.mode == AAMode::DLSS &&
            cfg.dlss_preset == p.dlss_preset &&
            eqf(cfg.dlss_sharpness, p.dlss_sharp) &&
            eqf(cfg.dlss_lod_bias, p.dlss_lod) &&
            cfg.dlss_game_exposure &&
            cfg.hdr_led_guard) {
            return i;
        }
        if (cfg.mode == AAMode::FSR3 &&
            eqf(cfg.fsr_stability, p.fsr_stab) &&
            eqf(cfg.fsr_reactiveness, p.fsr_react) &&
            eqf(cfg.fsr_sharpness, p.fsr_sharp) &&
            eqf(cfg.fsr_lod_bias, p.fsr_lod)) {
            return i;
        }
        if (cfg.mode == AAMode::TAA &&
            cfg.depth_disocclusion == p.disocc &&
            eqf(cfg.taa_strength, p.taa_str) &&
            eqf(cfg.taa_anti_ghost, p.taa_ghost) &&
            eqf(cfg.taa_anti_flicker, p.taa_flick) &&
            eqf(cfg.taa_sharpness, p.taa_sharp) &&
            eqf(cfg.taa_mip_bias, p.taa_lod)) {
            return i;
        }
    }
    return -1;
}

} // namespace gtav_up
