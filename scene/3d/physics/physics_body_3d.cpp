/**************************************************************************/
/*  physics_body_3d.cpp                                                   */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/* Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.                  */
/*                                                                        */
/* Permission is hereby granted, free of charge, to any person obtaining  */
/* a copy of this software and associated documentation files (the        */
/* "Software"), to deal in the Software without restriction, including    */
/* without limitation the rights to use, copy, modify, merge, publish,    */
/* distribute, sublicense, and/or sell copies of the Software, and to     */
/* permit persons to whom the Software is furnished to do so, subject to  */
/* the following conditions:                                              */
/*                                                                        */
/* The above copyright notice and this permission notice shall be         */
/* included in all copies or substantial portions of the Software.        */
/*                                                                        */
/* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,        */
/* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF     */
/* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. */
/* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY   */
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,   */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

#include "physics_body_3d.h"

#include "core/object/class_db.h"
#include "core/object/worker_thread_pool.h" // Concept Engine: test_move_batch().
#include "core/os/thread.h" // Concept Engine: test_move_batch().
#include "core/templates/local_vector.h" // Concept Engine: test_move_batch().
#include "core/variant/typed_array.h" // Concept Engine: test_move_batch().
#include "scene/main/scene_tree.h"
#include "scene/resources/3d/world_3d.h" // Concept Engine: _begin_parallel_motion_queries().

void PhysicsBody3D::_bind_methods() {
	ClassDB::bind_method(D_METHOD("move_and_collide", "motion", "test_only", "safe_margin", "recovery_as_collision", "max_collisions"), &PhysicsBody3D::_move, DEFVAL(false), DEFVAL(0.001), DEFVAL(false), DEFVAL(1));
	ClassDB::bind_method(D_METHOD("test_move", "from", "motion", "collision", "safe_margin", "recovery_as_collision", "max_collisions"), &PhysicsBody3D::test_move, DEFVAL(Variant()), DEFVAL(0.001), DEFVAL(false), DEFVAL(1));
	// Concept Engine
	ClassDB::bind_static_method("PhysicsBody3D", D_METHOD("test_move_batch", "bodies", "from_offsets", "motions", "safe_margin", "recovery_as_collision"), &PhysicsBody3D::test_move_batch, DEFVAL(0.001), DEFVAL(false));
	ClassDB::bind_method(D_METHOD("get_gravity"), &PhysicsBody3D::get_gravity);

	ClassDB::bind_method(D_METHOD("set_axis_lock", "axis", "lock"), &PhysicsBody3D::set_axis_lock);
	ClassDB::bind_method(D_METHOD("get_axis_lock", "axis"), &PhysicsBody3D::get_axis_lock);

	ClassDB::bind_method(D_METHOD("get_collision_exceptions"), &PhysicsBody3D::get_collision_exceptions);
	ClassDB::bind_method(D_METHOD("add_collision_exception_with", "body"), &PhysicsBody3D::add_collision_exception_with);
	ClassDB::bind_method(D_METHOD("remove_collision_exception_with", "body"), &PhysicsBody3D::remove_collision_exception_with);

	ADD_GROUP("Axis Lock", "axis_lock_");
	ADD_PROPERTYI(PropertyInfo(Variant::BOOL, "axis_lock_linear_x"), "set_axis_lock", "get_axis_lock", PS3DE::BODY_AXIS_LINEAR_X);
	ADD_PROPERTYI(PropertyInfo(Variant::BOOL, "axis_lock_linear_y"), "set_axis_lock", "get_axis_lock", PS3DE::BODY_AXIS_LINEAR_Y);
	ADD_PROPERTYI(PropertyInfo(Variant::BOOL, "axis_lock_linear_z"), "set_axis_lock", "get_axis_lock", PS3DE::BODY_AXIS_LINEAR_Z);
	ADD_PROPERTYI(PropertyInfo(Variant::BOOL, "axis_lock_angular_x"), "set_axis_lock", "get_axis_lock", PS3DE::BODY_AXIS_ANGULAR_X);
	ADD_PROPERTYI(PropertyInfo(Variant::BOOL, "axis_lock_angular_y"), "set_axis_lock", "get_axis_lock", PS3DE::BODY_AXIS_ANGULAR_Y);
	ADD_PROPERTYI(PropertyInfo(Variant::BOOL, "axis_lock_angular_z"), "set_axis_lock", "get_axis_lock", PS3DE::BODY_AXIS_ANGULAR_Z);
}

PhysicsBody3D::PhysicsBody3D(PS3DE::BodyMode p_mode) :
		CollisionObject3D(PhysicsServer3D::get_singleton()->body_create(), false) {
	_define_ancestry(AncestralClass::PHYSICS_BODY_3D);
	set_body_mode(p_mode);
}

