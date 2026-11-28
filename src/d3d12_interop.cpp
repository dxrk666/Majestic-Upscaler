#include "d3d12_interop.h"

namespace gtav_up {

using PFN_D3D12CreateDevice = HRESULT(WINAPI*)(IUnknown*, D3D_FEATURE_LEVEL, REFIID, void**);

bool D3D12Interop::init(ID3D11Device* dev11, ID3D11DeviceContext* ctx11) {
    if (ready_) return true;
    if (init_failed_) return false;
    last_error_.clear();

    auto fail = [&](const char* msg) -> bool {
        last_error_ = msg;
        cleanup_objects();
        init_failed_ = true;
        return false;
    };

    if (!dev11 || !ctx11)
        return fail("null D3D11 device/context");

    if (FAILED(dev11->QueryInterface(IID_PPV_ARGS(&dev11_5_))))
        return fail("ID3D11Device5 unavailable (requires Windows 10 1709+)");
    if (FAILED(ctx11->QueryInterface(IID_PPV_ARGS(&ctx11_4_))))
        return fail("ID3D11DeviceContext4 unavailable");

    // Resolve the exact DXGI adapter of the game's D3D11 device
    ComPtr<IDXGIDevice> dxgi_dev;
    ComPtr<IDXGIAdapter> adapter;
    if (FAILED(dev11->QueryInterface(IID_PPV_ARGS(&dxgi_dev))) ||
        FAILED(dxgi_dev->GetAdapter(&adapter)))
        return fail("failed to query game DXGI adapter");

    if (!d3d12_mod_) {
        d3d12_mod_ = LoadLibraryExW(L"d3d12.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!d3d12_mod_)
            return fail("d3d12.dll could not be loaded");
    }

    auto pCreateDevice = reinterpret_cast<PFN_D3D12CreateDevice>(GetProcAddress(d3d12_mod_, "D3D12CreateDevice"));
    if (!pCreateDevice)
        return fail("D3D12CreateDevice not found");

    HRESULT hr = pCreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&dev12_));
    if (FAILED(hr)) {
        hr = pCreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev12_));
        if (FAILED(hr))
            return fail("D3D12CreateDevice failed");
    }

    D3D12_COMMAND_QUEUE_DESC qdesc{};
    qdesc.Type     = D3D12_COMMAND_LIST_TYPE_DIRECT;
    qdesc.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
    if (FAILED(dev12_->CreateCommandQueue(&qdesc, IID_PPV_ARGS(&queue12_))))
        return fail("CreateCommandQueue failed");

    for (uint32_t i = 0; i < kFrameRing; ++i) {
        if (FAILED(dev12_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc12_[i]))))
            return fail("CreateCommandAllocator failed");
        alloc_fence_[i] = 0;
    }
    alloc_idx_ = 0;

    if (FAILED(dev12_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc12_[0].Get(), nullptr, IID_PPV_ARGS(&cmdlist12_))))
        return fail("CreateCommandList failed");
    cmdlist12_->Close();
    cmdlist_open_ = false;

    // Shared fence between D3D11 and D3D12
    if (FAILED(dev11_5_->CreateFence(0, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS(&fence11_))))
        return fail("ID3D11Device5::CreateFence(SHARED) failed");

    HANDLE fence_handle = nullptr;
    if (FAILED(fence11_->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &fence_handle)))
        return fail("ID3D11Fence::CreateSharedHandle failed");

    hr = dev12_->OpenSharedHandle(fence_handle, IID_PPV_ARGS(&fence12_));
    CloseHandle(fence_handle);
    if (FAILED(hr))
        return fail("ID3D12Device::OpenSharedHandle(fence) failed");

    fence_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!fence_event_)
        return fail("CreateEventW failed");

    ready_ = true;
    log_info("D3D12 interop sidecar initialized on game adapter.");
    return true;
}

void D3D12Interop::mark_device_removed(const char* reason) {
    if (ready_) {
        last_error_ = reason ? reason : "D3D12 device removed";
        log_warn("d3d12_interop: " + last_error_);
    }
    if (cmdlist_open_ && cmdlist12_) {
        cmdlist12_->Close();
        cmdlist_open_ = false;
    }
    ready_       = false;
    init_failed_ = true;
}

