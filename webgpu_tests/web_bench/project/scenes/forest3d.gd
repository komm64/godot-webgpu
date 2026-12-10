extends Node3D
## Scene 4: late-afternoon forest valley with a lake.
##
## Workload = vegetation instances (grass tufts + trees + rocks in a fixed
## ratio) spread over the valley. Each kind is split into a grid of
## MultiMeshInstance3D chunks so culling and draw calls scale with the load.
## Positions come from an R2 low-discrepancy sequence, so growing the workload
## only appends instances that fill the gaps of the same scene. The sequence is
## deterministic, so the placement table is generated once at load time and
## set_workload() only counts and copies from it.

const ForestAssets := preload("res://scenes/forest3d/forest_assets.gd")

const SCENE_ID := "forest3d"
const BENCH_N0 := 16000
const BENCH_N0_FAST := 800

# Instance ratio: trees = n / TREES_PER, rocks = n / ROCKS_PER, the rest grass.
const TREES_PER := 8
const ROCKS_PER := 32
const CANOPY_CARDS := 18

# Placement is deterministic per sequence index, so the positions for the
# workloads the bench visits are generated once at load time. The table covers
# 10x n0; larger workloads extend it on demand.
const CACHE_N := BENCH_N0 * 10

# World layout.
const WORLD_HALF := 200.0
const TERRAIN_STEP := 2.0
const GRID := 201
const WATER_LEVEL := 0.0
const CHUNKS := 8
const CHUNK_SIZE := WORLD_HALF * 2.0 / float(CHUNKS)
const CHUNK_COUNT := CHUNKS * CHUNKS
const SHORE_SAMPLES := 128

# Optional expensive effects. The web bench runs the mobile renderer, where
# these environment settings are ignored; they are here so the scene uses them
# when run on Forward+.
const USE_SSAO := true
const USE_SSR := true
const USE_VOLUMETRIC_FOG := true
const USE_GLOW := true

enum Kind { GRASS, TREE, ROCK }

const R2_A := 0.7548776662466927
const R2_B := 0.5698402909980532
const KIND_OFFSET := [0.0, 0.37, 0.71]

var _rng := RandomNumberGenerator.new()
var _time := 0.0

var _noise_hill := FastNoiseLite.new()
var _noise_detail := FastNoiseLite.new()
var _noise_tint := FastNoiseLite.new()

var _heights := PackedFloat32Array()
var _shore := PackedFloat32Array()

var _grass_mesh: ArrayMesh
var _rock_mesh: ArrayMesh
var _trunk_mesh: CylinderMesh
var _canopy_mesh: ArrayMesh

var _mms: Array = []             # [kind][chunk] -> MultiMesh
var _canopy_mms: Array = []      # [chunk] -> MultiMesh
var _kind_counts := PackedInt32Array([0, 0, 0])

var _pos_cache: Array = []       # [kind] -> PackedVector3Array by sequence index
var _chunk_cache: Array = []     # [kind] -> PackedInt32Array by sequence index
var _chunk_lists: Array = []     # [kind] -> PackedInt32Array, chunk slices, ascending
var _chunk_offsets: Array = []   # [kind] -> PackedInt32Array, CHUNK_COUNT + 1 slice starts
var _placed := PackedInt32Array([0, 0, 0])

var _camera: Camera3D
var _built := false


func _ready() -> void:
	_ensure_built()


## The bench harness may call set_workload() before _ready(); build on demand.
func _ensure_built() -> void:
	if _built:
		return
	_built = true
	_rng.seed = 20251210
	_build_noises()
	_build_height_grid()
	_build_environment()
	_build_terrain()
	_build_water()
	_make_lights()
	_precache_placements()
	_build_vegetation()
	_make_camera()
	_update_camera(0.0)


# --- Workload ---------------------------------------------------------------

func bench_n0() -> int:
	return BENCH_N0


func bench_n0_fast() -> int:
	return BENCH_N0_FAST


func set_workload(n: int) -> void:
	_ensure_built()
	n = maxi(n, 0)
	var targets := _targets(n)
	for kind in 3:
		var current := _kind_counts[kind]
		var target := targets[kind]
		if target > current:
			_grow(kind, current, target)
		elif target < current:
			_shrink(kind, target)
		_kind_counts[kind] = target