TypedArray<PhysicsBody3D> PhysicsBody3D::get_collision_exceptions() {
	List<RID> exceptions;
	PhysicsServer3D::get_singleton()->body_get_collision_exceptions(get_rid(), &exceptions);
	Array ret;
	for (const RID &body : exceptions) {
		ObjectID instance_id = PhysicsServer3D::get_singleton()->body_get_object_instance_id(body);
		Object *obj = ObjectDB::get_instance(instance_id);
		PhysicsBody3D *physics_body = Object::cast_to<PhysicsBody3D>(obj);
		ret.append(physics_body);
	}
	return ret;
}

void PhysicsBody3D::add_collision_exception_with(RequiredParam<Node> p_node) {
	EXTRACT_PARAM_OR_FAIL(node, p_node);
	CollisionObject3D *collision_object = Object::cast_to<CollisionObject3D>(node);
	ERR_FAIL_NULL_MSG(collision_object, "Collision exception only works between two nodes that inherit from CollisionObject3D (such as Area3D or PhysicsBody3D).");
	PhysicsServer3D::get_singleton()->body_add_collision_exception(get_rid(), collision_object->get_rid());
}

void PhysicsBody3D::remove_collision_exception_with(RequiredParam<Node> p_node) {
	EXTRACT_PARAM_OR_FAIL(node, p_node);
	CollisionObject3D *collision_object = Object::cast_to<CollisionObject3D>(node);
	ERR_FAIL_NULL_MSG(collision_object, "Collision exception only works between two nodes that inherit from CollisionObject3D (such as Area3D or PhysicsBody3D).");
	PhysicsServer3D::get_singleton()->body_remove_collision_exception(get_rid(), collision_object->get_rid());
}

Ref<KinematicCollision3D> PhysicsBody3D::_move(const Vector3 &p_motion, bool p_test_only, real_t p_margin, bool p_recovery_as_collision, int p_max_collisions) {
	PS3DT::MotionParameters parameters(get_global_transform(), p_motion, p_margin);
	parameters.max_collisions = p_max_collisions;
	parameters.recovery_as_collision = p_recovery_as_collision;

	PS3DT::MotionResult result;

	if (move_and_collide(parameters, result, p_test_only)) {
		// Create a new instance when the cached reference is invalid or still in use in script.
		if (motion_cache.is_null() || motion_cache->get_reference_count() > 1) {
			motion_cache.instantiate();
			motion_cache->owner_id = get_instance_id();
		}

		motion_cache->result = result;

		return motion_cache;
	}

	return Ref<KinematicCollision3D>();
}

bool PhysicsBody3D::move_and_collide(const PS3DT::MotionParameters &p_parameters, PS3DT::MotionResult &r_result, bool p_test_only, bool p_cancel_sliding) {
	bool colliding = PhysicsServer3D::get_singleton()->body_test_motion(get_rid(), p_parameters, &r_result);

	// Concept Engine: moved into _adjust_motion_result() unchanged, so CharacterBody3D's batched motion shares it.
	_adjust_motion_result(p_parameters, r_result, colliding, p_cancel_sliding);

	if (!p_test_only) {
		Transform3D gt = p_parameters.from;
		gt.origin += r_result.travel;
		set_global_transform(gt);
	}

	return colliding;
}

void PhysicsBody3D::_adjust_motion_result(const PS3DT::MotionParameters &p_parameters, PS3DT::MotionResult &r_result, bool p_colliding, bool p_cancel_sliding) const {
	const bool colliding = p_colliding;

	// Restore direction of motion to be along original motion,
	// in order to avoid sliding due to recovery,
	// but only if collision depth is low enough to avoid tunneling.
	if (p_cancel_sliding) {
		real_t motion_length = p_parameters.motion.length();
		real_t precision = 0.001;

		if (colliding) {
			// Can't just use margin as a threshold because collision depth is calculated on unsafe motion,
			// so even in normal resting cases the depth can be a bit more than the margin.
			precision += motion_length * (r_result.collision_unsafe_fraction - r_result.collision_safe_fraction);

			if (r_result.collisions[0].depth > p_parameters.margin + precision) {
				p_cancel_sliding = false;
			}
		}

		if (p_cancel_sliding) {
			// When motion is null, recovery is the resulting motion.
			Vector3 motion_normal;
			if (motion_length > CMP_EPSILON) {
				motion_normal = p_parameters.motion / motion_length;
			}

			// Check depth of recovery.
			real_t projected_length = r_result.travel.dot(motion_normal);
			Vector3 recovery = r_result.travel - motion_normal * projected_length;
			real_t recovery_length = recovery.length();
			// Fixes cases where canceling slide causes the motion to go too deep into the ground,
			// because we're only taking rest information into account and not general recovery.
			if (recovery_length < p_parameters.margin + precision) {
				// Apply adjustment to motion.
				r_result.travel = motion_normal * projected_length;
				r_result.remainder = p_parameters.motion - r_result.travel;
			}
		}
	}

	for (int i = 0; i < 3; i++) {
		if (locked_axis & (1 << i)) {
			r_result.travel[i] = 0;
		}
	}
}

