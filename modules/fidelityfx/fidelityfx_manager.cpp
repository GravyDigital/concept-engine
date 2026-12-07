#include "fidelityfx_manager.h"

#include "core/object/class_db.h"
#include "core/os/os.h"
#include "core/string/print_string.h"

#ifdef STREAMLINE_ENABLED
#include "modules/streamline/streamline_manager.h"
#endif

#ifdef WINDOWS_ENABLED
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#include <vulkan/vulkan.h>

#include <ffx_api.h>
#include <ffx_api_types.h>
#include <ffx_framegeneration.h>
#include <ffx_upscale.h>
#include <vk/ffx_api_vk.h>

FidelityFXManager *FidelityFXManager::singleton = nullptr;

FidelityFXManager *FidelityFXManager::get_singleton() {
	if (singleton == nullptr) {
		singleton = memnew(FidelityFXManager);
	}
	return singleton;
}

void FidelityFXManager::destroy_singleton() {
	if (singleton != nullptr) {
		singleton->shutdown();
		memdelete(singleton);
		singleton = nullptr;
	}
}

FidelityFXManager::FidelityFXManager() {}

FidelityFXManager::~FidelityFXManager() {
	shutdown();
}

void FidelityFXManager::_bind_methods() {
	ClassDB::bind_method(D_METHOD("is_available"), &FidelityFXManager::is_available);
	ClassDB::bind_method(D_METHOD("is_fsr3_supported"), &FidelityFXManager::is_fsr3_supported);
	ClassDB::bind_method(D_METHOD("is_amd_fg_supported"), &FidelityFXManager::is_amd_fg_supported);
	ClassDB::bind_method(D_METHOD("get_sdk_version"), &FidelityFXManager::get_sdk_version);
	ClassDB::bind_method(D_METHOD("apply_amd_fg_mode", "mode"), &FidelityFXManager::apply_amd_fg_mode);
	ClassDB::bind_method(D_METHOD("get_amd_fg_mode"), &FidelityFXManager::get_amd_fg_mode);
}

String FidelityFXManager::get_sdk_version() const {
	return vformat("FSR %d.%d.%d / FG %d.%d.%d",
			FFX_UPSCALER_VERSION_MAJOR, FFX_UPSCALER_VERSION_MINOR, FFX_UPSCALER_VERSION_PATCH,
			FFX_FRAMEGENERATION_VERSION_MAJOR, FFX_FRAMEGENERATION_VERSION_MINOR, FFX_FRAMEGENERATION_VERSION_PATCH);
}

bool FidelityFXManager::_load_loader_dll() {
	if (dll_loaded) {
		return true;
	}
#ifdef WINDOWS_ENABLED
	String exe_dir = OS::get_singleton()->get_executable_path().get_base_dir();
	String dll_path = exe_dir.path_join("amd_fidelityfx_loader_vk.dll");

	HMODULE mod = nullptr;
	if (!exe_dir.is_empty()) {
		Char16String wpath = dll_path.utf16();
		mod = LoadLibraryW((LPCWSTR)wpath.get_data());
	}
	if (mod == nullptr) {
		mod = LoadLibraryW(L"amd_fidelityfx_loader_vk.dll");
	}
	if (mod == nullptr) {
		print_verbose("FidelityFX: amd_fidelityfx_loader_vk.dll not found; FSR 3.1/4 disabled (stock FSR 2.2 fallback active).");
		return false;
	}

	fn_ffxCreateContext = (void *)GetProcAddress(mod, "ffxCreateContext");
	fn_ffxDestroyContext = (void *)GetProcAddress(mod, "ffxDestroyContext");
	fn_ffxConfigure = (void *)GetProcAddress(mod, "ffxConfigure");
	fn_ffxQuery = (void *)GetProcAddress(mod, "ffxQuery");
	fn_ffxDispatch = (void *)GetProcAddress(mod, "ffxDispatch");

	if (!fn_ffxCreateContext || !fn_ffxDestroyContext || !fn_ffxConfigure || !fn_ffxQuery || !fn_ffxDispatch) {
		print_verbose("FidelityFX: amd_fidelityfx_loader_vk.dll missing required exports; unloading.");
		FreeLibrary(mod);
		return false;
	}

	loader_module = (void *)mod;
	dll_loaded = true;
	print_verbose(vformat("FidelityFX: Loaded amd_fidelityfx_loader_vk.dll (%s).", get_sdk_version()));
	return true;
#else
	return false;
#endif
}

