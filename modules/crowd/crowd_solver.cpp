/**************************************************************************/
/*  crowd_solver.cpp                                                      */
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

#include "crowd_solver.h"

#include "core/math/math_funcs.h"
#include "core/object/class_db.h"

// Every step below mirrors the GDScript it replaces (Horde's EnemyManager): intermediates are doubles (a GDScript
// float), and a value goes through float32 exactly where the script stored it in a PackedFloat32Array. Keep it that
// way: a game switching between the two must get the same crowd.

static _FORCE_INLINE_ int64_t _floori(double p_value) {
	return (int64_t)Math::floor(p_value);
}

void CrowdSolver::build(const PackedFloat32Array &p_x, const PackedFloat32Array &p_z, const PackedByteArray &p_live, double p_pair_radius, double p_separation_radius) {
	const int32_t n = p_x.size();
	ERR_FAIL_COND_MSG(p_z.size() != n || p_live.size() != n, "CrowdSolver.build: x, z and live must be the same size.");
	ERR_FAIL_COND_MSG(!(p_pair_radius > 0.0), "CrowdSolver.build: pair_radius must be greater than 0.");

	body_count = n;
	pair_radius = p_pair_radius;
	const float *x = p_x.ptr();
	const float *z = p_z.ptr();
	const uint8_t *live = p_live.ptr();

	// The grid: living bodies only, cells in the order they are first touched.
	cell_of_key.clear();
	cell_keys.clear();
	for (uint32_t b = 0; b < bucket_count; b++) {
		buckets[b].clear();
	}
	bucket_count = 0;
	const double inv_cell = 1.0 / pair_radius;
	for (int32_t i = 0; i < n; i++) {
		if (!live[i]) {
			continue;
		}
		const int64_t key = _key(_floori((double)x[i] * inv_cell), _floori((double)z[i] * inv_cell));
		const uint32_t *idx = cell_of_key.getptr(key);
		if (idx) {
			buckets[*idx].push_back(i);
		} else {
			if (buckets.size() <= bucket_count) {
				buckets.resize(bucket_count + 1);
			}
			buckets[bucket_count].clear();
			buckets[bucket_count].push_back(i);
			cell_of_key.insert(key, bucket_count);
			cell_keys.push_back(key);
			bucket_count++;
		}
	}

	// Every close pair once: a cell against itself and against four of its eight neighbours, in the script's order
	// ((+1, -1), (+1, 0), (+1, +1), (0, +1) in (x, z)), since the push after the step applies them one after another.
	static const int64_t neighbour_keys[5] = { 0, 8191, 8192, 8193, 1 };
	separation_x.resize(n);
	separation_z.resize(n);
	float *sx = separation_x.ptrw();
	float *sz = separation_z.ptrw();
	for (int32_t i = 0; i < n; i++) {
		sx[i] = 0.0f;
		sz[i] = 0.0f;
	}
	LocalVector<int32_t> found;
	found.reserve(n * 6);
	const double sep_r = p_separation_radius;
	const double sep_r2 = sep_r * sep_r;
	const double pair_r2 = pair_radius * pair_radius;
	for (uint32_t c_i = 0; c_i < cell_keys.size(); c_i++) {
		const int64_t key = cell_keys[c_i];
		const LocalVector<int32_t> &a = buckets[c_i];
		const uint32_t na = a.size();
		for (int c = 0; c < 5; c++) {
			const LocalVector<int32_t> *b = c == 0 ? &a : _bucket(key + neighbour_keys[c]);
			if (b == nullptr) {
				continue;
			}
			const uint32_t nb = b->size();
			for (uint32_t ia = 0; ia < na; ia++) {
				const int32_t i = a[ia];
				const double pxi = x[i];
				const double pzi = z[i];
				for (uint32_t jb = (c == 0 ? ia + 1 : 0); jb < nb; jb++) {
					const int32_t j = (*b)[jb];
					const double dx = pxi - (double)x[j];
					const double dz = pzi - (double)z[j];
					const double l2 = dx * dx + dz * dz;
					if (l2 >= pair_r2) {
						continue;
					}
					found.push_back(i);
					found.push_back(j);
					if (l2 >= sep_r2) {
						continue;
					}
					if (l2 > 1e-8) {
						const double l = Math::sqrt(l2);
						const double k = (sep_r - l) / (sep_r * l);
						sx[i] = (float)((double)sx[i] + dx * k);
						sz[i] = (float)((double)sz[i] + dz * k);
						sx[j] = (float)((double)sx[j] - dx * k);
						sz[j] = (float)((double)sz[j] - dz * k);
					} else {
						// Two bodies on exactly the same spot: a random nudge, from the same RNG as the script's randf().
						const double jx = (double)Math::randf() - 0.5;
						const double jz = (double)Math::randf() - 0.5;
						sx[i] = (float)((double)sx[i] + jx);
						sz[i] = (float)((double)sz[i] + jz);
						sx[j] = (float)((double)sx[j] - jx);
						sz[j] = (float)((double)sz[j] - jz);
					}
				}
			}
		}
	}
	pairs.resize(found.size());
	if (found.size()) {
		memcpy(pairs.ptrw(), found.ptr(), found.size() * sizeof(int32_t));
	}
}

