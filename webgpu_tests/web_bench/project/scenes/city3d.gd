extends Node3D
## Scene 2: rainy night street canyon. A superellipse "loop street" runs around
## a few city blocks; the camera slowly drives along it at lamp-post height.
## Buildings are individual MeshInstance3D boxes with a procedural facade shader
## (window grid with lit/unlit rooms, concrete grain, neon trim), over a wet
## asphalt shader with puddles. Street lamps, neon signs, cars and rain fill it.
## Workload = building count; lamps and cars scale with it.

const SCENE_ID := "city3d"
const SEED := 20251210

# City grid: blocks are PITCH apart, each block is a 24 m square. The loop
# street (camera route) runs on the grid streets at x = +-18, z = +-54.
const PITCH := 36.0
const BLOCK_HALF := 12.0
const STREET_HALF := 6.0
const LOOP_HALF_X := 18.0
const LOOP_HALF_Z := 54.0
const LOOP_EXP := 5.0  # superellipse exponent: 2 -> ellipse, larger -> rectangle
const LOOP_SPEED := 0.16  # camera parameter speed (rad/s)
const CAM_HEIGHT := 4.1

const BUILDINGS_PER_BLOCK := 4
const BLOCK_RANGE := 24  # blocks per axis around the centre
const BENCH_N0 := 48
const BENCH_N0_FAST := 24

# Optional expensive effects, off for the Mobile / Compatibility bench.
const USE_SSAO := false
const USE_SSR := false
const USE_VOLUMETRIC_FOG := false

const FACADE_SHADER := """
shader_type spatial;

uniform vec3 concrete_color : source_color = vec3(0.14, 0.13, 0.16);
uniform vec3 neon_color : source_color = vec3(1.0, 0.18, 0.55);
uniform float neon_strength = 0.0;
uniform float window_energy = 2.4;
uniform float lit_ratio = 0.52;

varying vec3 wpos;
varying vec3 wnorm;

float hash12(vec2 p) {
	vec3 p3 = fract(vec3(p.xyx) * 0.1031);
	p3 += dot(p3, p3.yzx + 33.33);
	return fract((p3.x + p3.y) * p3.z);
}

void vertex() {
	wpos = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;
	wnorm = normalize((MODEL_MATRIX * vec4(NORMAL, 0.0)).xyz);
}

void fragment() {
	vec3 n = normalize(wnorm);
	vec3 albedo = concrete_color;
	float rough = 0.78;
	float metal = 0.05;
	vec3 emission = vec3(0.0);

	float wall = 1.0 - smoothstep(0.6, 0.8, abs(n.y));
	float grain = hash12(floor(wpos.xz * 4.0) + vec2(floor(wpos.y * 4.0)));
	albedo *= 0.78 + 0.44 * grain;

	if (wall > 0.5) {
		// Facade coordinate from the wall direction; cells are world-aligned so
		// all buildings share one window grid.
		vec2 fuv = abs(n.x) > abs(n.z) ? vec2(wpos.z, wpos.y) : vec2(wpos.x, wpos.y);
		vec2 cell = vec2(fuv.x / 2.6, fuv.y / 3.4);
		vec2 f = fract(cell);
		vec2 id = floor(cell);

		float win = step(0.14, f.x) * step(f.x, 0.86) * step(0.18, f.y) * step(f.y, 0.82);
		float frame = step(0.10, f.x) * step(f.x, 0.90) * step(0.13, f.y) * step(f.y, 0.87);
		albedo = mix(albedo, albedo * 0.7, frame);

		if (win > 0.5) {
			float r = hash12(id);
			float lit = step(1.0 - lit_ratio, r);
			float hue = hash12(id.yx + 13.7);
			vec3 wc = mix(vec3(1.0, 0.52, 0.20), vec3(0.38, 0.62, 1.0), step(0.62, hue));
			if (hue > 0.94) {
				wc = neon_color * 0.8 + vec3(0.2);
			}
			float blinds = 0.75 + 0.25 * step(0.45, fract(f.y * 7.0));
			float ceiling = 0.55 + 0.45 * f.y;  // interior light comes from the ceiling
			emission += wc * lit * window_energy * blinds * ceiling;
			albedo = mix(albedo, vec3(0.015, 0.02, 0.028), 0.85);
			rough = mix(rough, 0.12, 0.8);
			metal = mix(metal, 0.5, 0.8);
		}

		// Lit shopfronts at street level.
		if (fuv.y < 3.2) {
			float shop = hash12(floor(vec2(fuv.x / 4.0, 1.0)));
			float glow = win * step(0.55, shop);
			emission += mix(neon_color, vec3(1.0, 0.66, 0.32), 0.5) * glow * 1.1;
		}

		// Neon trim bands on the material variants that carry them.
		if (neon_strength > 0.0 && fuv.y > 7.0) {
			float band = step(0.92, fract(fuv.y / 15.0)) * step(f.x, 0.9);
			emission += neon_color * band * neon_strength;
		}

		// Slight concrete bump detail, world-space so it works in every backend.
		float bump = hash12(floor(fuv * 5.0)) - 0.5;
		vec3 t = normalize(cross(vec3(0.0, 1.0, 0.0), n) + vec3(1e-4));
		n = normalize(n + t * bump * 0.12);
	} else {
		albedo *= 0.45;
		rough = 0.92;
	}

	ALBEDO = albedo;
	ROUGHNESS = rough;
	METALLIC = metal;
	EMISSION = emission;
	NORMAL = normalize((VIEW_MATRIX * vec4(n, 0.0)).xyz);
}
"""

