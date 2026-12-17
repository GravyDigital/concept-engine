# Concept Engine (custom Godot 4.8 RC 2): what differs from stock

- **Base:** Godot 4.8 RC 2, `5ba7e0ac415f3c73859c42241a0c4c174f7d29a1` (tag `stock-4.8-rc2`).
- **Branch:** `main` only (GitHub: GravyDigital/concept-engine, private). It holds Gemini's original work and the
  cleaned-up version described here (review of 2026-12-08); the old `custom/dlss-4.5` and `custom/review-fixes`
  branches were folded into it on 2026-12-09.
- **Repository:** `D:\Projects\Custom Godot\godot-rc2-work`. Stock binaries for A/B tests: `D:\Projects\Custom Godot\bin-stock`.
- **Test project:** `D:\Projects\ConceptTest`.
- **Target:** Windows x86_64, Vulkan, Forward+.

The rule for everything below: a project that does not opt in renders exactly as it does on stock Godot 4.8.
No stock default is changed. Every engine-level speed-up must hold without changing the picture.

---

## 1. Build

| Option | Where | What it does |
| --- | --- | --- |
| `use_mimalloc=yes` | `SConstruct`, `platform/windows/detect.py`, `core/os/SCsub`, `core/os/memory.cpp` | `Memory::alloc_static` and friends use mimalloc 3.7.2 (`thirdparty/mimalloc`). |
| `x86_64_avx2=yes` | `SConstruct`, `platform/windows/SCsub`, `platform/windows/cpu_feature_validation.c`, `core/os/SCsub` | Whole engine compiled with `/arch:AVX2` instead of the stock SSE4.2 baseline. MSVC keeps `/fp:strict`, so there is no FMA contraction and float results match stock. The entry shim checks AVX/AVX2/FMA/BMI1/BMI2/F16C/LZCNT/MOVBE plus OS YMM support, and shows a message and exits on older CPUs. The shim and mimalloc (which starts from a TLS callback, before the shim) are built as plain x86-64 (no `/arch`) and outside LTO, so an old CPU gets the message, not a crash. Windows only: SConstruct refuses it on other platforms, which have no CPU check. Any change of a file's ISA goes through `methods.use_baseline_isa()` (`level="sse4.2"\|"x86-64"`, `strip_lto`); there are no other per-file `/arch` flags. |
| `lto=full` | stock option | Whole-program optimisation. |
| `pgo=none\|generate\|use` | `SConstruct`, `platform/windows/detect.py` | MSVC `/GL` + `/LTCG /GENPROFILE` / `/LTCG /USEPROFILE`. MSVC's own compiler only (SConstruct refuses it with MinGW or `use_llvm`; `use_mimalloc` is MSVC-only too). The shipped release template is built with `pgo=use` (see "PGO" below): it is what makes it faster than the official template on the CPU. |
| `/Ob3` on the GDScript VM | `modules/gdscript/SCsub` | Stronger inlining for `gdscript_vm.cpp` and `gdscript_function.cpp` (MSVC only). |

Profiles:
- `custom.py`: editor. Keeps every stock module, so any 4.8 project behaves in it as in stock. Tracked in git
  (it is in `.gitignore`, so add it with `git add -f`).
- `custom_template_release.py`: Vulkan-only release template. Also drops 2D physics and 2D navigation.
- `custom_template_release_linux.py`: the same release template for Linux x86_64 (Steam Deck), built in WSL (see
  "Linux release template" below).

ConceptTest uses none of the modules the release template disables (checked 2026-12-08).

Not yet A/B measured on their own: `use_mimalloc` and `/Ob3` (review finding 18). The PGO numbers in section 5
measure the whole release template against the official one, not each option.

Build commands. `d3d12=no` has to be given on the command line, because the platform default wins over the profile.

    python -m SCons -j15 profile=custom.py d3d12=no
    python -m SCons -j15 profile=custom_template_release.py d3d12=no

`custom_template_release.py` sets `disable_path_overrides=yes`, as the official templates do: `--path`, `--script`
and `override.cfg` are refused, so players can't run their own scripts in the shipped game.

### Linux release template (Steam Deck), added 2026-12-12

Built on this PC in WSL (`Ubuntu-26.04`) with Godot's own buildroot toolchain
(`godotengine/buildroot` release `godot-2026.05.x-1`: GCC 15.2, glibc 2.34, unpacked in
`/opt/x86_64-godot-linux-gnu_sdk-buildroot` and relocated with its `relocate-sdk.sh`). The exe needs nothing newer
than glibc 2.34, so it runs on SteamOS and on desktop Linux from that up. Build from a clone on WSL's own disk
(a build on `/mnt/d` is far slower), as root:

    git clone "/mnt/d/Projects/Custom Godot/godot-rc2-work" /root/concept && cd /root/concept
    export PATH=/opt/x86_64-godot-linux-gnu_sdk-buildroot/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
    scons -j15 profile=custom_template_release_linux.py

About 5 minutes with full LTO; the result is `bin/godot.linuxbsd.template_release.x86_64`. Differences from the
Windows template: no `x86_64_avx2`, `use_mimalloc` or PGO (SConstruct refuses them off Windows/MSVC; the profile
turns them off because SConstruct always reads `custom.py` first), and no Streamline or FidelityFX modules
(Windows-only), so DLSS, DLAA and FSR 3 aren't available: a game asking for DLSS/DLAA or FSR 3 gets FSR 2.2 (one
warning). Copy the result to `bin/` (from WSL: `cp bin/godot.linuxbsd.template_release.x86_64 "/mnt/d/Projects/Custom
Godot/godot-rc2-work/bin/"`); the release script then packs it as `ConceptEngine-<hash>-export-templates-linux-x86_64.zip`,
after checking its version hash is the release commit (`--no-linux` leaves it out). Test in WSL with lavapipe (CPU
Vulkan, about 2 fps): `VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.json ./Horde.x86_64`; a quick headless run
checks startup and exit.

### PGO (the release template)

Without PGO the MSVC-built template is about 5% slower on the CPU than the official one, which is built with
GCC 16 and LTO. With PGO it is about 4% faster (section 5). The profile is `bin/godot.windows.template_release.x86_64.pgd`.
After any engine change that touches hot code, retrain:

