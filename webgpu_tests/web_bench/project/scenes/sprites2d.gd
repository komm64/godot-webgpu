extends Node2D
## Scene 1: additive glowing sprites drifting along a flow field over a
## procedural gradient background. Workload = number of Sprite2D nodes.

const SCENE_ID := "sprites2d"
const ORB_SIZE := 64
const MARGIN := 64.0
const BG_SHADER := """
shader_type canvas_item;

void fragment() {
	vec2 uv = UV;
	vec3 top = vec3(0.030, 0.018, 0.085);
	vec3 bottom = vec3(0.085, 0.020, 0.160);
	vec3 col = mix(top, bottom, smoothstep(0.0, 1.0, uv.y));
	float halo = 1.0 - smoothstep(0.0, 0.85, distance(uv, vec2(0.5, 0.42)));
	col += vec3(0.075, 0.045, 0.140) * halo;
	float vignette = 1.0 - smoothstep(0.25, 1.15, distance(uv, vec2(0.5, 0.5)));
	col *= 0.55 + 0.45 * vignette;
	COLOR = vec4(col, 1.0);
}
"""

var _sprites: Array[Sprite2D] = []
var _seeds: Array[float] = []
var _speeds: Array[float] = []
var _orb: Texture2D
var _glow_material: CanvasItemMaterial
var _background: ColorRect
var _size := Vector2(1280.0, 720.0)
var _time := 0.0
var _rng := RandomNumberGenerator.new()


func _ready() -> void:
	_rng.seed = 9001
	_orb = BenchUtil.orb_texture(ORB_SIZE)
	_glow_material = CanvasItemMaterial.new()
	_glow_material.blend_mode = CanvasItemMaterial.BLEND_MODE_ADD
	_size = get_viewport_rect().size
	_background = ColorRect.new()
	_background.size = _size
	_background.mouse_filter = Control.MOUSE_FILTER_IGNORE
	var shader := Shader.new()
	shader.code = BG_SHADER
	var material := ShaderMaterial.new()
	material.shader = shader
	_background.material = material
	add_child(_background)
	get_viewport().size_changed.connect(_on_viewport_resized)


func set_workload(n: int) -> void:
	while _sprites.size() < n:
		_add_sprite()
	if _sprites.size() > n:
		for i in range(n, _sprites.size()):
			_sprites[i].queue_free()
		_sprites.resize(n)
		_seeds.resize(n)
		_speeds.resize(n)


func bench_n0() -> int:
	return 240


func bench_n0_fast() -> int:
	return 120


func _add_sprite() -> void:
	var sprite := Sprite2D.new()
	sprite.texture = _orb
	sprite.material = _glow_material
	sprite.modulate = Color.from_hsv(
		_rng.randf(), _rng.randf_range(0.5, 0.95), 1.0, _rng.randf_range(0.6, 1.0)
	)
	var scl := _rng.randf_range(0.16, 0.55)
	if _rng.randf() < 0.08:
		scl *= 3.2
	sprite.scale = Vector2(scl, scl)
	sprite.position = Vector2(_rng.randf() * _size.x, _rng.randf() * _size.y)
	add_child(sprite)
	_sprites.append(sprite)
	_seeds.append(_rng.randf_range(0.0, 100.0))
	_speeds.append(_rng.randf_range(35.0, 150.0))


func _process(delta: float) -> void:
	_time += delta
	var extent := _size + Vector2(MARGIN, MARGIN) * 2.0
	for i in _sprites.size():
		var sprite := _sprites[i]
		var pos := sprite.position
		var phase := _seeds[i]
		var angle := sin(pos.x * 0.0018 + _time * 0.31 + phase) \
			+ cos(pos.y * 0.0015 - _time * 0.24 + phase * 0.7)
		pos += Vector2(cos(angle), sin(angle)) * _speeds[i] * delta
		if pos.x < -MARGIN:
			pos.x += extent.x
		elif pos.x > _size.x + MARGIN:
			pos.x -= extent.x
		if pos.y < -MARGIN:
			pos.y += extent.y
		elif pos.y > _size.y + MARGIN:
			pos.y -= extent.y
		sprite.position = pos


func _on_viewport_resized() -> void:
	_size = get_viewport_rect().size
	if _background != null:
		_background.size = _size
