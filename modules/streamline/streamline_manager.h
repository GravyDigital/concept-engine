#pragma once

#include "core/math/projection.h"
#include "core/math/transform_3d.h"
#include "core/math/vector2.h"
#include "core/math/vector2i.h"
#include "core/object/object.h"
#include "core/string/ustring.h"
#include "core/templates/hash_map.h"
#include "core/templates/hash_set.h"
#include "core/templates/local_vector.h"
#include "core/templates/vector.h"
#include "servers/rendering/renderer_rd/upscaler_common.h"

#include <atomic>

// NVIDIA Streamline integration: DLSS Super Resolution / DLAA, NVIDIA Reflex and, when the project asks for it,
// DLSS Frame Generation (requested from slInit, then kept unloaded until the game turns it on; switchable at any time).
// Everything is loaded at runtime from the signed sl.interposer.dll next to the executable.
// When the DLL is missing, unsigned or the GPU is unsupported, nothing here runs and the
// renderer falls back to the stock upscalers.
//
// Threading:
// - Main thread: begin_frame() and end_simulation() (Reflex sleep, SIMULATION_START/END), apply_reflex_mode() and
//   set_frame_generation(), which only record what the game asked for.
// - Render thread: everything else. It alone sends Reflex options and loads, turns on or off DLSS-G; the swapchain
//   hooks run there too. The main thread takes its Reflex decision once per frame and hands it to the render thread
//   with the frame token, so all six markers of a frame agree.
class StreamlineManager : public Object {
	GDCLASS(StreamlineManager, Object);

public:
	using VulkanImageResource = UpscalerVulkanImage;

	struct DLSSDispatchParams {
		uint32_t viewport_id = 0;
		bool is_dlaa = false;
		// Which DLSS view carries frame generation: the highest priority drawn in the last frame (the main window's root
		// view = UINT64_MAX, a SubViewport = its pixel count, 0 = never, e.g. a view in another window).
		uint64_t frame_generation_priority = 0;
		bool reset = false;
		bool orthographic = false;
		float z_near = 0.05f;
		float z_far = 4000.0f;
		float fovy_rad = 1.22173f;
		float aspect = 16.0f / 9.0f;
		Vector2 jitter_pixels;
		Vector2i render_size;
		Vector2i output_size;
		Transform3D cam_transform;
		Transform3D prev_cam_transform;
		Projection cam_projection;
		Projection prev_cam_projection;

		void *frame_token = nullptr;
		void *vk_command_buffer = nullptr;
		VulkanImageResource color_in;
		VulkanImageResource color_out;
		VulkanImageResource depth;
		VulkanImageResource motion_vectors;
	};

	enum ReflexMarker {
		MARKER_SIMULATION_START = 0,
		MARKER_SIMULATION_END = 1,
		MARKER_RENDERSUBMIT_START = 2,
		MARKER_RENDERSUBMIT_END = 3,
		MARKER_PRESENT_START = 4,
		MARKER_PRESENT_END = 5,
	};

private:
	static StreamlineManager *singleton;

	void *interposer_module = nullptr;
	bool sl_initialized = false;
	bool vulkan_bound = false;

