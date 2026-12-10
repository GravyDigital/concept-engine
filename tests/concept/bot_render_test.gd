# Concept Engine micro test: the bot render features (bulk bone writes, bulk bone upload, per-instance
# shadow distance, visibility feedback). Needs a real renderer for the visibility and shadow parts, so
# run it windowed or with --offscreen (Windows), not --headless (those parts are skipped there):
#
#   godot --path tests/concept --script res://bot_render_test.gd --offscreen
#   godot --path tests/concept --script res://bot_render_test.gd --render-thread separate
#
# Prints one PASS/FAIL line per check, the timings, and exits 0 when everything passed, 1 otherwise.
# The new APIs are called through untyped variables so the script still parses on stock Godot and
# fails with a clear message there instead of a parse error.
extends SceneTree

const BONES := 20
const SKELETONS := 100
const TIMING_FRAMES := 20

var failures := 0
var checks := 0
var world: Node3D
var rng := RandomNumberGenerator.new()


func _initialize() -> void:
	_run()


func _check(ok: bool, what: String) -> void:
	checks += 1
	if ok:
		print("PASS  ", what)
	else:
		failures += 1
		print("FAIL  ", what)


func _frames(n: int) -> void:
	for i in n:
		await RenderingServer.frame_post_draw


func _run() -> void:
	rng.seed = 12345
	print("bot_render_test: renderer %s, display %s, thread model %s" % [
			RenderingServer.get_current_rendering_method(), DisplayServer.get_name(),
			ProjectSettings.get_setting("rendering/driver/threads/thread_model")])

	var missing := []
	for m in ["skeleton_set_transforms", "instance_geometry_set_shadow_max_distance",
			"instance_set_visibility_feedback", "instance_get_last_visible_frame", "get_last_cull_frame"]:
		if not RenderingServer.has_method(m):
			missing.append("RenderingServer." + m)
	if not ClassDB.class_has_method("Skeleton3D", "set_bone_poses"):
		missing.append("Skeleton3D.set_bone_poses")
	if not ClassDB.class_has_method("GeometryInstance3D", "is_visible_on_screen"):
		missing.append("GeometryInstance3D.is_visible_on_screen")
	if not missing.is_empty():
		print("FAIL  this engine lacks the Concept APIs: ", ", ".join(missing))
		quit(1)
		return

	world = Node3D.new()
	root.add_child(world)
	var camera := Camera3D.new()
	camera.position = Vector3(0, 1.5, 0)
	world.add_child(camera)
	camera.make_current()

	await _test_bulk_poses()
	await _test_skeleton_set_transforms()
	await _test_timing()
	_test_properties()
	await _test_visibility(camera)
	await _test_shadow_distance(camera)

	print("bot_render_test: %d checks, %d failed" % [checks, failures])
	print("RESULT: ", "PASS" if failures == 0 else "FAIL")
	quit(0 if failures == 0 else 1)


# --- helpers --------------------------------------------------------------------------------------

# A 20-bone tree (a chain of 10, each with one child) with a skinned quad per bone.
func _make_skeleton() -> Skeleton3D:
	var skel := Skeleton3D.new()
	for i in BONES:
		skel.add_bone("b%d" % i)
		var parent := i - 1 if i < 10 else i - 10
		if i > 0:
			skel.set_bone_parent(i, parent)
		var rest := Transform3D(Basis(Vector3(0, 0, 1), 0.05 * i), Vector3(0.02 * (i % 3), 0.1, 0.0))
		skel.set_bone_rest(i, rest)
	skel.reset_bone_poses()
	return skel


func _make_skinned_mesh(skel: Skeleton3D) -> MeshInstance3D:
	var verts := PackedVector3Array()
	var bones := PackedInt32Array()
	var weights := PackedFloat32Array()
	for i in BONES:
		var c := skel.get_bone_global_rest(i).origin
		var quad := [c + Vector3(-0.05, -0.05, 0), c + Vector3(0.05, -0.05, 0), c + Vector3(0.05, 0.05, 0),
				c + Vector3(-0.05, -0.05, 0), c + Vector3(0.05, 0.05, 0), c + Vector3(-0.05, 0.05, 0)]
		for v in quad:
			verts.append(v)
			bones.append_array([i, 0, 0, 0])
			weights.append_array([1.0, 0.0, 0.0, 0.0])
	var arrays := []
	arrays.resize(Mesh.ARRAY_MAX)
	arrays[Mesh.ARRAY_VERTEX] = verts
	arrays[Mesh.ARRAY_BONES] = bones
	arrays[Mesh.ARRAY_WEIGHTS] = weights
	var mesh := ArrayMesh.new()
	mesh.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, arrays)
	var mi := MeshInstance3D.new()
	mi.mesh = mesh
	mi.skeleton = NodePath("..")
	return mi


