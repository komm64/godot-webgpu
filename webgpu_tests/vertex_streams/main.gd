extends Node3D
## Draws meshes with every vertex attribute and checks that each one arrives.

const BANDS := 12
const NAMES: Array[String] = ["NORMAL", "TANGENT", "COLOR", "UV", "UV2", "CUSTOM0", "CUSTOM1",
		"CUSTOM2", "CUSTOM3", "BONE_INDICES", "BONE_WEIGHTS", "VERTEX"]

var _cells: Dictionary[String, Vector2] = {}
var _camera := Camera3D.new()
var _skeleton := Skeleton3D.new()
var _time := 0.0


func _ready() -> void:
	_camera.projection = Camera3D.PROJECTION_ORTHOGONAL
	_camera.size = 3.0
	_camera.position.z = 5.0
	add_child(_camera)

	_add("static", _mesh(true, false), {})
	_add("defaults", _mesh(false, false), {full = false})
	_add("no tangent", _mesh(true, false, 0, Mesh.PRIMITIVE_TRIANGLES, false), {tangent = false})
	_add("compressed", _mesh(true, false, Mesh.ARRAY_FLAG_COMPRESS_ATTRIBUTES), {})
	var points := _add("points", _mesh(true, false, 0, Mesh.PRIMITIVE_POINTS), {})
	# A shader that writes POINT_SIZE draws every mesh as points, so only this one does.
	var point_shader := Shader.new()
	point_shader.code = load("res://spatial.gdshader").code.replace("// POINT_SIZE", "POINT_SIZE = 4.0;")
	points.material_override.shader = point_shader

	var skinned := _add("skinned", _mesh(true, true), {skin = true})
	for i in 2:
		_skeleton.add_bone("bone%d" % i)
	add_child(_skeleton)
	skinned.reparent(_skeleton)
	skinned.skeleton = skinned.get_path_to(_skeleton)
	skinned.skin = _skeleton.create_skin_from_rest_transforms()

	var multimesh := MultiMesh.new()
	multimesh.transform_format = MultiMesh.TRANSFORM_3D
	multimesh.mesh = _mesh(true, false)
	multimesh.instance_count = 1
	multimesh.set_instance_transform(0, Transform3D.IDENTITY)
	var instance := MultiMeshInstance3D.new()
	instance.multimesh = multimesh
	instance.material_override = _material({})
	_place("multimesh", instance)

	# Has to stay visible whatever happens to the meshes above.
	var plain := MeshInstance3D.new()
	var quad := QuadMesh.new()
	quad.center_offset = Vector3(0.4, 0.5, 0.0)
	quad.size = Vector2(0.8, 1.0)
	plain.mesh = quad
	var green := StandardMaterial3D.new()
	green.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	green.albedo_color = Color.GREEN
	plain.material_override = green
	_place("plain", plain)

	var flat := MeshInstance2D.new()
	flat.mesh = _mesh(true, false)
	flat.material = ShaderMaterial.new()
	flat.material.shader = load("res://canvas.gdshader")
	flat.scale = Vector2(90, 120)
	flat.position = Vector2(875, 120)
	add_child(flat)

	if OS.has_feature("web") and JavaScriptBridge.eval("location.search.includes('motion')") \
			or OS.get_cmdline_user_args().has("--motion"):
		get_viewport().debug_draw = Viewport.DEBUG_DRAW_MOTION_VECTORS
		return
	await get_tree().create_timer(4.0).timeout
	_check(flat)


func _process(delta: float) -> void:
	_time += delta
	for i in _skeleton.get_bone_count():
		_skeleton.set_bone_pose_position(i, Vector3(sin(_time * 3.0) * 0.03, 0.0, 0.0))


func _material(parameters: Dictionary) -> ShaderMaterial:
	var material := ShaderMaterial.new()
	material.shader = load("res://spatial.gdshader")
	for key: String in parameters:
		material.set_shader_parameter(key, parameters[key])
	return material


