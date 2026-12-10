# Concept Engine micro test: VertexAnimationBaker (vertex animation textures for MultiMesh crowds).
#
#   godot --path tests/concept --script res://crowd_vat_test.gd --offscreen
#   godot --path tests/concept --script res://crowd_vat_test.gd --headless   (bake checks only)
#
# Bakes 4 poses of a small 3-bone mesh (one 4-weight and one 8-weight surface) and compares the baked
# positions and normals with a GDScript CPU reference skinned from the bone global poses and bind poses.
# With a real renderer it also checks that the generated shader compiles (its uniforms are listed only when
# it parsed) and draws a 500-instance MultiMesh with it for a few frames.
#
# Prints one PASS/FAIL line per check and "RESULT: PASS"/"RESULT: FAIL", and exits 0 when everything passed,
# 1 otherwise. A shader compile error is also printed by the engine on stderr, so the runner must check that
# stderr is empty, except between the "--- expected errors begin ---" and "--- expected errors end ---"
# lines (printed on both stdout and stderr), where the input validation tests make the engine print errors on
# purpose. The new class is called through ClassDB so this script still parses on stock Godot and fails with
# a clear message there.
extends SceneTree

# Texel addressing divides vertex indices by the texture width on purpose.
@warning_ignore_start("integer_division")

const FLOAT := 0 # VertexAnimationBaker.TEXTURE_FORMAT_FLOAT
const HALF := 1 # VertexAnimationBaker.TEXTURE_FORMAT_HALF
const F_NORMALS := 1
const F_TANGENTS := 2
const F_NORMAL_MAP := 4
const F_ALPHA_SCISSOR := 8
const FRAMES := 4
const TOL := 1e-4
const NORMAL_TOL := 2e-3 # Normals are stored as half floats.
const HALF_TOL := 4e-3 # Half float spacing is about 0.002 at 4 units from the origin.
const INSTANCES := 500

var failures := 0
var checks := 0


func _initialize() -> void:
	# The root isn't inside the tree during _initialize(), so nodes added now can't be posed: start on the first frame.
	process_frame.connect(_run, CONNECT_ONE_SHOT)


func _check(ok: bool, what: String) -> void:
	checks += 1
	if ok:
		print("PASS  ", what)
	else:
		failures += 1
		print("FAIL  ", what)


func _vab(method: String, args: Array) -> Variant:
	return Callable(ClassDB, "class_call_static").callv(["VertexAnimationBaker", method] + args)


func _expect_errors(begin: bool) -> void:
	var line := "--- expected errors begin ---" if begin else "--- expected errors end ---"
	print(line)
	printerr(line)


