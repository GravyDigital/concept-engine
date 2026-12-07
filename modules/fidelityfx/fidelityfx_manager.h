#pragma once

#include "core/math/vector2.h"
#include "core/math/vector2i.h"
#include "core/object/object.h"
#include "core/os/mutex.h"
#include "core/string/ustring.h"
#include "core/templates/hash_map.h"

class FidelityFXManager : public Object {
	GDCLASS(FidelityFXManager, Object);

public:
	struct VulkanImageResource {
		void *vk_image = nullptr;
		uint32_t vk_format = 0;
		uint32_t vk_usage = 0;
		uint32_t width = 0;
		uint32_t height = 0;
		uint32_t mip_levels = 1;
		uint32_t array_layers = 1;
		bool is_depth = false;
	};

	struct FSR3DispatchParams {
		uint32_t viewport_id = 0;
		bool reset_accumulation = false;
		bool enable_sharpening = false;
		float sharpness = 0.0f;
		float pre_exposure = 1.0f;
		float delta_time_ms = 16.666f;
		float z_near = 0.05f;
		float z_far = 4000.0f;
		float fovy_rad = 1.22173f;
		Vector2 jitter_pixels;
		Vector2i render_size;
		Vector2i output_size;

		void *vk_command_buffer = nullptr;
		VulkanImageResource color_in;
		VulkanImageResource color_out;
		VulkanImageResource depth;
		VulkanImageResource motion_vectors;
		VulkanImageResource exposure;
		VulkanImageResource reactive;
	};

private:
	struct ViewportUpscaleContext {
		void *ffx_ctx = nullptr;
		Vector2i max_render_size;
		Vector2i max_output_size;
	};

	static FidelityFXManager *singleton;

	void *loader_module = nullptr;
	bool dll_loaded = false;
	bool vulkan_bound = false;
	bool fsr3_supported = false;
	bool amd_fg_supported = false;
	bool swapchain_owned_by_streamline = false;
	int active_amd_fg_mode = 0;

	void *vk_physical_device = nullptr;
	void *vk_device = nullptr;
	void *vk_get_device_proc_addr = nullptr;

	// Dynamically resolved FFX API v2.x loader functions (amd_fidelityfx_loader_vk.dll).
	void *fn_ffxCreateContext = nullptr;
	void *fn_ffxDestroyContext = nullptr;
	void *fn_ffxConfigure = nullptr;
	void *fn_ffxQuery = nullptr;
	void *fn_ffxDispatch = nullptr;

	Mutex ctx_mutex;
	HashMap<uint32_t, ViewportUpscaleContext> upscale_contexts;

	bool _load_loader_dll();
	void _destroy_all_contexts();

protected:
	static void _bind_methods();

public:
	static FidelityFXManager *get_singleton();
	static void destroy_singleton();

	bool post_vulkan_device_init(void *p_vk_physical_device, void *p_vk_device, void *p_vk_get_device_proc_addr, bool p_streamline_owns_swapchain);
	void shutdown();

	bool is_available() const { return dll_loaded && vulkan_bound; }
	bool is_fsr3_supported() const { return is_available() && fsr3_supported; }
	bool is_amd_fg_supported() const { return is_available() && amd_fg_supported && !swapchain_owned_by_streamline; }
	String get_sdk_version() const;

	bool evaluate_fsr3(const FSR3DispatchParams &p_params);
	void free_viewport_resources(uint32_t p_viewport_id);

	// Opt-in AMD FSR Frame Generation (mutually exclusive with NVIDIA DLSS-G).
	void apply_amd_fg_mode(int p_mode);
	int get_amd_fg_mode() const { return active_amd_fg_mode; }

	FidelityFXManager();
	~FidelityFXManager();
};