bool PhysicsBody3D::test_move(const Transform3D &p_from, const Vector3 &p_motion, const Ref<KinematicCollision3D> &r_collision, real_t p_margin, bool p_recovery_as_collision, int p_max_collisions) {
	ERR_FAIL_COND_V(!is_inside_tree(), false);

	PS3DT::MotionResult *r = nullptr;
	PS3DT::MotionResult temp_result;
	if (r_collision.is_valid()) {
		r = &r_collision->result;
	} else {
		r = &temp_result;
	}

	PS3DT::MotionParameters parameters(p_from, p_motion, p_margin);
	parameters.recovery_as_collision = p_recovery_as_collision;
	parameters.max_collisions = p_max_collisions;

	return PhysicsServer3D::get_singleton()->body_test_motion(get_rid(), parameters, r);
}

// Concept Engine: batched, optionally parallel body_test_motion().

PhysicsServer3D *PhysicsBody3D::_begin_parallel_motion_queries(PhysicsBody3D *const *p_bodies, int p_count) {
	if (p_count < MOTION_BATCH_PARALLEL_MIN || !Thread::is_main_thread()) {
		return nullptr;
	}
	WorkerThreadPool *pool = WorkerThreadPool::get_singleton();
	if (pool == nullptr || pool->get_thread_count() <= 1) {
		return nullptr;
	}

	PhysicsServer3D *server = nullptr;
	// Bots normally share one world, so this stays tiny; each space is prepared once.
	LocalVector<RID> spaces;
	for (int i = 0; i < p_count; i++) {
		const PhysicsBody3D *body = p_bodies[i];
		if (body == nullptr || !body->is_inside_tree()) {
			return nullptr;
		}
		const Ref<World3D> world = body->get_world_3d();
		if (world.is_null()) {
			return nullptr;
		}
		const RID space = world->get_space();
		if (spaces.has(space)) {
			continue;
		}
		spaces.push_back(space);

		PhysicsServer3D *space_server = PhysicsServer3D::get_singleton()->begin_parallel_queries(space);
		if (space_server == nullptr || (server != nullptr && space_server != server)) {
			return nullptr;
		}
		server = space_server;
	}
	return server;
}

struct TestMoveBatch {
	PhysicsServer3D *server = nullptr;
	const RID *rids = nullptr;
	const PS3DT::MotionParameters *parameters = nullptr;
	PS3DT::MotionResult *results = nullptr;
	uint8_t *collided = nullptr;
};

static void _test_move_batch_task(void *p_userdata, uint32_t p_index) {
	const TestMoveBatch *batch = static_cast<const TestMoveBatch *>(p_userdata);
	batch->collided[p_index] = batch->server->body_test_motion(batch->rids[p_index], batch->parameters[p_index], &batch->results[p_index]) ? 1 : 0;
}

