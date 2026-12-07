#include "register_types.h"

#include "streamline_manager.h"

#include "core/config/engine.h"
#include "core/object/class_db.h"

void initialize_streamline_module(ModuleInitializationLevel p_level) {
	if (p_level == MODULE_INITIALIZATION_LEVEL_SERVERS) {
		GDREGISTER_CLASS(StreamlineManager);
		StreamlineManager *mgr = StreamlineManager::get_singleton();
		if (mgr != nullptr) {
			Engine::get_singleton()->add_singleton(Engine::Singleton("StreamlineManager", mgr));
		}
	}
}

void uninitialize_streamline_module(ModuleInitializationLevel p_level) {
	if (p_level == MODULE_INITIALIZATION_LEVEL_SERVERS) {
		if (Engine::get_singleton()->has_singleton("StreamlineManager")) {
			Engine::get_singleton()->remove_singleton("StreamlineManager");
		}
		StreamlineManager::destroy_singleton();
	}
}