1. `python -m SCons -j15 profile=custom_template_release.py d3d12=no pgo=generate`
2. Put the instrumented exe (renamed to the game's name), the game's `.pck`, the SDK and addon DLLs, and the
   matching toolset's `pgort140.dll` in one folder. The toolset is the one SCons reports ("Visual Studio 14.5"),
   `VC/Tools/MSVC/14.51.*/bin/Hostx64/x64`.
3. Play the benchmark there windowed: native, DLSS Quality and DLSS Ultra Performance were used, about 10 min each,
   because the instrumented build loads slowly. Each clean exit writes a `godot.windows.template_release.x86_64!N.pgc`
   next to the exe.
4. Copy the `.pgc` files to `bin/`, then for each one run `pgomgr /merge <file.pgc> godot.windows.template_release.x86_64.pgd`.
   Do the same for the `.console` ones. Then delete the `.pgc` files.
5. `python -m SCons -j15 profile=custom_template_release.py d3d12=no pgo=use`. Check that the link reports
   "100.0% ... optimized using profile data".

Functions changed since training are compiled without profile data, which is still correct, just slower.

**Shipping it (done in ConceptTest, 2026-12-08):**
- The "Windows Desktop" preset's `custom_template/release` points at `bin/godot.windows.template_release.x86_64.exe`.
  The debug template is still the official one.
- `addons/concept_engine` is enabled. It is an EditorExportPlugin, stock-safe, and excluded from the pack. It copies
  the SDK DLLs from the template's folder next to the exported exe. It does nothing when the preset uses the
  official template.
- A real export from the Concept editor shipped all 9 DLLs.
- The exported game started with "DLSS/DLAA: YES, Reflex: YES" and FSR 4.1.2, and exited with code 0 and no errors.

The DLLs that must sit next to the game exe:
`sl.interposer.dll`, `sl.common.dll`, `sl.dlss.dll`, `sl.reflex.dll`, `sl.pcl.dll`, `nvngx_dlss.dll`,
`NvLowLatencyVk.dll`, `amd_fidelityfx_loader_vk.dll` and `amd_fidelityfx_upscaler_vk.dll`, plus `sl.dlss_g.dll` and
`nvngx_dlssg.dll` for frame generation. Without them the game still runs, but DLSS and FSR 3 fall back to FSR 2.2
(and frame generation reports unsupported).

### Publishing a release (GitHub, then Discord)

Builds go out as GitHub releases on GravyDigital/concept-engine, tagged `concept-<7-char hash>` of the commit they
were built from. The project manager's update check compares that hash with its own build's and offers the
editor zip. Each release is posted to the Concept Discord's #github-engine.

1. Push the commit, then build both from it: `python -m SCons -j15 profile=custom.py d3d12=no` (editor, full
   LTO) and `python -m SCons -j15 profile=custom_template_release.py d3d12=no pgo=use` (template). The editor exe
   can't be replaced while an editor or a game run uses it: check first.
2. Write the notes (what each zip is, then "New since `<last release>`") without checksums, and dry-run:
   `py -3.11 .github/scripts/concept_release.py --notes notes.md --dry-run`. It checks that both builds are from
   the same pushed commit with no uncommitted changes (a build made from a dirty tree reports `-dirty` at the end of
   `--version` and is refused, and so is a dirty working tree: commit, rebuild, then publish), packs the two zips (each exe with its `.console` wrapper and the 11 runtime DLLs), and
   prints the notes with their SHA-256 lines.
3. Publish: the same without `--dry-run`. It runs `gh release create`, then posts the release to Discord with
   `.github/scripts/discord_release.py`.

The Discord post runs on this PC because GitHub Actions is off for the repo (no minutes left). The webhook URL
is read from `DISCORD_WEBHOOK_URL`, or else from `%USERPROFILE%\.config\concept-engine\discord_webhook` (one line,
outside the repo, never committed). To post a release that already exists:
`py -3.11 .github/scripts/discord_release.py --tag concept-<hash>` (add `--dry-run` to see the message first).
`.github/workflows/concept_discord_release.yml` does the same from GitHub if Actions is ever turned on. Then
publish with `--no-discord`, or each release posts twice.

---

## 2. Upscalers: DLSS / DLAA (NVIDIA) and FSR 3.1 / 4 (AMD)

New scaling modes are appended to the enum, so stock values keep their meaning:
`Viewport.SCALING_3D_MODE_DLSS = 6`, `DLAA = 7`, `FSR3 = 8`.

These files carry the enum and its hints: `scene/main/viewport.*`, `servers/rendering/rendering_server_enums.h`
and `rendering_server.cpp`.

If a mode isn't available, `RendererViewport` falls back to FSR 2.2. That covers no supported GPU, no runtime
DLLs, a stereo viewport, or the Mobile/Compatibility renderer. DLSS/FSR 3 viewports turn 3D MSAA off internally.

### Runtime files (next to the executable)
- **Streamline:** `sl.interposer.dll`, `sl.common.dll`, `sl.dlss.dll`, `sl.reflex.dll`, `sl.pcl.dll`, `nvngx_dlss.dll`,
  `NvLowLatencyVk.dll`, and for frame generation `sl.dlss_g.dll` and `nvngx_dlssg.dll` (SDK 2.14.16 production).
- **FidelityFX:** `amd_fidelityfx_loader_vk.dll`, `amd_fidelityfx_upscaler_vk.dll`.
- Both SDKs are loaded only from the executable's folder. Each DLL's signature is checked before loading:
  Streamline's embedded NVIDIA signature, and Authenticode for AMD. Nothing is linked statically.

### `modules/streamline` (`StreamlineManager`, Engine singleton)
- **Features:** DLSS Super Resolution / DLAA, Reflex, PCL and (opt-in) DLSS Frame Generation. DLSS-RR, DeepDVC and NIS are not loaded.
- **Start-up:** `pre_vulkan_init()` runs before the Vulkan instance, and never in the project manager. It uses
  manual hooking. It first lists the DXGI adapters, and skips Streamline (no interposer load, no hooks) when
  there is no NVIDIA GPU. If DXGI can't tell, it goes on as before.
  - `RenderingContextDriverVulkan` adds Streamline's instance extensions.
  - `RenderingDeviceDriverVulkan` adds its device extensions and the `timelineSemaphore` feature when
    Streamline needs it. It also calls `post_vulkan_device_init()` → `slSetVulkanInfo`.
  - It takes Streamline's proxies for the five swapchain functions and uses them for the main window's swapchain only
    (`_swap_chain_functions()`), so `presentCommon` runs every frame. Every other window's swapchain (native popups,
    a second `Window`) keeps the loader's functions. When one present holds the main window and other windows,
    `_queue_present()` splits it: the others go to the loader in one call, the main window to Streamline alone, each
    waiting on its own present semaphore (DLSS frame generation handles a single swapchain). A present with no
    command buffers (a separate present queue) has no per-swapchain semaphores, so an empty submit first waits on
    the frame's semaphores and signals one per swapchain.
  - Only the first (main) device binds. RenderingDevices created later never do.
- **Frames:**
  - `Main::iteration()` calls `begin_frame()`: a new frame token, plus Reflex sleep and SIMULATION_START when Reflex is on.
  - `RenderingServerDefault::draw()` sends SIMULATION_END and hands the token to the render thread
    (`_draw_streamline`), which sends RENDERSUBMIT_START/END and PRESENT_START/END around `end_frame`.
- **DLSS dispatch:**
  - In `RenderForwardClustered::_render_scene`, the `SCALE_DLSS` branch next to stock FSR 2.2, through
    `driver_callback_add`. Inputs are read in SHADER_READ_ONLY layout; the output is written in GENERAL.
  - Before it, `CopyEffects::derive_invalid_motion_vectors` fills sky / unwritten motion vectors
    the same way FSR 2.2 does. That shader is compiled on first use.
  - Each `RenderSceneBuffersRD` gets its own upscaler viewport id and keeps it for its life; it changes only when
    the scaling mode changes (the old one's resources are freed four frames later). A size change keeps the id:
    FSR re-creates its context only when the sizes change, DLSS takes sizes through its options, and the history
    resets for one frame. Other reconfigures (sharpness, mip bias, AA) keep both context and history.
  - A camera cut resets the history: more than 5 m of movement or roughly 75° of rotation in one frame.
  - If an evaluate fails, a bilinear blit fills the output instead, so it is never left undefined.
- **Reflex threading:** the main thread only records the requested mode. The render thread sends Reflex options (in
  `begin_render_frame`). `begin_frame` stores the mode it acted on with the frame token (a ring of 8 slots), and the
  render thread's markers use that, so the six markers of one frame always agree.
- **Settings:**
  - `rendering/scaling_3d/dlss_preset`: 0 = NVIDIA default, 1 = force K, 2 = force J.
  - `rendering/anti_aliasing/reflex_mode`: 0 = off (default), 1 = on, 2 = on + boost.
  - Both are read once at start-up. At runtime: `set_dlss_preset()` and `apply_reflex_mode()`.

#### DLSS Frame Generation (added 2026-12-09)
- **Opt-in:** `rendering/scaling_3d/nvidia_frame_generation` (default `false`, needs `nvidia_streamline`; never in the
  editor). Off, nothing below happens and the start-up line says "frame generation: not loaded".
- **Start-up, when on:** `kFeatureDLSS_G` is requested. The Vulkan driver then:
  - creates Streamline's extra queues (1 graphics, 2 compute; no optical-flow queue) after Godot's own, in the same
    families, and enables `synchronization2` when Streamline asks for it;
  - re-creates each window surface through Streamline's `vkCreateWin32SurfaceKHR` proxy (DLSS-G finds the window
    from the surface), in `RenderingContextDriverVulkanWindows::streamline_surfaces_rebind`.
  - Then DLSS-G is **unloaded** (`slSetFeatureLoaded(false)`) until the game turns it on. Loaded-but-off cost about 7%
    of frame rate (its swapchain hooks), so it is only loaded while in use.
- **Runtime:** `StreamlineManager.set_frame_generation(multiplier)` (0 off, 2..`get_frame_generation_max()`; 6x on an
  RTX 50). Turning it on loads DLSS-G and turning it off unloads it, each in a swapchain re-creation the driver
  forces (`take_swapchain_rebuild` / `swapchain_before_create`, GPU idle). It runs on the DLSS/DLAA view only; with
  no DLSS evaluate for 3 frames (FSR, a menu) it stops and unloads, and comes back with DLSS. It rides on one DLSS view,
  chosen from the last frame's candidates: the main window's root view if it has DLSS, otherwise the largest DLSS
  SubViewport (ConceptTest draws its world in a full-screen SubViewport, `WorldView`; a scope camera's smaller one
  never takes it). Views in other windows never do. The swapchain proxies are used only for
  the main window's swapchain (create, images, acquire, present, destroy), so popups and secondary windows never go
  through them. (Before 2026-12-12 every swapchain did: with frame generation on, a native popup's swapchain couldn't be
  created at all, `VkResult -3` every frame.) **NVIDIA driver workaround (exit crash):** once DLSS-G has been loaded
  in a run, a native window opened later (a popup with `embed_subwindows=false`, a second `Window`) makes the
  driver's `vkDestroyDevice` crash at exit (`nvoglv64.dll`, RTX 5080, driver 621.24). It happens even if the window
  closed long before, if its swapchain was never presented, if frame generation was off by then, and with
  `slShutdown` skipped or Streamline's DLLs kept loaded, so it isn't the shutdown order. Reflex alone doesn't do it.
  The Vulkan driver sets `skip_device_destroy` when any other window's swapchain is made after DLSS-G first loaded
  (`StreamlineManager::was_frame_generation_loaded()`, which stays true for the rest of the run). In that case its
  destructor frees everything on the device but leaves the `VkDevice` itself for the OS to free at exit, with a
  verbose line saying so. This covers only the main device, the one Streamline is bound to, and it lives until exit.
  Without DLSS-G, or with no second native window, the device is destroyed as on stock. The check is a little
  broader than the crash: a window opened before DLSS-G loaded and only resized since didn't crash, but it is
  still covered. ConceptTest embeds its subwindows, so it never makes a second swapchain. Freeing the viewport that carries it (a quality
  or scale change) stops it at once. A failed DLSS-G load or unload turns frame generation off for the rest of the
  run. Reflex is forced on while DLSS-G is loaded. Depth and motion vectors are tagged `eOnlyValidNow` while it runs. A real swapchain re-creation
  (resize) turns it off first; the retries of a minimized window don't.