PackedInt32Array CrowdSolver::candidates(const Vector3 &p_position, double p_radius) const {
	PackedInt32Array out;
	if (bucket_count == 0) {
		return out;
	}
	const double inv_cell = 1.0 / pair_radius;
	const int64_t x0 = _floori(((double)p_position.x - p_radius) * inv_cell);
	const int64_t x1 = _floori(((double)p_position.x + p_radius) * inv_cell);
	const int64_t z0 = _floori(((double)p_position.z - p_radius) * inv_cell);
	const int64_t z1 = _floori(((double)p_position.z + p_radius) * inv_cell);
	// A radius far wider than the crowd would walk millions of empty cells: past four times the cells there are,
	// take the occupied cells inside the square instead, sorted into the scan's order (x, then z: key order).
	if ((x1 - x0 + 1) * (z1 - z0 + 1) > (int64_t)bucket_count * 4) {
		LocalVector<int64_t> keys;
		for (uint32_t c_i = 0; c_i < bucket_count; c_i++) {
			const int64_t key = cell_keys[c_i];
			const int64_t cx = key / 8192 - 4096;
			const int64_t cz = key % 8192 - 4096;
			if (cx >= x0 && cx <= x1 && cz >= z0 && cz <= z1) {
				keys.push_back(key);
			}
		}
		keys.sort();
		for (int64_t key : keys) {
			for (int32_t i : *_bucket(key)) {
				out.push_back(i);
			}
		}
		return out;
	}
	LocalVector<int32_t> got;
	for (int64_t cx = x0; cx <= x1; cx++) {
		for (int64_t cz = z0; cz <= z1; cz++) {
			const LocalVector<int32_t> *b = _bucket(_key(cx, cz));
			if (b == nullptr) {
				continue;
			}
			for (int32_t i : *b) {
				got.push_back(i);
			}
		}
	}
	out.resize(got.size());
	if (got.size()) {
		memcpy(out.ptrw(), got.ptr(), got.size() * sizeof(int32_t));
	}
	return out;
}

void CrowdSolver::set_obstacles(const PackedVector3Array &p_circles, double p_cell_size, double p_margin) {
	ERR_FAIL_COND_MSG(!(p_cell_size > 0.0), "CrowdSolver.set_obstacles: cell_size must be greater than 0.");
	obstacle_cell_size = p_cell_size;
	obstacle_cells.clear();
	for (const Vector3 &o : p_circles) {
		const double rr = (double)o.z + p_margin;
		const int64_t ax = _floori(((double)o.x - rr) / obstacle_cell_size);
		const int64_t bx = _floori(((double)o.x + rr) / obstacle_cell_size);
		const int64_t az = _floori(((double)o.y - rr) / obstacle_cell_size);
		const int64_t bz = _floori(((double)o.y + rr) / obstacle_cell_size);
		for (int64_t cx = ax; cx <= bx; cx++) {
			for (int64_t cz = az; cz <= bz; cz++) {
				const int64_t key = _key(cx, cz);
				LocalVector<Vector3> *cell = obstacle_cells.getptr(key);
				if (cell == nullptr) {
					cell = &obstacle_cells.insert(key, LocalVector<Vector3>())->value;
				}
				cell->push_back(o);
			}
		}
	}
}

