#pragma once

#include "core/math/vector2.h"
#include "core/math/vector2i.h"
#include "core/object/object.h"
#include "core/os/mutex.h"
#include "core/string/ustring.h"
#include "core/templates/hash_map.h"
#include "core/templates/local_vector.h"

// AMD FidelityFX SDK: FSR 3.1 / FSR 4 upscaling, loaded at runtime from amd_fidelityfx_loader_vk.dll
// next to the executable. When it is missing or unsupported, the renderer uses stock FSR 2.2 instead.
//
// Threading: prepare_viewport(), evaluate_fsr3(), queue_free_viewport() and process_deferred_frees()
// all run on the render thread.
class FidelityFXManager : public Object {
	GDCLASS(FidelityFXManager, Object);

public:
	struct VulkanImageResource {
		void *vk_image = nullptr;
		uint32_t vk_format = 0;
		uint32_t vk_usage = 0;
		uint32_t width = 0;
		uint32_t height = 0;
	};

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
	};
	struct PendingDestroy {
		void *ffx_ctx = nullptr;
		uint64_t frame = 0;
	};

	static FidelityFXManager *singleton;

	void *loader_module = nullptr;
	bool init_attempted = false;
	bool vulkan_bound = false;
	bool fsr3_supported = false;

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

	// Called by the Vulkan driver for the main rendering device only.
	bool post_vulkan_device_init(void *p_vk_physical_device, void *p_vk_device, void *p_vk_get_device_proc_addr);
	bool is_bound_to_device(void *p_vk_device) const { return vulkan_bound && vk_device == p_vk_device; }
	// Waits for the GPU, destroys every context and unloads the DLL. Safe to call more than once.
	void shutdown();

	bool is_available() const { return vulkan_bound; }
	bool is_fsr3_supported() const { return vulkan_bound && fsr3_supported; }
	String get_sdk_version() const;

	// Render thread, before queueing a dispatch: makes sure the viewport's context exists for these sizes
	// (pipelines are compiled here, never while a command buffer is being recorded).
	bool prepare_viewport(uint32_t p_viewport_id, const Vector2i &p_render_size, const Vector2i &p_output_size);
	// Render thread, inside a RenderingDevice driver callback. On failure records a plain bilinear blit.
	bool evaluate_fsr3(const FSR3DispatchParams &p_params);
	void queue_free_viewport(uint32_t p_viewport_id);
	void process_deferred_frees();

	FidelityFXManager();
	~FidelityFXManager();
};
