/**************************************************************************/
/*  physics_direct_space_state_3d.cpp                                     */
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

#include "physics_direct_space_state_3d.h"

#include "core/object/class_db.h"
#include "core/object/worker_thread_pool.h" // Concept Engine: intersect_rays().
#include "core/os/thread.h" // Concept Engine: intersect_rays().
#include "core/templates/local_vector.h" // Concept Engine: intersect_rays().
#include "core/variant/typed_array.h"

Dictionary PhysicsDirectSpaceState3D::_intersect_ray(RequiredParam<PhysicsRayQueryParameters3D> p_ray_query) {
	EXTRACT_PARAM_OR_FAIL_V(ray_query, p_ray_query, Dictionary());

	PS3DT::RayResult result;
	bool res = intersect_ray(ray_query->get_parameters(), result);

	if (!res) {
		return Dictionary();
	}

	Dictionary d;
	d["position"] = result.position;
	d["normal"] = result.normal;
	d["face_index"] = result.face_index;
	d["collider_id"] = result.collider_id;
	d["collider"] = result.get_collider();
	d["shape"] = result.shape;
	d["rid"] = result.rid;

	return d;
}

TypedArray<Dictionary> PhysicsDirectSpaceState3D::_intersect_point(RequiredParam<PhysicsPointQueryParameters3D> p_point_query, int p_max_results) {
	EXTRACT_PARAM_OR_FAIL_V(point_query, p_point_query, TypedArray<Dictionary>());

	Vector<PS3DT::ShapeResult> ret;
	ret.resize(p_max_results);

	int rc = intersect_point(point_query->get_parameters(), ret.ptrw(), ret.size());

	if (rc == 0) {
		return TypedArray<Dictionary>();
	}

	TypedArray<Dictionary> r;
	r.resize(rc);
	for (int i = 0; i < rc; i++) {
		Dictionary d;
		d["rid"] = ret[i].rid;
		d["collider_id"] = ret[i].collider_id;
		d["collider"] = ret[i].get_collider();
		d["shape"] = ret[i].shape;
		r[i] = d;
	}
	return r;
}

TypedArray<Dictionary> PhysicsDirectSpaceState3D::_intersect_shape(RequiredParam<PhysicsShapeQueryParameters3D> p_shape_query, int p_max_results) {
	EXTRACT_PARAM_OR_FAIL_V(shape_query, p_shape_query, TypedArray<Dictionary>());

	Vector<PS3DT::ShapeResult> sr;
	sr.resize(p_max_results);
	int rc = intersect_shape(shape_query->get_parameters(), sr.ptrw(), sr.size());
	TypedArray<Dictionary> ret;
	ret.resize(rc);
	for (int i = 0; i < rc; i++) {
		Dictionary d;
		d["rid"] = sr[i].rid;
		d["collider_id"] = sr[i].collider_id;
		d["collider"] = sr[i].get_collider();
		d["shape"] = sr[i].shape;
		ret[i] = d;
	}

	return ret;
}

Vector<real_t> PhysicsDirectSpaceState3D::_cast_motion(RequiredParam<PhysicsShapeQueryParameters3D> p_shape_query) {
	EXTRACT_PARAM_OR_FAIL_V(shape_query, p_shape_query, Vector<real_t>());

	real_t closest_safe = 1.0f, closest_unsafe = 1.0f;
	bool res = cast_motion(shape_query->get_parameters(), closest_safe, closest_unsafe);
	if (!res) {
		return Vector<real_t>();
	}
	Vector<real_t> ret;
	ret.resize(2);
	ret.write[0] = closest_safe;
	ret.write[1] = closest_unsafe;
	return ret;
}

TypedArray<Vector3> PhysicsDirectSpaceState3D::_collide_shape(RequiredParam<PhysicsShapeQueryParameters3D> p_shape_query, int p_max_results) {
	EXTRACT_PARAM_OR_FAIL_V(shape_query, p_shape_query, TypedArray<Vector3>());

	Vector<Vector3> ret;
	ret.resize(p_max_results * 2);
	int rc = 0;
	bool res = collide_shape(shape_query->get_parameters(), ret.ptrw(), p_max_results, rc);
	if (!res) {
		return TypedArray<Vector3>();
	}
	TypedArray<Vector3> r;
	r.resize(rc * 2);
	for (int i = 0; i < rc * 2; i++) {
		r[i] = ret[i];
	}
	return r;
}

