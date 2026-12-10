# Concept Engine — Stripped 3D-Only Vulkan Release Export Template Profile
# Use with: python -m SCons profile=custom_template_release.py -j16
platform = "windows"
arch = "x86_64"
target = "template_release"
debug_symbols = "no"
disable_path_overrides = "yes"  # As the official template: --path, --script and override.cfg are refused (players cannot run their own scripts)
d3d12 = "no"
opengl3 = "no"  # Vulkan-only 3D release template
accesskit = "no"

# Part A: Full 2D-game-only stripping (Control UI, CanvasLayer, SubViewport, TextServer 100% intact)
disable_physics_2d = "yes"
disable_navigation_2d = "yes"
module_godot_physics_2d_enabled = "no"
module_navigation_2d_enabled = "no"
module_tilemap_enabled = "no"
module_gridmap_enabled = "no"
module_mobile_vr_enabled = "no"
module_openxr_enabled = "no"

# Part B: Core performance + LTO/PGO release build support
use_mimalloc = "yes"
x86_64_avx2 = "yes"  # AVX2 baseline; the exe refuses to start (with a message) on pre-Haswell / pre-Zen CPUs
lto = "full"  # Use lto="thin" when building with use_llvm="yes"
pgo = "none"  # "generate" -> run Saltstep benchmark -> "use" (MSVC only: refused with use_llvm or MinGW)
