# Majestic Upscaler — Technical Architecture

This document summarizes the rendering pipeline, camera/object tracking, exposure control, and safety mechanisms implemented in **Majestic Upscaler v2.1.0** for GTA V Legacy (D3D11 / ReShade 6).

---

## High-Level Frame Pipeline

```mermaid
flowchart LR
    A["GTA V G-Buffer & Lighting<br/>(Jittered Projection + 3D Object Tracking)"] --> B["Pre-Alpha Depth Copy<br/>(Glass Depth Guard)"]
    B --> C["Post-FX Trigger Hook<br/>(Half-Res Blur / Bloom Entry)"]
    C --> D["motion_vectors.hlsl<br/>Camera + 3D Rigid-Body MVs<br/>+ Reactive + Disocclusion"]
    D --> E1["NVIDIA DLSS<br/>(D3D11 NGX + AdaptiveExp)"]
    D --> E2["AMD FSR 3.1<br/>(D3D12 Shared-Handle Sidecar)"]
    D --> E3["Reference TAA<br/>(Catmull-Rom + Karis YCoCg)"]
    E1 --> F["rcas_sharpen.hlsl<br/>HDR RCAS + Exposure-Normalized<br/>Two-Regime HDR LED Guard"]
    E3 --> F
    E2 --> G["Delivery Back to GTA V"]
    F --> G
    G --> H{"Frame Scaling < 1.0?"}
    H -- "No (1:1 Native)" --> I["Copy / Direct-to-RTV<br/>into GTA V scene_tex"]
    H -- "Yes (< 1.0)" --> J["Bilinear Downsample into scene_tex<br/>+ Composite RTV Redirect to Display Res"]
```

---

## Core Subsystems

### 1. Web UI / Overlay Device Gate (`src/device_gate.cpp`)
Majestic RP and RageMP spawn multiple secondary D3D11 devices for CEF (Chromium Embedded Framework) web UI and overlays inside the `GTA5.exe` process. `DeviceGate` claims **only** the genuine game D3D11 device (created on the `grcWindow` thread with D3D11 Feature Level `11_0+`) and ignores all secondary devices and swapchains.

### 2. Camera & High-Speed 3D Object Tracker (`src/camera_tracker.cpp`)
- Intercepts GTA V's `VS b1` (`g_rage_matrices`) and secondary world/view-projection constant buffers (`b4` instanced wheels, cables, decals) on both immediate and deferred worker threads with lock-free per-thread stripes, runtime SSE4.1 detection for streaming loads, and compact static TLS (`< 128 B`; `TlsData` lazily heap-allocated).
- Injects Halton `(2, 3)` sub-pixel projection jitter (8–32 phases scaled to render/display ratio) strictly inside the main scene target window (`on_scene_depth_ || on_scene_color_`) so offscreen shadow maps and planar reflections never jitter.
- **Pre-Clustered Rigid-Body Consensus (`Pass 1.5 + Pass 2`)**: groups multi-part vehicle sub-meshes (chassis, hood, doors, bumpers, spoilers) into coherent rigid bodies before bounded anchor-consensus temporal matching (`<= 4` anchors starting with `root_part` + early exit on exact consensus) and adaptive frame-time camera cut detection (`15–40 m`). Eliminates sub-mesh cross-matching at **400–450+ km/h** and during frame-time hitches (`95–125+ ms`), verified to `0.00 px` residual error.

### 3. Shared Motion Vectors, Glass Depth & Reactive Mask (`shaders/motion_vectors.hlsl`)
- Reconstructs double-precision unjittered camera reprojection (`CurInvVP * PrevVP`) for static geometry in GTA V's reversed-Z depth buffer (`near = 1.0`, `far = 0.0`).
- Evaluates up to 32 GPU-uploaded 3D oriented bounding boxes (`MovingObjectGPU`, `CB1[288]`) per pixel for moving vehicles and peds.
- Captures pre-alpha opaque depth (`on_copy_resource`) before translucent glass draws to keep vehicle interiors and windshields crisp.
- Generates an `R8_UNORM` reactive mask (glass depth delta, high-HDR emissives, high-contrast speculars) shared by FSR 3.1 and Reference TAA.