const GROUND_SHADER := """
shader_type spatial;

uniform sampler2D noise_tex : repeat_enable, filter_linear_mipmap;
uniform vec3 asphalt_color : source_color = vec3(0.018, 0.020, 0.026);

varying vec3 wpos;
varying vec3 wnorm;

void vertex() {
	wpos = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;
	wnorm = normalize((MODEL_MATRIX * vec4(NORMAL, 0.0)).xyz);
}

void fragment() {
	vec2 p = wpos.xz * 0.05;
	float big = texture(noise_tex, p).r;
	float mid = texture(noise_tex, p * 3.1 + vec2(0.37, 0.11)).r;
	float fine = texture(noise_tex, p * 17.0 + vec2(0.5, 0.7)).r;
	float puddle = smoothstep(0.54, 0.63, big * 0.7 + mid * 0.3);

	vec3 albedo = asphalt_color * (0.65 + 0.7 * mid);
	albedo *= mix(1.0, 0.35, puddle);

	float rough = mix(0.62, 0.04, puddle) * (0.85 + 0.3 * fine);

	// Ripples in the puddles.
	float h0 = texture(noise_tex, p * 9.0).r;
	float hx = texture(noise_tex, p * 9.0 + vec2(0.015, 0.0)).r;
	float hz = texture(noise_tex, p * 9.0 + vec2(0.0, 0.015)).r;
	vec2 grad = vec2(hx - h0, hz - h0) * 12.0;
	vec3 wn = normalize(wnorm);
	vec3 t = normalize(cross(vec3(0.0, 1.0, 0.0), wn) + vec3(1e-4));
	vec3 b = cross(wn, t);
	wn = normalize(wn + (t * grad.x + b * grad.y) * (0.05 + 0.5 * puddle));

	ALBEDO = albedo;
	ROUGHNESS = rough;
	METALLIC = mix(0.0, 0.35, puddle);
	SPECULAR = 0.6;
	NORMAL = normalize((VIEW_MATRIX * vec4(wn, 0.0)).xyz);
}
"""

var _blocks: Array[Vector2i] = []
var _buildings: Array[MeshInstance3D] = []
var _building_signs: Array = []
var _cars: Array = []
var _lamps: Array = []
var _materials: Array[ShaderMaterial] = []
var _sign_materials: Array[StandardMaterial3D] = []
var _car_paints: Array[StandardMaterial3D] = []

