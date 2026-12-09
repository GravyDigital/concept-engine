<p align="center">
  <img src="icon.png" width="200" alt="Concept Engine logo">
</p>

# Concept Engine

**A custom game engine built on Godot 4.8 RC 2.** It adds NVIDIA and AMD upscaling,
frame generation, a faster build and tools for testing games from the command line. It is made for Windows x86_64,
Vulkan and the Forward+ renderer.

The rule for every change: **a project that does not opt in renders exactly as it does on stock Godot 4.8.** No
stock default is changed. Every custom feature is opt-in, and each speed-up is A/B measured so that the picture
stays the same.

- **Base:** Godot 4.8 RC 2, commit `5ba7e0ac` (tag `stock-4.8-rc2`).
- **Full details:** [`PROJECT_HANDOFF.md`](PROJECT_HANDOFF.md) lists every file that differs from stock, why it
  differs, and the benchmarks.

## Features

### NVIDIA (Streamline SDK 2.14.16)
Opt in per project with `rendering/scaling_3d/nvidia_streamline`. Without that setting there are no hooks, and the
engine behaves as stock. The features are skipped on GPUs that aren't NVIDIA.

- **DLSS 4.5 Super Resolution and DLAA:** new scaling modes `Viewport.SCALING_3D_MODE_DLSS` (6) and `DLAA` (7).
  - The model preset can be the NVIDIA default, K or J (`rendering/scaling_3d/dlss_preset`, or `set_dlss_preset()`
    at runtime).
  - A camera cut resets the history.
  - If an evaluate fails, a bilinear blit fills the output, so it is never left undefined.
- **DLSS Frame Generation:** opt in with `rendering/scaling_3d/nvidia_frame_generation`.
  - Switch it at runtime with `StreamlineManager.set_frame_generation(2..6)`. 6x is the most, on an RTX 50.
    No restart is needed.
  - When it is off it is unloaded, so it costs no frame time.
  - It follows the DLSS view: it stops by itself under another upscaler or in a menu, and comes back with DLSS.
- **Reflex and PC Latency markers:** set with `rendering/anti_aliasing/reflex_mode` (off, on, or on + boost), or
  with `apply_reflex_mode()` at runtime.

### AMD (FidelityFX SDK)
- **FSR 3.1 / FSR 4 upscaling:** new scaling mode `Viewport.SCALING_3D_MODE_FSR3` (8). FSR 4 is used on GPUs that
  support it.
  - The DLLs load only when a viewport first uses FSR 3.
  - A mode that isn't available falls back to stock FSR 2.2.

### Safety and stability
- **Signature checks:** the SDK DLLs load only from the executable's folder, and each one's signature is checked
  first: NVIDIA's embedded signature, and Authenticode for AMD.
- **Clean exits:** the SDKs are shut down in the order NVIDIA requires. This fixes a Streamline crash, and a
  minidump, on every exit.
- **Two stock 4.8 RC 2 exit bugs fixed:** render-thread finalize, and a CanvasTexture double free.
- **One-frame draws:** draws outside the main loop (`RenderingServer.force_draw`) get their own frame token.

### Rendering
- **`RenderingServer.viewport_sdfgi_sample()`:** returns SDFGI's light at given points, computed the same way the
  renderer does. A game can use it to bake SDFGI's look into a lightmap and then turn SDFGI off.
- **`rendering/lightmapping/reflection_probe_ambient`** (opt-in): lightmapped surfaces take reflection-probe
  ambient light, and probe captures stay the same with the bake on or off.

### Faster builds
- **Allocator:** mimalloc (`use_mimalloc=yes`).
- **AVX2:** the whole engine is compiled for AVX2 (`x86_64_avx2=yes`). It checks the CPU at start-up.
- **Link-time optimisation and PGO:** `lto=full`, plus profile-guided optimisation for the release template
  (`pgo=generate|use`). With PGO it is about 4% faster on the CPU than the official GCC-built template.
- **GDScript VM:** stronger inlining (`/Ob3`).
- **Vulkan-only release template:** no 2D physics or 2D navigation. As in the official templates, path overrides
  are disabled, so players can't run their own scripts in the shipped game.

### Command-line tools (editor and debug builds only)
| Flag | What it does |
| --- | --- |
| `--check-scripts`, `--check-scripts-warnings` | Parse and type-check every `.gd` file, then exit. Works on a project that was never opened. |
| `--check-scenes` | Load every scene and resource, and report missing dependencies and errors. |
| `--log-json <file>` | Write every error and warning (optionally prints too) as JSON lines. |
| `--profile-gdscript <file>`, `--profile-gdscript-frames <file>` | A CSV profile of script time, native calls included: per function, or the top 5 functions per frame. |
| `--inspect <port>` | A read-only HTTP/JSON server on 127.0.0.1, for performance, the scene tree, nodes, screenshots and waiting on frames. |
| `--inspect-write` | Adds set, call and input endpoints to `--inspect`. |
| `--offscreen` | Real rendering with no visible window: it never takes focus or the mouse, and screenshots still work. |

With any of these flags, the engine prints `CONCEPT_PIPELINES_SETTLED` once shader pipelines stop compiling, so
benchmarks can start at a known point.

### Branding
- The editor is named Concept Engine, with its own icons and splash.
- Its settings, project list and export templates are kept in `%APPDATA%\Concept Engine`, apart from stock
  Godot's.

## Building
```
python -m SCons -j15 profile=custom.py d3d12=no                      # editor
python -m SCons -j15 profile=custom_template_release.py d3d12=no     # release template
```
Put the SDK runtime DLLs next to the executable. They are listed in `PROJECT_HANDOFF.md`, section 2.

## License
Concept Engine is a modified version of [Godot Engine](https://godotengine.org), and Godot's MIT license and
copyright notices are kept in [`LICENSE.txt`](LICENSE.txt), [`COPYRIGHT.txt`](COPYRIGHT.txt) and
[`AUTHORS.md`](AUTHORS.md). The NVIDIA Streamline and AMD FidelityFX SDKs are under their own licenses. Concept
Engine is not affiliated with or endorsed by the Godot Foundation.
