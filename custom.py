# Concept Engine: Windows x86_64 editor build profile.
# Use with: python -m SCons -j15 profile=custom.py d3d12=no
#
# The editor opens any Godot 4.8 project, so it keeps every stock module: a project that uses TileMap, GridMap,
# 2D navigation or XR must behave in this editor exactly as in stock. Module trimming belongs only in the
# per-game release template (custom_template_release.py).
platform = "windows"
arch = "x86_64"
target = "editor"
debug_symbols = "no"
d3d12 = "no"  # Must also be given on the command line (the platform default wins over the profile).
accesskit = "no"
opengl3 = "yes"  # The Compatibility renderer stays available.

# Build options (see PROJECT_HANDOFF.md section 1; each still needs its own A/B, see docs/REVIEW_2026-12-08.md #18).
optimize = "speed"
use_mimalloc = "yes"
x86_64_avx2 = "yes"  # AVX2 baseline; the exe refuses to start (with a message) on pre-Haswell / pre-Zen CPUs.
lto = "full"
pgo = "none"
