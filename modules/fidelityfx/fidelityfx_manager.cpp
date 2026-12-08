#include "fidelityfx_manager.h"

#include "core/config/engine.h"
#include "core/io/file_access.h"
#include "core/object/class_db.h"
#include "core/os/os.h"
#include "core/string/print_string.h"
#include "servers/rendering/rendering_device.h"

#ifdef WINDOWS_ENABLED
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <softpub.h>
#include <wintrust.h>
#endif

#include <vulkan/vulkan.h>

#include <ffx_api.h>
#include <ffx_api_types.h>
#include <ffx_upscale.h>
#include <vk/ffx_api_vk.h>

// Frames to wait before destroying a context the GPU may still be using.
static constexpr uint64_t DEFERRED_FREE_FRAMES = 4;

FidelityFXManager *FidelityFXManager::singleton = nullptr;

void FidelityFXManager::create_singleton() {
	if (singleton == nullptr) {
		singleton = memnew(FidelityFXManager);
	}
}

void FidelityFXManager::destroy_singleton() {
	if (singleton != nullptr) {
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
	ClassDB::bind_method(D_METHOD("get_sdk_version"), &FidelityFXManager::get_sdk_version);
}

String FidelityFXManager::get_sdk_version() const {
	return vformat("FSR %d.%d.%d", FFX_UPSCALER_VERSION_MAJOR, FFX_UPSCALER_VERSION_MINOR, FFX_UPSCALER_VERSION_PATCH);
}

#ifdef WINDOWS_ENABLED
// Authenticode check (signature valid and trusted by Windows). wintrust.dll is loaded from System32 only.
static bool _is_validly_signed(const wchar_t *p_path) {
	HMODULE wintrust = LoadLibraryExW(L"wintrust.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
	if (wintrust == nullptr) {
		return false;
	}
	typedef LONG(WINAPI * PfnWinVerifyTrust)(HWND, GUID *, LPVOID);
	PfnWinVerifyTrust verify = (PfnWinVerifyTrust)(void *)GetProcAddress(wintrust, "WinVerifyTrust");
	bool valid = false;
	if (verify != nullptr) {
		WINTRUST_FILE_INFO file_info = {};
		file_info.cbStruct = sizeof(WINTRUST_FILE_INFO);
		file_info.pcwszFilePath = p_path;
		GUID policy = WINTRUST_ACTION_GENERIC_VERIFY_V2;
		WINTRUST_DATA data = {};
		data.cbStruct = sizeof(WINTRUST_DATA);
		data.dwUIChoice = WTD_UI_NONE;
		data.fdwRevocationChecks = WTD_REVOKE_NONE;
		data.dwUnionChoice = WTD_CHOICE_FILE;
		data.dwStateAction = WTD_STATEACTION_VERIFY;
		data.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL;
		data.pFile = &file_info;
		valid = verify(nullptr, &policy, &data) == ERROR_SUCCESS;
		data.dwStateAction = WTD_STATEACTION_CLOSE;
		verify(nullptr, &policy, &data);
	}
	FreeLibrary(wintrust);
	return valid;
}
#endif

bool FidelityFXManager::_load_loader_dll() {
	if (loader_module != nullptr) {
		return true;
	}
#ifdef WINDOWS_ENABLED
	// Only the signed copy next to the executable is used (never the current directory or PATH).
	const String exe_dir = OS::get_singleton()->get_executable_path().get_base_dir();
	if (exe_dir.is_empty()) {
		return false;
	}
	const String dll_path = exe_dir.path_join("amd_fidelityfx_loader_vk.dll").replace_char('/', '\\');
	if (!FileAccess::exists(dll_path)) {
		print_verbose("FidelityFX: amd_fidelityfx_loader_vk.dll not found next to the executable; FSR 3.1/4 is off (FSR 2.2 is used instead).");
		return false;
	}
	const Char16String wpath = dll_path.utf16();
	if (!_is_validly_signed((const wchar_t *)wpath.get_data())) {
		WARN_PRINT("FidelityFX: amd_fidelityfx_loader_vk.dll is not validly signed; FSR 3.1/4 is off (FSR 2.2 is used instead).");
		return false;
	}
	HMODULE mod = LoadLibraryExW((LPCWSTR)wpath.get_data(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
	if (mod == nullptr) {
		print_verbose("FidelityFX: amd_fidelityfx_loader_vk.dll could not be loaded; FSR 3.1/4 is off.");
		return false;
	}
	loader_module = (void *)mod;

	fn_ffxCreateContext = (void *)GetProcAddress(mod, "ffxCreateContext");
	fn_ffxDestroyContext = (void *)GetProcAddress(mod, "ffxDestroyContext");
	fn_ffxQuery = (void *)GetProcAddress(mod, "ffxQuery");
	fn_ffxDispatch = (void *)GetProcAddress(mod, "ffxDispatch");
	if (!fn_ffxCreateContext || !fn_ffxDestroyContext || !fn_ffxQuery || !fn_ffxDispatch) {
		print_verbose("FidelityFX: amd_fidelityfx_loader_vk.dll is missing required exports; FSR 3.1/4 is off.");
		_unload_loader_dll();
		return false;
	}
	return true;
#else
	return false;
#endif
}

void FidelityFXManager::_unload_loader_dll() {
	fn_ffxCreateContext = nullptr;
	fn_ffxDestroyContext = nullptr;
	fn_ffxQuery = nullptr;
	fn_ffxDispatch = nullptr;
#ifdef WINDOWS_ENABLED
	if (loader_module != nullptr) {
		FreeLibrary(static_cast<HMODULE>(loader_module));
	}
#endif
	loader_module = nullptr;
}

bool FidelityFXManager::register_device(void *p_vk_physical_device, void *p_vk_device, void *p_vk_get_device_proc_addr) {
	// Only the first (main) rendering device; local devices created later are never used. Nothing is loaded
	// here: the SDK is loaded the first time something asks for FSR 3.1/4 (_ensure_bound), so a project that
	// never selects it runs exactly as on stock Godot.
	if (device_registered || bind_attempted.load()) {
		return device_registered && vk_device == p_vk_device;
	}
	if (!p_vk_physical_device || !p_vk_device || !p_vk_get_device_proc_addr || Engine::get_singleton()->is_project_manager_hint()) {
		return false;
	}
	vk_physical_device = p_vk_physical_device;
	vk_device = p_vk_device;
	vk_get_device_proc_addr = p_vk_get_device_proc_addr;
	device_registered = true;
	return true;
}

bool FidelityFXManager::_ensure_bound() {
	if (bind_attempted.load()) {
		return vulkan_bound.load();
	}
	MutexLock lock(bind_mutex);
	if (bind_attempted.load()) {
		return vulkan_bound.load();
	}
	bind_attempted.store(true);
	if (!device_registered || !_load_loader_dll()) {
		return false;
	}

	auto gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(vk_get_device_proc_addr);
	fn_vkDeviceWaitIdle = (void *)gdpa(static_cast<VkDevice>(vk_device), "vkDeviceWaitIdle");
	fn_vkCmdPipelineBarrier = (void *)gdpa(static_cast<VkDevice>(vk_device), "vkCmdPipelineBarrier");
	fn_vkCmdBlitImage = (void *)gdpa(static_cast<VkDevice>(vk_device), "vkCmdBlitImage");

	VkDeviceContext dev_ctx{};
	dev_ctx.vkDevice = static_cast<VkDevice>(vk_device);
	dev_ctx.vkPhysicalDevice = static_cast<VkPhysicalDevice>(vk_physical_device);
	dev_ctx.vkDeviceProcAddr = gdpa;

	ffxQueryDescGetVersions qv{};
	qv.header.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
	qv.createDescType = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
	qv.device = &dev_ctx;
	uint64_t count = 0;
	qv.outputCount = &count;
	const bool supported = reinterpret_cast<PfnFfxQuery>(fn_ffxQuery)(nullptr, &qv.header) == FFX_API_RETURN_OK && count > 0 &&
			fn_vkCmdPipelineBarrier != nullptr && fn_vkCmdBlitImage != nullptr;

	if (!supported) {
		print_verbose("FidelityFX: FSR 3.1/4 is not supported on this GPU; FSR 2.2 is used instead.");
		fn_vkDeviceWaitIdle = nullptr;
		fn_vkCmdPipelineBarrier = nullptr;
		fn_vkCmdBlitImage = nullptr;
		_unload_loader_dll();
		return false;
	}
	vulkan_bound.store(true);
	print_verbose(vformat("FidelityFX: Vulkan device bound (%s).", get_sdk_version()));
	return true;
}

bool FidelityFXManager::is_fsr3_supported() {
	return _ensure_bound();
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
	ci.mipLevels = 1;
	ci.arrayLayers = 1;
	ci.usage = p_src.vk_usage;
	FfxApiResourceDescription desc = ffxApiGetImageResourceDescriptionVK(static_cast<VkImage>(p_src.vk_image), ci, 0);
	return ffxApiGetResourceVK(p_src.vk_image, desc, p_state);
}

void FidelityFXManager::_destroy_context_now(void *p_ctx) {
	if (p_ctx != nullptr && fn_ffxDestroyContext != nullptr) {
		ffxContext ctx = p_ctx;
		reinterpret_cast<PfnFfxDestroyContext>(fn_ffxDestroyContext)(&ctx, nullptr);
	}
}

void FidelityFXManager::_destroy_context_later(void *p_ctx) {
	if (p_ctx == nullptr) {
		return;
	}
	PendingDestroy pd;
	pd.ffx_ctx = p_ctx;
	pd.frame = RD::get_singleton() ? RD::get_singleton()->get_frames_drawn() : 0;
	pending_destroys.push_back(pd);
}

bool FidelityFXManager::prepare_viewport(uint32_t p_viewport_id, const Vector2i &p_render_size, const Vector2i &p_output_size) {
	if (!is_fsr3_supported() || p_render_size.x <= 0 || p_render_size.y <= 0 || p_output_size.x <= 0 || p_output_size.y <= 0) {
		return false;
	}
	MutexLock lock(ctx_mutex);
	ViewportContext &vctx = contexts[p_viewport_id];
	if (vctx.ffx_ctx != nullptr && p_render_size.x <= vctx.max_render_size.x && p_render_size.y <= vctx.max_render_size.y && p_output_size == vctx.output_size) {
		return true;
	}
	if (vctx.ffx_ctx == nullptr && vctx.failed_output_size == p_output_size) {
		return false; // Creation already failed at this size: don't compile and allocate again every frame.
	}
	// Sizes changed: the old context may still be used by frames in flight.
	_destroy_context_later(vctx.ffx_ctx);
	vctx.ffx_ctx = nullptr;

	ffxCreateBackendVKDesc backend_desc{};
	backend_desc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK;
	backend_desc.deviceContext.vkDevice = static_cast<VkDevice>(vk_device);
	backend_desc.deviceContext.vkPhysicalDevice = static_cast<VkPhysicalDevice>(vk_physical_device);
	backend_desc.deviceContext.vkDeviceProcAddr = reinterpret_cast<PFN_vkGetDeviceProcAddr>(vk_get_device_proc_addr);

	ffxCreateContextDescUpscale upscale_desc{};
	upscale_desc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
	upscale_desc.header.pNext = &backend_desc.header;
	// Godot's colour is HDR and not pre-exposed: FSR measures exposure itself.
	upscale_desc.flags = FFX_UPSCALE_ENABLE_HIGH_DYNAMIC_RANGE | FFX_UPSCALE_ENABLE_DEPTH_INVERTED | FFX_UPSCALE_ENABLE_AUTO_EXPOSURE;
	// Room for the render size to grow up to native without a new context (dynamic resolution).
	upscale_desc.maxRenderSize.width = uint32_t(p_output_size.x);
	upscale_desc.maxRenderSize.height = uint32_t(p_output_size.y);
	upscale_desc.maxUpscaleSize.width = uint32_t(p_output_size.x);
	upscale_desc.maxUpscaleSize.height = uint32_t(p_output_size.y);

	ffxContext new_ctx = nullptr;
	const ffxReturnCode_t rc = reinterpret_cast<PfnFfxCreateContext>(fn_ffxCreateContext)(&new_ctx, &upscale_desc.header, nullptr);
	if (rc != FFX_API_RETURN_OK || new_ctx == nullptr) {
		WARN_PRINT_ONCE(vformat("FidelityFX: creating the FSR 3.1/4 context failed (code %d); this viewport uses a plain upscale.", int(rc)));
		vctx.failed_output_size = p_output_size;
		return false;
	}
	vctx.ffx_ctx = new_ctx;
	vctx.failed_output_size = Vector2i();
	vctx.max_render_size = p_output_size;
	vctx.output_size = p_output_size;
	return true;
}

void FidelityFXManager::_record_fallback_blit(const FSR3DispatchParams &p_params) const {
	// Bilinear stretch of the low-resolution image into the output so it is never left uninitialized.
	// color_in is in SHADER_READ_ONLY_OPTIMAL and color_out in GENERAL (as declared to the render graph).
	if (fn_vkCmdPipelineBarrier == nullptr || fn_vkCmdBlitImage == nullptr || p_params.vk_command_buffer == nullptr ||
			p_params.color_in.vk_image == nullptr || p_params.color_out.vk_image == nullptr) {
		return;
	}
	VkCommandBuffer cmd = static_cast<VkCommandBuffer>(p_params.vk_command_buffer);
	auto barrier_fn = reinterpret_cast<PFN_vkCmdPipelineBarrier>(fn_vkCmdPipelineBarrier);
	auto blit_fn = reinterpret_cast<PFN_vkCmdBlitImage>(fn_vkCmdBlitImage);

	VkImageMemoryBarrier barriers[2] = {};
	for (VkImageMemoryBarrier &b : barriers) {
		b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
		b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		b.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
	}
	barriers[0].image = static_cast<VkImage>(p_params.color_in.vk_image);
	barriers[0].oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	barriers[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	barriers[0].srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
	barriers[0].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	barriers[1].image = static_cast<VkImage>(p_params.color_out.vk_image);
	barriers[1].oldLayout = VK_IMAGE_LAYOUT_GENERAL;
	barriers[1].newLayout = VK_IMAGE_LAYOUT_GENERAL;
	barriers[1].srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	barriers[1].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	barrier_fn(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 2, barriers);

	VkImageBlit region = {};
	region.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
	region.srcOffsets[1] = { int32_t(p_params.render_size.x), int32_t(p_params.render_size.y), 1 };
	region.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
	region.dstOffsets[1] = { int32_t(p_params.output_size.x), int32_t(p_params.output_size.y), 1 };
	blit_fn(cmd, barriers[0].image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, barriers[1].image, VK_IMAGE_LAYOUT_GENERAL, 1, &region, VK_FILTER_LINEAR);

	barriers[0].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	barriers[0].newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	barriers[0].srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	barriers[0].dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
	barriers[1].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	barriers[1].dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	barrier_fn(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 2, barriers);
}

bool FidelityFXManager::evaluate_fsr3(const FSR3DispatchParams &p_params) {
	void *ctx_ptr = nullptr;
	// Already bound by prepare_viewport(): never load the SDK inside a command buffer callback.
	if (vulkan_bound.load() && p_params.vk_command_buffer && p_params.color_in.vk_image && p_params.color_out.vk_image &&
			p_params.depth.vk_image && p_params.motion_vectors.vk_image) {
		MutexLock lock(ctx_mutex);
		const ViewportContext *vctx = contexts.getptr(p_params.viewport_id);
		if (vctx != nullptr && p_params.render_size.x <= vctx->max_render_size.x && p_params.render_size.y <= vctx->max_render_size.y && p_params.output_size == vctx->output_size) {
			ctx_ptr = vctx->ffx_ctx;
		}
	}

	bool ok = ctx_ptr != nullptr;
	if (ok) {
		ffxDispatchDescUpscale dd{};
		dd.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
		dd.commandList = p_params.vk_command_buffer;
		dd.color = _make_ffx_vk_resource(p_params.color_in, FFX_API_RESOURCE_STATE_COMPUTE_READ);
		dd.depth = _make_ffx_vk_resource(p_params.depth, FFX_API_RESOURCE_STATE_COMPUTE_READ);
		dd.motionVectors = _make_ffx_vk_resource(p_params.motion_vectors, FFX_API_RESOURCE_STATE_COMPUTE_READ);
		dd.output = _make_ffx_vk_resource(p_params.color_out, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
		// Same jitter and motion vector conventions as Godot's FSR 2.2.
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
		dd.preExposure = 1.0f;
		dd.reset = p_params.reset;
		dd.cameraNear = p_params.z_near;
		dd.cameraFar = p_params.z_far;
		dd.cameraFovAngleVertical = p_params.fovy_rad;
		dd.viewSpaceToMetersFactor = 1.0f;

		ffxContext ctx = ctx_ptr;
		const ffxReturnCode_t rc = reinterpret_cast<PfnFfxDispatch>(fn_ffxDispatch)(&ctx, &dd.header);
		ok = rc == FFX_API_RETURN_OK;
		if (!ok) {
			WARN_PRINT_ONCE(vformat("FidelityFX: FSR 3.1/4 dispatch failed (code %d); showing a plain upscale for that frame.", int(rc)));
		}
	}
	if (!ok) {
		_record_fallback_blit(p_params);
	}
	return ok;
}

void FidelityFXManager::queue_free_viewport(uint32_t p_viewport_id) {
	MutexLock lock(ctx_mutex);
	ViewportContext *vctx = contexts.getptr(p_viewport_id);
	if (vctx == nullptr) {
		return;
	}
	_destroy_context_later(vctx->ffx_ctx);
	contexts.erase(p_viewport_id);
}

void FidelityFXManager::process_deferred_frees() {
	if (!vulkan_bound.load()) {
		return;
	}
	const uint64_t frame = RD::get_singleton() ? RD::get_singleton()->get_frames_drawn() : UINT64_MAX;
	LocalVector<void *> ready;
	{
		MutexLock lock(ctx_mutex);
		for (uint32_t i = 0; i < pending_destroys.size();) {
			if (frame == UINT64_MAX || frame >= pending_destroys[i].frame + DEFERRED_FREE_FRAMES) {
				ready.push_back(pending_destroys[i].ffx_ctx);
				pending_destroys.remove_at_unordered(i);
			} else {
				i++;
			}
		}
	}
	for (void *ctx : ready) {
		_destroy_context_now(ctx);
	}
}

void FidelityFXManager::shutdown() {
	MutexLock bind_lock(bind_mutex);
	// The device is going away: never load the SDK after this.
	bind_attempted.store(true);
	device_registered = false;
	if (vulkan_bound.load()) {
		if (vk_device != nullptr && fn_vkDeviceWaitIdle != nullptr) {
			reinterpret_cast<PFN_vkDeviceWaitIdle>(fn_vkDeviceWaitIdle)(static_cast<VkDevice>(vk_device));
		}
		LocalVector<void *> all;
		{
			MutexLock lock(ctx_mutex);
			for (const KeyValue<uint32_t, ViewportContext> &E : contexts) {
				all.push_back(E.value.ffx_ctx);
			}
			for (const PendingDestroy &pd : pending_destroys) {
				all.push_back(pd.ffx_ctx);
			}
			contexts.clear();
			pending_destroys.clear();
		}
		for (void *ctx : all) {
			_destroy_context_now(ctx);
		}
		print_verbose("FidelityFX: shut down.");
	}
	vulkan_bound.store(false);
	vk_physical_device = nullptr;
	vk_device = nullptr;
	vk_get_device_proc_addr = nullptr;
	fn_vkDeviceWaitIdle = nullptr;
	fn_vkCmdPipelineBarrier = nullptr;
	fn_vkCmdBlitImage = nullptr;
	_unload_loader_dll();
}