bool FidelityFXManager::post_vulkan_device_init(void *p_vk_physical_device, void *p_vk_device, void *p_vk_get_device_proc_addr, bool p_streamline_owns_swapchain) {
	if (vulkan_bound) {
		return true;
	}
	if (!p_vk_physical_device || !p_vk_device || !p_vk_get_device_proc_addr) {
		return false;
	}
	if (!_load_loader_dll()) {
		return false;
	}

	vk_physical_device = p_vk_physical_device;
	vk_device = p_vk_device;
	vk_get_device_proc_addr = p_vk_get_device_proc_addr;
	swapchain_owned_by_streamline = p_streamline_owns_swapchain;

	auto p_query = reinterpret_cast<PfnFfxQuery>(fn_ffxQuery);

	VkDeviceContext dev_ctx{};
	dev_ctx.vkDevice = static_cast<VkDevice>(vk_device);
	dev_ctx.vkPhysicalDevice = static_cast<VkPhysicalDevice>(vk_physical_device);
	dev_ctx.vkDeviceProcAddr = reinterpret_cast<PFN_vkGetDeviceProcAddr>(vk_get_device_proc_addr);

	// Probe FSR 3.1 / FSR 4 Upscaler availability on this Vulkan device.
	{
		ffxQueryDescGetVersions qv{};
		qv.header.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
		qv.createDescType = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
		qv.device = &dev_ctx;
		uint64_t count = 0;
		qv.outputCount = &count;
		if (p_query(nullptr, &qv.header) == FFX_API_RETURN_OK && count > 0) {
			fsr3_supported = true;
		}
	}

	// Probe AMD FSR Frame Generation availability.
	{
		ffxQueryDescGetVersions qv{};
		qv.header.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
		qv.createDescType = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION;
		qv.device = &dev_ctx;
		uint64_t count = 0;
		qv.outputCount = &count;
		if (p_query(nullptr, &qv.header) == FFX_API_RETURN_OK && count > 0) {
			amd_fg_supported = true;
		}
	}

	vulkan_bound = true;
	print_verbose(vformat("FidelityFX: Vulkan device bound! Features — FSR 3.1/4 Upscaling: %s, AMD Frame Gen: %s (swapchain_conflict=%s).",
			fsr3_supported ? "YES" : "NO",
			amd_fg_supported ? "YES" : "NO",
			swapchain_owned_by_streamline ? "YES [DLSS-G active]" : "NO"));
	return fsr3_supported || amd_fg_supported;
}

static FfxApiResource _make_ffx_vk_resource(const FidelityFXManager::VulkanImageResource &p_src, uint32_t p_state) {
	if (p_src.vk_image == nullptr || p_src.width == 0 || p_src.height == 0) {
		FfxApiResource empty{};
		return empty;
	}
	VkImageCreateInfo ci{};
	ci.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	ci.imageType = VK_IMAGE_TYPE_2D;
	ci.format = static_cast<VkFormat>(p_src.vk_format);
	ci.extent.width = p_src.width;
	ci.extent.height = p_src.height;
	ci.extent.depth = 1;
	ci.mipLevels = MAX(1u, p_src.mip_levels);
	ci.arrayLayers = MAX(1u, p_src.array_layers);
	ci.usage = p_src.vk_usage;
	FfxApiResourceDescription desc = ffxApiGetImageResourceDescriptionVK(static_cast<VkImage>(p_src.vk_image), ci, 0);
	return ffxApiGetResourceVK(p_src.vk_image, desc, p_state);
}