void CrowdSolver::settle(const PackedFloat32Array &p_x, const PackedFloat32Array &p_z, const PackedFloat32Array &p_radius, const PackedByteArray &p_live, const PackedByteArray &p_active, const PackedFloat32Array &p_vel_x, const PackedFloat32Array &p_vel_z, const PackedFloat64Array &p_side, const PackedFloat32Array &p_start_x, const PackedFloat32Array &p_start_z, const PackedFloat64Array &p_pace, const PackedVector3Array &p_players, double p_delta) {
	const int32_t n = p_x.size();
	ERR_FAIL_COND_MSG(p_z.size() != n || p_radius.size() != n || p_live.size() != n || p_active.size() != n || p_vel_x.size() != n || p_vel_z.size() != n || p_side.size() != n || p_start_x.size() != n || p_start_z.size() != n || p_pace.size() != n, "CrowdSolver.settle: every per-body array must be the same size.");
	ERR_FAIL_COND_MSG(n != body_count, "CrowdSolver.settle: the body count changed since build().");

	out_x.resize(n);
	out_z.resize(n);
	out_pace = p_pace;
	if (n == 0) {
		return;
	}
	work_x.resize(n);
	work_z.resize(n);
	memcpy(work_x.ptr(), p_x.ptr(), n * sizeof(float));
	memcpy(work_z.ptr(), p_z.ptr(), n * sizeof(float));
	float *wx = work_x.ptr();
	float *wz = work_z.ptr();
	const float *rad = p_radius.ptr();

	// Each close pair pushes itself apart, one pair after another (the pairs build() found before the step).
	const int32_t *pr = pairs.ptr();
	const int32_t m = pairs.size();
	for (int32_t q = 0; q + 1 < m; q += 2) {
		const int32_t i = pr[q];
		const int32_t j = pr[q + 1];
		const double dx = (double)wx[i] - (double)wx[j];
		const double dz = (double)wz[i] - (double)wz[j];
		const double min_d = ((double)rad[i] + (double)rad[j]) * touch_share;
		const double l2 = dx * dx + dz * dz;
		if (l2 < min_d * min_d && l2 > 1e-8) {
			const double l = Math::sqrt(l2);
			const double k = (min_d - l) * push_share / l;
			wx[i] = (float)((double)wx[i] + dx * k);
			wz[i] = (float)((double)wz[i] + dz * k);
			wx[j] = (float)((double)wx[j] - dx * k);
			wz[j] = (float)((double)wz[j] - dz * k);
		}
	}

	double *ox = out_x.ptrw();
	double *oz = out_z.ptrw();
	double *pace = out_pace.ptrw();
	const uint8_t *live = p_live.ptr();
	const uint8_t *active = p_active.ptr();
	const float *vx = p_vel_x.ptr();
	const float *vz = p_vel_z.ptr();
	const double *side = p_side.ptr();
	const float *x0 = p_start_x.ptr();
	const float *z0 = p_start_z.ptr();
	const Vector3 *players = p_players.ptr();
	const int32_t np = p_players.size();
	const double inv_dt = 1.0 / MAX(p_delta, 0.0001);

	for (int32_t i = 0; i < n; i++) {
		double px = wx[i];
		double pz = wz[i];
		if (!active[i]) {
			ox[i] = px;
			oz[i] = pz;
			continue;
		}
		const double r = rad[i];
		if (live[i]) {
			// Never inside a player's personal space.
			for (int32_t k = 0; k < np; k++) {
				const double dx = px - (double)players[k].x;
				const double dz = pz - (double)players[k].z;
				const double l = Math::sqrt(dx * dx + dz * dz);
				const double min_p = player_room + r;
				if (l < min_p && l > 0.0001) {
					const double f = (min_p - l) / l;
					px += dx * f;
					pz += dz * f;
				}
			}
		}
		const LocalVector<Vector3> *ob = obstacle_cells.getptr(_key(_floori(px / obstacle_cell_size), _floori(pz / obstacle_cell_size)));
		if (ob != nullptr) {
			for (const Vector3 &o : *ob) {
				const double dx = px - (double)o.x;
				const double dz = pz - (double)o.y;
				const double min_d = (double)o.z + r;
				const double l2 = dx * dx + dz * dz;
				if (l2 < min_d * min_d) {
					const double l = Math::sqrt(l2);
					if (l > 0.0001) {
						const double nx = dx / l;
						const double nz = dz / l;
						px = (double)o.x + nx * min_d;
						pz = (double)o.y + nz * min_d;
						// Walking into it: slide round it the way it leans (its own side when it's dead on).
						const double evx = vx[i];
						const double evz = vz[i];
						const double into = -(evx * nx + evz * nz);
						if (into > 0.0) {
							const double tx = -nz;
							const double tz = nx;
							const double lean = evx * tx + evz * tz;
							const double s = Math::abs(lean) > into * 0.15 ? (double)SIGN(lean) : side[i];
							const double slide = MIN(into * p_delta, min_d - l + 0.02) * obstacle_slide;
							px += tx * s * slide;
							pz += tz * s * slide;
						}
					} else {
						px = (double)o.x + min_d;
					}
				}
			}
		}
		px = CLAMP(px, -bounds, bounds);
		pz = CLAMP(pz, -bounds, bounds);
		ox[i] = px;
		oz[i] = pz;
		// How fast it really got anywhere, eased so a jostle doesn't twitch its legs.
		const double dx = px - (double)x0[i];
		const double dz = pz - (double)z0[i];
		pace[i] += (MIN(Math::sqrt(dx * dx + dz * dz) * inv_dt, pace_max) - pace[i]) * pace_ease;
	}
}