func _random_pose() -> Array:
	var pos := PackedVector3Array()
	var rot := PackedVector4Array()
	var scl := PackedVector3Array()
	for i in BONES:
		pos.append(Vector3(rng.randf_range(-0.2, 0.2), rng.randf_range(0.0, 0.3), rng.randf_range(-0.2, 0.2)))
		var q := Quaternion(Vector3(rng.randf() - 0.5, rng.randf() - 0.5, rng.randf() - 0.5).normalized(), rng.randf_range(-PI, PI))
		rot.append(Vector4(q.x, q.y, q.z, q.w))
		scl.append(Vector3.ONE * rng.randf_range(0.8, 1.2))
	return [pos, rot, scl]


func _write_per_bone(skel: Skeleton3D, pose: Array, positions := true, rotations := true, scales := true) -> void:
	for i in BONES:
		if positions:
			skel.set_bone_pose_position(i, pose[0][i])
		if rotations:
			var v: Vector4 = pose[1][i]
			skel.set_bone_pose_rotation(i, Quaternion(v.x, v.y, v.z, v.w))
		if scales:
			skel.set_bone_pose_scale(i, pose[2][i])


func _same_globals(a: Skeleton3D, b: Skeleton3D) -> bool:
	for i in BONES:
		if a.get_bone_global_pose(i) != b.get_bone_global_pose(i):
			print("      bone %d: %s vs %s" % [i, a.get_bone_global_pose(i), b.get_bone_global_pose(i)])
			return false
	return true


# --- 1. set_bone_poses gives the same poses as per-bone writes -------------------------------------

func _test_bulk_poses() -> void:
	var a := _make_skeleton()
	var b = _make_skeleton() # Untyped: set_bone_poses is a Concept API.
	world.add_child(a)
	world.add_child(b)

	var pose := _random_pose()
	_write_per_bone(a, pose)
	b.set_bone_poses(pose[0], pose[1], pose[2])
	_check(_same_globals(a, b), "set_bone_poses == per-bone set_bone_pose_* (global poses, bit-exact)")

	# Partial writes: rotations only, then positions only.
	var pose2 := _random_pose()
	_write_per_bone(a, pose2, false, true, false)
	b.set_bone_poses(PackedVector3Array(), pose2[1])
	_check(_same_globals(a, b), "set_bone_poses(rotations only) == per-bone rotations")
	_write_per_bone(a, pose2, true, false, false)
	b.set_bone_poses(pose2[0])
	_check(_same_globals(a, b), "set_bone_poses(positions only) == per-bone positions")

	# Disabled bones and show_rest_only must behave the same as with per-bone writes.
	a.set_bone_enabled(3, false)
	b.set_bone_enabled(3, false)
	var pose3 := _random_pose()
	_write_per_bone(a, pose3)
	b.set_bone_poses(pose3[0], pose3[1], pose3[2])
	_check(_same_globals(a, b), "set_bone_poses with a disabled bone")
	a.show_rest_only = true
	b.show_rest_only = true
	_check(_same_globals(a, b), "set_bone_poses with show_rest_only")
	a.show_rest_only = false
	b.show_rest_only = false

	# A wrong size is refused and changes nothing.
	var before: Transform3D = b.get_bone_global_pose(BONES - 1)
	var short := PackedVector3Array([Vector3(9, 9, 9)])
	print("      (an error about set_bone_poses sizes is expected next)")
	b.set_bone_poses(short)
	_check(b.get_bone_global_pose(BONES - 1) == before, "set_bone_poses refuses a wrong-sized array")

	# Same skeleton_updated signal count: one per update either way.
	var counts := [0, 0]
	a.skeleton_updated.connect(func() -> void: counts[0] += 1)
	b.skeleton_updated.connect(func() -> void: counts[1] += 1)
	var pose4 := _random_pose()
	_write_per_bone(a, pose4)
	b.set_bone_poses(pose4[0], pose4[1], pose4[2])
	await process_frame
	await process_frame
	_check(counts[0] == 1 and counts[1] == 1, "skeleton_updated fires once per update for both (%d, %d)" % counts)

	a.queue_free()
	b.queue_free()


# --- 2. skeleton_set_transforms, directly and through Skeleton3D's skin update ----------------------

