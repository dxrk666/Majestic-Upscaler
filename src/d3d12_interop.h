#pragma once
#include "common.h"

namespace gtav_up {

struct SharedTexture {
    ComPtr<ID3D11Texture2D>           d3d11;
    ComPtr<ID3D11ShaderResourceView>  srv11;
    ComPtr<ID3D11UnorderedAccessView> uav11;
    ComPtr<ID3D12Resource>            d3d12;
    uint32_t                          width  = 0;
    uint32_t                          height = 0;
    DXGI_FORMAT                       format = DXGI_FORMAT_UNKNOWN;

    void reset() {
        d3d12.Reset();
        uav11.Reset();
        srv11.Reset();
        d3d11.Reset();
        width = height = 0;
        format = DXGI_FORMAT_UNKNOWN;
    }
};

class D3D12Interop {
public:
    D3D12Interop() = default;
    ~D3D12Interop() { shutdown(); }
    D3D12Interop(const D3D12Interop&) = delete;
    D3D12Interop& operator=(const D3D12Interop&) = delete;

    bool init(ID3D11Device* dev11, ID3D11DeviceContext* ctx11);
    void shutdown();

    bool is_ready() const { return ready_; }
    bool has_state() const {
        return ready_ || init_failed_ || dev12_ != nullptr || d3d12_mod_ != nullptr || fence_event_ != nullptr;
    }
    const std::string& last_error() const { return last_error_; }

    ID3D12Device*              device12() const { return dev12_.Get(); }
    ID3D12CommandQueue*        queue12()  const { return queue12_.Get(); }
    ID3D12GraphicsCommandList* cmdlist12() const { return cmdlist12_.Get(); }

    bool create_shared_texture(
        uint32_t width, uint32_t height, DXGI_FORMAT format,
        bool allow_uav, SharedTexture& out);

    // Prepare command allocator & open command list for D3D12 recording
    bool begin_d3d12_work(ID3D11DeviceContext* ctx11);

    // Abort an opened command list without executing or signaling fences
    void abort_d3d12_work();

    // Synchronize D3D11->D3D12, execute D3D12 command list, and make D3D11 wait for D3D12 output
    bool end_d3d12_work(ID3D11DeviceContext* ctx11);

    // Wait for GPU idle on D3D12 queue (before destroying resources/contexts)
    void wait_idle();

private:
    void cleanup_objects();
    void mark_device_removed(const char* reason);
    bool check_device_removed();
    bool wait_for_fence(uint64_t target, DWORD timeout_ms);

    bool ready_        = false;
    bool init_failed_  = false;
    bool cmdlist_open_ = false;
    std::string last_error_;

    HMODULE d3d12_mod_ = nullptr;
    ComPtr<ID3D11Device5>             dev11_5_;
    ComPtr<ID3D11DeviceContext4>      ctx11_4_;
    ComPtr<ID3D12Device>              dev12_;
    ComPtr<ID3D12CommandQueue>        queue12_;
    static constexpr uint32_t kFrameRing = 3;
    ComPtr<ID3D12CommandAllocator>    alloc12_[kFrameRing];
    uint64_t                          alloc_fence_[kFrameRing] = {};
    uint32_t                          alloc_idx_ = 0;
    ComPtr<ID3D12GraphicsCommandList> cmdlist12_;

    ComPtr<ID3D11Fence> fence11_;
    ComPtr<ID3D12Fence> fence12_;
    HANDLE              fence_event_ = nullptr;
    uint64_t            fence_value_ = 0;
};

} // namespace gtav_up