bool FidelityFXManager::evaluate_fsr3(const FSR3DispatchParams &p_params) {
	if (!is_fsr3_supported() || !fn_ffxCreateContext || !fn_ffxDispatch || !fn_ffxDestroyContext) {
		return false;
	}
	if (!p_params.vk_command_buffer || !p_params.color_in.vk_image || !p_params.color_out.vk_image ||
			!p_params.depth.vk_image || !p_params.motion_vectors.vk_image) {
		return false;
	}

	MutexLock lock(ctx_mutex);

	auto p_create = reinterpret_cast<PfnFfxCreateContext>(fn_ffxCreateContext);
	auto p_destroy = reinterpret_cast<PfnFfxDestroyContext>(fn_ffxDestroyContext);
	auto p_dispatch = reinterpret_cast<PfnFfxDispatch>(fn_ffxDispatch);

	ViewportUpscaleContext &vctx = upscale_contexts[p_params.viewport_id];
	const bool needs_recreate = (vctx.ffx_ctx == nullptr) ||
			(p_params.render_size.x > vctx.max_render_size.x) ||
			(p_params.render_size.y > vctx.max_render_size.y) ||
			(p_params.output_size != vctx.max_output_size);

	if (needs_recreate) {
		if (vctx.ffx_ctx != nullptr) {
			ffxContext old_ctx = vctx.ffx_ctx;
			p_destroy(&old_ctx, nullptr);
			vctx.ffx_ctx = nullptr;
		}

		ffxCreateBackendVKDesc backend_desc{};
		backend_desc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK;
		backend_desc.deviceContext.vkDevice = static_cast<VkDevice>(vk_device);
		backend_desc.deviceContext.vkPhysicalDevice = static_cast<VkPhysicalDevice>(vk_physical_device);
		backend_desc.deviceContext.vkDeviceProcAddr = reinterpret_cast<PFN_vkGetDeviceProcAddr>(vk_get_device_proc_addr);

		ffxCreateContextDescUpscale upscale_desc{};
		upscale_desc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
		upscale_desc.header.pNext = &backend_desc.header;
		upscale_desc.flags = FFX_UPSCALE_ENABLE_HIGH_DYNAMIC_RANGE |
				FFX_UPSCALE_ENABLE_DEPTH_INVERTED |
				FFX_UPSCALE_ENABLE_AUTO_EXPOSURE;
		upscale_desc.maxRenderSize.width = uint32_t(MAX(p_params.render_size.x, p_params.output_size.x));
		upscale_desc.maxRenderSize.height = uint32_t(MAX(p_params.render_size.y, p_params.output_size.y));
		upscale_desc.maxUpscaleSize.width = uint32_t(p_params.output_size.x);
		upscale_desc.maxUpscaleSize.height = uint32_t(p_params.output_size.y);

		ffxContext new_ctx = nullptr;
		ffxReturnCode_t rc = p_create(&new_ctx, &upscale_desc.header, nullptr);
		if (rc != FFX_API_RETURN_OK || new_ctx == nullptr) {
			WARN_PRINT_ONCE(vformat("FidelityFX: ffxCreateContext(FSR3/4) failed with code %d; falling back to FSR 2.2.", int(rc)));
			fsr3_supported = false;
			return false;
		}
		vctx.ffx_ctx = new_ctx;
		vctx.max_render_size = Vector2i(int(upscale_desc.maxRenderSize.width), int(upscale_desc.maxRenderSize.height));
		vctx.max_output_size = p_params.output_size;
	}

	ffxDispatchDescUpscale dd{};
	dd.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
	dd.commandList = p_params.vk_command_buffer;
	dd.color = _make_ffx_vk_resource(p_params.color_in, FFX_API_RESOURCE_STATE_COMPUTE_READ);
	dd.depth = _make_ffx_vk_resource(p_params.depth, FFX_API_RESOURCE_STATE_COMPUTE_READ);
	dd.motionVectors = _make_ffx_vk_resource(p_params.motion_vectors, FFX_API_RESOURCE_STATE_COMPUTE_READ);
	dd.exposure = _make_ffx_vk_resource(p_params.exposure, FFX_API_RESOURCE_STATE_COMPUTE_READ);
	dd.reactive = _make_ffx_vk_resource(p_params.reactive, FFX_API_RESOURCE_STATE_COMPUTE_READ);
	dd.output = _make_ffx_vk_resource(p_params.color_out, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);

	// FSR 3.1/4 uses the same jitter & motionVectorScale convention as FSR 2.2.
	dd.jitterOffset.x = p_params.jitter_pixels.x;
	dd.jitterOffset.y = p_params.jitter_pixels.y;
	dd.motionVectorScale.x = float(p_params.render_size.x);
	dd.motionVectorScale.y = float(p_params.render_size.y);
	dd.renderSize.width = uint32_t(p_params.render_size.x);
	dd.renderSize.height = uint32_t(p_params.render_size.y);
	dd.upscaleSize.width = uint32_t(p_params.output_size.x);
	dd.upscaleSize.height = uint32_t(p_params.output_size.y);
	dd.enableSharpening = p_params.enable_sharpening;
	dd.sharpness = CLAMP(p_params.sharpness, 0.0f, 1.0f);
	dd.frameTimeDelta = MAX(0.1f, p_params.delta_time_ms);
	dd.preExposure = MAX(0.0001f, p_params.pre_exposure);
	dd.reset = p_params.reset_accumulation;
	dd.cameraNear = p_params.z_near;
	dd.cameraFar = p_params.z_far;
	dd.cameraFovAngleVertical = p_params.fovy_rad;
	dd.viewSpaceToMetersFactor = 1.0f;

	ffxContext ctx = vctx.ffx_ctx;
	ffxReturnCode_t rc = p_dispatch(&ctx, &dd.header);
	if (rc != FFX_API_RETURN_OK) {
		WARN_PRINT_ONCE(vformat("FidelityFX: ffxDispatch(FSR3/4) returned code %d.", int(rc)));
		return false;
	}
	return true;
}

