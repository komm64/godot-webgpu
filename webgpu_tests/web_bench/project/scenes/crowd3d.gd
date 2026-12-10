extends Node3D
## Scene 4: a daytime stone plaza with a fountain, arcaded buildings, banners,
## trees and lamps, filled with procedurally built, smoothly skinned people.
## Workload = number of people (one Skeleton3D + skinned mesh instance each).

const SCENE_ID := "crowd3d"

# --- optional effects (toggle here) ---------------------------------------
const USE_SHADOWS := true
const USE_GLOW := true
const USE_FOG := true
const USE_SSAO := false # Forward+ only; the mobile renderer ignores it.
const USE_SSR := false # Forward+ only.
const USE_WATER_PARTICLES := true
const USE_FAR_HILLS := true

# --- workload --------------------------------------------------------------
const N0 := 64
const N0_FAST := 6

# --- crowd layout ----------------------------------------------------------
const VARIANT_COUNT := 10
const RING_COUNT := 12
const RING_BASE := 6.4
const RING_STEP := 1.05
const ORBIT_RATE := 0.095
const GOLDEN_ANGLE := 2.3999632

# --- bone indices ----------------------------------------------------------
const B_HIPS := 0
const B_SPINE := 1
const B_CHEST := 2
const B_NECK := 3
const B_HEAD := 4
const B_UARM_L := 5
const B_LARM_L := 6
const B_HAND_L := 7
const B_UARM_R := 8
const B_LARM_R := 9
const B_HAND_R := 10
const B_ULEG_L := 11
const B_LLEG_L := 12
const B_FOOT_L := 13
const B_ULEG_R := 14
const B_LLEG_R := 15
const B_FOOT_R := 16

# --- palettes (sRGB) -------------------------------------------------------
const SKIN_TONES := [
	Color(0.96, 0.79, 0.65), Color(0.86, 0.66, 0.50), Color(0.66, 0.46, 0.33),
	Color(0.48, 0.32, 0.23), Color(0.97, 0.84, 0.73), Color(0.76, 0.56, 0.41),
]
const HAIR_COLORS := [
	Color(0.10, 0.08, 0.07), Color(0.32, 0.20, 0.12), Color(0.55, 0.38, 0.20),
	Color(0.75, 0.62, 0.38), Color(0.42, 0.16, 0.10), Color(0.70, 0.70, 0.68),
]
const SHIRT_COLORS := [
	Color(0.72, 0.20, 0.18), Color(0.13, 0.44, 0.52), Color(0.88, 0.82, 0.70),
	Color(0.22, 0.35, 0.62), Color(0.78, 0.55, 0.18), Color(0.28, 0.50, 0.30),
	Color(0.50, 0.24, 0.46), Color(0.85, 0.85, 0.82), Color(0.60, 0.32, 0.22),
]
const TROUSER_COLORS := [
	Color(0.18, 0.20, 0.28), Color(0.30, 0.24, 0.18), Color(0.34, 0.34, 0.36),
	Color(0.12, 0.12, 0.13), Color(0.40, 0.40, 0.32),
]
const SHOE_COLORS := [
	Color(0.14, 0.10, 0.08), Color(0.22, 0.16, 0.10), Color(0.10, 0.10, 0.10),
]
const BANNER_COLORS := [
	Color(0.72, 0.12, 0.14), Color(0.12, 0.38, 0.55), Color(0.85, 0.66, 0.20),
	Color(0.30, 0.52, 0.32), Color(0.60, 0.20, 0.36), Color(0.88, 0.86, 0.80),
]
const PAINT_COLORS := [
	Color(1.00, 0.82, 0.62), Color(0.82, 0.90, 0.80), Color(0.93, 0.80, 0.84),
	Color(0.90, 0.88, 0.74), Color(0.80, 0.86, 0.94),
]
const FOLIAGE_COLORS := [
	Color(0.22, 0.38, 0.17), Color(0.28, 0.44, 0.20), Color(0.18, 0.32, 0.15),
	Color(0.33, 0.46, 0.22),
]

# --- skeleton definition ---------------------------------------------------
var _bone_names := PackedStringArray()
var _bone_parents := PackedInt32Array()
var _bone_offsets: Array[Vector3] = []
var _bone_pos: Array[Vector3] = []

# --- scene state -----------------------------------------------------------
var _time := 0.0
var _camera: Camera3D
var _built := false

var _skels: Array[Skeleton3D] = []
var _phase := PackedFloat32Array()
var _radius := PackedFloat32Array()
var _dir := PackedFloat32Array()
var _walk := PackedFloat32Array()
var _anim := PackedFloat32Array()

var _person_meshes: Array[ArrayMesh] = []
var _person_skin: Skin
var _mat_person: StandardMaterial3D

# static MultiMesh groups (filled while building, flushed once)
var _mm_wall: Array[Transform3D] = []
var _mm_paint: Array[Transform3D] = []
var _mm_paint_colors: Array[Color] = []
var _mm_cream: Array[Transform3D] = []
var _mm_cream_cyl: Array[Transform3D] = []
var _mm_roof: Array[Transform3D] = []
var _mm_window: Array[Transform3D] = []
var _mm_door: Array[Transform3D] = []
var _mm_banner: Array[Transform3D] = []
var _mm_banner_colors: Array[Color] = []
var _mm_trunk: Array[Transform3D] = []
var _mm_metal_cyl: Array[Transform3D] = []
var _mm_lantern: Array[Transform3D] = []
var _mm_foliage: Array[Transform3D] = []
var _mm_foliage_colors: Array[Color] = []

# materials
var _mat_wall: StandardMaterial3D
var _mat_paint: StandardMaterial3D
var _mat_cream: StandardMaterial3D
var _mat_roof: StandardMaterial3D
var _mat_window: StandardMaterial3D
var _mat_door: StandardMaterial3D
var _mat_banner: StandardMaterial3D
var _mat_wood: StandardMaterial3D
var _mat_metal: StandardMaterial3D
var _mat_lantern: StandardMaterial3D
var _mat_foliage: StandardMaterial3D
var _mat_ground: StandardMaterial3D
var _mat_water: StandardMaterial3D
var _mat_hill: StandardMaterial3D
var _mat_fountain: StandardMaterial3D


func _ready() -> void:
	_ensure_built()


## The smoke test calls set_workload() before the node gets its _ready(), so
## the scene builds itself lazily on first use (and once from _ready()).
func _ensure_built() -> void:
	if _built:
		return
	_built = true
	_build_bone_table()
	_make_materials()
	_build_environment()
	_build_ground()
	_build_fountain()
	_build_arcades()
	_build_trees_and_lamps()
	_build_benches()
	if USE_FAR_HILLS:
		_build_hills()
	_flush_static_geometry()
	_build_person_assets()
	_build_camera()


func bench_n0() -> int:
	return N0


func bench_n0_fast() -> int:
	return N0_FAST


# ---------------------------------------------------------------------------
# Workload
# ---------------------------------------------------------------------------
func set_workload(n: int) -> void:
	_ensure_built()
	var target := maxi(n, 0)
	while _skels.size() > target:
		var i := _skels.size() - 1
		_skels[i].queue_free()
		_skels.remove_at(i)
		_truncate_crowd_arrays(i)
	while _skels.size() < target:
		var before := _skels.size()
		_spawn_person(before)
		if _skels.size() == before:
			break


