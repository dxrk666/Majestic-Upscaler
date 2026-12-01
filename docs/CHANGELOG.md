# Changelog

## v2.1.0 (2026-11-30) — 32-Object 3D Motion Vectors, CTest CI Suite, D3D11/D3D12 Debug Layer Verification & Post-FX CRC32 Auto-Diagnostics
- **Expanded 3D Rigid-Body Motion Vectors (`16 -> 32` Simultaneous Moving Objects)**:
  - Raised `CameraTracker::kMaxMovingObjectsGPU` from `16` to `32` (`src/camera_tracker.h`, `src/backend_taa.cpp`, `shaders/motion_vectors.hlsl` → `src/generated/motion_vectors_cs.h`, `CB1[288]`), doubling simultaneous moving-vehicle/pedestrian OBB capacity in dense Majestic RP traffic and highway convoys with compile-time layout `static_assert`.
- **Native Frame-1 `Post FX = Normal` + `Shader Quality = Normal` Hashes & HDR→LDR Auto-Discovery (`src/gtav_hashes.h`, `src/upscaler_engine.h/.cpp`, `src/ui_overlay.cpp`)**:
  - Added verified vanilla `Post FX = Normal` / `Shader Quality = Normal` pixel shader CRC32 hashes directly to `gtav_hashes.h` (`0x847418F4` half-res HDR trigger + `0xFE590FEF`, `0x4F571028` composite tonemaps — `158` total hashes) for instant frame-1 activation with zero probe delay.
  - Added a 1-frame HDR-gated auto-discovery & CRC32 logging safety net (`dsv == nullptr`, HDR float `R16G16B16A16F`/`R11G11B10F` → half-res HDR trigger or full-res LDR UNORM composite, prioritizing `PS t5`) for custom `postfx.fxc` graphics packs (Redux / NVE / QuantV) or future GTA V patches, with zero overhead on standard installs (freed immediately on frame 1).
  - Fixed header status chip showing green `ACTIVE` while `resolves_total == 0` (now shows amber `STANDBY` → coral `NO POST-FX`), and automatically pauses camera projection jitter if no HDR Post-FX pass is found so the screen never shakes.
- **Automated Pure-CPU CTest Suite (`tests/test_cpu_unit.cpp`, `CMakeLists.txt`, `.github/workflows/build.yml`)**:
  - Added `9` standalone pure-CPU regression tests integrated into CTest and GitHub Actions CI (`MAJESTIC_BUILD_TESTS=ON`): matrix inversion/CRC32/Halton math, CB table compaction & `b4` wheel probing, Reversed-Z / planar-reflection guard / `5:4`–`21:9` aspect validation, `441 km/h` + `95 ms` hitch multi-part rigid consensus, `24`-part vehicle + adaptive cut thresholds, **`32`-object capacity stress test**, Config v6 migration & 4 profiles, DXGI copy/depth format compatibility, and `ScopedUpscaleDrawGuard` nesting.
- **Optional Local D3D11/D3D12 Debug Layer Diagnostic Runner (`tests/diag_d3d_debug_layer.cpp`)**:
  - Added optional local CMake target `majestic_d3d_debug_layer` (`-DMAJESTIC_BUILD_GPU_DIAG=ON`, `OFF` by default in CI) exercising full backend switching (`DLSS -> FSR 3.1 -> TAA -> Off -> DLSS`), live resizes, SRV/RTV/DSV hazards, and `ReportLiveDeviceObjects(DETAIL | IGNORE_INTERNAL)` for both D3D11 and D3D12 — verified at **0 CORRUPT / 0 ERROR / 0 WARNING** and **0 leaked COM objects**.
- **Dead-Code Removal (`src/camera_tracker.h/.cpp`, `src/upscaler_engine.cpp`)**:
  - Completely removed all unused `#ifdef MAJESTIC_L1_SHADOW` branches and dead `is_cached` plumbing (~283 lines removed).

