extends Node

var _rd: RenderingDevice
var _textures: Array[RID]
var _queued := 0
var _failed := false


func _ready() -> void:
	RenderingServer.call_on_render_thread(_start)
	await get_tree().create_timer(15).timeout
	push_error("Texture array upload check: timed out")
	get_tree().quit(1)


func _start() -> void:
	_rd = RenderingServer.get_rendering_device()
	if not _rd:
		push_error("Texture array upload check requires a RenderingDevice backend")
		call_deferred("_quit", 1)
		return

	var sampling := RenderingDevice.TEXTURE_USAGE_SAMPLING_BIT
	var rgba8 := RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM
	_check("three tightly packed layers", rgba8, sampling, Vector2i(5, 3), 3, 1, 60)
	_check("single-layer fallback", rgba8, sampling, Vector2i(5, 3), 1, 1, 60)
	_check("multiple-mip fallback", rgba8, sampling, Vector2i(8, 4), 2, 2, 160)

	# With no texture-formats-tier1, WebGPU promotes this to R32Float.
	_check("R8 storage", RenderingDevice.DATA_FORMAT_R8_UNORM,
			RenderingDevice.TEXTURE_USAGE_STORAGE_BIT, Vector2i(5, 3), 3, 1, 15, true)

	# BC1 has 8 bytes per 4x4 block; this image has 3 blocks per row, 2 rows.
	_check("BC1", RenderingDevice.DATA_FORMAT_BC1_RGBA_UNORM_BLOCK,
			sampling, Vector2i(12, 8), 3, 1, 48, true)
	_finish_if_done()


func _check(label: String, format: RenderingDevice.DataFormat, flags: int, size: Vector2i,
		layers: int, mips: int, layer_bytes: int, optional := false) -> void:
	var config := RDTextureFormat.new()
	config.format = format
	config.width = size.x
	config.height = size.y
	config.texture_type = RenderingDevice.TEXTURE_TYPE_2D_ARRAY
	config.array_layers = layers
	config.mipmaps = mips
	config.usage_bits = flags | RenderingDevice.TEXTURE_USAGE_CAN_COPY_FROM_BIT
	if optional and not _rd.texture_is_format_supported_for_usage(format, config.usage_bits):
		print("Texture array upload check: skipped ", label, " (unsupported)")
		return
	var input: Array[PackedByteArray] = []
	for layer in layers:
		var pixels := PackedByteArray()
		pixels.resize(layer_bytes)
		for i in layer_bytes:
			pixels[i] = (layer * 31 + i * 17) & 255
		input.append(pixels)
	var texture := _rd.texture_create(config, RDTextureView.new(), input)
	if not texture.is_valid():
		push_error("%s: could not create texture" % label)
		_failed = true
		return
	_textures.append(texture)
	for i in layers:
		var status := _rd.texture_get_data_async(texture, i, _compare.bind(input[i], label, i))
		if status == OK:
			_queued += 1
		else:
			push_error("%s: failed to queue readback of layer %d (error %d)" % [label, i, status])
			_failed = true


func _compare(actual: PackedByteArray, expected: PackedByteArray, label: String, layer: int) -> void:
	if actual != expected:
		push_error("%s: layer %d has different bytes" % [label, layer])
		_failed = true
	_queued -= 1
	if _queued == 0:
		call_deferred("_schedule_finish")


func _schedule_finish() -> void:
	# Leave the readback callback before releasing the resources it used.
	RenderingServer.call_on_render_thread(_finish_if_done)


func _finish_if_done() -> void:
	if _queued != 0:
		return
	for texture in _textures:
		_rd.free_rid(texture)
	_textures.clear()
	if not _failed:
		print("Texture array upload check: passed")
	call_deferred("_quit", 1 if _failed else 0)


func _quit(code: int) -> void:
	get_tree().quit(code)