- **Not done:** no hudless buffer or UI tag, so HUD elements may smear in generated frames.
- **Measured (ConceptTest, SALTSTEP 1080p DLSS Quality, RTX 5080, window in front):** loaded-but-off vs setting off,
  six paired runs: 382 vs 387 fps, inside the run-to-run noise (±10%). On/off/4x/FSR switches each happen once, with
  no flapping.

### `modules/fidelityfx` (`FidelityFXManager`, Engine singleton)
- **Scope:** FSR 3.1 / 4 upscaling only. Frame generation was removed.
- **Contexts:**
  - One per viewport id, created on the render thread by `prepare_viewport()` before the dispatch is queued.
    A resize re-creates it; the old one is destroyed once the GPU is done with it.
  - Flags: HDR, inverted depth and auto exposure. Motion-vector scale is the render size, as in FSR 2.2.
- **Loading:** `register_device()` (from the Vulkan driver) only records the device. The DLLs are loaded and
  `ffxQuery` runs the first time something asks: `is_fsr3_supported()` or `prepare_viewport()` for an FSR 3 viewport.
  A project that never uses FSR 3 never loads them. A size whose context creation failed isn't retried every frame.
- **Deferred frees:** `RenderingServerDefault::_draw()` calls `process_deferred_frees()` at the start of every frame.
- **Missing input:** no reactive mask. Godot's is an alpha-swizzled view of the colour image, which FSR would read as red.
- **Velocity buffer:** in DLSS and FSR 3 modes, `derive_invalid_motion_vectors` writes into the scene's velocity
  buffer in place before the upscale. Anything that reads that buffer later in the frame (a custom compositor effect,
  for example) sees the filled-in vectors, not the raw ones. Stock modes are untouched (review finding 14).

