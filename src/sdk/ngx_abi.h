#pragma once
// Minimal, ABI-exact NVIDIA NGX D3D11 interface (dynamically loaded from _nvngx.dll).
// Vtable layout of NVSDK_NGX_Parameter verified against MSVC x64 NGX SDK 310.9.

#include <d3d11.h>
#include <d3d12.h>
#include <cstdint>

enum NVSDK_NGX_Result : uint32_t {
    NVSDK_NGX_Result_Success = 0x1,
    NVSDK_NGX_Result_Fail    = 0xBAD00000,
};

inline bool NVSDK_NGX_SUCCEED(NVSDK_NGX_Result r) {
    return (r & 0xFFF00000u) != 0xBAD00000u && r != 0;
}

enum NVSDK_NGX_Version : uint32_t {
    NVSDK_NGX_Version_API = 0x0000015, // NGX 3.1+
};

enum NVSDK_NGX_Feature : int {
    NVSDK_NGX_Feature_SuperSampling = 1,
};

enum NVSDK_NGX_PerfQuality_Value : int {
    NVSDK_NGX_PerfQuality_Value_MaxPerf          = 0,
    NVSDK_NGX_PerfQuality_Value_Balanced         = 1,
    NVSDK_NGX_PerfQuality_Value_MaxQuality       = 2,
    NVSDK_NGX_PerfQuality_Value_UltraPerformance = 3,
    NVSDK_NGX_PerfQuality_Value_UltraQuality     = 4,
    NVSDK_NGX_PerfQuality_Value_DLAA             = 5,
};

enum NVSDK_NGX_DLSS_Feature_Flags : int {
    NVSDK_NGX_DLSS_Feature_Flags_None               = 0,
    NVSDK_NGX_DLSS_Feature_Flags_IsHDR              = 1 << 0,
    NVSDK_NGX_DLSS_Feature_Flags_MVLowRes           = 1 << 1,
    NVSDK_NGX_DLSS_Feature_Flags_MVJittered         = 1 << 2,
    NVSDK_NGX_DLSS_Feature_Flags_DepthInverted      = 1 << 3,
    NVSDK_NGX_DLSS_Feature_Flags_DoSharpening       = 1 << 5,
    NVSDK_NGX_DLSS_Feature_Flags_AutoExposure       = 1 << 6,
};

enum NVSDK_NGX_DLSS_Hint_Render_Preset : uint32_t {
    NVSDK_NGX_DLSS_Hint_Render_Preset_Default = 0,
    NVSDK_NGX_DLSS_Hint_Render_Preset_E       = 5,
    NVSDK_NGX_DLSS_Hint_Render_Preset_J       = 10,
    NVSDK_NGX_DLSS_Hint_Render_Preset_K       = 11,
    NVSDK_NGX_DLSS_Hint_Render_Preset_L       = 12,
    NVSDK_NGX_DLSS_Hint_Render_Preset_M       = 13,
};

enum NVSDK_NGX_EngineType : int {
    NVSDK_NGX_ENGINE_TYPE_CUSTOM = 0,
};

enum NVSDK_NGX_Logging_Level : int {
    NVSDK_NGX_LOGGING_LEVEL_OFF     = 0,
    NVSDK_NGX_LOGGING_LEVEL_ON      = 1,
    NVSDK_NGX_LOGGING_LEVEL_VERBOSE = 2,
};

struct NVSDK_NGX_Handle {
    unsigned int Id;
};

typedef void(__stdcall* NVSDK_NGX_AppLogCallback)(const char* message, NVSDK_NGX_Logging_Level loggingLevel, NVSDK_NGX_Feature sourceComponent);

struct NVSDK_NGX_LoggingInfo {
    NVSDK_NGX_AppLogCallback LoggingCallback = nullptr;
    NVSDK_NGX_Logging_Level  MinimumLoggingLevel = NVSDK_NGX_LOGGING_LEVEL_OFF;
    bool                     DisableOtherLoggingSinks = true;
};

struct NVSDK_NGX_PathListInfo {
    const wchar_t* const* Path = nullptr;
    unsigned int          Length = 0;
};

struct NVSDK_NGX_FeatureCommonInfo {
    NVSDK_NGX_PathListInfo PathListInfo{};
    void*                  InternalData = nullptr;
    NVSDK_NGX_LoggingInfo  LoggingInfo{};
};