## How many instances of each kind a workload of `n` uses.
func _targets(n: int) -> PackedInt32Array:
	var trees := n / TREES_PER
	var rocks := n / ROCKS_PER
	var targets := PackedInt32Array()
	targets.resize(3)
	targets[Kind.GRASS] = maxi(n - trees - rocks, 0)
	targets[Kind.TREE] = trees
	targets[Kind.ROCK] = rocks
	return targets


func _grow(kind: int, from_i: int, to_i: int) -> void:
	_ensure_placed(kind, to_i)
	var flat: PackedInt32Array = _chunk_lists[kind]
	var offsets: PackedInt32Array = _chunk_offsets[kind]
	var starts := PackedInt32Array()
	var ends := PackedInt32Array()
	starts.resize(CHUNK_COUNT)
	ends.resize(CHUNK_COUNT)
	for c in CHUNK_COUNT:
		var lo := offsets[c]
		var hi := offsets[c + 1]
		var a := _lower_bound(flat, lo, hi, from_i) - lo
		var b := _lower_bound(flat, lo, hi, to_i) - lo
		starts[c] = a
		ends[c] = b
		if b > a:
			_mms[kind][c].instance_count = b
			if kind == Kind.TREE:
				_canopy_mms[c].instance_count = b
	_fill_range(kind, flat, offsets, starts, ends)


func _shrink(kind: int, keep: int) -> void:
	# Every chunk's instances are its list entries with sequence index < keep,
	# so the kept ones are a prefix of the slice and truncating is enough.
	var flat: PackedInt32Array = _chunk_lists[kind]
	var offsets: PackedInt32Array = _chunk_offsets[kind]
	for c in CHUNK_COUNT:
		var lo := offsets[c]
		var keep_count := _lower_bound(flat, lo, offsets[c + 1], keep) - lo
		var mm: MultiMesh = _mms[kind][c]
		if mm.instance_count == keep_count:
			continue
		mm.instance_count = keep_count
		if kind == Kind.TREE:
			_canopy_mms[c].instance_count = keep_count


# --- Placement --------------------------------------------------------------

## Generates the placement table for the workloads the bench visits. This is
## load-time level data; set_workload() then only counts and copies it.
func _precache_placements() -> void:
	var targets := _targets(CACHE_N)
	for kind in 3:
		_pos_cache.append(PackedVector3Array())
		_chunk_cache.append(PackedInt32Array())
		_chunk_lists.append(PackedInt32Array())
		_chunk_offsets.append(PackedInt32Array())
		_ensure_placed(kind, targets[kind])


func _ensure_placed(kind: int, to_index: int) -> void:
	var placed := _placed[kind]
	if to_index <= placed:
		return
	_place_cache_range(kind, placed, to_index)
	_placed[kind] = to_index
	_rebuild_chunk_lists(kind)


