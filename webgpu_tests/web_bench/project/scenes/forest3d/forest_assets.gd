extends RefCounted
## Procedural meshes, textures, shaders and materials for the forest3d scene.
## Everything is generated here so the scene needs no external assets.

const FOLIAGE_SHADER := """
shader_type spatial;
render_mode cull_disabled, depth_draw_opaque;

uniform sampler2D leaf_tex : source_color, repeat_disable, filter_linear_mipmap;
uniform float alpha_cut : hint_range(0.0, 1.0) = 0.35;
uniform float wind_strength = 0.14;

varying vec3 v_tint;

void vertex() {
	vec3 wp = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;
	float phase = wp.x * 0.31 + wp.z * 0.27;
	float amp = wind_strength * clamp(wp.y * 0.09, 0.0, 1.0);
	VERTEX.x += (sin(TIME * 1.25 + phase) + 0.45 * sin(TIME * 2.6 + phase * 1.9)) * amp;
	VERTEX.z += cos(TIME * 1.05 + phase * 1.3) * amp * 0.7;
	VERTEX.y += sin(TIME * 1.7 + phase * 1.6) * amp * 0.3;
	v_tint = COLOR.rgb;
}

void fragment() {
	vec4 tex = texture(leaf_tex, UV);
	ALPHA = tex.a;
	ALPHA_SCISSOR_THRESHOLD = alpha_cut;
	ALBEDO = tex.rgb * v_tint;
	ROUGHNESS = 0.75;
	SPECULAR = 0.2;
}
"""

const GRASS_SHADER := """
shader_type spatial;
render_mode cull_disabled;

uniform float wind_strength = 0.16;
uniform float wind_speed = 1.7;

varying vec3 v_color;
varying vec3 v_world;

void vertex() {
	vec3 wp = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;
	float bend = clamp(COLOR.a, 0.0, 1.0);
	float phase = wp.x * 0.4 + wp.z * 0.33;
	float gust = sin(TIME * wind_speed + phase) + 0.5 * sin(TIME * wind_speed * 2.17 + phase * 1.7);
	VERTEX.x += gust * wind_strength * bend * bend;
	VERTEX.z += cos(TIME * wind_speed * 0.83 + phase * 1.2) * wind_strength * 0.6 * bend * bend;
	v_color = COLOR.rgb;
	v_world = wp;
}

void fragment() {
	// Slow patches of yellower and deeper green so a uniform tuft mesh still
	// reads as a varied meadow, without per-instance colour data.
	float patch = sin(v_world.x * 0.21 + v_world.z * 0.17)
			* sin(v_world.z * 0.13 - v_world.x * 0.07) * 0.5 + 0.5;
	vec3 tint = mix(vec3(0.82, 0.84, 0.68), vec3(1.12, 1.06, 0.80), patch);
	ALBEDO = v_color * tint;
	ROUGHNESS = 0.9;
	SPECULAR = 0.15;
}
"""

const WATER_SHADER := """
shader_type spatial;
render_mode blend_mix, depth_draw_opaque, cull_disabled;

uniform sampler2D normal_a : repeat_enable, filter_linear_mipmap;
uniform sampler2D normal_b : repeat_enable, filter_linear_mipmap;
uniform sampler2D bed_tex : filter_linear, repeat_disable;
uniform float map_half = 200.0;
uniform vec3 deep_color : source_color = vec3(0.02, 0.10, 0.11);
uniform vec3 shallow_color : source_color = vec3(0.14, 0.30, 0.26);
uniform vec3 foam_color : source_color = vec3(0.86, 0.89, 0.86);
uniform float uv_scale = 0.075;

varying vec3 v_world;

void vertex() {
	v_world = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;
}

void fragment() {
	vec2 uv = v_world.xz * uv_scale;
	vec2 n1 = texture(normal_a, uv * 0.6 + vec2(TIME * 0.009, TIME * 0.004)).xy;
	vec2 n2 = texture(normal_b, uv * 1.8 + vec2(-TIME * 0.006, TIME * 0.008)).xy;
	vec2 nxy = (n1 * 2.0 - 1.0) * 0.55 + (n2 * 2.0 - 1.0) * 0.45;

	vec2 huv = (v_world.xz + vec2(map_half)) / (2.0 * map_half);
	vec4 bed = texture(bed_tex, huv);
	float bed_h = (bed.r + bed.g / 255.0) * 64.0 - 16.0;
	float depth = clamp(-bed_h, 0.0, 40.0);

	vec3 n_world = normalize(vec3(nxy.x * 0.55, 1.4, nxy.y * 0.55));
	NORMAL = normalize((VIEW_MATRIX * vec4(n_world, 0.0)).xyz);

	float fres = pow(1.0 - clamp(dot(NORMAL, VIEW), 0.0, 1.0), 4.0);
	vec3 body = mix(shallow_color, deep_color, smoothstep(0.15, 5.5, depth));
	float foam_n = texture(normal_a, uv * 2.7 + vec2(TIME * 0.02, -TIME * 0.013)).x;
	float shore = 1.0 - smoothstep(0.0, 0.45, depth);
	float foam = smoothstep(0.30, 0.72, foam_n * 0.85 + shore * 0.9) * shore;

	ALBEDO = mix(body, foam_color, foam * 0.8);
	METALLIC = 0.0;
	ROUGHNESS = mix(mix(0.16, 0.03, fres), 0.6, foam);
	SPECULAR = 0.55;
	EMISSION = foam_color * foam * 0.06;
}
"""


