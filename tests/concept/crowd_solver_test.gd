# Concept Engine micro test: CrowdSolver (modules/crowd). Headless:
#
#   godot --headless --path tests/concept --script res://crowd_solver_test.gd
#
# Two copies of one crowd are stepped side by side for TICKS ticks: one by a GDScript reference (the horde tick
# CrowdSolver was ported from: grid, pairs, soft separation, pair push, the players' space, obstacles with sliding,
# bounds, pace), one by CrowdSolver. Each tick the bodies walk at the nearest player (the "brains", the same script
# for both), some die (live but not removed) and some are taken out (inactive), and an obstacle is added every
# 30 ticks. The two must agree exactly: the same pairs in the same order, the same separation, positions and pace bit
# for bit, and the same candidates() as a script bucket walk. Then both are timed on a bigger crowd.
# Prints one PASS/FAIL line per check and exits 0 when everything passed, else 1. The class is made through ClassDB,
# so the script still parses on stock Godot and fails there with a clear message.
extends SceneTree

const N := 900
const TICKS := 240
const DELTA := 1.0 / 60.0
const BOUNDS := 30.0
const SEP_R := 1.05
const PAIR_MARGIN := 0.2
const OBST_CELL := 4.0
const OBST_MARGIN := 0.9
const PUSH_SHARE := 0.4
const OBST_SLIDE := 0.9
const PLAYER_ROOM := 0.55
const PACE_EASE := 0.15
const PACE_MAX := 12.0
const NEIGHBOUR_KEYS := [0, 8191, 8192, 8193, 1]
const BENCH_N := 3000
const BENCH_TICKS := 60

var failures := 0
var checks := 0


class Crowd:
	var x := PackedFloat32Array()
	var z := PackedFloat32Array()
	var rad := PackedFloat32Array()
	var live := PackedByteArray()
	var active := PackedByteArray()
	var vx := PackedFloat32Array()
	var vz := PackedFloat32Array()
	var side := PackedFloat64Array()
	var pace := PackedFloat64Array()
	var obstacles := PackedVector3Array()

	func duplicate_crowd() -> Crowd:
		var c := Crowd.new()
		c.x = x.duplicate()
		c.z = z.duplicate()
		c.rad = rad.duplicate()
		c.live = live.duplicate()
		c.active = active.duplicate()
		c.vx = vx.duplicate()
		c.vz = vz.duplicate()
		c.side = side.duplicate()
		c.pace = pace.duplicate()
		c.obstacles = obstacles.duplicate()
		return c


# --- the GDScript reference (Horde's EnemyManager tick, its array math only) -----------------------------------------

var r_grid := {}
var r_pairs := PackedInt32Array()
var r_sx := PackedFloat32Array()
var r_sz := PackedFloat32Array()
var r_obst := {}
var r_pair_r := 1.25


static func _key(cx: int, cz: int) -> int:
	return (cx + 4096) * 8192 + (cz + 4096)


func ref_build(c: Crowd) -> void:
	var n := c.x.size()
	var max_r := 0.0
	for i in n:
		if c.live[i] and c.rad[i] > max_r:
			max_r = c.rad[i]
	r_pair_r = maxf(SEP_R, 2.0 * max_r * 0.9) + PAIR_MARGIN
	r_grid.clear()
	var inv_cell := 1.0 / r_pair_r
	for i in n:
		if c.live[i]:
			var k := _key(floori(c.x[i] * inv_cell), floori(c.z[i] * inv_cell))
			var b = r_grid.get(k)
			if b == null:
				r_grid[k] = [i]
			else:
				b.append(i)
	var sx := PackedFloat32Array()
	var sz := PackedFloat32Array()
	sx.resize(n)
	sz.resize(n)
	var pairs := PackedInt32Array()
	var sep_r2 := SEP_R * SEP_R
	var pair_r2 := r_pair_r * r_pair_r
	for key: int in r_grid:
		var a: Array = r_grid[key]
		var na := a.size()
		for cc in 5:
			var b: Array
			if cc == 0:
				b = a
			else:
				var got = r_grid.get(key + NEIGHBOUR_KEYS[cc])
				if got == null:
					continue
				b = got
			var nb := b.size()
			for ia in na:
				var i: int = a[ia]
				var pxi := c.x[i]
				var pzi := c.z[i]
				for jb in range(ia + 1 if cc == 0 else 0, nb):
					var j: int = b[jb]
					var dx := pxi - c.x[j]
					var dz := pzi - c.z[j]
					var l2 := dx * dx + dz * dz
					if l2 >= pair_r2:
						continue
					pairs.append(i)
					pairs.append(j)
					if l2 >= sep_r2:
						continue
					if l2 > 1e-8:
						var l := sqrt(l2)
						var k := (SEP_R - l) / (SEP_R * l)
						sx[i] += dx * k
						sz[i] += dz * k
						sx[j] -= dx * k
						sz[j] -= dz * k
					else:
						var jx := randf() - 0.5
						var jz := randf() - 0.5
						sx[i] += jx
						sz[i] += jz
						sx[j] -= jx
						sz[j] -= jz
	r_sx = sx
	r_sz = sz
	r_pairs = pairs