## v2.0.5 (2026-11-30) — Audit Hardening, Concurrency Safety, GPU/Shader Refinements & FSR 3.1 Cleanup
- **Concurrency, Lifecycle & D3D11/D3D12 Reliability (`P0` & `P1`)**:
  - **Bounded Rigid-Body Consensus (`camera_tracker.cpp`)**: Capped anchor hypotheses per vehicle group (`<= 4`, always anchored with `root_part`) with early exit on exact rigid consensus, preventing $O(N^4)$ CPU spikes in dense multi-part traffic scenes.
  - **Safe `commit_frame()` Timeout & Adaptive Camera Cut (`camera_tracker.cpp`)**: Added bounded yield/timeout (`50 ms`) to `wait_in_flight_unmaps()` that invalidates `cur_valid_` and forces a clean cut without mutating buffers on preempted worker stalls; scaled camera cut threshold by frame time (`15–40 m`) to avoid false cuts on high-speed frame hitches.
  - **Deferred Sampler Rebuild & Teardown Guard (`upscaler_engine.cpp`)**: Deferred `rebuild_cloned_samplers()` on `on_destroy_sampler()` to `on_present()`, unbinding `device_gate` before teardown releases to avoid re-entrant `init_sampler` mutex deadlocks during device shutdown, and made `ScopedCloneSamplerGuard` nesting-safe.
  - **FSR 3.1 Interop Recovery & Failure Latch Reset (`d3d12_interop.h`, `backend_fsr3.cpp`, `backend_dlss.cpp`, `upscaler_engine.cpp`)**: Check `d3d12_.has_state()` during teardown/re-init, release stale FSR 3.1 context cleanly if `begin_d3d12_work()` fails, and reset failure latches cleanly on swapchain rebuild or backend switching.
  - **Full `D3D11GraphicsGuard` Around NGX DLSS (`backend_taa.h/.cpp`, `backend_dlss.cpp`)**: Preserves all 14 PS constant buffers, 16 PS samplers, and RS scissor rects across `pCreateFeat_` / `pEvalFeat_` and RTV passes, eliminating rare GTA V HUD/shadow corruption after NGX calls.
  - **Multi-Window / Swapchain & Live Upscaling Safety (`device_gate.h`, `upscaler_engine.cpp`, `backend_taa.cpp`)**: Verified `is_game_window()` in `is_game_swapchain()`, cleared held game ComPtrs when switching `AAMode::Off`, debounced `missed_confirmed_frames_` (`8` frames) against pause/map flashes, prevented double `resolve_scene_color()` on error frames, tracked upscaling state for live LOD bias updates, and tightened `is_copy_compatible_format()` to reject `FLOAT <-> UNORM` copies.
  - **Secondary CB Probing (`camera_tracker.cpp`)**: Allowed up to `8` probes per frame while keeping the 240-frame budget so shadow/reflection passes cannot starve `b4` instanced wheel discovery.
