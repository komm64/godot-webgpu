extends Node
## Web bench ramp controller (SPEC.md section 1).
##
## Builds each benchmark scene at a growing workload `n`, measures the median
## frame time and reports every measurement as a `WGB|` JSON message. On the
## web export the same messages are posted to `window.parent`.

# --- Workload per scene -----------------------------------------------------
const SCENE_IDS: Array[String] = ["sprites2d", "city3d", "particles3d", "crowd3d", "forest3d"]
const SCENE_PATHS := {
	"sprites2d": "res://scenes/sprites2d.tscn",
	"city3d": "res://scenes/city3d.tscn",
	"particles3d": "res://scenes/particles3d.tscn",
	"crowd3d": "res://scenes/crowd3d.tscn",
	"forest3d": "res://scenes/forest3d.tscn",
}
# Workload sizes come from the scene scripts (bench_n0 / bench_n0_fast).
# Only a safety cap remains: the ramp grows until a step is bad or the scene
# time limit is reached.
const N_SAFETY := 4_000_000

# --- Ramp timing and thresholds --------------------------------------------
const WARMUP_S := 1.0
const MEASURE_S := 1.0
const SETTLE_S := 0.3
const TARGET_MS := 33.4
const GROWTH := 1.6
const SEARCH_STEPS := 3
const SCENE_LIMIT_S := 20.0
# Prep: wait until no frame exceeds PREP_SPIKE_MS for WARMUP_S (shader and
# pipeline compiles settle), capped at PREP_LIMIT_S. Not part of the score;
# reported as a "prep" event so cold vs cached caches stay visible.
const PREP_SPIKE_MS := 100.0
const PREP_LIMIT_S := 60.0

# `--bench-fast` (headless tests only): a few short steps per scene.
const FAST_WARMUP_S := 0.1
const FAST_MEASURE_S := 0.2
const FAST_SETTLE_S := 0.05
const FAST_STEPS := 3
const FAST_SCENE_LIMIT_S := 4.0

enum Phase { IDLE, WARMUP, SETTLE, MEASURE, DONE }

var _fast := false
var _runs: Array[String] = []
var _run_index := 0
var _scene_id := ""
var _holder: Node = null

var _phase: int = Phase.IDLE
var _phase_start_usec := 0
var _scene_start_usec := 0
var _engine_start_usec := 0
var _beat_usec := 0
var _last_frame_usec := 0
var _warmup_us := 0
var _measure_us := 0
var _settle_us := 0
var _limit_us := 0
var _stable_since_usec := 0

var _n := 0
var _n0 := 0
var _n_max := 0
var _samples: Array[float] = []
var _steps: Array[Dictionary] = []
var _last_good_n := -1
var _last_good_ms := 0.0
var _last_draw_calls := 0

var _searching := false
var _search_lo := 0
var _search_hi := 0
var _search_done := 0


func _ready() -> void:
	_engine_start_usec = Time.get_ticks_usec()
	_beat_usec = _engine_start_usec
	_parse_args()
	if not _runs.is_empty():
		_start_scene(0)


func _parse_args() -> void:
	var wanted := ""
	for arg in OS.get_cmdline_user_args():
		if arg == "--bench-fast":
			_fast = true
		elif arg.begins_with("--bench-scene="):
			wanted = arg.substr("--bench-scene=".length())
	if wanted != "":
		if SCENE_IDS.has(wanted):
			_runs.append(wanted)
		else:
			_emit(wanted, "error", {"msg": "unknown bench scene: " + wanted})
	elif not OS.has_feature("web"):
		_runs.assign(SCENE_IDS)
	else:
		_emit("", "error", {"msg": "--bench-scene=<id> is required on web"})


func _process(_delta: float) -> void:
	if _phase == Phase.IDLE or _phase == Phase.DONE:
		return
	var now := Time.get_ticks_usec()
	if now - _beat_usec >= 1_000_000:
		_beat_usec = now
		_emit(_scene_id, "beat", {})
	var frame_ms := 0.0
	if _last_frame_usec > 0:
		frame_ms = float(now - _last_frame_usec) / 1000.0
	_last_frame_usec = now
	var scene_elapsed := now - _scene_start_usec
	match _phase:
		Phase.WARMUP:
			if frame_ms > PREP_SPIKE_MS:
				_stable_since_usec = now
			if now - _stable_since_usec >= _warmup_us or scene_elapsed >= int(PREP_LIMIT_S * 1_000_000.0):
				_emit(_scene_id, "prep", {"ms": int(float(scene_elapsed) / 1000.0)})
				# The scene time limit counts from the end of prep.
				_scene_start_usec = now
				_begin_measure(now)
		Phase.SETTLE:
			if scene_elapsed >= _limit_us:
				_finish_scene()
			elif now - _phase_start_usec >= _settle_us:
				_begin_measure(now)
		Phase.MEASURE:
			if frame_ms > 0.0:
				_samples.append(frame_ms)
			if now - _phase_start_usec >= _measure_us or scene_elapsed >= _limit_us:
				_finish_measure(now)