var _box: BoxMesh
var _car_body: BoxMesh
var _car_cabin: BoxMesh
var _car_light: BoxMesh
var _lamp_pole: CylinderMesh
var _lamp_head: BoxMesh
var _glass_mat: StandardMaterial3D
var _headlight_mat: StandardMaterial3D
var _taillight_mat: StandardMaterial3D
var _pole_mat: StandardMaterial3D
var _lamp_warm_mat: StandardMaterial3D
var _lamp_cool_mat: StandardMaterial3D

var _camera: Camera3D
var _rain: GPUParticles3D
var _time := 0.0
var _count := 0
var _initialized := false


func _ready() -> void:
	_ensure_initialized()


## Builds the shared resources, environment and camera. set_workload() may be
## called before _ready() (the smoke test does), so it calls this too.
func _ensure_initialized() -> void:
	if _initialized:
		return
	_initialized = true
	_build_blocks()
	_make_meshes()
	_make_environment()
	_make_moon()
	_make_materials()
	_make_ground()
	_camera = Camera3D.new()
	_camera.fov = 64.0
	_camera.near = 0.1
	_camera.far = 700.0
	add_child(_camera)
	_camera.current = true
	_make_rain()


func bench_n0() -> int:
	return BENCH_N0


func bench_n0_fast() -> int:
	return BENCH_N0_FAST


func set_workload(n: int) -> void:
	_ensure_initialized()
	n = clampi(n, 0, _blocks.size() * BUILDINGS_PER_BLOCK)
	_count = n
	while _buildings.size() > n:
		var building: MeshInstance3D = _buildings.pop_back()
		var sign: MeshInstance3D = _building_signs.pop_back()
		if sign != null:
			sign.queue_free()
		building.queue_free()
	while _buildings.size() < n:
		_add_building(_buildings.size())
	var support := 4 + (n >> 3)
	_sync_cars(support)
	_sync_lamps(support)


func _process(delta: float) -> void:
	_time += delta
	var t := _time * LOOP_SPEED
	var pos := _loop_point(t)
	var ahead := _loop_tangent(t).normalized()
	_camera.position = Vector3(pos.x, CAM_HEIGHT, pos.z)
	_camera.look_at(Vector3(pos.x, CAM_HEIGHT, pos.z) + ahead * 18.0 + Vector3(0.0, -1.4, 0.0), Vector3.UP)
	_rain.position = Vector3(pos.x, CAM_HEIGHT + 5.0, pos.z)
	_update_cars()


# --- Loop street -------------------------------------------------------------

func _loop_point(t: float) -> Vector3:
	var c := cos(t)
	var s := sin(t)
	var x := LOOP_HALF_X * signf(c) * pow(absf(c), 2.0 / LOOP_EXP)
	var z := LOOP_HALF_Z * signf(s) * pow(absf(s), 2.0 / LOOP_EXP)
	return Vector3(x, 0.0, z)


func _loop_tangent(t: float) -> Vector3:
	const H := 0.001
	return _loop_point(t + H) - _loop_point(t - H)


# --- City layout -------------------------------------------------------------

func _build_blocks() -> void:
	for gx in range(-BLOCK_RANGE, BLOCK_RANGE + 1):
		for gz in range(-BLOCK_RANGE, BLOCK_RANGE + 1):
			_blocks.append(Vector2i(gx, gz))
	_blocks.sort_custom(_block_less)


func _block_less(a: Vector2i, b: Vector2i) -> bool:
	var da := _block_distance(a)
	var db := _block_distance(b)
	if da < db:
		return true
	if db < da:
		return false
	if a.x == b.x:
		return a.y < b.y
	return a.x < b.x


## Distance from a block centre to the loop-street rectangle boundary. Blocks
## touching the route come first, then the city grows outward.
func _block_distance(cell: Vector2i) -> float:
	var p := Vector2(float(cell.x) * PITCH, float(cell.y) * PITCH)
	var q := Vector2(absf(p.x) - LOOP_HALF_X, absf(p.y) - LOOP_HALF_Z)
	var outside := Vector2(maxf(q.x, 0.0), maxf(q.y, 0.0)).length()
	var inside := minf(maxf(q.x, q.y), 0.0)
	return absf(outside + inside)


