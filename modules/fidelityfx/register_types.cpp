#include "register_types.h"

#include "fidelityfx_manager.h"

#include "core/config/engine.h"
#include "core/object/class_db.h"

void initialize_fidelityfx_module(ModuleInitializationLevel p_level) {
	if (p_level == MODULE_INITIALIZATION_LEVEL_SERVERS) {
		GDREGISTER_CLASS(FidelityFXManager);
		FidelityFXManager *mgr = FidelityFXManager::get_singleton();
		if (mgr != nullptr) {
			Engine::get_singleton()->add_singleton(Engine::Singleton("FidelityFXManager", mgr));
		}
	}
}

void uninitialize_fidelityfx_module(ModuleInitializationLevel p_level) {
	if (p_level == MODULE_INITIALIZATION_LEVEL_SERVERS) {
		if (Engine::get_singleton()->has_singleton("FidelityFXManager")) {
			Engine::get_singleton()->remove_singleton("FidelityFXManager");
		}
		FidelityFXManager::destroy_singleton();
	}
}