func _start_scene(index: int) -> void:
	_run_index = index
	_scene_id = _runs[index]
	_warmup_us = int((FAST_WARMUP_S if _fast else WARMUP_S) * 1_000_000.0)
	_measure_us = int((FAST_MEASURE_S if _fast else MEASURE_S) * 1_000_000.0)
	_settle_us = int((FAST_SETTLE_S if _fast else SETTLE_S) * 1_000_000.0)
	_limit_us = int((FAST_SCENE_LIMIT_S if _fast else SCENE_LIMIT_S) * 1_000_000.0)
	_steps.clear()
	_samples.clear()
	_last_good_n = -1
	_last_good_ms = 0.0
	_last_draw_calls = 0
	_searching = false
	_search_done = 0
	_last_frame_usec = 0
	var path: String = SCENE_PATHS[_scene_id]
	var packed := load(path) as PackedScene
	if packed == null:
		_emit(_scene_id, "error", {"msg": "missing scene: " + path})
		_finish_scene()
		return
	_holder = packed.instantiate()
	add_child(_holder)
	if not _holder.has_method("set_workload") \
			or not _holder.has_method("bench_n0") \
			or not _holder.has_method("bench_n0_fast"):
		_emit(_scene_id, "error", {"msg": "scene API missing in " + path})
		_finish_scene()
		return
	_n0 = int(_holder.call("bench_n0_fast" if _fast else "bench_n0"))
	_n_max = N_SAFETY
	_set_workload(_n0)
	_scene_start_usec = Time.get_ticks_usec()
	_phase = Phase.WARMUP
	_phase_start_usec = _scene_start_usec
	_stable_since_usec = _scene_start_usec
	_send_ready_next_frame(_scene_id)


func _send_ready_next_frame(scene_id: String) -> void:
	await get_tree().process_frame
	_emit(scene_id, "ready", {
		"driver": RenderingServer.get_current_rendering_driver_name(),
		"method": RenderingServer.get_current_rendering_method(),
		"adapter": RenderingServer.get_video_adapter_name(),
		"vendor": RenderingServer.get_video_adapter_vendor(),
		"api": RenderingServer.get_video_adapter_api_version(),
	})


func _begin_measure(now: int) -> void:
	_samples.clear()
	_phase = Phase.MEASURE
	_phase_start_usec = now


func _finish_measure(_now: int) -> void:
	var ms := snappedf(_median(_samples), 0.01)
	_samples.clear()
	var good := ms <= TARGET_MS
	if good:
		_last_good_n = _n
		_last_good_ms = ms
	_steps.append({"n": _n, "ms": ms, "good": good})
	_last_draw_calls = int(Performance.get_monitor(Performance.RENDER_TOTAL_DRAW_CALLS_IN_FRAME))
	_emit(_scene_id, "step", {"n": _n, "ms": ms, "good": good})
	if _fast and _steps.size() >= FAST_STEPS:
		_finish_scene()
		return
	if Time.get_ticks_usec() - _scene_start_usec >= _limit_us:
		_finish_scene()
		return
	if _searching:
		_search_update(good)
		return
	if good:
		if _n >= _n_max:
			_finish_scene()
			return
		var next_n := mini(_n_max, int(ceilf(float(_n) * GROWTH)))
		if next_n <= _n:
			_finish_scene()
		else:
			_rebuild(next_n)
	elif _last_good_n < 0:
		# Even n0 is too slow: score_n comes from the fractional formula.
		_finish_scene()
	else:
		_searching = true
		_search_lo = _last_good_n
		_search_hi = _n
		_search_done = 0
		_next_search_step()


func _search_update(good: bool) -> void:
	if good:
		_search_lo = _n
	else:
		_search_hi = _n
	_search_done += 1
	if _search_done >= SEARCH_STEPS or _search_hi - _search_lo <= 1:
		_finish_scene()
	else:
		_next_search_step()


func _next_search_step() -> void:
	var mid := int((_search_lo + _search_hi) / 2)
	if mid <= _search_lo or mid >= _search_hi:
		_finish_scene()
		return
	_rebuild(mid)


func _rebuild(next_n: int) -> void:
	_set_workload(next_n)
	_phase = Phase.SETTLE
	_phase_start_usec = Time.get_ticks_usec()


func _set_workload(value: int) -> void:
	_n = value
	if _holder != null and _holder.has_method("set_workload"):
		_holder.call("set_workload", value)


func _finish_scene() -> void:
	var score := _score()
	var fps_at_score := 0.0
	if _last_good_n >= 0 and _last_good_ms > 0.0:
		fps_at_score = 1000.0 / _last_good_ms
	elif not _steps.is_empty():
		fps_at_score = 1000.0 / maxf(float(_steps[0]["ms"]), 0.001)
	_emit(_scene_id, "done", {
		"score_n": score,
		"steps": _steps.duplicate(),
		"draw_calls": _last_draw_calls,
		"fps_at_score": snappedf(fps_at_score, 0.1),
	})
	_phase = Phase.DONE
	if _run_index + 1 < _runs.size():
		if _holder != null:
			_holder.queue_free()
			_holder = null
		call_deferred("_start_scene", _run_index + 1)
	elif not OS.has_feature("web"):
		get_tree().quit()


func _score() -> float:
	if _last_good_n >= 0:
		return float(_last_good_n)
	if not _steps.is_empty():
		return snappedf(float(_n0) * TARGET_MS / maxf(float(_steps[0]["ms"]), 0.001), 0.1)
	return 0.0


func _median(values: Array[float]) -> float:
	if values.is_empty():
		return 0.0
	var sorted := values.duplicate()
	sorted.sort()
	var mid := sorted.size() / 2
	if sorted.size() % 2 == 0:
		return (sorted[mid - 1] + sorted[mid]) * 0.5
	return sorted[mid]


func _emit(scene_id: String, ev: String, extra: Dictionary = {}) -> void:
	var msg: Dictionary = {
		"wgb": 1,
		"ev": ev,
		"scene": scene_id,
		"t": int(float(Time.get_ticks_usec() - _engine_start_usec) / 1000.0),
	}
	msg.merge(extra)
	var text := JSON.stringify(msg)
	if OS.has_feature("web"):
		JavaScriptBridge.eval("window.parent.postMessage(" + text + ", '*')")
	else:
		print("WGB|" + text)
