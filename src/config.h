#pragma once
#include <cstdint>
#include <filesystem>
#include <string>

namespace gtav_up {

enum class AAMode : int {
    Off  = 0,
    TAA  = 1,
    DLSS = 2,
    FSR3 = 3,
};

enum class DlssPreset : int {
    Default = 0,
    J       = 1, // NVSDK_NGX_DLSS_Hint_Render_Preset_J (10) - Transformer
    K       = 2, // NVSDK_NGX_DLSS_Hint_Render_Preset_K (11) - Transformer
    L       = 3, // NVSDK_NGX_DLSS_Hint_Render_Preset_L (12) - Transformer v2
    M       = 4, // NVSDK_NGX_DLSS_Hint_Render_Preset_M (13) - Transformer v2
    E       = 5, // NVSDK_NGX_DLSS_Hint_Render_Preset_E (5)  - Fast CNN model
};

enum class TaaDebugView : int {
    Off          = 0,
    Motion       = 1,
    Disocclusion = 2,
    Reactive     = 3,
    History      = 4,
    JitterOnly   = 5,
};

enum class QuickProfile : int {
    Quality   = 0,
    Balanced  = 1,
    NightRain = 2,
    MaxFps    = 3,
};

struct Config {
    AAMode mode = AAMode::DLSS;

    // Reference TAA
    float taa_strength       = 0.90f;
    float taa_anti_ghost     = 0.50f;
    float taa_anti_flicker   = 0.45f;
    float taa_sharpness      = 0.25f;
    float taa_mip_bias       = -0.25f;

    // NVIDIA DLSS
    DlssPreset dlss_preset   = DlssPreset::K;
    float dlss_sharpness     = 0.15f;
    float dlss_lod_bias      = 0.00f;
    bool  dlss_game_exposure = true;

    // AMD FSR 3.1
    float fsr_stability      = 0.05f;
    float fsr_reactiveness   = 1.00f;
    float fsr_sharpness      = 0.15f;
    float fsr_lod_bias       = 0.00f;

    // Shared Quality & Protection Features
    bool hdr_led_guard       = true;
    bool depth_disocclusion  = true;
    bool glass_depth         = true;
    bool vehicle_mv          = true;
    bool reactive_mask       = true;
    bool live_lod_bias       = true;
    bool hotkeys_enabled     = true;
    int  ui_language         = 0;     // 0 = RU, 1 = EN
    bool mini_hud            = false;
    bool mini_hud_only_warn  = true;
    TaaDebugView debug_view  = TaaDebugView::Off;

    // Runtime-detected (read from GTA V settings.xml at startup)
    float detected_frame_scaling = 1.0f;

    float active_lod_bias() const;
    float active_sharpness() const;
};

void    config_set_addon_dir(const std::filesystem::path& addon_dir);
void    config_ensure_initialized();
void    config_init(const std::filesystem::path& addon_dir);
Config& config_get();
void    config_sync_atomics() noexcept;
AAMode  config_mode_atomic() noexcept;
bool    config_vehicle_mv_atomic() noexcept;
bool    config_live_lod_bias_atomic() noexcept;
void    config_save();
void    config_reset_defaults();
void    config_apply_profile(QuickProfile profile, bool fallback_to_taa, bool dlss_eligible, bool fsr_eligible);
int     config_matching_profile(const Config& cfg) noexcept; // 0..3 or -1
float   read_gtav_frame_scaling();

} // namespace gtav_up