func ref_candidates(pos: Vector3, radius: float) -> PackedInt32Array:
	var out := PackedInt32Array()
	var inv_cell := 1.0 / r_pair_r
	for x in range(floori((pos.x - radius) * inv_cell), floori((pos.x + radius) * inv_cell) + 1):
		for z in range(floori((pos.z - radius) * inv_cell), floori((pos.z + radius) * inv_cell) + 1):
			var bucket = r_grid.get(_key(x, z))
			if bucket != null:
				for i: int in bucket:
					out.append(i)
	return out


func ref_set_obstacles(circles: PackedVector3Array) -> void:
	var tmp := {}
	for o in circles:
		var rr: float = o.z + OBST_MARGIN
		for x in range(floori((o.x - rr) / OBST_CELL), floori((o.x + rr) / OBST_CELL) + 1):
			for z in range(floori((o.y - rr) / OBST_CELL), floori((o.y + rr) / OBST_CELL) + 1):
				var k := _key(x, z)
				if not tmp.has(k):
					tmp[k] = []
				tmp[k].append(o)
	r_obst.clear()
	for k in tmp:
		r_obst[k] = PackedVector3Array(tmp[k])


# Returns [x (PackedFloat64Array), z, pace] like CrowdSolver.get_x/z/pace.
func ref_settle(c: Crowd, x0: PackedFloat32Array, z0: PackedFloat32Array, ppos: PackedVector3Array) -> Array:
	var n := c.x.size()
	var px_a := c.x.duplicate()
	var pz_a := c.z.duplicate()
	var m := r_pairs.size()
	var q := 0
	while q < m:
		var i := r_pairs[q]
		var j := r_pairs[q + 1]
		q += 2
		var dx := px_a[i] - px_a[j]
		var dz := pz_a[i] - pz_a[j]
		var min_d := (c.rad[i] + c.rad[j]) * 0.9
		var l2 := dx * dx + dz * dz
		if l2 < min_d * min_d and l2 > 1e-8:
			var l := sqrt(l2)
			var k := (min_d - l) * PUSH_SHARE / l
			px_a[i] += dx * k
			pz_a[i] += dz * k
			px_a[j] -= dx * k
			pz_a[j] -= dz * k
	var ox := PackedFloat64Array()
	var oz := PackedFloat64Array()
	ox.resize(n)
	oz.resize(n)
	var pace := c.pace.duplicate()
	var inv_dt := 1.0 / maxf(DELTA, 0.0001)
	for i in n:
		var px := px_a[i]
		var pz := pz_a[i]
		if not c.active[i]:
			ox[i] = px
			oz[i] = pz
			continue
		var r := c.rad[i]
		if c.live[i]:
			for k in ppos.size():
				var dx := px - ppos[k].x
				var dz := pz - ppos[k].z
				var l := sqrt(dx * dx + dz * dz)
				var min_p := PLAYER_ROOM + r
				if l < min_p and l > 0.0001:
					var f := (min_p - l) / l
					px += dx * f
					pz += dz * f
		var ob = r_obst.get(_key(floori(px / OBST_CELL), floori(pz / OBST_CELL)))
		if ob != null:
			for o: Vector3 in ob:
				var dx := px - o.x
				var dz := pz - o.y
				var min_d := o.z + r
				var l2 := dx * dx + dz * dz
				if l2 < min_d * min_d:
					var l := sqrt(l2)
					if l > 0.0001:
						var nx := dx / l
						var nz := dz / l
						px = o.x + nx * min_d
						pz = o.y + nz * min_d
						var into := -(c.vx[i] * nx + c.vz[i] * nz)
						if into > 0.0:
							var tx := -nz
							var tz := nx
							var lean := c.vx[i] * tx + c.vz[i] * tz
							var s: float = signf(lean) if absf(lean) > into * 0.15 else c.side[i]
							var slide := minf(into * DELTA, min_d - l + 0.02) * OBST_SLIDE
							px += tx * s * slide
							pz += tz * s * slide
					else:
						px = o.x + min_d
		px = clampf(px, -BOUNDS, BOUNDS)
		pz = clampf(pz, -BOUNDS, BOUNDS)
		ox[i] = px
		oz[i] = pz
		var dx := px - x0[i]
		var dz := pz - z0[i]
		pace[i] += (minf(sqrt(dx * dx + dz * dz) * inv_dt, PACE_MAX) - pace[i]) * PACE_EASE
	return [ox, oz, pace]