## Places sequence indices [start, to_index) into the cache. The maths is
## inlined on purpose: a per-instance helper call costs several times more than
## the whole computation.
func _place_cache_range(kind: int, start: int, to_index: int) -> void:
	var positions: PackedVector3Array = _pos_cache[kind]
	var chunk_ids: PackedInt32Array = _chunk_cache[kind]
	var offset: float = KIND_OFFSET[kind]
	var inner_add := -1.0
	var outer := 24.0
	var outer_absolute := false
	var min_height := -1000.0
	match kind:
		Kind.TREE:
			inner_add = 7.0
			outer = 176.0
			outer_absolute = true
			min_height = WATER_LEVEL + 0.5
		Kind.ROCK:
			inner_add = -2.0
			outer = 150.0
			outer_absolute = true
	positions.resize(to_index)
	chunk_ids.resize(to_index)
	var heights := _heights
	var shore_table := _shore
	var sample_scale := float(SHORE_SAMPLES) / TAU
	var inv_step := 1.0 / TERRAIN_STEP
	var inv_chunk := 1.0 / CHUNK_SIZE
	for offset_i in to_index - start:
		var i := start + offset_i
		var u := fposmod(0.5 + float(i) * R2_A + offset, 1.0)
		var v := fposmod(0.5 + float(i) * R2_B + offset * 1.618, 1.0)
		var theta := u * TAU
		var sf := theta * sample_scale
		var s0 := int(sf) % SHORE_SAMPLES
		var s1 := (s0 + 1) % SHORE_SAMPLES
		var shore := lerpf(shore_table[s0], shore_table[s1], sf - floorf(sf))
		var r0 := shore + inner_add
		var r1 := outer if outer_absolute else shore + outer
		var radius := sqrt(maxf(r0 * r0 + v * (r1 * r1 - r0 * r0), 1.0))
		var x := cos(theta) * radius
		var z := sin(theta) * radius
		var fx := clampf((x + WORLD_HALF) * inv_step, 0.0, 199.999)
		var fz := clampf((z + WORLD_HALF) * inv_step, 0.0, 199.999)
		var xi := int(fx)
		var zi := int(fz)
		var tx := fx - float(xi)
		var tz := fz - float(zi)
		var hi := zi * GRID + xi
		var y := lerpf(lerpf(heights[hi], heights[hi + 1], tx),
				lerpf(heights[hi + GRID], heights[hi + GRID + 1], tx), tz)
		positions[i] = Vector3(x, y, z)
		if y < min_height:
			chunk_ids[i] = -1
			continue
		var gx := clampi(int((x + WORLD_HALF) * inv_chunk), 0, CHUNKS - 1)
		var gz := clampi(int((z + WORLD_HALF) * inv_chunk), 0, CHUNKS - 1)
		chunk_ids[i] = gz * CHUNKS + gx
	_pos_cache[kind] = positions
	_chunk_cache[kind] = chunk_ids


## Buckets the cached sequence indices by chunk. Each chunk is a slice of a flat
## array, ascending by sequence index, so growing/shrinking to n only changes
## the slice prefixes. Rebuilt only when the cache grows past 10x n0.
func _rebuild_chunk_lists(kind: int) -> void:
	var chunk_ids: PackedInt32Array = _chunk_cache[kind]
	var total := _placed[kind]
	var offsets := PackedInt32Array()
	offsets.resize(CHUNK_COUNT + 1)
	for i in total:
		var c := chunk_ids[i]
		if c >= 0:
			offsets[c + 1] += 1
	for c in CHUNK_COUNT:
		offsets[c + 1] += offsets[c]
	var flat := PackedInt32Array()
	flat.resize(offsets[CHUNK_COUNT])
	var cursor := offsets.duplicate()
	for i in total:
		var c := chunk_ids[i]
		if c >= 0:
			flat[cursor[c]] = i
			cursor[c] += 1
	_chunk_lists[kind] = flat
	_chunk_offsets[kind] = offsets


## First position in flat[lo..hi) whose value is >= `value`.
func _lower_bound(flat: PackedInt32Array, lo: int, hi: int, value: int) -> int:
	while lo < hi:
		var mid := (lo + hi) >> 1
		if flat[mid] < value:
			lo = mid + 1
		else:
			hi = mid
	return lo


