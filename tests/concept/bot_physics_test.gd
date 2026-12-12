# Concept Engine micro test: the bot physics features (CharacterBody3D.move_and_slide_batch,
# CharacterBody3D.skip_unchanged_transform, PhysicsBody3D.test_move_batch,
# PhysicsDirectSpaceState3D.intersect_rays). Headless is fine:
#
#   godot --headless --path tests/concept --script res://bot_physics_test.gd
#   godot --headless --path tests/concept --script res://bot_physics_test.gd --fixed-fps 60   (no real-time waits)
#
# The project in this folder selects Jolt Physics, the backend the parallel paths are for. With another
# backend the new APIs run serially and every check must still pass.
#
# Three identical worlds (each SubViewport has its own World3D, so its own physics space) hold the same floor,
# static boxes, trimesh terrain, a moving platform and the same bots, created in the same order:
#   A: per-body move_and_slide() (stock behaviour, the reference)
#   B: CharacterBody3D.move_and_slide_batch()
#   C: per-body move_and_slide() with skip_unchanged_transform
# Every physics frame each bot gets a velocity computed from its own state, then moves. B and C must match A
# (positions and velocities within 1e-4, floor/wall/ceiling flags and slide counts exactly). The bots are kept
# apart and their parent node is rotated and offset, so the transform round trip through it is tested too.
# Then intersect_rays() is checked against intersect_ray() ray by ray, and test_move_batch() against
# test_move(), with timings. Last, both batch calls get an array holding a freed body: it must be skipped, and a new
# body that took over its memory must not be touched (the two errors this prints are expected). Prints one PASS/FAIL line per check and exits 0 when everything passed, else 1.
# The new APIs are called through ClassDB/call() so the script still parses on stock Godot and fails there
# with a clear message instead of a parse error.
extends SceneTree

const GRID := 8 # GRID * GRID walking bots per world, plus one on the moving platform.
const SPACING := 10.0
const FRAMES := 240
const RAYS := 2000
const TOLERANCE := 1e-4
const SPEED := 3.0
const TURN_RATE := 2.0 # rad/s: the bots walk circles of radius SPEED / TURN_RATE, far from each other.

var failures := 0
var checks := 0
var worlds: Array[SubViewport] = []
var bots: Array = [] # bots[w] = Array[CharacterBody3D]
var platforms: Array[AnimatableBody3D] = []
var frame := 0
var started := false
var time_serial_us := 0
var time_batch_us := 0
var time_skip_us := 0
var max_pos_diff_b := 0.0
var max_vel_diff_b := 0.0
var max_pos_diff_c := 0.0
var max_vel_diff_c := 0.0
var state_mismatch_b := 0
var state_mismatch_c := 0
var first_mismatch := ""
var need_build := false


func _initialize() -> void:
	print("Physics engine: ", ProjectSettings.get_setting("physics/3d/physics_engine"), ", separate thread: ", ProjectSettings.get_setting("physics/3d/run_on_separate_thread"), ", worker threads: ", OS.get_processor_count())
	if not ClassDB.class_has_method("CharacterBody3D", "move_and_slide_batch") or not ClassDB.class_has_method("PhysicsDirectSpaceState3D", "intersect_rays") or not ClassDB.class_has_method("PhysicsBody3D", "test_move_batch"):
		_check(false, "Concept Engine physics APIs present (this is not a Concept Engine build)")
		quit(1)
		return
	# The root isn't inside the tree yet during _initialize(), so global transforms can't be set: build the worlds
	# on the first physics frame instead.
	need_build = true


func _check(ok: bool, what: String) -> void:
	checks += 1
	if ok:
		print("PASS  ", what)
	else:
		failures += 1
		print("FAIL  ", what)