bool D3D12Interop::check_device_removed() {
    if (!dev12_) return true;
    HRESULT hr = dev12_->GetDeviceRemovedReason();
    if (FAILED(hr)) {
        mark_device_removed("D3D12 device removed (TDR)");
        return true;
    }
    return false;
}

bool D3D12Interop::wait_for_fence(uint64_t target, DWORD timeout_ms) {
    if (!fence12_ || !fence_event_) return false;
    uint64_t completed = fence12_->GetCompletedValue();
    if (completed == UINT64_MAX) {
        mark_device_removed("D3D12 fence signaled device removed (UINT64_MAX)");
        return false;
    }
    if (completed >= target) return true;

    const ULONGLONG deadline = GetTickCount64() + timeout_ms;
    while (completed < target) {
        ResetEvent(fence_event_);
        completed = fence12_->GetCompletedValue();
        if (completed == UINT64_MAX) {
            mark_device_removed("D3D12 fence signaled device removed (UINT64_MAX)");
            return false;
        }
        if (completed >= target) return true;

        if (FAILED(fence12_->SetEventOnCompletion(target, fence_event_))) {
            check_device_removed();
            return false;
        }

        const ULONGLONG now = GetTickCount64();
        const DWORD wait_ms = (now < deadline) ? static_cast<DWORD>(deadline - now) : 0u;
        const DWORD wr = WaitForSingleObject(fence_event_, wait_ms);

        completed = fence12_->GetCompletedValue();
        if (completed == UINT64_MAX) {
            mark_device_removed("D3D12 fence signaled device removed (UINT64_MAX)");
            return false;
        }
        if (completed >= target) return true;

        if (wr == WAIT_TIMEOUT || wr == WAIT_FAILED || GetTickCount64() >= deadline) {
            check_device_removed();
            return false;
        }
    }
    return true;
}

void D3D12Interop::cleanup_objects() {
    if (ready_) {
        wait_idle();
    }
    if (cmdlist_open_ && cmdlist12_) {
        cmdlist12_->Close();
        cmdlist_open_ = false;
    }
    if (fence_event_) {
        CloseHandle(fence_event_);
        fence_event_ = nullptr;
    }
    fence12_.Reset();
    fence11_.Reset();
    fence_value_ = 0;
    cmdlist12_.Reset();
    for (uint32_t i = 0; i < kFrameRing; ++i) {
        alloc12_[i].Reset();
        alloc_fence_[i] = 0;
    }
    alloc_idx_ = 0;
    queue12_.Reset();
    dev12_.Reset();
    ctx11_4_.Reset();
    dev11_5_.Reset();
    if (d3d12_mod_) {
        FreeLibrary(d3d12_mod_);
        d3d12_mod_ = nullptr;
    }
    ready_ = false;
}

void D3D12Interop::shutdown() {
    cleanup_objects();
    init_failed_ = false;
}

bool D3D12Interop::create_shared_texture(
    uint32_t width, uint32_t height, DXGI_FORMAT format,
    bool allow_uav, SharedTexture& out) {
    out.reset();
    if (!ready_ || width == 0 || height == 0) return false;

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width            = width;
    desc.Height           = height;
    desc.MipLevels        = 1;
    desc.ArraySize        = 1;
    desc.Format           = format;
    desc.SampleDesc.Count = 1;
    desc.Usage            = D3D11_USAGE_DEFAULT;
    desc.BindFlags        = D3D11_BIND_SHADER_RESOURCE | (allow_uav ? D3D11_BIND_UNORDERED_ACCESS : 0);
    desc.MiscFlags        = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;

    if (FAILED(dev11_5_->CreateTexture2D(&desc, nullptr, &out.d3d11)))
        return false;

    ComPtr<IDXGIResource1> res1;
    if (FAILED(out.d3d11.As(&res1))) {
        out.reset();
        return false;
    }

    HANDLE nt_handle = nullptr;
    if (FAILED(res1->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &nt_handle))) {
        out.reset();
        return false;
    }

    HRESULT hr = dev12_->OpenSharedHandle(nt_handle, IID_PPV_ARGS(&out.d3d12));
    CloseHandle(nt_handle);
    if (FAILED(hr)) {
        out.reset();
        return false;
    }

    // Create SRV/UAV on D3D11 side
    if (FAILED(dev11_5_->CreateShaderResourceView(out.d3d11.Get(), nullptr, &out.srv11))) {
        out.reset();
        return false;
    }
    if (allow_uav) {
        if (FAILED(dev11_5_->CreateUnorderedAccessView(out.d3d11.Get(), nullptr, &out.uav11))) {
            out.reset();
            return false;
        }
    }

    out.width  = width;
    out.height = height;
    out.format = format;
    return true;
}

