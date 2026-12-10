class_name BenchUtil
extends RefCounted
## Small procedural helpers shared by the benchmark scenes.

## Soft glowing orb used by the 2D sprites and the 3D particles.
static func orb_texture(size: int = 64) -> ImageTexture:
	var img := Image.create(size, size, false, Image.FORMAT_RGBA8)
	var center := Vector2(size * 0.5 - 0.5, size * 0.5 - 0.5)
	var radius := size * 0.48
	for y in size:
		for x in size:
			var d := Vector2(x, y).distance_to(center) / radius
			var a := clampf(1.0 - d, 0.0, 1.0)
			a = pow(a, 2.2)
			img.set_pixel(x, y, Color(1.0, 1.0, 1.0, a))
	img.generate_mipmaps()
	return ImageTexture.create_from_image(img)


## Night sky, ambient light, glow and fog, used by both 3D scenes.
static func night_environment(glow_strength: float, fog_density: float) -> Environment:
	var sky_material := ProceduralSkyMaterial.new()
	sky_material.sky_top_color = Color(0.020, 0.025, 0.070)
	sky_material.sky_horizon_color = Color(0.100, 0.060, 0.160)
	sky_material.sky_energy_multiplier = 0.8
	sky_material.ground_bottom_color = Color(0.005, 0.005, 0.010)
	sky_material.ground_horizon_color = Color(0.050, 0.040, 0.090)
	sky_material.sun_angle_max = 25.0
	var sky := Sky.new()
	sky.sky_material = sky_material

	var env := Environment.new()
	env.background_mode = Environment.BG_SKY
	env.sky = sky
	env.ambient_light_source = Environment.AMBIENT_SOURCE_COLOR
	env.ambient_light_color = Color(0.14, 0.16, 0.28)
	env.ambient_light_energy = 0.5
	env.tonemap_mode = Environment.TONE_MAPPER_FILMIC
	env.glow_enabled = true
	env.glow_intensity = glow_strength
	env.glow_bloom = 0.2
	env.glow_blend_mode = Environment.GLOW_BLEND_MODE_ADDITIVE
	env.fog_enabled = true
	env.fog_light_color = Color(0.120, 0.110, 0.220)
	env.fog_light_energy = 0.7
	env.fog_density = fog_density
	env.fog_sky_affect = 0.5
	return env
