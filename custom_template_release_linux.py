# Concept Engine — Stripped 3D-Only Vulkan Release Export Template Profile, Linux x86_64 (Steam Deck and desktop Linux)
# Build in WSL Ubuntu with Godot's buildroot toolchain on PATH (glibc 2.34, GCC 15), so the template runs on any
# Linux from glibc 2.34 up, SteamOS included:
#   export PATH=/opt/x86_64-godot-linux-gnu_sdk-buildroot/bin:$PATH
#   scons -j16 profile=custom_template_release_linux.py
# Same game-side stripping as custom_template_release.py. Left out, as SConstruct refuses them off Windows/MSVC:
# x86_64_avx2, use_mimalloc and pgo. The Streamline (DLSS) and FidelityFX (FSR 3) modules are Windows-only and are
# not built.
platform = "linuxbsd"
arch = "x86_64"
target = "template_release"
debug_symbols = "no"
disable_path_overrides = "yes"  # As the official template: --path, --script and override.cfg are refused
opengl3 = "no"  # Vulkan-only 3D release template
accesskit = "no"

# Full 2D-game-only stripping (Control UI, CanvasLayer, SubViewport, TextServer 100% intact)
disable_physics_2d = "yes"
disable_navigation_2d = "yes"
module_godot_physics_2d_enabled = "no"
module_navigation_2d_enabled = "no"
module_tilemap_enabled = "no"
module_gridmap_enabled = "no"
module_mobile_vr_enabled = "no"
module_openxr_enabled = "no"

lto = "full"
# SConstruct always reads custom.py (the Windows editor profile) before this profile, so its Windows-only options
# must be turned off here or the build is refused.
x86_64_avx2 = "no"
use_mimalloc = "no"
pgo = "none"