func _pack(xforms: Array) -> PackedFloat32Array:
	var out := PackedFloat32Array()
	for t: Transform3D in xforms:
		out.append_array([t.basis.x.x, t.basis.y.x, t.basis.z.x, t.origin.x,
				t.basis.x.y, t.basis.y.y, t.basis.z.y, t.origin.y,
				t.basis.x.z, t.basis.y.z, t.basis.z.z, t.origin.z])
	return out


func _test_skeleton_set_transforms() -> void:
	var rs = RenderingServer # Untyped: Concept APIs.
	var sk: RID = rs.skeleton_create()
	rs.skeleton_allocate_data(sk, BONES)
	var xforms := []
	for i in BONES:
		xforms.append(Transform3D(Basis(Vector3(1, 2, 3).normalized(), 0.1 * i).scaled(Vector3(1, 1.5, 0.5)), Vector3(i, -i, 0.5 * i)))
	rs.skeleton_set_transforms(sk, _pack(xforms))
	var ok := true
	for i in BONES:
		if not rs.skeleton_bone_get_transform(sk, i).is_equal_approx(xforms[i]):
			ok = false
			print("      bone %d: %s vs %s" % [i, rs.skeleton_bone_get_transform(sk, i), xforms[i]])
	_check(ok, "skeleton_set_transforms round-trips through skeleton_bone_get_transform")

	print("      (an error about the transforms array size is expected next)")
	rs.skeleton_set_transforms(sk, PackedFloat32Array([1.0, 2.0]))
	_check(rs.skeleton_bone_get_transform(sk, 0).is_equal_approx(xforms[0]), "skeleton_set_transforms refuses a wrong-sized array")
	rs.free_rid(sk)

	# Skeleton3D's own skin upload (now one skeleton_set_transforms per skin): what the server holds
	# must be global_pose * bind_pose, for a full skin and for a named subset skin.
	var skel = _make_skeleton() # Untyped: set_bone_poses is a Concept API.
	world.add_child(skel)
	var mi := _make_skinned_mesh(skel)
	skel.add_child(mi)
	var subset := Skin.new()
	for j in 5:
		subset.add_named_bind("b%d" % (j * 4 + 1), Transform3D(Basis(), Vector3(0.1 * j, 0, 0)))
	var mi2 := _make_skinned_mesh(skel)
	mi2.skin = subset
	skel.add_child(mi2)
	var pose := _random_pose()
	skel.set_bone_poses(pose[0], pose[1], pose[2])
	await process_frame
	await process_frame

	for entry in [[mi, "full skin"], [mi2, "named subset skin"]]:
		var m: MeshInstance3D = entry[0]
		var skin_ref: SkinReference = m.get_skin_reference()
		if skin_ref == null:
			_check(false, "Skeleton3D skin upload (%s): no skin reference" % entry[1])
			continue
		var skin := skin_ref.get_skin()
		var srid := skin_ref.get_skeleton()
		var good: bool = rs.skeleton_get_bone_count(srid) == skin.get_bind_count()
		for i in skin.get_bind_count():
			var bone: int = skel.find_bone(skin.get_bind_name(i)) if skin.get_bind_name(i) != &"" else skin.get_bind_bone(i)
			var want: Transform3D = skel.get_bone_global_pose(bone) * skin.get_bind_pose(i)
			var got: Transform3D = rs.skeleton_bone_get_transform(srid, i)
			if not got.is_equal_approx(want):
				good = false
				print("      bind %d: %s vs %s" % [i, got, want])
		_check(good, "Skeleton3D skin upload matches global_pose * bind_pose (%s)" % entry[1])
	skel.queue_free()


# --- 3. timing: 100 skeletons x 20 bones ------------------------------------------------------------

