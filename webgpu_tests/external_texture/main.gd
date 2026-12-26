extends Node
## Imports a GPUTexture of the page into RenderingDevice.

const KEY := 7
const SIZE := 4
const SETUP := """
(() => {
	const device = engine.config.preinitializedWebGPUDevice;
	const texture = device.createTexture({
		size: [4, 4],
		format: 'rgba8unorm',
		usage: GPUTextureUsage.TEXTURE_BINDING | GPUTextureUsage.COPY_SRC | GPUTextureUsage.COPY_DST,
	});
	globalThis.GodotWebGPUExternalTextures = new Map([[7, texture]]);
	globalThis.fillExternalTexture = (r, g, b, a) => {
		const data = new Uint8Array(64);
		for (let i = 0; i < 64; i += 4) {
			data.set([r, g, b, a], i);
		}
		device.queue.writeTexture({ texture }, data, { bytesPerRow: 16 }, [4, 4]);
	};
	return 1;
})()
"""

var _rd: RenderingDevice
var _failed: Array[String] = []


func _ready() -> void:
	_rd = RenderingServer.get_rendering_device()
	if not OS.has_feature("web"):
		print("External texture check: passed (nothing to test outside the browser)")
		get_tree().quit(0)
		return
	if _rd == null or JavaScriptBridge.eval(SETUP, true) != 1:
		print("External texture check: FAILED (setup)")
		return
	await get_tree().process_frame

	_fill([32, 96, 160, 224])
	var tex := _import(KEY, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM)
	_check_color("import", tex, [32, 96, 160, 224])
	_fill([200, 10, 20, 255])
	_check_color("page_update", tex, [200, 10, 20, 255])
	if tex.is_valid():
		_rd.free_rid(tex)
	for i in 5: # Freed resources are released a few frames later.
		await get_tree().process_frame
	_fill([1, 2, 3, 4])
	tex = _import(KEY, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM)
	_check_color("import_again_after_free", tex, [1, 2, 3, 4])
	if tex.is_valid():
		_rd.free_rid(tex)

	_check_empty("unknown_key", _import(KEY + 1, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM))
	_check_empty("wrong_format", _import(KEY, RenderingDevice.DATA_FORMAT_R16G16B16A16_SFLOAT))

	if _failed.is_empty():
		print("External texture check: passed")
	else:
		print("External texture check: FAILED (%s)" % ", ".join(_failed))


func _fill(color: Array) -> void:
	JavaScriptBridge.eval("fillExternalTexture(%d, %d, %d, %d)" % color, true)


func _import(key: int, format: RenderingDevice.DataFormat) -> RID:
	return _rd.texture_create_from_extension(
			RenderingDevice.TEXTURE_TYPE_2D, format, RenderingDevice.TEXTURE_SAMPLES_1,
			RenderingDevice.TEXTURE_USAGE_SAMPLING_BIT, key, SIZE, SIZE, 1, 1)


func _check_empty(check: String, rid: RID) -> void:
	if rid.is_valid():
		_rd.free_rid(rid)
		_fail(check, "a valid RID", "an empty RID")
	else:
		print("ok: %s" % check)


func _check_color(check: String, tex: RID, color: Array) -> void:
	if not tex.is_valid():
		_fail(check, "an empty RID", "a valid RID")
		return
	var fmt := RDTextureFormat.new()
	fmt.width = SIZE
	fmt.height = SIZE
	fmt.format = RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM
	fmt.usage_bits = RenderingDevice.TEXTURE_USAGE_STORAGE_BIT | RenderingDevice.TEXTURE_USAGE_CAN_COPY_FROM_BIT
	var dst := _rd.texture_create(fmt, RDTextureView.new())
	var sampler := _rd.sampler_create(RDSamplerState.new())
	var shader := _rd.shader_create_from_spirv((load("res://fetch.glsl") as RDShaderFile).get_spirv())
	var pipeline := _rd.compute_pipeline_create(shader)

	var src_uniform := RDUniform.new()
	src_uniform.uniform_type = RenderingDevice.UNIFORM_TYPE_SAMPLER_WITH_TEXTURE
	src_uniform.binding = 0
	src_uniform.add_id(sampler)
	src_uniform.add_id(tex)
	var dst_uniform := RDUniform.new()
	dst_uniform.uniform_type = RenderingDevice.UNIFORM_TYPE_IMAGE
	dst_uniform.binding = 1
	dst_uniform.add_id(dst)
	var uniform_set := _rd.uniform_set_create([src_uniform, dst_uniform], shader, 0)

	var list := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(list, pipeline)
	_rd.compute_list_bind_uniform_set(list, uniform_set, 0)
	_rd.compute_list_dispatch(list, SIZE, SIZE, 1)
	_rd.compute_list_end()
	# The page writes on the same queue, so read before it writes again.
	var data := _rd.texture_get_data(dst, 0)

	var expected := PackedByteArray()
	for i in SIZE * SIZE:
		expected.append_array(PackedByteArray(color))
	if data == expected:
		print("ok: %s" % check)
	else:
		_fail(check, str(data.slice(0, 4)), str(color))
	for rid: RID in [uniform_set, pipeline, shader, sampler, dst]:
		_rd.free_rid(rid)


func _fail(check: String, got: String, expected: String) -> void:
	_failed.append(check)
	print("FAILED: %s: %s expected %s" % [check, got, expected])