### Shutdown
`RenderingServerDefault::_finish()` calls the new `RenderingDevice::shutdown_external_sdks()` on the render
thread. That happens right after the rasterizer is finalized: every viewport's upscaler resources are freed by
then, and every swapchain and surface still exists. NVIDIA's docs require that order. Before this, Streamline
was shut down after the swapchains, crashed in `sl.common` and wrote a minidump to
`C:\ProgramData\NVIDIA\Streamline\` on every exit, even with DLSS off.
- `RenderingDevice::shutdown_external_sdks()` waits for every frame, begins a new one (`screen_free` and
  `finalize` still record after it), then calls `RenderingDeviceDriver::shutdown_external_sdks()`.
- The Vulkan driver shuts down FidelityFX, then Streamline. Each waits for the device to go idle first.
- It then stops using Streamline's swapchain proxies (`device_functions` always keeps the loader's own), so
  `screen_free` doesn't call into the unloaded interposer.
- `RenderingDevice::finalize()` and the driver's destructor make the same call, as a fallback.
- After DLSS-G has been loaded and a second native window opened, the main `VkDevice` is not destroyed at exit
  (NVIDIA driver crash workaround, see `modules/streamline` above).
- `RenderingDeviceDriver::has_external_sdks()` (new virtual, `false` by default) says whether anything is bound.
  When nothing is, `shutdown_external_sdks()` returns at once, so a stock project's exit takes the stock path.

### Frame tokens
A draw outside `Main::iteration()` (`RenderingServer.force_draw()`, which ConceptTest uses while a test
window is tucked away) used to reuse the last main-thread token. Streamline then logged "Setting different
'common' constants multiple times within the same frame is NOT allowed!". When the render thread is handed the
same frame index twice, it now takes a fallback token of its own.

### Device features
Streamline asks for `descriptorIndexing`, the Vulkan 1.2 umbrella name. The driver now chains
`VkPhysicalDeviceDescriptorIndexingFeatures`, which turns on every sub-feature the GPU supports.
Before this, DLSS reported "not enabled" and stayed off.

---

## 3. Other engine changes
- **Stock 4.8 RC 2 bug fixed: double free at exit from a lambda that outlives its script** (added 2026-12-16,
  `modules/gdscript/gdscript.cpp`, `~GDScript`). A lambda or method Callable kept where it outlives its script
  (another script's static variable, cleared by `GDScriptLanguage::finish` after that script is gone) stayed linked
  in the dead script's `func_ptrs_to_update` list, so its destructor erased an element of a freed list. glibc
  caught it: Horde's Linux export aborted on every exit ("double free or corruption (!prev)", backtrace through
  `UpdatableFuncPtr::~UpdatableFuncPtr` from `GDScriptLanguage::finish`). On Windows the same free went unnoticed.
  `~GDScript` now unlinks them after `clear()` (which already nulls their function). Checked: Horde's Linux export
  (symbol build) exited cleanly in 3 of 3 runs, against an abort in each of 4 before.
- **Frame fence stall log** (added 2026-12-14, `drivers/vulkan/rendering_device_driver_vulkan.{h,cpp}`).
  `fence_wait` first waits 5 s, then without a limit as stock. If the 5 s pass, it logs one error, "Vulkan fence
  stall: ...", with what the fence's submission waited on (swapchain image semaphores, other semaphores), how
  many swapchains it presented and the present result, whether Streamline presented it, the last image acquire
  result, and the thread; a second error says when the stall ended. Errors flush godot.log, so a freeze leaves
  the line on disk. Why: Horde froze on concept-bfade5e (14 Dec, DLSS SR on, separate render thread): the PDB
  rebuild of that release put the render thread in `_stall_for_frame` -> `fence_wait` (vkWaitForFences with no
  limit), every other thread idle, no TDR, nothing in the log: a GPU queue waiting on something never signaled.
  Cost: a few integer stores per submit; a normal frame never waits 5 s (Windows resets a GPU after 2 s of work).
  Checked: with the limit forced to 1 ms in a test build, 30 lines in 600 Horde frames with sensible values
  (the frame fences show 1 swapchain presented through Streamline, 1 image semaphore tied to the fence);
  without it, 0 lines. To read a release dump: `bin/godot.windows.editor.x86_64.sym.{exe,pdb}` is bfade5e rebuilt
  with `debug_symbols=yes extra_suffix=sym linkflags=/OPT:ICF`; its function table matches the release exe.
- **Frame fence stall recovery** (added 2026-12-17, `drivers/vulkan/rendering_device_driver_vulkan.{h,cpp}`,
  `_concept_recover_fence_stall`). After the stall log line above, instead of waiting forever, the driver works
  out which semaphore the stuck frame is missing and signals it from a spare queue. Why: Horde froze for good three
  times (17 Dec on an RTX 5080, twice on 14 Dec on Callum's RTX 3080), each time with OBS-style capture layers
  stacked in the Vulkan chain (OBS's hook plus a second one, from another app or Overwolf) and Streamline's
  interposer. The stall line each time: the frame fence's submission waited on 0 image semaphores and 1 other,
  with 1 image semaphore tied to the fence. That is a frame split into chained command buffers: the first waited
  on the swapchain image's acquire semaphore, the last only on the chain. The test switch below gives exactly that
  line, so the likeliest cause is an acquire semaphore whose signal stays pending forever in a layer.
  How: every submission records what it waited on (image acquire semaphores; semaphores from fenced submissions,
  i.e. transfer workers, with that fence's submission count; semaphores from unfenced ones, the chain), and the
  fenced one hands its frame's list to its fence. On a stall: if a transfer submission the frame waits on hasn't
  finished either, that queue is the one stuck (a GPU hang) and it doesn't recover. Otherwise it signals the frame's
  image semaphores in an empty `vkQueueSubmit` on another hardware queue (one the engine doesn't use first), waits
  5 s more, then marks the swapchains for remaking and swaps the semaphores for new ones. The old ones are kept,
  not destroyed, until the device goes, since the stuck signal may still land on them. One error line says it
  recovered, or why not, and then it waits without a limit as stock. Note that double-signaling a binary semaphore
  is outside the Vulkan spec. It only happens here after 5 s of a frozen game, when the other choice is the game
  never moving again.
  Found while testing: NVIDIA's driver doesn't block on a binary semaphore that nothing signals (an acquire told to
  signal a fence instead didn't stall at all), so a dropped signal alone doesn't explain the freeze. A signal
  that's pending and never completes does.
  Test switch: `CONCEPT_TEST_DROP_ACQUIRE_SIGNAL=<n>` (environment). The n-th image acquire signals a throwaway
  semaphore instead. A spare queue waits on that, then on a timeline semaphore nothing signals, before signaling
  the real one. Timeline semaphores are switched on only with the switch set. After recovering, it lets the stuck
  signal land late, on the retired semaphore. Needs two spare queues (NVIDIA has them).
  Checked (Horde Sunfall, 30 s autotest, test build): with `=2000`, the stall line matches the field one, then
  "recovered after 5.0 s", and the run goes on to its end at 367 fps average with a clean exit. Without the
  switch, no stall lines; Horde's nine `--check` levels (60 s each) ALL PASS, 0 SCRIPT ERROR, 0 stall lines.
  Cost: per submit, a few stores and one hash insert per signaled semaphore; per frame, one small copy.
- **Stock 4.8 RC 2 bug fixed: shader cache shared by two processes** (added 2026-12-13,
  `servers/rendering/renderer_rd/shader_rd.cpp`). Copies of a game with the same name share
  `user://shader_cache` (a second checkout, an editor run next to a test). A game writes cache files in place,
  and Windows lets others read them meanwhile. So a process starting while another was writing could read a
  half-written file, which has no checksum. Twice in Horde runs that overlapped another Horde starting up, a run
  then logged "Uniforms were never supplied for set (4)" on about 50 draws a frame for the whole run (no engine
  shader has a set 4: a garbage layout), at 8-14 fps; the next run was clean. An export shows no error, and the
  bad draws are left to the GPU. Now `_save_to_cache` writes a temporary file and renames it into place, or drops
  it if the rename fails (the file is then open in another process, which has a complete copy). A process that
  loses the race to make a cache folder no longer turns its cache off for the run ("Unable to create shader
  cache directory"). Not reproduced on demand: a hand-torn file was rejected and recompiled, so the exact
  interleaving is unconfirmed. Checked: cold then warm run (164 files written, then 0 misses, no `.tmp` left);
  four rounds of three games started together on an empty shared cache, 0 errors.
- **Feature tag `concept_engine`** (added 2026-12-13, `core/os/os.cpp`): `OS.has_feature("concept_engine")` is
  always true, so a project can set values for this engine only through feature overrides that stock Godot
  ignores. Horde uses `rendering/driver/threads/thread_model=1` plus `thread_model.concept_engine=2`: stock 4.8
  with the separate render thread floods "buffer_update can only be called from the render thread" (fixed here).
  Overrides are resolved when a setting is read (`get_setting_with_override`), so this one is in place by
  `Main::setup2`. Exports keep override keys, so exported games resolve it at run time too.
- **Pipeline cache:** back to stock (`update_pipeline_cache` and `_save_pipeline_cache`). The custom mutex and 2 s
  throttle were never A/B measured.
- **`Node3D`:** stock (see section 5, "engine changes after the GPU-time work").
- **GDScript profiler:** `profiling_get_accumulated_data` and `profiling_get_frame_data` stop at `p_info_max` for
  native calls too (they wrote past the caller's array).
- **`RenderingDeviceDriver::command_buffer_get_native_handle()`:** new virtual, so the SDKs can record into Godot's command buffer.
- **Two stock 4.8 RC 2 exit bugs fixed** (both printed errors on every exit of a game with a separate render thread):
  - `RenderingServerDefault::finish()` hands the RenderingDevice back to the main thread when the render
    thread ends. Before, `~RenderingDevice` ran `finalize()` on the main thread, which failed the render-thread
    check ("This function (finalize) can only be called from the render thread") and was skipped.
  - `RendererCanvasRenderRD::_canvas_texture_invalidation_callback` skips uniform sets that are already gone.
    The RD frees a batch uniform set with its textures, and the cache frees it on eviction. Neither removed it
    from the CanvasTexture's list, so freeing the CanvasTexture freed it again ("Attempted to free invalid ID",
    five times on ConceptTest's exit).
- **Stock 4.8 RC 2 bug fixed: physics interpolation with a separate render thread** (added 2026-12-13,
  `servers/rendering/rendering_server_default.cpp`). `RenderingServer.tick()`, `pre_draw()` and
  `set_physics_interpolation_enabled()` ran on the calling (main) thread. They update the canvas and every
  interpolated MultiMesh's buffer, so with `thread_model=2` each interpolated MultiMesh failed
  `RenderingDevice::buffer_update`'s render-thread check every frame ("This function (buffer_update) can only be
  called from the render thread") and raced the render thread. With a render thread they're now queued to it, in
  call order; with Safe they run directly, as on stock. Measured: 8 interpolated MultiMeshes of 500 boxes went
  from 1752 errors and 18.3 ms a frame to none and 0.55 ms; Horde's 10:00 horde went from 8065 errors and 20 fps
  to none, and from Safe's 388-524 fps average to 591-849 fps with the render thread.
- **Branding:**
  - `version.py` name; icons and splash; editor theme defaults.
  - Editor data and config go in `%APPDATA%\Concept Engine` (`editor/file_system/editor_paths.cpp`), so the
    project list is separate from stock Godot's. Game `user://` paths are unchanged.
  - Export templates are looked for there too: `%APPDATA%\Concept Engine\export_templates\<version>`, not
    stock Godot's folder. Install the Concept templates there.
- **`rendering/lightmapping/reflection_probe_ambient`** (project setting, off by default, restart to change;
  Forward+ only). It is for a lightmap that stands in for SDFGI (ConceptTest's live-GI bake,
  `tools/bake/gi_capture_driver.gd` there). With it off, the renderer is stock. With it on:
  - **Main pass:** a lightmapped surface takes a reflection probe's ambient over its lightmap, the way an
    unlightmapped one takes it over the environment and GI (`scene_forward_clustered.glsl`, the
    `#elif defined(LIGHTMAP_PROBE_AMBIENT)` of `#if !defined(USE_LIGHTMAP)` after the reflection loop). The setting
    adds the shader define `LIGHTMAP_PROBE_AMBIENT` (`render_forward_clustered.cpp`, with the other scene-shader
    defines), so with it off the scene shader compiles exactly as stock: no extra probe-ambient fetch on lightmapped
    surfaces.
    Stock skips probe ambient on lightmapped surfaces.
  - **Reflection probe captures:** a lightmapped surface is lit by the environment's ambient, not its lightmap,
    because a probe capture has no GI buffers and an unlightmapped surface gets the environment there (scene flag
    `LIGHTMAP_PROBE_PASS_ENV`, bit 10, set in `RenderSceneDataRD::update_ubo` when a probe instance is given).
    So the probes hold the same light with the bake on as with it off. Without this, the probes captured the
    lightmapped town and held 30-70 % of their live ambient, and the baked shade came out 5-12 luma darker.
  - Files: `scene_data_inc.glsl`, `render_scene_data_rd.h/.cpp`, `scene_forward_clustered.glsl`,
    `rendering_server.cpp` (GLOBAL_DEF_RST), `doc/classes/ProjectSettings.xml`.
- **`rendering/shader_compiler/draw_new_surfaces_when_compiled`** (project setting, off by default, restart to change;
  Forward+ only; added 2026-12-13). With it off, the renderer is stock.
  - **The problem:** the first time a new shader is drawn, the frame waits for its ubershader pipeline
    (`PipelineHashMapRD::get_pipeline(..., wait)` in `_render_list_template`).
    - The driver builds that pipeline on a worker: Tracy measured 270 ms on average and up to 850 ms on a cold
      cache, about 5 ms on a warm one.
    - A smaller wait is the shader's SPIR-V compile, which `MaterialData::update_parameters` needs: 30-40 ms cold.
  - **With the setting on:** a geometry instance that has never been drawn stays out of every render list (depth,
    color, shadows) while any pipeline that its surfaces' precompile (`_mesh_generate_all_pipelines_for_surface_cache`)
    asked for is still compiling, and is drawn from the first frame they're all ready.
    - The check is `PipelineHashMapRD::is_pipeline_compiling` (new, never waits) over each surface's
      `concept_pending`.
    - The hold lasts at most 5 s, measured in time rather than frames, because a fast scene runs 3,000 fps. After that
      the instance is drawn as on stock.
    - Once drawn, an instance is never held again. One that changes material waits for the compile as on stock, so it
      never disappears.
    - **Overlays and next passes (added 2026-12-13, after Horde's export stalled 150-200 ms when a status overlay
      first went on an enemy):** a `material_overlay` or `next_pass` surface (`concept_extra`, set through
      `concept_adding_extra` in `_geometry_instance_add_surface`/`_with_material_chain`) that is new on an instance
      already drawn records its precompile in `concept_pending` too. `_fill_render_list` skips just that surface
      (`_concept_extra_surface_held`, decided once a frame, 5 s cap) while one is compiling; the instance's own
      surfaces keep drawing. Not in shadow passes: those wait as on stock, so cached omni/spot shadows never miss it.
    - Measured: Horde's export (release template, thread_model=2, empty user dir, 8 alternating pairs from one build
      with a temporary switch) went from overlay stalls of 157-176 ms in 3 of 8 runs to none in 8 of 8. A scratch
      scene adding 16 new overlays to drawn boxes: stock freezes 1.4 s; with the setting on the worst frame is about
      0.2 s (the shaders' own compile) and the overlays appear 0.35-1.4 s later. Final pictures match stock.
    - Game side: creating the objects with their overlays during loading, hidden or out of view, compiles the
      pipelines first (worst frame 2-4 ms instead of 1.1 s in the scratch scene). Only with the setting on: with it
      off, the hidden warm-up did nothing.
    - Still open: a rarer 150-200 ms render-thread stall in Horde's export (about 1 run in 3, with or without this
      change) inside `render viewport` with no pipeline or shader wait under it; it didn't show in 6 Tracy runs with
      RenderingDevice zones, so it's timing-dependent. Worker threads were building scene pipelines at the time.
  - **Where it holds:** only in the camera render of a viewport that redraws every frame (`RenderingMethod::
    concept_render_repeats`, set by `RendererViewport::_draw_3d` unless the viewport updates once), at two
    `_fill_render_list` call sites: the main color fill and `_render_shadow_append`.
    - Reflection probes, UPDATE_ONCE viewports (editor thumbnails), `_render_uv2` (lightmap bakes), `_render_material`,
      SDFGI and particle heightfields keep what they draw, so they wait for pipelines as on stock.
    - The decision is made once per instance per frame (`concept_frame`, `RenderGeometryInstance::concept_held`), so
      every pass and viewport in a frame agrees.
    - Omni and spot shadows are cached until something dirties them. After `render_scene`, `RendererSceneCull` marks a
      light's shadow dirty if any caster in it was held (`concept_shadow_light[]`), so it's redrawn until the caster
      is shown.
    - `is_pipeline_compiling` treats a finished task as done even when it failed to make a pipeline, so a broken
      shader doesn't hold its object for 5 s.
  - **Look checks (2026-12-13):**
    - A scratch scene with static omni and spot lights, new-shader casters on and off screen, and an UPDATE_ONCE
      SubViewport is pixel-identical to stock with the setting off and on, on a cold cache.
    - With the pre-review behaviour forced, the same check lost 5,998 px of shadow and the SubViewport came out empty.
    - Horde (Vale, fixed 60 fps, seed 11) screenshots at 0.4, 1 and 2 s differ from stock no more than two stock
      runs differ from each other.
    - In Horde with the setting on, no object was held on screen for more than 90 ms.
  - **Known effect:** a frame captured from an always-updating viewport right after a new object is added, or a Movie
    Maker recording, can show the object a few frames later than stock. Nothing can tell those captures apart.
  - **Reviewed** twice by a separate session (2026-12-13); the second review found no bugs in the fixes.
  - **What it doesn't fix:** the SPIR-V wait in the material update. Deferring that was tried and dropped: an
    already-drawn instance switching to the material could then draw without its uniform set.
  - **Measured** (scratch micro test, 24 never-seen materials on new boxes; 1.5 s apart cold, 0.4 s apart warm):
    | Shader cache | Setting off | Setting on |
    | --- | --- | --- |
    | Cold, worst frame of the run | 778 ms | 47 ms |
    | Warm, first frame of a new material | 5.9-7.5 ms | 4.6-5.5 ms |

    A new object appears as soon as with the setting off, about 400 ms on average cold.
  - **Tests:** all `tests/concept` suites pass with the setting off and on.
  - **Files:** `render_forward_clustered.cpp/.h` (`_concept_instance_compiling`, the gate at the top of the
    `_fill_render_list` instance loop, `concept_pending` on the surface cache, and `concept_drawn` /
    `concept_wait_usec` / `concept_frame` on the instance), `pipeline_hash_map_rd.h`, `rendering_server.cpp` (GLOBAL_DEF_RST),
    `rendering_method.h`, `renderer_viewport.cpp`, `renderer_geometry_instance.h`, `renderer_scene_render.h`,
    `renderer_scene_cull.cpp/.h`,
    `doc/classes/ProjectSettings.xml`.
  - **Not covered:** the Mobile renderer, and particle process materials.
  - **Profiling with Tracy:** build `profile=custom.py d3d12=no lto=none extra_suffix=tracy profiler=tracy
    profiler_path=<tracy 0.15 source> profiler_sample_callstack=yes debug_symbols=yes`, then capture with
    `tracy-capture -o x.tracy -f -a 127.0.0.1`.
    - The viewer and source must be the same version.
    - With callstacks on, a capture takes minutes to save.
    - Without `profiler_record_on_demand`, the game buffers every zone until a profiler connects, and won't exit until
      one has.
- **`RenderingServer.viewport_sdfgi_sample`:** reads SDFGI's light at given points, as the renderer would
  (section 5). The live-GI bake uses it. At most 4,194,240 points per call (65535 × 64); a failed read-back
  returns zeros.
- **WorkerThreadPool: an awaited low-priority task is promoted** (`core/object/worker_thread_pool.cpp`,
  `_promote_awaited_low_priority`). Applies to every project, scheduling only. When a thread waits on a task (or a
  group) that is still parked in the low-priority queue because every low-priority slot is busy, the task moves to the
  front of the normal queue and a thread is woken for it. Stock only did this for a waiting worker whose own task was
  low priority; the main thread just slept until an unrelated low-priority task finished (e.g. blocked on one
  threaded load while others held the slots).
- **Skeleton3D's skin upload is one call** (`scene/3d/skeleton_3d.cpp`). Applies to every project. The skin update
  fills one float buffer and calls `RenderingServer.skeleton_set_transforms` once per skin instead of
  `skeleton_bone_set_transform` per bone (one queued command instead of N with a render thread). Same floats, same
  bind mapping, same dirty marking; an out-of-range bind falls back to the stock per-bone loop.
- **`ConceptFrameProfiler`** (Engine singleton, added 2026-12-11, off by default; `core/os/concept_frame_profiler.*`):
  timers that split each physics tick into its parts (interpolation pump, physics sync, the SceneTree's physics
  process in seven parts, navigation, the physics step, the end-of-tick flush) and the two per-frame interpolation
  passes, plus counters for the per-node work (`NOTIFICATION_TRANSFORM_CHANGED` sent, `Node3D` propagation reach,
  render instance transforms sent directly and by interpolation, nodes pumped and interpolated). Script reads it with
  `Engine.get_singleton("ConceptFrameProfiler")`: `enabled = true`, then `take()` returns the totals since the last
  call and zeroes them. In every build, release templates included. Off, each site is one branch on a static bool.
  Hooks: `main/main.cpp` (physics loop, registration), `scene/main/scene_tree.cpp` (`iteration_prepare`,
  `physics_process`, `iteration_end`, `process`, `flush_transform_notifications`), `scene/main/scene_tree_fti.cpp`,
  `scene/3d/node_3d.cpp`, `scene/3d/visual_instance_3d.cpp`. Asked for by Dead Circuit, to find where BIG WAR
  64v64's physics time goes. Test: `frame_profiler_test.gd` (headless).
  - **Per-frame split** (added 2026-12-13, for Horde): `frame_process` (`MainLoop::process` and the message queue),
    `frame_render` (`RenderingServer::sync` + `draw`) and `frame_render_wait` (inside the render: `_stall_for_frame`'s
    fence wait and the swapchain acquire in `screen_prepare_for_drawing`, timed only on the main thread and only
    inside the render, via `ConceptFrameProfiler::in_render`; reviewed 2026-12-13).
    - Why: `Performance.TIME_PROCESS` spans process + sync + draw and is the worst frame of each second. With the
      default thread model the whole render is in it, vsync and GPU waits included.
    - In Horde's late fight (Tracy, 180 Hz mailbox vsync) the "process" figure held 1.46 ms a frame of fence wait,
      which was only vsync pacing.
    - Hooks: `main/main.cpp` and `servers/rendering/rendering_device.cpp`.
- **Looked at, not changed (2026-12-13): the hitch left with `draw_new_surfaces_when_compiled` on** (Horde, empty
  shader cache, 7-9 s into the Vale fight, 20-30 ms in `scene->update`). Tracy with temporary zones: it isn't
  pipelines (no draw waited for one after load). It's `MaterialStorage::_update_queued_materials` ->
  `MaterialData::update_parameters` -> `ShaderRD::version_get_shader`, waiting 11-15 ms on the main thread for a new
  shader's GLSL variants (32 variant compiles in one frame). The materials are made at runtime by the game (Horde's FX
  shaders and StandardMaterial3D variants). Not deferred: the uniform set needs the compiled shader, and an object could
  then draw before its material is ready (for an object already drawn, with the wrong look). Godot's on-disk shader
  cache removes it from the second run on a machine; a game removes it on the first run by creating those materials
  during loading.
