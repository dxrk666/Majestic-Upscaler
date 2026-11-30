#pragma once
#include "common.h"

namespace gtav_up::device_gate {

// Checks if an HWND belongs to GTA V's main game window ("grcWindow").
bool is_game_window(HWND hwnd);

// Called on ReShade init_device / destroy_device / init_swapchain / destroy_swapchain.
// Filters out non-game D3D devices and auxiliary swapchains (CEF / Web UI / FiveM NUI / overlays / D3D12 sidecars).
bool on_init_device(reshade::api::device* dev);
void on_destroy_device(reshade::api::device* dev);
bool on_init_swapchain(reshade::api::swapchain* swapchain);
void on_destroy_swapchain(reshade::api::swapchain* swapchain, bool resize);

inline std::atomic<reshade::api::device*>    g_game_device{nullptr};
inline std::atomic<reshade::api::swapchain*> g_game_swapchain{nullptr};
inline std::atomic<uint64_t>                 g_game_swapchain_native{0};

// Fast lock-free inline checks used in ReShade event callbacks (zero cross-TU call overhead).
inline bool is_game_device(reshade::api::device* dev) noexcept {
    return dev != nullptr && g_game_device.load(std::memory_order_relaxed) == dev;
}

inline bool is_game_swapchain(reshade::api::swapchain* sc) noexcept {
    if (!sc) return false;
    reshade::api::swapchain* cur = g_game_swapchain.load(std::memory_order_relaxed);
    if (cur != nullptr) return cur == sc;
    return is_game_device(sc->get_device()) &&
           is_game_window(static_cast<HWND>(sc->get_hwnd()));
}

inline bool is_game_swapchain(reshade::api::effect_runtime* runtime) noexcept {
    if (!runtime) return false;
    const uint64_t cur_native = g_game_swapchain_native.load(std::memory_order_relaxed);
    if (cur_native != 0) return cur_native == runtime->get_native();
    return is_game_device(runtime->get_device()) &&
           is_game_window(static_cast<HWND>(runtime->get_hwnd()));
}

inline reshade::api::device* get_game_device() noexcept {
    return g_game_device.load(std::memory_order_acquire);
}

} // namespace gtav_up::device_gate