func _fill_range(kind: int, flat: PackedInt32Array, offsets: PackedInt32Array,
		starts: PackedInt32Array, ends: PackedInt32Array) -> void:
	var positions: PackedVector3Array = _pos_cache[kind]
	var mm_list: Array = _mms[kind]
	match kind:
		Kind.GRASS:
			for c in CHUNK_COUNT:
				var lo := offsets[c]
				var a := starts[c]
				var b := ends[c]
				if b <= a:
					continue
				var mm: MultiMesh = mm_list[c]
				for s in b - a:
					var index := flat[lo + a + s]
					var base := float(index) * 0.6180339887
					var sc := 0.8 + fposmod(base + 0.13, 1.0) * 0.7
					var sy := sc * (0.8 + fposmod(base * 1.7320508076 + 0.47, 1.0) * 0.6)
					var basis := Basis(Vector3.UP, float(index) * 2.399963229728653).scaled(Vector3(sc, sy, sc))
					mm.set_instance_transform(a + s, Transform3D(basis, positions[index]))
		Kind.TREE:
			var canopy_list: Array = _canopy_mms
			for c in CHUNK_COUNT:
				var lo := offsets[c]
				var a := starts[c]
				var b := ends[c]
				if b <= a:
					continue
				var trunk: MultiMesh = mm_list[c]
				var canopy: MultiMesh = canopy_list[c]
				for s in b - a:
					var index := flat[lo + a + s]
					var h := 4.0 + fposmod(float(index) * 0.881966 + 0.29, 1.0) * 4.8
					var xf := Transform3D(
						Basis(Vector3.UP, float(index) * 2.399963229728653).scaled(Vector3(h, h, h)),
						positions[index])
					trunk.set_instance_transform(a + s, xf)
					canopy.set_instance_transform(a + s, xf)
					var autumn := fposmod(float(index) * 0.4142135624 + 0.55, 1.0)
					canopy.set_instance_color(a + s,
							Color(1.0 + autumn * 0.30, 1.0 + autumn * 0.05, 1.0 - autumn * 0.45))
		_:
			for c in CHUNK_COUNT:
				var lo := offsets[c]
				var a := starts[c]
				var b := ends[c]
				if b <= a:
					continue
				var mm: MultiMesh = mm_list[c]
				for s in b - a:
					var index := flat[lo + a + s]
					var base := float(index) * 0.6180339887
					var sx := 0.35 + fposmod(base + 0.61, 1.0) * 1.0
					var sy := 0.25 + fposmod(base * 1.7320508076 + 0.83, 1.0) * 0.8
					var sz := 0.35 + fposmod(base * 2.4142135624 + 0.37, 1.0) * 1.0
					var tilt := Basis(Vector3.RIGHT, fposmod(base * 0.618 + 0.71, 1.0) * 0.6 - 0.3)
					var roll := Basis(Vector3.BACK, fposmod(base * 0.414 + 0.19, 1.0) * 0.5 - 0.25)
					var basis := (Basis(Vector3.UP, float(index) * 2.399963229728653) * tilt * roll)
					basis = basis.scaled(Vector3(sx, sy, sz))
					mm.set_instance_transform(a + s, Transform3D(basis, positions[index]))


# --- Vegetation pools -------------------------------------------------------

func _build_vegetation() -> void:
	_grass_mesh = ForestAssets.grass_tuft_mesh(_rng)
	_grass_mesh.surface_set_material(0, ForestAssets.grass_material())
	_rock_mesh = ForestAssets.rock_mesh(_rng)
	_rock_mesh.surface_set_material(0, ForestAssets.rock_material())
	_trunk_mesh = ForestAssets.trunk_mesh()
	_trunk_mesh.material = ForestAssets.bark_material()
	_canopy_mesh = ForestAssets.canopy_mesh(_rng, CANOPY_CARDS)
	_canopy_mesh.surface_set_material(0, ForestAssets.foliage_material(ForestAssets.leaf_texture(256)))
	for kind in 3:
		var list := []
		for c in CHUNK_COUNT:
			list.append(_make_multimesh(kind, c, 6.0))
		_mms.append(list)
	for c in CHUNK_COUNT:
		_canopy_mms.append(_make_multimesh(Kind.TREE, c, 14.0, true))


func _make_multimesh(kind: int, chunk: int, pad: float, foliage: bool = false) -> MultiMesh:
	var mm := MultiMesh.new()
	mm.transform_format = MultiMesh.TRANSFORM_3D
	match kind:
		Kind.GRASS:
			mm.mesh = _grass_mesh
		Kind.TREE:
			mm.mesh = _canopy_mesh if foliage else _trunk_mesh
			mm.use_colors = foliage
		_:
			mm.mesh = _rock_mesh
	mm.instance_count = 0
	var mmi := MultiMeshInstance3D.new()
	mmi.multimesh = mm
	mmi.custom_aabb = _chunk_aabb(chunk, pad)
	if kind == Kind.GRASS:
		mmi.cast_shadow = GeometryInstance3D.SHADOW_CASTING_SETTING_OFF
	add_child(mmi)
	return mm


func _chunk_aabb(chunk: int, pad: float) -> AABB:
	var gx := chunk % CHUNKS
	var gz := chunk / CHUNKS
	return AABB(
		Vector3(-WORLD_HALF + float(gx) * CHUNK_SIZE - pad, -16.0,
				-WORLD_HALF + float(gz) * CHUNK_SIZE - pad),
		Vector3(CHUNK_SIZE + pad * 2.0, 84.0, CHUNK_SIZE + pad * 2.0))


