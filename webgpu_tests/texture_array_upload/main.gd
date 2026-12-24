extends Node

var _rd: RenderingDevice
var _textures: Array[RID]
var _queued := 0
var _failed := false
var _check_bc1_next := false
var _benchmark := false


func _ready() -> void:
	_benchmark = OS.get_cmdline_user_args().has("--array-benchmark")
	if OS.has_feature("web"):
		_benchmark = _benchmark or JavaScriptBridge.eval("new URLSearchParams(location.search).has('array-benchmark')")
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
	if _benchmark:
		_check("32 MiB RGBA8", rgba8, sampling, Vector2i(512, 512), 32, 1, 512 * 512 * 4)
		_finish_if_done()
		return

	_check("three tightly packed layers", rgba8, sampling, Vector2i(5, 3), 3, 1, 60)
	_check("single layer", rgba8, sampling, Vector2i(5, 3), 1, 1, 60)
	_check("multiple mips", rgba8, sampling, Vector2i(8, 4), 2, 2, 160)

	# With no texture-formats-tier1, WebGPU has no storage access to this format
	# and the driver creates the texture without storage usage.
	_check("R8 storage", RenderingDevice.DATA_FORMAT_R8_UNORM,
			RenderingDevice.TEXTURE_USAGE_STORAGE_BIT, Vector2i(5, 3), 3, 1, 15, true)

	# A compressed copy validation error invalidates the entire command buffer.
	# Run BC1 separately so it cannot mask failures in the other uploads.
	_check_bc1_next = true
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
		if _benchmark:
			pixels.fill(layer + 1)
		else:
			for i in layer_bytes:
				pixels[i] = (layer * 31 + i * 17) & 255
		input.append(pixels)
	var view := RDTextureView.new()
	var start := Time.get_ticks_usec()
	var texture := _rd.texture_create(config, view, input)
	var create_us := Time.get_ticks_usec() - start
	if not texture.is_valid():
		push_error("%s: could not create texture" % label)
		_failed = true
		return
	_textures.append(texture)
	# The benchmark samples only the last layer; full coverage is a separate run.
	for i in range(layers - 1 if _benchmark else 0, layers):
		var callback := _compare.bind(input[i], label, i, start, create_us)
		var status := _rd.texture_get_data_async(texture, i, callback)
		if status == OK:
			_queued += 1
		else:
			push_error("%s: failed to queue readback of layer %d (error %d)" % [label, i, status])
			_failed = true


func _compare(actual: PackedByteArray, expected: PackedByteArray, label: String, layer: int,
		start: int, create_us: int) -> void:
	var end_to_end_us := Time.get_ticks_usec() - start
	if actual != expected:
		push_error("%s: layer %d has different bytes" % [label, layer])
		_failed = true
	elif _benchmark:
		print("Texture array benchmark: %s, create_us=%d, last_layer_callback_us=%d" % [
				label, create_us, end_to_end_us])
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
	if _check_bc1_next:
		_check_bc1_next = false
		if not _failed:
			print("Texture array upload check: uncompressed cases passed")
		var bc1 := RenderingDevice.DATA_FORMAT_BC1_RGBA_UNORM_BLOCK
		var sampling := RenderingDevice.TEXTURE_USAGE_SAMPLING_BIT
		# Each 4x4 block is 8 bytes. Exercise short rows and multiple download regions.
		_check("BC1", bc1, sampling, Vector2i(12, 8), 3, 1, 48, true)
		_check("BC1 wide", bc1, sampling, Vector2i(132, 8), 2, 1, 528, true)
		# Logical mips 12x8, 6x4, 3x2 and 1x1 occupy 6 + 2 + 1 + 1 blocks.
		_check("BC1 mip chain", bc1, sampling, Vector2i(12, 8), 2, 4, 80, true)
		if _queued != 0:
			return
	if not _failed and not _benchmark:
		print("Texture array upload check: passed")
	call_deferred("_quit", 1 if _failed else 0)


func _quit(code: int) -> void:
	get_tree().quit(code)