- **Shader Precision, Performance, FSR 3.1 / TAA Stability & Pitch-Black Tunnel Support (`shaders/*.hlsl`, `src/config.*`)**:
  - **Exposure-Normalized Reactive Mask & Smart `pre_glass_depth` Gating (`motion_vectors.hlsl`, `backend_taa.cpp`, `upscaler_engine.cpp`)**: Bound GTA V's live `VS t1` exposure texture to `motion_vectors.hlsl` (`t4`) and normalized reactive luminance/spike thresholds by live exposure while filtering coplanar decals in `pre_glass_depth` (`dGap > max(2e-4, depth * 0.05)` -> `0.35`). Cuts daytime **FSR 3.1** texture vibration by **60%** (`sRGB_RMS 0.00495 -> 0.00197`, `>2%` pixels `-65%`) while keeping translucent glass and bright impulses responsive.
  - **Stationary Jitter-Phase Stabilization for Built-in TAA (`taa_resolve.hlsl`, `config.h/.cpp`)**: Added Gaussian sub-pixel jitter distance weighting (`exp(-2.4 * |jitter|^2)`), clip-gated steady-state convergence over multiple 16-phase Halton cycles, relaxed stationary 3×3 clamping bounds (with zero change during camera/object motion or disocclusion), and unified default `taa_mip_bias = 0.00` — cutting static TAA vibrating pixels (`>1%`) by **11.3×** (`2.94% -> 0.26%`) with `0` added disocclusion ghosting.
  - **Pitch-Black Tunnel `t1.a == 0.0` (`exposure_copy.hlsl`, `rcas_sharpen.hlsl`)**: Accepted `g.a >= 0.0f` when `rOk`, keeping `AdaptiveExp` (`16.0`) and `Night-Only HDR LED Guard` active in pitch-black tunnels and interiors.
  - **RCAS × HDR LED Guard Synergy & 1:1 Fast Path (`rcas_sharpen.hlsl`, `rcas_sharpen_ps.hlsl`)**: Evaluated `RestoreThinHdrEmissive()` on unsharpened `origOut` with attenuated `rcasDelta` (preventing RCAS + LED Guard double-boosting), switched 1:1 passes to `.Load()` reusing cross lumas, preserved `g_OrigColor.a` on 1:1 CS output, and shrank `SharpenCB` from 48 B to 32 B.
  - **HDR Sanitization & Max-Channel Tonemap (`downsample_copy.hlsl`, `downsample_copy_ps.hlsl`, `taa_resolve.hlsl`, `motion_vectors.hlsl`)**: Added finite-bit `SanitizeHDR()` in downsample and `motion_vectors.hlsl` luma paths, and switched TAA `ToneMap`/`InvToneMap` to max-channel (`max(r,g,b)`) for chroma-stable HDR blending.
- **Platform, UX & Packaging Improvements (`P2`)**:
  - **Writable NGX Cache Directory (`backend_dlss.cpp`)**: Routed NVIDIA NGX cache/logs to `%LocalAppData%\MajesticUpscaler\ngx` (fallback `%TEMP%`) so DLSS initializes reliably even in read-only game directories.
  - **Runtime SSE4.1 Detection (`camera_tracker.cpp`)**: Guarded `_mm_stream_load_si128` via `__cpuid` for compatibility with older CPUs without SSE4.1.
  - **Removed Redundant Wait, Added ImGui ID Scoping & Post-FX Diagnostics (`backend_dlss.cpp`, `main.cpp`, `ui_overlay.cpp`, `upscaler_engine.cpp`)**: Removed double GPU idle wait on DLSS shutdown, isolated ImGui ID scopes between Add-ons panel and Main tab, and added clear diagnostics when `postfx.fxc` / ENB shaders fail to match.
  - **Packaging & Documentation Cleanup**: Removed unused `FSR\D3D12\D3D12Core.dll` from packages and docs (FSR 3.1 uses Windows 10/11 system DirectX 12) and updated TLS documentation in `README.md`, `README_EN.md`, `SECURITY.md`, and `docs/ARCHITECTURE.md` to accurately reflect compact static TLS (`< 128 B`, `40 B` directory) with lazy heap allocation.

## v2.0.4 (2026-11-30) — Daytime Zero-Vibration Fix, Stretched 5:4/4:3 & Post FX Normal Support
- **Daytime Zero-Vibration `Night-Only HDR LED Guard` (`shaders/rcas_sharpen.hlsl`)**:
  - Automatically turns off `HDR LED Guard` in daylight, overcast, shade, and bright sunset via GTA V's scene luminance (`nightWeight = 1.0 - smoothstep(0.012, 0.035, g_GameExposure.a)`), yielding **0.0000% pixels modified (`MaxDiff = 0.000000`)** in daytime and eliminating sunlit texture vibration completely.
  - Removed legacy `Regime 2` (`highlightGate 2.2..5.0`) that previously reacted to ordinary textured surfaces; restricted recovery strictly to high-contrast night emissives (`contrastRatio 10..24×`) with a smooth suppression ramp (`smoothstep(1.35, 1.85, energyGain)`).
  - Removed `+ g_JitterPx` floor offset from the 3×3 input window anchor (`inC`) to prevent frame-to-frame neighborhood hopping.
  - Verified on RTX 4050 across all 7 real GTA V captures: pitch-black `23:00` static (`0.581`) and spinning (`0.655`, `8.0×`) LED wheels remain fully restored with `0.00%` rear-bumper ghosting at `340+ km/h`.
