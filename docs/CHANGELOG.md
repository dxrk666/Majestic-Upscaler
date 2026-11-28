# Changelog

## v2.0.3 (2026-11-29) — Deep-Night Zero-Ghost + 1:1 LED Release
- **Bounded Scene-Adaptive Exposure (`exposure_copy.hlsl`)**: Computes DLSS exposure directly from GTA V's `VS t1.r` and `VS t1.a` (`clamp(max(t1.r, 0.18 / max(t1.a, 1e-4)), 0.25, 16.0)`).
  - Completely eliminates `340+ km/h` deep-night dark-asphalt rear bumper ghosting (`0.00%`, matching `AutoExp`).
  - Prevents NVIDIA `AutoExposure`'s runaway `55×–600×` suppression of static and spinning LED wheels in pitch-black `23:00` night.
- **Exposure-Normalized Two-Regime HDR LED Guard (`rcas_sharpen.hlsl`)**:
  - Reads GTA V's `VS t1` exposure texture directly on GPU (`t2`) so thresholds automatically adapt from pitch-black night (`23:00`) to dusk (`19:00`) and bright daylight (`12:00`).
  - Restores both static (`000 km/h`) and spinning (`43–346 km/h`) LED wheel spokes to 1:1 vanilla brightness with continuity-checked anti-firefly protection and render-footprint-matched sampling at all `Frame Scaling < 1.0` ratios.
  - Gently preserves headlight-illuminated road highlights without adding bright seam dots.
- **Automatic Config Migration (`ConfigVersion=6`)**: Automatically activates `AdaptiveExp` + `HDR LED Guard` on upgrade from earlier versions and across all 4 quick profiles.
- **Portable Source & Public Release Packaging**: Removed hardcoded dev-capture paths, bundled minimal standalone ReShade/ImGui headers with licenses, and added GitHub Actions CI + full Majestic RP installation guide.

## v2.0.2 (2026-11-29)
- Upgraded `rcas_sharpen.hlsl` to exposure-normalized two-regime excess-energy HDR restoration bound directly to GTA V's `VS t1` texture (`t2`) and linear-clamped footprint sampling (`s0`).

## v2.0.1 (2026-11-28)
- Fixed high-speed (`441 km/h`) and frame-hitch (`95 ms`) multi-part vehicle motion-vector cross-matching via pre-clustered rigid-body consensus in `camera_tracker.cpp`.
- Removed legacy Split-Screen (`F10`) comparison pass and Intel XeSS backend to keep the codebase lean and maintainable (DLSS + FSR 3.1 + Reference TAA).
- Fixed Majestic Studio UI switch subtitle layout and added tooltips across all settings.

## v1.5.0
- Introduced Majestic Studio UI (RU/EN, Obsidian + Majestic Crimson palette, 4 quick profiles, live performance sparkline, VRAM monitor, 6 debug views).
- Added AMD FSR 3.1 D3D12 interop sidecar, Pre-Alpha Glass Depth capture, Reactive Mask, Live Anisotropic Texture LOD Bias, and Web UI / CEF Device Gate.
