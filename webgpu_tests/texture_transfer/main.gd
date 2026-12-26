extends Node
# Texture copies between formats, multisample resolves and clears of packed formats.
# In WebGPU one invalid command loses every command of the frame, so each check runs
# in a frame of its own and cannot fail because of another one.

const USAGE := RenderingDevice.TEXTURE_USAGE_SAMPLING_BIT | RenderingDevice.TEXTURE_USAGE_CAN_UPDATE_BIT | RenderingDevice.TEXTURE_USAGE_CAN_COPY_FROM_BIT | RenderingDevice.TEXTURE_USAGE_CAN_COPY_TO_BIT
const ATTACHMENT := RenderingDevice.TEXTURE_USAGE_COLOR_ATTACHMENT_BIT
const R32_UINT := RenderingDevice.DATA_FORMAT_R32_UINT
const R32_SFLOAT := RenderingDevice.DATA_FORMAT_R32_SFLOAT
const RGBA8 := RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM
const TYPE_2D := RenderingDevice.TEXTURE_TYPE_2D
const TYPE_2D_ARRAY := RenderingDevice.TEXTURE_TYPE_2D_ARRAY
const TYPE_3D := RenderingDevice.TEXTURE_TYPE_3D
const ONE_BITS := 0x3f800000 # 1.0 as a 32-bit float.
const TIMEOUT_MSEC := 10000

# Bits and shift of the red, green, blue and alpha channels in the 16-bit value.
const PACKED_FORMATS := {
	"R4G4B4A4": [RenderingDevice.DATA_FORMAT_R4G4B4A4_UNORM_PACK16, [4, 4, 4, 4], [12, 8, 4, 0]],
	"B4G4R4A4": [RenderingDevice.DATA_FORMAT_B4G4R4A4_UNORM_PACK16, [4, 4, 4, 4], [4, 8, 12, 0]],
	"B5G6R5": [RenderingDevice.DATA_FORMAT_B5G6R5_UNORM_PACK16, [5, 6, 5, 0], [0, 5, 11, 0]],
}

var _rd: RenderingDevice
var _textures: Array[RID] = []
var _pending := 0
var _error := ""
var _failed: PackedStringArray = []


func _ready() -> void:
	_rd = RenderingServer.get_rendering_device()
	if _rd == null:
		push_error("Texture transfer check requires a RenderingDevice renderer")
		_quit(1)
		return

	await _run("copy R32_UINT to R32_SFLOAT", _copy_2d.bind(R32_UINT, R32_SFLOAT))
	await _run("copy R32_SFLOAT to R32_UINT", _copy_2d.bind(R32_SFLOAT, R32_UINT))
	await _run("copy R32_UINT to R32_UINT", _copy_2d.bind(R32_UINT, R32_UINT))
	await _run("copy part of a 3D texture", _copy_3d)
	await _run("copy two layers", _copy_layers)
	await _run("resolve 4x4 to 4x4", _resolve.bind(Vector2i(4, 4)))
	# Vulkan does not allow these commands, so a native driver may do anything.
	if OS.has_feature("web"):
		await _run("resolve 4x4 to 4x8 is skipped", _resolve.bind(Vector2i(4, 8)))
		await _run("resolve 4x4 to 8x4 is skipped", _resolve.bind(Vector2i(8, 4)))
		await _run("copy between texel sizes is skipped", _copy_texel_sizes)
	else:
		print("skipped: mismatched resolves and copies (web only)")
	for packed: String in PACKED_FORMATS:
		if not _rd.texture_is_format_supported_for_usage(PACKED_FORMATS[packed][0], USAGE):
			print("skipped: clear %s (unsupported)" % packed)
			continue
		for type: int in [TYPE_2D, TYPE_3D]:
			for color: Color in [Color.RED, Color(0.3, 0.6, 0.9, 0.4)]:
				await _run("clear %s %s with %s" % [packed, "3D" if type == TYPE_3D else "2D", color],
						_clear_packed.bind(PACKED_FORMATS[packed], type, color))

	if _failed.is_empty():
		print("Texture transfer check: passed")
	else:
		print("Texture transfer check: FAILED (%s)" % ", ".join(_failed))
	_quit(0 if _failed.is_empty() else 1)