# --- Terrain ----------------------------------------------------------------

func _build_noises() -> void:
	_noise_hill.seed = 137
	_noise_hill.noise_type = FastNoiseLite.TYPE_SIMPLEX_SMOOTH
	_noise_hill.frequency = 0.010
	_noise_hill.fractal_type = FastNoiseLite.FRACTAL_FBM
	_noise_hill.fractal_octaves = 4
	_noise_hill.fractal_gain = 0.5
	_noise_detail.seed = 991
	_noise_detail.noise_type = FastNoiseLite.TYPE_SIMPLEX
	_noise_detail.frequency = 0.075
	_noise_detail.fractal_octaves = 2
	_noise_tint.seed = 4242
	_noise_tint.frequency = 0.04


func _build_height_grid() -> void:
	_heights.resize(GRID * GRID)
	for zi in GRID:
		var z := -WORLD_HALF + float(zi) * TERRAIN_STEP
		for xi in GRID:
			var x := -WORLD_HALF + float(xi) * TERRAIN_STEP
			_heights[zi * GRID + xi] = _terrain_height(x, z)
	_build_shore_table()


func _terrain_height(x: float, z: float) -> float:
	var d := sqrt(x * x + z * z)
	var t := clampf((d - 42.0) / 110.0, 0.0, 1.0)
	t = t * t * (3.0 - 2.0 * t)
	var h := -7.5 + 17.0 * t
	h += _noise_hill.get_noise_2d(x, z) * (1.5 + 6.0 * t)
	h += _noise_detail.get_noise_2d(x, z) * (0.3 + 1.0 * t)
	var rim := clampf((d - 135.0) / 65.0, 0.0, 1.0)
	h += 26.0 * rim * rim
	return h


func _height_at(x: float, z: float) -> float:
	var fx := clampf((x + WORLD_HALF) / TERRAIN_STEP, 0.0, float(GRID - 1) - 0.001)
	var fz := clampf((z + WORLD_HALF) / TERRAIN_STEP, 0.0, float(GRID - 1) - 0.001)
	var x0 := int(fx)
	var z0 := int(fz)
	var tx := fx - float(x0)
	var tz := fz - float(z0)
	var i := z0 * GRID + x0
	var h00 := _heights[i]
	var h10 := _heights[i + 1]
	var h01 := _heights[i + GRID]
	var h11 := _heights[i + GRID + 1]
	return lerpf(lerpf(h00, h10, tx), lerpf(h01, h11, tx), tz)


func _build_shore_table() -> void:
	_shore.resize(SHORE_SAMPLES)
	for s in SHORE_SAMPLES:
		var a := TAU * float(s) / float(SHORE_SAMPLES)
		var ca := cos(a)
		var sa := sin(a)
		var found := 70.0
		var r := 30.0
		while r < 176.0:
			if _height_at(ca * r, sa * r) > 0.45:
				found = r
				break
			r += 1.0
		_shore[s] = found
	var smoothed := _shore.duplicate()
	for s in SHORE_SAMPLES:
		var prev := _shore[(s + SHORE_SAMPLES - 1) % SHORE_SAMPLES]
		var next := _shore[(s + 1) % SHORE_SAMPLES]
		smoothed[s] = (_shore[s] * 2.0 + prev + next) * 0.25
	_shore = smoothed


func _shore_at(theta: float) -> float:
	var f := theta / TAU * float(SHORE_SAMPLES)
	var i0 := int(f) % SHORE_SAMPLES
	var i1 := (i0 + 1) % SHORE_SAMPLES
	return lerpf(_shore[i0], _shore[i1], f - floorf(f))