- **Stretched `5:4` / `4:3` / `21:9` Aspect Ratio Support (`src/camera_tracker.cpp`, `src/upscaler_engine.cpp`)**:
  - Relaxed projection and depth-target aspect validation (`1.12 .. 4.50`) so stretched `5:4` (`1.25`) and `4:3` (`1.333`) configurations on `16:9` displays initialize cleanly while still rejecting `1:1` square cubemap/rain passes.
- **`Post FX = Normal` Composite Fallback Trigger (`src/upscaler_engine.cpp`)**:
  - Added a zero-overhead composite-stage fallback (`PS t5`) when GTA V skips the half-res bloom trigger (e.g., `Post FX = Normal` or rain-stop transitions), resolving frames directly before tonemap/composite.
- **Clear Diagnostic Status & UI Cleanup (`src/ui_overlay.cpp`)**:
  - Replaced generic `Not initialized` backend text with exact human-readable diagnostics (waiting for DX11 device, MSAA active, 3D scene, camera, or post-FX).
- **Governance, Automation & Visual Gallery**:
  - Added `SECURITY.md`, separated `THIRD_PARTY_NOTICES.md` from MIT `LICENSE`, added `README_EN.md` (`RU | EN` switcher), Compatibility & Known Limitations matrix, automated GitHub Actions CI (`build.yml`), structured Bug Report form (`bug_report.yml`), Clean Archive without proprietary DLLs, and 4 real RTX 4050 Before/After visual comparison plates.

## v2.0.3 (2026-11-29) — Deep-Night Zero-Ghost + 1:1 LED Release
- **Bounded Scene-Adaptive Exposure (`exposure_copy.hlsl`)**: Computes DLSS exposure directly from GTA V's `VS t1.r` and `VS t1.a` (`clamp(max(t1.r, 0.18 / max(t1.a, 1e-4)), 0.25, 16.0)`).
  - Completely eliminates `340+ km/h` deep-night dark-asphalt rear bumper ghosting (`0.00%`, matching `AutoExp`).
  - Prevents NVIDIA `AutoExposure`'s runaway `55×–600×` suppression of static and spinning LED wheels in pitch-black `23:00` night.
- **Exposure-Normalized HDR LED Guard (`rcas_sharpen.hlsl`)**:
  - Reads GTA V's `VS t1` exposure texture directly on GPU (`t2`) and restores both static (`000 km/h`) and spinning (`43–346 km/h`) LED wheel spokes with anti-firefly continuity protection.
- **Automatic Config Migration (`ConfigVersion=6`)**: Automatically activates `AdaptiveExp` + `HDR LED Guard` on upgrade and across all 4 quick profiles.

## v2.0.2 (2026-11-29)
- Upgraded `rcas_sharpen.hlsl` to exposure-normalized excess-energy HDR restoration bound directly to GTA V's `VS t1` texture (`t2`) and linear-clamped footprint sampling (`s0`).

## v2.0.1 (2026-11-28)
- Fixed high-speed (`441 km/h`) and frame-hitch (`95 ms`) multi-part vehicle motion-vector cross-matching via pre-clustered rigid-body consensus in `camera_tracker.cpp`.
- Removed legacy Split-Screen (`F10`) comparison pass and Intel XeSS backend to keep the codebase lean and maintainable (DLSS + FSR 3.1 + Built-in TAA).
- Fixed Majestic Studio UI switch subtitle layout and added tooltips across all settings.

## v1.5.0
- Introduced Majestic Studio UI (RU/EN, Obsidian + Majestic Crimson palette, 4 quick profiles, live performance sparkline, VRAM monitor, 6 debug views).
- Added AMD FSR 3.1 D3D12 interop sidecar, Pre-Alpha Glass Depth capture, Reactive Mask, Live Anisotropic Texture LOD Bias, and Web UI / CEF Device Gate.