func _build_world(w: int) -> void:
	var vp := SubViewport.new()
	vp.own_world_3d = true
	vp.render_target_update_mode = SubViewport.UPDATE_DISABLED
	vp.size = Vector2i(2, 2)
	get_root().add_child(vp)
	worlds.append(vp)

	var rng := RandomNumberGenerator.new()
	rng.seed = 12345 # Same seed per world: identical geometry.

	# Floor: a big box whose top is at y = 0.
	var floor_body := StaticBody3D.new()
	var floor_shape := CollisionShape3D.new()
	var floor_box := BoxShape3D.new()
	floor_box.size = Vector3(220, 1, 220)
	floor_shape.shape = floor_box
	floor_body.add_child(floor_shape)
	vp.add_child(floor_body)
	floor_body.position = Vector3(0, -0.5, 0)

	# Trimesh terrain over one quarter of the bot grid: bumps and slopes up to ~0.35 m above the floor.
	var terrain := StaticBody3D.new()
	var terrain_shape := CollisionShape3D.new()
	var concave := ConcavePolygonShape3D.new()
	var faces := PackedVector3Array()
	var n := 40
	var cell := 1.0
	var origin := Vector3(-45, 0, -45)
	for zi in n:
		for xi in n:
			var p00 := origin + Vector3(xi * cell, _terrain_h(xi, zi), zi * cell)
			var p10 := origin + Vector3((xi + 1) * cell, _terrain_h(xi + 1, zi), zi * cell)
			var p01 := origin + Vector3(xi * cell, _terrain_h(xi, zi + 1), (zi + 1) * cell)
			var p11 := origin + Vector3((xi + 1) * cell, _terrain_h(xi + 1, zi + 1), (zi + 1) * cell)
			for p in [p00, p10, p11, p00, p11, p01]:
				faces.append(p)
	concave.backface_collision = true # Either winding collides, so the terrain is solid from above.
	concave.set_faces(faces)
	terrain_shape.shape = concave
	terrain.add_child(terrain_shape)
	vp.add_child(terrain)

	# Bots live under a rotated, offset parent so set_global_transform() really round-trips through it.
	var bot_parent := Node3D.new()
	vp.add_child(bot_parent)
	bot_parent.transform = Transform3D(Basis(Vector3.UP, 0.3), Vector3(0.37, 0.0, -0.21))

	var capsule := CapsuleShape3D.new()
	capsule.radius = 0.4
	capsule.height = 1.8

	var list: Array[CharacterBody3D] = []
	for gz in GRID:
		for gx in GRID:
			var i := gz * GRID + gx
			var spawn := Vector3((gx - GRID * 0.5) * SPACING, 1.0, (gz - GRID * 0.5) * SPACING)
			# Static boxes near most spawns, so the bots slide on walls and climb or block on steps.
			if i % 4 != 3:
				var box_body := StaticBody3D.new()
				var box_shape := CollisionShape3D.new()
				var box := BoxShape3D.new()
				var height := rng.randf_range(0.2, 1.6)
				box.size = Vector3(rng.randf_range(0.6, 1.4), height, rng.randf_range(0.6, 1.4))
				box_shape.shape = box
				box_body.add_child(box_shape)
				vp.add_child(box_body)
				var ang := rng.randf_range(0.0, TAU)
				var dist := rng.randf_range(2.0, 3.0)
				box_body.position = Vector3(spawn.x + cos(ang) * dist, height * 0.5, spawn.z + sin(ang) * dist)
				box_body.rotation = Vector3(0, rng.randf_range(0.0, PI), 0)
			var bot := _make_bot(capsule, i)
			bot_parent.add_child(bot)
			bot.global_position = spawn
			list.append(bot)

	# A moving platform with one idle bot riding it (exercises the platform velocity path).
	var platform := AnimatableBody3D.new()
	var platform_shape := CollisionShape3D.new()
	var platform_box := BoxShape3D.new()
	platform_box.size = Vector3(6, 0.4, 6)
	platform_shape.shape = platform_box
	platform.add_child(platform_shape)
	vp.add_child(platform)
	platform.position = Vector3(70, 1.0, 70)
	platforms.append(platform)
	var rider := _make_bot(capsule, 1000)
	bot_parent.add_child(rider)
	rider.global_position = Vector3(70, 1.5, 70)
	list.append(rider)

	if w == 2:
		for b in list:
			b.set("skip_unchanged_transform", true)
	bots.append(list)


func _terrain_h(xi: int, zi: int) -> float:
	return 0.12 + 0.22 * sin(xi * 0.55) * cos(zi * 0.45)


func _make_bot(capsule: CapsuleShape3D, i: int) -> CharacterBody3D:
	var bot := CharacterBody3D.new()
	var shape := CollisionShape3D.new()
	shape.shape = capsule
	shape.position = Vector3(0, 0.9, 0)
	bot.add_child(shape)
	if i % 7 == 3:
		bot.motion_mode = CharacterBody3D.MOTION_MODE_FLOATING
	if i % 11 == 5:
		bot.floor_constant_speed = true
	if i % 13 == 6:
		bot.floor_stop_on_slope = false
	if i % 9 == 4:
		bot.slide_on_ceiling = false
	return bot