func _test_timing() -> void:
	var skels := []
	for s in SKELETONS:
		var skel := _make_skeleton()
		skel.position = Vector3((s % 10) - 5, 0, -20 - s / 10.0)
		world.add_child(skel)
		skel.add_child(_make_skinned_mesh(skel))
		skels.append(skel)
	await process_frame
	var poses := []
	for f in 4:
		poses.append(_random_pose())

	# Script writes + the skeleton update (which uploads the skin), per-bone vs set_bone_poses.
	var t0 := Time.get_ticks_usec()
	for f in TIMING_FRAMES:
		var pose: Array = poses[f % poses.size()]
		for skel: Skeleton3D in skels:
			_write_per_bone(skel, pose)
			skel.notification(Skeleton3D.NOTIFICATION_UPDATE_SKELETON)
	var per_bone_us := Time.get_ticks_usec() - t0

	t0 = Time.get_ticks_usec()
	for f in TIMING_FRAMES:
		var pose: Array = poses[f % poses.size()]
		for skel in skels:
			skel.set_bone_poses(pose[0], pose[1], pose[2])
			skel.notification(Skeleton3D.NOTIFICATION_UPDATE_SKELETON)
	var bulk_us := Time.get_ticks_usec() - t0
	print("TIME  writes+update, %d skeletons x %d bones, per frame: per-bone %.3f ms, set_bone_poses %.3f ms (%.1fx)" % [
			SKELETONS, BONES, per_bone_us / 1000.0 / TIMING_FRAMES, bulk_us / 1000.0 / TIMING_FRAMES,
			float(per_bone_us) / max(bulk_us, 1)])

	# The render server upload alone, per-bone vs one call per skeleton.
	var rs = RenderingServer
	var rids := []
	for skel: Skeleton3D in skels:
		var r: RID = rs.skeleton_create()
		rs.skeleton_allocate_data(r, BONES)
		rids.append(r)
	var xforms := []
	for i in BONES:
		xforms.append(Transform3D(Basis(Vector3.UP, 0.1 * i), Vector3(0, 0.1 * i, 0)))
	var packed := _pack(xforms)
	t0 = Time.get_ticks_usec()
	for f in TIMING_FRAMES:
		for r: RID in rids:
			for i in BONES:
				rs.skeleton_bone_set_transform(r, i, xforms[i])
	var rs_per_bone_us := Time.get_ticks_usec() - t0
	t0 = Time.get_ticks_usec()
	for f in TIMING_FRAMES:
		for r: RID in rids:
			rs.skeleton_set_transforms(r, packed)
	var rs_bulk_us := Time.get_ticks_usec() - t0
	print("TIME  RenderingServer upload, %d skeletons x %d bones, per frame: per-bone %.3f ms, skeleton_set_transforms %.3f ms (%.1fx)" % [
			SKELETONS, BONES, rs_per_bone_us / 1000.0 / TIMING_FRAMES, rs_bulk_us / 1000.0 / TIMING_FRAMES,
			float(rs_per_bone_us) / max(rs_bulk_us, 1)])
	var same := true
	for r: RID in rids:
		for i in BONES:
			if not rs.skeleton_bone_get_transform(r, i).is_equal_approx(xforms[i]):
				same = false
		rs.free_rid(r)
	_check(same, "bulk and per-bone RenderingServer uploads leave the same transforms")
	# Rendering a few frames with 100 animated skinned skeletons must not error or crash.
	await _frames(3)
	for skel: Skeleton3D in skels:
		skel.queue_free()
	await process_frame


# --- 4. shadow_max_distance and visibility_feedback properties ----------------------------------------

func _test_properties() -> void:
	var box = MeshInstance3D.new() # Untyped: Concept members.
	box.mesh = BoxMesh.new()
	world.add_child(box)
	_check(is_equal_approx(box.shadow_max_distance, 0.0), "shadow_max_distance defaults to 0 (stock)")
	box.shadow_max_distance = 25.0
	_check(is_equal_approx(box.shadow_max_distance, 25.0), "shadow_max_distance round-trips (25)")
	box.set("shadow_max_distance", 7.5)
	_check(is_equal_approx(box.get("shadow_max_distance"), 7.5), "shadow_max_distance round-trips through set()/get()")
	box.shadow_max_distance = -3.0
	_check(is_equal_approx(box.shadow_max_distance, 0.0), "negative shadow_max_distance clamps to 0")
	_check(box.visibility_feedback == false, "visibility_feedback defaults to false")
	box.visibility_feedback = true
	_check(box.visibility_feedback == true, "visibility_feedback round-trips")
	box.visibility_feedback = false
	var stored := false
	for p in box.get_property_list():
		if p.name in ["shadow_max_distance", "visibility_feedback"] and (p.usage & PROPERTY_USAGE_STORAGE):
			stored = true
	_check(not stored, "the new properties are never saved to scenes (stock 4.8 round-trip)")
	box.queue_free()


# --- 5. visibility feedback ----------------------------------------------------------------------------

