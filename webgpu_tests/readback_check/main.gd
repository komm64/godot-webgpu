extends ColorRect
# Texture2D.get_image() must return the pixels (all mipmaps) on the first call, also from the
# startup scene's _ready(). WebGPU reads textures back asynchronously, so the
# driver has to wait for the copy (through JSPI on the web).


func _ready() -> void:
	_check("startup _ready")
	await get_tree().process_frame
	_check("a later frame")


func _check(when: String) -> void:
	var img := Image.create_empty(4, 4, false, Image.FORMAT_RGBA8)
	img.fill(Color(1, 0.5, 0, 1))
	img.generate_mipmaps() # Every mipmap must come back too.
	var got := ImageTexture.create_from_image(img).get_image()
	if got == null or got.get_data() != img.get_data():
		push_error("readback: get_image() in %s returned %s" % [when, got])
	else:
		print("readback ok: ", when)
