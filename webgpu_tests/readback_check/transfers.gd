extends Node
# Run this project with a live RenderingDevice. In addition to the native
# reference, exercise a WebGPU adapter without read_write rgba8 storage support.

const FLAGS := RenderingDevice.TEXTURE_USAGE_CAN_COPY_FROM_BIT | RenderingDevice.TEXTURE_USAGE_CAN_COPY_TO_BIT | RenderingDevice.TEXTURE_USAGE_CAN_UPDATE_BIT
var resources: Array[RID] = []
var remaining := 0
var rd: RenderingDevice


func _ready() -> void:
	if RenderingServer.get_rendering_device() == null:
		print("transfer checks skipped: no RenderingDevice")
		return
	RenderingServer.call_on_render_thread(_record)


func _rgba(color: Color, count: int) -> PackedByteArray:
	var data := PackedByteArray()
	for i in count:
		data.append_array(PackedByteArray([color.r8, color.g8, color.b8, color.a8]))
	return data


func _keep(rid: RID) -> RID:
	if rid.is_valid():
		resources.append(rid)
	else:
		push_error("transfer checks: invalid resource")
	return rid


func _expect(texture: RID, expected: PackedByteArray, label: String, layer: int = 0) -> void:
	remaining += 1
	if rd.texture_get_data_async(texture, layer, _check.bind(expected, label)) != OK:
		remaining -= 1
		push_error("readback request failed: " + label)


func _check(data: PackedByteArray, expected: PackedByteArray, label: String) -> void:
	if data != expected:
		push_error("readback mismatch: %s, %d vs %d bytes" % [label, data.size(), expected.size()])
	else:
		print("readback ok: ", label)
	remaining -= 1
	if remaining == 0:
		_release.call_deferred()


func _release() -> void:
	RenderingServer.call_on_render_thread(_release_on_render_thread)


func _release_on_render_thread() -> void:
	resources.reverse()
	for rid in resources:
		rd.free_rid(rid)
	resources.clear()