	bool dlss_supported = false;
	bool reflex_supported = false;
	bool pcl_supported = false;
	// DLSS Frame Generation: requested by the project (rendering/scaling_3d/nvidia_frame_generation) in a running game,
	// loaded by slInit, and usable on this GPU with the queues the device made for it.
	bool dlss_g_requested = false;
	// Cleared for good (render thread) if DLSS-G ever fails to load or unload; read by the main thread.
	std::atomic<bool> dlss_g_supported{ false };
	// numFramesToGenerateMax from DLSS-G: generated frames per rendered one, so the highest multiplier is this + 1
	// (1 on RTX 40 = 2x, 5 on RTX 50 = 6x).
	uint32_t dlss_g_max_frames = 0;
	// Frame generation the game asked for (0 = off, else the multiplier, 2..get_frame_generation_max()), set on the main thread.
	std::atomic<int> fg_requested{ 0 };
	// Render thread: what Streamline was last told, and for which viewport.
	int fg_applied = 0;
	uint32_t fg_viewport_id = UINT32_MAX;
	// Whether the view carrying frame generation was drawn this render frame.
	bool fg_evaluated_this_frame = false;
	// The candidate view with the highest priority drawn this frame, and last frame's (the one that takes frame
	// generation this frame; UINT32_MAX = none yet, then the first candidate drawn takes it).
	uint64_t fg_best_priority = 0;
	uint32_t fg_best_id = UINT32_MAX;
	uint32_t fg_target_id = UINT32_MAX;
	// Render frames since a DLSS view that may carry frame generation was last drawn. Past FG_IDLE_FRAMES it stops and
	// DLSS-G is unloaded (another upscaler, a screen without 3D); it saturates at FG_IDLE_FRAMES + 1.
	static constexpr uint32_t FG_IDLE_FRAMES = 3;
	uint32_t fg_idle_frames = FG_IDLE_FRAMES + 1;
	// DLSS-G stays unloaded (no hooks, a plain swapchain) while frame generation is off, so off costs nothing: it is
	// loaded when the game turns it on and unloaded again when it goes off, each time while the swapchain is re-made.
	bool fg_loaded = false;
	// Whether DLSS-G was ever loaded this run. Kept through shutdown(): see was_frame_generation_loaded().
	bool fg_loaded_once = false;
	enum FGSwapAction {
		FG_SWAP_NONE,
		FG_SWAP_LOAD, // Load DLSS-G at the next re-creation of the main window's swapchain.
		FG_SWAP_UNLOAD, // Unload it then.
	};
	FGSwapAction fg_swap_action = FG_SWAP_NONE;
	bool fg_rebuild_signaled = false;
	uint32_t fg_state_poll = 0;
	std::atomic<int> fg_last_status{ -1 };

	void *vk_device = nullptr;
	void *fn_vkDeviceWaitIdle = nullptr;
	void *fn_vkCmdPipelineBarrier = nullptr;
	void *fn_vkCmdBlitImage = nullptr;
	void *fn_proxy_vkGetInstanceProcAddr = nullptr;
	void *fn_proxy_vkGetDeviceProcAddr = nullptr;

	// A main-thread frame as handed to the render thread: Streamline's token and the Reflex mode the main thread ran
	// that frame with. A small ring, since the main thread can be a frame or two ahead of the render thread.
	struct FrameSlot {
		std::atomic<void *> token{ nullptr }; // sl::FrameToken *
		std::atomic<int> reflex_mode{ 0 };
	};
	static constexpr uint32_t FRAME_SLOTS = 8;
	FrameSlot frame_slots[FRAME_SLOTS];

	// Main-thread frame state.
	uint32_t main_frame_index = 0;
	FrameSlot *main_frame_slot = nullptr;
	void *main_sl_token = nullptr;
	bool reflex_frame_started = false;
	// Render-thread frame state: the token, and the Reflex mode every render marker of this frame uses.
	void *render_frame_token = nullptr;
	int render_reflex_mode = 0;
	// The main-thread frame index the last render frame adopted (UINT32_MAX: none).
	uint32_t last_adopted_frame_index = UINT32_MAX;
	uint32_t render_fallback_frame_index = 0x80000000u;
	uint64_t render_fallback_frame = UINT64_MAX;

	// Reflex: what the game asked for (main thread), what the render thread last sent to Streamline (at least "on" while
	// DLSS-G is loaded, as NVIDIA requires), and that same mode published for the main thread's next begin_frame().
	std::atomic<int> user_reflex_mode{ 0 };
	int reflex_mode_sent = 0;
	std::atomic<int> active_reflex_mode{ 0 };
	std::atomic<int> dlss_preset{ 0 };

	struct FeatureRequirementInfo {
		Vector<String> vk_features;
		uint32_t extra_queues = 0;
	};
	// Extra Vulkan queues the loaded features need (only DLSS-G asks for any); the device driver creates them.
	uint32_t extra_graphics_queues = 0;
	uint32_t extra_compute_queues = 0;
	HashMap<uint32_t, FeatureRequirementInfo> feature_requirements;
	Vector<String> required_vk_instance_extensions;
	Vector<String> required_vk_device_extensions;
	HashSet<String> required_vk_features;