func _run() -> void:
	print("crowd_vat_test: renderer %s, display %s" % [RenderingServer.get_current_rendering_method(), DisplayServer.get_name()])
	if not ClassDB.class_exists("VertexAnimationBaker"):
		print("FAIL  this engine lacks the Concept class VertexAnimationBaker")
		print("RESULT: FAIL")
		quit(1)
		return

	var skel := _make_skeleton()
	root.add_child(skel)
	var mesh := _make_mesh()

	# Global rests give the default skin (what MeshInstance3D uses without a Skin), computed independently here.
	var inv_rest := []
	for b in skel.get_bone_count():
		inv_rest.append(skel.get_bone_global_rest(b).affine_inverse())

	# Pose the skeleton 4 times and record both the packed poses and the global poses for the reference.
	var packed_poses := [] # Array of PackedFloat32Array
	var xform_poses := [] # Array of Array[Transform3D]
	var globals := [] # Per frame: Array of Transform3D (global pose per bone)
	var flat := PackedFloat32Array()
	for f in FRAMES:
		skel.set_bone_pose_position(0, Vector3(0.1 * f, 0.05 * f, 0.0))
		skel.set_bone_pose_rotation(0, Quaternion(Vector3.UP, 0.3 * f))
		skel.set_bone_pose_rotation(1, Quaternion(Vector3(0, 0, 1), 0.4 * f))
		skel.set_bone_pose_rotation(2, Quaternion(Vector3(1, 0, 0), -0.5 * f))
		skel.set_bone_pose_scale(2, Vector3.ONE * (1.0 + 0.1 * f))
		var pose: PackedFloat32Array = _vab("capture_skeleton_pose", [skel])
		packed_poses.append(pose)
		flat.append_array(pose)
		var g := []
		for b in skel.get_bone_count():
			g.append(skel.get_bone_global_pose(b))
		globals.append(g)
		xform_poses.append(g.duplicate())
	_check(flat.size() == FRAMES * skel.get_bone_count() * 12, "capture_skeleton_pose returns 12 floats per bone")

	# 1. Default skin (skin = null -> create_skin_from_rest_transforms), float positions, normals and tangents.
	var res: Dictionary = _vab("bake_from_skeleton", [mesh, null, skel, packed_poses, FLOAT, true, true, 4096])
	_check(not res.is_empty(), "bake_from_skeleton with the default skin succeeds")
	if res.is_empty():
		_finish()
		return
	var total := 0
	for s in mesh.get_surface_count():
		total += (mesh.surface_get_arrays(s)[Mesh.ARRAY_VERTEX] as PackedVector3Array).size()
	var n0 := (mesh.surface_get_arrays(0)[Mesh.ARRAY_VERTEX] as PackedVector3Array).size()
	_check(res.frame_count == FRAMES and res.vertex_count == total and res.texture_width == total and res.rows_per_frame == 1 and res.texture_height == FRAMES,
			"layout: %d frames, %d vertices, width %d, %d row(s) per frame" % [res.frame_count, res.vertex_count, res.texture_width, res.rows_per_frame])
	_check(res.surface_vertex_offsets == PackedInt32Array([0, n0]) and res.surface_vertex_counts == PackedInt32Array([n0, total - n0]), "per-surface vertex offsets and counts")
	_check((res.position_texture as ImageTexture).get_image().get_format() == Image.FORMAT_RGBAF, "default position format is RGBAF")
	var binds_default := [0, 1, 2]
	var err := _compare(res, mesh, globals, binds_default, inv_rest, true)
	_check(err.x < TOL, "default skin: positions match the CPU reference (max error %.6f)" % err.x)
	_check(err.y < NORMAL_TOL, "default skin: normals match the CPU reference (max error %.6f)" % err.y)
	_check(err.z < NORMAL_TOL, "default skin: tangents match the CPU reference (max error %.6f)" % err.z)
	_check(_aabb_contains_all(res), "the AABB covers every baked position")

	# 2. Poses given as Arrays of Transform3D produce the same texture.
	var res_x: Dictionary = _vab("bake_from_skeleton", [mesh, null, skel, xform_poses, FLOAT, true, false, 4096])
	_check(not res_x.is_empty() and (res_x.position_texture as ImageTexture).get_image().get_data() == (res.position_texture as ImageTexture).get_image().get_data(),
			"Transform3D pose arrays bake the same positions as packed poses")

	# 3. Explicit named Skin with reordered binds through the raw API, and a narrow texture so rows wrap.
	var skin := Skin.new()
	skin.add_named_bind("tip", inv_rest[2])
	skin.add_named_bind("root", inv_rest[0])
	skin.add_named_bind("mid", inv_rest[1])
	var names := PackedStringArray(["root", "mid", "tip"])
	var res_named: Dictionary = _vab("bake", [mesh, skin, 3, flat, FLOAT, true, false, 7, names])
	_check(not res_named.is_empty() and res_named.texture_width == 7 and res_named.rows_per_frame == ceili(total / 7.0),
			"named skin bake wraps rows (width 7, %d rows per frame)" % (res_named.get("rows_per_frame", 0)))
	if not res_named.is_empty():
		var e2 := _compare(res_named, mesh, globals, [2, 0, 1], [inv_rest[2], inv_rest[0], inv_rest[1]], false)
		_check(e2.x < TOL, "named skin, wrapped rows: positions match the CPU reference (max error %.6f)" % e2.x)

	# 4. Half-float positions.
	var res_half: Dictionary = _vab("bake_from_skeleton", [mesh, null, skel, packed_poses, HALF, false, false, 4096])
	_check(not res_half.is_empty() and (res_half.position_texture as ImageTexture).get_image().get_format() == Image.FORMAT_RGBAH and res_half.normal_texture == null,
			"half bake uses RGBAH and skips normals when asked")
	if not res_half.is_empty():
		var e3 := _compare(res_half, mesh, globals, binds_default, inv_rest, false)
		_check(e3.x < HALF_TOL, "half positions match the CPU reference (max error %.6f)" % e3.x)

	# 5. Input validation: each of these must fail with an error and an empty result, not crash.
	_expect_errors(true)
	var bad_size: Dictionary = _vab("bake", [mesh, null, 3, PackedFloat32Array([1.0, 2.0, 3.0]), FLOAT, true, false, 4096, PackedStringArray()])
	var no_bones: Dictionary = _vab("bake", [BoxMesh.new(), null, 3, flat, FLOAT, true, false, 4096, PackedStringArray()])
	var many := PackedFloat32Array()
	for i in 300: # 300 frames x 72 rows (width 1) is taller than 16384
		many.append_array(packed_poses[0])
	var too_tall: Dictionary = _vab("bake", [mesh, null, 3, many, FLOAT, true, false, 1, PackedStringArray()])
	var no_names: Dictionary = _vab("bake", [mesh, skin, 3, flat, FLOAT, true, false, 4096, PackedStringArray()])
	_expect_errors(false)
	_check(bad_size.is_empty(), "a pose array that is not a multiple of bone_count * 12 is rejected")
	_check(no_bones.is_empty(), "a mesh without bone weights is rejected")
	_check(too_tall.is_empty(), "too many frames for the maximum texture height is rejected")
	_check(no_names.is_empty(), "a named skin without bone names is rejected")

	# 6. Shader generation and rendering need a real renderer.
	var rendering_method := RenderingServer.get_current_rendering_method()
	if DisplayServer.get_name() == "headless" or rendering_method == "dummy" or rendering_method.is_empty():
		print("SKIP  shader compile and MultiMesh render checks (no renderer; run with --offscreen)")
	else:
		await _test_render(mesh, res)

	_finish()


