#include "streamline_manager.h"

#include "core/config/engine.h"
#include "core/config/project_settings.h"
#include "core/object/class_db.h"
#include "core/os/os.h"
#include "core/string/print_string.h"
#include "servers/rendering/rendering_device.h"

#ifdef WINDOWS_ENABLED
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <dxgi.h>
#endif

#include <vulkan/vulkan.h>

#include <sl.h>
#include <sl_dlss.h>
#include <sl_dlss_g.h>
#include <sl_helpers_vk.h>
#include <sl_pcl.h>
#include <sl_reflex.h>

#ifdef WINDOWS_ENABLED
// Defines sl::security::verifyEmbeddedSignature (header-only, include in exactly one file).
#include <sl_security.h>

#include "platform/windows/vendor_dll_windows.h"
#endif

#include <cstring>

// Frames to wait before releasing a viewport's DLSS resources (covers every frame that can still be in flight).
static constexpr uint64_t DEFERRED_FREE_FRAMES = 4;

StreamlineManager *StreamlineManager::singleton = nullptr;

void StreamlineManager::create_singleton() {
	if (singleton == nullptr) {
		singleton = memnew(StreamlineManager);
	}
}

void StreamlineManager::destroy_singleton() {
	if (singleton != nullptr) {
		memdelete(singleton);
		singleton = nullptr;
	}
}

StreamlineManager::StreamlineManager() {}

StreamlineManager::~StreamlineManager() {
	shutdown();
}

void StreamlineManager::_bind_methods() {
	ClassDB::bind_method(D_METHOD("is_available"), &StreamlineManager::is_available);
	ClassDB::bind_method(D_METHOD("is_dlss_supported"), &StreamlineManager::is_dlss_supported);
	ClassDB::bind_method(D_METHOD("is_reflex_supported"), &StreamlineManager::is_reflex_supported);
	ClassDB::bind_method(D_METHOD("get_sdk_version"), &StreamlineManager::get_sdk_version);
	ClassDB::bind_method(D_METHOD("set_dlss_preset", "preset"), &StreamlineManager::set_dlss_preset);
	ClassDB::bind_method(D_METHOD("get_dlss_preset"), &StreamlineManager::get_dlss_preset);
	ClassDB::bind_method(D_METHOD("apply_reflex_mode", "mode"), &StreamlineManager::apply_reflex_mode);
	ClassDB::bind_method(D_METHOD("get_reflex_mode"), &StreamlineManager::get_reflex_mode);
	ClassDB::bind_method(D_METHOD("is_frame_generation_supported"), &StreamlineManager::is_frame_generation_supported);
	ClassDB::bind_method(D_METHOD("get_frame_generation_max"), &StreamlineManager::get_frame_generation_max);
	ClassDB::bind_method(D_METHOD("set_frame_generation", "multiplier"), &StreamlineManager::set_frame_generation);
	ClassDB::bind_method(D_METHOD("get_frame_generation"), &StreamlineManager::get_frame_generation);
	ClassDB::bind_method(D_METHOD("is_frame_generation_active"), &StreamlineManager::is_frame_generation_active);
	ClassDB::bind_method(D_METHOD("get_frame_generation_status"), &StreamlineManager::get_frame_generation_status);
}

String StreamlineManager::get_sdk_version() const {
	return vformat("%d.%d.%d", SL_VERSION_MAJOR, SL_VERSION_MINOR, SL_VERSION_PATCH);
}

static void _sl_log_callback(sl::LogType p_type, const char *p_msg) {
	if (p_msg == nullptr) {
		return;
	}
	String msg = String::utf8(p_msg).strip_edges();
	if (msg.is_empty()) {
		return;
	}
	// Streamline's own errors are reported as warnings in verbose mode only: every failure that matters
	// is handled by the caller (feature disabled, stock fallback used).
	print_verbose(vformat("[Streamline%s] %s", p_type == sl::LogType::eError ? " ERROR" : (p_type == sl::LogType::eWarn ? " WARN" : ""), msg));
}

static sl::float4x4 _projection_to_sl_row_major(const Projection &p_proj) {
	// Godot Projection stores columns[col][row] for column-vector multiplication (M * v).
	// Streamline expects row-vector multiplication (v * M_sl), so M_sl = M^T -> row[c] = columns[c].
	sl::float4x4 out;
	for (int c = 0; c < 4; c++) {
		out.row[c] = sl::float4(p_proj.columns[c][0], p_proj.columns[c][1], p_proj.columns[c][2], p_proj.columns[c][3]);
	}
	return out;
}