Dictionary PhysicsDirectSpaceState3D::_get_rest_info(RequiredParam<PhysicsShapeQueryParameters3D> p_shape_query) {
	EXTRACT_PARAM_OR_FAIL_V(shape_query, p_shape_query, Dictionary());

	PS3DT::ShapeRestInfo sri;

	bool res = rest_info(shape_query->get_parameters(), &sri);
	Dictionary r;
	if (!res) {
		return r;
	}

	r["point"] = sri.point;
	r["normal"] = sri.normal;
	r["rid"] = sri.rid;
	r["collider_id"] = sri.collider_id;
	r["shape"] = sri.shape;
	r["linear_velocity"] = sri.linear_velocity;

	return r;
}

bool PhysicsDirectSpaceState3D::_intersect_ray_into(RequiredParam<PhysicsRayQueryParameters3D> p_ray_query, RequiredParam<PhysicsIntersectRayResult3D> p_result) {
	EXTRACT_PARAM_OR_FAIL_V(ray_query, p_ray_query, false);
	EXTRACT_PARAM_OR_FAIL_V(result, p_result, false);

	return intersect_ray(ray_query->get_parameters(), result->result);
}

bool PhysicsDirectSpaceState3D::_intersect_point_into(RequiredParam<PhysicsPointQueryParameters3D> p_point_query, RequiredParam<PhysicsIntersectPointResult3D> p_result) {
	EXTRACT_PARAM_OR_FAIL_V(point_query, p_point_query, false);
	EXTRACT_PARAM_OR_FAIL_V(result, p_result, false);

	result->intersection_count = intersect_point(point_query->get_parameters(), result->result.ptr(), result->get_max_intersections());

	return result->intersection_count > 0;
}

bool PhysicsDirectSpaceState3D::_intersect_shape_into(RequiredParam<PhysicsShapeQueryParameters3D> p_shape_query, RequiredParam<PhysicsIntersectShapeResult3D> p_result) {
	EXTRACT_PARAM_OR_FAIL_V(shape_query, p_shape_query, false);
	EXTRACT_PARAM_OR_FAIL_V(result, p_result, false);

	result->intersection_count = intersect_shape(shape_query->get_parameters(), result->result.ptr(), result->get_max_intersections());

	return result->intersection_count > 0;
}

bool PhysicsDirectSpaceState3D::_cast_motion_into(RequiredParam<PhysicsShapeQueryParameters3D> p_shape_query, RequiredParam<PhysicsCastMotionResult3D> p_result) {
	EXTRACT_PARAM_OR_FAIL_V(shape_query, p_shape_query, false);
	EXTRACT_PARAM_OR_FAIL_V(result, p_result, false);

	result->safe_fraction = 1.0;
	result->unsafe_fraction = 1.0;

	return cast_motion(shape_query->get_parameters(), result->safe_fraction, result->unsafe_fraction) && result->safe_fraction < 1.0;
}

bool PhysicsDirectSpaceState3D::_collide_shape_into(RequiredParam<PhysicsShapeQueryParameters3D> p_shape_query, RequiredParam<PhysicsCollideShapeResult3D> p_result) {
	EXTRACT_PARAM_OR_FAIL_V(shape_query, p_shape_query, false);
	EXTRACT_PARAM_OR_FAIL_V(result, p_result, false);

	return collide_shape(shape_query->get_parameters(), result->result.ptr(), result->get_max_collisions(), result->collision_count);
}

bool PhysicsDirectSpaceState3D::_get_rest_info_into(RequiredParam<PhysicsShapeQueryParameters3D> p_shape_query, RequiredParam<PhysicsGetRestInfoResult3D> p_result) {
	EXTRACT_PARAM_OR_FAIL_V(shape_query, p_shape_query, false);
	EXTRACT_PARAM_OR_FAIL_V(result, p_result, false);

	return rest_info(shape_query->get_parameters(), &result->result);
}

// Concept Engine: intersect_rays().

// Below this many rays a WorkerThreadPool dispatch (35-50 us) costs more than the parallel casts save.
static constexpr int INTERSECT_RAYS_PARALLEL_MIN = 64;
// Rays per worker task: enough to amortize the per-task overhead, few enough to keep the threads balanced.
static constexpr int INTERSECT_RAYS_CHUNK = 32;