func _record() -> void:
	rd = RenderingServer.get_rendering_device()
	var fmt := RDTextureFormat.new()
	fmt.width = 4
	fmt.height = 4
	fmt.format = RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM
	fmt.usage_bits = FLAGS
	fmt.texture_type = RenderingDevice.TEXTURE_TYPE_2D_ARRAY
	fmt.array_layers = 2
	fmt.mipmaps = 2
	var layer := _rgba(Color.RED, 16)
	layer.append_array(_rgba(Color.BLUE, 4))
	var array := _keep(rd.texture_create(fmt, RDTextureView.new(), [_rgba(Color.GREEN, 20), layer]))
	var view := _keep(rd.texture_create_shared_from_slice(RDTextureView.new(), array, 1, 1))
	if rd.texture_get_data(view, 0) != _rgba(Color.BLUE, 4):
		push_error("readback mismatch: sync layer 1 mip 1")
	_expect(view, _rgba(Color.BLUE, 4), "layer 1 mip 1")

	# Copy coordinates are relative to both views. Read the owner so a
	# matching bug in the destination and readback cannot hide a bad copy.
	var untouched := _rgba(Color.MAGENTA, 20)
	var dst_array := _keep(rd.texture_create(fmt, RDTextureView.new(), [untouched, _rgba(Color.WHITE, 20)]))
	var dst_view := _keep(rd.texture_create_shared_from_slice(RDTextureView.new(), dst_array, 1, 1))
	if rd.texture_copy(view, dst_view, Vector3.ZERO, Vector3.ZERO, Vector3(2, 2, 1), 0, 0, 0, 0) != OK:
		push_error("transfer checks: slice copy rejected")
	_expect(dst_array, _rgba(Color.WHITE, 16) + _rgba(Color.BLUE, 4), "copy into layer 1 mip 1", 1)

	# RD converts this range to absolute mip 1/layer 1 before calling the driver.
	if rd.texture_clear(dst_view, Color.YELLOW, 0, 1, 0, 1) != OK:
		push_error("transfer checks: slice clear rejected")
	_expect(dst_array, _rgba(Color.WHITE, 16) + _rgba(Color.YELLOW, 4), "clear layer 1 mip 1", 1)
	_expect(dst_array, untouched, "slice operations preserve layer 0")

	fmt.texture_type = RenderingDevice.TEXTURE_TYPE_3D
	fmt.array_layers = 1
	fmt.depth = 4
	var slices := PackedByteArray()
	for color in [Color.RED, Color.GREEN, Color.BLUE, Color.WHITE]:
		slices.append_array(_rgba(color, 16))
	slices.append_array(_rgba(Color.YELLOW, 4))
	slices.append_array(_rgba(Color.MAGENTA, 4))
	var volume := _keep(rd.texture_create(fmt, RDTextureView.new(), [slices]))
	if rd.texture_get_data(volume, 0) != slices:
		push_error("readback mismatch: sync volume")
	_expect(volume, slices, "volume 4x4x4 + 2x2x2")

	fmt.texture_type = RenderingDevice.TEXTURE_TYPE_2D
	fmt.depth = 1
	fmt.mipmaps = 1
	fmt.usage_bits |= RenderingDevice.TEXTURE_USAGE_STORAGE_BIT
	var a := _keep(rd.texture_create(fmt, RDTextureView.new()))
	var b := _keep(rd.texture_create(fmt, RDTextureView.new()))
	var c := _keep(rd.texture_create(fmt, RDTextureView.new()))
	var zero := Color(0, 0, 0, 0)
	rd.texture_clear(a, zero, 0, 1, 0, 1)
	rd.texture_clear(a, Color.RED, 0, 1, 0, 1)
	_expect(a, _rgba(Color.RED, 16), "zero then red")
	rd.texture_copy(a, b, Vector3.ZERO, Vector3.ZERO, Vector3(4, 4, 1), 0, 0, 0, 0)
	rd.texture_clear(b, Color.BLUE, 0, 1, 0, 1)
	rd.texture_copy(b, c, Vector3.ZERO, Vector3.ZERO, Vector3(4, 4, 1), 0, 0, 0, 0)
	_expect(c, _rgba(Color.BLUE, 16), "copy then clear then copy")
	rd.texture_clear(a, zero, 0, 1, 0, 1)
	_expect(a, _rgba(zero, 16), "red then zero")

	var file := load("res://increment.glsl") as RDShaderFile
	if file == null:
		push_error("transfer checks: import increment.glsl before running")
		return
	var shader := _keep(rd.shader_create_from_spirv(file.get_spirv()))
	var pipeline := _keep(rd.compute_pipeline_create(shader))
	var groups := PackedInt32Array([4, 4, 1]).to_byte_array()
	var args := _keep(rd.storage_buffer_create(12, groups, RenderingDevice.STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT))
	for indirect in [false, true]:
		var target := _keep(rd.texture_create(fmt, RDTextureView.new(), [_rgba(Color.RED, 16)]))
		var image := RDUniform.new()
		image.uniform_type = RenderingDevice.UNIFORM_TYPE_IMAGE
		image.binding = 0
		image.add_id(target)
		var uniforms := _keep(rd.uniform_set_create([image], shader, 0))
		var compute := rd.compute_list_begin()
		rd.compute_list_bind_compute_pipeline(compute, pipeline)
		rd.compute_list_bind_uniform_set(compute, uniforms, 0)
		if indirect:
			rd.compute_list_dispatch_indirect(compute, args, 0)
		else:
			rd.compute_list_dispatch(compute, 4, 4, 1)
		rd.compute_list_end()
		_expect(target, _rgba(Color8(255, 64, 0), 16), "first dispatch, indirect=%s" % indirect)

		# Each set owns a different sampled shadow of the same image. A new
		# set must see the first write; switching back must see the second.
		var other := _keep(rd.uniform_set_create([image], shader, 0))
		compute = rd.compute_list_begin()
		rd.compute_list_bind_compute_pipeline(compute, pipeline)
		rd.compute_list_bind_uniform_set(compute, other, 0)
		rd.compute_list_dispatch(compute, 4, 4, 1)
		rd.compute_list_add_barrier(compute)
		rd.compute_list_bind_uniform_set(compute, uniforms, 0)
		rd.compute_list_dispatch_indirect(compute, args, 0)
		rd.compute_list_end()
		_expect(target, _rgba(Color8(255, 192, 0), 16), "switch split sets, indirect first=%s" % indirect)