func _finish() -> void:
	print("crowd_vat_test: %d checks, %d failed" % [checks, failures])
	print("crowd_vat_test: done (runner: stderr must be empty outside the expected-errors markers)")
	print("RESULT: ", "PASS" if failures == 0 else "FAIL")
	quit(0 if failures == 0 else 1)


# --- scene building ---------------------------------------------------------------------------------

func _make_skeleton() -> Skeleton3D:
	var skel := Skeleton3D.new()
	skel.add_bone("root")
	skel.add_bone("mid")
	skel.add_bone("tip")
	skel.set_bone_parent(1, 0)
	skel.set_bone_parent(2, 1)
	skel.set_bone_rest(0, Transform3D())
	skel.set_bone_rest(1, Transform3D(Basis(), Vector3(0, 1, 0)))
	skel.set_bone_rest(2, Transform3D(Basis(), Vector3(0, 1, 0)))
	skel.reset_bone_poses()
	return skel


# Weights for a vertex at height y on the root (0) -> mid (1) -> tip (2) chain.
func _chain_weights(y: float, count: int) -> Array:
	var bones := PackedInt32Array()
	var weights := PackedFloat32Array()
	bones.resize(count)
	weights.resize(count)
	if count == 4:
		var b := clampi(int(floor(y)), 0, 2)
		var t := clampf(y - b, 0.0, 1.0)
		if b < 2:
			bones[0] = b
			bones[1] = b + 1
			weights[0] = 1.0 - t
			weights[1] = t
		else:
			bones[0] = 2
			weights[0] = 1.0
	else:
		# 8-weight surface: spread over all three bones, the tip weight growing with height.
		var t := clampf(y / 3.0, 0.0, 1.0)
		bones[0] = 0
		bones[1] = 1
		bones[2] = 2
		weights[0] = 0.5 * (1.0 - t)
		weights[1] = 0.5
		weights[2] = 0.5 * t
	return [bones, weights]


func _add_strip(st: SurfaceTool, x0: float, weight_count: int) -> void:
	var rows := 7
	for r in rows - 1:
		var y0 := r * 0.5
		var y1 := (r + 1) * 0.5
		var quad := [Vector3(x0 - 0.3, y0, 0.1 * r), Vector3(x0 + 0.3, y0, 0.0), Vector3(x0 + 0.3, y1, 0.0),
				Vector3(x0 - 0.3, y0, 0.1 * r), Vector3(x0 + 0.3, y1, 0.0), Vector3(x0 - 0.3, y1, 0.1 * (r + 1))]
		for v: Vector3 in quad:
			var bw := _chain_weights(v.y, weight_count)
			st.set_normal(Vector3(0.2, 0.1, 1.0).normalized())
			st.set_tangent(Plane(1, 0, 0, -1 if r % 2 == 0 else 1))
			st.set_uv(Vector2(v.x, v.y))
			st.set_bones(bw[0])
			st.set_weights(bw[1])
			st.add_vertex(v)


