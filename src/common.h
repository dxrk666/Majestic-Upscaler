#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <Windows.h>
#include <d3d11.h>
#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#define ImTextureID ImU64
#include <imgui.h>
#include <reshade.hpp>

using Microsoft::WRL::ComPtr;

namespace gtav_up {

inline void log_info(const std::string& msg) {
    reshade::log::message(reshade::log::level::info, msg.c_str());
}

inline void log_warn(const std::string& msg) {
    reshade::log::message(reshade::log::level::warning, msg.c_str());
}

inline void log_error(const std::string& msg) {
    reshade::log::message(reshade::log::level::error, msg.c_str());
}

constexpr std::array<uint32_t, 256> make_crc32_table() noexcept {
    std::array<uint32_t, 256> t{};
    uint32_t idx = 0;
    for (uint32_t& slot : t) {
        uint32_t c = idx++;
        for (int k = 0; k < 8; ++k)
            c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        slot = c;
    }
    return t;
}

// Standard IEEE 802.3 CRC32 (0xEDB88320) for DXBC shader bytecode hashing
inline uint32_t compute_crc32(const uint8_t* data, size_t size) {
    static constexpr auto table = make_crc32_table();

    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < size; ++i)
        crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

// Halton low-discrepancy sequence (1-based index)
inline double halton(uint32_t index, uint32_t base) {
    double f = 1.0;
    double r = 0.0;
    while (index > 0) {
        f /= static_cast<double>(base);
        r += f * static_cast<double>(index % base);
        index /= base;
    }
    return r;
}

// 4x4 matrix math (double precision for numerical stability in GTA V large world coordinates)
struct Mat4d {
    double m[16] = {};

    static Mat4d from_float(const float* src) {
        Mat4d r;
        for (int i = 0; i < 16; ++i) r.m[i] = static_cast<double>(src[i]);
        return r;
    }

    void to_float(float* dst) const {
        for (int i = 0; i < 16; ++i) dst[i] = static_cast<float>(m[i]);
    }

    double& at(int r, int c) { return m[r * 4 + c]; }
    double  at(int r, int c) const { return m[r * 4 + c]; }
};

inline Mat4d mul_mat4(const Mat4d& a, const Mat4d& b) {
    Mat4d out;
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            double s = 0.0;
            for (int k = 0; k < 4; ++k) s += a.at(r, k) * b.at(k, c);
            out.at(r, c) = s;
        }
    }
    return out;
}

// Gauss-Jordan 4x4 matrix inversion with partial pivoting
inline bool invert_mat4(const Mat4d& in, Mat4d& out) {
    double aug[4][8];
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            double v = in.at(r, c);
            if (!std::isfinite(v)) return false;
            aug[r][c] = v;
            aug[r][c + 4] = (r == c) ? 1.0 : 0.0;
        }
    }
    for (int col = 0; col < 4; ++col) {
        int pivot = col;
        double maxv = std::fabs(aug[col][col]);
        for (int r = col + 1; r < 4; ++r) {
            double v = std::fabs(aug[r][col]);
            if (v > maxv) { maxv = v; pivot = r; }
        }
        if (!(maxv >= 1e-12) || !std::isfinite(maxv)) return false;
        if (pivot != col) {
            for (int k = 0; k < 8; ++k) std::swap(aug[col][k], aug[pivot][k]);
        }
        double inv_diag = 1.0 / aug[col][col];
        for (int k = 0; k < 8; ++k) aug[col][k] *= inv_diag;
        for (int r = 0; r < 4; ++r) {
            if (r == col) continue;
            double factor = aug[r][col];
            for (int k = 0; k < 8; ++k) aug[r][k] -= factor * aug[col][k];
        }
    }
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            double v = aug[r][c + 4];
            if (!std::isfinite(v)) return false;
            out.at(r, c) = v;
        }
    }
    return true;
}

inline double det3x3(const Mat4d& m) {
    return m.at(0,0) * (m.at(1,1) * m.at(2,2) - m.at(1,2) * m.at(2,1))
         - m.at(0,1) * (m.at(1,0) * m.at(2,2) - m.at(1,2) * m.at(2,0))
         + m.at(0,2) * (m.at(1,0) * m.at(2,1) - m.at(1,1) * m.at(2,0));
}

inline std::filesystem::path get_addon_directory(HMODULE hmod) {
    wchar_t buf[1024] = {};
    DWORD len = GetModuleFileNameW(hmod, buf, 1024);
    if (len > 0 && len < 1024) {
        return std::filesystem::path(buf).parent_path();
    }
    return std::filesystem::current_path();
}

// Re-entrancy guard shared between UpscalerEngine::on_draw and BackendTAA direct-to-RTV Draw(3, 0)
inline bool& tls_upscale_draw_flag() noexcept {
    static thread_local bool active = false;
    return active;
}

struct ScopedUpscaleDrawGuard {
    bool prev;
    ScopedUpscaleDrawGuard() noexcept : prev(tls_upscale_draw_flag()) { tls_upscale_draw_flag() = true; }
    ~ScopedUpscaleDrawGuard() noexcept { tls_upscale_draw_flag() = prev; }
    ScopedUpscaleDrawGuard(const ScopedUpscaleDrawGuard&) = delete;
    ScopedUpscaleDrawGuard& operator=(const ScopedUpscaleDrawGuard&) = delete;
};

} // namespace gtav_up
