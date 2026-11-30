# Security & Anti-Cheat Transparency Policy

**Majestic Upscaler** is an open-source graphics post-processing and temporal upscaling add-on for **GTA V Legacy (DirectX 11)**. This document formally defines its technical security boundary for players, server administrators, and **Majestic Launcher** moderation review.

---

## 1. Strict Security Boundary

**Majestic Upscaler** operates **exclusively** through the official **ReShade 6 Add-on C++ API** (`reshade::register_addon` / `reshade::register_event`) at the Direct3D 11 rendering layer:

| Capability | Status | Technical Details |
|---|---|---|
| **Process Memory Read / Write** | **NEVER** | Zero calls to `ReadProcessMemory`, `WriteProcessMemory`, `VirtualProtect`, or GTA V memory offsets/pointers. |
| **Game Code Patching / Hooking** | **NEVER** | Zero inline hooks, trampolines, MinHook/Detours, IAT/EAT patching, or game binary modification. |
| **Input Emulation / Automation** | **NEVER** | Zero calls to `SendInput`, `mouse_event`, `keybd_event`, or synthetic input injection. Only reads `GetAsyncKeyState(VK_F9)` when the GTA V window is in the foreground to toggle the upscaler on/off. |
| **Network Access / Telemetry** | **NEVER** | Zero network libraries linked (`ws2_32.dll`, `winhttp.dll`, `wininet.dll`, `urlmon.dll` are completely absent). The add-on makes zero outbound or inbound network connections and collects zero telemetry. |
| **Filesystem Access** | **Local Config & NGX Cache Only** | Reads/writes only `Majestic_Upscaler.ini` in the add-on's own directory, writes NVIDIA NGX cache/logs to `%LocalAppData%\MajesticUpscaler\ngx` (fallback `%TEMP%`), and loads optional vendor DLLs (`DLSS\nvngx_dlss.dll`, `FSR\amd_fidelityfx_dx12.dll`) strictly from the add-on's own directory tree. |
| **CEF / Web UI / Overlay Isolation** | **Enforced** | `device_gate` binds strictly to GTA V's native `grcWindow` Direct3D 11 (`Feature Level 11_0+`) swapchain and ignores Majestic RP's CEF browser windows, NUI, and external overlays. |

---

## 2. How It Works Without Touching Game Memory

All data required for temporal anti-aliasing and upscaling (DLSS / FSR 3.1 / TAA) is observed passively through standard D3D11 ReShade callbacks:
- **Camera & object transforms:** Observed via `on_map_buffer_region` / `on_unmap_buffer_region` on GPU vertex-shader constant buffers submitted by GTA V to Direct3D 11 (the exact same public GPU buffers every graphics debugger sees).
- **Scene color, depth & exposure:** Read from standard D3D11 render targets and shader resource views (`PS t5`, `VS t1`, scene DSV) via `ID3D11DeviceContext`.
- **Rendering:** Dispatches standard HLSL Shader Model 5.0 compute/pixel shaders and vendor upscaler APIs (NVIDIA NGX / AMD FidelityFX) onto GPU textures.

---

## 3. Binary Hardening & Reproducible Verification

Every official release binary (`Majestic_Upscaler.addon64`) is built with MSVC x64 (`/W4 /GS /sdl /guard:cf /O2 /LTCG`) and verified by automated CI (`.github/workflows/build.yml`):

- **PE Security Mitigations:**
  - `/DYNAMICBASE` (**ASLR**)
  - `/HIGHENTROPYVA` (**64-bit High-Entropy ASLR**)
  - `/NXCOMPAT` (**DEP / No-Execute**)
  - `/GUARD:CF` (**Control Flow Guard**)
  - `/CETCOMPAT` (**Intel CET Shadow Stack Compatible**)
  - `/Brepro` (**Deterministic Reproducible PE Timestamps**)
  - `/DEPENDENTLOADFLAG:0x800` (**Restricted DLL Search Order — `LOAD_LIBRARY_SEARCH_SYSTEM32` — prevents DLL planting/hijacking**)
  - Static CRT (`/MT`) with **compact static TLS (< 128 B)** (`Thread Storage Directory`: `40 B`; per-thread camera scratch buffers are lazily heap-allocated on demand).
- **Static Analysis:** Verified with `MSVC /analyze` across all translation units (`0` defects).
- **Minimal OS Imports:** Only standard Windows system libraries (`KERNEL32.dll`, `USER32.dll`, `SHELL32.dll`, `ole32.dll`, `ADVAPI32.dll`, `VERSION.dll`). You can inspect imports yourself on any release binary:
  ```powershell
  dumpbin /imports Majestic_Upscaler.addon64
  dumpbin /headers Majestic_Upscaler.addon64
  ```
- **SHA-256 Verification:** Every GitHub Release publishes `SHA256SUMS.txt`. Verify any downloaded binary before installation:
  ```powershell
  Get-FileHash .\Majestic_Upscaler.addon64 -Algorithm SHA256
  ```
- **Clean Archive Option:** Every release also includes `Majestic_Upscaler_vX.Y.Z_Clean_NoProprietaryDLLs.zip` containing only the MIT-licensed `Majestic_Upscaler.addon64` without third-party proprietary DLLs (see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)).

---

## 4. Reporting a Security Issue

If you discover a potential security vulnerability, crash-inducing bug, or binary integrity concern:

1. **Do not** disclose exploitable details publicly before triage.
2. Open a private security advisory via the repository's **Security → Advisories** tab on GitHub, or contact the maintainer (`@dxrk666`) through GitHub.
3. For ordinary bugs, graphics glitches, or compatibility reports, please use the structured [Bug Report form](https://github.com/dxrk666/Majestic-Upscaler/issues/new?template=bug_report.yml).
