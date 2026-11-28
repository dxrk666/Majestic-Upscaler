#ifdef MAJESTIC_DEV_CAPTURE
#include "frame_capture.h"
#include "backend_taa.h"
#include "generated/depth_copy_cs.h"

#include <cstdio>
#include <fstream>
#include <iomanip>
#include <locale>

namespace gtav_up {

namespace {

uint32_t bytes_per_pixel(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
        case DXGI_FORMAT_R32G32B32A32_TYPELESS:
        case DXGI_FORMAT_R32G32B32A32_FLOAT:
        case DXGI_FORMAT_R32G32B32A32_UINT:
            return 16;
        case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
        case DXGI_FORMAT_R16G16B16A16_UNORM:
            return 8;
        case DXGI_FORMAT_R32_TYPELESS:
        case DXGI_FORMAT_R32_FLOAT:
        case DXGI_FORMAT_R16G16_FLOAT:
        case DXGI_FORMAT_R16G16_TYPELESS:
        case DXGI_FORMAT_R11G11B10_FLOAT:
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        case DXGI_FORMAT_R10G10B10A2_UNORM:
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
            return 4;
        case DXGI_FORMAT_R16_FLOAT:
        case DXGI_FORMAT_R16_UNORM:
        case DXGI_FORMAT_R8G8_UNORM:
            return 2;
        case DXGI_FORMAT_R8_UNORM:
            return 1;
        default:
            return 0;
    }
}

struct BinHeader {
    char     magic[4]; // "MJFR"
    uint32_t width;
    uint32_t height;
    uint32_t dxgi_format;
    uint32_t bpp;
    uint32_t reserved[3];
};
static_assert(sizeof(BinHeader) == 32, "BinHeader must be 32 bytes");

} // namespace

void FrameCapture::request_capture() {
    armed_.store(true, std::memory_order_release);
}

std::string FrameCapture::last_capture_dir() const {
    std::lock_guard<std::mutex> lock(dir_mutex_);
    return last_dir_str_;
}

void FrameCapture::release() {
    armed_.store(false, std::memory_order_release);
    remaining_ = 0;
    frame_idx_ = 0;
    depth_uav_.Reset();
    depth_uav_tex_.Reset();
    cb_copy_.Reset();
    depth_copy_cs_.Reset();
    depth_w_ = depth_h_ = 0;
}

bool FrameCapture::dump_tex_to_bin(
    ID3D11Device* dev, ID3D11DeviceContext* ctx,
    ID3D11Texture2D* src, const std::filesystem::path& out_path) {
    if (!dev || !ctx || !src) return false;

    D3D11_TEXTURE2D_DESC sd{};
    src->GetDesc(&sd);
    const uint32_t bpp = bytes_per_pixel(sd.Format);
    if (bpp == 0 || sd.Width == 0 || sd.Height == 0 || sd.SampleDesc.Count > 1)
        return false;

    D3D11_TEXTURE2D_DESC stg_d{};
    stg_d.Width            = sd.Width;
    stg_d.Height           = sd.Height;
    stg_d.MipLevels        = 1;
    stg_d.ArraySize        = 1;
    stg_d.Format           = sd.Format;
    stg_d.SampleDesc.Count = 1;
    stg_d.Usage            = D3D11_USAGE_STAGING;
    stg_d.CPUAccessFlags   = D3D11_CPU_ACCESS_READ;

    ComPtr<ID3D11Texture2D> stg;
    if (FAILED(dev->CreateTexture2D(&stg_d, nullptr, &stg)) || !stg)
        return false;

    ctx->CopySubresourceRegion(stg.Get(), 0, 0, 0, 0, src, 0, nullptr);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(ctx->Map(stg.Get(), 0, D3D11_MAP_READ, 0, &m)))
        return false;

    std::ofstream f(out_path, std::ios::binary | std::ios::trunc);
    bool ok = f.is_open();
    if (ok) {
        BinHeader hdr{};
        hdr.magic[0]    = 'M'; hdr.magic[1] = 'J'; hdr.magic[2] = 'F'; hdr.magic[3] = 'R';
        hdr.width       = sd.Width;
        hdr.height      = sd.Height;
        hdr.dxgi_format = static_cast<uint32_t>(sd.Format);
        hdr.bpp         = bpp;
        f.write(reinterpret_cast<const char*>(&hdr), sizeof(hdr));
        const size_t row_bytes = static_cast<size_t>(sd.Width) * bpp;
        const auto* base = static_cast<const uint8_t*>(m.pData);
        for (uint32_t y = 0; y < sd.Height; ++y) {
            f.write(reinterpret_cast<const char*>(base + static_cast<size_t>(y) * m.RowPitch),
                    static_cast<std::streamsize>(row_bytes));
        }
        ok = f.good();
    }
    ctx->Unmap(stg.Get(), 0);
    return ok;
}

