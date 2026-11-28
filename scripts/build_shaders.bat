@echo off
setlocal
cd /d "%~dp0\.."

where fxc >nul 2>&1
if errorlevel 1 (
    echo [ERROR] fxc.exe not found in PATH. Run this script from a "x64 Native Tools Command Prompt for VS".
    exit /b 1
)

echo Compiling HLSL SM 5.0 shaders with /O3 /WX ...

fxc /nologo /T cs_5_0 /E main /O3 /WX /Fh src\generated\motion_vectors_cs.h  /Vn g_MotionVectorsCS  shaders\motion_vectors.hlsl  || exit /b 1
fxc /nologo /T cs_5_0 /E main /O3 /WX /Fh src\generated\taa_resolve_cs.h     /Vn g_TaaResolveCS     shaders\taa_resolve.hlsl     || exit /b 1
fxc /nologo /T cs_5_0 /E main /O3 /WX /Fh src\generated\rcas_sharpen_cs.h    /Vn g_RcasSharpenCS    shaders\rcas_sharpen.hlsl    || exit /b 1
fxc /nologo /T ps_5_0 /E main /O3 /WX /Fh src\generated\rcas_sharpen_ps.h    /Vn g_RcasSharpenPS    shaders\rcas_sharpen_ps.hlsl || exit /b 1
fxc /nologo /T cs_5_0 /E main /O3 /WX /Fh src\generated\downsample_copy_cs.h /Vn g_DownsampleCopyCS shaders\downsample_copy.hlsl || exit /b 1
fxc /nologo /T ps_5_0 /E main /O3 /WX /Fh src\generated\downsample_copy_ps.h /Vn g_DownsampleCopyPS shaders\downsample_copy_ps.hlsl || exit /b 1
fxc /nologo /T vs_5_0 /E main /O3 /WX /Fh src\generated\fullscreen_vs.h      /Vn g_FullscreenVS     shaders\fullscreen_vs.hlsl   || exit /b 1
fxc /nologo /T cs_5_0 /E main /O3 /WX /Fh src\generated\exposure_copy_cs.h   /Vn g_ExposureCopyCS   shaders\exposure_copy.hlsl   || exit /b 1
fxc /nologo /T cs_5_0 /E main /O3 /WX /Fh src\generated\depth_copy_cs.h      /Vn g_DepthCopyCS      shaders\depth_copy.hlsl      || exit /b 1

echo All 9 shaders compiled successfully!
endlocal