# --- the shared scenario -----------------------------------------------------------------------------------------------

func make_crowd(n: int, rng: RandomNumberGenerator) -> Crowd:
	var c := Crowd.new()
	c.x.resize(n)
	c.z.resize(n)
	c.rad.resize(n)
	c.live.resize(n)
	c.active.resize(n)
	c.vx.resize(n)
	c.vz.resize(n)
	c.side.resize(n)
	c.pace.resize(n)
	for i in n:
		c.x[i] = rng.randf_range(-BOUNDS - 2.0, BOUNDS + 2.0)   # some start outside, for the clamp
		c.z[i] = rng.randf_range(-BOUNDS - 2.0, BOUNDS + 2.0)
		c.rad[i] = rng.randf_range(0.3, 0.6)
		c.live[i] = 1
		c.active[i] = 1
		c.side[i] = 1.0 if rng.randf() < 0.5 else -1.0
		c.pace[i] = rng.randf_range(0.0, 3.0)
	for k in 24:
		c.obstacles.append(Vector3(rng.randf_range(-BOUNDS, BOUNDS), rng.randf_range(-BOUNDS, BOUNDS), rng.randf_range(0.4, 2.5)))
	return c


func players_at(t: int) -> PackedVector3Array:
	var a := t * 0.02
	return PackedVector3Array([Vector3(cos(a) * 6.0, 0.0, sin(a) * 6.0), Vector3(-8.0, 1.0, 3.0 + sin(a * 2.0))])


# The "brains": walk at the nearest player, faster when far, plus the crowd's soft separation. Same for both.
func step_brains(c: Crowd, sx: PackedFloat32Array, sz: PackedFloat32Array, ppos: PackedVector3Array) -> void:
	for i in c.x.size():
		if not c.active[i]:
			continue
		if not c.live[i]:
			c.vx[i] = 0.0
			c.vz[i] = 0.0
			continue
		var best := Vector3.ZERO
		var bd := INF
		for p in ppos:
			var d := (p.x - c.x[i]) * (p.x - c.x[i]) + (p.z - c.z[i]) * (p.z - c.z[i])
			if d < bd:
				bd = d
				best = p
		var to := Vector2(best.x - c.x[i], best.z - c.z[i])
		var v := to.normalized() * minf(3.5, 1.0 + to.length() * 0.2) + Vector2(sx[i], sz[i]) * 6.0
		c.vx[i] = v.x
		c.vz[i] = v.y
		c.x[i] += v.x * DELTA
		c.z[i] += v.y * DELTA