## True when a world point is on a street corridor of the grid.
func _on_street(p: Vector3) -> bool:
	var to_x := p.x - (roundf((p.x - LOOP_HALF_X) / PITCH) * PITCH + LOOP_HALF_X)
	var to_z := p.z - (roundf((p.z - LOOP_HALF_Z) / PITCH) * PITCH + LOOP_HALF_Z)
	return absf(to_x) < STREET_HALF - 0.5 or absf(to_z) < STREET_HALF - 0.5


func _add_building(index: int) -> void:
	var block_index := index / BUILDINGS_PER_BLOCK
	var slot := index % BUILDINGS_PER_BLOCK
	var cell := _blocks[block_index]
	var rng := RandomNumberGenerator.new()
	rng.seed = SEED + block_index * 7919 + slot * 104729

	var side := Vector2.ZERO
	match slot:
		0: side = Vector2(1.0, 0.0)
		1: side = Vector2(-1.0, 0.0)
		2: side = Vector2(0.0, 1.0)
		_: side = Vector2(0.0, -1.0)

	var depth := rng.randf_range(7.0, 10.5)
	var width := rng.randf_range(13.0, 20.0)
	var height := 9.0 + rng.randf_range(0.0, 13.0)
	var downtown := clampf((_block_distance(cell) - 18.0) * 0.22, 0.0, 80.0)
	height += downtown * rng.randf_range(0.5, 1.0)
	if rng.randf() < 0.055:
		height *= 1.7
	height = clampf(height, 8.0, 120.0)

	var offset := BLOCK_HALF - depth * 0.5 - 0.5
	var center := Vector3(float(cell.x) * PITCH, 0.0, float(cell.y) * PITCH)
	var pos := center + Vector3(side.x, 0.0, side.y) * offset
	pos.y = height * 0.5
	var size := Vector3(depth, height, width) if side.x != 0.0 else Vector3(width, height, depth)

	var building := MeshInstance3D.new()
	building.mesh = _box
	building.material_override = _materials[rng.randi_range(0, _materials.size() - 1)]
	building.transform = Transform3D(Basis().scaled(size), pos)
	add_child(building)
	_buildings.append(building)

	var sign: MeshInstance3D = null
	if rng.randf() < 0.28:
		sign = _add_sign(center, side, rng, height)
	_building_signs.append(sign)


func _add_sign(center: Vector3, side: Vector2, rng: RandomNumberGenerator, height: float) -> MeshInstance3D:
	var lateral := Vector2(-side.y, side.x)
	var quad := QuadMesh.new()
	var vertical := rng.randf() < 0.65
	quad.size = Vector2(1.6, 5.0) if vertical else Vector2(6.0, 1.4)
	var sign := MeshInstance3D.new()
	sign.mesh = quad
	sign.material_override = _sign_materials[rng.randi_range(0, _sign_materials.size() - 1)]
	sign.cast_shadow = GeometryInstance3D.SHADOW_CASTING_SETTING_OFF
	var pos := center + Vector3(side.x, 0.0, side.y) * (BLOCK_HALF - 0.35)
	pos += Vector3(lateral.x, 0.0, lateral.y) * rng.randf_range(-4.5, 4.5)
	var lower := 3.0 + quad.size.y * 0.5
	var upper := maxf(lower + 0.1, minf(14.0, height - 0.5) - quad.size.y * 0.5)
	pos.y = rng.randf_range(lower, upper)
	sign.transform = Transform3D(Basis(Vector3.UP, atan2(side.x, side.y)), pos)
	add_child(sign)
	return sign


# --- Props that scale with the workload --------------------------------------