- **Tried and dropped (2026-12-13): skipping Skeleton3D's per-frame modifier update while every modifier is
  inactive.** It behaved like stock (checked line for line), but a fair A/B (one test build, the skip switched by an
  environment variable, 8 paired runs of 340 skeletons x 60 bones) found no gain: +7 µs a frame with inactive
  modifiers (slower in 8 of 8 pairs), +3 µs with none, -1 µs with active ones. Stock's update for an inactive
  modifier is already nearly free, and the active-modifier check costs more. An earlier "60 µs faster" came from
  comparing a non-LTO test build with an LTO baseline: compare builds made with the same flags.
- **Runtime differences that reach every game** (not opt-in, all harmless): the two exit fixes above;
  the interpolation pump on the render thread (only with `thread_model=2`);
  `version.py`'s name as Vulkan's `pEngineName` and as the NVIDIA OpenGL profile-name fallback; the two items just
  above. Editor theme defaults live in `editor/themes/concept_theme_defaults.h`.

## 3b. Bot scaling APIs (added 2026-12-10, all opt-in)
Built for games with many AI soldiers. A project that doesn't call them pays nothing measurable. Tests:
`tests/concept/` (`bot_physics_test.gd` headless, `bot_render_test.gd` and `crowd_vat_test.gd` with `--offscreen`),
run with `--path tests/concept --script res://<test>.gd`. Each prints PASS/FAIL and exits 0/1.

