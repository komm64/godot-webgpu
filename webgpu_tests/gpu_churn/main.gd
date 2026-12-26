extends Node2D
# Creates and frees GPU resources every frame, the way a game that redraws its
# CanvasItems or rebuilds meshes does: _draw() polygons (vertex and index
# buffers), an ArrayMesh rebuilt each frame and a small ImageTexture.
# The demo sweep counts the live GPUBuffer/GPUTexture/GPUQuerySet objects and
# fails when they keep growing, so a free that only drops the reference
# (leaving the memory to the JS garbage collector) shows up here (#80).

const CIRCLES := 200

var _mesh := ArrayMesh.new()
var _tex: ImageTexture
var _frame := 0


func _ready() -> void:
	$Mesh.mesh = _mesh


func _process(_delta: float) -> void:
	_frame += 1
	queue_redraw()

	_mesh.clear_surfaces()
	var verts := PackedVector3Array()
	var t := _frame * 0.05
	for i in 32:
		var a := TAU * i / 32.0 + t
		verts.append(Vector3(0, 0, 0))
		verts.append(Vector3(cos(a), sin(a), 0))
		verts.append(Vector3(cos(a + TAU / 32.0), sin(a + TAU / 32.0), 0))
	var arrays := []
	arrays.resize(Mesh.ARRAY_MAX)
	arrays[Mesh.ARRAY_VERTEX] = verts
	_mesh.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, arrays)

	var img := Image.create_empty(8, 8, false, Image.FORMAT_RGBA8)
	img.fill(Color.from_hsv(fmod(t, 1.0), 0.8, 1.0))
	_tex = ImageTexture.create_from_image(img)


func _draw() -> void:
	var size := get_viewport_rect().size
	for i in CIRCLES:
		var p := Vector2(fmod(i * 37.0 + _frame, size.x), fmod(i * 53.0 + _frame * 0.5, size.y))
		draw_circle(p, 6.0 + (i % 5), Color.from_hsv(i / float(CIRCLES), 0.7, 1.0))
	if _tex:
		draw_texture_rect(_tex, Rect2(8, 8, 64, 64), false)
