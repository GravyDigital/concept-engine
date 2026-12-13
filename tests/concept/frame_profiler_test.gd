# Concept Engine micro test: ConceptFrameProfiler (core/os/concept_frame_profiler.*). Headless:
#
#   godot --headless --path tests/concept --script res://frame_profiler_test.gd
#
# Builds SOLDIERS "soldiers", each a Node3D root with PARTS child Node3Ds that each hold a MeshInstance3D, moves every
# root each physics tick, and reads the profiler: first with physics interpolation off, then on. Checks that the
# counters match the work (every moved root reaches its whole branch; every visible mesh sends its transform), that
# the sections add up to no more than the whole tick, that nothing counts while it's off, and prints the breakdown.
# Exits 0 when every check passed, else 1.
extends SceneTree

const SOLDIERS := 100
const PARTS := 8
const TICKS := 60
const WARM := 3

var profiler: Object
var roots: Array[Node3D] = []
var ticks := 0
var phase := 0
var failed := 0
var t := 0.0


func check(ok: bool, what: String) -> void:
	print(("PASS " if ok else "FAIL ") + what)
	if not ok:
		failed += 1


func _initialize() -> void:
	if not Engine.has_singleton("ConceptFrameProfiler"):
		print("FAIL ConceptFrameProfiler is missing: run this on a Concept Engine build")
		quit(1)
		return
	profiler = Engine.get_singleton("ConceptFrameProfiler")
	check(not profiler.enabled, "off by default")
	var mesh := BoxMesh.new()
	for i in SOLDIERS:
		var r := Node3D.new()
		for j in PARTS:
			var part := Node3D.new()
			part.position = Vector3(0, j * 0.2, 0)
			var mi := MeshInstance3D.new()
			mi.mesh = mesh
			part.add_child(mi)
			r.add_child(part)
		root.add_child(r)
		roots.append(r)
	physics_interpolation = false


func _physics_process(delta: float) -> bool:
	t += delta
	_move()
	ticks += 1
	return false


# The profiler is read between physics ticks (process runs after them), so no tick is split across two reads. After
# each switch, WARM ticks are dropped: the first tick with interpolation on has nothing on its pump list yet.
func _process(_delta: float) -> bool:
	if phase == 0:
		if ticks < 2:
			return false
		var d: Dictionary = profiler.take()
		check(d.physics_frames == 0 and d.count.node3d_propagate == 0, "nothing counts while off")
		profiler.enabled = true
		_next(1)
	elif phase == 1 or phase == 3:
		if ticks < WARM:
			return false
		profiler.take()
		_next(phase + 1)
	elif phase == 2:
		if ticks < TICKS:
			return false
		var d: Dictionary = profiler.take()
		_report("interpolation off", d)
		var per_tick: float = float(d.count.node3d_propagate) / max(d.physics_frames, 1)
		check(per_tick >= SOLDIERS * (1 + 2 * PARTS), "propagate reaches every node of every moved soldier (%.0f/tick)" % per_tick)
		var vi: float = float(d.count.vi_set_transform) / max(d.physics_frames, 1)
		check(vi >= SOLDIERS * PARTS, "every mesh sends its transform (%.0f/tick)" % vi)
		check(d.count.vi_set_transform_fti == 0 and d.count.fti_tick_nodes == 0, "no interpolation work while it's off")
		physics_interpolation = true
		_next(3)
	elif phase == 4:
		if ticks < TICKS:
			return false
		var d: Dictionary = profiler.take()
		_report("interpolation on", d)
		var pumped: float = float(d.count.fti_tick_nodes) / max(d.physics_frames, 1)
		check(pumped >= SOLDIERS, "the interpolation pump touches every moved soldier (%.0f/tick)" % pumped)
		check(d.count.vi_set_transform == 0, "no direct mesh transforms while interpolating")
		check(d.count.fti_frame_nodes > 0, "frames interpolate nodes (%d frames)" % d.frames)
		profiler.enabled = false
		quit(0 if failed == 0 else 1)
	return false


func _next(p_phase: int) -> void:
	phase = p_phase
	ticks = 0


func _move() -> void:
	for i in roots.size():
		roots[i].position = Vector3(i * 2.0, 0, sin(t + i))
		roots[i].rotation.y = t


func _report(label: String, d: Dictionary) -> void:
	var frames: int = max(d.physics_frames, 1)
	print("-- %s: %d physics ticks, %d frames" % [label, d.physics_frames, d.frames])
	var parts := 0
	for section in d.usec:
		var us: int = d.usec[section]
		if section.begins_with("physics_") and section != "physics_total":
			parts += us
		print("   %-26s %8.3f ms/tick" % [section, us / 1000.0 / frames])
	for c in d.count:
		print("   %-26s %8.0f /tick" % [c, float(d.count[c]) / frames])
	check(d.physics_frames >= TICKS, "%s: physics ticks counted" % label)
	check(d.usec.physics_total > 0 and parts <= d.usec.physics_total, "%s: the parts fit in the whole tick" % label)
	check(d.frames > 0 and d.usec.frame_process > 0, "%s: frame process time counted" % label)
	check(d.usec.frame_render_wait <= d.usec.frame_render, "%s: the render wait fits in the render" % label)