func _sync_cars(target: int) -> void:
	while _cars.size() > target:
		var car: Dictionary = _cars.pop_back()
		(car["node"] as Node3D).queue_free()
	while _cars.size() < target:
		_cars.append(_make_car(_cars.size()))


func _make_car(index: int) -> Dictionary:
	var rng := RandomNumberGenerator.new()
	rng.seed = SEED * 3 + index * 6151
	var root := Node3D.new()

	var body := MeshInstance3D.new()
	body.mesh = _car_body
	body.material_override = _car_paints[rng.randi_range(0, _car_paints.size() - 1)]
	body.position.y = 0.55
	root.add_child(body)

	var cabin := MeshInstance3D.new()
	cabin.mesh = _car_cabin
	cabin.material_override = _glass_mat
	cabin.position = Vector3(0.0, 1.12, 0.2)
	root.add_child(cabin)

	var headlights := MeshInstance3D.new()
	headlights.mesh = _car_light
	headlights.material_override = _headlight_mat
	headlights.position = Vector3(0.0, 0.62, -2.12)
	root.add_child(headlights)

	var taillights := MeshInstance3D.new()
	taillights.mesh = _car_light
	taillights.material_override = _taillight_mat
	taillights.position = Vector3(0.0, 0.66, 2.12)
	root.add_child(taillights)

	add_child(root)
	var dir := 1.0 if index % 2 == 0 else -1.0
	return {
		"node": root,
		"phase": TAU * fposmod(float(index) * 0.61803398875 + 0.13, 1.0),
		"speed": 0.10 + rng.randf_range(0.02, 0.09),
		"dir": dir,
		"lane": 1.9 if dir > 0.0 else -1.9,
	}


func _update_cars() -> void:
	for car in _cars:
		var phase: float = car["phase"]
		var speed: float = car["speed"]
		var dir: float = car["dir"]
		var lane: float = car["lane"]
		var t := phase + dir * speed * _time
		var pos := _loop_point(t)
		var tangent := _loop_tangent(t).normalized()
		pos += Vector3(tangent.z, 0.0, -tangent.x) * lane
		var node: Node3D = car["node"]
		node.position = pos
		node.look_at(pos + tangent * dir, Vector3.UP)


func _sync_lamps(target: int) -> void:
	while _lamps.size() > target:
		var lamp: Dictionary = _lamps.pop_back()
		(lamp["node"] as Node3D).queue_free()
	while _lamps.size() < target:
		_lamps.append(_make_lamp(_lamps.size()))


func _make_lamp(index: int) -> Dictionary:
	var t := TAU * fposmod(float(index) * 0.61803398875 + 0.37, 1.0)
	var pos := _loop_point(t)
	var tangent := _loop_tangent(t).normalized()
	var side := Vector3(tangent.z, 0.0, -tangent.x)
	# Keep the curb offset on the street; near the loop corners one side falls
	# inside a block, so use the other curb then.
	var offset := 5.4 if index % 2 == 0 else -5.4
	var lamp_pos := pos + side * offset
	if not _on_street(lamp_pos):
		lamp_pos = pos - side * offset
	pos = lamp_pos

	var root := Node3D.new()
	root.position = pos
	var pole := MeshInstance3D.new()
	pole.mesh = _lamp_pole
	pole.material_override = _pole_mat
	pole.position.y = 3.25
	root.add_child(pole)
	var head := MeshInstance3D.new()
	head.mesh = _lamp_head
	head.material_override = _lamp_cool_mat if index % 3 == 0 else _lamp_warm_mat
	head.position.y = 6.45
	root.add_child(head)

	var light := OmniLight3D.new()
	light.position = Vector3(0.0, 6.1, 0.0)
	light.light_energy = 3.0
	light.omni_range = 20.0
	light.omni_attenuation = 1.4
	if index % 3 == 0:
		light.light_color = Color(0.80, 0.88, 1.0)
	else:
		light.light_color = Color(1.0, 0.62, 0.32)
	if index % 5 == 0:
		light.shadow_enabled = true
	root.add_child(light)
	add_child(root)
	return {"node": root}


