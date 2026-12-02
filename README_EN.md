<div align="center">

[**🇷🇺 Русский**](README.md) · **🇬🇧 English**

# Majestic Upscaler

### ReShade 6 Add-on: NVIDIA DLSS · AMD FSR 3.1 · Built-in TAA for GTA V Legacy (SP, FiveM, alt:V, Majestic RP)

[![CI Build](https://img.shields.io/github/actions/workflow/status/dxrk666/Majestic-Upscaler/build.yml?branch=main&style=for-the-badge&label=CI%20Build)](https://github.com/dxrk666/Majestic-Upscaler/actions/workflows/build.yml)
[![Version](https://img.shields.io/badge/release-v2.1.0-E81C5A?style=for-the-badge)](https://github.com/dxrk666/Majestic-Upscaler/releases/latest)
[![Platform](https://img.shields.io/badge/GTA%20V%20Legacy-D3D11%20x64-1D2230?style=for-the-badge)](https://github.com/dxrk666/Majestic-Upscaler)
[![ReShade](https://img.shields.io/badge/ReShade-6.7.3%2B%20(Full%20Add--on)-1ACE86?style=for-the-badge)](https://reshade.me/)
[![License](https://img.shields.io/badge/license-MIT-96A1B6?style=for-the-badge)](LICENSE)

[**Download Release**](https://github.com/dxrk666/Majestic-Upscaler/releases/latest) · [**YouTube Showcase**](https://youtu.be/5dgGDXqpjSA) · [**Security Policy**](SECURITY.md) · [**Third-Party Notices**](THIRD_PARTY_NOTICES.md) · [**Architecture**](docs/ARCHITECTURE.md) · [**Changelog**](docs/CHANGELOG.md) · [**Russian Install Guide**](docs/INSTALL_MAJESTIC_RU.md)

</div>

---

**Majestic Upscaler** brings modern AAA-grade temporal anti-aliasing and upscaling to **GTA V Legacy (DirectX 11)** — **NVIDIA DLSS (DLAA / Upscaling)**, **AMD FSR 3.1**, and a zero-dependency **Built-in TAA** — engineered for ghost-free driving at **350–440+ km/h**, **1:1 night LED wheel brightness** with automatic daylight shutoff *(0% daytime texture shimmer)*, full **stretched `5:4` / `4:3` / `21:9`** and **`Post FX: Normal`** support, and clean compatibility with **Singleplayer, FiveM, alt:V, Majestic RP**, and graphics mods (**Vanilla, Redux, NVE, QuantV**).

---

## Video Showcase

<div align="center">

[![Majestic Upscaler — YouTube Showcase](https://img.youtube.com/vi/5dgGDXqpjSA/maxresdefault.jpg)](https://youtu.be/5dgGDXqpjSA)

*Click the preview above to watch the official 1080p60 showcase on YouTube: [youtu.be/5dgGDXqpjSA](https://youtu.be/5dgGDXqpjSA)*

</div>

---

## Before / After Visual Comparison (Real RTX 4050 Captures)

### 1. Native `1920×1200` DLAA (`Frame Scaling 1.000`) — Car Curves & LED Spokes
![Native 1920x1200 DLAA Before/After on real RTX 4050 capture](docs/assets/showcase_dlaa_native.png)

### 2. `0.833×` DLSS Upscaling (`1600×1000 → 1920×1200`) — Higher FPS + Better-than-Native Clarity
![DLSS Upscaling 0.833x Before/After on real RTX 4050 captures](docs/assets/showcase_dlss_upscaling.png)

### 3. High-Speed Highway — `3D Motion Vectors` + `DLAA Preset K`
![High-speed highway Before/After DLAA and 3D Motion Vectors](docs/assets/showcase_highway_speed.png)

### 4. Pitch-Black Night (`23:00`) — `0%` Rear Bumper Ghosting at 340+ km/h + `1:1` LED Wheels
![Deep night 23:00 comparison — Majestic Upscaler v2.0.4](docs/assets/night_comparison.png)

> *All plates are rendered directly from genuine GTA V Legacy HDR captures on an RTX 4050 without retouching. Zoomed loupes use `1:1 Nearest-Neighbor` scaling so raw aliasing staircases vs. DLSS reconstruction remain completely transparent.*

---

## Backends & Features

| Backend | Supported GPUs | External Runtime DLLs | Modes | Highlights |
|---|---|---|---|---|
| **NVIDIA DLSS** | NVIDIA RTX (20 / 30 / 40 / 50) | `DLSS\nvngx_dlss.dll` | DLAA (`1:1`) & Upscaling (`< 1.0`) | Presets `Default / E (CNN) / J / K / L / M`, **AdaptiveExp**, **Night-Only HDR LED Guard**, HDR RCAS |
| **AMD FSR 3.1** | NVIDIA (GTX/RTX), AMD, Intel | `FSR\amd_fidelityfx_dx12.dll` *(system DX12)* | Native AA (`1:1`) & Upscaling (`< 1.0`) | Built-in D3D11→D3D12 interop sidecar, **Reactive Mask**, built-in RCAS |
| **Built-in TAA** | Any D3D11 GPU | **None required** | Native AA (`1:1`) | HDR-safe Catmull-Rom, Karis YCoCg variance clipping, geometric depth disocclusion, Anti-Flicker |

### Key Engineering Highlights (`v2.1.0`)
- **3D Rigid-Body Consensus Motion Vectors (up to 32 Simultaneous Objects)** — Tracks up to **32** fast-moving cars, motorcycles, spinning wheels, and pedestrians simultaneously up to **440+ km/h** and across frame-time hitches without sub-mesh cross-matching ghosts.
- **Bounded Scene-Adaptive Exposure (`AdaptiveExp`) + `Night-Only HDR LED Guard`** — Automatically disables `HDR LED Guard` in daylight, overcast, shade, and sunset (`t1.a >= 0.035`) for **0.000% pixel modification and zero daytime texture vibration**, while restoring 1:1 brightness on static and spinning LED wheel spokes in deep night (`23:00`) with `0.00%` highway ghosting.
- **Full `5:4` / `4:3` / `3:2` / `21:9`, `Post FX / Shader Quality: Normal` & Automatic HDR→LDR Composite Discovery** — Accepts stretched aspect ratios cleanly, dynamically learns `Post FX: Normal` / `Shader Quality: Normal` / custom `postfx.fxc` composite passes via strict HDR-float → LDR-UNORM probing, logs exact CRC32s to `ReShade.log`, and pauses jitter automatically if no Post-FX pass is detected.
- **True Frame Scaling Upscaling (`< 1.0`)** — Intercepts composite targets and delivers upscaled output at full monitor resolution with **Live Anisotropic Texture LOD Bias** (no restart needed).
- **Web UI / CEF Device Gate** — Binds strictly to GTA V's native `grcWindow` D3D11 swapchain, ignoring Majestic RP CEF, FiveM NUI, and external overlays.
- **Majestic Studio UI (EN / RU)** — Built-in ReShade overlay (`Home`), 4 quick profiles (`Quality`, `Balanced`, `Night & Rain`, `Max FPS`), live FPS / GPU ms / VRAM telemetry, 6 buffer debug views, `F9` toggle hotkey.

---

## Installation (GTA V Legacy · Singleplayer · FiveM · alt:V · Majestic RP)

### Step 1 — Install ReShade 6 (Full Add-on Support)
- **Majestic RP:** Install ReShade directly inside **Majestic Launcher** *(built-in launcher graphics installer)*.
- **Singleplayer / FiveM / alt:V:** Download **ReShade 6.7.3+ with full add-on support** from [reshade.me](https://reshade.me/) and install it for **DirectX 10/11/12**. *(Standard ReShade without add-on support blocks `.addon64` files.)*

### Step 2 — Choose a Release Package
Go to [**Releases → v2.1.0**](https://github.com/dxrk666/Majestic-Upscaler/releases/latest):
- **`Majestic_Upscaler_v2.1.0_Full_Pack.zip`** — Complete ready-to-use pack (`Majestic_Upscaler.addon64` + `DLSS` + `FSR 3.1`).
- **`Majestic_Upscaler_v2.1.0_Clean_NoProprietaryDLLs.zip`** — Strictly clean archive **without proprietary NVIDIA/AMD DLLs** (MIT-licensed `Majestic_Upscaler.addon64` only; ideal for launcher moderation, TAA-only setups, or bringing your own official `nvngx_dlss.dll` — see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)).
- **`Majestic_Upscaler.addon64`** + **`SHA256SUMS.txt`** — Standalone binary & SHA-256 verification checksums.

### Step 3 — Extract Next to ReShade (`dxgi.dll`)
- **Majestic RP:** `%AppData%\majestic-launcher\Multiplayer\mods\graphics\`
- **GTA V Singleplayer:** Main GTA V directory (next to `GTA5.exe` and `dxgi.dll`)
- **FiveM / alt:V:** Your ReShade plugins/graphics directory (next to `dxgi.dll`)

Expected folder layout:
```text
<graphics_or_game_dir>\
├── dxgi.dll                          (ReShade 6 Full Add-on)
├── Majestic_Upscaler.addon64         (v2.1.0 add-on)
├── DLSS\
│   └── nvngx_dlss.dll                (optional, NVIDIA RTX DLSS / DLAA)
└── FSR\
    └── amd_fidelityfx_dx12.dll       (optional, AMD FSR 3.1 on any GPU via system DirectX 12)
```

### Step 4 — Required GTA V Graphics Settings
In **Settings → Graphics**:
- **DirectX Version:** `DirectX 11`
- **FXAA:** `Off`
- **MSAA:** `Off` *(required — temporal upscaling pauses automatically while MSAA is enabled)*
- **NVIDIA TXAA:** `Off`
- **Post FX:** `High` or higher *(recommended for full HDR bloom/exposure pipeline; `Normal` is supported via automatic HDR→LDR composite discovery in `v2.1.0`)*
- **Shader Quality:** `High` or higher *(recommended)*
- **Anisotropic Filtering:** `x16`

In **Settings → Advanced Graphics → Frame Scaling Mode**:
- `Off (1.000)` → **DLAA / Native AA** (maximum native clarity)
- `5/6 (0.833)` → **Ultra Quality Upscaling** (+15–25% FPS)
- `3/4 (0.750)` or `2/3 (0.667)` → **Quality Upscaling** (+30–50% FPS — ideal for laptop GPUs and 1440p/4K)

Press **`Home`** in-game → open the **`Majestic Upscaler`** tab (switch UI language between **EN** and **RU** in the top-right corner).

---

## Compatibility & Known Limitations

| Component | Status | Notes & Guidance |
|---|---|---|
| **Vanilla / Redux / NVE / QuantV** | Fully Compatible | Reads GTA V's live scene exposure (`VS t1`) and depth directly from D3D11. Works on both `Post FX: Normal` and `High+`. |
| **Aspect Ratios (`16:9`, `16:10`, `5:4`, `4:3`, `21:9`, `32:9`)** | Fully Compatible | Stretched `5:4` and `4:3` on `16:9` displays are fully supported since `v2.0.4`. |
| **ENB Series (`d3d11.dll` / `d3dcompiler_46e.dll`)** | Partial / Hook-Order Sensitive | ENB intercepts `d3d11.dll` and may replace Post-FX/Composite pixel shaders, preventing trigger/exposure detection or conflicting with ReShade 6 Add-ons. Load ReShade as `dxgi.dll` (do not proxy ReShade through ENB) or disable ENB post-processing if the scene fails to attach. |
| **RTSS (RivaTuner / MSI Afterburner)** | Compatible *(with note)* | Works smoothly with standard `Application detection level: Low/Medium` or `Stealth mode`. If ReShade fails to initialize alongside RTSS, set GTA V to `Low` or add an injection delay in RTSS. |
| **NVIDIA App / GeForce Experience Overlay** | Compatible | ShadowPlay & performance HUD work cleanly. Disable *NVIDIA Freestyle / Game Filter* to avoid redundant post-processing overhead. |
| **Discord Overlay / Steam Overlay** | Compatible | Isolated via `device_gate` (`grcWindow` D3D11). If Discord Overlay steals mouse focus in the ReShade `Home` menu, disable hardware-accelerated Discord Overlay for `GTA5.exe`. |
| **Multiple Simultaneous `.addon64` Add-ons** | Depends on Add-on | **Never load two temporal upscalers at the same time** (e.g., `Majestic_Upscaler.addon64` alongside another DLSS/FSR/TAA add-on or CoreFX with upscaling enabled) — both hook the same Post-FX/Composite pipeline and corrupt jitter/camera state. Standard ReShade `.fx` shaders (color grading, LUTs, bloom) work without issue. |
| **MSAA / GTA V Enhanced (DX12)** | Not Supported | Disable MSAA in GTA V settings. Built strictly for **GTA V Legacy (D3D11 x64)**; *GTA V Enhanced (DirectX 12)* already ships native DLSS/FSR. |

---

## Security, Verification & Legal Compliance

- **Security Model ([SECURITY.md](SECURITY.md)):** Exclusively uses the official **ReShade 6 D3D11 Add-on API**. Zero process memory reading/writing, zero code patching, zero input emulation, and zero network connections/telemetry.
- **Hardened & Verifiable Builds:** Built with `/W4 /GS /sdl /guard:cf /LTCG`, `/DYNAMICBASE`, `/HIGHENTROPYVA`, `/NXCOMPAT`, `/CETCOMPAT`, `/Brepro`, `/DEPENDENTLOADFLAG:0x800`, compact static TLS (`< 128 B`) with lazy heap allocation, automated CI via [GitHub Actions](.github/workflows/build.yml), and published `SHA256SUMS.txt`.
- **License Separation ([THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)):** Original source code is [MIT](LICENSE); proprietary NVIDIA DLSS (`nvngx_dlss.dll`) and AMD FSR 3.1 (`amd_fidelityfx_dx12.dll`) runtime DLLs are documented separately, with a clean DLL-free archive included in every release.

---

## Building from Source

Requirements: **Windows 10/11 x64**, **Visual Studio 2022/2026** (MSVC C++20 + Windows SDK `fxc.exe`), **CMake 3.20+**.

```powershell
git clone https://github.com/dxrk666/Majestic-Upscaler.git
cd Majestic-Upscaler

# (Optional) recompile all 9 HLSL SM 5.0 shaders:
scripts\build_shaders.bat

# Build public Release x64 binary + pure-CPU CTest unit suite:
cmake -S . -B build -DMAJESTIC_DEV_CAPTURE=OFF -DMAJESTIC_BUILD_TESTS=ON
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure

# (Optional, local GPU with Windows Graphics Tools) D3D11/D3D12 Debug Layer runner:
cmake -S . -B build -DMAJESTIC_BUILD_GPU_DIAG=ON
cmake --build build --config Release --target majestic_d3d_debug_layer
.\build\Release\majestic_d3d_debug_layer.exe --dll-dir .
```

Output binary: `build\Release\Majestic_Upscaler.addon64`.

---

## Disclaimer

> **Disclaimer:** **Majestic Upscaler** is an independent, non-commercial community project. This add-on is **not an official product** and is not affiliated with, endorsed by, or associated with **Majestic RP**, **Rockstar Games**, **Take-Two Interactive**, **alt:V**, **ReShade (crosire)**, **NVIDIA**, or **AMD**. All product names, technologies (`DLSS`, `FSR`), logos, and trademarks are the property of their respective owners.
> The project operates strictly at the visual rendering level via the official **ReShade 6 Add-on API (DirectX 11)**, does not modify game files or provide any gameplay advantage, and is provided **"AS IS"** under the MIT License without warranties of any kind. Third-party binaries (`NVIDIA DLSS` / `AMD FSR`) are subject to their respective vendors' license terms. Use on third-party servers is at the user's own discretion and risk.
