extends Node3D
## Scene 2: procedural night city of boxes with emissive windows, a moon
## directional light, coloured street lamps, fog and a slowly orbiting camera.
## Workload = number of individual MeshInstance3D buildings.

const SCENE_ID := "city3d"
const GRID_PITCH := 3.8
const WINDOW_VARIANTS := 3
const WINDOW_SIZE := 64
const WINDOW_CELLS := 8

var _buildings: Array[MeshInstance3D] = []
var _materials: Array[StandardMaterial3D] = []
var _box: BoxMesh
var _camera: Camera3D
var _rng := RandomNumberGenerator.new()
var _time := 0.0
var _count := 0


func _ready() -> void:
	_rng.seed = 20251210
	_box = BoxMesh.new()
	_box.size = Vector3.ONE
	for i in WINDOW_VARIANTS:
		_materials.append(_make_building_material(i))
	var world := WorldEnvironment.new()
	world.environment = BenchUtil.night_environment(0.9, 0.0045)
	add_child(world)
	_make_lights()
	_make_ground()
	_camera = Camera3D.new()
	_camera.fov = 60.0
	_camera.near = 0.5
	_camera.far = 900.0
	_camera.current = true
	add_child(_camera)


func set_workload(n: int) -> void:
	_count = n
	for building in _buildings:
		building.queue_free()
	_buildings.clear()
	_rng.seed = 20251210
	var cols := int(ceilf(sqrt(float(maxi(n, 1)))))
	var half := float(cols - 1) * 0.5
	for i in n:
		var gx := i % cols
		var gz := int(float(i) / float(cols))
		var cell := Vector2(float(gx) - half, float(gz) - half)
		var pos := Vector3(
			cell.x * GRID_PITCH + _rng.randf_range(-0.7, 0.7),
			0.0,
			cell.y * GRID_PITCH + _rng.randf_range(-0.7, 0.7)
		)
		var width := _rng.randf_range(1.4, 2.8)
		var depth := _rng.randf_range(1.4, 2.8)
		var central := clampf(1.0 - cell.length() / maxf(float(cols) * 0.5, 1.0), 0.0, 1.0)
		var height := _rng.randf_range(2.5, 9.0) + central * _rng.randf_range(0.0, 13.0)
		var quarter := _rng.randi() % 4
		var basis := Basis(Vector3.UP, float(quarter) * PI * 0.5).scaled(Vector3(width, height, depth))
		var building := MeshInstance3D.new()
		building.mesh = _box
		building.material_override = _materials[_rng.randi() % _materials.size()]
		building.transform = Transform3D(basis, pos + Vector3(0.0, height * 0.5, 0.0))
		add_child(building)
		_buildings.append(building)


func _process(delta: float) -> void:
	_time += delta
	var cols := int(ceilf(sqrt(float(maxi(_count, 1)))))
	var radius := maxf(40.0, float(cols) * GRID_PITCH * 1.35)
	var height := radius * 0.42
	var angle := _time * 0.08
	_camera.position = Vector3(cos(angle) * radius, height, sin(angle) * radius)
	_camera.look_at(Vector3(0.0, height * 0.22, 0.0), Vector3.UP)


func bench_n0() -> int:
	return 48


func bench_n0_fast() -> int:
	return 24


func _make_lights() -> void:
	var moon := DirectionalLight3D.new()
	moon.light_color = Color(0.50, 0.62, 1.0)
	moon.light_energy = 0.65
	moon.rotation_degrees = Vector3(-58.0, -42.0, 0.0)
	moon.shadow_enabled = true
	moon.directional_shadow_mode = DirectionalLight3D.SHADOW_ORTHOGONAL
	moon.directional_shadow_max_distance = 150.0
	add_child(moon)
	var colors: Array[Color] = [
		Color(1.00, 0.32, 0.62),
		Color(0.25, 0.80, 1.00),
		Color(1.00, 0.62, 0.22),
	]
	for i in colors.size():
		var lamp := OmniLight3D.new()
		lamp.light_color = colors[i]
		lamp.light_energy = 4.0
		lamp.omni_range = 32.0
		lamp.omni_attenuation = 1.4
		var angle := TAU * float(i) / float(colors.size())
		lamp.position = Vector3(cos(angle) * 18.0, 7.0, sin(angle) * 18.0)
		add_child(lamp)


func _make_ground() -> void:
	var plane := PlaneMesh.new()
	plane.size = Vector2(900.0, 900.0)
	var material := StandardMaterial3D.new()
	material.albedo_color = Color(0.010, 0.012, 0.022)
	material.metallic = 0.55
	material.roughness = 0.35
	var ground := MeshInstance3D.new()
	ground.mesh = plane
	ground.material_override = material
	ground.position = Vector3(0.0, -0.05, 0.0)
	add_child(ground)


func _make_building_material(variant: int) -> StandardMaterial3D:
	var material := StandardMaterial3D.new()
	material.albedo_color = Color(0.020, 0.024, 0.040)
	material.metallic = 0.15
	material.roughness = 0.7
	material.emission_enabled = true
	material.emission = Color(1.0, 1.0, 1.0)
	material.emission_texture = _make_window_texture(variant)
	material.emission_energy_multiplier = 1.4 + 0.35 * float(variant)
	material.uv1_world_triplanar = true
	material.uv1_scale = Vector3(0.22, 0.28, 0.22)
	return material


func _make_window_texture(variant: int) -> ImageTexture:
	const CELL := WINDOW_SIZE / WINDOW_CELLS
	var img := Image.create(WINDOW_SIZE, WINDOW_SIZE, false, Image.FORMAT_RGBA8)
	img.fill(Color(0.008, 0.010, 0.020))
	var rng := RandomNumberGenerator.new()
	rng.seed = 5150 + variant * 101
	var warm := Color(1.00, 0.78, 0.42)
	var cool := Color(0.55, 0.82, 1.00)
	for gy in WINDOW_CELLS:
		for gx in WINDOW_CELLS:
			if rng.randf() < 0.42:
				continue
			var tint := warm.lerp(cool, rng.randf())
			var energy := rng.randf_range(0.45, 1.0)
			var lit := Color(tint.r * energy, tint.g * energy, tint.b * energy, 1.0)
			for py in 5:
				for px in 4:
					img.set_pixel(gx * CELL + 2 + px, gy * CELL + 1 + py, lit)
	img.generate_mipmaps()
	return ImageTexture.create_from_image(img)
