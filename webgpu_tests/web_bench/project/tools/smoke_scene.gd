extends SceneTree
## Headless smoke test for one bench scene:
##   godot --headless --path <project> --script res://tools/smoke_scene.gd -- <scene_id>
## Instantiates res://scenes/<id>.tscn, drives set_workload() through a few
## sizes (bench_n0() and larger), runs frames, and prints SMOKE OK / SMOKE FAIL.

var _scene: Node
var _sizes: Array[int] = []
var _frame := 0
var _step := 0
var _t0 := 0


func _initialize() -> void:
	var args := OS.get_cmdline_user_args()
	var id := args[0] if args.size() > 0 else ""
	var packed := load("res://scenes/%s.tscn" % id) as PackedScene
	if packed == null:
		_fail("cannot load scene " + id)
		return
	_scene = packed.instantiate()
	root.add_child(_scene)
	for m in ["set_workload", "bench_n0", "bench_n0_fast"]:
		if not _scene.has_method(m):
			_fail("scene lacks " + m + "()")
			return
	var n0: int = _scene.call("bench_n0")
	_sizes = [int(_scene.call("bench_n0_fast")), n0, n0 * 3, n0 * 10, n0]
	_t0 = Time.get_ticks_msec()
	_apply()


func _apply() -> void:
	var t := Time.get_ticks_msec()
	_scene.call("set_workload", _sizes[_step])
	print("SMOKE set_workload(%d) took %d ms" % [_sizes[_step], Time.get_ticks_msec() - t])


func _process(_delta: float) -> bool:
	if _scene == null:
		return true
	_frame += 1
	if _frame % 30 == 0:
		_step += 1
		if _step >= _sizes.size():
			print("SMOKE OK %d ms" % (Time.get_ticks_msec() - _t0))
			return true
		_apply()
	return false


func _fail(msg: String) -> void:
	printerr("SMOKE FAIL " + msg)
	quit(1)
