# Concept Engine — Project Rules

## 1. Mission
Concept Engine is a custom build of **Godot Engine 4.8** (`5ba7e0ac4` / `4.8-rc2`) focused on **3D rendering performance** and custom engine capabilities for a 3D game, while staying a clean, drop-in replacement for stock Godot 4.8.

---

## 2. Non-Negotiable Compatibility Rules

### A. Zero Regressions in the Engine
- **Never break stock Godot 4.8 functionality.** Existing rendering paths (Bilinear, Nearest, FSR 1.0, FSR 2.2, MSAA, TAA, SMAA, FXAA, Forward+, Mobile, Compatibility), physics, scripting, and editor tools must continue to work identically to stock Godot 4.8.
- **Keep all custom overrides strictly scoped.** Any renderer, AA, jitter, or post-process override must apply *only* when a viewport or feature explicitly opts into a custom mode.
- **Dynamic loading & graceful fallbacks.** Optional vendor SDKs (e.g. NVIDIA Streamline / DLSS) must be loaded dynamically at runtime (never statically linked) and fall back cleanly to stock Godot paths when DLLs are missing or on unsupported hardware.

### B. Full Bidirectional Godot 4.8 Project Compatibility (Round-Trip Safe)
Any existing Godot 4.8 project must open and run in Concept Engine without issues — **and must be able to switch back to stock Godot 4.8 at any time with zero breakage, errors, or data loss.**

To guarantee round-trip safety:
1. **Never shift existing enum integer values.** Always append new enum entries at the end (right before `*_MAX`) so serialized integer values in `.tscn`, `.tres`, and `project.godot` remain valid in stock Godot 4.8.
2. **Never change stock `ProjectSettings` defaults.** Default values must match stock Godot 4.8. Any new settings must be purely additive and optional so stock Godot 4.8 safely ignores them if present.
3. **Never alter stock scene, resource, or cache serialization formats.** Do not change `.tscn`, `.scn`, `.tres`, `.res`, or `.import` schemas in ways stock Godot 4.8 cannot load cleanly.
4. **Never require custom engine-only node types or mandatory properties** in game scenes that would cause load failures or stripped nodes when opened in stock Godot 4.8. Prefer runtime opt-in APIs, standard properties, or fallback-safe ProjectSettings.
5. **Keep game projects decoupled from Concept Engine internals.** GDScript/game code using custom features should guard them (e.g. checking `Engine.has_singleton("StreamlineManager")` or falling back cleanly on stock Godot 4.8).

---

## 3. Workspace & Testing Rules
- **Original Game Project is Read-Only:** Never edit, save, re-import, or write inside `D:\Projects\dead-circuit`. Always copy required files into `D:\Projects\Custom Godot\bench\` for testing and benchmarking.
- **Measure Performance Rigorously:** Every performance optimization or rendering feature must be verified with deterministic, apples-to-apples benchmarks (Fullscreen 1440p, matching seed/workload) against the stock baseline binary (`D:\Projects\Custom Godot\bin-stock\godot.windows.editor.x86_64.exe`).
- **Sanity-Check Stock Compatibility:** After engine changes, verify both an unmodified stock Godot 4.8 project and stock rendering modes (e.g. FSR 2.2 / Bilinear) still run cleanly without errors.
- **Keep Handoff Docs Current:** Update `PROJECT_HANDOFF.md` with architectural changes, modified files/hooks, build flags, and benchmark numbers after each milestone.
