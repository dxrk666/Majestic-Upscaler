#include "device_gate.h"

namespace gtav_up::device_gate {

static std::mutex g_gate_mutex;
static std::unordered_set<reshade::api::device*> g_ignored_logged;

bool is_game_window(HWND hwnd) {
    if (!hwnd) return false;
    wchar_t cls[32] = {};
    int len = GetClassNameW(hwnd, cls, 32);
    if (len <= 0) return false;
    return std::wcscmp(cls, L"grcWindow") == 0;
}

static bool current_thread_owns_game_window() {
    struct Ctx { bool found = false; } ctx;
    EnumThreadWindows(GetCurrentThreadId(), [](HWND hwnd, LPARAM lp) -> BOOL {
        auto* c = reinterpret_cast<Ctx*>(lp);
        if (is_game_window(hwnd)) {
            c->found = true;
            return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));
    return ctx.found;
}

static bool is_supported_d3d11(reshade::api::device* dev) {
    if (!dev || dev->get_api() != reshade::api::device_api::d3d11)
        return false;
    auto* d3d = reinterpret_cast<ID3D11Device*>(dev->get_native());
    if (!d3d || d3d->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0)
        return false;
    return true;
}

bool on_init_device(reshade::api::device* dev) {
    if (!is_supported_d3d11(dev))
        return false;

    std::lock_guard<std::mutex> lock(g_gate_mutex);
    if (g_game_device.load(std::memory_order_acquire) == dev)
        return true;

    if (g_game_device.load(std::memory_order_acquire) != nullptr) {
        if (g_ignored_logged.insert(dev).second)
            log_info("gate: ignoring secondary D3D11 device (Web UI / overlay).");
        return false;
    }

    if (current_thread_owns_game_window()) {
        g_game_device.store(dev, std::memory_order_release);
        log_info("gate: claimed game D3D11 device (created on grcWindow thread).");
        return true;
    }

    // Defer claiming until init_swapchain confirms grcWindow
    return false;
}

bool on_init_swapchain(reshade::api::swapchain* swapchain) {
    if (!swapchain) return false;
    reshade::api::device* dev = swapchain->get_device();
    if (!is_supported_d3d11(dev)) return false;

    HWND hwnd = static_cast<HWND>(swapchain->get_hwnd());
    if (!is_game_window(hwnd)) {
        std::lock_guard<std::mutex> lock(g_gate_mutex);
        if (g_ignored_logged.insert(dev).second) {
            log_info("gate: swapchain window is not grcWindow (Web UI / overlay); leaving swapchain untouched.");
        }
        return false;
    }

    std::lock_guard<std::mutex> lock(g_gate_mutex);
    reshade::api::device* cur_dev = g_game_device.load(std::memory_order_acquire);
    if (cur_dev == nullptr) {
        g_game_device.store(dev, std::memory_order_release);
        g_game_swapchain.store(swapchain, std::memory_order_release);
        g_game_swapchain_native.store(swapchain->get_native(), std::memory_order_release);
        log_info("gate: claimed game D3D11 device via swapchain on grcWindow.");
        return true;
    }
    if (cur_dev == dev) {
        g_game_swapchain.store(swapchain, std::memory_order_release);
        g_game_swapchain_native.store(swapchain->get_native(), std::memory_order_release);
        return true;
    }
    return false;
}

void on_destroy_swapchain(reshade::api::swapchain* swapchain, bool resize) {
    if (!swapchain || resize) return;
    std::lock_guard<std::mutex> lock(g_gate_mutex);
    if (g_game_swapchain.load(std::memory_order_acquire) == swapchain) {
        g_game_swapchain.store(nullptr, std::memory_order_release);
        g_game_swapchain_native.store(0, std::memory_order_release);
    }
}

void on_destroy_device(reshade::api::device* dev) {
    std::lock_guard<std::mutex> lock(g_gate_mutex);
    g_ignored_logged.erase(dev);
    if (g_game_device.load(std::memory_order_acquire) == dev) {
        g_game_swapchain.store(nullptr, std::memory_order_release);
        g_game_swapchain_native.store(0, std::memory_order_release);
        g_game_device.store(nullptr, std::memory_order_release);
        log_info("gate: game D3D11 device destroyed; waiting for next grcWindow device.");
    }
}

} // namespace gtav_up::device_gate
