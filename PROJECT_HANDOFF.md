# Concept Engine (Custom Godot 4.8 RC 2) — NVIDIA Streamline & DLSS 4.5 Handoff

## Overview
- **Engine Brand**: **Concept Engine** (custom Godot Engine 4.8 RC 2 build with fiery Godot app icon)
- **Base Commit**: `5ba7e0ac415f3c73859c42241a0c4c174f7d29a1` (tag `stock-4.8-rc2`)
- **Working Branch**: `custom/dlss-4.5`
- **Private GitHub Repo**: `https://github.com/GravyDigital/concept-engine` (private)
- **Workspace**: `D:\Projects\Custom Godot`
- **Repository**: `D:\Projects\Custom Godot\godot-rc2-work`
- **Target Platform**: Windows x86_64, Vulkan (`RendererRD`)
- **Streamline SDK Version**: `2.14.16` (`NVIDIA-RTX/Streamline` release `v2.14.16`)
- **Test Hardware**: NVIDIA GeForce RTX 5080 (Driver `621.24`), 16 logical cores, Visual Studio 2022 Community

## Compatibility Guarantees
- `D:\Projects\dead-circuit` was kept strictly **read-only**; all benchmark runs executed in `D:\Projects\Custom Godot\bench\dead-circuit-clean\`.
- Existing `Viewport::Scaling3DMode` / `RSE::ViewportScaling3DMode` enum integer values are **unchanged**:
  - `0` = Bilinear, `1` = FSR 1.0, `2` = FSR 2.2, `3` = MetalFX Spatial, `4` = MetalFX Temporal, `5` = Nearest
  - Appended: `6` = **DLSS (NVIDIA)**, `7` = **DLAA (NVIDIA)**, `8` = `MAX`
- Default `ProjectSettings` (`rendering/scaling_3d/mode = 0`, `rendering/scaling_3d/scale = 1.0`) are untouched.
- `sl.interposer.dll` is loaded dynamically via `LoadLibraryW` + `GetProcAddress` (zero static `.lib` linking). If DLLs are missing or hardware is non-RTX/non-Vulkan, DLSS/DLAA automatically falls back to FSR 2.2 (and Bilinear on Mobile/Compatibility).
- Scoped MSAA/TAA overrides apply **only** to viewports explicitly configured for `DLSS` or `DLAA`.

---

## Build Configuration (`custom.py`)
```python
platform = "windows"
arch = "x86_64"
d3d12 = "no"
accesskit = "no"
target = "editor"
debug_symbols = "no"
```
Build command:
```powershell
$env:GODOT_VERSION_STATUS = "rc2"
python -m SCons -j16 d3d12=no accesskit=no
```
Runtime DLLs (copied from `thirdparty/streamline/bin/x64/` into `bin/` alongside `godot.windows.editor.x86_64.exe`):
- `sl.interposer.dll`, `sl.common.dll`, `sl.dlss.dll`, `sl.dlss_d.dll`, `sl.dlss_g.dll`, `sl.reflex.dll`, `sl.pcl.dll`, `sl.nis.dll`, `sl.deepdvc.dll`, `sl.directsr.dll`, `sl.nvperf.dll`
- `nvngx_dlss.dll`, `nvngx_dlssd.dll`, `nvngx_dlssg.dll`, `nvngx_deepdvc.dll`, `NvLowLatencyVk.dll`

*(Note: Binary DLLs under `bin/` and `thirdparty/streamline/bin/` are excluded by `.gitignore` to keep the GitHub source repository clean; headers and licenses in `thirdparty/streamline/include/` are tracked in source control.)*

---

## Modified Files & Architecture Hooks

### New Self-Contained Module (`modules/streamline/`)
- `modules/streamline/config.py` — Enables `STREAMLINE_ENABLED` on Windows x86_64 Vulkan builds.
- `modules/streamline/SCsub` — Adds `#thirdparty/streamline/include` and `#thirdparty/vulkan/include` to `CPPPATH`; no static `.lib` linking.
- `modules/streamline/register_types.h`, `register_types.cpp` — Registers `StreamlineManager` ClassDB & Engine singleton.
- `modules/streamline/streamline_manager.h`, `streamline_manager.cpp` — Dynamic `LoadLibraryW("sl.interposer.dll")` loader, `slInit` + Vulkan extension requirements query, `slSetVulkanInfo` binding, feature support detection (DLSS, DLSS-RR, DLSS-G/MFG, Reflex, PCL), DLSS 4.5 evaluation (Super Resolution / DLAA, Transformer presets K/L/M, reverse-Z constants, PCL markers), and clean `slShutdown()`.