func _set_velocity(b: CharacterBody3D, i: int, delta: float) -> void:
	var t := frame * delta
	var a := i * 0.7 + t * TURN_RATE
	var v := b.velocity
	if i >= 1000:
		# The platform rider stands still and lets the platform carry it.
		v.x = 0.0
		v.z = 0.0
		if not b.is_on_floor():
			v.y -= 9.8 * delta
	elif b.motion_mode == CharacterBody3D.MOTION_MODE_FLOATING:
		v = Vector3(cos(a), 0.3 * sin(t * 1.3 + i), sin(a)) * SPEED
	else:
		var idle := i % 5 == 0 and (frame / 40) % 2 == 0
		var h := Vector3.ZERO if idle else Vector3(cos(a), 0, sin(a)) * SPEED
		v.x = h.x
		v.z = h.z
		if not b.is_on_floor():
			v.y -= 9.8 * delta
		elif frame % 90 == i % 90:
			v.y = 4.5 # Jump now and then: ceilings are rare, but air time and landing are exercised.
	b.velocity = v


func _bot_index(list: Array, k: int) -> int:
	return 1000 if k == list.size() - 1 else k


func _compare(k: int, a: CharacterBody3D, o: CharacterBody3D, which: String) -> void:
	var pd := a.global_position.distance_to(o.global_position)
	var vd := a.velocity.distance_to(o.velocity)
	var same_state := a.is_on_floor() == o.is_on_floor() and a.is_on_wall() == o.is_on_wall() and a.is_on_ceiling() == o.is_on_ceiling() and a.get_slide_collision_count() == o.get_slide_collision_count()
	if which == "B":
		max_pos_diff_b = maxf(max_pos_diff_b, pd)
		max_vel_diff_b = maxf(max_vel_diff_b, vd)
		if not same_state:
			state_mismatch_b += 1
	else:
		max_pos_diff_c = maxf(max_pos_diff_c, pd)
		max_vel_diff_c = maxf(max_vel_diff_c, vd)
		if not same_state:
			state_mismatch_c += 1
	if first_mismatch.is_empty() and (pd > TOLERANCE or vd > TOLERANCE or not same_state):
		first_mismatch = "%s frame %d bot %d: pos diff %s, vel diff %s, floor %s/%s wall %s/%s ceiling %s/%s slides %d/%d" % [which, frame, k, pd, vd, a.is_on_floor(), o.is_on_floor(), a.is_on_wall(), o.is_on_wall(), a.is_on_ceiling(), o.is_on_ceiling(), a.get_slide_collision_count(), o.get_slide_collision_count()]


func _physics_process(delta: float) -> bool:
	if need_build:
		need_build = false
		for w in 3:
			_build_world(w)
		started = true
		return false
	if not started:
		return false
	if frame < FRAMES:
		_step(delta)
		frame += 1
		return false
	_finish_movement()
	_test_rays()
	_test_move_batch()
	_test_freed_elements()
	print("%d checks, %d failed" % [checks, failures])
	quit(0 if failures == 0 else 1)
	return true


func _step(delta: float) -> void:
	var t := frame * delta
	for p in platforms:
		p.position = Vector3(70 + 2.0 * sin(t * 1.5), 1.0, 70)

	for w in 3:
		var list: Array = bots[w]
		for k in list.size():
			_set_velocity(list[k], _bot_index(list, k), delta)

	var t0 := Time.get_ticks_usec()
	for b in bots[0]:
		b.move_and_slide()
	var t1 := Time.get_ticks_usec()
	var batch: Array[CharacterBody3D] = []
	batch.assign(bots[1])
	ClassDB.class_call_static("CharacterBody3D", "move_and_slide_batch", batch)
	var t2 := Time.get_ticks_usec()
	for b in bots[2]:
		b.move_and_slide()
	var t3 := Time.get_ticks_usec()
	if frame >= 10: # Skip the first frames: shape builds and broad phase warm-up.
		time_serial_us += t1 - t0
		time_batch_us += t2 - t1
		time_skip_us += t3 - t2

	for k in bots[0].size():
		_compare(k, bots[0][k], bots[1][k], "B")
		_compare(k, bots[0][k], bots[2][k], "C")