func _truncate_crowd_arrays(size: int) -> void:
	_phase.resize(size)
	_radius.resize(size)
	_dir.resize(size)
	_walk.resize(size)
	_anim.resize(size)


func _process(delta: float) -> void:
	if not _built:
		return
	_time += delta
	var angle := _time * 0.05
	var radius := 19.0 + sin(_time * 0.063) * 2.6
	var height := 8.6 + sin(_time * 0.041 + 1.1) * 1.1
	_camera.position = Vector3(cos(angle) * radius, height, sin(angle) * radius)
	_camera.look_at(Vector3(0.0, 2.2, 0.0), Vector3.UP)
	_update_crowd()


func _update_crowd() -> void:
	var count := _skels.size()
	for i in count:
		var ang: float = _phase[i] + _time * ORBIT_RATE * _dir[i]
		var r: float = _radius[i]
		var sk := _skels[i]
		var sa := sin(ang)
		var ca := cos(ang)
		var ph: float = _time * _walk[i] + _anim[i]
		var bob := absf(sin(ph)) * 0.02
		sk.position = Vector3(ca * r, bob, sa * r)
		var tx := -sa * _dir[i]
		var tz := ca * _dir[i]
		sk.rotation.y = atan2(-tx, -tz)
		_pose_person(sk, ph)


func _spawn_person(index: int) -> void:
	var rng := RandomNumberGenerator.new()
	rng.seed = 20251210 + index * 7919
	var variant := mini(int(rng.randf() * float(VARIANT_COUNT)), VARIANT_COUNT - 1)
	var ring := index % RING_COUNT
	var slot := int(float(index) / float(RING_COUNT))
	var radius := RING_BASE + float(ring) * RING_STEP + (rng.randf() - 0.5) * 0.5
	var phase := fmod(float(slot) * GOLDEN_ANGLE + rng.randf() * 0.7, TAU)
	var dir := 1.0 if ring % 2 == 0 else -1.0
	var height := 0.88 + rng.randf() * 0.18
	var build := 0.92 + rng.randf() * 0.16
	var anim := rng.randf() * TAU
	var walk := 2.2 * (ORBIT_RATE * radius) + 2.0 + rng.randf() * 0.8

	var sk := Skeleton3D.new()
	_apply_bones(sk)
	var mi := MeshInstance3D.new()
	mi.mesh = _person_meshes[variant]
	mi.skin = _person_skin
	mi.skeleton = NodePath("..")
	mi.custom_aabb = AABB(Vector3(-0.8, -0.1, -0.8), Vector3(1.6, 2.2, 1.6))
	mi.cast_shadow = GeometryInstance3D.SHADOW_CASTING_SETTING_ON
	sk.add_child(mi)
	sk.scale = Vector3(build, height, build)
	sk.position = Vector3(cos(phase) * radius, 0.0, sin(phase) * radius)
	sk.rotation.y = atan2(-(-sin(phase) * dir), -(cos(phase) * dir))
	add_child(sk)

	_skels.append(sk)
	_phase.append(phase)
	_radius.append(radius)
	_dir.append(dir)
	_walk.append(walk)
	_anim.append(anim)


func _pose_person(sk: Skeleton3D, ph: float) -> void:
	var s := sin(ph)
	var c := cos(ph)
	var c2 := -c
	var thigh_l := 0.48 * s
	var thigh_r := -0.48 * s
	var knee_l := -(0.10 + 0.62 * maxf(0.0, c) * maxf(0.0, c))
	var knee_r := -(0.10 + 0.62 * maxf(0.0, c2) * maxf(0.0, c2))
	var arm_l := -0.42 * s
	var arm_r := 0.42 * s
	var elbow_l := 0.28 + 0.22 * maxf(0.0, -s)
	var elbow_r := 0.28 + 0.22 * maxf(0.0, s)

	sk.set_bone_pose_rotation(B_HIPS, Quaternion(Vector3.UP, 0.10 * s) * Quaternion(Vector3.RIGHT, 0.03))
	sk.set_bone_pose_rotation(B_SPINE, Quaternion(Vector3.UP, -0.06 * s) * Quaternion(Vector3.RIGHT, 0.06))
	sk.set_bone_pose_rotation(B_CHEST, Quaternion(Vector3.UP, -0.08 * s) * Quaternion(Vector3.RIGHT, 0.02))
	sk.set_bone_pose_rotation(B_NECK, Quaternion(Vector3.RIGHT, -0.05))
	sk.set_bone_pose_rotation(B_HEAD, Quaternion(Vector3.UP, 0.06 * s) * Quaternion(Vector3.RIGHT, -0.03))

	sk.set_bone_pose_rotation(B_UARM_L, Quaternion(Vector3.RIGHT, arm_l) * Quaternion(Vector3.BACK, 0.09))
	sk.set_bone_pose_rotation(B_LARM_L, Quaternion(Vector3.RIGHT, elbow_l))
	sk.set_bone_pose_rotation(B_UARM_R, Quaternion(Vector3.RIGHT, arm_r) * Quaternion(Vector3.BACK, -0.09))
	sk.set_bone_pose_rotation(B_LARM_R, Quaternion(Vector3.RIGHT, elbow_r))

	sk.set_bone_pose_rotation(B_ULEG_L, Quaternion(Vector3.RIGHT, thigh_l))
	sk.set_bone_pose_rotation(B_LLEG_L, Quaternion(Vector3.RIGHT, knee_l))
	sk.set_bone_pose_rotation(B_FOOT_L, Quaternion(Vector3.RIGHT, -(thigh_l + knee_l) * 0.7))
	sk.set_bone_pose_rotation(B_ULEG_R, Quaternion(Vector3.RIGHT, thigh_r))
	sk.set_bone_pose_rotation(B_LLEG_R, Quaternion(Vector3.RIGHT, knee_r))
	sk.set_bone_pose_rotation(B_FOOT_R, Quaternion(Vector3.RIGHT, -(thigh_r + knee_r) * 0.7))


# ---------------------------------------------------------------------------
# Skeleton
# ---------------------------------------------------------------------------
func _build_bone_table() -> void:
	_bone_names = PackedStringArray([
		"Hips", "Spine", "Chest", "Neck", "Head",
		"UpperArm.L", "LowerArm.L", "Hand.L",
		"UpperArm.R", "LowerArm.R", "Hand.R",
		"UpperLeg.L", "LowerLeg.L", "Foot.L",
		"UpperLeg.R", "LowerLeg.R", "Foot.R",
	])
	_bone_parents = PackedInt32Array([-1, 0, 1, 2, 3, 2, 5, 6, 2, 8, 9, 0, 11, 12, 0, 14, 15])
	_bone_offsets = [
		Vector3(0.0, 0.98, 0.0),
		Vector3(0.0, 0.13, 0.0),
		Vector3(0.0, 0.21, 0.0),
		Vector3(0.0, 0.19, 0.0),
		Vector3(0.0, 0.07, 0.0),
		Vector3(0.20, 0.16, 0.0), Vector3(0.0, -0.30, 0.0), Vector3(0.0, -0.27, 0.0),
		Vector3(-0.20, 0.16, 0.0), Vector3(0.0, -0.30, 0.0), Vector3(0.0, -0.27, 0.0),
		Vector3(0.11, -0.05, 0.0), Vector3(0.0, -0.44, 0.0), Vector3(0.0, -0.43, 0.0),
		Vector3(-0.11, -0.05, 0.0), Vector3(0.0, -0.44, 0.0), Vector3(0.0, -0.43, 0.0),
	]
	_bone_pos.clear()
	for b in _bone_names.size():
		var p: Vector3 = _bone_offsets[b]
		if _bone_parents[b] >= 0:
			p += _bone_pos[_bone_parents[b]]
		_bone_pos.append(p)


