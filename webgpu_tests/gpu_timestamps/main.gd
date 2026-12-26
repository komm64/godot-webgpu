extends Node
## GPU timestamps: a long dispatch must take longer than a short one, results
## never run backwards, and a viewport reports its GPU time. Devices without
## timestamp queries must report zero.

const GROUPS := 64
const FRAMES := 30
const LAYERS := 40
const NAMES: Array[String] = ["check start", "check long", "check short"]

var _rd: RenderingDevice
var _shader: RID
var _pipeline: RID
var _buffer: RID
var _set: RID
var _failures: Array[String] = []
var _samples := 0
var _long_ns := 0
var _short_ns := 0
var _any_time := false


func _ready() -> void:
	_rd = RenderingServer.get_rendering_device()
	if _rd == null:
		_finish(["no RenderingDevice"])
		return
	_add_layers()
	var supported := await _has_timestamps()
	RenderingServer.call_on_render_thread(_create)
	var viewport := get_viewport().get_viewport_rid()
	RenderingServer.viewport_set_measure_render_time(viewport, true)
	var viewport_ms := 0.0
	for i in FRAMES:
		RenderingServer.call_on_render_thread(_read)
		RenderingServer.call_on_render_thread(_record)
		await get_tree().process_frame
		viewport_ms = maxf(viewport_ms, RenderingServer.viewport_get_measured_render_time_gpu(viewport))
	RenderingServer.viewport_set_measure_render_time(viewport, false)
	RenderingServer.call_on_render_thread(_free)
	await get_tree().process_frame

	print("timestamps: %d samples, long %.3f ms, short %.3f ms, viewport %.3f ms" % [_samples, _long_ns / 1e6, _short_ns / 1e6, viewport_ms])
	if _samples == 0:
		_failures.append("no captured timestamps came back")
	if supported:
		if _long_ns <= _short_ns:
			_failures.append("the long dispatch did not take longer than the short one")
		# One second is far above what drawing the layers can take.
		if viewport_ms <= 0.0 or viewport_ms > 1000.0:
			_failures.append("the viewport's GPU time is %f ms" % viewport_ms)
	else:
		print("skipped: the device has no timestamp queries")
		if _any_time or viewport_ms != 0.0:
			_failures.append("a device without timestamp queries reported a time")
	_finish(_failures)


# Browsers round the times to about 100 microseconds, and an empty viewport can take less.
func _add_layers() -> void:
	for i in LAYERS:
		var layer := ColorRect.new()
		layer.color = Color(randf(), randf(), randf(), 0.1)
		layer.set_anchors_preset(Control.PRESET_FULL_RECT)
		add_child(layer)


func _has_timestamps() -> bool:
	if not OS.has_feature("web"):
		return true
	JavaScriptBridge.eval("navigator.gpu.requestAdapter().then((a) => { window.checkTimestamps = a.features.has('timestamp-query') ? 1 : 0; })", true)
	for i in 600:
		var result: Variant = JavaScriptBridge.eval("window.checkTimestamps", true)
		if result != null:
			return int(result) == 1
		await get_tree().process_frame
	_failures.append("no answer about the adapter's features")
	return false


func _create() -> void:
	_shader = _rd.shader_create_from_spirv(load("res://busy.glsl").get_spirv())
	_pipeline = _rd.compute_pipeline_create(_shader)
	_buffer = _rd.storage_buffer_create(GROUPS * 64 * 4)
	var uniform := RDUniform.new()
	uniform.uniform_type = RenderingDevice.UNIFORM_TYPE_STORAGE_BUFFER
	uniform.binding = 0
	uniform.add_id(_buffer)
	_set = _rd.uniform_set_create([uniform], _shader, 0)


func _dispatch(iterations: int) -> void:
	var push := PackedInt32Array([iterations, 0, 0, 0]).to_byte_array()
	var list := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(list, _pipeline)
	_rd.compute_list_bind_uniform_set(list, _set, 0)
	_rd.compute_list_set_push_constant(list, push, push.size())
	_rd.compute_list_dispatch(list, GROUPS, 1, 1)
	_rd.compute_list_end()


func _record() -> void:
	_rd.capture_timestamp(NAMES[0])
	_dispatch(20000)
	_rd.capture_timestamp(NAMES[1])
	_dispatch(1)
	_rd.capture_timestamp(NAMES[2])


func _read() -> void:
	var times := {}
	var previous := 0
	for i in _rd.get_captured_timestamps_count():
		var time := _rd.get_captured_timestamp_gpu_time(i)
		_any_time = _any_time or time != 0
		if time < previous:
			_failures.append("timestamp %d is earlier than the one before it" % i)
		previous = time
		times[_rd.get_captured_timestamp_name(i)] = time
	if times.has_all(NAMES):
		_samples += 1
		_long_ns += times[NAMES[1]] - times[NAMES[0]]
		_short_ns += times[NAMES[2]] - times[NAMES[1]]


func _free() -> void:
	for rid: RID in [_set, _buffer, _pipeline, _shader]:
		_rd.free_rid(rid)


func _finish(failures: Array[String]) -> void:
	for failure in failures:
		print("FAILED: ", failure)
	print("GPU timestamps check: passed" if failures.is_empty() else "GPU timestamps check: FAILED")
	if not OS.has_feature("web"):
		get_tree().quit(0 if failures.is_empty() else 1)
