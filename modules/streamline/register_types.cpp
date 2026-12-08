#include "register_types.h"

#include "streamline_manager.h"

#include "core/config/engine.h"
#include "core/object/class_db.h"

void initialize_streamline_module(ModuleInitializationLevel p_level) {
	if (p_level == MODULE_INITIALIZATION_LEVEL_SERVERS) {
		GDREGISTER_CLASS(StreamlineManager);
		// Created before the display server so the Vulkan context can initialize Streamline first.
		StreamlineManager::create_singleton();
		Engine::get_singleton()->add_singleton(Engine::Singleton("StreamlineManager", StreamlineManager::get_singleton()));
	}
}

void uninitialize_streamline_module(ModuleInitializationLevel p_level) {
	if (p_level == MODULE_INITIALIZATION_LEVEL_SERVERS) {
		if (Engine::get_singleton()->has_singleton("StreamlineManager")) {
			Engine::get_singleton()->remove_singleton("StreamlineManager");
		}
	} else if (p_level == MODULE_INITIALIZATION_LEVEL_CORE) {
		// The Vulkan driver shuts Streamline down before it destroys its device (after the display
		// server is gone); only the object itself is left to delete here.
		StreamlineManager::destroy_singleton();
	}
}