bool FrameCapture::dump_depth_srv_to_bin(
    ID3D11Device* dev, ID3D11DeviceContext* ctx,
    ID3D11ShaderResourceView* srv, uint32_t w, uint32_t h,
    const std::filesystem::path& out_path) {
    if (!dev || !ctx || !srv || w == 0 || h == 0) return false;

    if (!depth_copy_cs_) {
        if (FAILED(dev->CreateComputeShader(g_DepthCopyCS, sizeof(g_DepthCopyCS), nullptr, &depth_copy_cs_)))
            return false;
    }
    if (!cb_copy_) {
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth      = 16;
        bd.Usage          = D3D11_USAGE_DYNAMIC;
        bd.BindFlags      = D3D11_BIND_CONSTANT_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(dev->CreateBuffer(&bd, nullptr, &cb_copy_)))
            return false;
    }
    if (!depth_uav_tex_ || depth_w_ != w || depth_h_ != h) {
        depth_uav_.Reset();
        depth_uav_tex_.Reset();
        D3D11_TEXTURE2D_DESC td{};
        td.Width            = w;
        td.Height           = h;
        td.MipLevels        = 1;
        td.ArraySize        = 1;
        td.Format           = DXGI_FORMAT_R32_FLOAT;
        td.SampleDesc.Count = 1;
        td.Usage            = D3D11_USAGE_DEFAULT;
        td.BindFlags        = D3D11_BIND_UNORDERED_ACCESS;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &depth_uav_tex_)) ||
            FAILED(dev->CreateUnorderedAccessView(depth_uav_tex_.Get(), nullptr, &depth_uav_))) {
            depth_uav_.Reset();
            depth_uav_tex_.Reset();
            return false;
        }
        depth_w_ = w;
        depth_h_ = h;
    }

    D3D11_MAPPED_SUBRESOURCE m{};
    if (SUCCEEDED(ctx->Map(cb_copy_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        auto* u = static_cast<uint32_t*>(m.pData);
        u[0] = w; u[1] = h; u[2] = 0; u[3] = 0;
        ctx->Unmap(cb_copy_.Get(), 0);
    }

    {
        D3D11StateGuard guard(ctx);
        ID3D11Buffer* cbs[] = { cb_copy_.Get() };
        ID3D11ShaderResourceView* srvs[] = { srv };
        ID3D11UnorderedAccessView* uavs[] = { depth_uav_.Get() };
        ctx->CSSetShader(depth_copy_cs_.Get(), nullptr, 0);
        ctx->CSSetConstantBuffers(0, 1, cbs);
        ctx->CSSetShaderResources(0, 1, srvs);
        ctx->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
        ctx->Dispatch((w + 7) / 8, (h + 7) / 8, 1);
    }

    return dump_tex_to_bin(dev, ctx, depth_uav_tex_.Get(), out_path);
}

bool FrameCapture::read_exposure_rgba(
    ID3D11Device* dev, ID3D11DeviceContext* ctx,
    ID3D11Texture2D* exp_tex, float out_rgba[4]) {
    out_rgba[0] = out_rgba[1] = out_rgba[2] = out_rgba[3] = -1.0f;
    if (!dev || !ctx || !exp_tex) return false;
    D3D11_TEXTURE2D_DESC sd{};
    exp_tex->GetDesc(&sd);
    if (sd.Format != DXGI_FORMAT_R32G32B32A32_FLOAT || sd.Width == 0 || sd.Height == 0)
        return false;

    D3D11_TEXTURE2D_DESC stg_d{};
    stg_d.Width = sd.Width; stg_d.Height = sd.Height;
    stg_d.MipLevels = 1; stg_d.ArraySize = 1;
    stg_d.Format = sd.Format; stg_d.SampleDesc.Count = 1;
    stg_d.Usage = D3D11_USAGE_STAGING; stg_d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> stg;
    if (FAILED(dev->CreateTexture2D(&stg_d, nullptr, &stg)) || !stg) return false;

    ctx->CopySubresourceRegion(stg.Get(), 0, 0, 0, 0, exp_tex, 0, nullptr);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(ctx->Map(stg.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
    std::memcpy(out_rgba, m.pData, 16);
    ctx->Unmap(stg.Get(), 0);
    return true;
}

bool FrameCapture::capture_frame(
    ID3D11Device* dev,
    ID3D11DeviceContext* ctx,
    ID3D11Texture2D* input_color,
    ID3D11Texture2D* output_color,
    ID3D11ShaderResourceView* depth_srv,
    ID3D11ShaderResourceView* post_alpha_depth_srv,
    ID3D11Texture2D* motion_tex,
    ID3D11Texture2D* exposure_tex,
    uint32_t render_w, uint32_t render_h,
    uint32_t out_w, uint32_t out_h,
    AAMode active_backend,
    const CameraTracker& cam,
    const Config& cfg,
    float frame_time_ms,
    bool reset) {

    if (remaining_ == 0) {
        if (!armed_.exchange(false, std::memory_order_acq_rel))
            return false;

        SYSTEMTIME st{};
        GetLocalTime(&st);
        wchar_t folder[64];
        std::swprintf(folder, 64, L"cap_%04u%02u%02u_%02u%02u%02u",
                      st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
        const std::filesystem::path base_dir = output_root_.empty()
            ? (std::filesystem::current_path() / L"majestic_captures")
            : output_root_;
        cur_dir_ = base_dir / folder;
        std::error_code ec;
        std::filesystem::create_directories(cur_dir_, ec);
        if (ec) {
            log_warn("capture: failed to create capture folder " + base_dir.string());
            return false;
        }
        remaining_ = kSequenceLength;
        frame_idx_ = 0;
        log_info("capture: started 4-frame raw HDR/Depth/MV capture -> " + cur_dir_.string());
    }

    const uint32_t idx = frame_idx_;
    char prefix[32];
    std::snprintf(prefix, sizeof(prefix), "frame_%u_", idx);
    const std::string pfx(prefix);

    dump_tex_to_bin(dev, ctx, input_color,  cur_dir_ / (pfx + "input_color.bin"));
    dump_tex_to_bin(dev, ctx, output_color, cur_dir_ / (pfx + "output_color.bin"));
    dump_tex_to_bin(dev, ctx, motion_tex,   cur_dir_ / (pfx + "mv.bin"));
    dump_depth_srv_to_bin(dev, ctx, depth_srv, render_w, render_h, cur_dir_ / (pfx + "depth.bin"));
    if (post_alpha_depth_srv && post_alpha_depth_srv != depth_srv) {
        dump_depth_srv_to_bin(dev, ctx, post_alpha_depth_srv, render_w, render_h, cur_dir_ / (pfx + "post_depth.bin"));
    }

    float exp_rgba[4] = { -1.0f, -1.0f, -1.0f, -1.0f };
    const bool has_exp = read_exposure_rgba(dev, ctx, exposure_tex, exp_rgba);

    D3D11_TEXTURE2D_DESC in_desc{};
    if (input_color) input_color->GetDesc(&in_desc);

    std::ofstream mf(cur_dir_ / (pfx + "meta.txt"), std::ios::trunc);
    if (mf.is_open()) {
        mf.imbue(std::locale::classic());
        mf << std::setprecision(9)
           << "frame=" << idx << "\n"
           << "render_w=" << render_w << "\n"
           << "render_h=" << render_h << "\n"
           << "out_w=" << out_w << "\n"
           << "out_h=" << out_h << "\n"
           << "color_fmt=" << static_cast<uint32_t>(in_desc.Format) << "\n"
           << "active_backend=" << static_cast<int>(active_backend) << "\n"
           << "dlss_preset=" << static_cast<int>(cfg.dlss_preset) << "\n"
           << "dlss_game_exposure=" << (cfg.dlss_game_exposure ? 1 : 0) << "\n"
           << "sharpness=" << cfg.active_sharpness() << "\n"
           << "lod_bias=" << cfg.active_lod_bias() << "\n"
           << "glass_depth=" << (cfg.glass_depth ? 1 : 0) << "\n"
           << "vehicle_mv=" << (cfg.vehicle_mv ? 1 : 0) << "\n"
           << "reactive_mask=" << (cfg.reactive_mask ? 1 : 0) << "\n"
           << "reset=" << (reset ? 1 : 0) << "\n"
           << "frame_time_ms=" << frame_time_ms << "\n"
           << "jitter_px_x=" << cam.jitter_px_x() << "\n"
           << "jitter_px_y=" << cam.jitter_px_y() << "\n"
           << "prev_jitter_px_x=" << cam.prev_jitter_px_x() << "\n"
           << "prev_jitter_px_y=" << cam.prev_jitter_px_y() << "\n"
           << "moving_objects=" << cam.last_moving_objects() << "\n"
           << "has_exposure=" << (has_exp ? 1 : 0) << "\n"
           << "exposure_r=" << exp_rgba[0] << "\n"
           << "exposure_g=" << exp_rgba[1] << "\n"
           << "exposure_b=" << exp_rgba[2] << "\n"
           << "exposure_a=" << exp_rgba[3] << "\n"
           << "cam_pos=" << cam.current().cam_pos[0] << "," << cam.current().cam_pos[1] << "," << cam.current().cam_pos[2] << "\n"
           << "near_plane=" << cam.current().near_plane << "\n"
           << "far_plane=" << cam.current().far_plane << "\n"
           << "fov_y_rad=" << cam.current().fov_y_rad << "\n";
        mf << "cur_vp=";
        for (int i = 0; i < 16; ++i) mf << (i ? "," : "") << cam.current().view_proj.m[i];
        mf << "\nprev_vp=";
        for (int i = 0; i < 16; ++i) mf << (i ? "," : "") << cam.previous().view_proj.m[i];
        mf << "\n";
    }

    frame_idx_++;
    remaining_--;
    if (remaining_ == 0) {
        {
            std::lock_guard<std::mutex> lock(dir_mutex_);
            last_dir_str_ = cur_dir_.string();
        }
        depth_uav_.Reset();
        depth_uav_tex_.Reset();
        depth_w_ = depth_h_ = 0;
        log_info("capture: finished 4-frame capture -> " + cur_dir_.string());
        return true;
    }
    return false;
}

} // namespace gtav_up
#endif