func _quit(code: int) -> void:
	# A browser keeps the page open so that the result can be read.
	if not OS.has_feature("web"):
		get_tree().quit(code)


func _run(label: String, check: Callable) -> void:
	_error = ""
	RenderingServer.call_on_render_thread(check)
	var start := Time.get_ticks_msec()
	await get_tree().process_frame
	while _pending > 0 and Time.get_ticks_msec() - start < TIMEOUT_MSEC:
		await get_tree().process_frame
	if _pending > 0:
		_pending = 0
		_fail("no readback")
	RenderingServer.call_on_render_thread(_free_textures)
	if _error.is_empty():
		print("ok: ", label)
	else:
		print("FAILED: %s: %s" % [label, _error])
		_failed.append(label)


func _fail(message: String) -> void:
	if _error.is_empty():
		_error = message


func _free_textures() -> void:
	for texture in _textures:
		_rd.free_rid(texture)
	_textures.clear()


func _texture(format: int, size: Vector3i, type := TYPE_2D, data: Array[PackedByteArray] = [],
		usage := USAGE, samples := RenderingDevice.TEXTURE_SAMPLES_1) -> RID:
	var config := RDTextureFormat.new()
	config.format = format
	config.width = size.x
	config.height = size.y
	config.texture_type = type
	if type == TYPE_3D:
		config.depth = size.z
	else:
		config.array_layers = size.z
	config.usage_bits = usage
	config.samples = samples
	var texture := _rd.texture_create(config, RDTextureView.new(), data)
	if texture.is_valid():
		_textures.append(texture)
	else:
		_fail("could not create a texture")
	return texture


func _expect(texture: RID, expected: PackedByteArray, what: String, layer := 0) -> void:
	_pending += 1
	if _rd.texture_get_data_async(texture, layer, _compare.bind(expected, what)) != OK:
		_pending -= 1
		_fail("could not read " + what)


func _compare(data: PackedByteArray, expected: PackedByteArray, what: String) -> void:
	_pending -= 1
	if data != expected:
		_fail("%s is %s, expected %s" % [what, data.hex_encode().left(64), expected.hex_encode().left(64)])


func _filled(value: int, count: int) -> PackedByteArray:
	var values := PackedInt32Array()
	values.resize(count)
	values.fill(value)
	return values.to_byte_array()


func _copy(from: RID, to: RID, size: Vector3, from_pos := Vector3.ZERO, to_pos := Vector3.ZERO, from_layer := 0, to_layer := 0) -> void:
	if _rd.texture_copy(from, to, from_pos, to_pos, size, 0, 0, from_layer, to_layer) != OK:
		_fail("texture_copy was rejected")


# Clears a texture in the same frame as the command under test. It is an attachment
# because the driver clears those in the command encoder, and others outside of it.
func _expect_later_clear() -> void:
	var texture := _texture(RGBA8, Vector3i(4, 4, 1), TYPE_2D, [_filled(0, 16)], USAGE | ATTACHMENT)
	_rd.texture_clear(texture, Color.WHITE, 0, 1, 0, 1)
	_expect(texture, _filled(0xffffffff, 16), "the texture cleared afterwards")


func _copy_2d(from_format: int, to_format: int) -> void:
	var from := _texture(from_format, Vector3i(4, 4, 1), TYPE_2D, [_filled(ONE_BITS, 16)])
	var to := _texture(to_format, Vector3i(4, 4, 1), TYPE_2D, [_filled(0, 16)])
	_copy(from, to, Vector3(4, 4, 1))
	_expect(to, _filled(ONE_BITS, 16), "the target")