	struct PendingFree {
		uint32_t viewport_id = 0;
		uint64_t frame = 0;
	};
	// Render thread only (queue_free_viewport, evaluate_dlss, begin_render_frame, shutdown), so no lock.
	LocalVector<PendingFree> pending_frees;
	HashSet<uint32_t> used_viewports;

	// Dynamically resolved Streamline functions (no static .lib linking).
	void *fn_slInit = nullptr;
	void *fn_slShutdown = nullptr;
	void *fn_slSetVulkanInfo = nullptr;
	void *fn_slIsFeatureSupported = nullptr;
	void *fn_slGetFeatureRequirements = nullptr;
	void *fn_slGetFeatureFunction = nullptr;
	void *fn_slSetConstants = nullptr;
	void *fn_slSetTagForFrame = nullptr;
	void *fn_slGetNewFrameToken = nullptr;
	void *fn_slEvaluateFeature = nullptr;
	void *fn_slFreeResources = nullptr;
	void *fn_slSetFeatureLoaded = nullptr;

	void *fn_slDLSSSetOptions = nullptr;
	void *fn_slReflexSetOptions = nullptr;
	void *fn_slReflexSleep = nullptr;
	void *fn_slPCLSetMarker = nullptr;
	void *fn_slDLSSGSetOptions = nullptr;
	void *fn_slDLSSGGetState = nullptr;

	bool _load_interposer_dll();
	void _unload_interposer_dll();
	void _collect_feature_requirements(uint32_t p_feature_id);
	bool _feature_requirements_met(uint32_t p_feature_id, const HashSet<String> &p_enabled_vk_features, bool p_extra_queues_created) const;
	void _update_reflex();
	void _apply_frame_generation(uint32_t p_viewport_id, int p_mode);
	void _stop_frame_generation();
	void _disable_frame_generation();
	void _set_marker(int p_marker, void *p_token);
	void _send_reflex_options(int p_mode);
	void _free_viewport_now(uint32_t p_viewport_id);
	void _record_fallback_blit(const DLSSDispatchParams &p_params) const;

protected:
	static void _bind_methods();

public:
	static StreamlineManager *get_singleton() { return singleton; }
	static void create_singleton();
	static void destroy_singleton();

	// ----- Vulkan lifecycle (called by the Vulkan drivers) -----

	// Before the Vulkan instance is created. Returns true when Streamline is initialized.
	bool pre_vulkan_init();
	bool is_initialized() const { return sl_initialized; }
	const Vector<String> &get_required_vulkan_instance_extensions() const { return required_vk_instance_extensions; }
	const Vector<String> &get_required_vulkan_device_extensions() const { return required_vk_device_extensions; }
	bool requires_vulkan_feature(const String &p_name) const { return required_vk_features.has(p_name); }
	// Manual hooking: Streamline's proxies for the swapchain functions it intercepts.
	void *get_device_proc_proxy(void *p_vk_device, const char *p_name) const;
	void *get_instance_proc_proxy(void *p_vk_instance, const char *p_name) const;
	// Extra queues to create on the main device for Streamline (0 unless frame generation is loaded). The graphics ones go
	// in the graphics family after the engine's own queue, the compute ones in a compute-only family when there is one.
	uint32_t get_extra_graphics_queues() const { return extra_graphics_queues; }
	uint32_t get_extra_compute_queues() const { return extra_compute_queues; }
	// After the Vulkan device is created. p_enabled_vk_features: the Vulkan 1.2/1.3 feature names the device enabled.
	// The queue indices are where Streamline's own queues start in each family; p_extra_queues_created says whether
	// the device made the extra queues asked for above.
	bool post_vulkan_device_init(void *p_vk_instance, void *p_vk_physical_device, void *p_vk_device, uint32_t p_graphics_queue_family, uint32_t p_graphics_queue_index, uint32_t p_compute_queue_family, uint32_t p_compute_queue_index, bool p_extra_queues_created, const HashSet<String> &p_enabled_vk_features, void *p_vk_get_device_proc_addr);
	// The three swapchain hooks below are called by the Vulkan driver for the main window's swapchain only (DLSS-G
	// works on that one); other windows' swapchains (popups, extra windows) never reach them.
	// Render thread, before the main swapchain is re-created (resize, mode change): frame generation must be off then.
	void swapchain_recreating();
	// Render thread, when acquiring a swapchain image: true once when DLSS-G is to be loaded or unloaded, so the
	// driver re-creates the swapchain (flushing the GPU first, as slSetFeatureLoaded needs).
	bool take_swapchain_rebuild();
	// Render thread, between destroying the old swapchain and making the new one: loads or unloads DLSS-G. If that
	// fails, frame generation is switched off for the rest of the run (no rebuild every frame).
	void swapchain_before_create();
	// Waits for the GPU, releases every Streamline resource and unloads the DLL. Safe to call more than once.
	void shutdown();