func _make_mesh() -> ArrayMesh:
	var mesh := ArrayMesh.new()
	var st := SurfaceTool.new()
	st.set_skin_weight_count(SurfaceTool.SKIN_4_WEIGHTS) # Must come before begin().
	st.begin(Mesh.PRIMITIVE_TRIANGLES)
	_add_strip(st, 0.0, 4)
	st.commit(mesh)
	# 8 weights: SurfaceTool drops 8-weight bone data (stock 4.8 too), so build that surface's arrays directly.
	st = SurfaceTool.new()
	st.begin(Mesh.PRIMITIVE_TRIANGLES)
	_add_strip(st, 1.5, 4)
	var arrays := st.commit_to_arrays()
	var verts: PackedVector3Array = arrays[Mesh.ARRAY_VERTEX]
	var bones := PackedInt32Array()
	var weights := PackedFloat32Array()
	for v in verts:
		var bw := _chain_weights(v.y, 8)
		bones.append_array(bw[0])
		weights.append_array(bw[1])
	arrays[Mesh.ARRAY_BONES] = bones
	arrays[Mesh.ARRAY_WEIGHTS] = weights
	mesh.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, arrays, [], {}, Mesh.ARRAY_FLAG_USE_8_BONE_WEIGHTS)
	return mesh


# --- CPU reference -----------------------------------------------------------------------------------

# Returns the max position / normal / tangent error over every vertex of every frame. The reference uses the
# arrays read back from the mesh (bone weights are stored as 16-bit unorm, so they differ slightly from the
# ones given to SurfaceTool) and sums the weighted bone-transformed vertices, which equals the GPU's weighted
# matrix sum.
func _compare(res: Dictionary, mesh: ArrayMesh, globals: Array, bind_bone: Array, bind_pose: Array, with_normals: bool) -> Vector3:
	var pos_img: Image = (res.position_texture as ImageTexture).get_image()
	var nrm_img: Image = (res.normal_texture as ImageTexture).get_image() if with_normals and res.normal_texture != null else null
	var tan_img: Image = (res.tangent_texture as ImageTexture).get_image() if with_normals and res.tangent_texture != null else null
	var width: int = res.texture_width
	var rows: int = res.rows_per_frame
	var offsets: PackedInt32Array = res.surface_vertex_offsets
	var max_pos := 0.0
	var max_nrm := 0.0
	var max_tan := 0.0
	if with_normals and (nrm_img == null or tan_img == null):
		max_nrm = INF
		max_tan = INF
	for s in mesh.get_surface_count():
		var arrays := mesh.surface_get_arrays(s)
		var verts: PackedVector3Array = arrays[Mesh.ARRAY_VERTEX]
		var normals: PackedVector3Array = arrays[Mesh.ARRAY_NORMAL]
		var tangents: PackedFloat32Array = arrays[Mesh.ARRAY_TANGENT]
		var bones: PackedInt32Array = arrays[Mesh.ARRAY_BONES]
		var weights: PackedFloat32Array = arrays[Mesh.ARRAY_WEIGHTS]
		var per := bones.size() / verts.size()
		for f in globals.size():
			var skin_xf := []
			for b in bind_bone.size():
				skin_xf.append((globals[f][bind_bone[b]] as Transform3D) * (bind_pose[b] as Transform3D))
			for i in verts.size():
				var p := Vector3.ZERO
				var n := Vector3.ZERO
				var t := Vector3.ZERO
				var tan_src := Vector3(tangents[i * 4], tangents[i * 4 + 1], tangents[i * 4 + 2])
				for k in per:
					var w := weights[i * per + k]
					if w == 0.0:
						continue
					var xf: Transform3D = skin_xf[bones[i * per + k]]
					p += (xf * verts[i]) * w
					n += (xf.basis * normals[i]) * w
					t += (xf.basis * tan_src) * w
				var g := offsets[s] + i
				var x := g % width
				var y := f * rows + g / width
				var c := pos_img.get_pixel(x, y)
				max_pos = maxf(max_pos, Vector3(c.r, c.g, c.b).distance_to(p))
				if nrm_img != null:
					var cn := nrm_img.get_pixel(x, y)
					max_nrm = maxf(max_nrm, Vector3(cn.r, cn.g, cn.b).distance_to(n.normalized()))
				if tan_img != null:
					var ct := tan_img.get_pixel(x, y)
					max_tan = maxf(max_tan, Vector3(ct.r, ct.g, ct.b).distance_to(t.normalized()))
					if signf(ct.a) != signf(tangents[i * 4 + 3]):
						max_tan = INF
	return Vector3(max_pos, max_nrm, max_tan)


