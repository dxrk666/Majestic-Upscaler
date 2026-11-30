# Changelog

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