struct IntersectRaysBatch {
	PhysicsDirectSpaceState3D *state = nullptr;
	const PS3DT::RayParameters *parameters = nullptr;
	const Vector3 *from = nullptr;
	const Vector3 *to = nullptr;
	int count = 0;
	PS3DT::RayResult *results = nullptr;
	uint8_t *hits = nullptr;
};

static void _intersect_rays_range(PhysicsDirectSpaceState3D *p_state, const PS3DT::RayParameters &p_parameters, const Vector3 *p_from, const Vector3 *p_to, int p_begin, int p_end, PS3DT::RayResult *r_results, uint8_t *r_hits) {
	// A private copy per range, because from/to change per ray and other threads read p_parameters.
	PS3DT::RayParameters parameters = p_parameters;
	for (int i = p_begin; i < p_end; i++) {
		parameters.from = p_from[i];
		parameters.to = p_to[i];
		r_hits[i] = p_state->intersect_ray(parameters, r_results[i]) ? 1 : 0;
	}
}

static void _intersect_rays_task(void *p_userdata, uint32_t p_chunk) {
	const IntersectRaysBatch *batch = static_cast<const IntersectRaysBatch *>(p_userdata);
	const int begin = int(p_chunk) * INTERSECT_RAYS_CHUNK;
	const int end = MIN(begin + INTERSECT_RAYS_CHUNK, batch->count);
	_intersect_rays_range(batch->state, *batch->parameters, batch->from, batch->to, begin, end, batch->results, batch->hits);
}

void PhysicsDirectSpaceState3D::intersect_rays(const PS3DT::RayParameters &p_parameters, const Vector3 *p_from, const Vector3 *p_to, int p_count, PS3DT::RayResult *r_results, uint8_t *r_hits) {
	ERR_FAIL_COND(p_count < 0);
	if (p_count == 0) {
		return;
	}
	ERR_FAIL_NULL(p_from);
	ERR_FAIL_NULL(p_to);
	ERR_FAIL_NULL(r_results);
	ERR_FAIL_NULL(r_hits);

	// Parallel only on the main thread (the one that owns physics when it isn't on its own thread), only with
	// more than one worker, and only when the backend vouches for concurrent intersect_ray() calls.
	WorkerThreadPool *pool = WorkerThreadPool::get_singleton();
	if (p_count >= INTERSECT_RAYS_PARALLEL_MIN && pool != nullptr && pool->get_thread_count() > 1 && Thread::is_main_thread() && begin_parallel_queries()) {
		IntersectRaysBatch batch;
		batch.state = this;
		batch.parameters = &p_parameters;
		batch.from = p_from;
		batch.to = p_to;
		batch.count = p_count;
		batch.results = r_results;
		batch.hits = r_hits;

		const int chunks = (p_count + INTERSECT_RAYS_CHUNK - 1) / INTERSECT_RAYS_CHUNK;
		const WorkerThreadPool::GroupID group = pool->add_native_group_task(&_intersect_rays_task, &batch, chunks, -1, true);
		pool->wait_for_group_task_completion(group);
		return;
	}

	_intersect_rays_range(this, p_parameters, p_from, p_to, 0, p_count, r_results, r_hits);
}