# --- World -------------------------------------------------------------------

func _make_environment() -> void:
	var sky_material := ProceduralSkyMaterial.new()
	sky_material.sky_top_color = Color(0.012, 0.016, 0.045)
	sky_material.sky_horizon_color = Color(0.10, 0.055, 0.16)
	sky_material.sky_energy_multiplier = 0.45
	sky_material.ground_bottom_color = Color(0.004, 0.004, 0.008)
	sky_material.ground_horizon_color = Color(0.04, 0.03, 0.07)
	sky_material.sun_angle_max = 18.0
	var sky := Sky.new()
	sky.sky_material = sky_material

	var env := Environment.new()
	env.background_mode = Environment.BG_SKY
	env.sky = sky
	env.ambient_light_source = Environment.AMBIENT_SOURCE_COLOR
	env.ambient_light_color = Color(0.16, 0.18, 0.30)
	env.ambient_light_energy = 0.35
	env.tonemap_mode = Environment.TONE_MAPPER_ACES
	env.tonemap_exposure = 1.0
	env.tonemap_white = 6.0
	env.glow_enabled = true
	env.glow_intensity = 0.45
	env.glow_strength = 0.9
	env.glow_bloom = 0.04
	env.glow_blend_mode = Environment.GLOW_BLEND_MODE_ADDITIVE
	env.glow_hdr_threshold = 1.15
	env.fog_enabled = true
	env.fog_light_color = Color(0.06, 0.07, 0.13)
	env.fog_light_energy = 0.5
	env.fog_density = 0.0045
	env.fog_sky_affect = 0.4
	env.adjustment_enabled = true
	env.adjustment_brightness = 1.0
	env.adjustment_contrast = 1.06
	env.adjustment_saturation = 1.08
	if USE_SSAO:
		env.ssao_enabled = true
		env.ssao_radius = 1.2
	if USE_SSR:
		env.ssr_enabled = true
	if USE_VOLUMETRIC_FOG:
		env.volumetric_fog_enabled = true
		env.volumetric_fog_density = 0.015

	var world := WorldEnvironment.new()
	world.environment = env
	add_child(world)


func _make_moon() -> void:
	var moon := DirectionalLight3D.new()
	moon.light_color = Color(0.45, 0.55, 0.90)
	moon.light_energy = 0.18
	moon.rotation_degrees = Vector3(-52.0, 32.0, 0.0)
	moon.shadow_enabled = true
	moon.directional_shadow_max_distance = 140.0
	moon.shadow_bias = 0.08
	add_child(moon)


func _make_ground() -> void:
	var shader := Shader.new()
	shader.code = GROUND_SHADER
	var material := ShaderMaterial.new()
	material.shader = shader
	material.set_shader_parameter("noise_tex", _make_noise_texture())
	var plane := PlaneMesh.new()
	plane.size = Vector2(1800.0, 1800.0)
	var ground := MeshInstance3D.new()
	ground.mesh = plane
	ground.material_override = material
	add_child(ground)


func _make_noise_texture() -> NoiseTexture2D:
	var noise := FastNoiseLite.new()
	noise.seed = 1337
	noise.noise_type = FastNoiseLite.TYPE_SIMPLEX_SMOOTH
	noise.frequency = 0.012
	noise.fractal_octaves = 3
	var texture := NoiseTexture2D.new()
	texture.width = 256
	texture.height = 256
	texture.seamless = true
	texture.generate_mipmaps = true
	texture.noise = noise
	return texture


