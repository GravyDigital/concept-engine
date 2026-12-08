#include "streamline_manager.h"

#include "core/config/project_settings.h"
#include "core/object/class_db.h"
#include "core/os/os.h"
#include "core/string/print_string.h"

#ifdef FIDELITYFX_ENABLED
#include "modules/fidelityfx/fidelityfx_manager.h"
#endif

#ifdef WINDOWS_ENABLED
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#include <vulkan/vulkan.h>

#include <sl.h>
#include <sl_dlss.h>
#include <sl_dlss_d.h>
#include <sl_dlss_g.h>
#include <sl_helpers_vk.h>
#include <sl_pcl.h>
#include <sl_reflex.h>

#include <cmath>
#include <cstring>

StreamlineManager *StreamlineManager::singleton = nullptr;

StreamlineManager *StreamlineManager::get_singleton() {
	if (singleton == nullptr) {
		singleton = memnew(StreamlineManager);
	}
	return singleton;
}

void StreamlineManager::destroy_singleton() {
	if (singleton != nullptr) {
		singleton->shutdown();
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
	ClassDB::bind_method(D_METHOD("is_dlss_rr_supported"), &StreamlineManager::is_dlss_rr_supported);
	ClassDB::bind_method(D_METHOD("is_dlss_g_supported"), &StreamlineManager::is_dlss_g_supported);
	ClassDB::bind_method(D_METHOD("is_reflex_supported"), &StreamlineManager::is_reflex_supported);
	ClassDB::bind_method(D_METHOD("get_dlss_g_max_frames_to_generate"), &StreamlineManager::get_dlss_g_max_frames_to_generate);
	ClassDB::bind_method(D_METHOD("get_sdk_version"), &StreamlineManager::get_sdk_version);
	ClassDB::bind_method(D_METHOD("apply_reflex_mode", "mode"), &StreamlineManager::apply_reflex_mode);
	ClassDB::bind_method(D_METHOD("get_reflex_mode"), &StreamlineManager::get_reflex_mode);
	ClassDB::bind_method(D_METHOD("reflex_sleep"), &StreamlineManager::reflex_sleep);
	ClassDB::bind_method(D_METHOD("set_reflex_marker", "marker"), &StreamlineManager::set_reflex_marker);
	ClassDB::bind_method(D_METHOD("apply_dlss_g_mode", "mode", "viewport_id"), &StreamlineManager::apply_dlss_g_mode, DEFVAL(0));
	ClassDB::bind_method(D_METHOD("get_dlss_g_mode"), &StreamlineManager::get_dlss_g_mode);
	ClassDB::bind_method(D_METHOD("get_dlss_g_status", "viewport_id"), &StreamlineManager::get_dlss_g_status, DEFVAL(0));
	ClassDB::bind_method(D_METHOD("get_dlss_g_presented_frames", "viewport_id"), &StreamlineManager::get_dlss_g_presented_frames, DEFVAL(0));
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
	switch (p_type) {
		case sl::LogType::eError:
			ERR_PRINT(vformat("[Streamline] %s", msg));
			break;
		case sl::LogType::eWarn:
			print_verbose(vformat("[Streamline WARN] %s", msg));
			break;
		default:
			print_verbose(vformat("[Streamline] %s", msg));
			break;
	}
}

static sl::float4x4 _projection_to_sl_row_major(const Projection &p_proj) {
	// Godot Projection stores columns[col][row] for column-vector multiplication (M * v).
	// Streamline expects row-vector multiplication (v * M_sl), so M_sl = M^T -> row[c] = columns[c].
	sl::float4x4 out;
	for (int c = 0; c < 4; c++) {
		out.row[c] = sl::float4(
				p_proj.columns[c][0],
				p_proj.columns[c][1],
				p_proj.columns[c][2],
				p_proj.columns[c][3]);
	}
	return out;
}

bool StreamlineManager::_load_interposer_dll() {
	if (dll_loaded) {
		return true;
	}
#ifdef WINDOWS_ENABLED
	// First try loading sl.interposer.dll directly next to the Godot executable.
	String exe_dir = OS::get_singleton()->get_executable_path().get_base_dir();
	String dll_path = exe_dir.path_join("sl.interposer.dll");

	HMODULE mod = nullptr;
	if (!exe_dir.is_empty()) {
		Char16String wpath = dll_path.utf16();
		mod = LoadLibraryW((LPCWSTR)wpath.get_data());
	}
	if (mod == nullptr) {
		// Fall back to standard Windows DLL search path.
		mod = LoadLibraryW(L"sl.interposer.dll");
	}
	if (mod == nullptr) {
		print_verbose("Streamline: sl.interposer.dll not found; DLSS/DLAA disabled (stock fallback active).");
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
	fn_vkGetInstanceProcAddr = (void *)GetProcAddress(mod, "vkGetInstanceProcAddr");

	if (!fn_slInit || !fn_slShutdown || !fn_slSetVulkanInfo || !fn_slIsFeatureSupported ||
			!fn_slGetFeatureRequirements || !fn_slGetFeatureFunction || !fn_slSetConstants ||
			!fn_slSetTagForFrame || !fn_slGetNewFrameToken || !fn_slEvaluateFeature) {
		print_verbose("Streamline: sl.interposer.dll missing required exports; unloading.");
		FreeLibrary(mod);
		return false;
	}

	interposer_module = (void *)mod;
	dll_loaded = true;
	print_verbose(vformat("Streamline: Loaded sl.interposer.dll (SDK %s).", get_sdk_version()));
	return true;
#else
	return false;
#endif
}

void StreamlineManager::_collect_feature_requirements(uint32_t p_feature_id) {
	if (!sl_initialized || !fn_slGetFeatureRequirements) {
		return;
	}
	auto p_get_req = reinterpret_cast<PFun_slGetFeatureRequirements *>(fn_slGetFeatureRequirements);
	sl::FeatureRequirements req{};
	if (p_get_req(static_cast<sl::Feature>(p_feature_id), req) != sl::Result::eOk) {
		return;
	}
	if (!(req.flags & sl::FeatureRequirementFlags::eVulkanSupported)) {
		return;
	}

	for (uint32_t i = 0; i < req.vkNumInstanceExtensions; i++) {
		if (req.vkInstanceExtensions && req.vkInstanceExtensions[i]) {
			String ext = String::utf8(req.vkInstanceExtensions[i]);
			if (!required_vk_instance_extensions.has(ext)) {
				required_vk_instance_extensions.push_back(ext);
			}
		}
	}
	for (uint32_t i = 0; i < req.vkNumDeviceExtensions; i++) {
		if (req.vkDeviceExtensions && req.vkDeviceExtensions[i]) {
			String ext = String::utf8(req.vkDeviceExtensions[i]);
			if (!required_vk_device_extensions.has(ext)) {
				required_vk_device_extensions.push_back(ext);
			}
		}
	}
	for (uint32_t i = 0; i < req.vkNumFeatures12; i++) {
		if (req.vkFeatures12 && req.vkFeatures12[i]) {
			String feat = String::utf8(req.vkFeatures12[i]);
			if (!required_vk_features_12.has(feat)) {
				required_vk_features_12.push_back(feat);
			}
		}
	}
	for (uint32_t i = 0; i < req.vkNumFeatures13; i++) {
		if (req.vkFeatures13 && req.vkFeatures13[i]) {
			String feat = String::utf8(req.vkFeatures13[i]);
			if (!required_vk_features_13.has(feat)) {
				required_vk_features_13.push_back(feat);
			}
		}
	}
}

bool StreamlineManager::pre_vulkan_init() {
	if (sl_initialized) {
		return true;
	}
	if (!_load_interposer_dll()) {
		return false;
	}

	auto p_slInit = reinterpret_cast<PFun_slInit *>(fn_slInit);

	// Only use automatic Vulkan interposer hooking + sl.dlss_g when Frame Generation is explicitly enabled
	// in a running game. Keeping the interposer off by default eliminates per-call Vulkan / 6-buffer swapchain
	// overhead in both the Editor and non-FG gameplay while keeping DLSS 4.5, DLAA, and Reflex at full speed.
	const bool is_editor_or_pm = Engine::get_singleton()->is_editor_hint() || Engine::get_singleton()->is_project_manager_hint();
	const bool want_dlss_g = !is_editor_or_pm &&
			ProjectSettings::get_singleton() &&
			int(ProjectSettings::get_singleton()->get_setting("rendering/anti_aliasing/dlss_frame_generation", 0)) > 0;
	if (!want_dlss_g) {
		fn_vkGetInstanceProcAddr = nullptr;
	}

	sl::Preferences pref{};
	pref.showConsole = false;
	pref.logLevel = OS::get_singleton()->is_stdout_verbose() ? sl::LogLevel::eVerbose : sl::LogLevel::eOff;
	pref.logMessageCallback = _sl_log_callback;
	pref.flags = sl::PreferenceFlags::eDisableCLStateTracking |
			sl::PreferenceFlags::eUseFrameBasedResourceTagging |
			sl::PreferenceFlags::eAllowOTA;
	if (fn_vkGetInstanceProcAddr == nullptr) {
		pref.flags |= sl::PreferenceFlags::eUseManualHooking;
	}
	pref.applicationId = 231313132;
	pref.engine = sl::EngineType::eCustom;
	pref.engineVersion = "4.8.rc2";
	pref.projectId = "a0f57b54-1daf-4934-90ae-c4035c19df04";
	pref.renderAPI = sl::RenderAPI::eVulkan;

	// Search for plugin DLLs alongside the Godot executable.
	String exe_dir = OS::get_singleton()->get_executable_path().get_base_dir();
	Char16String exe_dir_w = exe_dir.utf16();
	const wchar_t *plugin_paths[1] = { (const wchar_t *)exe_dir_w.get_data() };
	if (!exe_dir.is_empty()) {
		pref.pathsToPlugins = plugin_paths;
		pref.numPathsToPlugins = 1;
	}

	// Request DLSS Super Resolution / DLAA, Ray Reconstruction, Frame Gen (MFG, game runtime only), Reflex, and PCL.
	static const sl::Feature kGameFeaturesToLoad[] = {
		sl::kFeatureDLSS,
		sl::kFeatureDLSS_RR,
		sl::kFeatureDLSS_G,
		sl::kFeatureReflex,
		sl::kFeaturePCL,
	};
	static const sl::Feature kEditorFeaturesToLoad[] = {
		sl::kFeatureDLSS,
		sl::kFeatureDLSS_RR,
		sl::kFeatureReflex,
		sl::kFeaturePCL,
	};
	if (!want_dlss_g) {
		pref.featuresToLoad = kEditorFeaturesToLoad;
		pref.numFeaturesToLoad = sizeof(kEditorFeaturesToLoad) / sizeof(kEditorFeaturesToLoad[0]);
	} else {
		pref.featuresToLoad = kGameFeaturesToLoad;
		pref.numFeaturesToLoad = sizeof(kGameFeaturesToLoad) / sizeof(kGameFeaturesToLoad[0]);
	}

	sl::Result res = p_slInit(pref, sl::kSDKVersion);
	if (res != sl::Result::eOk) {
		print_verbose(vformat("Streamline: slInit failed with code %d; continuing without Streamline.", int(res)));
		return false;
	}

	sl_initialized = true;
	required_vk_instance_extensions.clear();
	required_vk_device_extensions.clear();
	required_vk_features_12.clear();
	required_vk_features_13.clear();

	for (uint32_t i = 0; i < pref.numFeaturesToLoad; i++) {
		_collect_feature_requirements(pref.featuresToLoad[i]);
	}

	print_verbose(vformat("Streamline: slInit succeeded (SDK %s, %d Vulkan instance exts, %d device exts).",
			get_sdk_version(), required_vk_instance_extensions.size(), required_vk_device_extensions.size()));
	return true;
}

void StreamlineManager::_resolve_feature_functions() {
	if (!fn_slGetFeatureFunction) {
		return;
	}
	auto p_get_fn = reinterpret_cast<PFun_slGetFeatureFunction *>(fn_slGetFeatureFunction);

	if (dlss_supported) {
		p_get_fn(sl::kFeatureDLSS, "slDLSSSetOptions", fn_slDLSSSetOptions);
		p_get_fn(sl::kFeatureDLSS, "slDLSSGetOptimalSettings", fn_slDLSSGetOptimalSettings);
	}
	if (dlss_rr_supported) {
		p_get_fn(sl::kFeatureDLSS_RR, "slDLSSDSetOptions", fn_slDLSSDSetOptions);
	}
	if (dlss_g_supported) {
		p_get_fn(sl::kFeatureDLSS_G, "slDLSSGSetOptions", fn_slDLSSGSetOptions);
		p_get_fn(sl::kFeatureDLSS_G, "slDLSSGGetState", fn_slDLSSGGetState);
	}
	if (reflex_supported) {
		p_get_fn(sl::kFeatureReflex, "slReflexSetOptions", fn_slReflexSetOptions);
		p_get_fn(sl::kFeatureReflex, "slReflexSleep", fn_slReflexSleep);
	}
	if (pcl_supported) {
		p_get_fn(sl::kFeaturePCL, "slPCLSetMarker", fn_slPCLSetMarker);
	}
}

bool StreamlineManager::post_vulkan_device_init(
		void *p_vk_instance,
		void *p_vk_physical_device,
		void *p_vk_device,
		uint32_t p_graphics_queue_family,
		uint32_t p_graphics_queue_index,
		uint32_t p_compute_queue_family,
		uint32_t p_compute_queue_index) {
	if (!sl_initialized || vulkan_bound) {
		return vulkan_bound;
	}
	if (!p_vk_instance || !p_vk_physical_device || !p_vk_device) {
		return false;
	}

	auto p_is_supported = reinterpret_cast<PFun_slIsFeatureSupported *>(fn_slIsFeatureSupported);
	sl::AdapterInfo adapter_info{};
	adapter_info.vkPhysicalDevice = p_vk_physical_device;

	dlss_supported = (p_is_supported(sl::kFeatureDLSS, adapter_info) == sl::Result::eOk);
	dlss_rr_supported = (p_is_supported(sl::kFeatureDLSS_RR, adapter_info) == sl::Result::eOk);
	dlss_g_supported = (p_is_supported(sl::kFeatureDLSS_G, adapter_info) == sl::Result::eOk);
	reflex_supported = (p_is_supported(sl::kFeatureReflex, adapter_info) == sl::Result::eOk);
	pcl_supported = (p_is_supported(sl::kFeaturePCL, adapter_info) == sl::Result::eOk);

	if (!dlss_supported && !dlss_rr_supported && !dlss_g_supported && !reflex_supported) {
		print_verbose("Streamline: No NVIDIA RTX features supported on selected Vulkan adapter; stock fallback active.");
		return false;
	}

	// When Volk is initialized via sl.interposer.dll's vkGetInstanceProcAddr (automatic hooking),
	// Streamline already intercepts vkCreateDevice and binds all Vulkan plugins automatically.
	// Only call slSetVulkanInfo when falling back to manual hooking.
	if (fn_vkGetInstanceProcAddr == nullptr) {
		auto p_set_vk = reinterpret_cast<PFun_slSetVulkanInfo *>(fn_slSetVulkanInfo);
		sl::VulkanInfo vk_info{};
		vk_info.device = static_cast<VkDevice>(p_vk_device);
		vk_info.instance = static_cast<VkInstance>(p_vk_instance);
		vk_info.physicalDevice = static_cast<VkPhysicalDevice>(p_vk_physical_device);
		vk_info.graphicsQueueFamily = p_graphics_queue_family;
		vk_info.graphicsQueueIndex = p_graphics_queue_index;
		vk_info.computeQueueFamily = p_compute_queue_family;
		vk_info.computeQueueIndex = p_compute_queue_index;

		sl::Result res = p_set_vk(vk_info);
		if (res != sl::Result::eOk) {
			print_verbose(vformat("Streamline: slSetVulkanInfo failed with code %d; disabling Streamline.", int(res)));
			dlss_supported = false;
			dlss_rr_supported = false;
			dlss_g_supported = false;
			reflex_supported = false;
			pcl_supported = false;
			return false;
		}
	}

	vulkan_bound = true;
	_resolve_feature_functions();

	// Verify plugin contexts actually resolved their entry points (prevents uninitialized output buffers).
	if (dlss_supported && fn_slDLSSSetOptions == nullptr) {
		dlss_supported = false;
	}
	if (dlss_rr_supported && fn_slDLSSDSetOptions == nullptr) {
		dlss_rr_supported = false;
	}
	if (dlss_g_supported && fn_slDLSSGSetOptions == nullptr) {
		dlss_g_supported = false;
	}
	if (reflex_supported && fn_slReflexSetOptions == nullptr) {
		reflex_supported = false;
	}

	// Query DLSS-G Multi Frame Generation capability if available.
	if (dlss_g_supported && fn_slDLSSGGetState) {
		auto p_dlssg_state = reinterpret_cast<PFun_slDLSSGGetState *>(fn_slDLSSGGetState);
		sl::ViewportHandle vp(0);
		sl::DLSSGState state{};
		if (p_dlssg_state(vp, state, nullptr) == sl::Result::eOk) {
			dlss_g_max_frames_to_generate = state.numFramesToGenerateMax;
		}
	}

	print_verbose(vformat(
			"Streamline: Vulkan device bound! Features — DLSS/DLAA: %s, DLSS-RR: %s, DLSS-G/MFG: %s (max gen=%d), Reflex: %s, PCL: %s.",
			dlss_supported ? "YES" : "NO",
			dlss_rr_supported ? "YES" : "NO",
			dlss_g_supported ? "YES" : "NO",
			int(dlss_g_max_frames_to_generate),
			reflex_supported ? "YES" : "NO",
			pcl_supported ? "YES" : "NO"));
	return true;
}

static sl::DLSSMode _select_dlss_mode(bool p_is_dlaa, const Vector2i &p_render_size, const Vector2i &p_output_size) {
	if (p_is_dlaa || p_output_size.x <= 0 || p_render_size.x >= p_output_size.x) {
		return sl::DLSSMode::eDLAA;
	}
	const float ratio = float(p_render_size.x) / float(p_output_size.x);
	if (ratio >= 0.72f) {
		return sl::DLSSMode::eUltraQuality;
	} else if (ratio >= 0.62f) {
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
	res.mipLevels = p_src.mip_levels;
	res.arrayLayers = p_src.array_layers;
	res.usage = p_src.vk_usage;
	return res;
}

bool StreamlineManager::evaluate_dlss(const DLSSDispatchParams &p_params) {
	if (!is_dlss_supported() || !fn_slDLSSSetOptions || !fn_slGetNewFrameToken ||
			!fn_slSetConstants || !fn_slSetTagForFrame || !fn_slEvaluateFeature) {
		return false;
	}
	if (!p_params.vk_command_buffer || !p_params.color_in.vk_image || !p_params.color_out.vk_image ||
			!p_params.depth.vk_image || !p_params.motion_vectors.vk_image) {
		return false;
	}

	auto p_get_token = reinterpret_cast<PFun_slGetNewFrameToken *>(fn_slGetNewFrameToken);
	auto p_set_consts = reinterpret_cast<PFun_slSetConstants *>(fn_slSetConstants);
	auto p_set_tag = reinterpret_cast<PFun_slSetTagForFrame *>(fn_slSetTagForFrame);
	auto p_eval = reinterpret_cast<PFun_slEvaluateFeature *>(fn_slEvaluateFeature);
	auto p_set_dlss = reinterpret_cast<PFun_slDLSSSetOptions *>(fn_slDLSSSetOptions);

	sl::FrameToken *frame_token = static_cast<sl::FrameToken *>(current_frame_token);
	if (frame_token == nullptr) {
		uint32_t current_frame = ++frame_counter;
		if (p_get_token(frame_token, &current_frame) != sl::Result::eOk || frame_token == nullptr) {
			return false;
		}
		current_frame_token = frame_token;
	}

	// Optional Reflex / PCL render-submit markers when supported & enabled.
	if (pcl_supported && fn_slPCLSetMarker) {
		auto p_pcl_marker = reinterpret_cast<PFun_slPCLSetMarker *>(fn_slPCLSetMarker);
		p_pcl_marker(sl::PCLMarker::eRenderSubmitStart, *frame_token);
	}

	sl::ViewportHandle viewport(p_params.viewport_id);

	// 1. Common constants (camera matrices, jitter, reverse-Z depth, motion vector scale).
	sl::Constants consts{};
	Projection correction;
	// Vulkan reverse-Z depth buffer is in [0, 1] (remap_z = true, flip_y = true, reverse_z = true).
	correction.set_depth_correction(true, true, true);
	const Projection cur_proj = correction * p_params.cam_projection;
	const Projection prev_proj = correction * p_params.prev_cam_projection;
	const Projection clip_to_prev_clip = prev_proj * p_params.prev_cam_transform.affine_inverse() * p_params.cam_transform * cur_proj.inverse();

	consts.cameraViewToClip = _projection_to_sl_row_major(cur_proj);
	consts.clipToCameraView = _projection_to_sl_row_major(cur_proj.inverse());
	consts.clipToPrevClip = _projection_to_sl_row_major(clip_to_prev_clip);
	consts.prevClipToClip = _projection_to_sl_row_major(clip_to_prev_clip.inverse());

	// Godot shifts clip space by +taa_jitter (+jitter_pixels on screen), matching FSR 2 / MetalFX / Streamline's
	// pixel-space jitterOffset convention (+jitter_pixels). Negating it causes 2x subpixel misalignment (blur/smear).
	consts.jitterOffset = sl::float2(p_params.jitter_pixels.x, p_params.jitter_pixels.y);
	// Godot velocity buffer stores UV-space motion vectors (prev_uv - curr_uv) in [-1, 1].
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
	// Godot 4 uses reverse-Z depth (1.0 near, 0.0 far).
	consts.depthInverted = sl::Boolean::eTrue;
	consts.cameraMotionIncluded = sl::Boolean::eTrue;
	consts.motionVectors3D = sl::Boolean::eFalse;
	consts.reset = p_params.reset_accumulation ? sl::Boolean::eTrue : sl::Boolean::eFalse;
	consts.orthographicProjection = p_params.orthographic ? sl::Boolean::eTrue : sl::Boolean::eFalse;
	consts.motionVectorsDilated = sl::Boolean::eFalse;
	consts.motionVectorsJittered = sl::Boolean::eFalse;

	if (p_set_consts(consts, *frame_token, viewport) != sl::Result::eOk) {
		return false;
	}

	// 2. DLSS 4.5 options (Super Resolution / DLAA + Transformer Presets K/L/M).
	sl::DLSSOptions dlss_opts{};
	dlss_opts.mode = _select_dlss_mode(p_params.is_dlaa, p_params.render_size, p_params.output_size);
	dlss_opts.outputWidth = uint32_t(p_params.output_size.x);
	dlss_opts.outputHeight = uint32_t(p_params.output_size.y);
	dlss_opts.colorBuffersHDR = sl::Boolean::eTrue;
	dlss_opts.preExposure = p_params.pre_exposure;
	// Per NVIDIA DLSS Programming Guide: enable DLSS internal auto-exposure whenever no 1x1 exposure buffer is tagged.
	dlss_opts.useAutoExposure = (p_params.exposure.vk_image == nullptr) ? sl::Boolean::eTrue : sl::Boolean::eFalse;

	// Use DLSS 4.5 Transformer presets by default (K for DLAA/UltraQuality/Quality/Balanced, M for Performance, L for UltraPerformance).
	int preset_setting = 0;
	if (ProjectSettings::get_singleton()->has_setting("rendering/scaling_3d/dlss_preset")) {
		preset_setting = int(ProjectSettings::get_singleton()->get_setting("rendering/scaling_3d/dlss_preset"));
	}
	if (preset_setting == 2) {
		// Force Preset J
		dlss_opts.dlaaPreset = sl::DLSSPreset::ePresetJ;
		dlss_opts.qualityPreset = sl::DLSSPreset::ePresetJ;
		dlss_opts.balancedPreset = sl::DLSSPreset::ePresetJ;
		dlss_opts.performancePreset = sl::DLSSPreset::ePresetJ;
		dlss_opts.ultraPerformancePreset = sl::DLSSPreset::ePresetJ;
		dlss_opts.ultraQualityPreset = sl::DLSSPreset::ePresetJ;
	} else {
		// Default (0) & Transformer K (1): explicitly request DLSS 4.5 Transformer models (K/L/M) for maximum distance clarity.
		dlss_opts.dlaaPreset = sl::DLSSPreset::ePresetK;
		dlss_opts.qualityPreset = sl::DLSSPreset::ePresetK;
		dlss_opts.balancedPreset = sl::DLSSPreset::ePresetK;
		dlss_opts.performancePreset = sl::DLSSPreset::ePresetM;
		dlss_opts.ultraPerformancePreset = sl::DLSSPreset::ePresetL;
		dlss_opts.ultraQualityPreset = sl::DLSSPreset::ePresetK;
	}

	if (p_set_dlss(viewport, dlss_opts) != sl::Result::eOk) {
		return false;
	}

	// 3. Tag Vulkan resources for this frame.
	sl::Extent render_extent{ 0, 0, uint32_t(p_params.render_size.x), uint32_t(p_params.render_size.y) };
	sl::Extent output_extent{ 0, 0, uint32_t(p_params.output_size.x), uint32_t(p_params.output_size.y) };

	sl::Resource color_in_res = _make_sl_vk_resource(p_params.color_in);
	sl::Resource color_out_res = _make_sl_vk_resource(p_params.color_out);
	sl::Resource depth_res = _make_sl_vk_resource(p_params.depth);
	sl::Resource mvec_res = _make_sl_vk_resource(p_params.motion_vectors);
	sl::Resource exposure_res = _make_sl_vk_resource(p_params.exposure);
	sl::Resource reactive_res = _make_sl_vk_resource(p_params.reactive);

	const sl::ResourceLifecycle dlssg_lifecycle = (active_dlss_g_mode > 0)
			? sl::ResourceLifecycle::eOnlyValidNow
			: sl::ResourceLifecycle::eValidUntilEvaluate;

	sl::ResourceTag tags[6];
	uint32_t tag_count = 0;
	tags[tag_count++] = sl::ResourceTag(&color_in_res, sl::kBufferTypeScalingInputColor, sl::ResourceLifecycle::eValidUntilEvaluate, &render_extent);
	tags[tag_count++] = sl::ResourceTag(&color_out_res, sl::kBufferTypeScalingOutputColor, sl::ResourceLifecycle::eValidUntilEvaluate, &output_extent);
	tags[tag_count++] = sl::ResourceTag(&depth_res, sl::kBufferTypeDepth, dlssg_lifecycle, &render_extent);
	tags[tag_count++] = sl::ResourceTag(&mvec_res, sl::kBufferTypeMotionVectors, dlssg_lifecycle, &render_extent);

	if (p_params.exposure.vk_image != nullptr) {
		tags[tag_count++] = sl::ResourceTag(&exposure_res, sl::kBufferTypeExposure, sl::ResourceLifecycle::eValidUntilEvaluate);
	}
	if (p_params.reactive.vk_image != nullptr) {
		tags[tag_count++] = sl::ResourceTag(&reactive_res, sl::kBufferTypeReactiveMaskHint, sl::ResourceLifecycle::eValidUntilEvaluate, &render_extent);
	}

	sl::CommandBuffer *cmd_buf = static_cast<sl::CommandBuffer *>(p_params.vk_command_buffer);
	if (p_set_tag(*frame_token, viewport, tags, tag_count, cmd_buf) != sl::Result::eOk) {
		return false;
	}

	// 4. Evaluate DLSS Super Resolution / DLAA.
	const sl::BaseStructure *inputs[] = { &viewport };
	sl::Result eval_res = p_eval(sl::kFeatureDLSS, *frame_token, inputs, 1, cmd_buf);

	if (pcl_supported && fn_slPCLSetMarker) {
		auto p_pcl_marker = reinterpret_cast<PFun_slPCLSetMarker *>(fn_slPCLSetMarker);
		p_pcl_marker(sl::PCLMarker::eRenderSubmitEnd, *frame_token);
	}

	if (eval_res != sl::Result::eOk) {
		WARN_PRINT_ONCE(vformat("Streamline: slEvaluateFeature(kFeatureDLSS) returned error %d.", int(eval_res)));
		return false;
	}
	return true;
}

void StreamlineManager::apply_reflex_mode(int p_mode) {
	p_mode = CLAMP(p_mode, 0, 2);
	if (p_mode == active_reflex_mode && p_mode == 0) {
		return;
	}
	active_reflex_mode = p_mode;
	if (!is_reflex_supported() || !fn_slReflexSetOptions) {
		return;
	}
	auto p_set_reflex = reinterpret_cast<PFun_slReflexSetOptions *>(fn_slReflexSetOptions);
	sl::ReflexOptions opts{};
	if (p_mode == 1) {
		opts.mode = sl::ReflexMode::eLowLatency;
	} else if (p_mode == 2) {
		opts.mode = sl::ReflexMode::eLowLatencyWithBoost;
	} else {
		opts.mode = sl::ReflexMode::eOff;
	}
	opts.frameLimitUs = 0;
	opts.useMarkersToOptimize = false;
	p_set_reflex(opts);
}

void StreamlineManager::begin_frame() {
	if (!is_available() || !fn_slGetNewFrameToken) {
		return;
	}
	auto p_get_token = reinterpret_cast<PFun_slGetNewFrameToken *>(fn_slGetNewFrameToken);
	uint32_t current_frame = ++frame_counter;
	sl::FrameToken *token = nullptr;
	if (p_get_token(token, &current_frame) == sl::Result::eOk && token != nullptr) {
		current_frame_token = token;
	}
	// Submit DLSS-G options once per frame right after acquiring the new FrameToken (before Present).
	if (active_dlss_g_mode > 0 && is_dlss_g_supported() && fn_slDLSSGSetOptions) {
		auto p_set_dlssg = reinterpret_cast<PFun_slDLSSGSetOptions *>(fn_slDLSSGSetOptions);
		sl::ViewportHandle vp(0);
		sl::DLSSGOptions fg_opts{};
		const uint32_t max_gen = dlss_g_max_frames_to_generate > 0 ? dlss_g_max_frames_to_generate : 1u;
		switch (active_dlss_g_mode) {
			case 1:
				fg_opts.mode = sl::DLSSGMode::eOn;
				fg_opts.numFramesToGenerate = MIN(1u, max_gen);
				break;
			case 2:
				fg_opts.mode = sl::DLSSGMode::eOn;
				fg_opts.numFramesToGenerate = MIN(2u, max_gen);
				break;
			case 3:
				fg_opts.mode = sl::DLSSGMode::eOn;
				fg_opts.numFramesToGenerate = MIN(3u, max_gen);
				break;
			case 4:
				fg_opts.mode = sl::DLSSGMode::eAuto;
				fg_opts.numFramesToGenerate = MIN(1u, max_gen);
				break;
			default:
				fg_opts.mode = sl::DLSSGMode::eOff;
				fg_opts.numFramesToGenerate = 1;
				break;
		}
		fg_opts.flags = {};
		p_set_dlssg(vp, fg_opts);
	}
}

void StreamlineManager::reflex_sleep() {
	if (active_reflex_mode <= 0 || !is_reflex_supported() || !fn_slReflexSleep || !fn_slGetNewFrameToken) {
		return;
	}
	sl::FrameToken *token = static_cast<sl::FrameToken *>(current_frame_token);
	if (token == nullptr) {
		begin_frame();
		token = static_cast<sl::FrameToken *>(current_frame_token);
	}
	if (token != nullptr) {
		auto p_sleep = reinterpret_cast<PFun_slReflexSleep *>(fn_slReflexSleep);
		p_sleep(*token);
	}
}

void StreamlineManager::set_reflex_marker(int p_marker) {
	if (active_reflex_mode <= 0 || !pcl_supported || !fn_slPCLSetMarker || !fn_slGetNewFrameToken) {
		return;
	}
	sl::FrameToken *token = static_cast<sl::FrameToken *>(current_frame_token);
	if (token == nullptr) {
		begin_frame();
		token = static_cast<sl::FrameToken *>(current_frame_token);
	}
	if (token == nullptr) {
		return;
	}
	auto p_pcl_marker = reinterpret_cast<PFun_slPCLSetMarker *>(fn_slPCLSetMarker);
	sl::PCLMarker sl_marker = sl::PCLMarker::eSimulationStart;
	switch (p_marker) {
		case MARKER_SIMULATION_START:
			sl_marker = sl::PCLMarker::eSimulationStart;
			break;
		case MARKER_SIMULATION_END:
			sl_marker = sl::PCLMarker::eSimulationEnd;
			break;
		case MARKER_RENDERSUBMIT_START:
			sl_marker = sl::PCLMarker::eRenderSubmitStart;
			break;
		case MARKER_RENDERSUBMIT_END:
			sl_marker = sl::PCLMarker::eRenderSubmitEnd;
			break;
		case MARKER_PRESENT_START:
			sl_marker = sl::PCLMarker::ePresentStart;
			break;
		case MARKER_PRESENT_END:
			sl_marker = sl::PCLMarker::ePresentEnd;
			break;
		default:
			return;
	}
	p_pcl_marker(sl_marker, *token);
}

void StreamlineManager::apply_dlss_g_mode(int p_mode, uint32_t p_viewport_id) {
	p_mode = CLAMP(p_mode, 0, 4);
	if (p_mode == active_dlss_g_mode && p_mode == 0) {
		return;
	}
	active_dlss_g_mode = p_mode;
	if (!is_dlss_g_supported() || !fn_slDLSSGSetOptions) {
		return;
	}

	// NVIDIA Streamline requires Reflex to be active whenever DLSS-G Frame Generation is enabled.
	if (p_mode > 0) {
#ifdef FIDELITYFX_ENABLED
		FidelityFXManager *ffx = FidelityFXManager::get_singleton();
		if (ffx != nullptr && ffx->get_amd_fg_mode() > 0) {
			ffx->apply_amd_fg_mode(0);
		}
#endif
		if (active_reflex_mode == 0 && is_reflex_supported()) {
			apply_reflex_mode(1);
		}
	}

	auto p_set_dlssg = reinterpret_cast<PFun_slDLSSGSetOptions *>(fn_slDLSSGSetOptions);
	sl::ViewportHandle vp(p_viewport_id);
	sl::DLSSGOptions opts{};
	const uint32_t max_gen = dlss_g_max_frames_to_generate > 0 ? dlss_g_max_frames_to_generate : 1u;
	switch (p_mode) {
		case 1: // 2x (1 generated frame)
			opts.mode = sl::DLSSGMode::eOn;
			opts.numFramesToGenerate = MIN(1u, max_gen);
			break;
		case 2: // 3x (2 generated frames)
			opts.mode = sl::DLSSGMode::eOn;
			opts.numFramesToGenerate = MIN(2u, max_gen);
			break;
		case 3: // 4x (3 generated frames)
			opts.mode = sl::DLSSGMode::eOn;
			opts.numFramesToGenerate = MIN(3u, max_gen);
			break;
		case 4: // Auto
			opts.mode = sl::DLSSGMode::eAuto;
			opts.numFramesToGenerate = MIN(1u, max_gen);
			break;
		default: // Disabled
			opts.mode = sl::DLSSGMode::eOff;
			opts.numFramesToGenerate = 1;
			break;
	}
	opts.flags = {};
	sl::Result res = p_set_dlssg(vp, opts);
	if (res != sl::Result::eOk) {
		WARN_PRINT_ONCE(vformat("Streamline: slDLSSGSetOptions(mode=%d) returned error %d.", p_mode, int(res)));
	} else if (p_mode > 0) {
		print_verbose(vformat("Streamline: DLSS-G Multi Frame Generation enabled (mode=%d, numFramesToGenerate=%d, viewport=%d).",
				p_mode, int(opts.numFramesToGenerate), int(p_viewport_id)));
	}
}

void StreamlineManager::poll_dlss_g_state(uint32_t p_viewport_id) {
	if (!is_dlss_g_supported() || !fn_slDLSSGGetState) {
		return;
	}
	auto p_dlssg_state = reinterpret_cast<PFun_slDLSSGGetState *>(fn_slDLSSGGetState);
	sl::ViewportHandle vp(p_viewport_id);
	sl::DLSSGState state{};
	if (p_dlssg_state(vp, state, nullptr) == sl::Result::eOk) {
		last_dlss_g_status = int(state.status);
		last_dlss_g_presented_frames = int(state.numFramesActuallyPresented);
	}
}

int StreamlineManager::get_dlss_g_status(uint32_t p_viewport_id) const {
	if (p_viewport_id == 0 && last_dlss_g_status >= 0) {
		return last_dlss_g_status;
	}
	if (!is_dlss_g_supported() || !fn_slDLSSGGetState) {
		return -1;
	}
	auto p_dlssg_state = reinterpret_cast<PFun_slDLSSGGetState *>(fn_slDLSSGGetState);
	sl::ViewportHandle vp(p_viewport_id);
	sl::DLSSGState state{};
	if (p_dlssg_state(vp, state, nullptr) != sl::Result::eOk) {
		return -1;
	}
	return int(state.status);
}

int StreamlineManager::get_dlss_g_presented_frames(uint32_t p_viewport_id) const {
	if (p_viewport_id == 0 && last_dlss_g_status >= 0) {
		return last_dlss_g_presented_frames;
	}
	if (!is_dlss_g_supported() || !fn_slDLSSGGetState) {
		return 0;
	}
	auto p_dlssg_state = reinterpret_cast<PFun_slDLSSGGetState *>(fn_slDLSSGGetState);
	sl::ViewportHandle vp(p_viewport_id);
	sl::DLSSGState state{};
	if (p_dlssg_state(vp, state, nullptr) != sl::Result::eOk) {
		return 0;
	}
	return int(state.numFramesActuallyPresented);
}

void StreamlineManager::free_viewport_resources(uint32_t p_viewport_id) {
	if (!is_available() || !fn_slFreeResources) {
		return;
	}
	auto p_free = reinterpret_cast<PFun_slFreeResources *>(fn_slFreeResources);
	sl::ViewportHandle vp(p_viewport_id);
	if (dlss_supported) {
		p_free(sl::kFeatureDLSS, vp);
	}
	if (dlss_g_supported) {
		p_free(sl::kFeatureDLSS_G, vp);
	}
}

void StreamlineManager::shutdown() {
	const bool keep_interposer_loaded = (fn_vkGetInstanceProcAddr != nullptr);
	if (sl_initialized && fn_slShutdown && !keep_interposer_loaded) {
		auto p_shutdown = reinterpret_cast<PFun_slShutdown *>(fn_slShutdown);
		p_shutdown();
		print_verbose("Streamline: slShutdown complete.");
	}
	sl_initialized = false;
	vulkan_bound = false;
	dlss_supported = false;
	dlss_rr_supported = false;
	dlss_g_supported = false;
	reflex_supported = false;
	pcl_supported = false;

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

	fn_slDLSSSetOptions = nullptr;
	fn_slDLSSGetOptimalSettings = nullptr;
	fn_slDLSSDSetOptions = nullptr;
	fn_slDLSSGSetOptions = nullptr;
	fn_slDLSSGGetState = nullptr;
	fn_slReflexSetOptions = nullptr;
	fn_slReflexSleep = nullptr;
	fn_slPCLSetMarker = nullptr;
	fn_vkGetInstanceProcAddr = nullptr;
	active_dlss_g_mode = 0;

#ifdef WINDOWS_ENABLED
	// When Volk routes Vulkan calls through sl.interposer.dll, RenderingContextDriverVulkan
	// still calls vkDestroyDevice/vkDestroyInstance AFTER module uninitialization.
	// Keeping sl.interposer.dll mapped until process exit prevents jumping into unloaded DLL memory.
	if (interposer_module != nullptr && !keep_interposer_loaded) {
		FreeLibrary(static_cast<HMODULE>(interposer_module));
		interposer_module = nullptr;
	}
#endif
	dll_loaded = false;
}