# --- Textures ---------------------------------------------------------------

## 16-bit height field of the terrain, used by the water shader for depth tint
## and the shoreline foam band.
static func height_texture(heights: PackedFloat32Array, grid: int) -> ImageTexture:
	var data := PackedByteArray()
	data.resize(grid * grid * 4)
	for i in grid * grid:
		var n := clampf((heights[i] + 16.0) / 64.0, 0.0, 1.0)
		var q := int(n * 65025.0)
		data[i * 4] = q / 255
		data[i * 4 + 1] = q % 255
		data[i * 4 + 2] = 0
		data[i * 4 + 3] = 255
	var img := Image.create_from_data(grid, grid, false, Image.FORMAT_RGBA8, data)
	return ImageTexture.create_from_image(img)


## Leaf cluster card: scattered leaf ellipses inside a round canopy blob.
static func leaf_texture(size: int = 256) -> ImageTexture:
	var img := Image.create(size, size, false, Image.FORMAT_RGBA8)
	img.fill(Color(0.0, 0.0, 0.0, 0.0))
	var rng := RandomNumberGenerator.new()
	rng.seed = 90210
	var center := float(size) * 0.5
	var radius := float(size) * 0.40
	var greens: Array[Color] = [
		Color(0.14, 0.27, 0.07),
		Color(0.20, 0.34, 0.09),
		Color(0.27, 0.41, 0.11),
		Color(0.33, 0.43, 0.13),
		Color(0.40, 0.45, 0.16),
	]
	for k in 340:
		var ang := rng.randf() * TAU
		var rr := pow(rng.randf(), 0.62) * radius
		var cx := center + cos(ang) * rr
		var cy := center + sin(ang) * rr
		var lr := rng.randf_range(4.0, 10.0)
		var aspect := rng.randf_range(0.42, 0.68)
		var rot := rng.randf() * PI
		var cosr := cos(rot)
		var sinr := sin(rot)
		var col: Color = greens[rng.randi() % greens.size()]
		var shade := rng.randf_range(0.72, 1.2)
		var c := Color(minf(col.r * shade, 1.0), minf(col.g * shade, 1.0), minf(col.b * shade, 1.0), 1.0)
		var reach := int(ceilf(lr)) + 1
		for oy in range(-reach, reach + 1):
			for ox in range(-reach, reach + 1):
				var u := (float(ox) * cosr + float(oy) * sinr) / lr
				var v := (-float(ox) * sinr + float(oy) * cosr) / (lr * aspect)
				if u * u + v * v > 1.0:
					continue
				var px := int(cx) + ox
				var py := int(cy) + oy
				if px < 0 or py < 0 or px >= size or py >= size:
					continue
				img.set_pixel(px, py, c)
	img.generate_mipmaps()
	return ImageTexture.create_from_image(img)