	// ----- Queries -----
	bool is_available() const { return sl_initialized && vulkan_bound; }
	bool is_dlss_supported() const { return is_available() && dlss_supported; }
	bool is_reflex_supported() const { return is_available() && reflex_supported; }
	bool is_frame_generation_supported() const { return is_available() && dlss_g_supported; }
	// The highest multiplier this GPU allows (2 = 2x on RTX 40, up to 6x on RTX 50), 0 without frame generation.
	int get_frame_generation_max() const { return is_frame_generation_supported() ? int(dlss_g_max_frames) + 1 : 0; }
	String get_sdk_version() const;

	// ----- Settings -----
	// 0 = NVIDIA's default for each quality mode, 1 = force preset K, 2 = force preset J.
	void set_dlss_preset(int p_preset);
	int get_dlss_preset() const { return dlss_preset.load(); }
	// 0 = off, 1 = on, 2 = on + boost. Recorded here; the render thread applies it at its next frame.
	void apply_reflex_mode(int p_mode);
	int get_reflex_mode() const { return user_reflex_mode.load(); }
	// Frame generation, switchable at any time: 0 = off, else the multiplier, 2..get_frame_generation_max() (larger values
	// are clamped to it). It runs only while the main window's 3D view draws with DLSS or DLAA, and Reflex is on while
	// DLSS-G is loaded. Returns the multiplier set.
	int set_frame_generation(int p_multiplier);
	int get_frame_generation() const { return fg_requested.load(); }
	// Whether frame generation ran last frame, and Streamline's status code (0 = OK, -1 = not running).
	bool is_frame_generation_active() const { return fg_last_status.load() == 0; }
	int get_frame_generation_status() const { return fg_last_status.load(); }
	// True once DLSS-G has been loaded at any point this run, even if it has been unloaded or Streamline shut down
	// since. The Vulkan driver uses it to work around an NVIDIA driver crash (see RenderingDeviceDriverVulkan).
	bool was_frame_generation_loaded() const { return fg_loaded_once; }

	// ----- Per-frame -----
	// Main thread, start of the frame: new frame token, Reflex sleep and SIMULATION_START.
	void begin_frame();
	// Main thread, before the frame is handed to the RenderingServer: SIMULATION_END.
	void end_simulation();
	// The main thread's frame for the render thread (opaque; nullptr when there is none). Pass it to begin_render_frame().
	void *get_main_frame_token() const { return main_frame_slot; }
	// Render thread, start of RenderingServer::_draw: adopts the main thread's token and Reflex decision for this
	// frame, sends Reflex options if they changed, and releases viewport resources the GPU is done with.
	void begin_render_frame(void *p_frame_token);
	void *get_render_frame_token();
	// Render thread Reflex markers (RENDERSUBMIT_* and PRESENT_*). Sent only when this frame runs with Reflex.
	void render_marker(int p_marker);

	// ----- DLSS -----
	// Render thread, inside a RenderingDevice driver callback. Records DLSS into the command buffer.
	// On failure it records a plain bilinear blit instead so the output is never left uninitialized.
	bool evaluate_dlss(const DLSSDispatchParams &p_params);
	// Render thread. Frees a viewport's DLSS resources once the frames in flight are done with them. Frame generation on
	// that viewport stops at once, so the next DLSS view takes it over without waiting.
	void queue_free_viewport(uint32_t p_viewport_id);

	StreamlineManager();
	~StreamlineManager();
};