### Engine Integration Hooks
- `scene/main/viewport.h`, `scene/main/viewport.cpp` — Appended `SCALING_3D_MODE_DLSS` (`6`) and `SCALING_3D_MODE_DLAA` (`7`) and property enum hints.
- `servers/rendering/rendering_server_enums.h` — Appended `VIEWPORT_SCALING_3D_MODE_DLSS` (`6`), `VIEWPORT_SCALING_3D_MODE_DLAA` (`7`), classified as `VIEWPORT_SCALING_3D_TYPE_TEMPORAL`.
- `servers/rendering/rendering_server.cpp` — Bound enum constants; exposed `"DLSS (NVIDIA):6"` and `"DLAA (NVIDIA):7"` in `rendering/scaling_3d/mode` plus `rendering/scaling_3d/dlss_preset` (`0` Default Transformer K/L/M, `1` Force K, `2` Force J).
- `servers/rendering/renderer_viewport.cpp` — Automatic fallback to FSR 2.2 when Streamline/DLSS is unavailable; enforces `1.0` scale for DLAA; scoped MSAA/TAA disable only when DLSS/DLAA is active on a viewport.
- `drivers/vulkan/rendering_context_driver_vulkan.h`, `rendering_context_driver_vulkan.cpp` — Calls `StreamlineManager::pre_vulkan_init()`, registers required Vulkan instance extensions (optional, deduplicated), and delegates `streamline_post_device_init()` -> `slSetVulkanInfo`.
- `drivers/vulkan/rendering_device_driver_vulkan.cpp` — Registers required Vulkan device extensions (optional, deduplicated) and invokes `context_driver->streamline_post_device_init(...)` after `vkCreateDevice`.
- `servers/rendering/renderer_rd/forward_clustered/render_forward_clustered.cpp` — Adds `SCALE_DLSS` so `using_upscaling`, `motion_vectors_required`, and `rb->ensure_upscaled()` activate for DLSS/DLAA viewports.
- `servers/rendering/renderer_rd/renderer_scene_render_rd.cpp` — Schedules DLSS 4.5 / DLAA evaluation right before tone mapping via `RenderingDevice::driver_callback_add(...)` with automatic RenderGraph image layout transitions (`TEXTURE_SAMPLE` for inputs, `STORAGE_IMAGE_READ_WRITE` for output).

### Concept Engine Branding & Icon
- `version.py` — `name = "Concept Engine"` (version string `Concept Engine v4.8.rc2.custom_build.5ba7e0ac4`).
- `platform/windows/godot.ico`, `platform/windows/godot_console.ico`, `main/app_icon.png`, `icon.png` — Custom fiery Godot logo icon ("Godot logo on fire").

---

## Verification & Sanity Checks (Phase 5)
- **`--verbose` Streamline Init**:
  - `Streamline: Loaded sl.interposer.dll (SDK 2.14.16).`
  - `Streamline: slInit succeeded (SDK 2.14.16, 3 Vulkan instance exts, 13 device exts).`
  - `Streamline: Vulkan device bound! Features — DLSS/DLAA: YES, DLSS-RR: NO, DLSS-G/MFG: YES, Reflex: YES, PCL: YES.`
  - `Streamline: slShutdown complete.`
- **FSR 2.2 Sanity Check**: Saltstep loaded and rendered in FSR 2.2 mode (`0.67x`) with `exit 0` and zero regressions.
- **Unmodified Stock Project Sanity Check**: Stock Godot 4.8 project opened and ran cleanly on Concept Engine with `exit 0`.

---

## Benchmark Results — Saltstep (Fullscreen 1440p, Live 6v6 Warfare Bot Match)
**Test Conditions**: `dead-circuit-clean`, Fullscreen `2560×1440`, VSync disabled, deterministic seed `133742`, live 6v6 Warfare TDM bot match (`Game.start_warfare`), 3.0s warmup + 14.0s deterministic camera pass across Saltstep's 3 terraces, RTX 5080 (Driver `621.24`). Results written to `user://bench_results/`.

| Build / Mode | Internal → Output | Avg FPS | 1% Low FPS | Avg Frame Time (ms) | Frames (14s) | Delta vs. Stock |
|---|---|---|---|---|---|---|
| **Stock Godot 4.8 RC 2** (Native Bilinear) | 2560×1440 → 2560×1440 | `77.71` | `2.44` | `12.868` | `1,088` | Baseline |
| **Concept Engine — DLSS 4.5 Quality** (`0.67x`) | 1715×965 → 2560×1440 | **`111.31`** | **`7.15`** | **`8.984`** | **`1,559`** | **+43.2% Avg FPS** |
| **Concept Engine — DLAA** (`1.0x`) | 2560×1440 → 2560×1440 | **`97.09`** | **`6.29`** | **`10.299`** | **`1,360`** | **+24.9% Avg FPS** |

*(Reference static-scene baseline without bots, Stock 4.8 RC 2, 2560×1440 Bilinear 1.0x: `477.62 Avg FPS`, `271.69 1% Low FPS`, `2.094 ms`.)*