func _apply_bones(sk: Skeleton3D) -> void:
	for b in _bone_names.size():
		sk.add_bone(_bone_names[b])
		sk.set_bone_parent(b, _bone_parents[b])
		sk.set_bone_rest(b, Transform3D(Basis(), _bone_offsets[b]))
		sk.set_bone_pose_position(b, _bone_offsets[b])


# ---------------------------------------------------------------------------
# People meshes (built once, shared by every person of that variant)
# ---------------------------------------------------------------------------
func _build_person_assets() -> void:
	var template := Skeleton3D.new()
	_apply_bones(template)
	_person_skin = template.create_skin_from_rest_transforms()
	template.free()
	for v in VARIANT_COUNT:
		var skin_c: Color = SKIN_TONES[v % SKIN_TONES.size()]
		var hair_c: Color = HAIR_COLORS[(v * 3 + 1) % HAIR_COLORS.size()]
		var shirt_c: Color = SHIRT_COLORS[v % SHIRT_COLORS.size()]
		var pants_c: Color = TROUSER_COLORS[(v + (v >> 1)) % TROUSER_COLORS.size()]
		var shoe_c: Color = SHOE_COLORS[v % SHOE_COLORS.size()]
		var sleeve := 0.30 + float((v * 5) % 3) * 0.3
		var style := v % 3
		_person_meshes.append(_build_person_mesh(skin_c, hair_c, shirt_c, pants_c, shoe_c, sleeve, style))


func _build_person_mesh(skin_c: Color, hair_c: Color, shirt_c: Color, pants_c: Color, shoe_c: Color, sleeve: float, style: int) -> ArrayMesh:
	var st := SurfaceTool.new()
	st.begin(Mesh.PRIMITIVE_TRIANGLES)
	var v := 0
	v = _add_torso(st, v, shirt_c, pants_c)
	v = _add_legs(st, v, pants_c, shoe_c)
	v = _add_arms(st, v, skin_c, shirt_c, sleeve)
	v = _add_head(st, v, skin_c, hair_c, style)
	var mesh := st.commit()
	mesh.surface_set_material(0, _mat_person)
	return mesh


func _add_torso(st: SurfaceTool, base: int, shirt_c: Color, pants_c: Color) -> int:
	var ys := PackedFloat32Array([0.90, 0.98, 1.06, 1.16, 1.28, 1.38, 1.46])
	var radii := PackedFloat32Array([0.150, 0.140, 0.138, 0.150, 0.168, 0.176, 0.170])
	var colors: Array[Color] = []
	var binds: Array = []
	for r in ys.size():
		var y: float = ys[r]
		colors.append(pants_c if y < 1.02 else shirt_c)
		binds.append(_torso_bind(y))
	var v := _add_tube(st, base, 0.0, 0.0, ys, radii, radii, 12, colors, binds, 1.18, 0.72, true, true)
	return v


func _torso_bind(y: float) -> Array:
	if y < 1.04:
		return _weights(B_HIPS, B_SPINE, B_SPINE, B_SPINE, 1.0, 0.0, 0.0, 0.0)
	if y < 1.22:
		var t := smoothstep(1.04, 1.22, y)
		return _weights(B_HIPS, B_SPINE, B_CHEST, B_CHEST, 1.0 - t, t, 0.0, 0.0)
	var t2 := smoothstep(1.22, 1.36, y)
	return _weights(B_SPINE, B_CHEST, B_CHEST, B_CHEST, 1.0 - t2, t2, 0.0, 0.0)


func _add_legs(st: SurfaceTool, base: int, pants_c: Color, shoe_c: Color) -> int:
	var v := base
	for side in 2:
		var sx := 0.11 if side == 0 else -0.11
		var upper := B_ULEG_L if side == 0 else B_ULEG_R
		var lower := B_LLEG_L if side == 0 else B_LLEG_R
		var foot := B_FOOT_L if side == 0 else B_FOOT_R

		v = _add_ellipsoid(st, v, Vector3(sx, 0.93, 0.0), Vector3(0.085, 0.075, 0.088), 8, 4, pants_c,
				_weights(B_HIPS, upper, upper, upper, 0.40, 0.60, 0.0, 0.0))

		var thigh_y := PackedFloat32Array([0.93, 0.80, 0.66, 0.50])
		var thigh_r := PackedFloat32Array([0.082, 0.075, 0.067, 0.060])
		var thigh_colors: Array[Color] = [pants_c, pants_c, pants_c, pants_c]
		var thigh_binds: Array = []
		for r in thigh_y.size():
			var t := (0.93 - thigh_y[r]) / 0.43
			thigh_binds.append(_limb_bind(t, B_HIPS, upper, lower))
		v = _add_tube(st, v, sx, 0.0, thigh_y, thigh_r, thigh_r, 10, thigh_colors, thigh_binds, 1.0, 1.0, false, false)

		v = _add_ellipsoid(st, v, Vector3(sx, 0.495, 0.0), Vector3(0.065, 0.062, 0.066), 8, 4, pants_c,
				_weights(upper, lower, lower, lower, 0.50, 0.50, 0.0, 0.0))

		var shin_y := PackedFloat32Array([0.50, 0.38, 0.25, 0.08])
		var shin_r := PackedFloat32Array([0.060, 0.055, 0.048, 0.042])
		var shin_colors: Array[Color] = [pants_c, pants_c, pants_c, pants_c]
		var shin_binds: Array = []
		for r in shin_y.size():
			var t := (0.50 - shin_y[r]) / 0.38
			shin_binds.append(_limb_bind(t, upper, lower, foot))
		v = _add_tube(st, v, sx, 0.0, shin_y, shin_r, shin_r, 10, shin_colors, shin_binds, 1.0, 1.0, false, false)

		v = _add_box(st, v, Vector3(sx, 0.055, -0.05), Vector3(0.055, 0.055, 0.13), shoe_c,
				_weights(foot, foot, foot, foot, 1.0, 0.0, 0.0, 0.0))
	return v