func _finish_movement() -> void:
	var timed := float(FRAMES - 10)
	print("move_and_slide x%d: serial %.1f us/frame, batch %.1f us/frame, serial+skip_unchanged %.1f us/frame" % [bots[0].size(), time_serial_us / timed, time_batch_us / timed, time_skip_us / timed])
	if not first_mismatch.is_empty():
		print("      first mismatch: ", first_mismatch)
	_check(max_pos_diff_b <= TOLERANCE and max_vel_diff_b <= TOLERANCE and state_mismatch_b == 0, "move_and_slide_batch matches per-body move_and_slide over %d frames (max pos diff %s, vel diff %s, state mismatches %d)" % [FRAMES, max_pos_diff_b, max_vel_diff_b, state_mismatch_b])
	_check(max_pos_diff_c <= TOLERANCE and max_vel_diff_c <= TOLERANCE and state_mismatch_c == 0, "skip_unchanged_transform matches stock move_and_slide over %d frames (max pos diff %s, vel diff %s, state mismatches %d)" % [FRAMES, max_pos_diff_c, max_vel_diff_c, state_mismatch_c])
	# The bots must actually have moved and touched things, or the comparison proves nothing.
	var moved := 0
	var walled := 0
	var floored := 0
	for k in bots[0].size():
		var b: CharacterBody3D = bots[0][k]
		if b.get_real_velocity().length() > 0.1:
			moved += 1
		if b.is_on_wall():
			walled += 1
		if b.is_on_floor():
			floored += 1
	print("      at the end in A: %d moving, %d on floor, %d on wall" % [moved, floored, walled])
	_check(moved > bots[0].size() / 2, "the bots really moved")
	var rider: CharacterBody3D = bots[0][bots[0].size() - 1]
	_check(absf(rider.global_position.x - 70.0) < 3.5 and rider.is_on_floor(), "the platform rider stayed on its platform (x %.2f)" % rider.global_position.x)


func _test_rays() -> void:
	var space := worlds[0].find_world_3d().direct_space_state
	var rng := RandomNumberGenerator.new()
	rng.seed = 777
	var from := PackedVector3Array()
	var to := PackedVector3Array()
	for i in RAYS:
		var f := Vector3(rng.randf_range(-45, 45), rng.randf_range(0.3, 2.5), rng.randf_range(-45, 45))
		var dir := Vector3(rng.randf_range(-1, 1), rng.randf_range(-0.3, 0.1), rng.randf_range(-1, 1)).normalized()
		from.append(f)
		to.append(f + dir * rng.randf_range(5.0, 40.0))

	for pass_index in 2:
		var exclude: Array[RID] = []
		if pass_index == 1:
			for k in 8:
				exclude.append(bots[0][k].get_rid())
		var t0 := Time.get_ticks_usec()
		var single := []
		for i in RAYS:
			var q := PhysicsRayQueryParameters3D.create(from[i], to[i], 0xFFFFFFFF, exclude)
			single.append(space.intersect_ray(q))
		var t1 := Time.get_ticks_usec()
		var batch: Dictionary = space.call("intersect_rays", from, to, 0xFFFFFFFF, true, false, false, true, exclude)
		var t2 := Time.get_ticks_usec()

		var ok := batch.size() > 0
		var hits := 0
		var bad := ""
		if ok:
			var hit: PackedByteArray = batch["hit"]
			var pos: PackedVector3Array = batch["position"]
			var nor: PackedVector3Array = batch["normal"]
			var ids: PackedInt64Array = batch["collider_id"]
			var shapes: PackedInt32Array = batch["shape"]
			for i in RAYS:
				var d: Dictionary = single[i]
				var h := not d.is_empty()
				if h:
					hits += 1
				var same := (hit[i] == 1) == h
				if same and h:
					same = pos[i].distance_to(d["position"]) <= TOLERANCE and nor[i].distance_to(d["normal"]) <= TOLERANCE and ids[i] == int(d["collider_id"]) and shapes[i] == int(d["shape"])
				if not same:
					ok = false
					if bad.is_empty():
						bad = "ray %d: single %s, batch hit %d pos %s" % [i, str(d), hit[i], str(pos[i])]
			ok = ok and int(batch["hit_count"]) == hits
		var label := "with 8 excluded bots" if pass_index == 1 else "no exclusions"
		print("intersect_ray x%d (%s): %.0f us; intersect_rays: %.0f us; %d hits" % [RAYS, label, float(t1 - t0), float(t2 - t1), hits])
		if not bad.is_empty():
			print("      first mismatch: ", bad)
		_check(ok and hits > RAYS / 10, "intersect_rays matches intersect_ray for %d rays (%s)" % [RAYS, label])