static func noise_albedo(seed_value: int, frequency: float, low: float, high: float) -> NoiseTexture2D:
	var noise := FastNoiseLite.new()
	noise.seed = seed_value
	noise.noise_type = FastNoiseLite.TYPE_SIMPLEX_SMOOTH
	noise.frequency = frequency
	noise.fractal_type = FastNoiseLite.FRACTAL_FBM
	noise.fractal_octaves = 4
	noise.fractal_gain = 0.55
	var tex := NoiseTexture2D.new()
	tex.width = 512
	tex.height = 512
	tex.seamless = true
	tex.generate_mipmaps = true
	tex.noise = noise
	var ramp := Gradient.new()
	ramp.set_color(0, Color(low, low, low))
	ramp.set_color(1, Color(high, high, high))
	tex.color_ramp = ramp
	return tex


static func noise_normal(seed_value: int, frequency: float, bump: float) -> NoiseTexture2D:
	var noise := FastNoiseLite.new()
	noise.seed = seed_value
	noise.noise_type = FastNoiseLite.TYPE_SIMPLEX
	noise.frequency = frequency
	noise.fractal_octaves = 3
	var tex := NoiseTexture2D.new()
	tex.width = 512
	tex.height = 512
	tex.seamless = true
	tex.generate_mipmaps = true
	tex.as_normal_map = true
	tex.bump_strength = bump
	tex.noise = noise
	return tex


# --- Materials --------------------------------------------------------------

static func terrain_material(albedo: Texture2D, normal: Texture2D) -> StandardMaterial3D:
	var mat := StandardMaterial3D.new()
	mat.vertex_color_use_as_albedo = true
	mat.vertex_color_is_srgb = true
	mat.albedo_texture = albedo
	mat.uv1_world_triplanar = true
	mat.uv1_scale = Vector3(0.14, 0.14, 0.14)
	mat.normal_enabled = true
	mat.normal_texture = normal
	mat.normal_scale = 1.1
	mat.roughness = 0.94
	mat.metallic = 0.0
	mat.cull_mode = BaseMaterial3D.CULL_DISABLED
	mat.texture_filter = BaseMaterial3D.TEXTURE_FILTER_LINEAR_WITH_MIPMAPS_ANISOTROPIC
	return mat


static func bark_material() -> StandardMaterial3D:
	var mat := StandardMaterial3D.new()
	mat.albedo_color = Color(0.40, 0.32, 0.24)
	mat.albedo_texture = noise_albedo(31, 0.02, 0.35, 1.0)
	mat.uv1_scale = Vector3(3.0, 1.2, 3.0)
	mat.roughness = 0.95
	mat.metallic_specular = 0.25
	return mat


static func rock_material() -> StandardMaterial3D:
	var mat := StandardMaterial3D.new()
	mat.albedo_color = Color(0.47, 0.45, 0.42)
	mat.albedo_texture = noise_albedo(41, 0.05, 0.40, 1.0)
	mat.uv1_world_triplanar = true
	mat.uv1_scale = Vector3(0.7, 0.7, 0.7)
	mat.normal_enabled = true
	mat.normal_texture = noise_normal(42, 0.08, 4.0)
	mat.normal_scale = 0.9
	mat.roughness = 0.82
	mat.cull_mode = BaseMaterial3D.CULL_DISABLED
	return mat


static func grass_material() -> ShaderMaterial:
	var mat := ShaderMaterial.new()
	mat.shader = Shader.new()
	mat.shader.code = GRASS_SHADER
	return mat


static func foliage_material(leaf: Texture2D) -> ShaderMaterial:
	var mat := ShaderMaterial.new()
	mat.shader = Shader.new()
	mat.shader.code = FOLIAGE_SHADER
	mat.set_shader_parameter("leaf_tex", leaf)
	return mat


static func water_material(normal_a: Texture2D, normal_b: Texture2D, bed: Texture2D, map_half: float) -> ShaderMaterial:
	var mat := ShaderMaterial.new()
	mat.shader = Shader.new()
	mat.shader.code = WATER_SHADER
	mat.set_shader_parameter("normal_a", normal_a)
	mat.set_shader_parameter("normal_b", normal_b)
	mat.set_shader_parameter("bed_tex", bed)
	mat.set_shader_parameter("map_half", map_half)
	return mat


# --- Meshes -----------------------------------------------------------------

