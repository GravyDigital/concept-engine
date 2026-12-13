#pragma once

// Concept Engine: timers that split the main loop's physics tick (and the per-frame interpolation passes) into
// their parts, and counters for the per-node work inside them, readable from script through the
// ConceptFrameProfiler singleton:
//
//     var p = Engine.get_singleton("ConceptFrameProfiler")   # null on stock Godot
//     p.enabled = true
//     ...
//     var d: Dictionary = p.take()   # totals since the last take(), then zeroed
//     # d.physics_frames, d.frames, d.usec[section], d.count[counter]
//
// The FRAME_PROCESS / FRAME_RENDER / FRAME_RENDER_WAIT split answers "how much of TIME_PROCESS is my game?":
// Performance.TIME_PROCESS is the worst frame of each second of process + render (waits included), while these are
// totals over every frame, so d.usec.frame_process / d.frames is the mean.
//
// Off by default. Off, each timed site is one load of a static bool and each counted site one more branch, so a
// project that never turns it on pays nothing measurable. Timers are main-thread only; counters are atomic, since
// transforms can be set from threaded process groups.

#include "core/object/class_db.h"
#include "core/object/object.h"
#include "core/templates/safe_refcount.h"
#include "core/variant/dictionary.h"

class ConceptFrameProfiler : public Object {
	GDCLASS(ConceptFrameProfiler, Object);

	static ConceptFrameProfiler *singleton;

public:
	// Timed sections. The PHYSICS_* ones run once per physics tick, in Main::iteration's physics loop, in this order;
	// PHYSICS_TOTAL is the whole tick. The FRAME_* ones run once per rendered frame: FRAME_FTI_* in SceneTree::process,
	// FRAME_PROCESS and FRAME_RENDER in Main::iteration.
	enum Section {
		PHYSICS_TOTAL,
		PHYSICS_PREPARE_FLUSH, // SceneTree::iteration_prepare: flush_transform_notifications (interpolation on only)
		PHYSICS_PREPARE_FTI_TICK, // SceneTree::iteration_prepare: SceneTreeFTI::tick_update (interpolation pump)
		PHYSICS_PREPARE_RS_TICK, // SceneTree::iteration_prepare: RenderingServer::tick
		PHYSICS_SYNC, // PhysicsServer3D/2D sync + flush_queries (body state callbacks)
		PHYSICS_SCENE_FLUSH_START, // SceneTree::physics_process: first flush_transform_notifications
		PHYSICS_SCENE_MAIN_LOOP, // MainLoop::physics_process, the physics_frame signal, viewport picking
		PHYSICS_SCENE_NODES, // every node's _physics_process (scripts, C++ nodes, the internal physics process)
		PHYSICS_SCENE_MESSAGES, // group calls and the message queue (call_deferred) after the nodes
		PHYSICS_SCENE_TIMERS, // timers and tweens
		PHYSICS_SCENE_FLUSH_END, // SceneTree::physics_process: last flush_transform_notifications
		PHYSICS_SCENE_CLEANUP, // queue_free deletes and idle callbacks
		PHYSICS_NAVIGATION, // NavigationServer2D/3D physics_process and the message queue after it
		PHYSICS_STEP, // PhysicsServer3D/2D end_sync + step (Jolt's own step)
		PHYSICS_STEP_MESSAGES, // the message queue after the step
		PHYSICS_END_FLUSH, // SceneTree::iteration_end: flush_transform_notifications (interpolation on only)
		PHYSICS_END_CLIENT_INTERP, // SceneTree::iteration_end: client-side interpolation (Camera3D etc.)
		FRAME_FTI_START, // SceneTree::process: flush_transform_notifications + SceneTreeFTI::frame_update (start)
		FRAME_FTI_END, // SceneTree::process: SceneTreeFTI::frame_update (end)
		FRAME_PROCESS, // Main::iteration: MainLoop::process (every node's _process, scripts included) + the message queue
		FRAME_RENDER, // Main::iteration: RenderingServer::sync + draw. With the default thread model this is the whole
		// render on the main thread, vsync and GPU waits included; Performance.TIME_PROCESS counts it as process time.
		FRAME_RENDER_WAIT, // Inside FRAME_RENDER: RenderingDevice waiting for an earlier frame's GPU fence or for a
		// swapchain image (vsync pacing and GPU-bound waits). Main thread only: 0 with a separate render thread and on
		// the Compatibility renderer. A driver that blocks inside the present call isn't counted.
		SECTION_MAX,
	};

	enum Counter {
		COUNT_TRANSFORM_NOTIFICATIONS, // nodes sent NOTIFICATION_TRANSFORM_CHANGED by flush_transform_notifications
		COUNT_NODE3D_PROPAGATE, // Node3D::_propagate_transform_changed calls (each node a changed transform reaches)
		COUNT_VI_SET_TRANSFORM, // VisualInstance3D instance_set_transform on a transform change (interpolation off)
		COUNT_VI_SET_TRANSFORM_FTI, // VisualInstance3D instance_set_transform from interpolation (frame_update)
		COUNT_FTI_TICK_NODES, // nodes SceneTreeFTI::tick_update pumped (moved this tick, or came to rest)
		COUNT_FTI_FRAME_NODES, // nodes SceneTreeFTI::frame_update interpolated and uploaded
		COUNTER_MAX,
	};

	static inline bool enabled = false;
	// True while Main::iteration runs RenderingServer::sync and draw, so FRAME_RENDER_WAIT only counts the render's
	// own waits (not a texture readback from a script, say).
	static inline bool in_render = false;

private:
	static inline uint64_t usec[SECTION_MAX] = {};
	static inline SafeNumeric<uint64_t> counts[COUNTER_MAX];
	static inline uint64_t physics_frames = 0;
	static inline uint64_t frames = 0;

	static uint64_t _now();

protected:
	static void _bind_methods();

public:
	static ConceptFrameProfiler *get_singleton() { return singleton; }

	// Begin/end a timed section: `uint64_t t = begin(); ...; end(SECTION, t);`. begin() returns 0 when off.
	static _FORCE_INLINE_ uint64_t begin() { return enabled ? _now() : 0; }
	// begin() for FRAME_RENDER_WAIT: only inside the main thread's render.
	static _FORCE_INLINE_ uint64_t begin_render_wait(bool p_main_thread) { return (enabled && in_render && p_main_thread) ? _now() : 0; }
	static _FORCE_INLINE_ void end(Section p_section, uint64_t p_begin) {
		if (p_begin) {
			usec[p_section] += _now() - p_begin;
		}
	}
	static _FORCE_INLINE_ void count(Counter p_counter, uint64_t p_amount = 1) {
		if (enabled) {
			counts[p_counter].add(p_amount);
		}
	}
	static _FORCE_INLINE_ void physics_frame() {
		if (enabled) {
			physics_frames++;
		}
	}
	static _FORCE_INLINE_ void frame() {
		if (enabled) {
			frames++;
		}
	}

	void set_enabled(bool p_enabled);
	bool is_enabled() const { return enabled; }
	Dictionary take();
	void reset();

	ConceptFrameProfiler();
	~ConceptFrameProfiler();
};