func _test_move_batch() -> void:
	var list: Array = bots[0]
	var bodies: Array[PhysicsBody3D] = []
	var offsets := PackedVector3Array()
	var motions := PackedVector3Array()
	for k in list.size():
		var b: CharacterBody3D = list[k]
		bodies.append(b)
		offsets.append(Vector3(0, 0.35, 0)) # Step-climb style: lift, then sweep forward.
		var a := k * 0.7
		motions.append(Vector3(cos(a), 0, sin(a)) * 3.0)
	var t0 := Time.get_ticks_usec()
	var expected := []
	for k in list.size():
		var b: CharacterBody3D = list[k]
		var kc := KinematicCollision3D.new()
		var from := b.global_transform
		from.origin += offsets[k]
		var hit := b.test_move(from, motions[k], kc)
		expected.append([hit, kc.get_travel(), kc.get_normal() if hit else Vector3.ZERO])
	var t1 := Time.get_ticks_usec()
	var out: PackedFloat32Array = ClassDB.class_call_static("PhysicsBody3D", "test_move_batch", bodies, offsets, motions)
	var t2 := Time.get_ticks_usec()
	var ok := out.size() == list.size() * 12
	var collided := 0
	var bad := ""
	if ok:
		for k in list.size():
			var e: Array = expected[k]
			var o := k * 12
			var hit: bool = out[o] > 0.5
			var travel := Vector3(out[o + 2], out[o + 3], out[o + 4])
			var normal := Vector3(out[o + 5], out[o + 6], out[o + 7])
			if hit:
				collided += 1
			# Float32 output: compare with a float32-sized tolerance.
			var same: bool = hit == e[0] and travel.distance_to(e[1]) <= 1e-3 and (not hit or normal.distance_to(e[2]) <= 1e-3)
			if not same:
				ok = false
				if bad.is_empty():
					bad = "probe %d: test_move %s, batch hit %s travel %s normal %s" % [k, str(e), hit, travel, normal]
	print("test_move x%d: %.0f us; test_move_batch: %.0f us; %d collided" % [list.size(), float(t1 - t0), float(t2 - t1), collided])
	if not bad.is_empty():
		print("      first mismatch: ", bad)
	_check(ok, "test_move_batch matches test_move for %d probes" % list.size())


# A script frees a bot before pruning its array: the batch calls must skip the freed element (an error, no crash)
# and must not act on a new body that reuses the freed one's memory.
func _test_freed_elements() -> void:
	var parent: Node = worlds[0]
	var bodies: Array[CharacterBody3D] = []
	for i in 6:
		var b := CharacterBody3D.new()
		parent.add_child(b)
		b.global_position = Vector3(i * 3.0, 50.0, 200.0)
		b.velocity = Vector3(0, -1, 0)
		bodies.append(b)
	# Both arrays are filled before the free: GDScript refuses to append a freed object to a typed array.
	var probes: Array[PhysicsBody3D] = []
	for b in bodies:
		probes.append(b)
	bodies[2].free()
	var marker := Vector3(-500, -500, -500)
	var squatters: Array[CharacterBody3D] = []
	for i in 200:
		var c := CharacterBody3D.new()
		c.position = marker
		c.velocity = Vector3(5, 5, 5)
		squatters.append(c)
	ClassDB.class_call_static("CharacterBody3D", "move_and_slide_batch", bodies)
	var motions := PackedVector3Array()
	motions.resize(probes.size())
	motions.fill(Vector3(0, -1, 0))
	var out: PackedFloat32Array = ClassDB.class_call_static("PhysicsBody3D", "test_move_batch", probes, PackedVector3Array(), motions)
	var touched := 0
	for c in squatters:
		if c.position != marker:
			touched += 1
		c.free()
	var others_moved := true
	for i in bodies.size():
		if i != 2 and bodies[i].global_position.y >= 50.0:
			others_moved = false
	var freed_zero := out.size() == probes.size() * 12
	if freed_zero:
		for f in 12:
			if out[2 * 12 + f] != 0.0:
				freed_zero = false
	for i in bodies.size():
		if i != 2:
			bodies[i].free()
	_check(touched == 0 and others_moved and freed_zero, "a freed body in the batch arrays is skipped (%d other bodies touched, the rest moved: %s, its test_move_batch result empty: %s)" % [touched, others_moved, freed_zero])