func _build_terrain() -> void:
	var verts := PackedVector3Array()
	var normals := PackedVector3Array()
	var colors := PackedColorArray()
	verts.resize(GRID * GRID)
	normals.resize(GRID * GRID)
	colors.resize(GRID * GRID)
	for zi in GRID:
		for xi in GRID:
			var i := zi * GRID + xi
			var x := -WORLD_HALF + float(xi) * TERRAIN_STEP
			var z := -WORLD_HALF + float(zi) * TERRAIN_STEP
			var h := _heights[i]
			verts[i] = Vector3(x, h, z)
			var xm := _heights[zi * GRID + maxi(xi - 1, 0)]
			var xp := _heights[zi * GRID + mini(xi + 1, GRID - 1)]
			var zm := _heights[maxi(zi - 1, 0) * GRID + xi]
			var zp := _heights[mini(zi + 1, GRID - 1) * GRID + xi]
			var n := Vector3(-(xp - xm) / (2.0 * TERRAIN_STEP), 1.0, -(zp - zm) / (2.0 * TERRAIN_STEP)).normalized()
			normals[i] = n
			colors[i] = _terrain_color(x, z, h, n)
	var indices := PackedInt32Array()
	indices.resize((GRID - 1) * (GRID - 1) * 6)
	var k := 0
	for zi in GRID - 1:
		for xi in GRID - 1:
			var i0 := zi * GRID + xi
			var i1 := i0 + 1
			var i2 := i0 + GRID
			var i3 := i2 + 1
			indices[k] = i0
			indices[k + 1] = i2
			indices[k + 2] = i1
			indices[k + 3] = i1
			indices[k + 4] = i2
			indices[k + 5] = i3
			k += 6
	var arrays := []
	arrays.resize(Mesh.ARRAY_MAX)
	arrays[Mesh.ARRAY_VERTEX] = verts
	arrays[Mesh.ARRAY_NORMAL] = normals
	arrays[Mesh.ARRAY_COLOR] = colors
	arrays[Mesh.ARRAY_INDEX] = indices
	var mesh := ArrayMesh.new()
	mesh.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, arrays)
	mesh.surface_set_material(0, ForestAssets.terrain_material(
		ForestAssets.noise_albedo(57, 0.05, 0.62, 1.0),
		ForestAssets.noise_normal(58, 0.07, 5.0)))
	var ground := MeshInstance3D.new()
	ground.mesh = mesh
	ground.cast_shadow = GeometryInstance3D.SHADOW_CASTING_SETTING_OFF
	add_child(ground)


func _terrain_color(x: float, z: float, h: float, n: Vector3) -> Color:
	var slope := 1.0 - n.y
	var tint := _noise_tint.get_noise_2d(x, z) * 0.5 + 0.5
	var grass := Color(0.32, 0.42, 0.17).lerp(Color(0.46, 0.49, 0.23), tint)
	var rock := Color(0.42, 0.40, 0.36).lerp(Color(0.53, 0.51, 0.46), tint)
	var sand := Color(0.48, 0.44, 0.32).lerp(Color(0.57, 0.53, 0.41), tint)
	var col := grass.lerp(rock, smoothstep(0.20, 0.50, slope))
	col = col.lerp(sand, (1.0 - smoothstep(0.2, 2.2, h)) * 0.85)
	col = col * (0.90 + 0.10 * tint)
	return col


# --- Water ------------------------------------------------------------------

func _build_water() -> void:
	var plane := PlaneMesh.new()
	plane.size = Vector2(WORLD_HALF * 2.1, WORLD_HALF * 2.1)
	var bed := ForestAssets.height_texture(_heights, GRID)
	var mat := ForestAssets.water_material(
		ForestAssets.noise_normal(511, 0.035, 3.0),
		ForestAssets.noise_normal(733, 0.060, 4.0),
		bed,
		WORLD_HALF)
	var mi := MeshInstance3D.new()
	mi.mesh = plane
	mi.material_override = mat
	mi.position = Vector3(0.0, WATER_LEVEL, 0.0)
	mi.cast_shadow = GeometryInstance3D.SHADOW_CASTING_SETTING_OFF
	add_child(mi)


# --- Lighting and atmosphere ------------------------------------------------