func _add_arms(st: SurfaceTool, base: int, skin_c: Color, shirt_c: Color, sleeve: float) -> int:
	var v := base
	var long_sleeve := sleeve > 0.85
	for side in 2:
		var sx := 0.20 if side == 0 else -0.20
		var upper := B_UARM_L if side == 0 else B_UARM_R
		var lower := B_LARM_L if side == 0 else B_LARM_R
		var hand := B_HAND_L if side == 0 else B_HAND_R

		v = _add_ellipsoid(st, v, Vector3(sx, 1.475, 0.0), Vector3(0.072, 0.068, 0.075), 8, 4, shirt_c,
				_weights(B_CHEST, upper, upper, upper, 0.45, 0.55, 0.0, 0.0))

		var upper_y := PackedFloat32Array([1.47, 1.38, 1.28, 1.19])
		var upper_r := PackedFloat32Array([0.058, 0.054, 0.050, 0.047])
		var upper_colors: Array[Color] = []
		var upper_binds: Array = []
		for r in upper_y.size():
			var t := (1.47 - upper_y[r]) / 0.28
			upper_colors.append(shirt_c if t < sleeve else skin_c)
			upper_binds.append(_limb_bind(t, B_CHEST, upper, lower))
		v = _add_tube(st, v, sx, 0.0, upper_y, upper_r, upper_r, 10, upper_colors, upper_binds, 1.0, 1.0, false, false)

		var elbow_col := shirt_c if long_sleeve else skin_c
		v = _add_ellipsoid(st, v, Vector3(sx, 1.18, 0.0), Vector3(0.050, 0.052, 0.050), 8, 4, elbow_col,
				_weights(upper, lower, lower, lower, 0.50, 0.50, 0.0, 0.0))

		var lower_y := PackedFloat32Array([1.18, 1.09, 1.00, 0.92])
		var lower_r := PackedFloat32Array([0.048, 0.045, 0.041, 0.036])
		var lower_colors: Array[Color] = []
		var lower_binds: Array = []
		for r in lower_y.size():
			var t := (1.18 - lower_y[r]) / 0.26
			lower_colors.append(shirt_c if (long_sleeve and t < 0.45) else skin_c)
			lower_binds.append(_limb_bind(t, upper, lower, hand))
		v = _add_tube(st, v, sx, 0.0, lower_y, lower_r, lower_r, 10, lower_colors, lower_binds, 1.0, 1.0, false, false)

		v = _add_ellipsoid(st, v, Vector3(sx, 0.875, 0.0), Vector3(0.043, 0.062, 0.038), 8, 4, skin_c,
				_weights(hand, hand, hand, hand, 1.0, 0.0, 0.0, 0.0))
	return v


func _add_head(st: SurfaceTool, base: int, skin_c: Color, hair_c: Color, style: int) -> int:
	var v := base
	var head_bind := _weights(B_HEAD, B_HEAD, B_HEAD, B_HEAD, 1.0, 0.0, 0.0, 0.0)
	var neck_bind := _weights(B_NECK, B_NECK, B_NECK, B_NECK, 1.0, 0.0, 0.0, 0.0)
	var neck_y := PackedFloat32Array([1.42, 1.49, 1.56])
	var neck_r := PackedFloat32Array([0.050, 0.047, 0.046])
	var neck_colors: Array[Color] = [skin_c, skin_c, skin_c]
	var neck_binds: Array = [neck_bind, neck_bind, neck_bind]
	v = _add_tube(st, v, 0.0, 0.0, neck_y, neck_r, neck_r, 8, neck_colors, neck_binds, 1.0, 1.0, false, false)

	v = _add_ellipsoid(st, v, Vector3(0.0, 1.635, 0.0), Vector3(0.105, 0.125, 0.110), 12, 7, skin_c, head_bind)

	v = _add_ellipsoid(st, v, Vector3(0.0, 1.655, 0.03), Vector3(0.112, 0.108, 0.105), 12, 6, hair_c, head_bind)
	if style == 1:
		v = _add_ellipsoid(st, v, Vector3(0.0, 1.67, 0.125), Vector3(0.055, 0.055, 0.055), 8, 4, hair_c, head_bind)
	elif style == 2:
		v = _add_ellipsoid(st, v, Vector3(0.0, 1.53, 0.045), Vector3(0.10, 0.13, 0.072), 10, 5, hair_c, head_bind)
	return v


func _limb_bind(t: float, parent_bone: int, bone: int, child_bone: int) -> Array:
	var wp := 0.0
	var wc := 0.0
	if parent_bone >= 0:
		wp = clampf((0.16 - t) / 0.16, 0.0, 1.0) * 0.45
	if child_bone >= 0:
		wc = clampf((t - 0.84) / 0.16, 0.0, 1.0) * 0.45
	return _weights(parent_bone, bone, child_bone, bone, wp, 1.0 - wp - wc, wc, 0.0)


func _weights(b0: int, b1: int, b2: int, b3: int, w0: float, w1: float, w2: float, w3: float) -> Array:
	var sum := w0 + w1 + w2 + w3
	if sum <= 0.0001:
		sum = 1.0
	return [
		PackedInt32Array([b0, b1, b2, b3]),
		PackedFloat32Array([w0 / sum, w1 / sum, w2 / sum, w3 / sum]),
	]


# --- primitive builders (indexed, explicit smooth normals) -----------------
func _vtx(st: SurfaceTool, p: Vector3, n: Vector3, c: Color, bones, weights) -> void:
	st.set_color(c)
	st.set_normal(n)
	st.set_bones(bones)
	st.set_weights(weights)
	st.add_vertex(p)


func _quad(st: SurfaceTool, a: int, b: int, c: int, d: int) -> void:
	st.add_index(a)
	st.add_index(b)
	st.add_index(c)
	st.add_index(a)
	st.add_index(c)
	st.add_index(d)


func _add_tube(st: SurfaceTool, base: int, cx: float, cz: float, ys: PackedFloat32Array, rx: PackedFloat32Array, rz: PackedFloat32Array, sides: int, colors: Array, binds: Array, xs: float, zs: float, cap_top: bool, cap_bottom: bool) -> int:
	var v := base
	for r in ys.size():
		var y: float = ys[r]
		var color: Color = colors[r]
		var bind: Array = binds[r]
		var ax: float = maxf(rx[r] * xs, 0.0001)
		var az: float = maxf(rz[r] * zs, 0.0001)
		for i in sides:
			var a := TAU * float(i) / float(sides)
			var ca := cos(a)
			var sa := sin(a)
			var p := Vector3(cx + ca * ax, y, cz + sa * az)
			var n := Vector3(ca / ax, 0.0, sa / az).normalized()
			_vtx(st, p, n, color, bind[0], bind[1])
	for r in ys.size() - 1:
		for i in sides:
			var i0 := v + r * sides + i
			var i1 := v + r * sides + (i + 1) % sides
			var i2 := v + (r + 1) * sides + i
			var i3 := v + (r + 1) * sides + (i + 1) % sides
			_quad(st, i0, i1, i2, i3)
	v += ys.size() * sides
	if cap_top:
		var color: Color = colors[colors.size() - 1]
		var bind: Array = binds[binds.size() - 1]
		_vtx(st, Vector3(cx, ys[ys.size() - 1], cz), Vector3.UP, color, bind[0], bind[1])
		var ring := base + (ys.size() - 1) * sides
		for i in sides:
			st.add_index(v)
			st.add_index(ring + i)
			st.add_index(ring + (i + 1) % sides)
		v += 1
	if cap_bottom:
		var color_b: Color = colors[0]
		var bind_b: Array = binds[0]
		_vtx(st, Vector3(cx, ys[0], cz), Vector3.DOWN, color_b, bind_b[0], bind_b[1])
		for i in sides:
			st.add_index(v)
			st.add_index(base + (i + 1) % sides)
			st.add_index(base + i)
		v += 1
	return v


