extends ColorRect
# Texture2D.get_image() must return the pixels (all mipmaps) on the first call, also from the
# startup scene's _ready(). WebGPU reads textures back asynchronously, so the
# driver has to wait for the copy (through JSPI on the web).


func _ready() -> void:
	_check("startup _ready")
	_check_resident_texture()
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


func _write_ctex(path: String, pixels: PackedByteArray) -> bool:
	var f := FileAccess.open(path, FileAccess.WRITE)
	if f == null:
		return false
	f.store_buffer("GST2".to_ascii_buffer())
	# Version, width, height, flags, mip limit and three reserved fields.
	for value in [1, 1, 1, 0, 0, 0, 0, 0]:
		f.store_32(value)
	f.store_32(0) # DATA_FORMAT_IMAGE
	f.store_16(1)
	f.store_16(1)
	f.store_32(0) # No extra mipmaps.
	f.store_32(Image.FORMAT_RGBA8)
	f.store_buffer(pixels)
	f.close()
	return true


func _check_resident_texture() -> void:
	var path := "user://resident-%d.ctex" % Time.get_ticks_usec()
	var red := PackedByteArray([255, 0, 0, 255])
	var blue := PackedByteArray([0, 0, 255, 255])
	var texture := CompressedTexture2D.new()
	if not _write_ctex(path, red) or texture.load(path) != OK or not _write_ctex(path, blue):
		push_error("readback: failed to set up resident texture")
		return
	var got := texture.get_image()
	DirAccess.remove_absolute(path)
	if got == null or got.get_data() != red:
		push_error("readback: resident texture must stay red after replacing its file")
	else:
		print("readback ok: resident texture")
