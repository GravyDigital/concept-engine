#pragma once

#include "core/math/projection.h"
#include "core/math/transform_3d.h"
#include "core/math/vector2.h"
#include "core/math/vector2i.h"
#include "core/object/object.h"
#include "core/string/ustring.h"
#include "core/templates/vector.h"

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
		uint32_t mip_levels = 1;
		uint32_t array_layers = 1;
	};

	struct DLSSDispatchParams {
		uint32_t viewport_id = 0;
		bool is_dlaa = false;
		bool reset_accumulation = false;
		bool use_auto_exposure = false;
		bool orthographic = false;
		float pre_exposure = 1.0f;
		float delta_time_ms = 16.666f;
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

		void *vk_command_buffer = nullptr;
		VulkanImageResource color_in;
		VulkanImageResource color_out;
		VulkanImageResource depth;
		VulkanImageResource motion_vectors;
		VulkanImageResource exposure;
		VulkanImageResource reactive;
	};

private:
	static StreamlineManager *singleton;

	void *interposer_module = nullptr;
	bool dll_loaded = false;
	bool sl_initialized = false;
	bool vulkan_bound = false;

	bool dlss_supported = false;
	bool dlss_rr_supported = false;
	bool dlss_g_supported = false;
	bool reflex_supported = false;
	bool pcl_supported = false;

	uint32_t dlss_g_max_frames_to_generate = 0;
	uint32_t frame_counter = 0;
	void *current_frame_token = nullptr;
	int active_reflex_mode = 0;
	int active_dlss_g_mode = 0;
	int last_dlss_g_status = -1;
	int last_dlss_g_presented_frames = 0;
	void *fn_vkGetInstanceProcAddr = nullptr;

	Vector<String> required_vk_instance_extensions;
	Vector<String> required_vk_device_extensions;
	Vector<String> required_vk_features_12;
	Vector<String> required_vk_features_13;

	// Dynamically resolved core Streamline function pointers (no static .lib linking).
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

	// Dynamically resolved feature function pointers (via slGetFeatureFunction).
	void *fn_slDLSSSetOptions = nullptr;
	void *fn_slDLSSGetOptimalSettings = nullptr;
	void *fn_slDLSSDSetOptions = nullptr;
	void *fn_slDLSSGSetOptions = nullptr;
	void *fn_slDLSSGGetState = nullptr;
	void *fn_slReflexSetOptions = nullptr;
	void *fn_slReflexSleep = nullptr;
	void *fn_slPCLSetMarker = nullptr;

	bool _load_interposer_dll();
	void _collect_feature_requirements(uint32_t p_feature_id);
	void _resolve_feature_functions();

protected:
	static void _bind_methods();

public:
	static StreamlineManager *get_singleton();
	static void destroy_singleton();

	// Lifecycle hooks called by RenderingContextDriverVulkan.
	bool pre_vulkan_init();
	bool post_vulkan_device_init(
			void *p_vk_instance,
			void *p_vk_physical_device,
			void *p_vk_device,
			uint32_t p_graphics_queue_family,
			uint32_t p_graphics_queue_index,
			uint32_t p_compute_queue_family,
			uint32_t p_compute_queue_index);
	void shutdown();

	// Vulkan extension & feature requirements queried before instance/device creation.
	const Vector<String> &get_required_vulkan_instance_extensions() const { return required_vk_instance_extensions; }
	const Vector<String> &get_required_vulkan_device_extensions() const { return required_vk_device_extensions; }
	const Vector<String> &get_required_vulkan_features_12() const { return required_vk_features_12; }
	const Vector<String> &get_required_vulkan_features_13() const { return required_vk_features_13; }

	// Runtime feature availability queries.
	bool is_available() const { return sl_initialized && vulkan_bound; }
	bool is_dlss_supported() const { return is_available() && dlss_supported && fn_slDLSSSetOptions != nullptr; }
	bool is_dlss_rr_supported() const { return is_available() && dlss_rr_supported && fn_slDLSSDSetOptions != nullptr; }
	bool is_dlss_g_supported() const { return is_available() && dlss_g_supported && fn_slDLSSGSetOptions != nullptr; }
	bool is_reflex_supported() const { return is_available() && reflex_supported && fn_slReflexSetOptions != nullptr; }
	int get_dlss_g_max_frames_to_generate() const { return int(dlss_g_max_frames_to_generate); }
	String get_sdk_version() const;

	enum ReflexMarker {
		MARKER_SIMULATION_START = 0,
		MARKER_SIMULATION_END = 1,
		MARKER_RENDERSUBMIT_START = 2,
		MARKER_RENDERSUBMIT_END = 3,
		MARKER_PRESENT_START = 4,
		MARKER_PRESENT_END = 5,
	};

	// DLSS 4.5 evaluation hook called by RendererSceneRenderRD before tone mapping.
	bool evaluate_dlss(const DLSSDispatchParams &p_params);
	void free_viewport_resources(uint32_t p_viewport_id);

	// Opt-in NVIDIA Reflex Low-Latency mode & PCL markers (default OFF).
	void begin_frame();
	void apply_reflex_mode(int p_mode);
	int get_reflex_mode() const { return active_reflex_mode; }
	void reflex_sleep();
	void set_reflex_marker(int p_marker);

	// Opt-in DLSS 4.5 Multi Frame Generation (DLSS-G / MFG, default OFF).
	void apply_dlss_g_mode(int p_mode, uint32_t p_viewport_id = 0);
	int get_dlss_g_mode() const { return active_dlss_g_mode; }
	void poll_dlss_g_state(uint32_t p_viewport_id = 0);
	int get_dlss_g_status(uint32_t p_viewport_id = 0) const;
	int get_dlss_g_presented_frames(uint32_t p_viewport_id = 0) const;
	void *get_vk_get_instance_proc_addr() const { return fn_vkGetInstanceProcAddr; }

	StreamlineManager();
	~StreamlineManager();
};