func _test_visibility(camera: Camera3D) -> void:
	if DisplayServer.get_name() == "headless":
		print("SKIP  visibility feedback (headless has no culler; run windowed or with --offscreen)")
		return
	var front = MeshInstance3D.new()
	front.mesh = BoxMesh.new()
	front.position = Vector3(0, 1.5, -6)
	var back = MeshInstance3D.new()
	back.mesh = BoxMesh.new()
	back.position = Vector3(0, 1.5, 6)
	var untracked = MeshInstance3D.new()
	untracked.mesh = BoxMesh.new()
	untracked.position = Vector3(1.5, 1.5, -6)
	world.add_child(front)
	world.add_child(back)
	world.add_child(untracked)
	front.visibility_feedback = true
	back.visibility_feedback = true
	camera.rotation = Vector3.ZERO
	await _frames(4)

	var rs = RenderingServer
	_check(rs.get_last_cull_frame() >= 0, "get_last_cull_frame advances (%d)" % rs.get_last_cull_frame())
	_check(front.get_last_visible_frame() >= 0 and front.is_visible_on_screen(), "instance in front of the camera is visible (frame %d)" % front.get_last_visible_frame())
	_check(back.get_last_visible_frame() == -1 and not back.is_visible_on_screen(3), "instance behind the camera is not visible (%d)" % back.get_last_visible_frame())
	_check(rs.instance_get_last_visible_frame(untracked.get_instance()) == -1, "an instance that didn't opt in reports -1")

	camera.rotation = Vector3(0, PI, 0)
	await _frames(4)
	var front_last: int = front.get_last_visible_frame()
	_check(back.is_visible_on_screen(), "after turning around, the instance behind is visible")
	_check(front_last >= 0 and not front.is_visible_on_screen(1), "after turning around, the front one is not (last %d, now %d)" % [front_last, rs.get_last_cull_frame()])

	front.visibility_feedback = false
	_check(front.get_last_visible_frame() == -1, "turning feedback off forgets the frame")
	var rid: RID = back.get_instance()
	back.queue_free()
	await _frames(2)
	_check(rs.instance_get_last_visible_frame(rid) == -1, "a freed instance reports -1 (no crash)")
	camera.rotation = Vector3.ZERO
	front.queue_free()
	untracked.queue_free()
	await process_frame


# --- 6. shadow_max_distance drops far casters from the shadow pass ------------------------------------

func _test_shadow_distance(camera: Camera3D) -> void:
	if DisplayServer.get_name() == "headless":
		print("SKIP  shadow_max_distance render check (headless)")
		return
	var sun := DirectionalLight3D.new()
	sun.shadow_enabled = true
	sun.rotation = Vector3(-1.0, 0.4, 0)
	world.add_child(sun)
	var omni := OmniLight3D.new()
	omni.shadow_enabled = true
	omni.omni_range = 30.0
	omni.position = Vector3(0, 3, -28)
	world.add_child(omni)
	var spot := SpotLight3D.new()
	spot.shadow_enabled = true
	spot.spot_range = 40.0
	spot.position = Vector3(0, 10, -28)
	spot.rotation = Vector3(-PI / 2, 0, 0)
	world.add_child(spot)
	var plane := PlaneMesh.new()
	plane.size = Vector2(80, 80)
	var floor_mesh := MeshInstance3D.new()
	floor_mesh.mesh = plane
	floor_mesh.position = Vector3(0, 0, -30)
	world.add_child(floor_mesh)
	var far := []
	for i in 10:
		var box = MeshInstance3D.new()
		box.mesh = BoxMesh.new()
		box.position = Vector3(i * 2 - 9, 0.5, -30)
		world.add_child(box)
		far.append(box)
	camera.rotation = Vector3.ZERO
	await _frames(5)
	var vp := root.get_viewport()
	var before := vp.get_render_info(Viewport.RENDER_INFO_TYPE_SHADOW, Viewport.RENDER_INFO_OBJECTS_IN_FRAME)
	for box in far:
		box.shadow_max_distance = 10.0
	await _frames(5)
	var after := vp.get_render_info(Viewport.RENDER_INFO_TYPE_SHADOW, Viewport.RENDER_INFO_OBJECTS_IN_FRAME)
	if before == 0:
		print("SKIP  shadow_max_distance render check: this renderer reports no shadow objects")
	else:
		_check(after < before, "far casters leave the shadow passes (shadow objects %d -> %d)" % [before, after])
	for box in far:
		box.shadow_max_distance = 0.0
	await _frames(5)
	var restored := vp.get_render_info(Viewport.RENDER_INFO_TYPE_SHADOW, Viewport.RENDER_INFO_OBJECTS_IN_FRAME)
	if before != 0:
		_check(restored == before, "shadow_max_distance = 0 restores stock shadow casting (%d)" % restored)
	for n in far + [sun, omni, spot, floor_mesh]:
		n.queue_free()
	await process_frame
