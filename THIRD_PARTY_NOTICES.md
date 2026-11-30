# Third-Party Notices & License Separation

The original source code of **Majestic Upscaler** (`src/`, `shaders/`, `CMakeLists.txt`, `scripts/`) is licensed under the **MIT License** (see [LICENSE](LICENSE)).

Third-party headers included in this repository and optional runtime upscaler binaries are **separate works** governed by their own respective licenses and redistribution terms listed below. **The MIT License of Majestic Upscaler does NOT apply to proprietary third-party binaries.**

---

## 1. Compile-Time Headers Included in This Repository

### ReShade 6 Add-on API Headers (`external/reshade/include/`)
- **Copyright:** Copyright (C) 2014 Patrick Mours
- **License:** BSD 3-Clause License — see [external/reshade/LICENSE.md](external/reshade/LICENSE.md)
- **Upstream:** https://github.com/crosire/reshade

### Dear ImGui (`external/imgui/`)
- **Copyright:** Copyright (c) 2014–2025 Omar Cornut
- **License:** MIT License — see [external/imgui/LICENSE.txt](external/imgui/LICENSE.txt)
- **Upstream:** https://github.com/ocornut/imgui

---

## 2. Optional Runtime Upscaler Libraries (NOT Part of Source Tree)

**Majestic Upscaler** dynamically loads optional vendor upscaler DLLs at runtime via `LoadLibraryW` / `GetProcAddress`. None of these binaries are committed to the Git repository, and the add-on operates cleanly without them using its built-in MIT-licensed **TAA** backend.

### NVIDIA DLSS (`DLSS\nvngx_dlss.dll`)
- **Vendor:** NVIDIA Corporation
- **License:** **Proprietary** — governed by the [NVIDIA DLSS SDK License Agreement](https://github.com/NVIDIA/DLSS/blob/main/LICENSE.txt).
- **Redistribution & Clean Package Option:**
  - `nvngx_dlss.dll` is **NOT** covered by the MIT License and is **NOT** included in the Git repository.
  - Every GitHub Release provides a **Clean Archive without proprietary DLLs** (`Majestic_Upscaler_vX.Y.Z_Clean_NoProprietaryDLLs.zip`) specifically for launcher curation, legal review, and environments that prohibit bundling NVIDIA binaries.
  - Users installing the clean archive can obtain `nvngx_dlss.dll` directly from the official [NVIDIA DLSS SDK repository](https://github.com/NVIDIA/DLSS/tree/main/lib/Windows_x86_64/rel) or from any legally owned PC game / NVIDIA App installation and place it in `mods\graphics\DLSS\nvngx_dlss.dll` (or next to `Majestic_Upscaler.addon64`).

### AMD FidelityFX Super Resolution 3.1 (`FSR\amd_fidelityfx_dx12.dll`)
- **Vendor:** Advanced Micro Devices, Inc.
- **License:** MIT License — see [GPUOpen FidelityFX SDK](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/main/license.txt).
- **Note:** Loaded dynamically at runtime only when the user selects **AMD FSR 3.1**; not stored in this Git repository.

### Microsoft DirectX 12 Agility SDK (`FSR\D3D12\D3D12Core.dll`)
- **Vendor:** Microsoft Corporation
- **License:** Microsoft DirectX 12 Agility SDK Redistributable License — see [Microsoft DirectX Landing Page](https://devblogs.microsoft.com/directx/directx12agility/).
- **Note:** Optional runtime dependency for the D3D11→D3D12 interop sidecar when using **AMD FSR 3.1** on older Windows 10 builds; not stored in this Git repository.

---

## 3. Release Archive Matrix (For Launcher Moderators & Compliance)

| Release Asset | Contains `Majestic_Upscaler.addon64` | Contains `nvngx_dlss.dll` / FSR DLLs | Recommended Use |
|---|---|---|---|
| `Majestic_Upscaler_vX.Y.Z_Clean_NoProprietaryDLLs.zip` | Yes (MIT) | **No** | Launcher curation / strict third-party binary policy / TAA-only or BYO-DLL |
| `Majestic_Upscaler.addon64` | Yes (MIT) | **No** | Updating an existing installation or verifying against `SHA256SUMS.txt` |
| `Majestic_Upscaler_vX.Y.Z_Full_Pack.zip` | Yes (MIT) | Yes (separate licenses above) | End-user convenience pack |
| `SHA256SUMS.txt` | — | — | Cryptographic verification of every release file |
