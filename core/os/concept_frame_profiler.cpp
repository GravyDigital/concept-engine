#include "concept_frame_profiler.h"

#include "core/os/os.h"

ConceptFrameProfiler *ConceptFrameProfiler::singleton = nullptr;

static const char *section_names[ConceptFrameProfiler::SECTION_MAX] = {
	"physics_total",
	"physics_prepare_flush",
	"physics_prepare_fti_tick",
	"physics_prepare_rs_tick",
	"physics_sync",
	"physics_scene_flush_start",
	"physics_scene_main_loop",
	"physics_scene_nodes",
	"physics_scene_messages",
	"physics_scene_timers",
	"physics_scene_flush_end",
	"physics_scene_cleanup",
	"physics_navigation",
	"physics_step",
	"physics_step_messages",
	"physics_end_flush",
	"physics_end_client_interp",
	"frame_fti_start",
	"frame_fti_end",
	"frame_process",
	"frame_render",
	"frame_render_wait",
};

static const char *counter_names[ConceptFrameProfiler::COUNTER_MAX] = {
	"transform_notifications",
	"node3d_propagate",
	"vi_set_transform",
	"vi_set_transform_fti",
	"fti_tick_nodes",
	"fti_frame_nodes",
};

uint64_t ConceptFrameProfiler::_now() {
	return OS::get_singleton()->get_ticks_usec();
}

void ConceptFrameProfiler::set_enabled(bool p_enabled) {
	if (p_enabled && !enabled) {
		reset(); // A fresh start: nothing left over from an earlier run.
	}
	enabled = p_enabled;
}

void ConceptFrameProfiler::reset() {
	for (int i = 0; i < SECTION_MAX; i++) {
		usec[i] = 0;
	}
	for (int i = 0; i < COUNTER_MAX; i++) {
		counts[i].set(0);
	}
	physics_frames = 0;
	frames = 0;
}

Dictionary ConceptFrameProfiler::take() {
	Dictionary sections;
	for (int i = 0; i < SECTION_MAX; i++) {
		sections[section_names[i]] = (int64_t)usec[i];
	}
	Dictionary counters;
	for (int i = 0; i < COUNTER_MAX; i++) {
		counters[counter_names[i]] = (int64_t)counts[i].get();
	}
	Dictionary out;
	out["physics_frames"] = (int64_t)physics_frames;
	out["frames"] = (int64_t)frames;
	out["usec"] = sections;
	out["count"] = counters;
	reset();
	return out;
}

void ConceptFrameProfiler::_bind_methods() {
	ClassDB::bind_method(D_METHOD("set_enabled", "enabled"), &ConceptFrameProfiler::set_enabled);
	ClassDB::bind_method(D_METHOD("is_enabled"), &ConceptFrameProfiler::is_enabled);
	ClassDB::bind_method(D_METHOD("take"), &ConceptFrameProfiler::take);
	ClassDB::bind_method(D_METHOD("reset"), &ConceptFrameProfiler::reset);

	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "enabled"), "set_enabled", "is_enabled");
}

ConceptFrameProfiler::ConceptFrameProfiler() {
	singleton = this;
}

ConceptFrameProfiler::~ConceptFrameProfiler() {
	enabled = false;
	singleton = nullptr;
}