PackedFloat32Array PhysicsBody3D::test_move_batch(const TypedArray<PhysicsBody3D> &p_bodies, const PackedVector3Array &p_from_offsets, const PackedVector3Array &p_motions, real_t p_margin, bool p_recovery_as_collision) {
	const int count = p_bodies.size();
	ERR_FAIL_COND_V_MSG(p_motions.size() != count, PackedFloat32Array(), "test_move_batch: 'motions' must have one entry per body.");
	ERR_FAIL_COND_V_MSG(!p_from_offsets.is_empty() && p_from_offsets.size() != count, PackedFloat32Array(), "test_move_batch: 'from_offsets' must be empty or have one entry per body.");

	PackedFloat32Array out;
	out.resize(count * TEST_MOVE_BATCH_STRIDE);
	if (count == 0) {
		return out;
	}
	float *w = out.ptrw();
	memset(w, 0, sizeof(float) * count * TEST_MOVE_BATCH_STRIDE);

	// Gather everything the queries need on this thread: node state is never read from the workers.
	LocalVector<PhysicsBody3D *> bodies;
	LocalVector<RID> rids;
	LocalVector<PS3DT::MotionParameters> parameters;
	LocalVector<PS3DT::MotionResult> results;
	LocalVector<uint8_t> collided;
	bodies.resize(count);
	rids.resize(count);
	parameters.resize(count);
	results.resize(count);
	collided.resize(count);
	bool all_valid = true;
	for (int i = 0; i < count; i++) {
		// A freed body still sits in a script's array: get_validated_object() turns it into null (skipped).
		PhysicsBody3D *body = Object::cast_to<PhysicsBody3D>(p_bodies[i].get_validated_object());
		bodies[i] = body;
		collided[i] = 0;
		if (body == nullptr || !body->is_inside_tree()) {
			ERR_PRINT(vformat("test_move_batch: body %d is null, freed or not inside the tree; its result is left empty.", i));
			all_valid = false;
			continue;
		}
		Transform3D from = body->get_global_transform();
		if (!p_from_offsets.is_empty()) {
			from.origin += p_from_offsets[i];
		}
		rids[i] = body->get_rid();
		parameters[i] = PS3DT::MotionParameters(from, p_motions[i], p_margin);
		parameters[i].recovery_as_collision = p_recovery_as_collision;
	}

	PhysicsServer3D *server = all_valid ? _begin_parallel_motion_queries(bodies.ptr(), count) : nullptr;
	if (server != nullptr) {
		TestMoveBatch batch;
		batch.server = server;
		batch.rids = rids.ptr();
		batch.parameters = parameters.ptr();
		batch.results = results.ptr();
		batch.collided = collided.ptr();
		WorkerThreadPool *pool = WorkerThreadPool::get_singleton();
		const WorkerThreadPool::GroupID group = pool->add_native_group_task(&_test_move_batch_task, &batch, count, -1, true);
		pool->wait_for_group_task_completion(group);
	} else {
		PhysicsServer3D *ps = PhysicsServer3D::get_singleton();
		for (int i = 0; i < count; i++) {
			if (bodies[i] != nullptr && bodies[i]->is_inside_tree()) {
				collided[i] = ps->body_test_motion(rids[i], parameters[i], &results[i]) ? 1 : 0;
			}
		}
	}

	for (int i = 0; i < count; i++) {
		if (bodies[i] == nullptr || !bodies[i]->is_inside_tree()) {
			continue;
		}
		const PS3DT::MotionResult &r = results[i];
		float *o = w + i * TEST_MOVE_BATCH_STRIDE;
		o[0] = collided[i] ? 1.0f : 0.0f;
		o[1] = float(r.collision_safe_fraction);
		o[2] = float(r.travel.x);
		o[3] = float(r.travel.y);
		o[4] = float(r.travel.z);
		if (collided[i] && r.collision_count > 0) {
			const PS3DT::MotionCollision &c = r.collisions[0];
			o[5] = float(c.normal.x);
			o[6] = float(c.normal.y);
			o[7] = float(c.normal.z);
			o[8] = float(c.position.x);
			o[9] = float(c.position.y);
			o[10] = float(c.position.z);
			o[11] = float(c.depth);
		}
	}
	return out;
}

Vector3 PhysicsBody3D::get_gravity() const {
	PhysicsDirectBodyState3D *state = PhysicsServer3D::get_singleton()->body_get_direct_state(get_rid());
	ERR_FAIL_NULL_V(state, Vector3());
	return state->get_total_gravity();
}

void PhysicsBody3D::set_axis_lock(PS3DE::BodyAxis p_axis, bool p_lock) {
	if (p_lock) {
		locked_axis |= p_axis;
	} else {
		locked_axis &= (~p_axis);
	}
	PhysicsServer3D::get_singleton()->body_set_axis_lock(get_rid(), p_axis, p_lock);
}

bool PhysicsBody3D::get_axis_lock(PS3DE::BodyAxis p_axis) const {
	return (locked_axis & p_axis);
}

Vector3 PhysicsBody3D::get_linear_velocity() const {
	return Vector3();
}

Vector3 PhysicsBody3D::get_angular_velocity() const {
	return Vector3();
}

real_t PhysicsBody3D::get_inverse_mass() const {
	return 0;
}

PackedStringArray PhysicsBody3D::get_configuration_warnings() const {
	PackedStringArray warnings = CollisionObject3D::get_configuration_warnings();

	if (SceneTree::is_fti_enabled_in_project() && !is_physics_interpolated()) {
		warnings.push_back(RTR("PhysicsBody3D will not work correctly on a non-interpolated branch of the SceneTree.\nCheck the node's inherited physics_interpolation_mode."));
	}

	return warnings;
}

///////////////////////////////////////

//so, if you pass 45 as limit, avoid numerical precision errors when angle is 45.

///////////////////////////////////////

///////////////////////////////////////
