#pragma once

#include "core/math/projection.h"
#include "core/math/transform_3d.h"
#include "core/math/vector2.h"
#include "core/math/vector2i.h"
#include "core/object/object.h"
#include "core/os/mutex.h"
#include "core/string/ustring.h"
#include "core/templates/hash_map.h"
#include "core/templates/hash_set.h"
#include "core/templates/local_vector.h"
#include "core/templates/safe_refcount.h"
#include "core/templates/vector.h"

#include <atomic>

// NVIDIA Streamline integration: DLSS Super Resolution / DLAA, NVIDIA Reflex and, when the project asks for it,
// DLSS Frame Generation (loaded at launch, off until the game turns it on, switchable at any time).
// Everything is loaded at runtime from the signed sl.interposer.dll next to the executable.
// When the DLL is missing, unsigned or the GPU is unsupported, nothing here runs and the
// renderer falls back to the stock upscalers.
//
// Threading:
// - begin_frame(), apply_reflex_mode() and the "main" Reflex markers run on the main thread.
// - begin_render_frame(), the "render" Reflex markers, prepare/evaluate and viewport frees run
//   on the render thread.
class StreamlineManager : public Object {
	GDCLASS(StreamlineManager, Object);

public:
	struct VulkanImageResource {
		void *vk_image = nullptr;
		void *vk_image_view = nullptr;
		uint32_t vk_format = 0;
		uint32_t vk_layout = 0;
		uint32_t vk_usage = 0;
		uint32_t width = 0;
		uint32_t height = 0;
	};

	struct DLSSDispatchParams {
		uint32_t viewport_id = 0;
		bool is_dlaa = false;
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
	bool dlss_g_supported = false;
	uint32_t dlss_g_max_frames = 0; // numFramesToGenerateMax: 1 = up to 2x, 3 = up to 4x.
	// Frame generation the game asked for (0 = off, else 2/3/4 for 2x/3x/4x), set on the main thread.
	std::atomic<int> fg_requested{ 0 };
	// Render thread: what Streamline was last told, and for which viewport.
	int fg_applied = 0;
	uint32_t fg_viewport_id = UINT32_MAX;
	uint32_t fg_frames_without_dlss = 0;
	// DLSS-G stays unloaded (no hooks, a plain swapchain) while frame generation is off, so off costs nothing: it is
	// loaded when the game turns it on and unloaded again when it goes off, each time while the swapchain is re-made.
	bool fg_loaded = false;
	int fg_swap_action = 0; // 0 nothing, 1 load DLSS-G, 2 unload it (at the next swapchain re-creation).
	bool fg_rebuild_signaled = false;
	uint32_t dlss_frames_idle = 1000; // Render frames since the last DLSS evaluate.
	uint32_t fg_state_poll = 0;
	std::atomic<int> fg_last_status{ -1 };

	void *vk_device = nullptr;
	void *fn_vkDeviceWaitIdle = nullptr;
	void *fn_vkCmdPipelineBarrier = nullptr;
	void *fn_vkCmdBlitImage = nullptr;
	void *fn_proxy_vkGetInstanceProcAddr = nullptr;
	void *fn_proxy_vkGetDeviceProcAddr = nullptr;

	// Main-thread frame state.
	uint32_t main_frame_index = 0;
	void *main_frame_token = nullptr;
	bool reflex_frame_started = false;
	// Render-thread frame state.
	void *render_frame_token = nullptr;
	// The main-thread frame index the last render frame adopted (UINT32_MAX: none).
	uint32_t last_adopted_frame_index = UINT32_MAX;
	uint32_t render_fallback_frame_index = 0x80000000u;
	uint64_t render_fallback_frame = UINT64_MAX;

	// Reflex: what the game asked for, and what runs (at least "on" while frame generation is, as NVIDIA requires).
	std::atomic<int> user_reflex_mode{ 0 };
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
	Mutex pending_free_mutex;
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
	// Render thread, before the main swapchain is re-created (resize, mode change): frame generation must be off then.
	void swapchain_recreating();
	// Render thread, when acquiring a swapchain image: true once when DLSS-G is to be loaded or unloaded, so the
	// driver re-creates the swapchain (flushing the GPU first, as slSetFeatureLoaded needs).
	bool take_swapchain_rebuild();
	// Render thread, between destroying the old swapchain and making the new one: loads or unloads DLSS-G.
	void swapchain_before_create();
	// Waits for the GPU, releases every Streamline resource and unloads the DLL. Safe to call more than once.
	void shutdown();

	// ----- Queries -----
	bool is_available() const { return sl_initialized && vulkan_bound; }
	bool is_dlss_supported() const { return is_available() && dlss_supported; }
	bool is_reflex_supported() const { return is_available() && reflex_supported; }
	bool is_frame_generation_supported() const { return is_available() && dlss_g_supported; }
	// The highest multiplier this GPU allows (2 = 2x; 4 = 4x on RTX 50), 0 without frame generation.
	int get_frame_generation_max() const { return is_frame_generation_supported() ? int(dlss_g_max_frames) + 1 : 0; }
	String get_sdk_version() const;

	// ----- Settings -----
	// 0 = NVIDIA's default for each quality mode, 1 = force preset K, 2 = force preset J.
	void set_dlss_preset(int p_preset);
	int get_dlss_preset() const { return dlss_preset.load(); }
	// 0 = off, 1 = on, 2 = on + boost.
	void apply_reflex_mode(int p_mode);
	int get_reflex_mode() const { return user_reflex_mode.load(); }
	// Frame generation, switchable at any time: 0 = off, 2/3/4 = 2x/3x/4x (clamped to the GPU's maximum). It runs only
	// while the 3D view draws with DLSS or DLAA, and turns Reflex on while it runs. Returns the multiplier set.
	int set_frame_generation(int p_multiplier);
	int get_frame_generation() const { return fg_requested.load(); }
	// Whether frame generation ran last frame, and Streamline's status code (0 = OK, -1 = not running).
	bool is_frame_generation_active() const { return fg_last_status.load() == 0; }
	int get_frame_generation_status() const { return fg_last_status.load(); }

	// ----- Per-frame -----
	// Main thread, start of the frame: new frame token, Reflex sleep and SIMULATION_START.
	void begin_frame();
	// Main thread, before the frame is handed to the RenderingServer: SIMULATION_END.
	void end_simulation();
	void *get_main_frame_token() const { return main_frame_token; }
	// Render thread, start of RenderingServer::_draw: adopts the main thread's token for this frame
	// and releases viewport resources the GPU is done with.
	void begin_render_frame(void *p_frame_token);
	void *get_render_frame_token();
	// Render thread Reflex markers (RENDERSUBMIT_* and PRESENT_*).
	void render_marker(int p_marker);

	// ----- DLSS -----
	// Render thread, inside a RenderingDevice driver callback. Records DLSS into the command buffer.
	// On failure it records a plain bilinear blit instead so the output is never left uninitialized.
	bool evaluate_dlss(const DLSSDispatchParams &p_params);
	// Render thread. Frees a viewport's DLSS resources once the frames in flight are done with them.
	void queue_free_viewport(uint32_t p_viewport_id);

	StreamlineManager();
	~StreamlineManager();
};