func _make_rain() -> void:
	var streak := _make_rain_texture()
	_rain = GPUParticles3D.new()
	_rain.amount = 2400
	_rain.lifetime = 0.9
	_rain.preprocess = 0.6
	_rain.randomness = 0.4
	_rain.visibility_aabb = AABB(Vector3(-40.0, -20.0, -40.0), Vector3(80.0, 40.0, 80.0))
	var process_material := ParticleProcessMaterial.new()
	process_material.emission_shape = ParticleProcessMaterial.EMISSION_SHAPE_BOX
	process_material.emission_box_extents = Vector3(26.0, 4.0, 26.0)
	process_material.direction = Vector3(0.0, -1.0, 0.0)
	process_material.spread = 3.0
	process_material.initial_velocity_min = 18.0
	process_material.initial_velocity_max = 25.0
	process_material.gravity = Vector3(0.0, -6.0, 0.0)
	process_material.color = Color(0.55, 0.62, 0.80, 0.35)
	process_material.scale_min = 0.7
	process_material.scale_max = 1.3
	_rain.process_material = process_material
	var quad := QuadMesh.new()
	quad.size = Vector2(0.035, 0.9)
	var material := StandardMaterial3D.new()
	material.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	material.transparency = BaseMaterial3D.TRANSPARENCY_ALPHA
	material.blend_mode = BaseMaterial3D.BLEND_MODE_ADD
	material.billboard_mode = BaseMaterial3D.BILLBOARD_PARTICLES
	material.billboard_keep_scale = true
	material.vertex_color_use_as_albedo = true
	material.albedo_texture = streak
	material.disable_receive_shadows = true
	material.disable_ambient_light = true
	quad.material = material
	_rain.draw_pass_1 = quad
	add_child(_rain)


func _make_rain_texture() -> ImageTexture:
	const W := 8
	const H := 32
	var img := Image.create(W, H, false, Image.FORMAT_RGBA8)
	for y in H:
		var fade := sin(PI * float(y) / float(H - 1))
		for x in W:
			var edge := 1.0 - absf(float(x) / float(W - 1) * 2.0 - 1.0)
			var alpha := clampf(edge, 0.0, 1.0)
			img.set_pixel(x, y, Color(1.0, 1.0, 1.0, alpha * alpha * fade))
	return ImageTexture.create_from_image(img)


# --- Shared meshes and materials --------------------------------------------

func _make_meshes() -> void:
	_box = BoxMesh.new()
	_box.size = Vector3.ONE
	_car_body = BoxMesh.new()
	_car_body.size = Vector3(1.8, 0.85, 4.2)
	_car_cabin = BoxMesh.new()
	_car_cabin.size = Vector3(1.5, 0.6, 2.0)
	_car_light = BoxMesh.new()
	_car_light.size = Vector3(1.5, 0.12, 0.06)
	_lamp_pole = CylinderMesh.new()
	_lamp_pole.top_radius = 0.08
	_lamp_pole.bottom_radius = 0.12
	_lamp_pole.height = 6.5
	_lamp_head = BoxMesh.new()
	_lamp_head.size = Vector3(0.55, 0.18, 0.55)