func _add_ellipsoid(st: SurfaceTool, base: int, center: Vector3, radii: Vector3, seg: int, rings: int, color: Color, bind: Array) -> int:
	var v := base
	for j in rings + 1:
		var phi := -PI * 0.5 + PI * float(j) / float(rings)
		var y := sin(phi)
		var rr := cos(phi)
		for i in seg:
			var th := TAU * float(i) / float(seg)
			var p := Vector3(rr * cos(th) * radii.x, y * radii.y, rr * sin(th) * radii.z)
			var n := Vector3(p.x / (radii.x * radii.x), p.y / (radii.y * radii.y), p.z / (radii.z * radii.z)).normalized()
			_vtx(st, center + p, n, color, bind[0], bind[1])
	for j in rings:
		for i in seg:
			var i0 := v + j * seg + i
			var i1 := v + j * seg + (i + 1) % seg
			var i2 := v + (j + 1) * seg + i
			var i3 := v + (j + 1) * seg + (i + 1) % seg
			_quad(st, i0, i1, i2, i3)
	return v + (rings + 1) * seg


func _add_box(st: SurfaceTool, base: int, center: Vector3, half: Vector3, color: Color, bind: Array) -> int:
	var v := base
	var dirs: Array[Vector3] = [Vector3.RIGHT, Vector3.LEFT, Vector3.UP, Vector3.DOWN, Vector3.BACK, Vector3.FORWARD]
	for d in dirs:
		var n := d
		var u := Vector3.UP if absf(n.y) < 0.5 else Vector3.RIGHT
		var w := n.cross(u).normalized()
		u = w.cross(n).normalized()
		var su := absf(u.x) * half.x + absf(u.y) * half.y + absf(u.z) * half.z
		var sw := absf(w.x) * half.x + absf(w.y) * half.y + absf(w.z) * half.z
		var c := center + Vector3(n.x * half.x, n.y * half.y, n.z * half.z)
		_vtx(st, c - u * su - w * sw, n, color, bind[0], bind[1])
		_vtx(st, c + u * su - w * sw, n, color, bind[0], bind[1])
		_vtx(st, c + u * su + w * sw, n, color, bind[0], bind[1])
		_vtx(st, c - u * su + w * sw, n, color, bind[0], bind[1])
		_quad(st, v, v + 1, v + 2, v + 3)
		v += 4
	return v


# ---------------------------------------------------------------------------
# Environment, sky, light and ground
# ---------------------------------------------------------------------------
func _build_environment() -> void:
	var sky_mat := ProceduralSkyMaterial.new()
	sky_mat.sky_top_color = Color(0.15, 0.31, 0.62)
	sky_mat.sky_horizon_color = Color(0.68, 0.77, 0.87)
	sky_mat.sky_curve = 0.12
	sky_mat.sky_energy_multiplier = 0.95
	sky_mat.ground_bottom_color = Color(0.18, 0.16, 0.14)
	sky_mat.ground_horizon_color = Color(0.58, 0.55, 0.50)
	sky_mat.ground_energy_multiplier = 0.6
	sky_mat.sun_angle_max = 9.0
	sky_mat.sun_curve = 0.12
	var sky := Sky.new()
	sky.sky_material = sky_mat

	var env := Environment.new()
	env.background_mode = Environment.BG_SKY
	env.sky = sky
	env.ambient_light_source = Environment.AMBIENT_SOURCE_SKY
	env.ambient_light_sky_contribution = 1.0
	env.ambient_light_energy = 0.55
	env.reflected_light_source = Environment.REFLECTION_SOURCE_SKY
	env.tonemap_mode = Environment.TONE_MAPPER_ACES
	env.tonemap_exposure = 1.0
	env.tonemap_white = 6.0
	env.glow_enabled = USE_GLOW
	env.glow_intensity = 0.35
	env.glow_bloom = 0.05
	env.glow_hdr_threshold = 1.1
	env.glow_blend_mode = Environment.GLOW_BLEND_MODE_SOFTLIGHT
	env.ssao_enabled = USE_SSAO
	env.ssr_enabled = USE_SSR
	env.adjustment_enabled = true
	env.adjustment_brightness = 1.0
	env.adjustment_contrast = 1.05
	env.adjustment_saturation = 1.08
	env.fog_enabled = USE_FOG
	env.fog_light_color = Color(0.72, 0.78, 0.86)
	env.fog_light_energy = 0.9
	env.fog_density = 0.0032
	env.fog_sky_affect = 0.35
	env.fog_aerial_perspective = 0.4

	var world := WorldEnvironment.new()
	world.environment = env
	add_child(world)

	var sun := DirectionalLight3D.new()
	sun.light_color = Color(1.0, 0.95, 0.86)
	sun.light_energy = 1.55
	sun.shadow_enabled = USE_SHADOWS
	sun.directional_shadow_mode = DirectionalLight3D.SHADOW_PARALLEL_4_SPLITS
	sun.directional_shadow_max_distance = 90.0
	sun.shadow_bias = 0.05
	sun.shadow_normal_bias = 2.0
	sun.rotation_degrees = Vector3(-55.0, -35.0, 0.0)
	add_child(sun)


func _build_ground() -> void:
	var cobble := _cobble_noise()

	var albedo := NoiseTexture2D.new()
	albedo.width = 512
	albedo.height = 512
	albedo.seamless = true
	albedo.noise = cobble
	albedo.color_ramp = _cobble_ramp()
	albedo.generate_mipmaps = true

	var normal := NoiseTexture2D.new()
	normal.width = 512
	normal.height = 512
	normal.seamless = true
	normal.noise = cobble
	normal.as_normal_map = true
	normal.bump_strength = 3.5
	normal.generate_mipmaps = true

	var rough := NoiseTexture2D.new()
	rough.width = 512
	rough.height = 512
	rough.seamless = true
	rough.noise = cobble
	rough.color_ramp = _roughness_ramp(0.55, 0.95)
	rough.generate_mipmaps = true

	_mat_ground = StandardMaterial3D.new()
	_mat_ground.albedo_texture = albedo
	_mat_ground.normal_enabled = true
	_mat_ground.normal_texture = normal
	_mat_ground.normal_scale = 0.9
	_mat_ground.roughness_texture = rough
	_mat_ground.roughness = 1.0
	_mat_ground.metallic = 0.0
	_mat_ground.uv1_scale = Vector3(36.0, 36.0, 36.0)
	_mat_ground.uv1_triplanar = false

	var plane := PlaneMesh.new()
	plane.size = Vector2(300.0, 300.0)
	var ground := MeshInstance3D.new()
	ground.mesh = plane
	ground.material_override = _mat_ground
	ground.cast_shadow = GeometryInstance3D.SHADOW_CASTING_SETTING_OFF
	add_child(ground)


func _cobble_noise() -> FastNoiseLite:
	var n := FastNoiseLite.new()
	n.seed = 351
	n.noise_type = FastNoiseLite.TYPE_CELLULAR
	n.frequency = 0.055
	n.cellular_distance_function = FastNoiseLite.DISTANCE_EUCLIDEAN
	n.cellular_return_type = FastNoiseLite.RETURN_DISTANCE
	n.cellular_jitter = 0.85
	n.fractal_type = FastNoiseLite.FRACTAL_NONE
	return n


func _cobble_ramp() -> Gradient:
	var g := Gradient.new()
	g.offsets = PackedFloat32Array([0.0, 0.38, 0.62, 1.0])
	g.colors = PackedColorArray([
		Color(0.66, 0.63, 0.57),
		Color(0.55, 0.53, 0.48),
		Color(0.34, 0.33, 0.30),
		Color(0.22, 0.21, 0.19),
	])
	return g