func _build_environment() -> void:
	var sky_material := ProceduralSkyMaterial.new()
	sky_material.sky_top_color = Color(0.16, 0.30, 0.52)
	sky_material.sky_horizon_color = Color(0.86, 0.60, 0.42)
	sky_material.sky_curve = 0.18
	sky_material.sky_energy_multiplier = 1.0
	sky_material.ground_bottom_color = Color(0.10, 0.10, 0.10)
	sky_material.ground_horizon_color = Color(0.62, 0.48, 0.36)
	sky_material.ground_curve = 0.12
	sky_material.sun_angle_max = 9.0
	sky_material.sun_curve = 0.14
	sky_material.use_debanding = true
	var sky := Sky.new()
	sky.sky_material = sky_material

	var env := Environment.new()
	env.background_mode = Environment.BG_SKY
	env.sky = sky
	env.ambient_light_source = Environment.AMBIENT_SOURCE_SKY
	env.ambient_light_sky_contribution = 1.0
	env.ambient_light_energy = 0.7
	env.tonemap_mode = Environment.TONE_MAPPER_ACES
	env.tonemap_exposure = 0.95
	env.tonemap_white = 6.0
	env.adjustment_enabled = true
	env.adjustment_brightness = 1.0
	env.adjustment_contrast = 1.06
	env.adjustment_saturation = 1.08
	env.fog_enabled = true
	env.fog_light_color = Color(0.72, 0.66, 0.56)
	env.fog_light_energy = 0.55
	env.fog_sun_scatter = 0.35
	env.fog_density = 0.0045
	env.fog_aerial_perspective = 0.35
	env.fog_sky_affect = 0.25
	env.fog_height = 1.5
	env.fog_height_density = 0.02
	env.glow_enabled = USE_GLOW
	env.glow_intensity = 0.35
	env.glow_bloom = 0.04
	env.glow_hdr_threshold = 1.1
	env.glow_blend_mode = Environment.GLOW_BLEND_MODE_SOFTLIGHT
	env.ssao_enabled = USE_SSAO
	env.ssao_radius = 1.4
	env.ssao_intensity = 1.6
	env.ssr_enabled = USE_SSR
	env.ssr_max_steps = 48
	env.volumetric_fog_enabled = USE_VOLUMETRIC_FOG
	env.volumetric_fog_density = 0.012
	env.volumetric_fog_albedo = Color(0.9, 0.9, 0.9)
	env.volumetric_fog_length = 180.0
	env.volumetric_fog_anisotropy = 0.25
	env.volumetric_fog_ambient_inject = 0.2
	var world := WorldEnvironment.new()
	world.environment = env
	add_child(world)


func _make_lights() -> void:
	var sun := DirectionalLight3D.new()
	sun.rotation_degrees = Vector3(-19.0, -143.0, 0.0)
	sun.light_color = Color(1.0, 0.84, 0.63)
	sun.light_energy = 2.0
	sun.shadow_enabled = true
	sun.directional_shadow_mode = DirectionalLight3D.SHADOW_PARALLEL_4_SPLITS
	sun.directional_shadow_max_distance = 220.0
	sun.directional_shadow_split_1 = 0.08
	sun.directional_shadow_split_2 = 0.22
	sun.directional_shadow_split_3 = 0.50
	sun.directional_shadow_blend_splits = true
	sun.shadow_blur = 1.5
	sun.light_angular_distance = 1.4
	sun.shadow_bias = 0.04
	sun.shadow_normal_bias = 2.0
	sun.light_volumetric_fog_energy = 1.4
	add_child(sun)


# --- Camera -----------------------------------------------------------------

func _make_camera() -> void:
	_camera = Camera3D.new()
	_camera.fov = 62.0
	_camera.near = 0.15
	_camera.far = 620.0
	_camera.current = true
	add_child(_camera)


func _process(delta: float) -> void:
	_time += delta
	if _built:
		_update_camera(_time)


func _update_camera(t: float) -> void:
	if _camera == null:
		return
	var ang := t * 0.033
	var r := 73.0 + 7.0 * sin(ang * 2.0 + 0.4)
	var px := cos(ang) * r
	var pz := sin(ang) * r
	var py := WATER_LEVEL + 4.3 + 1.1 * sin(ang * 1.7)
	py = maxf(py, _height_at(px, pz) + 3.0)
	var ahead := ang + 0.55
	var tx := cos(ahead) * 95.0
	var tz := sin(ahead) * 95.0
	var ty := maxf(WATER_LEVEL, _height_at(tx, tz)) + 2.2 + 0.8 * sin(ang * 1.3)
	_camera.look_at_from_position(Vector3(px, py, pz), Vector3(tx, ty, tz), Vector3.UP)