## A tuft of bent grass blades. Vertex alpha stores the height fraction, used by
## the wind shader; vertex RGB is the base-to-tip colour gradient.
static func grass_tuft_mesh(rng: RandomNumberGenerator) -> ArrayMesh:
	const BLADES := 7
	const SEGMENTS := 3
	var base_col := Color(0.030, 0.055, 0.015)
	var tip_col := Color(0.19, 0.29, 0.06)
	var verts := PackedVector3Array()
	var normals := PackedVector3Array()
	var colors := PackedColorArray()
	var indices := PackedInt32Array()
	for b in BLADES:
		var ang := TAU * float(b) / float(BLADES) + rng.randf_range(-0.45, 0.45)
		var side := Vector3(-sin(ang), 0.0, cos(ang))
		var face_dir := Vector3(cos(ang), 0.0, sin(ang))
		var base := face_dir * rng.randf_range(0.02, 0.24)
		var height := rng.randf_range(0.55, 1.0)
		var width := rng.randf_range(0.028, 0.05)
		var bend := rng.randf_range(0.10, 0.35)
		var normal := side.cross(Vector3.UP).normalized()
		var first := verts.size()
		for s in SEGMENTS + 1:
			var t := float(s) / float(SEGMENTS)
			var center := base + face_dir * (bend * t * t) + Vector3(0.0, height * t, 0.0)
			var w := width * (1.0 - t * 0.92)
			var col := base_col.lerp(tip_col, t)
			col.a = t
			verts.append(center - side * w)
			verts.append(center + side * w)
			normals.append(normal)
			normals.append(normal)
			colors.append(col)
			colors.append(col)
		for s in SEGMENTS:
			var a := first + s * 2
			indices.append_array([a, a + 1, a + 2, a + 1, a + 3, a + 2])
	return _finish_mesh(verts, normals, colors, indices)


## Low-poly boulder: an icosahedron subdivided once, radially displaced with
## deterministic noise and flat shaded.
static func rock_mesh(rng: RandomNumberGenerator) -> ArrayMesh:
	var phi := (1.0 + sqrt(5.0)) * 0.5
	var base: Array[Vector3] = [
		Vector3(-1, phi, 0), Vector3(1, phi, 0), Vector3(-1, -phi, 0), Vector3(1, -phi, 0),
		Vector3(0, -1, phi), Vector3(0, 1, phi), Vector3(0, -1, -phi), Vector3(0, 1, -phi),
		Vector3(phi, 0, -1), Vector3(phi, 0, 1), Vector3(-phi, 0, -1), Vector3(-phi, 0, 1),
	]
	var faces: Array[Vector3i] = [
		Vector3i(0, 11, 5), Vector3i(0, 5, 1), Vector3i(0, 1, 7), Vector3i(0, 7, 10), Vector3i(0, 10, 11),
		Vector3i(1, 5, 9), Vector3i(5, 11, 4), Vector3i(11, 10, 2), Vector3i(10, 7, 6), Vector3i(7, 1, 8),
		Vector3i(3, 9, 4), Vector3i(3, 4, 2), Vector3i(3, 2, 6), Vector3i(3, 6, 8), Vector3i(3, 8, 9),
		Vector3i(4, 9, 5), Vector3i(2, 4, 11), Vector3i(6, 2, 10), Vector3i(8, 6, 7), Vector3i(9, 8, 1),
	]
	var bumps: Dictionary = {}
	for i in base.size():
		base[i] = base[i].normalized()
	var verts := PackedVector3Array()
	var normals := PackedVector3Array()
	var colors := PackedColorArray()
	var indices := PackedInt32Array()
	for f in faces:
		var a := base[f.x]
		var b := base[f.y]
		var c := base[f.z]
		var ab := (a + b).normalized()
		var bc := (b + c).normalized()
		var ca := (c + a).normalized()
		var tris: Array[Array] = [[a, ab, ca], [ab, b, bc], [ca, bc, c], [ab, bc, ca]]
		for tri in tris:
			var p0 := _rock_point(tri[0], bumps)
			var p1 := _rock_point(tri[1], bumps)
			var p2 := _rock_point(tri[2], bumps)
			var n := (p1 - p0).cross(p2 - p0).normalized()
			if n.dot((p0 + p1 + p2) / 3.0) < 0.0:
				n = -n
			var shade := 0.9 + 0.2 * rng.randf()
			var col := Color(0.45 * shade, 0.43 * shade, 0.40 * shade)
			var first := verts.size()
			verts.append_array([p0, p1, p2])
			normals.append_array([n, n, n])
			colors.append_array([col, col, col])
			indices.append_array([first, first + 1, first + 2])
	return _finish_mesh(verts, normals, colors, indices)