void FidelityFXManager::free_viewport_resources(uint32_t p_viewport_id) {
	MutexLock lock(ctx_mutex);
	if (upscale_contexts.has(p_viewport_id)) {
		ViewportUpscaleContext &vctx = upscale_contexts[p_viewport_id];
		if (vctx.ffx_ctx != nullptr && fn_ffxDestroyContext != nullptr) {
			auto p_destroy = reinterpret_cast<PfnFfxDestroyContext>(fn_ffxDestroyContext);
			ffxContext ctx = vctx.ffx_ctx;
			p_destroy(&ctx, nullptr);
		}
		upscale_contexts.erase(p_viewport_id);
	}
}

void FidelityFXManager::_destroy_all_contexts() {
	MutexLock lock(ctx_mutex);
	if (fn_ffxDestroyContext != nullptr) {
		auto p_destroy = reinterpret_cast<PfnFfxDestroyContext>(fn_ffxDestroyContext);
		for (KeyValue<uint32_t, ViewportUpscaleContext> &E : upscale_contexts) {
			if (E.value.ffx_ctx != nullptr) {
				ffxContext ctx = E.value.ffx_ctx;
				p_destroy(&ctx, nullptr);
			}
		}
	}
	upscale_contexts.clear();
}

void FidelityFXManager::apply_amd_fg_mode(int p_mode) {
	p_mode = CLAMP(p_mode, 0, 1);
	if (p_mode > 0) {
		// Mutual exclusion: disable NVIDIA DLSS-G before activating AMD Frame Gen so swapchains never conflict.
#ifdef STREAMLINE_ENABLED
		StreamlineManager *sl = StreamlineManager::get_singleton();
		if (sl != nullptr && sl->get_dlss_g_mode() > 0) {
			sl->apply_dlss_g_mode(0);
		}
#endif
		if (!is_amd_fg_supported()) {
			active_amd_fg_mode = 0;
			return;
		}
	}
	active_amd_fg_mode = p_mode;
}

void FidelityFXManager::shutdown() {
	_destroy_all_contexts();
	vulkan_bound = false;
	fsr3_supported = false;
	amd_fg_supported = false;
	active_amd_fg_mode = 0;
	vk_physical_device = nullptr;
	vk_device = nullptr;
	vk_get_device_proc_addr = nullptr;
	fn_ffxCreateContext = nullptr;
	fn_ffxDestroyContext = nullptr;
	fn_ffxConfigure = nullptr;
	fn_ffxQuery = nullptr;
	fn_ffxDispatch = nullptr;

#ifdef WINDOWS_ENABLED
	if (loader_module != nullptr) {
		FreeLibrary(static_cast<HMODULE>(loader_module));
		loader_module = nullptr;
	}
#endif
	dll_loaded = false;
}
