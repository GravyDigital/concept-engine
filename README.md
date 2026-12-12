<p align="center">
  <img src="icon.png" width="200" alt="Concept Engine logo">
</p>

# Concept Engine

**A custom game engine built on Godot 4.8 RC 2.** It adds:
- NVIDIA DLSS, DLAA, frame generation and Reflex, and AMD FSR 3.1 / 4 upscaling;
- APIs for games with large numbers of AI characters;
- a faster, PGO-optimised build;
- command-line tools for testing games without a person at the keyboard.

It is made for Windows x86_64, Vulkan and the Forward+ renderer.

The rule for every change: **a project that does not opt in behaves exactly as it does on stock Godot 4.8.**
- No stock default is changed, and every custom feature is opt-in.
- Each speed-up is A/B measured, so the picture stays the same.
- A project can go back to stock Godot 4.8 at any time. No custom property or node type is ever saved into a scene,
  and new enum values are only appended.

- **Base:** Godot 4.8 RC 2, commit `5ba7e0ac` (tag `stock-4.8-rc2`).
- **Downloads:** Windows builds of the editor and the release template, with the SDK DLLs, are on the
  [Releases](../../releases) page.
- **Full details:** [`PROJECT_HANDOFF.md`](PROJECT_HANDOFF.md) lists every file that differs from stock, why it
  differs, and the benchmarks.

## Features at a glance