func events(c: Crowd, t: int, rng: RandomNumberGenerator) -> void:
	for k in 3:
		var i := rng.randi_range(0, c.x.size() - 1)
		if c.live[i]:
			c.live[i] = 0   # killed: still active (lies there, still kept out of obstacles), out of the grid
		elif c.active[i] and rng.randf() < 0.3:
			c.active[i] = 0   # taken out (pooled)
	if t % 30 == 0:
		c.obstacles.append(Vector3(rng.randf_range(-10.0, 10.0), rng.randf_range(-10.0, 10.0), rng.randf_range(0.5, 1.5)))


func _initialize() -> void:
	if not ClassDB.class_exists("CrowdSolver"):
		_check(false, "CrowdSolver present (this is not a Concept Engine build)")
		quit(1)
		return
	var solver: RefCounted = ClassDB.instantiate("CrowdSolver")
	solver.bounds = BOUNDS
	solver.push_share = PUSH_SHARE
	solver.obstacle_slide = OBST_SLIDE
	solver.player_room = PLAYER_ROOM
	solver.pace_ease = PACE_EASE
	solver.pace_max = PACE_MAX

	var rng := RandomNumberGenerator.new()
	rng.seed = 7
	var a := make_crowd(N, rng)
	var b := a.duplicate_crowd()
	var events_rng := RandomNumberGenerator.new()
	events_rng.seed = 11
	var obst_n := -1

	var pair_bad := 0
	var sep_bad := 0
	var pos_bad := 0
	var pace_bad := 0
	var cand_bad := 0
	var first := ""
	var pairs_total := 0
	var obst_hits := 0
	for t in TICKS:
		events(a, t, events_rng)
		b.live = a.live.duplicate()
		b.active = a.active.duplicate()
		b.obstacles = a.obstacles.duplicate()
		if obst_n != a.obstacles.size():
			obst_n = a.obstacles.size()
			ref_set_obstacles(a.obstacles)
			solver.set_obstacles(b.obstacles, OBST_CELL, OBST_MARGIN)
		var ppos := players_at(t)
		var x0a := a.x.duplicate()
		var z0a := a.z.duplicate()
		var x0b := b.x.duplicate()
		var z0b := b.z.duplicate()

		seed(1000 + t)
		ref_build(a)
		seed(1000 + t)
		solver.build(b.x, b.z, b.live, r_pair_r, SEP_R)
		pairs_total += r_pairs.size() / 2
		if solver.get_pairs() != r_pairs:
			pair_bad += 1
			if first == "":
				first = "tick %d: %d pairs vs %d" % [t, solver.get_pair_count(), r_pairs.size() / 2]
		var nsx: PackedFloat32Array = solver.get_separation_x()
		var nsz: PackedFloat32Array = solver.get_separation_z()
		if nsx != r_sx or nsz != r_sz:
			sep_bad += 1
			if first == "":
				first = "tick %d: separation differs" % t
		for q in 8:
			var at := Vector3(rng.randf_range(-BOUNDS, BOUNDS), 0.0, rng.randf_range(-BOUNDS, BOUNDS))
			var rr := rng.randf_range(0.5, 6.0) if q < 7 else 500.0   # the last is wider than the crowd
			var want := ref_candidates(at, rr)
			var got: PackedInt32Array = solver.candidates(at, rr)
			if got != want:
				cand_bad += 1
				if first == "":
					first = "tick %d: candidates(%s, %.1f) %d vs %d" % [t, at, rr, got.size(), want.size()]

		step_brains(a, r_sx, r_sz, ppos)
		step_brains(b, nsx, nsz, ppos)
		var res := ref_settle(a, x0a, z0a, ppos)
		solver.settle(b.x, b.z, b.rad, b.live, b.active, b.vx, b.vz, b.side, x0b, z0b, b.pace, ppos, DELTA)
		var ox: PackedFloat64Array = solver.get_x()
		var oz: PackedFloat64Array = solver.get_z()
		var op: PackedFloat64Array = solver.get_pace()
		if ox != res[0] or oz != res[1]:
			pos_bad += 1
			if first == "":
				first = "tick %d: positions differ" % t
		if op != res[2]:
			pace_bad += 1
			if first == "":
				first = "tick %d: pace differs" % t
		for i in N:
			if a.active[i] and absf(res[0][i] - a.x[i]) + absf(res[1][i] - a.z[i]) > 0.0:
				obst_hits += 1
		a.x = PackedFloat32Array(Array(res[0]))
		a.z = PackedFloat32Array(Array(res[1]))
		a.pace = res[2]
		b.x = PackedFloat32Array(Array(ox))
		b.z = PackedFloat32Array(Array(oz))
		b.pace = op

	print("%d ticks, %d bodies, %d pairs a tick on average, %d corrections, %d obstacles at the end" % [TICKS, N, pairs_total / TICKS, obst_hits, a.obstacles.size()])
	_check(pair_bad == 0, "build(): the same pairs in the same order (%d ticks differ)" % pair_bad)
	_check(sep_bad == 0, "build(): the same separation, bit for bit (%d ticks differ)" % sep_bad)
	_check(cand_bad == 0, "candidates(): the same bodies in the same order as a bucket walk (%d of %d differ)" % [cand_bad, TICKS * 8])
	_check(pos_bad == 0, "settle(): the same positions, bit for bit (%d ticks differ)" % pos_bad)
	_check(pace_bad == 0, "settle(): the same pace, bit for bit (%d ticks differ)" % pace_bad)
	_check(a.x == b.x and a.z == b.z, "the two crowds end where each other end after %d ticks" % TICKS)
	if first != "":
		print("  first difference: ", first)

	# Bad input is refused, not crashed on.
	var short := PackedFloat32Array([0.0])
	solver.build(short, PackedFloat32Array(), PackedByteArray(), 1.0, 1.0)
	solver.settle(short, short, short, PackedByteArray(), PackedByteArray(), short, short, PackedFloat64Array(), short, short, PackedFloat64Array(), PackedVector3Array(), DELTA)
	solver.build(PackedFloat32Array(), PackedFloat32Array(), PackedByteArray(), 1.0, 1.0)
	solver.settle(PackedFloat32Array(), PackedFloat32Array(), PackedFloat32Array(), PackedByteArray(), PackedByteArray(), PackedFloat32Array(), PackedFloat32Array(), PackedFloat64Array(), PackedFloat32Array(), PackedFloat32Array(), PackedFloat64Array(), PackedVector3Array(), DELTA)
	_check(solver.candidates(Vector3.ZERO, 5.0).is_empty(), "mismatched and empty arrays are refused with an error, and an empty crowd gives nothing")

	_bench(solver)
	print("%d of %d checks passed" % [checks - failures, checks])
	quit(0 if failures == 0 else 1)