func _add(label: String, mesh: Mesh, parameters: Dictionary) -> MeshInstance3D:
	var instance := MeshInstance3D.new()
	instance.mesh = mesh
	instance.material_override = _material(parameters)
	_place(label, instance)
	return instance


func _place(label: String, node: Node3D) -> void:
	var cell := Vector2(-3.95 + 0.88 * _cells.size(), -0.5)
	_cells[label] = cell
	node.position = Vector3(cell.x, cell.y, 0.0)
	add_child(node)


func _mesh(full: bool, skin: bool, flags := 0, primitive := Mesh.PRIMITIVE_TRIANGLES, tangent := true) -> ArrayMesh:
	var points := primitive == Mesh.PRIMITIVE_POINTS
	var corners: Array[Vector2] = [Vector2(0.0, 0.1), Vector2(0.8, 0.1), Vector2(0.8, 0.9), Vector2(0.0, 0.9)]
	if points:
		corners = [Vector2(0.4, 0.5)]
	var tool := SurfaceTool.new()
	tool.begin(primitive)
	tool.set_custom_format(0, SurfaceTool.CUSTOM_RGBA_FLOAT)
	tool.set_custom_format(1, SurfaceTool.CUSTOM_RGBA8_UNORM)
	tool.set_custom_format(2, SurfaceTool.CUSTOM_RG_HALF)
	tool.set_custom_format(3, SurfaceTool.CUSTOM_R_FLOAT)
	for band in BANDS:
		var t := (band + 1) / 16.0
		for corner in corners:
			if full:
				tool.set_normal(Vector3(t, 0.0, 1.0).normalized())
				if tangent:
					tool.set_tangent(Plane(Vector3(1.0, 0.0, -t).normalized(), 1.0))
				tool.set_color(Color(t, 1.0 - t, 0.5, 1.0))
				tool.set_uv(Vector2(t, 2.0 * t))
				tool.set_uv2(Vector2(3.0 * t, t))
				tool.set_custom(0, Color(t, 2.0 * t, 3.0 * t, 4.0 * t))
				tool.set_custom(1, Color(1.0 - t, t, 0.25, 0.75))
				tool.set_custom(2, Color(5.0 * t, t, 0.0, 0.0))
				tool.set_custom(3, Color(6.0 * t, 0.0, 0.0, 0.0))
			if skin:
				tool.set_bones([0, 1, 0, 1])
				tool.set_weights([0.25, 0.75, 0.0, 0.0])
			tool.add_vertex(Vector3(corner.x, (band + corner.y) / BANDS, 0.0))
		if not points:
			for index: int in [0, 1, 2, 0, 2, 3]:
				tool.add_index(band * 4 + index)
	return tool.commit(null, flags)


func _check(flat: MeshInstance2D) -> void:
	await RenderingServer.frame_post_draw
	var image := get_viewport().get_texture().get_image()
	var bad := 0
	for label in _cells:
		for band in BANDS:
			var at := _cells[label] + Vector2(0.4, (band + 0.5) / BANDS)
			bad += _band(image, label, band, _camera.unproject_position(Vector3(at.x, at.y, 0.0)))
	for band in BANDS:
		bad += _band(image, "canvas", band, flat.transform * Vector2(0.4, (band + 0.5) / BANDS))
	if bad == 0:
		print("Vertex stream check: passed")
	else:
		push_error("Vertex stream check: %d of %d bands failed" % [bad, (_cells.size() + 1) * BANDS])
	if not OS.has_feature("web"):
		if OS.get_cmdline_user_args().has("--save"):
			image.save_png("user://vertex_streams.png")
		get_tree().quit(1 if bad else 0)


func _band(image: Image, label: String, band: int, at: Vector2) -> int:
	var scaled := at * Vector2(image.get_size()) / get_viewport().get_visible_rect().size
	var color := image.get_pixelv(scaled)
	if color.g > 0.9 and color.r < 0.1:
		return 0
	print("  %s %s: %s" % [label, NAMES[band], "wrong value" if color.r > 0.9 else "not drawn %s" % color])
	return 1