func _roughness_ramp(low: float, high: float) -> Gradient:
	var g := Gradient.new()
	g.offsets = PackedFloat32Array([0.0, 1.0])
	g.colors = PackedColorArray([
		Color(low, low, low),
		Color(high, high, high),
	])
	return g


func _stone_noise() -> FastNoiseLite:
	var n := FastNoiseLite.new()
	n.seed = 911
	n.noise_type = FastNoiseLite.TYPE_SIMPLEX_SMOOTH
	n.frequency = 0.018
	n.fractal_type = FastNoiseLite.FRACTAL_FBM
	n.fractal_octaves = 4
	return n


# ---------------------------------------------------------------------------
# Materials
# ---------------------------------------------------------------------------
func _make_materials() -> void:
	var stone := _stone_noise()
	var wall_albedo := NoiseTexture2D.new()
	wall_albedo.width = 256
	wall_albedo.height = 256
	wall_albedo.seamless = true
	wall_albedo.noise = stone
	wall_albedo.color_ramp = _wall_ramp()
	wall_albedo.generate_mipmaps = true

	var wall_normal := NoiseTexture2D.new()
	wall_normal.width = 256
	wall_normal.height = 256
	wall_normal.seamless = true
	wall_normal.noise = stone
	wall_normal.as_normal_map = true
	wall_normal.bump_strength = 2.0
	wall_normal.generate_mipmaps = true

	var wall_rough := NoiseTexture2D.new()
	wall_rough.width = 256
	wall_rough.height = 256
	wall_rough.seamless = true
	wall_rough.noise = stone
	wall_rough.color_ramp = _roughness_ramp(0.7, 0.95)
	wall_rough.generate_mipmaps = true

	_mat_wall = StandardMaterial3D.new()
	_mat_wall.albedo_texture = wall_albedo
	_mat_wall.albedo_color = Color(1.0, 0.97, 0.92)
	_mat_wall.normal_enabled = true
	_mat_wall.normal_texture = wall_normal
	_mat_wall.normal_scale = 0.6
	_mat_wall.roughness_texture = wall_rough
	_mat_wall.roughness = 1.0
	_mat_wall.metallic = 0.0
	_mat_wall.uv1_triplanar = true
	_mat_wall.uv1_world_triplanar = true
	_mat_wall.uv1_scale = Vector3(0.45, 0.45, 0.45)

	_mat_paint = _mat_wall.duplicate()
	_mat_paint.albedo_color = Color(1.0, 1.0, 1.0)
	_mat_paint.vertex_color_use_as_albedo = true
	_mat_paint.vertex_color_is_srgb = true

	_mat_cream = StandardMaterial3D.new()
	_mat_cream.albedo_color = Color(0.86, 0.82, 0.74)
	_mat_cream.roughness = 0.72
	_mat_cream.metallic = 0.0

	_mat_roof = StandardMaterial3D.new()
	_mat_roof.albedo_color = Color(0.52, 0.25, 0.17)
	_mat_roof.roughness = 0.85

	_mat_window = StandardMaterial3D.new()
	_mat_window.albedo_color = Color(0.045, 0.065, 0.09)
	_mat_window.metallic = 0.75
	_mat_window.roughness = 0.12

	_mat_door = StandardMaterial3D.new()
	_mat_door.albedo_color = Color(0.18, 0.11, 0.07)
	_mat_door.roughness = 0.7

	_mat_banner = StandardMaterial3D.new()
	_mat_banner.albedo_color = Color.WHITE
	_mat_banner.vertex_color_use_as_albedo = true
	_mat_banner.vertex_color_is_srgb = true
	_mat_banner.roughness = 0.9
	_mat_banner.cull_mode = BaseMaterial3D.CULL_DISABLED

	_mat_wood = StandardMaterial3D.new()
	_mat_wood.albedo_color = Color(0.26, 0.18, 0.11)
	_mat_wood.roughness = 0.9

	_mat_metal = StandardMaterial3D.new()
	_mat_metal.albedo_color = Color(0.10, 0.10, 0.11)
	_mat_metal.metallic = 0.75
	_mat_metal.roughness = 0.38

	_mat_lantern = StandardMaterial3D.new()
	_mat_lantern.albedo_color = Color(1.0, 0.88, 0.66)
	_mat_lantern.roughness = 0.35
	_mat_lantern.emission_enabled = true
	_mat_lantern.emission = Color(1.0, 0.82, 0.5)
	_mat_lantern.emission_energy_multiplier = 1.6

	_mat_foliage = StandardMaterial3D.new()
	_mat_foliage.albedo_color = Color.WHITE
	_mat_foliage.vertex_color_use_as_albedo = true
	_mat_foliage.vertex_color_is_srgb = true
	_mat_foliage.roughness = 0.95
	_mat_foliage.metallic = 0.0

	_mat_fountain = StandardMaterial3D.new()
	_mat_fountain.albedo_color = Color(0.80, 0.78, 0.72)
	_mat_fountain.roughness = 0.55
	_mat_fountain.metallic = 0.0

	_mat_water = StandardMaterial3D.new()
	_mat_water.albedo_color = Color(0.10, 0.27, 0.34, 0.86)
	_mat_water.transparency = BaseMaterial3D.TRANSPARENCY_ALPHA
	_mat_water.metallic = 0.25
	_mat_water.roughness = 0.05
	_mat_water.emission_enabled = true
	_mat_water.emission = Color(0.04, 0.14, 0.20)
	_mat_water.emission_energy_multiplier = 0.35

	_mat_hill = StandardMaterial3D.new()
	_mat_hill.albedo_color = Color(0.33, 0.42, 0.31)
	_mat_hill.roughness = 1.0

	_mat_person = StandardMaterial3D.new()
	_mat_person.albedo_color = Color.WHITE
	_mat_person.vertex_color_use_as_albedo = true
	_mat_person.vertex_color_is_srgb = true
	_mat_person.roughness = 0.72
	_mat_person.metallic = 0.0
	_mat_person.cull_mode = BaseMaterial3D.CULL_DISABLED


func _wall_ramp() -> Gradient:
	var g := Gradient.new()
	g.offsets = PackedFloat32Array([0.0, 0.55, 1.0])
	g.colors = PackedColorArray([
		Color(0.62, 0.57, 0.50),
		Color(0.80, 0.75, 0.67),
		Color(0.92, 0.88, 0.81),
	])
	return g


# ---------------------------------------------------------------------------
# Static geometry (gathered as transforms, flushed into MultiMeshes)
# ---------------------------------------------------------------------------
func _box_tf(pos: Vector3, size: Vector3, basis := Basis()) -> Transform3D:
	return Transform3D(basis * Basis.from_scale(size), pos)


func _build_arcades() -> void:
	var count := 12
	var radius := 27.0
	for b in count:
		var ang := TAU * float(b) / float(count) + 0.12
		var bt := Transform3D(Basis(Vector3.UP, PI * 0.5 - ang), Vector3(cos(ang) * radius, 0.0, sin(ang) * radius))
		_build_facade(bt, b)