// Exact declaration order from NVIDIA nvsdk_ngx_params.h (MSVC places overloaded virtuals
// in reverse declaration order: Set(void*)=+0x00, Set(ID3D12Resource*)=+0x08,
// Set(ID3D11Resource*)=+0x10, Set(int)=+0x18, Set(uint)=+0x20, Set(double)=+0x28,
// Set(float)=+0x30, Set(ULL)=+0x38)
struct NVSDK_NGX_Parameter {
    virtual void Set(const char* InName, unsigned long long InValue) = 0;
    virtual void Set(const char* InName, float InValue) = 0;
    virtual void Set(const char* InName, double InValue) = 0;
    virtual void Set(const char* InName, unsigned int InValue) = 0;
    virtual void Set(const char* InName, int InValue) = 0;
    virtual void Set(const char* InName, ID3D11Resource* InValue) = 0;
    virtual void Set(const char* InName, ID3D12Resource* InValue) = 0;
    virtual void Set(const char* InName, void* InValue) = 0;

    virtual NVSDK_NGX_Result Get(const char* InName, unsigned long long* OutValue) const = 0;
    virtual NVSDK_NGX_Result Get(const char* InName, float* OutValue) const = 0;
    virtual NVSDK_NGX_Result Get(const char* InName, double* OutValue) const = 0;
    virtual NVSDK_NGX_Result Get(const char* InName, unsigned int* OutValue) const = 0;
    virtual NVSDK_NGX_Result Get(const char* InName, int* OutValue) const = 0;
    virtual NVSDK_NGX_Result Get(const char* InName, ID3D11Resource** OutValue) const = 0;
    virtual NVSDK_NGX_Result Get(const char* InName, ID3D12Resource** OutValue) const = 0;
    virtual NVSDK_NGX_Result Get(const char* InName, void** OutValue) const = 0;

    virtual void Reset() = 0;
};

// Function pointer types exported by _nvngx.dll (NVIDIA NGX Core)
using PFN_NVSDK_NGX_D3D11_Init_Ext = NVSDK_NGX_Result(__cdecl*)(
    unsigned long long InApplicationId,
    const wchar_t* InApplicationDataPath,
    ID3D11Device* InDevice,
    NVSDK_NGX_Version InSDKVersion,
    const NVSDK_NGX_FeatureCommonInfo* InFeatureInfo);

// Note: _nvngx.dll's direct export is NVSDK_NGX_D3D11_Init_ProjectID (InDevice, InSDKVersion, InFeatureInfo),
// whereas the static nvsdk_ngx.lib wrapper NVSDK_NGX_D3D11_Init_with_ProjectID swaps the last two args.
using PFN_NVSDK_NGX_D3D11_Init_ProjectID = NVSDK_NGX_Result(__cdecl*)(
    const char* InProjectId,
    NVSDK_NGX_EngineType InEngineType,
    const char* InEngineVersion,
    const wchar_t* InApplicationDataPath,
    ID3D11Device* InDevice,
    NVSDK_NGX_Version InSDKVersion,
    const NVSDK_NGX_FeatureCommonInfo* InFeatureInfo);

// Note: _nvngx.dll's direct export NVSDK_NGX_D3D11_Shutdown1 takes a 2nd out-param (unsigned int* OutRefCount),
// unlike the static nvsdk_ngx.lib 1-arg wrapper. Passing a valid uint32_t* prevents writing to garbage RDX.
using PFN_NVSDK_NGX_D3D11_Shutdown1 = NVSDK_NGX_Result(__cdecl*)(ID3D11Device* InDevice, unsigned int* OutRefCount);
using PFN_NVSDK_NGX_D3D11_Shutdown  = NVSDK_NGX_Result(__cdecl*)();

using PFN_NVSDK_NGX_D3D11_GetCapabilityParameters = NVSDK_NGX_Result(__cdecl*)(NVSDK_NGX_Parameter** OutParameters);
using PFN_NVSDK_NGX_D3D11_AllocateParameters      = NVSDK_NGX_Result(__cdecl*)(NVSDK_NGX_Parameter** OutParameters);
using PFN_NVSDK_NGX_D3D11_DestroyParameters       = NVSDK_NGX_Result(__cdecl*)(NVSDK_NGX_Parameter* InParameters);

using PFN_NVSDK_NGX_D3D11_CreateFeature = NVSDK_NGX_Result(__cdecl*)(
    ID3D11DeviceContext* InDevCtx,
    NVSDK_NGX_Feature InFeatureID,
    NVSDK_NGX_Parameter* InParameters,
    NVSDK_NGX_Handle** OutHandle);

using PFN_NVSDK_NGX_D3D11_ReleaseFeature = NVSDK_NGX_Result(__cdecl*)(NVSDK_NGX_Handle* InHandle);

using PFN_NVSDK_NGX_D3D11_EvaluateFeature = NVSDK_NGX_Result(__cdecl*)(
    ID3D11DeviceContext* InDevCtx,
    const NVSDK_NGX_Handle* InFeatureHandle,
    const NVSDK_NGX_Parameter* InParameters,
    void* InCallback);