void CrowdSolver::_bind_methods() {
	ClassDB::bind_method(D_METHOD("build", "x", "z", "live", "pair_radius", "separation_radius"), &CrowdSolver::build);
	ClassDB::bind_method(D_METHOD("get_separation_x"), &CrowdSolver::get_separation_x);
	ClassDB::bind_method(D_METHOD("get_separation_z"), &CrowdSolver::get_separation_z);
	ClassDB::bind_method(D_METHOD("get_pairs"), &CrowdSolver::get_pairs);
	ClassDB::bind_method(D_METHOD("get_pair_count"), &CrowdSolver::get_pair_count);
	ClassDB::bind_method(D_METHOD("get_pair_radius"), &CrowdSolver::get_pair_radius);
	ClassDB::bind_method(D_METHOD("candidates", "position", "radius"), &CrowdSolver::candidates);
	ClassDB::bind_method(D_METHOD("set_obstacles", "circles", "cell_size", "margin"), &CrowdSolver::set_obstacles);
	ClassDB::bind_method(D_METHOD("get_obstacle_cell_count"), &CrowdSolver::get_obstacle_cell_count);
	ClassDB::bind_method(D_METHOD("settle", "x", "z", "radius", "live", "active", "vel_x", "vel_z", "side", "start_x", "start_z", "pace", "players", "delta"), &CrowdSolver::settle);
	ClassDB::bind_method(D_METHOD("get_x"), &CrowdSolver::get_x);
	ClassDB::bind_method(D_METHOD("get_z"), &CrowdSolver::get_z);
	ClassDB::bind_method(D_METHOD("get_pace"), &CrowdSolver::get_pace);

	ClassDB::bind_method(D_METHOD("set_bounds", "value"), &CrowdSolver::set_bounds);
	ClassDB::bind_method(D_METHOD("get_bounds"), &CrowdSolver::get_bounds);
	ClassDB::bind_method(D_METHOD("set_push_share", "value"), &CrowdSolver::set_push_share);
	ClassDB::bind_method(D_METHOD("get_push_share"), &CrowdSolver::get_push_share);
	ClassDB::bind_method(D_METHOD("set_obstacle_slide", "value"), &CrowdSolver::set_obstacle_slide);
	ClassDB::bind_method(D_METHOD("get_obstacle_slide"), &CrowdSolver::get_obstacle_slide);
	ClassDB::bind_method(D_METHOD("set_player_room", "value"), &CrowdSolver::set_player_room);
	ClassDB::bind_method(D_METHOD("get_player_room"), &CrowdSolver::get_player_room);
	ClassDB::bind_method(D_METHOD("set_pace_ease", "value"), &CrowdSolver::set_pace_ease);
	ClassDB::bind_method(D_METHOD("get_pace_ease"), &CrowdSolver::get_pace_ease);
	ClassDB::bind_method(D_METHOD("set_pace_max", "value"), &CrowdSolver::set_pace_max);
	ClassDB::bind_method(D_METHOD("get_pace_max"), &CrowdSolver::get_pace_max);
	ClassDB::bind_method(D_METHOD("set_touch_share", "value"), &CrowdSolver::set_touch_share);
	ClassDB::bind_method(D_METHOD("get_touch_share"), &CrowdSolver::get_touch_share);

	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "bounds"), "set_bounds", "get_bounds");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "push_share"), "set_push_share", "get_push_share");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "obstacle_slide"), "set_obstacle_slide", "get_obstacle_slide");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "player_room"), "set_player_room", "get_player_room");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "pace_ease"), "set_pace_ease", "get_pace_ease");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "pace_max"), "set_pace_max", "get_pace_max");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "touch_share"), "set_touch_share", "get_touch_share");
}