#ifdef WINDOWS_ENABLED
// Whether the machine has an NVIDIA GPU (DXGI, no Vulkan instance needed). Without one, Streamline can offer
// nothing, so it isn't loaded at all and the Vulkan device is created exactly as on stock Godot.
// When DXGI can't answer, returns true and leaves the decision to Streamline's own checks.
static bool _has_nvidia_adapter() {
	HMODULE dxgi = LoadLibraryExW(L"dxgi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
	if (dxgi == nullptr) {
		return true;
	}
	typedef HRESULT(WINAPI * PfnCreateDXGIFactory1)(REFIID, void **);
	PfnCreateDXGIFactory1 create_factory = (PfnCreateDXGIFactory1)(void *)GetProcAddress(dxgi, "CreateDXGIFactory1");
	bool known = false;
	bool found = false;
	IDXGIFactory1 *factory = nullptr;
	if (create_factory != nullptr && SUCCEEDED(create_factory(__uuidof(IDXGIFactory1), (void **)&factory)) && factory != nullptr) {
		known = true;
		IDXGIAdapter1 *adapter = nullptr;
		for (UINT i = 0; !found && factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; i++) {
			DXGI_ADAPTER_DESC1 desc = {};
			if (SUCCEEDED(adapter->GetDesc1(&desc)) && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && desc.VendorId == 0x10DE) {
				found = true;
			}
			adapter->Release();
		}
		factory->Release();
	}
	FreeLibrary(dxgi);
	return found || !known;
}
#endif

#ifdef WINDOWS_ENABLED
// NVIDIA's own check of its embedded signature. It reads the file by path; the caller holds it open without write
// sharing meanwhile, so the bytes checked are the bytes loaded.
static bool _is_signed_by_nvidia(const wchar_t *p_path, HANDLE) {
	return sl::security::verifyEmbeddedSignature(p_path);
}
#endif

bool StreamlineManager::_load_interposer_dll() {
	if (interposer_module != nullptr) {
		return true;
	}
#ifdef WINDOWS_ENABLED
	// Only ever the copy next to the executable (never the current directory or PATH), and only when it carries
	// NVIDIA's embedded signature (NVIDIA's own check; the file stays locked from the check until it is loaded).
	VendorDLL::Status status;
	HMODULE mod = VendorDLL::load_next_to_executable("sl.interposer.dll", _is_signed_by_nvidia, status);
	if (mod == nullptr) {
		if (status == VendorDLL::STATUS_NOT_FOUND) {
			print_verbose("Streamline: sl.interposer.dll not found next to the executable; DLSS and Reflex are off.");
		} else if (status == VendorDLL::STATUS_UNTRUSTED) {
			WARN_PRINT("Streamline: sl.interposer.dll is not signed by NVIDIA; DLSS and Reflex are off.");
		} else {
			print_verbose("Streamline: sl.interposer.dll could not be loaded; DLSS and Reflex are off.");
		}
		return false;
	}

	fn_slInit = (void *)GetProcAddress(mod, "slInit");
	fn_slShutdown = (void *)GetProcAddress(mod, "slShutdown");
	fn_slSetVulkanInfo = (void *)GetProcAddress(mod, "slSetVulkanInfo");
	fn_slIsFeatureSupported = (void *)GetProcAddress(mod, "slIsFeatureSupported");
	fn_slGetFeatureRequirements = (void *)GetProcAddress(mod, "slGetFeatureRequirements");
	fn_slGetFeatureFunction = (void *)GetProcAddress(mod, "slGetFeatureFunction");
	fn_slSetConstants = (void *)GetProcAddress(mod, "slSetConstants");
	fn_slSetTagForFrame = (void *)GetProcAddress(mod, "slSetTagForFrame");
	fn_slGetNewFrameToken = (void *)GetProcAddress(mod, "slGetNewFrameToken");
	fn_slEvaluateFeature = (void *)GetProcAddress(mod, "slEvaluateFeature");
	fn_slFreeResources = (void *)GetProcAddress(mod, "slFreeResources");
	fn_slSetFeatureLoaded = (void *)GetProcAddress(mod, "slSetFeatureLoaded"); // Optional.
	fn_proxy_vkGetInstanceProcAddr = (void *)GetProcAddress(mod, "vkGetInstanceProcAddr");
	fn_proxy_vkGetDeviceProcAddr = (void *)GetProcAddress(mod, "vkGetDeviceProcAddr");

	if (!fn_slInit || !fn_slShutdown || !fn_slSetVulkanInfo || !fn_slIsFeatureSupported ||
			!fn_slGetFeatureRequirements || !fn_slGetFeatureFunction || !fn_slSetConstants ||
			!fn_slSetTagForFrame || !fn_slGetNewFrameToken || !fn_slEvaluateFeature || !fn_slFreeResources ||
			!fn_proxy_vkGetInstanceProcAddr || !fn_proxy_vkGetDeviceProcAddr) {
		print_verbose("Streamline: sl.interposer.dll is missing required exports; DLSS and Reflex are off.");
		interposer_module = (void *)mod;
		_unload_interposer_dll();
		return false;
	}

	interposer_module = (void *)mod;
	print_verbose(vformat("Streamline: Loaded sl.interposer.dll (SDK %s).", get_sdk_version()));
	return true;
#else
	return false;
#endif
}

void StreamlineManager::_unload_interposer_dll() {
	fn_slInit = nullptr;
	fn_slShutdown = nullptr;
	fn_slSetVulkanInfo = nullptr;
	fn_slIsFeatureSupported = nullptr;
	fn_slGetFeatureRequirements = nullptr;
	fn_slGetFeatureFunction = nullptr;
	fn_slSetConstants = nullptr;
	fn_slSetTagForFrame = nullptr;
	fn_slGetNewFrameToken = nullptr;
	fn_slEvaluateFeature = nullptr;
	fn_slFreeResources = nullptr;
	fn_slSetFeatureLoaded = nullptr;
	fn_proxy_vkGetInstanceProcAddr = nullptr;
	fn_proxy_vkGetDeviceProcAddr = nullptr;
	fn_slDLSSSetOptions = nullptr;
	fn_slReflexSetOptions = nullptr;
	fn_slReflexSleep = nullptr;
	fn_slPCLSetMarker = nullptr;
	fn_slDLSSGSetOptions = nullptr;
	fn_slDLSSGGetState = nullptr;
#ifdef WINDOWS_ENABLED
	if (interposer_module != nullptr) {
		FreeLibrary(static_cast<HMODULE>(interposer_module));
	}
#endif
	interposer_module = nullptr;
}

void StreamlineManager::_collect_feature_requirements(uint32_t p_feature_id) {
	auto p_get_req = reinterpret_cast<PFun_slGetFeatureRequirements *>(fn_slGetFeatureRequirements);
	sl::FeatureRequirements req{};
	if (p_get_req(static_cast<sl::Feature>(p_feature_id), req) != sl::Result::eOk) {
		return;
	}
	if (!(req.flags & sl::FeatureRequirementFlags::eVulkanSupported)) {
		return;
	}

	FeatureRequirementInfo info;
	info.extra_queues = req.vkNumComputeQueuesRequired + req.vkNumGraphicsQueuesRequired;
	// Optical flow queues are left out: without one, DLSS-G runs optical flow in interop mode (and DLSS 4 frame
	// generation on RTX 40/50 doesn't use the optical flow unit).
	extra_graphics_queues += req.vkNumGraphicsQueuesRequired;
	extra_compute_queues += req.vkNumComputeQueuesRequired;

	for (uint32_t i = 0; i < req.vkNumInstanceExtensions; i++) {
		if (req.vkInstanceExtensions && req.vkInstanceExtensions[i]) {
			const String ext = String::utf8(req.vkInstanceExtensions[i]);
			if (!required_vk_instance_extensions.has(ext)) {
				required_vk_instance_extensions.push_back(ext);
			}
		}
	}
	for (uint32_t i = 0; i < req.vkNumDeviceExtensions; i++) {
		if (req.vkDeviceExtensions && req.vkDeviceExtensions[i]) {
			const String ext = String::utf8(req.vkDeviceExtensions[i]);
			if (!required_vk_device_extensions.has(ext)) {
				required_vk_device_extensions.push_back(ext);
			}
		}
	}
	for (uint32_t i = 0; i < req.vkNumFeatures12; i++) {
		if (req.vkFeatures12 && req.vkFeatures12[i]) {
			info.vk_features.push_back(String::utf8(req.vkFeatures12[i]));
		}
	}
	for (uint32_t i = 0; i < req.vkNumFeatures13; i++) {
		if (req.vkFeatures13 && req.vkFeatures13[i]) {
			info.vk_features.push_back(String::utf8(req.vkFeatures13[i]));
		}
	}
	for (const String &f : info.vk_features) {
		required_vk_features.insert(f);
	}
	print_verbose(vformat("Streamline: feature %d needs Vulkan features [%s], %d graphics + %d compute + %d optical flow queue(s).", p_feature_id, String(", ").join(info.vk_features),
			req.vkNumGraphicsQueuesRequired, req.vkNumComputeQueuesRequired, req.vkNumOpticalFlowQueuesRequired));
	feature_requirements[p_feature_id] = info;
}

bool StreamlineManager::_feature_requirements_met(uint32_t p_feature_id, const HashSet<String> &p_enabled_vk_features, bool p_extra_queues_created) const {
	const FeatureRequirementInfo *info = feature_requirements.getptr(p_feature_id);
	if (info == nullptr) {
		return false; // Not loaded or not Vulkan capable.
	}
	if (info->extra_queues > 0 && !p_extra_queues_created) {
		print_verbose(vformat("Streamline: feature %d needs extra Vulkan queues, which the device could not make; it stays off.", p_feature_id));
		return false;
	}
	for (const String &f : info->vk_features) {
		if (!p_enabled_vk_features.has(f)) {
			print_verbose(vformat("Streamline: feature %d needs Vulkan feature '%s', which is not enabled; it stays off.", p_feature_id, f));
			return false;
		}
	}
	return true;
}

bool StreamlineManager::pre_vulkan_init() {
	if (sl_initialized) {
		return true;
	}
	// The project manager never renders 3D: keep it free of Streamline.
	if (Engine::get_singleton()->is_project_manager_hint()) {
		return false;
	}
	// Opt-in per project (rendering/scaling_3d/nvidia_streamline, off by default): a project that doesn't ask for it
	// gets no Streamline and no swapchain hooks, exactly as on stock Godot; DLSS/DLAA there fall back to FSR 2.2.
	// Read straight from project.godot: this runs before RenderingServer registers the setting.
	{
		ProjectSettings *ps = ProjectSettings::get_singleton();
		if (ps == nullptr || !ps->has_setting("rendering/scaling_3d/nvidia_streamline") || !bool(ps->get_setting("rendering/scaling_3d/nvidia_streamline"))) {
			print_verbose("Streamline: off for this project (rendering/scaling_3d/nvidia_streamline is not on).");
			return false;
		}
	}
#ifdef WINDOWS_ENABLED
	if (!_has_nvidia_adapter()) {
		print_verbose("Streamline: no NVIDIA GPU in this machine; not loaded (DLSS/DLAA fall back to FSR 2.2).");
		return false;
	}
#endif
	if (!_load_interposer_dll()) {
		return false;
	}

	sl::Preferences pref{};
	pref.showConsole = false;
	pref.logLevel = OS::get_singleton()->is_stdout_verbose() ? sl::LogLevel::eDefault : sl::LogLevel::eOff;
	pref.logMessageCallback = _sl_log_callback;
	// Manual hooking: Streamline only sees the Vulkan calls the driver routes through its proxies.
	// No OTA: the DLSS model ships with the game, so the image doesn't change under the player.
	pref.flags = sl::PreferenceFlags::eDisableCLStateTracking |
			sl::PreferenceFlags::eUseFrameBasedResourceTagging |
			sl::PreferenceFlags::eUseManualHooking;
	pref.applicationId = 231313132;
	pref.engine = sl::EngineType::eCustom;
	pref.engineVersion = "4.8";
	pref.projectId = "a0f57b54-1daf-4934-90ae-c4035c19df04";
	pref.renderAPI = sl::RenderAPI::eVulkan;

	const String exe_dir = OS::get_singleton()->get_executable_path().get_base_dir().replace_char('/', '\\');
	const Char16String exe_dir_w = exe_dir.utf16();
	const wchar_t *plugin_paths[1] = { (const wchar_t *)exe_dir_w.get_data() };
	pref.pathsToPlugins = plugin_paths;
	pref.numPathsToPlugins = 1;

	// Frame generation only in a running game whose project asks for it (rendering/scaling_3d/nvidia_frame_generation,
	// off by default): never in the editor, whose popups and extra windows each get a swapchain.
	{
		ProjectSettings *ps = ProjectSettings::get_singleton();
		dlss_g_requested = !Engine::get_singleton()->is_editor_hint() && ps != nullptr &&
				ps->has_setting("rendering/scaling_3d/nvidia_frame_generation") && bool(ps->get_setting("rendering/scaling_3d/nvidia_frame_generation"));
	}
	static const sl::Feature features_base[] = {
		sl::kFeatureDLSS,
		sl::kFeatureReflex,
		sl::kFeaturePCL,
	};
	static const sl::Feature features_with_fg[] = {
		sl::kFeatureDLSS,
		sl::kFeatureReflex,
		sl::kFeaturePCL,
		sl::kFeatureDLSS_G,
	};
	if (dlss_g_requested) {
		pref.featuresToLoad = features_with_fg;
		pref.numFeaturesToLoad = sizeof(features_with_fg) / sizeof(features_with_fg[0]);
	} else {
		pref.featuresToLoad = features_base;
		pref.numFeaturesToLoad = sizeof(features_base) / sizeof(features_base[0]);
	}

	auto p_slInit = reinterpret_cast<PFun_slInit *>(fn_slInit);
	const sl::Result res = p_slInit(pref, sl::kSDKVersion);
	if (res != sl::Result::eOk) {
		print_verbose(vformat("Streamline: slInit failed (code %d); DLSS and Reflex are off.", int(res)));
		_unload_interposer_dll();
		return false;
	}
	sl_initialized = true;

	for (uint32_t i = 0; i < pref.numFeaturesToLoad; i++) {
		_collect_feature_requirements(pref.featuresToLoad[i]);
	}

	// Godot's Reflex settings live in the project; DLSS preset too. The game can change both at runtime.
	// This runs before RenderingServer registers the two settings: read them only when project.godot sets them
	// (both default to 0).
	ProjectSettings *ps = ProjectSettings::get_singleton();
	if (ps != nullptr) {
		if (ps->has_setting("rendering/anti_aliasing/reflex_mode")) {
			// Sent by the render thread at its first frame (begin_render_frame).
			user_reflex_mode.store(CLAMP(int(ps->get_setting("rendering/anti_aliasing/reflex_mode")), 0, 2));
		}
		if (ps->has_setting("rendering/scaling_3d/dlss_preset")) {
			dlss_preset.store(CLAMP(int(ps->get_setting("rendering/scaling_3d/dlss_preset")), 0, 2));
		}
	}

	print_verbose(vformat("Streamline: slInit succeeded (SDK %s, %d instance extensions, %d device extensions).",
			get_sdk_version(), required_vk_instance_extensions.size(), required_vk_device_extensions.size()));
	return true;
}

void *StreamlineManager::get_device_proc_proxy(void *p_vk_device, const char *p_name) const {
	if (!is_available() || fn_proxy_vkGetDeviceProcAddr == nullptr) {
		return nullptr;
	}
	return (void *)reinterpret_cast<PFN_vkGetDeviceProcAddr>(fn_proxy_vkGetDeviceProcAddr)(static_cast<VkDevice>(p_vk_device), p_name);
}

void *StreamlineManager::get_instance_proc_proxy(void *p_vk_instance, const char *p_name) const {
	if (!is_available() || fn_proxy_vkGetInstanceProcAddr == nullptr) {
		return nullptr;
	}
	return (void *)reinterpret_cast<PFN_vkGetInstanceProcAddr>(fn_proxy_vkGetInstanceProcAddr)(static_cast<VkInstance>(p_vk_instance), p_name);
}

bool StreamlineManager::post_vulkan_device_init(void *p_vk_instance, void *p_vk_physical_device, void *p_vk_device, uint32_t p_graphics_queue_family, uint32_t p_graphics_queue_index, uint32_t p_compute_queue_family, uint32_t p_compute_queue_index, bool p_extra_queues_created, const HashSet<String> &p_enabled_vk_features, void *p_vk_get_device_proc_addr) {
	if (!sl_initialized) {
		return false;
	}
	if (vulkan_bound) {
		return true;
	}
	ERR_FAIL_COND_V(!p_vk_instance || !p_vk_physical_device || !p_vk_device || !p_vk_get_device_proc_addr, false);

	auto p_is_supported = reinterpret_cast<PFun_slIsFeatureSupported *>(fn_slIsFeatureSupported);
	sl::AdapterInfo adapter_info{};
	adapter_info.vkPhysicalDevice = p_vk_physical_device;

	dlss_supported = p_is_supported(sl::kFeatureDLSS, adapter_info) == sl::Result::eOk && _feature_requirements_met(sl::kFeatureDLSS, p_enabled_vk_features, p_extra_queues_created);
	reflex_supported = p_is_supported(sl::kFeatureReflex, adapter_info) == sl::Result::eOk && _feature_requirements_met(sl::kFeatureReflex, p_enabled_vk_features, p_extra_queues_created);
	pcl_supported = p_is_supported(sl::kFeaturePCL, adapter_info) == sl::Result::eOk && _feature_requirements_met(sl::kFeaturePCL, p_enabled_vk_features, p_extra_queues_created);
	if (!pcl_supported) {
		reflex_supported = false; // Reflex needs the PCL markers.
	}
	// Frame generation needs DLSS's per-frame constants and Reflex's markers.
	dlss_g_supported = dlss_g_requested && dlss_supported && reflex_supported &&
			p_is_supported(sl::kFeatureDLSS_G, adapter_info) == sl::Result::eOk && _feature_requirements_met(sl::kFeatureDLSS_G, p_enabled_vk_features, p_extra_queues_created);

	if (!dlss_supported && !reflex_supported) {
		print_verbose("Streamline: no DLSS or Reflex on this GPU; stock upscalers only.");
		shutdown();
		return false;
	}

	// Streamline's own queues (frame generation's) start just past Godot's in each family.
	auto p_set_vk = reinterpret_cast<PFun_slSetVulkanInfo *>(fn_slSetVulkanInfo);
	sl::VulkanInfo vk_info{};
	vk_info.device = static_cast<VkDevice>(p_vk_device);
	vk_info.instance = static_cast<VkInstance>(p_vk_instance);
	vk_info.physicalDevice = static_cast<VkPhysicalDevice>(p_vk_physical_device);
	vk_info.graphicsQueueFamily = p_graphics_queue_family;
	vk_info.graphicsQueueIndex = p_graphics_queue_index;
	vk_info.computeQueueFamily = p_compute_queue_family;
	vk_info.computeQueueIndex = p_compute_queue_index;
	if (p_set_vk(vk_info) != sl::Result::eOk) {
		print_verbose("Streamline: slSetVulkanInfo failed; DLSS and Reflex are off.");
		shutdown();
		return false;
	}

	auto p_get_fn = reinterpret_cast<PFun_slGetFeatureFunction *>(fn_slGetFeatureFunction);
	if (dlss_supported) {
		p_get_fn(sl::kFeatureDLSS, "slDLSSSetOptions", fn_slDLSSSetOptions);
		dlss_supported = fn_slDLSSSetOptions != nullptr;
	}
	if (reflex_supported) {
		p_get_fn(sl::kFeatureReflex, "slReflexSetOptions", fn_slReflexSetOptions);
		p_get_fn(sl::kFeatureReflex, "slReflexSleep", fn_slReflexSleep);
		p_get_fn(sl::kFeaturePCL, "slPCLSetMarker", fn_slPCLSetMarker);
		reflex_supported = fn_slReflexSetOptions != nullptr && fn_slReflexSleep != nullptr && fn_slPCLSetMarker != nullptr;
	}
	if (dlss_g_supported && reflex_supported) {
		p_get_fn(sl::kFeatureDLSS_G, "slDLSSGSetOptions", fn_slDLSSGSetOptions);
		p_get_fn(sl::kFeatureDLSS_G, "slDLSSGGetState", fn_slDLSSGGetState);
		dlss_g_supported = fn_slDLSSGSetOptions != nullptr && fn_slDLSSGGetState != nullptr;
		if (dlss_g_supported) {
			sl::DLSSGState state{};
			if (reinterpret_cast<PFun_slDLSSGGetState *>(fn_slDLSSGGetState)(sl::ViewportHandle(0), state, nullptr) == sl::Result::eOk) {
				dlss_g_max_frames = MAX(1u, state.numFramesToGenerateMax);
			} else {
				dlss_g_max_frames = 1;
			}
		}
	} else {
		dlss_g_supported = false;
	}
	if (dlss_g_supported && fn_slSetFeatureLoaded == nullptr) {
		dlss_g_supported = false; // It can't be unloaded while off, and loaded it costs frame time even when off.
	}
	if (dlss_g_requested && fn_slSetFeatureLoaded != nullptr) {
		// Unloaded until the game turns frame generation on (no swapchain exists yet): its swapchain hooks stay out and
		// the game runs exactly as without it. Unusable here (older GPU, missing queue or feature): it stays unloaded.
		reinterpret_cast<PFun_slSetFeatureLoaded *>(fn_slSetFeatureLoaded)(sl::kFeatureDLSS_G, false);
	}
	fg_loaded = false;

	auto gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(p_vk_get_device_proc_addr);
	vk_device = p_vk_device;
	fn_vkDeviceWaitIdle = (void *)gdpa(static_cast<VkDevice>(p_vk_device), "vkDeviceWaitIdle");
	fn_vkCmdPipelineBarrier = (void *)gdpa(static_cast<VkDevice>(p_vk_device), "vkCmdPipelineBarrier");
	fn_vkCmdBlitImage = (void *)gdpa(static_cast<VkDevice>(p_vk_device), "vkCmdBlitImage");
	if (!fn_vkCmdPipelineBarrier || !fn_vkCmdBlitImage) {
		dlss_supported = false;
	}

	vulkan_bound = true;
	// Reflex options are sent by the render thread at its first frame (begin_render_frame), like every later change.
	fg_idle_frames = FG_IDLE_FRAMES + 1;

	print_verbose(vformat("Streamline: Vulkan device bound. DLSS/DLAA: %s, Reflex: %s, frame generation: %s.", dlss_supported ? "YES" : "NO", reflex_supported ? "YES" : "NO",
			dlss_g_supported ? vformat("YES (up to %dx)", int(dlss_g_max_frames) + 1) : (dlss_g_requested ? String("NO") : String("not loaded"))));
	return true;
}

void StreamlineManager::set_dlss_preset(int p_preset) {
	dlss_preset.store(CLAMP(p_preset, 0, 2));
}

void StreamlineManager::_send_reflex_options(int p_mode) {
	if (!is_reflex_supported()) {
		return;
	}
	sl::ReflexOptions opts{};
	opts.mode = p_mode == 2 ? sl::ReflexMode::eLowLatencyWithBoost : (p_mode == 1 ? sl::ReflexMode::eLowLatency : sl::ReflexMode::eOff);
	opts.frameLimitUs = 0;
	opts.useMarkersToOptimize = false;
	const sl::Result res = reinterpret_cast<PFun_slReflexSetOptions *>(fn_slReflexSetOptions)(opts);
	if (res != sl::Result::eOk) {
		print_verbose(vformat("Streamline: slReflexSetOptions(mode=%d) failed (code %d).", p_mode, int(res)));
	}
}

void StreamlineManager::_update_reflex() {
	// Render thread only, so Reflex is configured from one thread. DLSS-G needs Reflex on while it is loaded (NVIDIA's
	// requirement); the game's own choice comes back once it is unloaded.
	if (!is_reflex_supported()) {
		return;
	}
	const int user_mode = user_reflex_mode.load();
	const int mode = fg_loaded && dlss_g_supported ? MAX(user_mode, 1) : user_mode;
	if (mode == reflex_mode_sent) {
		return;
	}
	_send_reflex_options(mode);
	reflex_mode_sent = mode;
	// The main thread's next begin_frame() takes it up (sleep and simulation markers), and hands it back with that
	// frame's token for the render markers.
	active_reflex_mode.store(mode);
}

void StreamlineManager::apply_reflex_mode(int p_mode) {
	user_reflex_mode.store(CLAMP(p_mode, 0, 2));
}

int StreamlineManager::set_frame_generation(int p_multiplier) {
	int mode = 0;
	if (p_multiplier >= 2 && is_frame_generation_supported()) {
		mode = MIN(p_multiplier, int(dlss_g_max_frames) + 1);
	}
	fg_requested.store(mode);
	return mode;
}

void StreamlineManager::_apply_frame_generation(uint32_t p_viewport_id, int p_mode) {
	// Render thread. Off frees DLSS-G's resources (no eRetainResourcesWhenOff); DLSS-G itself is unloaded separately, at
	// the next re-creation of the main swapchain, once no DLSS view has wanted it for a few frames.
	if (fn_slDLSSGSetOptions == nullptr || p_viewport_id == UINT32_MAX) {
		return;
	}
	sl::DLSSGOptions opts{};
	opts.mode = p_mode > 0 ? sl::DLSSGMode::eOn : sl::DLSSGMode::eOff;
	opts.numFramesToGenerate = p_mode > 0 ? uint32_t(p_mode - 1) : 1u;
	const sl::Result res = reinterpret_cast<PFun_slDLSSGSetOptions *>(fn_slDLSSGSetOptions)(sl::ViewportHandle(p_viewport_id), opts);
	if (res != sl::Result::eOk) {
		WARN_PRINT_ONCE(vformat("Streamline: slDLSSGSetOptions(%dx) failed (code %d).", p_mode, int(res)));
	} else {
		print_verbose(vformat("Streamline: frame generation %s on viewport %d.", p_mode > 0 ? vformat("%dx", p_mode) : String("off"), p_viewport_id));
	}
	if (p_mode == 0) {
		fg_last_status.store(-1);
	} else {
		fg_state_poll = 0;
	}
}

void StreamlineManager::_stop_frame_generation() {
	if (fg_applied > 0) {
		_apply_frame_generation(fg_viewport_id, 0);
		fg_applied = 0;
	}
}

void StreamlineManager::_disable_frame_generation() {
	// Render thread: DLSS-G could not be loaded or unloaded. Frame generation stays off for the rest of the run, so the
	// driver is never asked again to re-create the swapchain for it (that would stall and re-make it every frame).
	_stop_frame_generation();
	dlss_g_supported = false;
	fg_requested.store(0);
	fg_swap_action = FG_SWAP_NONE;
}

bool StreamlineManager::take_swapchain_rebuild() {
	if (fg_swap_action != FG_SWAP_NONE && !fg_rebuild_signaled) {
		fg_rebuild_signaled = true;
		return true;
	}
	return false;
}

void StreamlineManager::swapchain_before_create() {
	if (fg_swap_action != FG_SWAP_NONE && fn_slSetFeatureLoaded != nullptr) {
		const bool load = fg_swap_action == FG_SWAP_LOAD;
		const sl::Result res = reinterpret_cast<PFun_slSetFeatureLoaded *>(fn_slSetFeatureLoaded)(sl::kFeatureDLSS_G, load);
		if (res == sl::Result::eOk) {
			fg_loaded = load;
			if (load) {
				fg_loaded_once = true;
				auto p_get_fn = reinterpret_cast<PFun_slGetFeatureFunction *>(fn_slGetFeatureFunction);
				p_get_fn(sl::kFeatureDLSS_G, "slDLSSGSetOptions", fn_slDLSSGSetOptions);
				p_get_fn(sl::kFeatureDLSS_G, "slDLSSGGetState", fn_slDLSSGGetState);
			}
			print_verbose(vformat("Streamline: frame generation %s.", load ? "loaded" : "unloaded"));
		} else {
			WARN_PRINT_ONCE(vformat("Streamline: could not %s frame generation (code %d); it stays off.", load ? "load" : "unload", int(res)));
			_disable_frame_generation();
		}
	}
	fg_swap_action = FG_SWAP_NONE;
	fg_rebuild_signaled = false;
}

void StreamlineManager::swapchain_recreating() {
	// NVIDIA: frame generation must be off while the swapchain changes; the next DLSS frame turns it back on.
	_stop_frame_generation();
}

void StreamlineManager::_set_marker(int p_marker, void *p_token) {
	if (p_token == nullptr || fn_slPCLSetMarker == nullptr) {
		return;
	}
	sl::PCLMarker marker;
	switch (p_marker) {
		case MARKER_SIMULATION_START:
			marker = sl::PCLMarker::eSimulationStart;
			break;
		case MARKER_SIMULATION_END:
			marker = sl::PCLMarker::eSimulationEnd;
			break;
		case MARKER_RENDERSUBMIT_START:
			marker = sl::PCLMarker::eRenderSubmitStart;
			break;
		case MARKER_RENDERSUBMIT_END:
			marker = sl::PCLMarker::eRenderSubmitEnd;
			break;
		case MARKER_PRESENT_START:
			marker = sl::PCLMarker::ePresentStart;
			break;
		case MARKER_PRESENT_END:
			marker = sl::PCLMarker::ePresentEnd;
			break;
		default:
			return;
	}
	reinterpret_cast<PFun_slPCLSetMarker *>(fn_slPCLSetMarker)(marker, *static_cast<sl::FrameToken *>(p_token));
}

void StreamlineManager::begin_frame() {
	reflex_frame_started = false;
	main_frame_slot = nullptr;
	main_sl_token = nullptr;
	if (!is_available()) {
		return;
	}
	uint32_t index = ++main_frame_index & 0x7FFFFFFFu;
	sl::FrameToken *token = nullptr;
	if (reinterpret_cast<PFun_slGetNewFrameToken *>(fn_slGetNewFrameToken)(token, &index) != sl::Result::eOk || token == nullptr) {
		return;
	}
	// One Reflex decision for the whole frame, read once: the render thread gets it with the token, so a change
	// half-way through never sends simulation markers without render markers or the other way round.
	const int reflex_mode = active_reflex_mode.load();
	FrameSlot &slot = frame_slots[index % FRAME_SLOTS];
	slot.token.store(token);
	slot.reflex_mode.store(reflex_mode);
	main_frame_slot = &slot;
	main_sl_token = token;
	if (reflex_mode > 0) {
		reinterpret_cast<PFun_slReflexSleep *>(fn_slReflexSleep)(*token);
		_set_marker(MARKER_SIMULATION_START, token);
		reflex_frame_started = true;
	}
}

void StreamlineManager::end_simulation() {
	if (reflex_frame_started) {
		_set_marker(MARKER_SIMULATION_END, main_sl_token);
	}
}

void StreamlineManager::begin_render_frame(void *p_frame_token) {
	// Reflex options follow the game's setting and whether DLSS-G is loaded; they take effect from the main thread's
	// next frame on (that frame's begin_frame() reads what is sent here).
	_update_reflex();

	fg_evaluated_this_frame = false;
	fg_target_id = fg_best_id;
	fg_best_id = UINT32_MAX;
	fg_best_priority = 0;
	if (dlss_g_supported) {
		// Frame generation is wanted while the game asks for it and a DLSS view that may carry it draws; DLSS-G is
		// loaded only then. With no such frame for a few frames (another upscaler, a screen without 3D) it stops and
		// is unloaded, and it comes back with DLSS.
		if (fg_idle_frames <= FG_IDLE_FRAMES) {
			fg_idle_frames++;
		}
		const bool want_loaded = fg_requested.load() > 0 && fg_idle_frames <= FG_IDLE_FRAMES;
		if (!want_loaded) {
			_stop_frame_generation();
		}
		fg_swap_action = want_loaded == fg_loaded ? FG_SWAP_NONE : (want_loaded ? FG_SWAP_LOAD : FG_SWAP_UNLOAD);
		if (fg_applied > 0 && fn_slDLSSGGetState != nullptr && (fg_state_poll++ % 30) == 0) {
			sl::DLSSGState state{};
			if (reinterpret_cast<PFun_slDLSSGGetState *>(fn_slDLSSGGetState)(sl::ViewportHandle(fg_viewport_id), state, nullptr) == sl::Result::eOk) {
				fg_last_status.store(int(state.status));
			}
		}
	}

	// The main thread's token and Reflex decision for this frame. Without them (a draw outside Main::iteration()),
	// a token of our own is made on demand by get_render_frame_token().
	render_frame_token = nullptr;
	render_reflex_mode = reflex_mode_sent;
	if (p_frame_token != nullptr) {
		const FrameSlot *slot = static_cast<const FrameSlot *>(p_frame_token);
		void *token = slot->token.load();
		// A second draw with the same main-thread frame (RenderingServer.force_draw() between two
		// iterations) needs a token of its own: Streamline allows one set of constants per frame.
		const uint32_t index = token != nullptr ? uint32_t(*static_cast<sl::FrameToken *>(token)) : UINT32_MAX;
		if (token != nullptr && index != last_adopted_frame_index) {
			render_frame_token = token;
			render_reflex_mode = slot->reflex_mode.load();
		}
		last_adopted_frame_index = index;
	}

	if (pending_frees.is_empty()) {
		return;
	}
	const uint64_t frame = RD::get_singleton() ? RD::get_singleton()->get_frames_drawn() : UINT64_MAX;
	for (uint32_t i = 0; i < pending_frees.size();) {
		if (frame == UINT64_MAX || frame >= pending_frees[i].frame + DEFERRED_FREE_FRAMES) {
			_free_viewport_now(pending_frees[i].viewport_id);
			pending_frees.remove_at_unordered(i);
		} else {
			i++;
		}
	}
}

void *StreamlineManager::get_render_frame_token() {
	if (render_frame_token != nullptr || !is_available()) {
		return render_frame_token;
	}
	// No token from the main thread this frame (e.g. a frame drawn outside Main::iteration):
	// get one of our own, once per RenderingDevice frame.
	const uint64_t frame = RD::get_singleton() ? RD::get_singleton()->get_frames_drawn() : 0;
	if (frame != render_fallback_frame) {
		render_fallback_frame = frame;
		uint32_t index = (++render_fallback_frame_index) | 0x80000000u;
		sl::FrameToken *token = nullptr;
		if (reinterpret_cast<PFun_slGetNewFrameToken *>(fn_slGetNewFrameToken)(token, &index) == sl::Result::eOk) {
			render_frame_token = token;
		}
	}
	return render_frame_token;
}

void StreamlineManager::render_marker(int p_marker) {
	// This frame's Reflex decision, taken once in begin_render_frame(): all of a frame's markers or none. It is only
	// ever above 0 while Reflex is supported (the render thread sent it), so no other check is needed.
	if (render_reflex_mode > 0) {
		_set_marker(p_marker, render_frame_token);
	}
}

static sl::DLSSMode _select_dlss_mode(bool p_is_dlaa, const Vector2i &p_render_size, const Vector2i &p_output_size) {
	if (p_is_dlaa || p_output_size.x <= 0 || p_render_size.x >= p_output_size.x) {
		return sl::DLSSMode::eDLAA;
	}
	const float ratio = float(p_render_size.x) / float(p_output_size.x);
	if (ratio >= 0.62f) {
		return sl::DLSSMode::eMaxQuality;
	} else if (ratio >= 0.54f) {
		return sl::DLSSMode::eBalanced;
	} else if (ratio >= 0.42f) {
		return sl::DLSSMode::eMaxPerformance;
	}
	return sl::DLSSMode::eUltraPerformance;
}

static sl::Resource _make_sl_vk_resource(const StreamlineManager::VulkanImageResource &p_src) {
	sl::Resource res(sl::ResourceType::eTex2d, p_src.vk_image, nullptr, p_src.vk_image_view, p_src.vk_layout);
	res.width = p_src.width;
	res.height = p_src.height;
	res.nativeFormat = p_src.vk_format;
	res.mipLevels = 1;
	res.arrayLayers = 1;
	res.usage = p_src.vk_usage;
	return res;
}

void StreamlineManager::_record_fallback_blit(const DLSSDispatchParams &p_params) const {
	// Bilinear stretch of the low-resolution image into the output so it is never left uninitialized.
	// color_in is in SHADER_READ_ONLY_OPTIMAL and color_out in GENERAL (as declared to the render graph);
	// both are returned to those layouts.
	if (fn_vkCmdPipelineBarrier == nullptr || fn_vkCmdBlitImage == nullptr || p_params.vk_command_buffer == nullptr) {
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

bool StreamlineManager::evaluate_dlss(const DLSSDispatchParams &p_params) {
	bool ok = is_dlss_supported() && p_params.vk_command_buffer && p_params.frame_token && p_params.color_in.vk_image &&
			p_params.color_out.vk_image && p_params.depth.vk_image && p_params.motion_vectors.vk_image;

	const sl::FrameToken *frame_token = static_cast<const sl::FrameToken *>(p_params.frame_token);
	const sl::ViewportHandle viewport(p_params.viewport_id);
	sl::CommandBuffer *cmd_buf = static_cast<sl::CommandBuffer *>(p_params.vk_command_buffer);

	if (ok) {
		// 1. Camera constants.
		sl::Constants consts{};
		Projection correction;
		// Vulkan clip space: flip Y, remap Z to [0, 1], reverse Z.
		correction.set_depth_correction(true, true, true);
		const Projection cur_proj = correction * p_params.cam_projection;
		const Projection prev_proj = correction * p_params.prev_cam_projection;
		const Projection clip_to_prev_clip = prev_proj * p_params.prev_cam_transform.affine_inverse() * p_params.cam_transform * cur_proj.inverse();

		consts.cameraViewToClip = _projection_to_sl_row_major(cur_proj);
		consts.clipToCameraView = _projection_to_sl_row_major(cur_proj.inverse());
		consts.clipToPrevClip = _projection_to_sl_row_major(clip_to_prev_clip);
		consts.prevClipToClip = _projection_to_sl_row_major(clip_to_prev_clip.inverse());
		// Same convention as Godot's FSR2: pixel-space jitter, +taa_jitter * size / 2.
		consts.jitterOffset = sl::float2(p_params.jitter_pixels.x, p_params.jitter_pixels.y);
		// Godot stores UV-space motion vectors (prev_uv - cur_uv).
		consts.mvecScale = sl::float2(1.0f, 1.0f);
		consts.cameraPinholeOffset = sl::float2(0.0f, 0.0f);

		const Vector3 cam_pos = p_params.cam_transform.origin;
		const Vector3 cam_right = p_params.cam_transform.basis.get_column(0).normalized();
		const Vector3 cam_up = p_params.cam_transform.basis.get_column(1).normalized();
		const Vector3 cam_fwd = -p_params.cam_transform.basis.get_column(2).normalized();
		consts.cameraPos = sl::float3(cam_pos.x, cam_pos.y, cam_pos.z);
		consts.cameraRight = sl::float3(cam_right.x, cam_right.y, cam_right.z);
		consts.cameraUp = sl::float3(cam_up.x, cam_up.y, cam_up.z);
		consts.cameraFwd = sl::float3(cam_fwd.x, cam_fwd.y, cam_fwd.z);
		consts.cameraNear = p_params.z_near;
		consts.cameraFar = p_params.z_far;
		consts.cameraFOV = p_params.fovy_rad;
		consts.cameraAspectRatio = p_params.aspect;
		consts.depthInverted = sl::Boolean::eTrue;
		consts.cameraMotionIncluded = sl::Boolean::eTrue;
		consts.motionVectors3D = sl::Boolean::eFalse;
		consts.reset = p_params.reset ? sl::Boolean::eTrue : sl::Boolean::eFalse;
		consts.orthographicProjection = p_params.orthographic ? sl::Boolean::eTrue : sl::Boolean::eFalse;
		consts.motionVectorsDilated = sl::Boolean::eFalse;
		consts.motionVectorsJittered = sl::Boolean::eFalse;
		ok = reinterpret_cast<PFun_slSetConstants *>(fn_slSetConstants)(consts, *frame_token, viewport) == sl::Result::eOk;
	}

	if (ok) {
		// 2. DLSS options. Godot's HDR colour isn't pre-exposed, so DLSS measures exposure itself.
		sl::DLSSOptions dlss_opts{};
		dlss_opts.mode = _select_dlss_mode(p_params.is_dlaa, p_params.render_size, p_params.output_size);
		dlss_opts.outputWidth = uint32_t(p_params.output_size.x);
		dlss_opts.outputHeight = uint32_t(p_params.output_size.y);
		dlss_opts.colorBuffersHDR = sl::Boolean::eTrue;
		dlss_opts.useAutoExposure = sl::Boolean::eTrue;
		const int preset = dlss_preset.load();
		if (preset != 0) {
			const sl::DLSSPreset forced = preset == 2 ? sl::DLSSPreset::ePresetJ : sl::DLSSPreset::ePresetK;
			dlss_opts.dlaaPreset = forced;
			dlss_opts.qualityPreset = forced;
			dlss_opts.balancedPreset = forced;
			dlss_opts.performancePreset = forced;
			dlss_opts.ultraPerformancePreset = forced;
			dlss_opts.ultraQualityPreset = forced;
		}
		ok = reinterpret_cast<PFun_slDLSSSetOptions *>(fn_slDLSSSetOptions)(viewport, dlss_opts) == sl::Result::eOk;
	}

	// Frame generation rides on one DLSS view: the highest-priority candidate drawn in the last frame (see
	// DLSSDispatchParams::frame_generation_priority); its constants above are the ones it uses at present. Choosing
	// from last frame's candidates means a smaller view drawn first (SubViewports render before the root) never takes
	// it from the main one. On the very first frame, before any choice exists, the first candidate takes it.
	bool fg_on = false;
	if (ok && p_params.frame_generation_priority > 0 && dlss_g_supported) {
		fg_idle_frames = 0;
		if (p_params.frame_generation_priority > fg_best_priority) {
			fg_best_priority = p_params.frame_generation_priority;
			fg_best_id = p_params.viewport_id;
		}
		const bool chosen = fg_target_id == UINT32_MAX ? !fg_evaluated_this_frame : fg_target_id == p_params.viewport_id;
		if (fg_loaded && chosen) {
			if (fg_applied > 0 && fg_viewport_id != p_params.viewport_id) {
				_stop_frame_generation(); // Moving from another view.
			}
			const int want = fg_requested.load();
			if (want != fg_applied) {
				_apply_frame_generation(p_params.viewport_id, want);
				fg_applied = want;
			}
			if (fg_applied > 0) {
				fg_viewport_id = p_params.viewport_id;
				fg_evaluated_this_frame = true;
				fg_on = true;
			}
		}
	}

	if (ok) {
		// 3. Resources, valid until this evaluate returns. With frame generation on, Streamline copies depth and
		// motion vectors now for its work at present (the engine may reuse them before then).
		sl::Extent render_extent{ 0, 0, uint32_t(p_params.render_size.x), uint32_t(p_params.render_size.y) };
		sl::Extent output_extent{ 0, 0, uint32_t(p_params.output_size.x), uint32_t(p_params.output_size.y) };
		sl::Resource color_in_res = _make_sl_vk_resource(p_params.color_in);
		sl::Resource color_out_res = _make_sl_vk_resource(p_params.color_out);
		sl::Resource depth_res = _make_sl_vk_resource(p_params.depth);
		sl::Resource mvec_res = _make_sl_vk_resource(p_params.motion_vectors);

		sl::ResourceTag tags[4];
		uint32_t tag_count = 0;
		tags[tag_count++] = sl::ResourceTag(&color_in_res, sl::kBufferTypeScalingInputColor, sl::ResourceLifecycle::eValidUntilEvaluate, &render_extent);
		tags[tag_count++] = sl::ResourceTag(&color_out_res, sl::kBufferTypeScalingOutputColor, sl::ResourceLifecycle::eValidUntilEvaluate, &output_extent);
		const sl::ResourceLifecycle fg_life = fg_on ? sl::ResourceLifecycle::eOnlyValidNow : sl::ResourceLifecycle::eValidUntilEvaluate;
		tags[tag_count++] = sl::ResourceTag(&depth_res, sl::kBufferTypeDepth, fg_life, &render_extent);
		tags[tag_count++] = sl::ResourceTag(&mvec_res, sl::kBufferTypeMotionVectors, fg_life, &render_extent);
		ok = reinterpret_cast<PFun_slSetTagForFrame *>(fn_slSetTagForFrame)(*frame_token, viewport, tags, tag_count, cmd_buf) == sl::Result::eOk;
	}

	if (ok) {
		// 4. Evaluate.
		const sl::BaseStructure *inputs[] = { &viewport };
		const sl::Result res = reinterpret_cast<PFun_slEvaluateFeature *>(fn_slEvaluateFeature)(sl::kFeatureDLSS, *frame_token, inputs, 1, cmd_buf);
		ok = res == sl::Result::eOk;
		if (!ok) {
			WARN_PRINT_ONCE(vformat("Streamline: DLSS evaluation failed (code %d); showing a plain upscale for that frame.", int(res)));
		}
	}

	if (ok) {
		used_viewports.insert(p_params.viewport_id);
	} else {
		_record_fallback_blit(p_params);
	}
	return ok;
}

void StreamlineManager::queue_free_viewport(uint32_t p_viewport_id) {
	// Frame generation on a freed view stops now, so the next DLSS frame takes it over at once instead of leaving it
	// on a dead viewport until the idle counter runs out.
	if (fg_viewport_id == p_viewport_id) {
		_stop_frame_generation();
	}
	if (!used_viewports.has(p_viewport_id)) {
		return;
	}
	PendingFree pf;
	pf.viewport_id = p_viewport_id;
	pf.frame = RD::get_singleton() ? RD::get_singleton()->get_frames_drawn() : 0;
	pending_frees.push_back(pf);
}

void StreamlineManager::_free_viewport_now(uint32_t p_viewport_id) {
	used_viewports.erase(p_viewport_id);
	if (is_dlss_supported()) {
		reinterpret_cast<PFun_slFreeResources *>(fn_slFreeResources)(sl::kFeatureDLSS, sl::ViewportHandle(p_viewport_id));
	}
}

void StreamlineManager::shutdown() {
	if (sl_initialized) {
		// The GPU may still be executing frames that use DLSS resources.
		if (vk_device != nullptr && fn_vkDeviceWaitIdle != nullptr) {
			reinterpret_cast<PFN_vkDeviceWaitIdle>(fn_vkDeviceWaitIdle)(static_cast<VkDevice>(vk_device));
		}
		if (vulkan_bound) {
			_stop_frame_generation();
		}
		if (vulkan_bound && reflex_supported && reflex_mode_sent > 0) {
			_send_reflex_options(0);
		}
		if (vulkan_bound && dlss_supported) {
			for (uint32_t id : used_viewports) {
				reinterpret_cast<PFun_slFreeResources *>(fn_slFreeResources)(sl::kFeatureDLSS, sl::ViewportHandle(id));
			}
		}
		used_viewports.clear();
		pending_frees.clear();
		reinterpret_cast<PFun_slShutdown *>(fn_slShutdown)();
		print_verbose("Streamline: shut down.");
	}
	sl_initialized = false;
	vulkan_bound = false;
	dlss_supported = false;
	reflex_supported = false;
	pcl_supported = false;
	dlss_g_supported = false;
	fg_loaded = false;
	fg_swap_action = FG_SWAP_NONE;
	fg_rebuild_signaled = false;
	fg_idle_frames = FG_IDLE_FRAMES + 1;
	fg_applied = 0;
	fg_viewport_id = UINT32_MAX;
	fg_last_status.store(-1);
	reflex_mode_sent = 0;
	active_reflex_mode.store(0);
	render_reflex_mode = 0;
	vk_device = nullptr;
	fn_vkDeviceWaitIdle = nullptr;
	fn_vkCmdPipelineBarrier = nullptr;
	fn_vkCmdBlitImage = nullptr;
	main_frame_slot = nullptr;
	main_sl_token = nullptr;
	render_frame_token = nullptr;
	_unload_interposer_dll();
}