func _bench(solver: RefCounted) -> void:
	var rng := RandomNumberGenerator.new()
	rng.seed = 3
	var c := make_crowd(BENCH_N, rng)
	ref_set_obstacles(c.obstacles)
	solver.set_obstacles(c.obstacles, OBST_CELL, OBST_MARGIN)
	var ppos := players_at(0)
	var x0 := c.x.duplicate()
	var z0 := c.z.duplicate()
	var t0 := Time.get_ticks_usec()
	for k in BENCH_TICKS:
		ref_build(c)
		ref_settle(c, x0, z0, ppos)
	var t_ref := (Time.get_ticks_usec() - t0) / float(BENCH_TICKS)
	t0 = Time.get_ticks_usec()
	for k in BENCH_TICKS:
		solver.build(c.x, c.z, c.live, r_pair_r, SEP_R)
		solver.settle(c.x, c.z, c.rad, c.live, c.active, c.vx, c.vz, c.side, x0, z0, c.pace, ppos, DELTA)
	var t_nat := (Time.get_ticks_usec() - t0) / float(BENCH_TICKS)
	print("%d bodies, build + settle a tick: GDScript %.0f us, CrowdSolver %.0f us (%.0fx)" % [BENCH_N, t_ref, t_nat, t_ref / maxf(t_nat, 1.0)])


func _check(ok: bool, what: String) -> void:
	checks += 1
	if not ok:
		failures += 1
	print(("PASS  " if ok else "FAIL  ") + what)