func _make_materials() -> void:
	var facade_shader := Shader.new()
	facade_shader.code = FACADE_SHADER
	var variants := [
		[Color(0.15, 0.145, 0.17), Color(1.0, 0.18, 0.55), 0.0, 0.55],
		[Color(0.17, 0.12, 0.11), Color(1.0, 0.22, 0.45), 2.2, 0.50],
		[Color(0.10, 0.13, 0.15), Color(0.2, 0.85, 1.0), 1.6, 0.45],
		[Color(0.16, 0.15, 0.13), Color(1.0, 0.6, 0.2), 0.0, 0.50],
		[Color(0.09, 0.09, 0.11), Color(0.7, 0.3, 1.0), 1.8, 0.55],
		[Color(0.13, 0.14, 0.14), Color(1.0, 0.5, 0.18), 1.4, 0.50],
	]
	for v in variants:
		var material := ShaderMaterial.new()
		material.shader = facade_shader
		material.set_shader_parameter("concrete_color", v[0])
		material.set_shader_parameter("neon_color", v[1])
		material.set_shader_parameter("neon_strength", v[2])
		material.set_shader_parameter("lit_ratio", v[3])
		_materials.append(material)

	var neon_colors := [
		Color(1.0, 0.20, 0.55),
		Color(0.25, 0.85, 1.0),
		Color(1.0, 0.62, 0.20),
		Color(0.55, 0.35, 1.0),
	]
	for i in neon_colors.size():
		var material := StandardMaterial3D.new()
		material.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
		material.albedo_color = Color(0.02, 0.02, 0.03)
		var texture := _make_sign_texture(neon_colors[i], i)
		material.albedo_texture = texture
		material.emission_enabled = true
		material.emission = Color.WHITE
		material.emission_texture = texture
		material.emission_energy_multiplier = 2.2
		material.cull_mode = BaseMaterial3D.CULL_DISABLED
		material.disable_receive_shadows = true
		_sign_materials.append(material)

	var paints := [
		Color(0.32, 0.04, 0.05),
		Color(0.04, 0.07, 0.18),
		Color(0.05, 0.05, 0.06),
		Color(0.18, 0.19, 0.20),
		Color(0.07, 0.14, 0.10),
	]
	for paint in paints:
		var material := StandardMaterial3D.new()
		material.albedo_color = paint
		material.metallic = 0.7
		material.roughness = 0.3
		_car_paints.append(material)

	_glass_mat = StandardMaterial3D.new()
	_glass_mat.albedo_color = Color(0.02, 0.025, 0.035)
	_glass_mat.metallic = 0.6
	_glass_mat.roughness = 0.15

	_headlight_mat = StandardMaterial3D.new()
	_headlight_mat.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	_headlight_mat.albedo_color = Color(0.0, 0.0, 0.0)
	_headlight_mat.emission_enabled = true
	_headlight_mat.emission = Color(1.0, 0.92, 0.75)
	_headlight_mat.emission_energy_multiplier = 4.5
	_headlight_mat.disable_receive_shadows = true

	_taillight_mat = StandardMaterial3D.new()
	_taillight_mat.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	_taillight_mat.albedo_color = Color(0.0, 0.0, 0.0)
	_taillight_mat.emission_enabled = true
	_taillight_mat.emission = Color(1.0, 0.08, 0.05)
	_taillight_mat.emission_energy_multiplier = 2.5
	_taillight_mat.disable_receive_shadows = true

	_pole_mat = StandardMaterial3D.new()
	_pole_mat.albedo_color = Color(0.09, 0.09, 0.10)
	_pole_mat.metallic = 0.8
	_pole_mat.roughness = 0.4

	_lamp_warm_mat = StandardMaterial3D.new()
	_lamp_warm_mat.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	_lamp_warm_mat.albedo_color = Color(0.0, 0.0, 0.0)
	_lamp_warm_mat.emission_enabled = true
	_lamp_warm_mat.emission = Color(1.0, 0.62, 0.32)
	_lamp_warm_mat.emission_energy_multiplier = 3.0
	_lamp_warm_mat.disable_receive_shadows = true

	_lamp_cool_mat = StandardMaterial3D.new()
	_lamp_cool_mat.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	_lamp_cool_mat.albedo_color = Color(0.0, 0.0, 0.0)
	_lamp_cool_mat.emission_enabled = true
	_lamp_cool_mat.emission = Color(0.80, 0.88, 1.0)
	_lamp_cool_mat.emission_energy_multiplier = 3.0
	_lamp_cool_mat.disable_receive_shadows = true


func _make_sign_texture(color: Color, index: int) -> ImageTexture:
	const W := 32
	const H := 96
	var img := Image.create(W, H, false, Image.FORMAT_RGBA8)
	img.fill(Color(0.03, 0.02, 0.04))
	var rng := RandomNumberGenerator.new()
	rng.seed = 9001 + index * 331
	var y := 4
	while y < H - 6:
		var bar := rng.randi_range(4, 12)
		var bright := rng.randf_range(0.35, 1.0)
		var bar_color := color * bright
		bar_color.a = 1.0
		for py in range(y, mini(y + bar, H - 2)):
			for px in range(6, W - 6):
				img.set_pixel(px, py, bar_color)
		y += bar + rng.randi_range(4, 9)
	return ImageTexture.create_from_image(img)