### 4. Bounded Scene-Adaptive Exposure (`shaders/exposure_copy.hlsl`) & HDR LED Guard (`shaders/rcas_sharpen.hlsl`)
Deep-night GTA V (`22:00–04:00`) presents an extreme HDR dynamic range challenge for neural upscalers:
- GTA V clamps its artistic linear exposure (`VS t1.r`) to `~2.83` even when average scene luminance (`VS t1.a`) drops to `0.0023`. Passing raw `t1.r` to DLSS puts dark night asphalt below DLSS's disocclusion contrast floor, causing heavy bumper trails at `300+ km/h`.
- Conversely, NVIDIA `AutoExposure` amplifies pitch-black frames by `~600×`, causing DLSS's anti-firefly suppressor to crush 1 px LED wheel spokes by `55×–600×` (erasing static and spinning wheels).
- **Solution (`v2.0.3–v2.0.5`)**:
  1. `exposure_copy.hlsl` computes a bounded physical exposure directly from GTA V's `VS t1` (including pitch-black tunnels where `t1.a == 0.0`):
     $$\text{Exp}_{\text{DLSS}} = \text{clamp}\!\left(\max\!\left(t_1.r,\ \frac{0.18}{\max(t_1.a, 10^{-4})}\right),\ 0.25,\ 16.0\right)$$
     Daylight & dusk stay 100% native (`0.5–4.9`), while pitch-black night rises cleanly to `16.0` (`0.00%` bumper ghosting, `35×` below AutoExp's runaway suppression).
  2. `rcas_sharpen.hlsl` fuses **HDR-aware RCAS** with a **Night-Only Exposure-Normalized Excess-Energy HDR LED Guard** (reading `VS t1` directly on GPU slot `t2`, automatically turning off when `t1.a >= 0.035` for `0.000%` daytime pixel modification):
     - Evaluates unsharpened DLSS energy against unjittered/current HDR input and attenuates RCAS delta on restored LED pixels so RCAS sharpening and LED energy restoration never double-boost thin emissives.
     - High-contrast continuous thin emissives (`contrast >= 10–24×`, continuity-checked via `secondMaxIn` to reject single-frame specular fireflies) recover 1:1 linear HDR energy for both static and spinning LED wheels while preserving original game alpha on 1:1 passes.
     - Dark shadows, asphalt, car bodies, and all daylight surfaces remain untouched (`0.00%` ghost amplification, `0.000%` daytime vibration).

### 5. AMD FSR 3.1 D3D12 Sidecar (`src/d3d12_interop.cpp`, `src/backend_fsr3.cpp`)
Runs `amd_fidelityfx_dx12.dll` on Windows 10/11's system DirectX 12 runtime via NT shared-handle D3D11↔D3D12 textures and shared `ID3D11Fence`/`ID3D12Fence` synchronization, writing motion vectors, reactive mask, and depth directly into shared interop textures to minimize copies.

### 6. Build, Testing & Binary Security Hardening (`CMakeLists.txt`, `tests/`)
- Compiled with MSVC `/W4 /GS /sdl /guard:cf /O2 /GL /Gw` and linked with `/GUARD:CF /DYNAMICBASE /HIGHENTROPYVA /NXCOMPAT /CETCOMPAT /Brepro /DEPENDENTLOADFLAG:0x800 /LTCG /OPT:REF /OPT:ICF` — verified with `0` MSVC `/analyze` warnings and compact static TLS (`< 128 B`, `Thread Storage Directory` `40 B`).
- **Automated Verification (`v2.1.0`)**:
  - `tests/test_cpu_unit.cpp` (`MAJESTIC_BUILD_TESTS=ON`, runs in CI via `ctest`): pure-CPU regression coverage for matrix/CRC32 math, CB table compaction, `441 km/h` + hitch rigid-body consensus, `32`-object capacity, adaptive camera cuts, Config v6 migration, and DXGI format rules.
  - `tests/diag_d3d_debug_layer.cpp` (`MAJESTIC_BUILD_GPU_DIAG=OFF` by default): optional local D3D11 + D3D12 Standard Debug Layer & `ReportLiveDeviceObjects(DETAIL | IGNORE_INTERNAL)` harness exercising full `DLSS -> FSR 3.1 -> TAA -> Off -> DLSS` transitions, resizes, and SRV/RTV/DSV hazard isolation (`0` warnings, `0` errors, `0` COM leaks).
  - Automatic 1-frame HDR-gated diagnostic & auto-learning probe (`dsv == nullptr`, HDR float input → half-res HDR trigger or full-res LDR UNORM composite across `PS t0..t15`) dynamically handles `Post FX = Normal`, `Shader Quality = Normal`, and custom `postfx.fxc` graphics packs, logs exact CRC32s to `ReShade.log`, and pauses camera jitter if no Post-FX pass exists (freed immediately on frame 1 on standard installs with zero overhead).