static func _rock_point(p: Vector3, bumps: Dictionary) -> Vector3:
	var key := Vector3i(roundi(p.x * 64.0), roundi(p.y * 64.0), roundi(p.z * 64.0))
	var s: float = bumps.get(key, -1.0)
	if s < 0.0:
		s = 1.0 + 0.28 * sin(float(key.x) * 12.9898 + float(key.y) * 78.233 + float(key.z) * 37.719)
		bumps[key] = s
	return p * s


static func trunk_mesh() -> CylinderMesh:
	var mesh := CylinderMesh.new()
	mesh.height = 1.0
	mesh.top_radius = 0.026
	mesh.bottom_radius = 0.07
	mesh.radial_segments = 7
	mesh.rings = 2
	mesh.cap_top = false
	mesh.cap_bottom = true
	return mesh


## A whole leaf canopy baked into one mesh: cards arranged around an ellipsoid
## in unit-tree space (origin at the ground, the tree is one unit tall), so one
## MultiMesh instance draws a complete tree crown.
static func canopy_mesh(rng: RandomNumberGenerator, cards: int) -> ArrayMesh:
	const CARD := Vector2(0.32, 0.28)
	var corners: Array[Vector3] = [
		Vector3(-CARD.x * 0.5, -CARD.y * 0.5, 0.0),
		Vector3(CARD.x * 0.5, -CARD.y * 0.5, 0.0),
		Vector3(CARD.x * 0.5, CARD.y * 0.5, 0.0),
		Vector3(-CARD.x * 0.5, CARD.y * 0.5, 0.0),
	]
	var card_uvs: Array[Vector2] = [Vector2(0, 1), Vector2(1, 1), Vector2(1, 0), Vector2(0, 0)]
	var verts := PackedVector3Array()
	var normals := PackedVector3Array()
	var uvs := PackedVector2Array()
	var indices := PackedInt32Array()
	for k in cards:
		var theta := float(k) * 2.399963229728653 + rng.randf_range(-0.25, 0.25)
		var v := -1.0 + 2.0 * (float(k) + 0.5) / float(cards)
		var ring := sqrt(maxf(0.0, 1.0 - v * v))
		var dir := Vector3(cos(theta) * ring, v, sin(theta) * ring)
		var pos := Vector3(0.0, 0.86, 0.0) + Vector3(dir.x * 0.30, dir.y * 0.27, dir.z * 0.30)
		var yaw := atan2(dir.x, dir.z) + rng.randf_range(-0.6, 0.6)
		var pitch := -v * 0.5 + rng.randf_range(-0.4, 0.4)
		var s := rng.randf_range(0.9, 1.25)
		var xf := Transform3D((Basis(Vector3.UP, yaw) * Basis(Vector3.RIGHT, pitch)).scaled(Vector3(s, s, s)), pos)
		var normal := (xf.basis * Vector3.BACK).normalized()
		var first := verts.size()
		for j in 4:
			verts.append(xf * corners[j])
			normals.append(normal)
			uvs.append(card_uvs[j])
		indices.append_array([first, first + 1, first + 2, first, first + 2, first + 3])
	var arrays := []
	arrays.resize(Mesh.ARRAY_MAX)
	arrays[Mesh.ARRAY_VERTEX] = verts
	arrays[Mesh.ARRAY_NORMAL] = normals
	arrays[Mesh.ARRAY_TEX_UV] = uvs
	arrays[Mesh.ARRAY_INDEX] = indices
	var mesh := ArrayMesh.new()
	mesh.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, arrays)
	return mesh


static func _finish_mesh(verts: PackedVector3Array, normals: PackedVector3Array,
		colors: PackedColorArray, indices: PackedInt32Array) -> ArrayMesh:
	var arrays := []
	arrays.resize(Mesh.ARRAY_MAX)
	arrays[Mesh.ARRAY_VERTEX] = verts
	arrays[Mesh.ARRAY_NORMAL] = normals
	arrays[Mesh.ARRAY_COLOR] = colors
	arrays[Mesh.ARRAY_INDEX] = indices
	var mesh := ArrayMesh.new()
	mesh.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, arrays)
	return mesh
