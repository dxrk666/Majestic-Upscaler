cmake_minimum_required(VERSION 3.20)
if(POLICY CMP0141)
    cmake_policy(SET CMP0141 NEW)
endif()
project(Majestic_Upscaler VERSION 2.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT "$<$<CONFIG:Debug,RelWithDebInfo>:Embedded>")

option(MAJESTIC_DEV_CAPTURE "Enable F11 raw HDR/Depth/MV frame capture for offline visual lab testing" OFF)
option(MAJESTIC_BUILD_TESTS "Build pure-CPU unit tests (CTest)" ON)
option(MAJESTIC_BUILD_GPU_DIAG "Build optional local D3D11/D3D12 Debug Layer diagnostic runner (requires GPU + SDK Layers)" OFF)

set(UPSCALER_SOURCES
    src/main.cpp
    src/config.cpp
    src/device_gate.cpp
    src/d3d12_interop.cpp
    src/camera_tracker.cpp
    src/backend_taa.cpp
    src/backend_dlss.cpp
    src/backend_fsr3.cpp
    src/upscaler_engine.cpp
    src/ui_overlay.cpp
    src/version.rc
)

if(MAJESTIC_DEV_CAPTURE)
    list(APPEND UPSCALER_SOURCES src/frame_capture.cpp)
endif()

add_library(GTAV_Upscaler SHARED ${UPSCALER_SOURCES})

if(MAJESTIC_DEV_CAPTURE)
    target_compile_definitions(GTAV_Upscaler PRIVATE MAJESTIC_DEV_CAPTURE=1)
endif()

set_target_properties(GTAV_Upscaler PROPERTIES
    PREFIX ""
    SUFFIX ".addon64"
    OUTPUT_NAME "Majestic_Upscaler"
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
)

target_include_directories(GTAV_Upscaler PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/external/reshade/include
    ${CMAKE_CURRENT_SOURCE_DIR}/external/imgui
)

target_compile_definitions(GTAV_Upscaler PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
    ImTextureID=ImU64
)

if(MSVC)
    target_compile_options(GTAV_Upscaler PRIVATE
        /W4 /GS /sdl /guard:cf /EHsc /MP /utf-8
        $<$<NOT:$<CONFIG:Debug>>:/O2;/GL;/Gw>
    )
    target_link_options(GTAV_Upscaler PRIVATE
        /GUARD:CF /DYNAMICBASE /HIGHENTROPYVA /NXCOMPAT /CETCOMPAT /Brepro /DEPENDENTLOADFLAG:0x800
        $<$<NOT:$<CONFIG:Debug>>:/LTCG;/OPT:REF;/OPT:ICF>
    )
endif()

target_link_libraries(GTAV_Upscaler PRIVATE
    user32
    shell32
    ole32
    advapi32
    version
)

# ------------------------------------------------------------------------------
# Pure-CPU unit test suite (runs headless in CI via CTest, zero GPU dependency)
# ------------------------------------------------------------------------------
if(MAJESTIC_BUILD_TESTS)
    include(CTest)
    add_executable(majestic_cpu_tests
        tests/test_cpu_unit.cpp
        src/camera_tracker.cpp
        src/config.cpp
        src/backend_taa.cpp
    )
    set_target_properties(majestic_cpu_tests PROPERTIES
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    )
    target_include_directories(majestic_cpu_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/external/reshade/include
        ${CMAKE_CURRENT_SOURCE_DIR}/external/imgui
    )
    target_compile_definitions(majestic_cpu_tests PRIVATE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        UNICODE
        _UNICODE
        ImTextureID=ImU64
    )
    if(MSVC)
        target_compile_options(majestic_cpu_tests PRIVATE
            /W4 /GS /sdl /EHsc /MP /utf-8
        )
    endif()
    target_link_libraries(majestic_cpu_tests PRIVATE
        user32
        shell32
        ole32
        advapi32
        version
    )
    add_test(NAME majestic_cpu_unit COMMAND majestic_cpu_tests)
endif()

# ------------------------------------------------------------------------------
# Optional local GPU D3D11/D3D12 Debug Layer diagnostic runner (OFF by default)
# ------------------------------------------------------------------------------
if(MAJESTIC_BUILD_GPU_DIAG)
    add_executable(majestic_d3d_debug_layer
        tests/diag_d3d_debug_layer.cpp
        src/camera_tracker.cpp
        src/config.cpp
        src/d3d12_interop.cpp
        src/backend_taa.cpp
        src/backend_dlss.cpp
        src/backend_fsr3.cpp
    )
    set_target_properties(majestic_d3d_debug_layer PROPERTIES
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    )
    target_include_directories(majestic_d3d_debug_layer PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/external/reshade/include
        ${CMAKE_CURRENT_SOURCE_DIR}/external/imgui
    )
    target_compile_definitions(majestic_d3d_debug_layer PRIVATE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        UNICODE
        _UNICODE
        ImTextureID=ImU64
    )
    if(MSVC)
        target_compile_options(majestic_d3d_debug_layer PRIVATE
            /W4 /GS /sdl /EHsc /MP /utf-8
        )
    endif()
    target_link_libraries(majestic_d3d_debug_layer PRIVATE
        d3d11
        dxgi
        user32
        shell32
        ole32
        advapi32
        version
    )
endif()