- **`CharacterBody3D.move_and_slide_batch(bodies)`** (static): runs the move_and_slide solves of many bodies on
  WorkerThreadPool, then applies the results on the calling thread in array order. Results match calling
  `move_and_slide()` on each body (bodies see each other where they were before the batch, which is also what serial
  calls see on Jolt, whose kinematic moves apply at the next step). Parallel only on Jolt, with ≥ 4 bodies, on the
  main thread, without `physics/3d/run_on_separate_thread`, and while the space isn't stepping; otherwise serial.
  `NOTIFICATION_TRANSFORM_CHANGED` comes once per body. A null or freed element (a bot freed before the script
  pruned its array) is skipped with an error: elements are read with `get_validated_object()`, never the raw pointer
  (`test_move_batch` the same; `bot_physics_test.gd` checks it). Stock `move_and_slide()` is split into begin/solve/end with
  `_motion_*` transform helpers; with no batch running they call the stock functions in the stock order.
  Hooks: `PhysicsServer3D::begin_parallel_queries(RID)` and `PhysicsDirectSpaceState3D::begin_parallel_queries()`
  (C++ only, default "no"), implemented by Jolt, forwarded by `PhysicsServer3DWrapMT` only without a physics thread.
- **`CharacterBody3D.skip_unchanged_transform`** (default off, never saved to scenes): `move_and_slide` doesn't
  re-set an unchanged transform, so the node's subtree isn't re-pushed (and Jolt doesn't wake the body).
- **`PhysicsBody3D.test_move_batch(bodies, from_offsets, motions, safe_margin, recovery_as_collision)`** (static):
  12 floats per probe (collided, safe fraction, travel, normal, position, depth).
- **`PhysicsDirectSpaceState3D.intersect_rays(from, to, mask, ...)`:** one Dictionary of packed arrays (`hit`,
  `position`, `normal`, `collider_id`, `shape`, `face_index`, `hit_count`), no Dictionary per ray; parallel on Jolt
  from 64 rays. Other servers (and GDExtension ones) run it as a loop over `intersect_ray`.
- **`Skeleton3D.set_bone_poses(positions, rotations, scales)`:** every bone's pose in one call (an empty array keeps
  that channel), dirtied once, no per-bone signals.
- **`RenderingServer.skeleton_set_transforms(skeleton, PackedFloat32Array)`:** 12 floats per bone, one queued command
  (RD, GLES3, dummy).
- **`GeometryInstance3D.shadow_max_distance` / `RenderingServer.instance_geometry_set_shadow_max_distance`:** the
  instance casts no shadow (directional, omni, spot, area) beyond that distance from the rendering camera to its AABB
  centre. 0 = stock. Never saved to scenes.
- **`GeometryInstance3D.visibility_feedback`, `get_last_visible_frame()`, `is_visible_on_screen(frames)`** and
  `RenderingServer.instance_set_visibility_feedback / instance_get_last_visible_frame / get_last_cull_frame`: the
  last rasterizer frame the instance passed the camera's frustum and occlusion culling. Read on the main thread
  without a sync (a mutex-guarded RID → atomic side table in `RendererSceneCull`, written by the culler with relaxed
  stores); up to one frame behind with a render thread. Opted-in instances only (InstanceData flag bits 25/26).
- **`VertexAnimationBaker`** (`scene/3d/vertex_animation_baker.*`): bakes a skinned mesh's poses (CPU, threaded per
  pose) into position/normal/tangent textures and generates the shader, so far bots draw as one MultiMesh per
  surface: one instanced draw, no Skeleton3D or compute skinning. INSTANCE_CUSTOM r/g = frames A/B, b = blend. Set
  `ArrayMesh.custom_aabb` from the bake and clear `shadow_mesh`. Motion vectors don't include the per-vertex VAT
  motion (fine for distant crowds).
- **`CrowdSolver`** (`modules/crowd`, added 2026-12-11): the per-tick array math of a script-driven horde, made from
  script (a RefCounted, never saved in scenes). `build(x, z, live, pair_radius, separation_radius)` buckets the living
  bodies into a grid, finds each close pair once and sums the soft separation; `settle(...)` after the brains have
  stepped does the pair push, the players' space, round obstacles with sliding (`set_obstacles`), the square bounds
  and the eased pace; `candidates(pos, r)` is the grid's cell walk for area queries. Single-threaded on purpose: at a
  few thousand bodies it is well under a millisecond, less than the cost of handing it to worker threads. It is a
  bit-for-bit port of Horde's `EnemyManager` tick (doubles for intermediates, float32 where the script stores into a
  PackedFloat32Array, the same pair order, the global RNG for the coincident-body nudge), so a game switching to it
  gets the same crowd. Horde's wiring is kept in `D:\Projects\soluxos-horde\local\native_crowd\` (not applied: Horde
  still runs on stock 4.8). Test: `crowd_solver_test.gd` (headless).

Measured by the tests (dev editor build, Ryzen 7800X3D, 65 bodies / 2000 rays / 100 skeletons × 20 bones):
`move_and_slide_batch` 125 µs vs 352 µs serial (identical results over 240 frames); `intersect_rays` 0.29-0.44 ms vs
3.0-3.5 ms; `test_move_batch` 83 vs 180 µs; `set_bone_poses` + update 0.33 vs 1.04 ms; `skeleton_set_transforms`
0.016 vs 0.170 ms. ConceptTest doesn't use any of them yet (its bots are in `native/tungsten_native`).

`CrowdSolver` (2026-12-11, editor build with `lto=none`, Ryzen 7800X3D): `crowd_solver_test.gd` matches its GDScript
reference bit for bit over 240 ticks of 900 bodies (pairs, separation, positions, pace, candidates), and build +
settle for 3,000 bodies takes 573 µs against 16,980 µs in GDScript (30x). In Horde (`--bench --spawn=goblin:N`, the
whole horde tick, brains included, script vs native): 300 bodies 5.1 vs 3.1 ms, 1000 18.3 vs 9.2 ms, 2000 36 vs 13 ms;
`--crowd-parity` over a 60 s peak-time fight (939 ragdolls, walls rising and falling) found 0 differences.

## 4. Removed in the 2026-12-08 review (do not bring back without an A/B benchmark and a visual check)
- **Changes to stock defaults:**
  - Half-resolution SSAO/SSIL/SSR.
  - The SSIL blur passes.
  - The threaded-cull threshold (1000 → 256).
  - The −0.5 mip bias change.
  - Auto-enabled DLSS (`rendering/nvidia/auto_enable_dlss`), plus ConceptTest's first-run DLSS default.
- **Effects that changed the picture or did nothing:**
  - Static shadow cascade caching and far-cascade throttling.
  - Sub-texel shadow caster culling.
  - The engine-side contact shadows. ConceptTest has its own: `src/shaders/contact_shadows.gdshader`.
  - Dynamic VRS.
  - FP16 blur shaders.
- **AVX2 and threading:**
  - Per-file `/arch:AVX2` flags, which broke the One Definition Rule. Replaced by the global `x86_64_avx2` option.
  - The hand-written AVX2 `Variant`/`Transform3D` paths.
  - Multithreaded `Skeleton3D` skinning.
  - The dedicated transfer/compute queue selection.
- **Features:**
  - Gemini's DLSS-G multi-frame generation (replaced on 2026-12-09 by the opt-in version in section 2) and AMD frame generation.
  - The agent bridge module (`--agent-bridge`, `--validate-only`, `--structured-logs`).
  - `ConceptErrorLogger`.

