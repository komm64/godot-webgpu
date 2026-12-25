extends Node3D
# Prints one "CHECK PASS" or "CHECK FAIL" line per test, then "CHECK DONE".
# Everything is built in code, so the project runs without an import step.

const TIMEOUT_MSEC := 120000 # Pipelines compile in the background; a software GPU takes long.

var churn_mesh := ArrayMesh.new()


func _ready() -> void:
	var rd := RenderingServer.get_rendering_device()
	report("rendering device", rd != null, RenderingServer.get_current_rendering_method())
	test_texture_readback("in _ready")
	if rd:
		test_compute(rd)
		report("float32 sampling and exact readback", preload("res://float32_sampling.gd").run(rd))
	build_scene()
	await test_picture()
	test_texture_readback("after the first frames")
	await test_churn()
	print("CHECK DONE")


func report(test: String, ok: bool, detail: Variant = "") -> void:
	print("CHECK ", "PASS" if ok else "FAIL", " ", test, " | ", detail)


# The pixels and mipmaps must come back on the first call.
func test_texture_readback(when: String) -> void:
	var img := Image.create_empty(4, 4, false, Image.FORMAT_RGBA8)
	img.fill(Color(1, 0.5, 0, 1))
	img.generate_mipmaps()
	var got := ImageTexture.create_from_image(img).get_image()
	report("texture readback " + when, got != null and got.get_data() == img.get_data())


func test_compute(rd: RenderingDevice) -> void:
	var source := RDShaderSource.new()
	source.source_compute = """#version 450
layout(local_size_x = 8) in;
layout(set = 0, binding = 0, std430) buffer Data { uint v[]; } data;
layout(push_constant, std430) uniform Params { uint add; uint pad[3]; } params;
void main() { data.v[gl_GlobalInvocationID.x] = data.v[gl_GlobalInvocationID.x] * 3u + params.add; }
"""
	var spirv := rd.shader_compile_spirv_from_source(source)
	if spirv == null or not spirv.compile_error_compute.is_empty():
		report("compute", false, "shader did not compile")
		return
	var values := PackedInt32Array(range(64))
	var buffer := rd.storage_buffer_create(256, values.to_byte_array())
	var shader := rd.shader_create_from_spirv(spirv)
	var pipeline := rd.compute_pipeline_create(shader)
	var uniform := RDUniform.new()
	uniform.uniform_type = RenderingDevice.UNIFORM_TYPE_STORAGE_BUFFER
	uniform.add_id(buffer)
	var uniform_set := rd.uniform_set_create([uniform], shader, 0)
	var push := PackedInt32Array([7, 0, 0, 0]).to_byte_array()
	var list := rd.compute_list_begin()
	rd.compute_list_bind_compute_pipeline(list, pipeline)
	rd.compute_list_bind_uniform_set(list, uniform_set, 0)
	rd.compute_list_set_push_constant(list, push, push.size())
	rd.compute_list_dispatch(list, 8, 1, 1)
	rd.compute_list_end()
	var got := rd.buffer_get_data(buffer).to_int32_array()
	var ok := got.size() == 64
	for i in got.size():
		ok = ok and got[i] == i * 3 + 7
	report("compute", ok, got.slice(0, 4))
	for rid: RID in [uniform_set, pipeline, shader, buffer]:
		rd.free_rid(rid)


# A red 2D square in the corner, an unshaded green cube in the middle and a lit
# grey floor with a shadow below it.
func build_scene() -> void:
	var camera := Camera3D.new()
	add_child(camera)
	camera.look_at_from_position(Vector3(0, 1.5, 4), Vector3.ZERO)

	var environment := Environment.new()
	environment.background_mode = Environment.BG_COLOR
	environment.background_color = Color.BLACK
	var world := WorldEnvironment.new()
	world.environment = environment
	add_child(world)

	var light := DirectionalLight3D.new()
	light.rotation_degrees = Vector3(-50, 30, 0)
	light.shadow_enabled = true
	add_child(light)

	add_box(Vector3(0, 0, 0), Vector3.ONE, Color.GREEN, true)
	add_box(Vector3(0, -1, 0), Vector3(6, 0.2, 6), Color.GRAY, false)

	var layer := CanvasLayer.new()
	add_child(layer)
	var square := ColorRect.new()
	square.color = Color.RED
	square.size = Vector2(48, 48)
	layer.add_child(square)

	var instance := MeshInstance3D.new()
	instance.mesh = churn_mesh
	instance.position = Vector3(1.5, 0.5, 0)
	add_child(instance)


func add_box(at: Vector3, size: Vector3, color: Color, unshaded: bool) -> void:
	var material := StandardMaterial3D.new()
	material.albedo_color = color
	if unshaded:
		material.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	var mesh := BoxMesh.new()
	mesh.size = size
	mesh.material = material
	var instance := MeshInstance3D.new()
	instance.mesh = mesh
	instance.position = at
	add_child(instance)


func near(a: Color, b: Color) -> bool:
	return absf(a.r - b.r) < 0.1 and absf(a.g - b.g) < 0.1 and absf(a.b - b.b) < 0.1


func test_picture() -> void:
	var start := Time.get_ticks_msec()
	var wrong := "no picture"
	while Time.get_ticks_msec() - start < TIMEOUT_MSEC:
		await RenderingServer.frame_post_draw
		var img := get_viewport().get_texture().get_image()
		if img == null or img.is_empty():
			continue
		var size := img.get_size()
		var square := img.get_pixel(24, 24)
		var cube := img.get_pixel(size.x / 2, size.y / 2)
		var floor_color := img.get_pixel(size.x / 2, size.y * 7 / 8)
		wrong = "square %s, cube %s, floor %s" % [square, cube, floor_color]
		var lit := floor_color.r > 0.05 and absf(floor_color.r - floor_color.g) < 0.05
		if near(square, Color.RED) and near(cube, Color.GREEN) and lit:
			report("picture", true, "%s after %d ms" % [wrong, Time.get_ticks_msec() - start])
			return
	report("picture", false, wrong)


# Creates and frees buffers and textures every frame.
func test_churn() -> void:
	var texture: ImageTexture
	for frame in 60:
		var arrays := []
		arrays.resize(Mesh.ARRAY_MAX)
		var angle := frame * 0.1
		arrays[Mesh.ARRAY_VERTEX] = PackedVector3Array([
			Vector3.ZERO,
			Vector3(cos(angle), sin(angle), 0) * 0.3,
			Vector3(cos(angle + 1), sin(angle + 1), 0) * 0.3,
		])
		churn_mesh.clear_surfaces()
		churn_mesh.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, arrays)
		var img := Image.create_empty(16, 16, false, Image.FORMAT_RGBA8)
		img.fill(Color.from_hsv(frame / 60.0, 1, 1))
		texture = ImageTexture.create_from_image(img)
		await get_tree().process_frame
	report("60 frames of new meshes and textures", texture != null)
