/**************************************************************************/
/*  crowd_solver.h                                                        */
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

#pragma once

// Concept Engine: the per-tick crowd solver for script-driven hordes.
//
// A horde game keeps every body's position in flat arrays and, each physics tick, buckets the bodies into a grid,
// finds the close pairs (soft separation for steering, then a hard push so a crowd pressing on the player doesn't
// compress into a blob), keeps bodies out of the players' space and out of round obstacles (sliding round them
// instead of stopping dead), and clamps them inside a square arena. Brains (targeting, attacks, timers) stay in
// script; only this array math moves here, as two calls a tick:
//
//   build()   after the snapshot: the grid, the close pairs, and each body's soft separation.
//   settle()  after the brains have stepped: the pair push, players' space, obstacles, bounds, measured pace.
//
// The math matches the GDScript it replaces step for step: the same pair order, the same sequential updates, doubles
// for every intermediate and float32 wherever the script stores into a PackedFloat32Array, so a game that switches
// to it gets the same positions, not merely similar ones. The one random part (two bodies on exactly the same spot
// get a random nudge) uses the global RNG, as the script's randf() does.
//
// It is a RefCounted made from script (never saved in a scene), so a project that never creates one pays nothing.

#include "core/object/ref_counted.h"
#include "core/templates/hash_map.h"
#include "core/templates/local_vector.h"
#include "core/variant/variant.h"

class CrowdSolver : public RefCounted {
	GDCLASS(CrowdSolver, RefCounted);

	// Grid of living bodies, cells `pair_radius` wide. Keys are (cx + 4096) * 8192 + (cz + 4096); buckets keep the
	// order cells were first touched in and, inside a cell, body order, as a script Dictionary of Arrays would.
	HashMap<int64_t, uint32_t> cell_of_key;
	LocalVector<int64_t> cell_keys;
	LocalVector<LocalVector<int32_t>> buckets;
	uint32_t bucket_count = 0;
	double pair_radius = 1.25;
	int32_t body_count = 0;

	PackedInt32Array pairs;
	PackedFloat32Array separation_x;
	PackedFloat32Array separation_z;

	// Round obstacles (x, z, r) in cells `obstacle_cell_size` wide; each sits in every cell its circle grown by the
	// margin touches.
	HashMap<int64_t, LocalVector<Vector3>> obstacle_cells;
	double obstacle_cell_size = 4.0;

	LocalVector<float> work_x; // the pair push works in float32, as the script's PackedFloat32Array does
	LocalVector<float> work_z;
	PackedFloat64Array out_x;
	PackedFloat64Array out_z;
	PackedFloat64Array out_pace;

	double bounds = 58.0;
	double push_share = 0.4;
	double obstacle_slide = 0.9;
	double player_room = 0.55;
	double pace_ease = 0.15;
	double pace_max = 12.0;
	double touch_share = 0.9;

	static _FORCE_INLINE_ int64_t _key(int64_t p_cx, int64_t p_cz) { return (p_cx + 4096) * 8192 + (p_cz + 4096); }
	_FORCE_INLINE_ const LocalVector<int32_t> *_bucket(int64_t p_key) const {
		const uint32_t *idx = cell_of_key.getptr(p_key);
		return idx ? &buckets[*idx] : nullptr;
	}

protected:
	static void _bind_methods();

public:
	void build(const PackedFloat32Array &p_x, const PackedFloat32Array &p_z, const PackedByteArray &p_live, double p_pair_radius, double p_separation_radius);
	PackedFloat32Array get_separation_x() const { return separation_x; }
	PackedFloat32Array get_separation_z() const { return separation_z; }
	PackedInt32Array get_pairs() const { return pairs; }
	int get_pair_count() const { return pairs.size() / 2; }
	double get_pair_radius() const { return pair_radius; }

	PackedInt32Array candidates(const Vector3 &p_position, double p_radius) const;

	void set_obstacles(const PackedVector3Array &p_circles, double p_cell_size, double p_margin);
	int get_obstacle_cell_count() const { return obstacle_cells.size(); }

	void settle(const PackedFloat32Array &p_x, const PackedFloat32Array &p_z, const PackedFloat32Array &p_radius, const PackedByteArray &p_live, const PackedByteArray &p_active, const PackedFloat32Array &p_vel_x, const PackedFloat32Array &p_vel_z, const PackedFloat64Array &p_side, const PackedFloat32Array &p_start_x, const PackedFloat32Array &p_start_z, const PackedFloat64Array &p_pace, const PackedVector3Array &p_players, double p_delta);
	PackedFloat64Array get_x() const { return out_x; }
	PackedFloat64Array get_z() const { return out_z; }
	PackedFloat64Array get_pace() const { return out_pace; }

	void set_bounds(double p_value) { bounds = p_value; }
	double get_bounds() const { return bounds; }
	void set_push_share(double p_value) { push_share = p_value; }
	double get_push_share() const { return push_share; }
	void set_obstacle_slide(double p_value) { obstacle_slide = p_value; }
	double get_obstacle_slide() const { return obstacle_slide; }
	void set_player_room(double p_value) { player_room = p_value; }
	double get_player_room() const { return player_room; }
	void set_pace_ease(double p_value) { pace_ease = p_value; }
	double get_pace_ease() const { return pace_ease; }
	void set_pace_max(double p_value) { pace_max = p_value; }
	double get_pace_max() const { return pace_max; }
	void set_touch_share(double p_value) { touch_share = p_value; }
	double get_touch_share() const { return touch_share; }
};