## 5. Verification and benchmarks
See the 2026-12-08 entry below. The numbers in Gemini's earlier table were measured with the removed
features and bugs (DLSS without Streamline's present hook, mismatched frame tokens), so they are not kept.

### 2026-12-08: after the review
- **Builds:** the editor (`profile=custom.py`) and the release template (`profile=custom_template_release.py`) both
  build cleanly with `x86_64_avx2=yes` and LTO.
  - Three thirdparty libraries can't take AVX2 under MSVC and stay on the stock SSE4.2 baseline:
    - etcpak: Godot's copy lacks the tables its AVX2 path needs.
    - Embree (raycast): its AVX2 kernels aren't shipped.
    - V-HACD: MSVC internal compiler error C1001.
  - All three are editor or import code, except Embree, which also does occlusion culling at runtime. Stock builds
    Embree at SSE4.2 too, so that's no loss.
- **ConceptTest `tools/check_project.gd` (headless):** same result as stock. The one failure is a docs CSS drift,
  and the 51-object leak warning appears on stock as well. Time: 5.9 s vs 6.4 s for stock.
- **Headless SALTSTEP 6v6 benchmark** (the CPU side only, Ryzen 7 7800X3D, two runs each):

  | Build | fps (runs 1, 2) | median ms |
  | --- | --- | --- |
  | Concept | 537.2, 544.0 | 1.72, 1.70 |
  | stock 4.8 RC2 | 536.3, 546.1 | 1.72, 1.70 |

  A tie: this frame is GDScript-bound, which compiler flags don't change.
- **Float results:** `Geometry2D.triangulate_polygon` gives identical results on both engines over 14,000 random polygons.

### 2026-12-08: windowed checks (RTX 5080, driver 621.24, 2560x1440, SALTSTEP 6v6)
- **Start-up:** "Streamline: Vulkan device bound. DLSS/DLAA: YES, Reflex: YES." and "FidelityFX: Vulkan device
  bound (FSR 4.1.2)."
  - DLSS first stayed off, because `descriptorIndexing` wasn't enabled (fixed, see "Device features").
  - The "Property not found" warnings for the unset settings are gone.
- **Exit:** no errors, exit code 0, no new Streamline minidump.
  - Stock still prints six errors on every exit (the two stock bugs fixed in section 3).
  - The only warnings left are the project's own, plus two that only show with `--verbose`:
    - NavigationServer2D falls back to its dummy, because 2D navigation is compiled out.
    - Streamline notes that three command-list hooks aren't supported. That's expected with manual
      hooking and state tracking off.
- **Image:** screenshots 3 s into each benchmark view for stock native, custom native, DLSS Quality, DLAA and
  FSR 3 Quality.
  - Custom native looks the same as stock.
  - DLSS Quality matches native detail on the palm fronds and bunting, with no ghosting or smearing.
  - FSR 3 Quality is very close, slightly softer.
- **GPU benchmark** (`tools/bench/benchmark_driver.gd` with the upscaling mode forced; 48 s of live fight per run;
  frame rate uncapped). Same-config runs vary by up to about 8% (bots fight differently each run).

  | Mode | Build | runs | fps avg | median ms | GPU ms |
  | --- | --- | --- | --- | --- | --- |
  | Native | stock | 2 | 219.3, 227.4 | 4.51, 4.36 | 4.14, 4.12 |
  | Native | Concept | 4 | 224.3, 224.8, 221.6, 215.9 | 4.34, 4.38, 4.36, 4.45 | 4.27–4.41 |
  | Native, SDK DLLs removed | Concept | 2 | 224.1, 225.8 | 4.37, 4.38 | 4.17, 4.28 |
  | FSR 2.2 Quality | stock | 2 | 278.2, 257.6 | 3.54, 3.80 | 3.29, 3.50 |
  | FSR 2.2 Quality | Concept | 2 | 265.3, 275.3 | 3.61, 3.50 | 3.57, 3.46 |
  | FSR 3.1/4 Quality | Concept | 2 | 265.1, 262.3 | 3.61, 3.67 | 3.50, 3.59 |
  | DLSS Quality | Concept | 2 | 251.2, 247.7 | 3.86, 3.90 | 3.96, 3.90 |

  - **Native:** a tie with stock. The frame is GPU-bound, and nothing in the engine changes the GPU work.
  - **Streamline and FidelityFX loaded but idle:** about 0.1 ms of GPU time, inside the noise.
  - **Upscalers:** FSR 2.2 and FSR 3/4 Quality are about 20% faster than native, and DLSS Quality about 12%.
    DLSS 4's transformer model costs more GPU time than FSR at 1440p, so its gain is image quality, not speed.
- **Stability:** stock froze completely in 2 of its 4 native runs, about 37 s into the benchmark (frame log
  stops mid-line, killed by the 400 s timeout). Every Concept benchmark session (over 15) ran to the end.
  The cause in stock wasn't traced.
- **Not tested:** Reflex on (`reflex_mode` 1/2), DLSS Balanced/Performance/Ultra Performance, and the release
  template in a windowed run.

### 2026-12-08: shipped builds, official 4.8 RC 2 template vs Concept release template

How the tests were run:
- Both templates ran the same exported `.pck`. Official templates ignore `--script`, `--path` and `override.cfg`,
  so the scratch bench pack had a temporary autoload baked in. It started `tools/bench/benchmark_driver.gd`, or a
  `tools/look/` driver, set up as `tools/playtest.gd` sets one up.
- SALTSTEP 6v6, RTX 5080.

**CPU only** (headless, `--render-thread safe`). Each official run was paired with a Concept run.

| Template | runs | fps avg | median ms | 1% low ms |
| --- | --- | --- | --- | --- |
| official (GCC 16, LTO) | 5 | 778, 775, 777, 765, 785 | 1.19–1.22 | 2.35–2.52 |
| Concept, MSVC, no PGO | 3 | 741, 739, 745 | 1.23–1.25 | 2.47–2.64 |
| **Concept, MSVC + PGO** | 2 | **819, 799** | **1.14, 1.17** | **2.32, 2.35** |

**Windowed, 2560x1440, uncapped** (1 run each):

| Template | Mode | fps avg | median ms | 1% low ms | GPU ms |
| --- | --- | --- | --- | --- | --- |
| official | native | 247.9 | 3.93 | 8.31 | 3.58 |
| Concept PGO | native | 253.6 | 3.89 | 6.56 | 3.84 |
| Concept PGO | DLSS Quality | 272.3 | 3.60 | 6.25 | 3.70 |
| Concept PGO | FSR 3.1/4 Quality | 292.7 | 3.33 | 5.99 | 3.29 |

**Picture.** `tools/look/light_shots.gd` takes fixed 1080p shots at 4 stops in the clean look, with no bots.
- Official, Concept and Concept PGO differ from each other by less than two official runs differ from each other.
- The only differing areas are animated: the fountain water, wind and sky.

**GPU time at fixed stops** (`light_shots` mean, ms):

| Run | GPU ms |
| --- | --- |
| official | 3.37, 3.43 |
| Concept | 3.48 |
| Concept PGO | 3.60 |
| Concept PGO without the SDK DLLs | 3.55 |

- The loaded but idle SDKs cost about 0.05 ms. The other 0.1–0.15 ms wasn't traced. Nothing in the native
  render path differs from stock.

**Errors.** Over every run, the Concept templates printed no engine errors: the only one was the project's
`swarm_0.jpg` loader error, which both templates print. The official template prints 5 "Attempted to free
invalid ID" and the skipped `finalize` on every windowed exit.

### 2026-12-08: GPU frame time on ConceptTest's SALTSTEP (game-side, no engine change)

- Measured at 1440p with light_shots, mean of 4 stops: GLOBAL ILLUMINATION 2 (SDFGI + SSIL) 3.56 ms, 1 (SSIL) 3.10 ms,
  0 (none) 2.77 ms. So SDFGI costs about 0.46 ms and SSIL about 0.33 ms.
- Tried replacing both with an outdoor lightmap bake (ConceptTest `LightBake`, `tools/bake/bake_lightmaps.py --outdoor`,
  `tools/bake/bake_match.py [--fit]`). It saved about 17 % of GPU time at 1080p, but it did not look the same. The
  bake is left OFF, and SALTSTEP draws exactly as before (block diff to live 0.03-0.11 on the steady stops).
- The look depends on SDFGI. With SDFGI off, the probe grid's ambient takes over and the shade turns grey and
  brighter (block diff 8-50). It isn't an invisible cost.

### 2026-12-08: engine changes after the GPU-time work

**Node3D: back to stock.** `scene/3d/node_3d.cpp` is the `stock-4.8-rc2` file again. Gemini's four early-returns
(db28295) changed behaviour for stock projects, and they were never A/B gated.

**Streamline is opt-in per project.** `rendering/scaling_3d/nvidia_streamline` (default `false`) is read in
`StreamlineManager::pre_vulkan_init`.
- A project without it gets no Streamline hooks at all, so it behaves as stock.
- Stock 4.8 ignores the unknown setting, so a project with it still opens in stock.
- ConceptTest sets it to `true`.

**`RenderingServer.viewport_sdfgi_sample(viewport, origin, points, mode=0, min_cascade=-1)`** (new). It returns
the diffuse light SDFGI gives at caller-supplied points. It uses the same probes, occlusion and weights as
`gi.glsl` (`shaders/environment/sdfgi_sample.glsl`; keep the two in step).
- Input: 6 floats per point (position, normal).
- Output: 16 floats per point, a linear fit E(d) = c0 + c·d: (c0.rgb, found), (cx.rgb, 0), (cy.rgb, 0), (cz.rgb, 0).
  `found` is SDFGI's share at that point, 0 to 1: it drops to 0 across the last cascade's fade-out, as in `gi.glsl`.
  Test `found > 0.0`, not `== 1.0`.
- Exposure: uses the camera attributes of the last frame SDFGI was drawn with, so the result matches what's on screen.
- Modes: 0 fits a surface from 5 reads; 1 fits a probe in free space from the 6 axes. Any other mode, or a
  `min_cascade` past the last cascade, is an error and returns an empty array.
- Not in stock 4.8: projects that must still open in stock call it through `RenderingServer.has_method` /
  `RenderingServer.call`.
- The UBO fill moved into `GI::SDFGI::fill_data`, which `pre_process_gi` also uses, so live and sampled data
  can't drift apart.
- Use: ConceptTest's `tools/bake/gi_capture_driver.gd` records SDFGI's own result into a directional lightmap.
  SDFGI can then be off with the same look; SSIL stays on, because it applies over lightmaps.
- Stock projects never call it.

**Command-line tools** (`main/concept_tools.h/.cpp`). They exist in debug and editor builds only; release
templates compile empty stubs. Each one is off unless its flag is given.

| Flag | What it does |
| --- | --- |
| `--check-scripts` | Parses and type-checks every `.gd` under `res://` (skipping `.gdignore` and dot folders). Prints `path:line:col: error: msg`, then `CHECK_SCRIPTS <files>, <errors> ...`. Exits 1 on any error. Implies headless (no window, no audio). Warns if the global class cache is missing (open the project in the editor once). |
| `--check-scripts-warnings` | The same, with warnings printed too. |
| `--check-scenes` | Loads every `.tscn`/`.scn`/`.tres`/`.res` under `res://`. Prints `path: error: msg` for missing dependencies, errors while loading, node types this build doesn't have, and signal connections to methods the target's script or class doesn't have (only for targets defined in that file; instanced and inherited nodes are skipped). A UID that no longer resolves but whose old path still loads is a warning. Then `CHECK_SCENES <files>, <errors> ...`; exits 1 on any error. Implies headless. Registers the autoload names as globals first (as the editor does), so scripts that use them compile. Can be combined with `--check-scripts`. Load errors are also printed by the engine as usual, so grep for `: error:`. |
| `--log-json <file>` | Writes every error and warning as one JSON line: time_ms, frame, type, message, code, function, file, line, and the script stack. |
| `--log-json-prints` | With `--log-json`: `print()` and `printerr()` lines go in the same file, in order (`type` `print` / `printerr`; not flushed per line, errors still are). |
| `--profile-gdscript <file>` | Turns on every script language's profiler, native calls included. On exit it writes a CSV of self_ms, total_ms, calls, self_us_per_call and function, sorted by self time. |
| `--profile-gdscript-frames <file>` | Per frame: the 5 functions with the most self time, as CSV `frame,process_ms,script_ms,rank,self_ms,total_ms,calls,function`. Frames where no script ran are left out. `script_ms` sums the script functions' self time; rows for native calls (`Class.method`) are part of their caller's time and aren't added again. `process_ms` is only the `_process` step, so frames where scripts ran elsewhere (frame 1 holds all of start-up, scene loads, physics) can show `script_ms` above it. Shows a single slow frame that the totals hide. Can be used with or without `--profile-gdscript`. |
| `--inspect <port>` | A read-only HTTP/JSON server on 127.0.0.1, polled on the main thread. Endpoints: `/perf`, `/tree?root=&depth=`, `/node?path=` (arrays over 64 elements are summarised), `/gpu` (turns on render-time measurement per viewport), `/errors` (the last 200, also kept without `--log-json`), `/screenshot?name=<file.png>` (saved in the inspect folder; `path=` is accepted only inside it), `/help`. Requests must carry `Host: 127.0.0.1:<port>` or `localhost:<port>` and no `Origin` header, so a web page can't reach it (DNS rebinding). Replies are sent without blocking the main thread. |
| `--inspect-dir <dir>` | Folder for `/screenshot`. Default: `user://inspect`. |
| `--inspect-write` | With `--inspect`: adds `/set?path=&prop=&value=`, `/call?path=&method=&args=[...]` and `/input?action=\|key=\|mouse_motion=dx,dy\|mouse_button=N[&pressed=0/1]`. Values are in Godot's text format (`5`, `true`, `Vector3(1, 2, 3)`, `"text"`); anything that doesn't parse is a string. Input goes through `Input.parse_input_event`, so it needs no focus. Without the flag these endpoints answer with an error. Same Host/Origin checks as the rest. **Token:** a random token is printed at start and written to `inspect_token.txt` in the inspect folder; the three write endpoints need it (`&token=` or an `X-Inspect-Token` header). Values that would build an Object or load a Resource (`Object(`, `Resource(`, `SubResource(`, `ExtResource(`) are refused, as are a `prop` or set-family path that names `script` anywhere (`:script`, `a:script`), and the methods `free`, `queue_free`, `set_script`, every `notif*` and `propagate_*` method (`notify_thread_safe(1)` is PREDELETE, which deletes a node's children), and the call/rpc/emit/connect families. The list is a guard against mistakes; the token is what keeps others out. |
| `/wait` (always on with `--inspect`) | `/wait?frames=N` answers after N more frames; `/wait?settled=1` answers once pipelines have settled (below); `timeout_frames` (default 3600). Lets a tool do "send input, wait 30 frames, screenshot". |
| `--offscreen` | Real rendering with no visible window. See below. Native popup menus are turned off (PopupMenu uses Godot's own), and `OS.alert()` prints instead of opening a message box. |

All of these flags exist only in editor and debug builds (`DEBUG_ENABLED`). A release template doesn't parse them, so
they reach `OS.get_cmdline_args()` like any unknown argument, as in stock. `/gpu` turns render-time measurement on
for each viewport and turns it off again after 5 s without a `/gpu` poll; `/gpu` and `/screenshot` (a synchronous GPU
read-back) both cost frame time.

**Pipeline settle signal.** With any of `--inspect`, `--offscreen`, `--log-json` or `--profile-gdscript[-frames]`, the engine
counts compiled pipelines every frame (`RenderingServer.get_rendering_info(RENDERING_INFO_PIPELINE_COMPILATIONS_*)`,
all five sources). When none has been compiled for 60 frames and 1 s it prints
`CONCEPT_PIPELINES_SETTLED frame N, T ms, P pipelines compiled`, and again each time it settles after new compiles (a
loading screen can settle before the level appears: use the last line before the frames you measure). `/perf` has
`pipelines_compiled`, `pipelines_by_source`, `pipelines_settled` and `frames_since_pipeline_compile`. Nothing waits:
the game runs as usual.

**Pipeline stalls** (`servers/rendering/renderer_rd/concept_pipeline_stats.h`, timed in `PipelineHashMapRD::get_pipeline`).
A stall is a draw that has to stop and wait for its pipeline (no ubershader fallback ready yet): the hitch a player
sees. Editor and debug builds count them (two clock reads, only on the stalled path; nothing per frame); release
templates compile the counting out. The frame number comes from an atomic that `ConceptTools::iteration()` sets. `/perf` has
`pipeline_stalls`, `pipeline_stall_ms`, `pipeline_worst_stall_ms` and `pipeline_stall_log` (`[[process frame, ms], ...]`,
the first 2048 of the run); the settle line prints the same totals.

*Measured 2026-12-09, ConceptTest, `--offscreen`, warm disk and driver caches, two runs; Simulation Bay match started
with `/call` on `Game.start_warfare`:*

| Stage | Stalls | Wait in all |
| --- | --- | --- |
| Main menu (splash and first frames) | 29 | 60-104 ms |
| Behind the loading screen | 84 | 150-330 ms |
| The first 5,400 frames of play | 0 | 0 |

About 20 more pipelines compiled during play, all in the background behind ubershaders, with no stall. So the planned
opt-in "record pipelines, compile them during the next load" feature was **not built**: there is no in-play hitch for
it to remove here. Rerun `stall_run`-style checks (start a match, read `pipeline_stall_log` against the frame the
loading screen leaves) if a level or effect is reported to hitch on first use.

**`--offscreen`** (Windows; `main/concept_tools.*`, `platform/windows/display_server_windows.cpp`, `main/main.cpp`).
- The window and Vulkan device are created as usual, but the window style never has `WS_VISIBLE`, and gets
  `WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE` (no taskbar or Alt-Tab entry). In `display_server_windows.cpp`, macros after
  the includes turn `ShowWindow`, `SetForegroundWindow`, `SetFocus`, `FlashWindowEx`, `SetCursorPos`, `ClipCursor`,
  `SetCapture` and `SetCursor` into no-ops under the flag, so no code path can show it, focus it or grab the mouse.
- Nothing else can take focus either: `SetWindowPos` always gets `SWP_NOACTIVATE` and never `SWP_SHOWWINDOW`;
  `OS.alert()` and the engine's start-up error boxes (`MessageBoxW`) are printed as errors instead; native dialogs
  (`DisplayServer.dialog_show`, `dialog_input_text`, native file dialogs) return `ERR_UNAVAILABLE`, and
  `has_feature(FEATURE_NATIVE_DIALOG*)` is false, so `FileDialog` and `AcceptDialog` use Godot's own (embedded,
  invisible) windows. Only a console window opened by whatever launches the exe is outside the engine's control.
- `Input.mouse_mode` still reports what the game set (`CAPTURED` stays `CAPTURED`); only the system cursor is left
  alone. The window never has focus, so game code that checks `has_focus()` sees false.
- `Main::iteration` draws every frame with `RenderingServer.draw(false)`: viewports render, the screen blit and
  present are skipped. Screenshots (`/screenshot`, `get_texture().get_image()`) and `--write-movie` work. No vsync:
  frames run uncapped unless `--max-fps` is given.
- Window mode changes (fullscreen, maximise) still resize the hidden window, which changes the render size. Pass
  `--resolution WxH` and keep the game windowed for repeatable runs.
- Tested 2026-12-08 on ConceptTest (Streamline loaded, menu scene) and with a script that calls every popup, focus,
  mouse and window-mode function: the foreground window and cursor clip never changed. Not yet tested: DLSS/Reflex
  actually active without presents, and other platforms (they ignore the window part; the
  draw-without-present part still applies).
- Off unless given; release templates compile it out.

**`--check-scripts` / `--check-scenes` on a project never opened.** When `.godot/global_script_class_cache.cfg` or the
UID cache is missing, an editor build runs itself with `--headless --path <project> --import` first (a child
process; the time is printed), then loads the class list and UID cache it wrote. Debug templates can't import, so
they only warn.
