#pragma once
// Minimal, ABI-exact AMD FidelityFX API 1.x (FSR 3.1) C interface for amd_fidelityfx_dx12.dll.

#include <d3d12.h>
#include <cstdint>

extern "C" {

typedef void*    ffxContext;
typedef uint32_t ffxReturnCode_t;

static constexpr ffxReturnCode_t FFX_API_RETURN_OK = 0;

struct ffxApiHeader {
    uint64_t      type;
    ffxApiHeader* pNext;
};

struct ffxAllocationCallbacks {
    void* pUserData;
    void* (*alloc)(void* pUserData, uint64_t size);
    void  (*dealloc)(void* pUserData, void* pData);
};

typedef void (*ffxApiMessage)(uint32_t type, const wchar_t* message);

struct ffxApiDimensions2D {
    uint32_t width;
    uint32_t height;
};

struct ffxApiFloatCoords2D {
    float x;
    float y;
};

enum FfxApiResourceState : uint32_t {
    FFX_API_RESOURCE_STATE_COMMON           = 1 << 0,
    FFX_API_RESOURCE_STATE_UNORDERED_ACCESS = 1 << 1,
    FFX_API_RESOURCE_STATE_COMPUTE_READ     = 1 << 2,
    FFX_API_RESOURCE_STATE_PIXEL_READ       = 1 << 3,
    FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ = (1 << 2) | (1 << 3),
    FFX_API_RESOURCE_STATE_COPY_SRC         = 1 << 4,
    FFX_API_RESOURCE_STATE_COPY_DEST        = 1 << 5,
    FFX_API_RESOURCE_STATE_GENERIC_READ     = (1 << 4) | (1 << 2),
    FFX_API_RESOURCE_STATE_RENDER_TARGET    = 1 << 7,
};

enum FfxApiSurfaceFormat : uint32_t {
    FFX_API_SURFACE_FORMAT_UNKNOWN              = 0,
    FFX_API_SURFACE_FORMAT_R32G32B32A32_TYPELESS = 1,
    FFX_API_SURFACE_FORMAT_R32G32B32A32_UINT    = 2,
    FFX_API_SURFACE_FORMAT_R32G32B32A32_FLOAT   = 3,
    FFX_API_SURFACE_FORMAT_R16G16B16A16_FLOAT   = 4,
    FFX_API_SURFACE_FORMAT_R32G32B32_FLOAT      = 5,
    FFX_API_SURFACE_FORMAT_R32G32_FLOAT         = 6,
    FFX_API_SURFACE_FORMAT_R8_UINT              = 7,
    FFX_API_SURFACE_FORMAT_R32_UINT             = 8,
    FFX_API_SURFACE_FORMAT_R10G10B10A2_UNORM    = 9,
    FFX_API_SURFACE_FORMAT_R8G8B8A8_TYPELESS    = 10,
    FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM       = 11,
    FFX_API_SURFACE_FORMAT_R8G8B8A8_SNORM       = 12,
    FFX_API_SURFACE_FORMAT_R8G8B8A8_SRGB        = 13,
    FFX_API_SURFACE_FORMAT_B8G8R8A8_TYPELESS    = 14,
    FFX_API_SURFACE_FORMAT_B8G8R8A8_UNORM       = 15,
    FFX_API_SURFACE_FORMAT_B8G8R8A8_SRGB        = 16,
    FFX_API_SURFACE_FORMAT_R11G11B10_FLOAT      = 17,
    FFX_API_SURFACE_FORMAT_R32_FLOAT            = 18,
    FFX_API_SURFACE_FORMAT_R16G16_FLOAT         = 19,
    FFX_API_SURFACE_FORMAT_R16G16_UINT          = 20,
    FFX_API_SURFACE_FORMAT_R16G16_SINT          = 21,
    FFX_API_SURFACE_FORMAT_R16_FLOAT            = 22,
    FFX_API_SURFACE_FORMAT_R16_UINT             = 23,
    FFX_API_SURFACE_FORMAT_R16_UNORM            = 24,
    FFX_API_SURFACE_FORMAT_R16_SNORM            = 25,
    FFX_API_SURFACE_FORMAT_R8_UNORM             = 26,
    FFX_API_SURFACE_FORMAT_R8G8_UNORM           = 27,
    FFX_API_SURFACE_FORMAT_R8G8_UINT            = 28,
    FFX_API_SURFACE_FORMAT_R32_TYPELESS         = 29,
    FFX_API_SURFACE_FORMAT_R16G16B16A16_TYPELESS = 30,
};

enum FfxApiResourceUsage : uint32_t {
    FFX_API_RESOURCE_USAGE_READ_ONLY  = 0,
    FFX_API_RESOURCE_USAGE_RENDERTARGET = 1 << 0,
    FFX_API_RESOURCE_USAGE_UAV        = 1 << 1,
    FFX_API_RESOURCE_USAGE_DEPTHTARGET = 1 << 2,
};

enum FfxApiResourceType : uint32_t {
    FFX_API_RESOURCE_TYPE_BUFFER    = 0,
    FFX_API_RESOURCE_TYPE_TEXTURE1D = 1,
    FFX_API_RESOURCE_TYPE_TEXTURE2D = 2,
    FFX_API_RESOURCE_TYPE_TEXTURE3D = 4,
};

struct ffxApiResourceDescription {
    uint32_t type;
    uint32_t format;
    uint32_t width;
    uint32_t height;
    uint32_t depth;
    uint32_t mipCount;
    uint32_t flags;
    uint32_t usage;
};

struct ffxApiResource {
    void*                     resource;
    ffxApiResourceDescription description;
    uint32_t                  state;
};

// Backend DX12 struct
static constexpr uint64_t FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12 = 0x00000002ull;

struct ffxCreateBackendDX12Desc {
    ffxApiHeader  header;
    ID3D12Device* device;
};

// Upscale structs (FSR 3.1: FFX SDK 1.1.x uses 0x00010007 for KEYVALUE; SDK 2.x fallback 0x00010008)
static constexpr uint64_t FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE         = 0x00010000ull;
static constexpr uint64_t FFX_API_DISPATCH_DESC_TYPE_UPSCALE               = 0x00010001ull;
static constexpr uint64_t FFX_API_CONFIGURE_DESC_TYPE_UPSCALE_KEYVALUE     = 0x00010007ull;
static constexpr uint64_t FFX_API_CONFIGURE_DESC_TYPE_UPSCALE_KEYVALUE_V2  = 0x00010008ull;

enum FfxApiCreateContextUpscaleFlags : uint32_t {
    FFX_UPSCALE_ENABLE_HIGH_DYNAMIC_RANGE            = 1 << 0,
    FFX_UPSCALE_ENABLE_DISPLAY_RESOLUTION_MOTION_VECTORS = 1 << 1,
    FFX_UPSCALE_ENABLE_MOTION_VECTORS_JITTER_CANCELLATION = 1 << 2,
    FFX_UPSCALE_ENABLE_DEPTH_INVERTED                = 1 << 3,
    FFX_UPSCALE_ENABLE_DEPTH_INFINITE                = 1 << 4,
    FFX_UPSCALE_ENABLE_AUTO_EXPOSURE                 = 1 << 5,
    FFX_UPSCALE_ENABLE_DYNAMIC_RESOLUTION            = 1 << 6,
};

enum FfxApiUpscaleConfigureKey : uint64_t {
    FFX_API_CONFIGURE_UPSCALE_KEY_FVELOCITYFACTOR               = 0,
    FFX_API_CONFIGURE_UPSCALE_KEY_FREACTIVENESSFACTOR           = 1,
    FFX_API_CONFIGURE_UPSCALE_KEY_FSHADINGCHANGESCALE           = 2,
    FFX_API_CONFIGURE_UPSCALE_KEY_FACCUMULATIONADDEDPERFRAME    = 3,
    FFX_API_CONFIGURE_UPSCALE_KEY_FMINDISOCCLUSIONACCUMULATION  = 4,
};

struct ffxCreateContextDescUpscale {
    ffxApiHeader       header;
    uint32_t           flags;
    ffxApiDimensions2D maxRenderSize;
    ffxApiDimensions2D maxUpscaleSize;
    ffxApiMessage      fpMessage;
};

struct ffxDispatchDescUpscale {
    ffxApiHeader        header;
    void*               commandList; // ID3D12GraphicsCommandList*
    ffxApiResource      color;
    ffxApiResource      depth;
    ffxApiResource      motionVectors;
    ffxApiResource      exposure;
    ffxApiResource      reactive;
    ffxApiResource      transparencyAndComposition;
    ffxApiResource      output;
    ffxApiFloatCoords2D jitterOffset;
    ffxApiFloatCoords2D motionVectorScale;
    ffxApiDimensions2D  renderSize;
    ffxApiDimensions2D  upscaleSize;
    bool                enableSharpening;
    float               sharpness;
    float               frameTimeDelta;
    float               preExposure;
    bool                reset;
    float               cameraNear;
    float               cameraFar;
    float               cameraFovAngleVertical;
    float               viewSpaceToMetersFactor;
    uint32_t            flags;
};

struct ffxConfigureDescUpscaleKeyValue {
    ffxApiHeader header;
    uint64_t     key;
    uint64_t     u64;
    void*        ptr;
};

using PFN_ffxCreateContext  = ffxReturnCode_t(__cdecl*)(ffxContext* context, ffxApiHeader* desc, const ffxAllocationCallbacks* memCb);
using PFN_ffxDestroyContext = ffxReturnCode_t(__cdecl*)(ffxContext* context, const ffxAllocationCallbacks* memCb);
using PFN_ffxConfigure      = ffxReturnCode_t(__cdecl*)(ffxContext* context, const ffxApiHeader* desc);
using PFN_ffxQuery          = ffxReturnCode_t(__cdecl*)(ffxContext* context, ffxApiHeader* desc);
using PFN_ffxDispatch       = ffxReturnCode_t(__cdecl*)(ffxContext* context, const ffxApiHeader* desc);

inline FfxApiSurfaceFormat dxgi_to_ffx_format(DXGI_FORMAT fmt) {
    switch (fmt) {
        case DXGI_FORMAT_R32G32B32A32_FLOAT: return FFX_API_SURFACE_FORMAT_R32G32B32A32_FLOAT;
        case DXGI_FORMAT_R16G16B16A16_FLOAT: return FFX_API_SURFACE_FORMAT_R16G16B16A16_FLOAT;
        case DXGI_FORMAT_R11G11B10_FLOAT:    return FFX_API_SURFACE_FORMAT_R11G11B10_FLOAT;
        case DXGI_FORMAT_R10G10B10A2_UNORM:  return FFX_API_SURFACE_FORMAT_R10G10B10A2_UNORM;
        case DXGI_FORMAT_R8G8B8A8_UNORM:     return FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:return FFX_API_SURFACE_FORMAT_R8G8B8A8_SRGB;
        case DXGI_FORMAT_B8G8R8A8_UNORM:     return FFX_API_SURFACE_FORMAT_B8G8R8A8_UNORM;
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:return FFX_API_SURFACE_FORMAT_B8G8R8A8_SRGB;
        case DXGI_FORMAT_R16G16_FLOAT:       return FFX_API_SURFACE_FORMAT_R16G16_FLOAT;
        case DXGI_FORMAT_R32G32_FLOAT:       return FFX_API_SURFACE_FORMAT_R32G32_FLOAT;
        case DXGI_FORMAT_R32_FLOAT:
        case DXGI_FORMAT_D32_FLOAT:
        case DXGI_FORMAT_R32_TYPELESS:       return FFX_API_SURFACE_FORMAT_R32_FLOAT;
        case DXGI_FORMAT_R8_UNORM:           return FFX_API_SURFACE_FORMAT_R8_UNORM;
        default:                             return FFX_API_SURFACE_FORMAT_UNKNOWN;
    }
}

inline ffxApiResource make_ffx_dx12_resource(ID3D12Resource* res, uint32_t state, DXGI_FORMAT override_fmt = DXGI_FORMAT_UNKNOWN) {
    ffxApiResource out{};
    if (!res) return out;
    D3D12_RESOURCE_DESC d = res->GetDesc();
    out.resource = res;
    out.state = state;
    out.description.type     = FFX_API_RESOURCE_TYPE_TEXTURE2D;
    out.description.format   = dxgi_to_ffx_format(override_fmt != DXGI_FORMAT_UNKNOWN ? override_fmt : d.Format);
    out.description.width    = static_cast<uint32_t>(d.Width);
    out.description.height   = d.Height;
    out.description.depth    = d.DepthOrArraySize;
    out.description.mipCount = d.MipLevels;
    out.description.usage    = (d.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) ? FFX_API_RESOURCE_USAGE_UAV : FFX_API_RESOURCE_USAGE_READ_ONLY;
    return out;
}

} // extern "C"