func _copy_3d() -> void:
	const SIZE := 4
	var region := Vector3i(3, 2, 2)
	var from_pos := Vector3i(1, 2, 1)
	var to_pos := Vector3i(0, 1, 2)
	var values := PackedFloat32Array()
	for i in SIZE * SIZE * SIZE:
		values.append(i + 1)
	var expected := PackedFloat32Array()
	expected.resize(values.size())
	for z in region.z:
		for y in region.y:
			for x in region.x:
				var from_texel := from_pos + Vector3i(x, y, z)
				var to_texel := to_pos + Vector3i(x, y, z)
				expected[(to_texel.z * SIZE + to_texel.y) * SIZE + to_texel.x] = values[(from_texel.z * SIZE + from_texel.y) * SIZE + from_texel.x]
	var from := _texture(R32_UINT, Vector3i.ONE * SIZE, TYPE_3D, [values.to_byte_array()])
	var to := _texture(R32_SFLOAT, Vector3i.ONE * SIZE, TYPE_3D, [_filled(0, values.size())])
	_copy(from, to, region, from_pos, to_pos)
	_expect(to, expected.to_byte_array(), "the target")


func _copy_layers() -> void:
	var from := _texture(R32_UINT, Vector3i(4, 4, 2), TYPE_2D_ARRAY, [_filled(ONE_BITS, 16), _filled(ONE_BITS + 1, 16)])
	var to := _texture(R32_SFLOAT, Vector3i(4, 4, 2), TYPE_2D_ARRAY, [_filled(0, 16), _filled(0, 16)])
	_copy(from, to, Vector3(4, 4, 1), Vector3.ZERO, Vector3.ZERO, 0, 1)
	_copy(from, to, Vector3(4, 4, 1), Vector3.ZERO, Vector3.ZERO, 1, 0)
	_expect(to, _filled(ONE_BITS + 1, 16), "layer 0", 0)
	_expect(to, _filled(ONE_BITS, 16), "layer 1", 1)


func _copy_texel_sizes() -> void:
	var from := _texture(R32_UINT, Vector3i(4, 4, 1), TYPE_2D, [_filled(ONE_BITS, 16)])
	var to := _texture(RenderingDevice.DATA_FORMAT_R32G32_UINT, Vector3i(4, 4, 1), TYPE_2D, [_filled(7, 32)])
	_copy(from, to, Vector3(4, 4, 1))
	_expect_later_clear()
	_expect(to, _filled(7, 32), "the target")


func _resolve(size: Vector2i) -> void:
	const GREY := 0x40404040
	var from := _texture(RGBA8, Vector3i(4, 4, 1), TYPE_2D, [], USAGE & ~RenderingDevice.TEXTURE_USAGE_CAN_UPDATE_BIT | ATTACHMENT, RenderingDevice.TEXTURE_SAMPLES_4)
	var to := _texture(RGBA8, Vector3i(size.x, size.y, 1), TYPE_2D, [_filled(GREY, size.x * size.y)], USAGE | ATTACHMENT)
	_rd.texture_clear(from, Color.WHITE, 0, 1, 0, 1)
	if _rd.texture_resolve_multisample(from, to) != OK:
		_fail("texture_resolve_multisample was rejected")
	_expect_later_clear()
	_expect(to, _filled(0xffffffff if size == Vector2i(4, 4) else GREY, size.x * size.y), "the target")


func _clear_packed(format: Array, type: int, color: Color) -> void:
	# GPUs multiply in 32 bits, which decides the rounding of 0.9 * 15.
	var channels := PackedFloat32Array()
	for i in 4:
		channels.append(color[i] * ((1 << format[1][i]) - 1))
	var value := 0
	for i in 4:
		value |= roundi(channels[i]) << format[2][i]
	var size := Vector3i(4, 4, 4 if type == TYPE_3D else 1)
	var expected := PackedByteArray()
	expected.resize(size.x * size.y * size.z * 2)
	for i in expected.size() / 2:
		expected.encode_u16(i * 2, value)
	var texture := _texture(format[0], size, type)
	_rd.texture_clear(texture, color, 0, 1, 0, 1)
	_expect(texture, expected, "the texture")