Dictionary PhysicsDirectSpaceState3D::_intersect_rays(const PackedVector3Array &p_from, const PackedVector3Array &p_to, uint32_t p_collision_mask, bool p_collide_with_bodies, bool p_collide_with_areas, bool p_hit_from_inside, bool p_hit_back_faces, const TypedArray<RID> &p_exclude) {
	ERR_FAIL_COND_V_MSG(p_from.size() != p_to.size(), Dictionary(), "intersect_rays: 'from' and 'to' must have the same size.");
	const int count = p_from.size();

	PS3DT::RayParameters parameters;
	parameters.collision_mask = p_collision_mask;
	parameters.collide_with_bodies = p_collide_with_bodies;
	parameters.collide_with_areas = p_collide_with_areas;
	parameters.hit_from_inside = p_hit_from_inside;
	parameters.hit_back_faces = p_hit_back_faces;
	for (int i = 0; i < p_exclude.size(); i++) {
		parameters.exclude.insert(p_exclude[i]);
	}

	LocalVector<PS3DT::RayResult> results;
	results.resize(count);
	PackedByteArray hit;
	hit.resize(count);
	intersect_rays(parameters, p_from.ptr(), p_to.ptr(), count, results.ptr(), hit.ptrw());

	PackedVector3Array position;
	PackedVector3Array normal;
	PackedInt64Array collider_id;
	PackedInt32Array shape;
	PackedInt32Array face_index;
	position.resize(count);
	normal.resize(count);
	collider_id.resize(count);
	shape.resize(count);
	face_index.resize(count);
	Vector3 *position_w = position.ptrw();
	Vector3 *normal_w = normal.ptrw();
	int64_t *collider_id_w = collider_id.ptrw();
	int32_t *shape_w = shape.ptrw();
	int32_t *face_index_w = face_index.ptrw();
	const uint8_t *hit_r = hit.ptr();

	int hit_count = 0;
	for (int i = 0; i < count; i++) {
		if (!hit_r[i]) {
			position_w[i] = Vector3();
			normal_w[i] = Vector3();
			collider_id_w[i] = 0;
			shape_w[i] = 0;
			face_index_w[i] = -1;
			continue;
		}
		const PS3DT::RayResult &r = results[i];
		ObjectID id = r.collider_id;
		if (id.is_null()) {
			// GDExtension servers may still fill only the deprecated collider pointer.
			Object *collider = r.get_collider();
			if (collider != nullptr) {
				id = collider->get_instance_id();
			}
		}
		position_w[i] = r.position;
		normal_w[i] = r.normal;
		collider_id_w[i] = int64_t(uint64_t(id));
		shape_w[i] = r.shape;
		face_index_w[i] = r.face_index;
		hit_count++;
	}

	Dictionary d;
	d["hit"] = hit;
	d["position"] = position;
	d["normal"] = normal;
	d["collider_id"] = collider_id;
	d["shape"] = shape;
	d["face_index"] = face_index;
	d["hit_count"] = hit_count;
	return d;
}

PhysicsDirectSpaceState3D::PhysicsDirectSpaceState3D() {
}

void PhysicsDirectSpaceState3D::_bind_methods() {
	ClassDB::bind_method(D_METHOD("intersect_ray", "parameters"), &PhysicsDirectSpaceState3D::_intersect_ray);
	ClassDB::bind_method(D_METHOD("intersect_point", "parameters", "max_results"), &PhysicsDirectSpaceState3D::_intersect_point, DEFVAL(32));
	ClassDB::bind_method(D_METHOD("intersect_shape", "parameters", "max_results"), &PhysicsDirectSpaceState3D::_intersect_shape, DEFVAL(32));
	ClassDB::bind_method(D_METHOD("cast_motion", "parameters"), &PhysicsDirectSpaceState3D::_cast_motion);
	ClassDB::bind_method(D_METHOD("collide_shape", "parameters", "max_results"), &PhysicsDirectSpaceState3D::_collide_shape, DEFVAL(32));
	ClassDB::bind_method(D_METHOD("get_rest_info", "parameters"), &PhysicsDirectSpaceState3D::_get_rest_info);

	ClassDB::bind_method(D_METHOD("intersect_ray_into", "parameters", "result"), &PhysicsDirectSpaceState3D::_intersect_ray_into);
	ClassDB::bind_method(D_METHOD("intersect_point_into", "parameters", "result"), &PhysicsDirectSpaceState3D::_intersect_point_into);
	ClassDB::bind_method(D_METHOD("intersect_shape_into", "parameters", "result"), &PhysicsDirectSpaceState3D::_intersect_shape_into);
	ClassDB::bind_method(D_METHOD("cast_motion_into", "parameters", "result"), &PhysicsDirectSpaceState3D::_cast_motion_into);
	ClassDB::bind_method(D_METHOD("collide_shape_into", "parameters", "result"), &PhysicsDirectSpaceState3D::_collide_shape_into);
	ClassDB::bind_method(D_METHOD("get_rest_info_into", "parameters", "result"), &PhysicsDirectSpaceState3D::_get_rest_info_into);

	// Concept Engine
	ClassDB::bind_method(D_METHOD("intersect_rays", "from", "to", "collision_mask", "collide_with_bodies", "collide_with_areas", "hit_from_inside", "hit_back_faces", "exclude"), &PhysicsDirectSpaceState3D::_intersect_rays, DEFVAL(UINT32_MAX), DEFVAL(true), DEFVAL(false), DEFVAL(false), DEFVAL(true), DEFVAL(TypedArray<RID>()));
}