| Area | What Concept Engine adds | Stock Godot 4.8 |
| --- | --- | --- |
| Upscaling | DLSS 4.5 Super Resolution, DLAA, FSR 3.1 / FSR 4 | FSR 1.0, FSR 2.2 |
| Frame generation | DLSS Frame Generation up to 6x, switchable at runtime, free when off | None |
| Latency | NVIDIA Reflex with PC Latency markers | None |
| Many AI characters | Batched, multithreaded movement and raycasts; a native crowd solver; bulk bone posing; per-object shadow distance; culling feedback; vertex-animation crowds | One call per body, ray and bone |
| Lighting | SDFGI sampling API (bake SDFGI's look into a lightmap); probe ambient over lightmaps | None |
| Build | mimalloc, AVX2, LTO and PGO (release template ~4% faster on the CPU than the official one) | SSE4.2, no PGO |
| Testing | Script and scene checks, JSON logs, GDScript profiler, physics-tick breakdown, HTTP inspector, hidden-window rendering | None |

## Features

### NVIDIA (Streamline SDK 2.14.16)
Opt in per project with `rendering/scaling_3d/nvidia_streamline`. Without that setting there are no hooks, and the
engine behaves as stock. The features are skipped on GPUs that aren't NVIDIA.

- **DLSS 4.5 Super Resolution and DLAA:** new scaling modes `Viewport.SCALING_3D_MODE_DLSS` (6) and `DLAA` (7).
  - The model preset can be the NVIDIA default, K or J (`rendering/scaling_3d/dlss_preset`, or `set_dlss_preset()`
    at runtime).
  - A camera cut resets the history.
  - If an evaluate fails, a bilinear blit fills the output, so it is never left undefined.
  - Without DLSS (another GPU or missing DLLs), DLSS falls back to FSR 2.2, and DLAA falls back to native-resolution
    FSR 2.2.
- **DLSS Frame Generation:** opt in with `rendering/scaling_3d/nvidia_frame_generation`.
  - Switch it at runtime with `StreamlineManager.set_frame_generation(2..6)`. 6x is the most, on an RTX 50. No
    restart is needed.
  - When it is off it is unloaded, so it costs no frame time.
  - It rides on the main window's DLSS view, or on the largest DLSS SubViewport for games that draw their world in
    one. A scope camera or a second window never takes it.
  - It stops by itself under another upscaler or in a menu, and comes back with DLSS.
- **Reflex and PC Latency markers:** set with `rendering/anti_aliasing/reflex_mode` (off, on, or on + boost), or with
  `apply_reflex_mode()` at runtime.
  - Options are sent from the render thread only, and every frame's markers come from one decision.
  - Reflex is forced on while frame generation is loaded.

### AMD (FidelityFX SDK)
- **FSR 3.1 / FSR 4 upscaling:** new scaling mode `Viewport.SCALING_3D_MODE_FSR3` (8). FSR 4 is used on GPUs that
  support it.
  - The DLLs load only when a viewport first uses FSR 3.
  - A mode that isn't available falls back to stock FSR 2.2.
  - Changing sharpness or other viewport settings keeps the upscaler's context and history. Only a real size change
    rebuilds it.
  - `FidelityFXManager.get_sdk_version()` reports the FSR version actually loaded.

### Large numbers of AI characters (opt-in APIs, Jolt Physics)
New calls for games with many bots or NPCs. A project that never calls them pays nothing.

| API | What it does | Measured* |
| --- | --- | --- |
| `CharacterBody3D.move_and_slide_batch(bodies)` | Runs many bodies' `move_and_slide` on worker threads, then applies the results in order. Same results as calling each one. | 65 bodies: 352 → 125 µs |
| `PhysicsDirectSpaceState3D.intersect_rays(from, to, ...)` | Many raycasts in one call, run in parallel, returned as packed arrays (no Dictionary per ray). Usable from GDExtension. | 2,000 rays: 3.0-3.5 → 0.3-0.4 ms |
| `PhysicsBody3D.test_move_batch(...)` | Many `test_move` probes in one call (step climbing, ledge checks). | 65 probes: 180 → 83 µs |
| `CharacterBody3D.skip_unchanged_transform` | Doesn't re-push a body's whole subtree when it didn't move. | |
| `Skeleton3D.set_bone_poses(positions, rotations, scales)` | Poses every bone in one call, marked dirty once. | 100 × 20 bones: 1.04 → 0.33 ms |
| `RenderingServer.skeleton_set_transforms(skeleton, data)` | Uploads all bones as one render command instead of one per bone. | 0.17 → 0.016 ms |
| `GeometryInstance3D.shadow_max_distance` | Stops an object casting shadows beyond a distance from the camera (directional, omni, spot). | |
| `GeometryInstance3D.visibility_feedback`, `is_visible_on_screen()` | The renderer reports whether an object passed frustum and occlusion culling, read without stalling the render thread. Replaces "can the player see this bot?" raycasts. | |
| `CrowdSolver` | A horde's per-tick array math in C++: neighbour grid, separation, pair push, players' space, obstacles with sliding, bounds and pace, bit for bit what the GDScript version gives. Brains stay in script. | 3,000 bodies: 17.0 → 0.57 ms |
| `VertexAnimationBaker` | Bakes a skinned character's poses into textures and makes the shader, so distant crowds draw as one MultiMesh per surface, with no skeletons or GPU skinning passes. | 500 instances, one draw per surface |

\* Tests in `tests/concept/`, Ryzen 7800X3D, compared with the stock way of doing the same work.

Parallel physics runs only on Jolt, on the main thread and without a separate physics thread. Elsewhere the same
calls run serially, with the same results. Every new property is script-only and is never saved into scenes.

### Rendering
- **`RenderingServer.viewport_sdfgi_sample()`:** returns SDFGI's light at given points, computed the same way the
  renderer does. A game can use it to bake SDFGI's look into a lightmap and then turn SDFGI off.
- **`rendering/lightmapping/reflection_probe_ambient`** (opt-in): lightmapped surfaces take reflection-probe ambient
  light, and probe captures stay the same with the bake on or off.

### Engine improvements for every project
These change no behaviour or picture, only cost.
- **Skin upload:** Skeleton3D sends each skin's bones to the renderer in one call instead of one per bone. The data is
  identical.
- **Thread pool:** when the main thread waits on a background job that is still queued behind other low-priority
  jobs (a threaded resource load, for example), that job now runs next instead of the main thread sleeping until a
  slot frees up.

### Safety and stability
- **Signature checks:** the SDK DLLs load only from the executable's folder.
  - NVIDIA's DLLs must carry NVIDIA's embedded signature. AMD's must carry an Authenticode signature whose signer is
    AMD.
  - Each file stays locked from the check until it is loaded, so it can't be swapped in between.
- **Clean exits:** the SDKs are shut down in the order NVIDIA requires. This fixes a Streamline crash, and a minidump,
  on every exit. Streamline is also shut down cleanly if the GPU never bound it.
- **Two stock 4.8 RC 2 exit bugs fixed:** render-thread finalize, and a CanvasTexture double free.
- **Frame-generation safety:**
  - A failed load or unload turns it off for the rest of the run, instead of retrying every frame.
  - Popups and secondary windows never touch it.
- **One-frame draws:** draws outside the main loop (`RenderingServer.force_draw`) get their own frame token.

### Faster builds
- **Allocator:** mimalloc (`use_mimalloc=yes`, MSVC).
- **AVX2:** the whole engine is compiled for AVX2 (`x86_64_avx2=yes`, Windows). It checks the CPU at start-up and
  shows a message on older CPUs.
- **Link-time optimisation and PGO:** `lto=full`, plus profile-guided optimisation for the release template
  (`pgo=generate|use`, MSVC). With PGO it is about 4% faster on the CPU than the official GCC-built template.
- **GDScript VM:** stronger inlining (`/Ob3`).
- **Vulkan-only release template:**
  - no 2D physics or 2D navigation;
  - as in the official templates, path overrides are disabled, so players can't run their own scripts in the
    shipped game.

### Command-line tools (editor and debug builds only)
Release templates don't have these flags. They pass them through to the game like any unknown argument, as stock
does.

| Flag | What it does |
| --- | --- |
| `--check-scripts`, `--check-scripts-warnings` | Parse and type-check every `.gd` file, then exit. Works on a project that was never opened. |
| `--check-scenes` | Load every scene and resource, and report missing dependencies and errors. |
| `--log-json <file>` | Write every error and warning (optionally prints too) as JSON lines. |
| `--profile-gdscript <file>`, `--profile-gdscript-frames <file>` | A CSV profile of script time, native calls included: per function, or the top 5 functions per frame. |
| `--inspect <port>` | A read-only HTTP/JSON server on 127.0.0.1, for performance (including shader-compile stalls), the scene tree, nodes, GPU time, screenshots and waiting on frames. |
| `--inspect-write` | Adds set, call and input endpoints to `--inspect`. They need a random token printed at start, and refuse values that would create objects or load files, and dangerous methods. |
| `--offscreen` | Real rendering with no visible window: it never takes focus or the mouse, and message boxes and native menus never open. Screenshots still work. |

`ConceptFrameProfiler` (an Engine singleton, in every build, off until a script turns it on) splits each physics tick
into its parts: the interpolation pump, physics sync, scripts' physics process, timers, the physics step and the
transform flushes, with counts of the transform notifications and render transforms sent. `take()` returns the
totals since the last call.

With any of these flags, the engine prints `CONCEPT_PIPELINES_SETTLED` once shader pipelines stop compiling, so
benchmarks can start at a known point.

### Branding
- The editor is named Concept Engine, with its own icons and splash.
- Its settings, project list and export templates are kept in `%APPDATA%\Concept Engine`, apart from stock Godot's.
  Games' `user://` folders are unchanged.

## Building
```
python -m SCons -j15 profile=custom.py d3d12=no                      # editor
python -m SCons -j15 profile=custom_template_release.py d3d12=no     # release template
```
Put the SDK runtime DLLs next to the executable. They are listed in `PROJECT_HANDOFF.md`, section 1.

## Tests
`tests/concept/` holds the engine's own checks. Each prints PASS/FAIL and exits 0 or 1:

| Script | Covers | Run with |
| --- | --- | --- |
| `bot_physics_test.gd` | Batched movement, raycasts and probes | `--headless` |
| `bot_render_test.gd` | Bone posing, culling feedback, shadow distance | `--offscreen` |
| `crowd_vat_test.gd` | Vertex-animation crowds | `--offscreen` |
| `crowd_solver_test.gd` | The native crowd solver against its GDScript reference, bit for bit | `--headless` |
| `frame_profiler_test.gd` | The physics-tick timers and counters, with interpolation off and on | `--headless` |

```
godot --headless --path tests/concept --script res://bot_physics_test.gd
```

## License
Concept Engine is a modified version of [Godot Engine](https://godotengine.org), and Godot's MIT license and
copyright notices are kept in [`LICENSE.txt`](LICENSE.txt) and [`COPYRIGHT.txt`](COPYRIGHT.txt) (Godot's own
contributor and donor lists aren't kept in this repository: see [godotengine/godot](https://github.com/godotengine/godot)). The NVIDIA Streamline and AMD FidelityFX SDKs are under their own licenses. Concept
Engine is not affiliated with or endorsed by the Godot Foundation.
