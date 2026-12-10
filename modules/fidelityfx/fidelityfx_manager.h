#pragma once

#include "core/math/vector2.h"
#include "core/math/vector2i.h"
#include "core/object/object.h"
#include "core/os/mutex.h"
#include "core/string/ustring.h"
#include "core/templates/hash_map.h"
#include "core/templates/local_vector.h"
#include "servers/rendering/renderer_rd/upscaler_common.h"

#include <atomic>

// AMD FidelityFX SDK: FSR 3.1 / FSR 4 upscaling, loaded at runtime from amd_fidelityfx_loader_vk.dll
// next to the executable. When it is missing or unsupported, the renderer uses stock FSR 2.2 instead.
//
// Loading: the Vulkan driver only registers its main device. The DLL is loaded the first time something asks
// for FSR 3.1/4 (is_fsr3_supported(), from RendererViewport or a script), so a project that never selects
// SCALING_3D_MODE_FSR3 loads nothing, as on stock Godot.
//
// Threading: prepare_viewport(), evaluate_fsr3(), queue_free_viewport() and process_deferred_frees()
// all run on the render thread. is_fsr3_supported() may run on any thread (the first call loads the SDK).
class FidelityFXManager : public Object {
	GDCLASS(FidelityFXManager, Object);

public:
	using VulkanImageResource = UpscalerVulkanImage;

	struct FSR3DispatchParams {
		uint32_t viewport_id = 0;
		bool reset = false;
		bool enable_sharpening = false;
		float sharpness = 0.0f;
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
	};

private:
	struct ViewportContext {
		void *ffx_ctx = nullptr;
		Vector2i max_render_size;
		Vector2i output_size;
		Vector2i failed_output_size; // Creation failed at this size: not retried until the size changes.
	};
	struct PendingDestroy {
		void *ffx_ctx = nullptr;
		uint64_t frame = 0;
	};

	static FidelityFXManager *singleton;

	void *loader_module = nullptr;
	// amd_fidelityfx_upscaler_vk.dll, checked and loaded before the loader so the loader uses this copy.
	void *provider_module = nullptr;
	// Name of the upscaler version the loaded provider uses (set once, before vulkan_bound).
	String provider_version;
	bool device_registered = false;
	std::atomic<bool> bind_attempted{ false };
	std::atomic<bool> vulkan_bound{ false };
	Mutex bind_mutex;

	void *vk_physical_device = nullptr;
	void *vk_device = nullptr;
	void *vk_get_device_proc_addr = nullptr;
	void *fn_vkDeviceWaitIdle = nullptr;
	void *fn_vkCmdPipelineBarrier = nullptr;
	void *fn_vkCmdBlitImage = nullptr;

	void *fn_ffxCreateContext = nullptr;
	void *fn_ffxDestroyContext = nullptr;
	void *fn_ffxQuery = nullptr;
	void *fn_ffxDispatch = nullptr;

	Mutex ctx_mutex;
	HashMap<uint32_t, ViewportContext> contexts;
	LocalVector<PendingDestroy> pending_destroys;

	bool _ensure_bound();
	bool _load_loader_dll();
	void _unload_loader_dll();
	void _destroy_context_now(void *p_ctx);
	void _destroy_context_later(void *p_ctx);
	void _record_fallback_blit(const FSR3DispatchParams &p_params) const;

protected:
	static void _bind_methods();

public:
	static FidelityFXManager *get_singleton() { return singleton; }
	static void create_singleton();
	static void destroy_singleton();

	// Called by the Vulkan driver for its main rendering device. Only remembers the device; loads nothing.
	// True when p_vk_device is the registered device (the driver then calls shutdown() before destroying it).
	bool register_device(void *p_vk_physical_device, void *p_vk_device, void *p_vk_get_device_proc_addr);
	// Waits for the GPU, destroys every context and unloads the DLL. Safe to call more than once.
	void shutdown();

	// True once the SDK is loaded and bound (never before something asked for FSR 3.1/4).
	bool is_available() const { return vulkan_bound.load(); }
	// Loads and binds the SDK on first use. False without the DLLs or on an unsupported GPU.
	bool is_fsr3_supported();
	// The loaded provider's FSR version once bound, otherwise the version of the headers the engine was built with.
	String get_sdk_version() const;

	// Render thread, before queueing a dispatch: makes sure the viewport's context exists for these sizes
	// (pipelines are compiled here, never while a command buffer is being recorded).
	bool prepare_viewport(uint32_t p_viewport_id, const Vector2i &p_render_size, const Vector2i &p_output_size);
	// Render thread, inside a RenderingDevice driver callback. On failure records a plain bilinear blit.
	bool evaluate_fsr3(const FSR3DispatchParams &p_params);
	void queue_free_viewport(uint32_t p_viewport_id);
	// Render thread, once per frame: destroys contexts the GPU is done with (after a resize or a freed viewport).
	void process_deferred_frees();

	FidelityFXManager();
	~FidelityFXManager();
};