func _build_facade(bt: Transform3D, index: int) -> void:
	var xs: Array[float] = [-3.6, -1.2, 1.2, 3.6]

	# main wall behind the colonnade
	_mm_wall.append(bt * _box_tf(Vector3(0.0, 4.4, 1.9), Vector3(10.2, 8.8, 1.4)))

	# columns with base and capital
	for x in xs:
		_mm_cream_cyl.append(bt * Transform3D(Basis.from_scale(Vector3(0.34, 4.4, 0.34)), Vector3(x, 2.2, 0.0)))
		_mm_cream.append(bt * _box_tf(Vector3(x, 0.16, 0.0), Vector3(0.95, 0.32, 0.95)))
		_mm_cream.append(bt * _box_tf(Vector3(x, 4.52, 0.0), Vector3(0.95, 0.26, 0.95)))

	# three semicircular arches made of overlapping stone blocks
	for i in 3:
		var mid := (xs[i] + xs[i + 1]) * 0.5
		var r := 1.2
		for s in 9:
			var a := PI * (float(s) + 0.5) / 9.0
			var center := Vector3(mid + cos(a) * r, 4.4 + sin(a) * r, 0.0)
			var rot := Basis(Vector3.BACK, a)
			_mm_cream.append(bt * _box_tf(center, Vector3(0.5, 0.44, 0.55), rot))

	# entablature, painted upper floor and cornice
	_mm_cream.append(bt * _box_tf(Vector3(0.0, 6.0, 0.6), Vector3(10.4, 0.9, 1.8)))
	_mm_paint.append(bt * _box_tf(Vector3(0.0, 7.75, 1.5), Vector3(9.6, 2.6, 1.0)))
	_mm_paint_colors.append(PAINT_COLORS[index % PAINT_COLORS.size()])
	_mm_cream.append(bt * _box_tf(Vector3(0.0, 6.48, 0.9), Vector3(10.0, 0.18, 1.9)))

	# windows on the upper floor
	for w in 3:
		var x := -2.9 + 2.9 * float(w)
		_mm_cream.append(bt * _box_tf(Vector3(x, 7.7, 0.96), Vector3(1.7, 2.0, 0.16)))
		_mm_window.append(bt * _box_tf(Vector3(x, 7.7, 0.88), Vector3(1.35, 1.65, 0.12)))

	# roof slab
	_mm_roof.append(bt * _box_tf(Vector3(0.0, 9.2, 1.2), Vector3(10.3, 0.4, 2.6)))

	# shop doors in the arcade openings
	for d in 3:
		var x := (xs[d] + xs[d + 1]) * 0.5
		_mm_door.append(bt * _box_tf(Vector3(x, 1.4, 1.18), Vector3(1.5, 2.8, 0.12)))

	# hanging banners in front of two bays
	for bg in 2:
		var x := -2.4 + 4.8 * float(bg)
		_mm_banner.append(bt * _box_tf(Vector3(x, 4.35, -0.35), Vector3(1.5, 2.6, 0.02)))
		_mm_banner_colors.append(BANNER_COLORS[(index * 2 + bg) % BANNER_COLORS.size()])


func _build_trees_and_lamps() -> void:
	var lamp_count := 12
	for i in lamp_count:
		var ang := TAU * float(i) / float(lamp_count)
		var p := Vector3(cos(ang) * 21.0, 0.0, sin(ang) * 21.0)
		_mm_metal_cyl.append(Transform3D(Basis.from_scale(Vector3(0.07, 4.4, 0.07)), p + Vector3(0.0, 2.2, 0.0)))
		_mm_metal_cyl.append(Transform3D(Basis.from_scale(Vector3(0.20, 0.28, 0.20)), p + Vector3(0.0, 0.14, 0.0)))
		_mm_lantern.append(Transform3D(Basis.from_scale(Vector3(0.26, 0.32, 0.26)), p + Vector3(0.0, 4.52, 0.0)))

	var tree_count := 6
	for i in tree_count:
		var ang := TAU * float(i) / float(tree_count) + PI / 6.0
		var p := Vector3(cos(ang) * 23.4, 0.0, sin(ang) * 23.4)
		_mm_trunk.append(Transform3D(Basis.from_scale(Vector3(0.19, 2.6, 0.19)), p + Vector3(0.0, 1.3, 0.0)))
		for f in 3:
			var off := Vector3(cos(f * 2.1) * 0.65, 3.0 + float(f) * 0.55, sin(f * 2.1) * 0.65)
			var sc := Vector3(1.5, 1.25, 1.5) * (1.0 - float(f) * 0.12)
			_mm_foliage.append(Transform3D(Basis.from_scale(sc), p + off))
			_mm_foliage_colors.append(FOLIAGE_COLORS[(i + f) % FOLIAGE_COLORS.size()])


func _build_benches() -> void:
	for i in 4:
		var ang := TAU * float(i) / 4.0 + PI / 4.0
		var p := Vector3(cos(ang) * 4.9, 0.0, sin(ang) * 4.9)
		var bt := Transform3D(Basis(Vector3.UP, PI * 0.5 - ang), p)
		_mm_cream.append(bt * _box_tf(Vector3(0.0, 0.45, 0.0), Vector3(1.7, 0.09, 0.55)))
		_mm_cream.append(bt * _box_tf(Vector3(0.0, 0.75, 0.26), Vector3(1.7, 0.48, 0.08)))
		_mm_cream.append(bt * _box_tf(Vector3(-0.7, 0.22, 0.0), Vector3(0.1, 0.44, 0.48)))
		_mm_cream.append(bt * _box_tf(Vector3(0.7, 0.22, 0.0), Vector3(0.1, 0.44, 0.48)))


func _build_hills() -> void:
	var mesh := CylinderMesh.new()
	mesh.top_radius = 4.0
	mesh.bottom_radius = 46.0
	mesh.height = 34.0
	mesh.radial_segments = 10
	mesh.rings = 1
	for i in 10:
		var ang := TAU * float(i) / 10.0 + 0.25
		var p := Vector3(cos(ang) * 104.0, 12.0, sin(ang) * 104.0)
		var inst := MeshInstance3D.new()
		inst.mesh = mesh
		inst.material_override = _mat_hill
		inst.scale = Vector3(1.0 + 0.35 * float(i % 3), 0.7 + 0.18 * float(i % 4), 1.0 + 0.3 * float(i % 2))
		inst.position = p
		inst.cast_shadow = GeometryInstance3D.SHADOW_CASTING_SETTING_OFF
		add_child(inst)


func _flush_static_geometry() -> void:
	var box := BoxMesh.new()
	box.size = Vector3.ONE
	var cyl := CylinderMesh.new()
	cyl.top_radius = 1.0
	cyl.bottom_radius = 1.0
	cyl.height = 1.0
	cyl.radial_segments = 12
	cyl.rings = 1
	var sphere := SphereMesh.new()
	sphere.radius = 1.0
	sphere.height = 2.0
	sphere.radial_segments = 10
	sphere.rings = 6

	_add_multimesh(box, _mat_wall, _mm_wall)
	_add_multimesh(box, _mat_paint, _mm_paint, _mm_paint_colors)
	_add_multimesh(box, _mat_cream, _mm_cream)
	_add_multimesh(cyl, _mat_cream, _mm_cream_cyl)
	_add_multimesh(box, _mat_roof, _mm_roof)
	_add_multimesh(box, _mat_window, _mm_window)
	_add_multimesh(box, _mat_door, _mm_door)
	_add_multimesh(box, _mat_banner, _mm_banner, _mm_banner_colors)
	_add_multimesh(cyl, _mat_wood, _mm_trunk)
	_add_multimesh(cyl, _mat_metal, _mm_metal_cyl)
	_add_multimesh(sphere, _mat_lantern, _mm_lantern)
	_add_multimesh(sphere, _mat_foliage, _mm_foliage, _mm_foliage_colors)


