# Concept Engine — Project Rules

## 1. Mission
Concept Engine is a custom build of **Godot Engine 4.8** (`5ba7e0ac4` / `4.8-rc2`) focused on **3D rendering performance, rock-solid stability,** and custom engine capabilities for a 3D game, while staying a clean, drop-in replacement for stock Godot 4.8.

**Performance and stability are equally important.** An optimization that introduces crashes, hangs, memory leaks, race conditions, or undefined behavior is unacceptable.

---

## 2. Non-Negotiable Compatibility & Stability Rules

### A. Stability & Crash-Free Operation
- **Zero crashes or hangs.** Guard all native pointers, Vulkan handles, DLL lookups, and render-graph resources against nulls, invalid RIDs, and device/viewport resizes.
- **Thread safety first.** Never mutate `SceneTree`, `EditorInterface`, or non-thread-safe Vulkan/Streamline state from background threads. Use Godot's render-graph callbacks (`RenderingDevice::driver_callback_add`) and main-thread polling.
- **Clean startup and shutdown.** Release all allocated memory, GPU resources, and dynamically loaded libraries cleanly on exit without leaks or shutdown crashes.
- **Test after every milestone.** Run automated stability, compatibility, and benchmark test suites after changes to verify zero crashes and zero regressions.

### B. Zero Regressions in the Engine
- **Never break stock Godot 4.8 functionality.** Existing rendering paths (Bilinear, Nearest, FSR 1.0, FSR 2.2, MSAA, TAA, SMAA, FXAA, Forward+, Mobile, Compatibility), physics, scripting, and editor tools must continue to work identically to stock Godot 4.8.
- **Keep all custom overrides strictly scoped.** Any renderer, AA, jitter, or post-process override must apply *only* when a viewport or feature explicitly opts into a custom mode.
- **The key rule:** a stock Godot 4.8 project opened or run in the Concept Engine behaves exactly as in stock, and a project used with the Concept Engine still opens and runs in stock 4.8 (only unknown project settings, which stock ignores). Everything custom is opt-in per project or per viewport.
- **Dynamic loading & graceful fallbacks.** Optional vendor SDKs (e.g. NVIDIA Streamline / DLSS) must be loaded dynamically at runtime (never statically linked) and fall back cleanly to stock Godot paths when DLLs are missing or on unsupported hardware.

### C. Full Bidirectional Godot 4.8 Project Compatibility (Round-Trip Safe)
Any existing Godot 4.8 project must open and run in Concept Engine without issues — **and must be able to switch back to stock Godot 4.8 at any time with zero breakage, errors, or data loss.**

To guarantee round-trip safety:
1. **Do NOT save custom properties to built-in nodes:** Never add new exported/serialized properties to stock Godot nodes (`Node3D`, `Camera3D`, `DirectionalLight3D`, `Viewport`, etc.) that get written into `.tscn` or `.tres` files — stock Godot 4.8 will throw unknown-property errors on load.
2. **Do NOT save custom C++ node types into scenes:** Never register custom C++ `Node` classes (`GDCLASS`) that get placed inside `.tscn` trees — stock Godot 4.8 will treat them as missing/broken nodes. Drive standard Godot nodes from C++ managers/singletons instead.
3. **Do NOT depend on custom `ProjectSettings` for gameplay:** Keep all gameplay logic, physics, and scene behavior reliant only on standard Godot settings, `.gd` scripts, and `.tres` resources so projects run identically in regular Godot 4.8. Never change stock `ProjectSettings` defaults.
4. **Do NOT shift existing enum integer values:** Always append new enum options (like `DLSS` and `DLAA`) to the end of existing enums (right before `*_MAX`) so saved integer IDs in `project.godot` and `.tscn` files never change meaning.
5. **Keep everything custom runtime-optional:** Gate new rendering modes and CLI flags behind runtime checks and default-off toggles so opening the project in stock Godot 4.8 works with zero edits or warnings.
6. **Never alter stock scene, resource, or cache serialization formats:** Do not change `.tscn`, `.scn`, `.tres`, `.res`, or `.import` schemas in ways stock Godot 4.8 cannot load cleanly.

---

## 3. Workspace & Testing Rules
- **Test project:** `D:\Projects\ConceptTest` (benchmark: `py -3.11 tools/perf/benchmark.py`, with `GODOT` set to the binary under test). Never edit, save, re-import, or write inside `D:\Projects\dead-circuit`.
- **Measure Performance Rigorously (Mandatory A/B Gate):** Every performance optimization or rendering feature MUST be verified with deterministic, apples-to-apples benchmarks against the stock baseline binary (`D:\Projects\Custom Godot\bin-stock\godot.windows.editor.x86_64.console.exe`) BEFORE keeping it. If any change regresses Native FPS, 1% lows, or visual sharpness, revert or gate it off immediately — never ship unmeasured optimizations. Global Vulkan/swapchain hooks (Streamline) load only for a project that opts in (`rendering/scaling_3d/nvidia_streamline`, default off): any other project runs with none, exactly as on stock. An opted-in project may keep them loaded while the player has DLSS off (they must go in before Vulkan starts), as long as its image and frame time match with them off.
- **Visual Sharpness Gate:** Any rendering change must be visually inspected on a real game scene (not just synthetic checkerboards) to verify zero added blur, shimmer, or editor popup/menu breakage.
- **Sanity-Check Stock Compatibility:** After engine changes, verify both an unmodified stock Godot 4.8 project and stock rendering modes (e.g. FSR 2.2 / Bilinear) still run cleanly without errors.
- **Document Every Difference from Stock Godot 4.8:** Every divergence from stock Godot 4.8 (new modules, modified files/hooks, new `ProjectSettings` / `EditorSettings`, new CLI flags, build options, disabled modules, and behavioral differences) **must be clearly documented** in `PROJECT_HANDOFF.md` so other developers and AI agents can immediately understand and pick up the codebase without guesswork.
- **Keep Handoff Docs Current:** Update `PROJECT_HANDOFF.md` with architectural changes, modified files/hooks, build flags, and benchmark numbers after each milestone.
- **No per-file instruction-set flags:** compile the whole engine with one `/arch` (the `x86_64_avx2` option). Mixing `/arch:AVX2` and baseline files breaks the One Definition Rule for inline header code. The only exceptions are the startup CPU check, mimalloc, and thirdparty code that cannot build with AVX2 (only the thirdparty files, never Godot's own module code around them), and every one goes through `methods.use_baseline_isa()` (see `PROJECT_HANDOFF.md`).