bool D3D12Interop::begin_d3d12_work(ID3D11DeviceContext* ctx11) {
    if (!ready_) return false;
    (void)ctx11;
    if (check_device_removed()) return false;

    if (cmdlist_open_ && cmdlist12_) {
        cmdlist12_->Close();
        cmdlist_open_ = false;
    }

    // Triple-buffered allocator ring: wait strictly until GPU finishes the slot from 3 frames ago.
    // Abort cleanly on timeout/device-removed rather than calling alloc->Reset() on an active GPU allocator.
    const uint64_t slot_fence = alloc_fence_[alloc_idx_];
    if (slot_fence > 0 && !wait_for_fence(slot_fence, 2000)) {
        return false;
    }

    auto* alloc = alloc12_[alloc_idx_].Get();
    if (FAILED(alloc->Reset())) {
        check_device_removed();
        return false;
    }
    if (FAILED(cmdlist12_->Reset(alloc, nullptr))) {
        check_device_removed();
        return false;
    }
    cmdlist_open_ = true;
    return true;
}

void D3D12Interop::abort_d3d12_work() {
    if (cmdlist_open_ && cmdlist12_) {
        cmdlist12_->Close();
        cmdlist_open_ = false;
    }
}

bool D3D12Interop::end_d3d12_work(ID3D11DeviceContext* ctx11) {
    if (!ready_ || !cmdlist_open_) return false;
    (void)ctx11;

    HRESULT close_hr = cmdlist12_->Close();
    cmdlist_open_ = false;
    if (FAILED(close_hr)) {
        check_device_removed();
        return false;
    }

    // Synchronize D3D11 -> D3D12 right before ExecuteCommandLists so aborted/failed dispatches never leave dangling signals
    const uint64_t in_sig = ++fence_value_;
    if (FAILED(ctx11_4_->Signal(fence11_.Get(), in_sig))) {
        check_device_removed();
        return false;
    }
    ctx11_4_->Flush();
    if (FAILED(queue12_->Wait(fence12_.Get(), in_sig))) {
        check_device_removed();
        return false;
    }

    ID3D12CommandList* lists[] = { cmdlist12_.Get() };
    queue12_->ExecuteCommandLists(1, lists);

    // Signal from D3D12 that shared output is ready
    const uint64_t out_sig = ++fence_value_;
    if (FAILED(queue12_->Signal(fence12_.Get(), out_sig))) {
        mark_device_removed("D3D12 queue Signal failed after ExecuteCommandLists");
        return false;
    }
    alloc_fence_[alloc_idx_] = out_sig;
    alloc_idx_ = (alloc_idx_ + 1) % kFrameRing;

    // Make D3D11 context wait for D3D12 on GPU before reading output (no CPU stall)
    if (FAILED(ctx11_4_->Wait(fence11_.Get(), out_sig))) {
        check_device_removed();
        return false;
    }
    return true;
}

void D3D12Interop::wait_idle() {
    if (!ready_ || !queue12_ || !fence12_ || !fence_event_) return;
    if (fence12_->GetCompletedValue() == UINT64_MAX) {
        mark_device_removed("D3D12 device removed during wait_idle");
        return;
    }
    const uint64_t sig = ++fence_value_;
    if (SUCCEEDED(queue12_->Signal(fence12_.Get(), sig))) {
        wait_for_fence(sig, 2000);
    } else {
        check_device_removed();
    }
}

} // namespace gtav_up