func _aabb_contains_all(res: Dictionary) -> bool:
	var img: Image = (res.position_texture as ImageTexture).get_image()
	var aabb: AABB = res.aabb
	var width: int = res.texture_width
	var rows: int = res.rows_per_frame
	for f in res.frame_count:
		for g in res.vertex_count:
			var c := img.get_pixel(g % width, f * rows + g / width)
			if not aabb.has_point(Vector3(c.r, c.g, c.b)):
				return false
	return true


# --- shader and rendering ----------------------------------------------------------------------------

func _test_render(mesh: ArrayMesh, res: Dictionary) -> void:
	for features in [F_NORMALS, 0, F_NORMALS | F_TANGENTS | F_NORMAL_MAP | F_ALPHA_SCISSOR, F_NORMAL_MAP | F_ALPHA_SCISSOR]:
		var shader := Shader.new()
		shader.code = _vab("get_shader_code", [features])
		var found := false
		for u: Dictionary in shader.get_shader_uniform_list():
			if u.name == "vat_position_texture":
				found = true
		_check(found, "generated shader compiles (features %d)" % features)

	var source := StandardMaterial3D.new()
	source.albedo_color = Color(0.8, 0.3, 0.2)
	source.roughness = 0.7
	var materials: Array = _vab("create_materials", [res, [source, source], F_NORMALS | F_TANGENTS])
	_check(materials.size() == mesh.get_surface_count() and materials[1] is ShaderMaterial, "create_materials returns one ShaderMaterial per surface")
	if materials.size() != mesh.get_surface_count():
		return
	_check(materials[1].get_shader_parameter("vat_vertex_offset") == res.surface_vertex_offsets[1] and materials[0].shader == materials[1].shader,
			"surface materials share one shader and carry their vertex offsets")

	var crowd_mesh: ArrayMesh = mesh.duplicate()
	for s in crowd_mesh.get_surface_count():
		crowd_mesh.surface_set_material(s, materials[s])
	crowd_mesh.custom_aabb = res.aabb

	var world := Node3D.new()
	root.add_child(world)
	var camera := Camera3D.new()
	camera.position = Vector3(0, 6, 18)
	world.add_child(camera)
	camera.look_at(Vector3(0, 0, -6))
	camera.make_current()
	var light := DirectionalLight3D.new()
	light.rotation = Vector3(-0.8, 0.4, 0)
	world.add_child(light)

	var mm := MultiMesh.new()
	mm.transform_format = MultiMesh.TRANSFORM_3D
	mm.use_custom_data = true
	mm.mesh = crowd_mesh
	mm.instance_count = INSTANCES
	var mmi := MultiMeshInstance3D.new()
	mmi.multimesh = mm
	world.add_child(mmi)

	var frame_count: int = res.frame_count
	for step in 10:
		for i in INSTANCES:
			mm.set_instance_transform(i, Transform3D(Basis(), Vector3((i % 25) - 12.0, 0.0, -float(i / 25) * 1.2)))
			var fp := fmod(step * 0.37 + i * 0.13, frame_count)
			var a := floorf(fp)
			mm.set_instance_custom_data(i, Color(a, fmod(a + 1.0, frame_count), fp - a, 0.0))
		await RenderingServer.frame_post_draw

	var img := root.get_texture().get_image()
	var drawn := 0
	if img != null and not img.is_empty():
		var clear := img.get_pixel(0, 0)
		for y in range(0, img.get_height(), 4):
			for x in range(0, img.get_width(), 4):
				if not img.get_pixel(x, y).is_equal_approx(clear):
					drawn += 1
	_check(drawn > 0, "a %d-instance VAT MultiMesh renders for 10 frames (%d sampled pixels drawn)" % [INSTANCES, drawn])
	world.queue_free()