func _add_multimesh(mesh: Mesh, material: Material, transforms: Array[Transform3D], colors: Array[Color] = []) -> void:
	if transforms.is_empty():
		return
	var mm := MultiMesh.new()
	mm.transform_format = MultiMesh.TRANSFORM_3D
	mm.use_colors = not colors.is_empty()
	mm.mesh = mesh
	mm.instance_count = transforms.size()
	for i in transforms.size():
		mm.set_instance_transform(i, transforms[i])
		if mm.use_colors:
			mm.set_instance_color(i, colors[i])
	var inst := MultiMeshInstance3D.new()
	inst.multimesh = mm
	inst.material_override = material
	add_child(inst)


# ---------------------------------------------------------------------------
# Fountain
# ---------------------------------------------------------------------------
func _build_fountain() -> void:
	var step := CylinderMesh.new()
	step.top_radius = 3.3
	step.bottom_radius = 3.45
	step.height = 0.18
	step.radial_segments = 40
	_add_mesh(step, _mat_fountain, Vector3(0.0, 0.09, 0.0))

	var basin := CylinderMesh.new()
	basin.top_radius = 2.5
	basin.bottom_radius = 2.4
	basin.height = 0.72
	basin.radial_segments = 40
	_add_mesh(basin, _mat_fountain, Vector3(0.0, 0.54, 0.0))

	var rim := TorusMesh.new()
	rim.inner_radius = 2.38
	rim.outer_radius = 2.58
	rim.rings = 40
	rim.ring_segments = 8
	_add_mesh(rim, _mat_fountain, Vector3(0.0, 0.93, 0.0))

	var water := CylinderMesh.new()
	water.top_radius = 2.34
	water.bottom_radius = 2.34
	water.height = 0.05
	water.radial_segments = 40
	_add_mesh(water, _mat_water, Vector3(0.0, 0.93, 0.0), false)

	var pedestal := CylinderMesh.new()
	pedestal.top_radius = 0.45
	pedestal.bottom_radius = 0.62
	pedestal.height = 1.1
	pedestal.radial_segments = 20
	_add_mesh(pedestal, _mat_fountain, Vector3(0.0, 0.88, 0.0))

	var column := CylinderMesh.new()
	column.top_radius = 0.20
	column.bottom_radius = 0.26
	column.height = 0.95
	column.radial_segments = 16
	_add_mesh(column, _mat_fountain, Vector3(0.0, 1.6, 0.0))

	var bowl := CylinderMesh.new()
	bowl.top_radius = 1.05
	bowl.bottom_radius = 0.3
	bowl.height = 0.36
	bowl.radial_segments = 32
	_add_mesh(bowl, _mat_fountain, Vector3(0.0, 2.0, 0.0))

	var upper := CylinderMesh.new()
	upper.top_radius = 0.12
	upper.bottom_radius = 0.17
	upper.height = 0.7
	upper.radial_segments = 12
	_add_mesh(upper, _mat_fountain, Vector3(0.0, 2.42, 0.0))

	var top_bowl := CylinderMesh.new()
	top_bowl.top_radius = 0.52
	top_bowl.bottom_radius = 0.16
	top_bowl.height = 0.22
	top_bowl.radial_segments = 24
	_add_mesh(top_bowl, _mat_fountain, Vector3(0.0, 2.86, 0.0))

	var finial := SphereMesh.new()
	finial.radius = 0.13
	finial.height = 0.26
	finial.radial_segments = 12
	finial.rings = 6
	_add_mesh(finial, _mat_fountain, Vector3(0.0, 3.08, 0.0))

	if USE_WATER_PARTICLES:
		var water_color := Color(0.78, 0.88, 0.97, 0.85)
		_make_jet(Vector3(0.0, 3.16, 0.0), Vector3.UP, 320, 4.2, 5.4, 5.0, 1.6, 0.10, water_color)
		for i in 8:
			var a := TAU * float(i) / 8.0
			var dir := Vector3(cos(a) * 0.55, 1.0, sin(a) * 0.55).normalized()
			_make_jet(Vector3(cos(a) * 0.92, 2.12, sin(a) * 0.92), dir, 46, 2.2, 3.0, 9.0, 1.15, 0.07, water_color)


func _add_mesh(mesh: Mesh, material: Material, pos: Vector3, shadows := true) -> void:
	var inst := MeshInstance3D.new()
	inst.mesh = mesh
	inst.material_override = material
	inst.position = pos
	inst.cast_shadow = GeometryInstance3D.SHADOW_CASTING_SETTING_ON if shadows else GeometryInstance3D.SHADOW_CASTING_SETTING_OFF
	add_child(inst)


func _make_jet(pos: Vector3, dir: Vector3, amount: int, vel_min: float, vel_max: float, spread: float, lifetime: float, size: float, color: Color) -> void:
	var particles := GPUParticles3D.new()
	particles.position = pos
	particles.amount = amount
	particles.lifetime = lifetime
	particles.preprocess = 1.0
	particles.randomness = 0.4
	particles.local_coords = true
	particles.visibility_aabb = AABB(Vector3(-6.0, -4.0, -6.0), Vector3(12.0, 14.0, 12.0))

	var process := ParticleProcessMaterial.new()
	process.emission_shape = ParticleProcessMaterial.EMISSION_SHAPE_SPHERE
	process.emission_sphere_radius = 0.06
	process.direction = dir
	process.spread = spread
	process.initial_velocity_min = vel_min
	process.initial_velocity_max = vel_max
	process.gravity = Vector3(0.0, -9.8, 0.0)
	process.scale_min = 0.6
	process.scale_max = 1.3
	process.color = color
	var ramp := Gradient.new()
	ramp.offsets = PackedFloat32Array([0.0, 0.15, 0.8, 1.0])
	ramp.colors = PackedColorArray([
		Color(1.0, 1.0, 1.0, 0.0),
		Color(1.0, 1.0, 1.0, 1.0),
		Color(1.0, 1.0, 1.0, 0.7),
		Color(1.0, 1.0, 1.0, 0.0),
	])
	var ramp_tex := GradientTexture1D.new()
	ramp_tex.gradient = ramp
	process.color_ramp = ramp_tex
	particles.process_material = process

	var quad := QuadMesh.new()
	quad.size = Vector2(size, size)
	var material := StandardMaterial3D.new()
	material.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	material.transparency = BaseMaterial3D.TRANSPARENCY_ALPHA
	material.blend_mode = BaseMaterial3D.BLEND_MODE_ADD
	material.billboard_mode = BaseMaterial3D.BILLBOARD_ENABLED
	material.billboard_keep_scale = true
	material.vertex_color_use_as_albedo = true
	material.albedo_texture = BenchUtil.orb_texture(32)
	material.emission_enabled = true
	material.emission = Color(0.6, 0.8, 1.0)
	material.emission_energy_multiplier = 0.6
	material.disable_receive_shadows = true
	material.disable_ambient_light = true
	quad.material = material
	particles.draw_pass_1 = quad
	add_child(particles)


# ---------------------------------------------------------------------------
# Camera
# ---------------------------------------------------------------------------
func _build_camera() -> void:
	_camera = Camera3D.new()
	_camera.fov = 55.0
	_camera.near = 0.1
	_camera.far = 420.0
	_camera.current = true
	add_child(_camera)
