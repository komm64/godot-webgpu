extends Node3D
## Scene 3: additive GPUParticles3D fountains with coloured emissive quads and
## glow. Workload = total particle amount across all emitters.

const SCENE_ID := "particles3d"
const EMITTERS := 4
const RING_RADIUS := 5.0

var _emitters: Array[GPUParticles3D] = []
var _camera: Camera3D
var _time := 0.0
var _count := 0


func _ready() -> void:
	var world := WorldEnvironment.new()
	world.environment = BenchUtil.night_environment(1.3, 0.012)
	add_child(world)
	_make_ground()
	var colors: Array[Color] = [
		Color(0.20, 0.75, 1.00),
		Color(1.00, 0.25, 0.70),
		Color(1.00, 0.72, 0.22),
		Color(0.35, 1.00, 0.55),
	]
	var orb := BenchUtil.orb_texture(32)
	for i in EMITTERS:
		_make_emitter(i, colors[i], orb)
	_camera = Camera3D.new()
	_camera.fov = 55.0
	_camera.near = 0.1
	_camera.far = 160.0
	_camera.current = true
	add_child(_camera)


func set_workload(n: int) -> void:
	_count = n
	var per := maxi(1, n / EMITTERS)
	var remainder := n - per * EMITTERS
	for i in _emitters.size():
		var amount := per + (1 if i < remainder else 0)
		_emitters[i].amount = maxi(1, amount)
		_emitters[i].restart()


func _process(delta: float) -> void:
	_time += delta
	var angle := _time * 0.12
	_camera.position = Vector3(cos(angle) * 12.0, 5.5, sin(angle) * 12.0)
	_camera.look_at(Vector3(0.0, 2.4, 0.0), Vector3.UP)


func bench_n0() -> int:
	return 8000


func bench_n0_fast() -> int:
	return 2000


func _make_emitter(index: int, color: Color, orb: Texture2D) -> void:
	var angle := TAU * float(index) / float(EMITTERS)
	var base := Vector3(cos(angle) * RING_RADIUS, 0.0, sin(angle) * RING_RADIUS)
	var particles := GPUParticles3D.new()
	particles.position = base
	particles.amount = 1000
	particles.lifetime = 2.6
	particles.preprocess = 1.6
	particles.randomness = 0.5
	particles.local_coords = true
	particles.visibility_aabb = AABB(Vector3(-40.0, -2.0, -40.0), Vector3(80.0, 40.0, 80.0))
	var process_material := ParticleProcessMaterial.new()
	process_material.emission_shape = ParticleProcessMaterial.EMISSION_SHAPE_SPHERE
	process_material.emission_sphere_radius = 0.25
	process_material.direction = Vector3(0.0, 1.0, 0.0)
	process_material.spread = 24.0
	process_material.initial_velocity_min = 6.5
	process_material.initial_velocity_max = 10.5
	process_material.gravity = Vector3(0.0, -7.2, 0.0)
	process_material.damping_min = 0.4
	process_material.damping_max = 0.4
	process_material.angle_min = 0.0
	process_material.angle_max = 360.0
	process_material.scale_min = 0.6
	process_material.scale_max = 1.5
	process_material.color = color
	var ramp := Gradient.new()
	ramp.set_color(0, Color(1.0, 1.0, 1.0, 1.0))
	ramp.set_color(1, Color(1.0, 1.0, 1.0, 0.0))
	var ramp_texture := GradientTexture1D.new()
	ramp_texture.gradient = ramp
	process_material.color_ramp = ramp_texture
	particles.process_material = process_material

	var quad := QuadMesh.new()
	quad.size = Vector2(0.26, 0.26)
	var material := StandardMaterial3D.new()
	material.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	material.transparency = BaseMaterial3D.TRANSPARENCY_ALPHA
	material.blend_mode = BaseMaterial3D.BLEND_MODE_ADD
	material.billboard_mode = BaseMaterial3D.BILLBOARD_ENABLED
	material.billboard_keep_scale = true
	material.vertex_color_use_as_albedo = true
	material.albedo_texture = orb
	material.emission_enabled = true
	material.emission = color
	material.emission_texture = orb
	material.emission_energy_multiplier = 1.2
	material.disable_receive_shadows = true
	material.disable_ambient_light = true
	quad.material = material
	particles.draw_pass_1 = quad
	add_child(particles)
	_emitters.append(particles)
	_make_ring(base, color)


func _make_ring(base: Vector3, color: Color) -> void:
	var torus := TorusMesh.new()
	torus.inner_radius = 0.55
	torus.outer_radius = 0.70
	var material := StandardMaterial3D.new()
	material.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	material.albedo_color = Color(color.r * 0.2, color.g * 0.2, color.b * 0.2, 1.0)
	material.emission_enabled = true
	material.emission = color
	material.emission_energy_multiplier = 2.0
	var ring := MeshInstance3D.new()
	ring.mesh = torus
	ring.material_override = material
	ring.position = base + Vector3(0.0, 0.04, 0.0)
	add_child(ring)


func _make_ground() -> void:
	var plane := PlaneMesh.new()
	plane.size = Vector2(120.0, 120.0)
	var material := StandardMaterial3D.new()
	material.albedo_color = Color(0.015, 0.018, 0.035)
	material.metallic = 0.60
	material.roughness = 0.25
	var ground := MeshInstance3D.new()
	ground.mesh = plane
	ground.material_override = material
	ground.position = Vector3(0.0, -0.02, 0.0)
	add_child(ground)
