#include "register_types.h"

#include "fidelityfx_manager.h"

#include "core/config/engine.h"
#include "core/object/class_db.h"

void initialize_fidelityfx_module(ModuleInitializationLevel p_level) {
	if (p_level == MODULE_INITIALIZATION_LEVEL_SERVERS) {
		GDREGISTER_CLASS(FidelityFXManager);
		FidelityFXManager::create_singleton();
		Engine::get_singleton()->add_singleton(Engine::Singleton("FidelityFXManager", FidelityFXManager::get_singleton()));
	}
}

void uninitialize_fidelityfx_module(ModuleInitializationLevel p_level) {
	if (p_level == MODULE_INITIALIZATION_LEVEL_SERVERS) {
		if (Engine::get_singleton()->has_singleton("FidelityFXManager")) {
			Engine::get_singleton()->remove_singleton("FidelityFXManager");
		}
	} else if (p_level == MODULE_INITIALIZATION_LEVEL_CORE) {
		// The Vulkan driver releases FidelityFX before it destroys its device.
		FidelityFXManager::destroy_singleton();
	}
}
