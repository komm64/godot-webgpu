extends RefCounted
## Particle simulation checks: sub-emitters, colliders and attractors,
## ParticleProcessMaterial, 2D particles with sprite sheet and local_coords,
## and CPUParticles2D / CPUParticles3D.

const SHADER_COLOR_LINEAR := """
shader_type spatial;
render_mode unshaded, cull_disabled;
void fragment() {
	ALBEDO = COLOR.rgb;
}
"""


static func _setup_gpu_particles(
	gp: GPUParticles3D,
	amount: int,
	lifetime: float,
	proc_mat: Material,
	draw_mesh: Mesh,
	aabb_half: float = 10.0
) -> void:
	gp.amount = amount
	gp.lifetime = lifetime
	gp.explosiveness = 1.0
	gp.fixed_fps = 32
	gp.fract_delta = false
	gp.interpolate = false
	gp.speed_scale = 0.0
	gp.local_coords = true
	gp.visibility_aabb = AABB(
		Vector3(-aabb_half, -aabb_half, -aabb_half),
		Vector3(aabb_half * 2.0, aabb_half * 2.0, aabb_half * 2.0)
	)
	gp.process_material = proc_mat
	if draw_mesh != null:
		gp.draw_pass_1 = draw_mesh


static func check_sub_emitters(ctx) -> bool:
	# Top row (y = +0.5): parent calls emit_subparticle() from process(), then deactivates itself;
	# child sub-emitter renders at parent's positions (-1.0, 0.5) and (+1.0, 0.5).
	# Bottom row (y = -0.5): GDScript emit_particle() places two particles at (-1.0, -0.5) and (+1.0, -0.5).
	var vp_sz := Vector2i(64, 40)
	var ortho := 2.5  # Y in [-1.25, 1.25], X in [-2.0, 2.0].
	var sc: Dictionary = ctx.make_3d_scene(vp_sz, ortho, true, Color.BLACK)
	var vp: SubViewport = sc["vp"]

	var quad: QuadMesh = ctx.make_quad_mesh(0.6, 0.6)
	quad.material = ctx.make_shader_mat(SHADER_COLOR_LINEAR)

	var sub_col := Color(0.2, 0.9, 0.35, 1.0)
	var child_proc: ShaderMaterial = ctx.make_shader_mat("""
shader_type particles;
void start() {
}
void process() {
}
""")
	var gp_child := GPUParticles3D.new()
	gp_child.name = "SubChild"
	_setup_gpu_particles(gp_child, 8, 2.0, child_proc, quad)
	gp_child.emitting = false
	gp_child.local_coords = false
	vp.add_child(gp_child)

	var parent_proc: ShaderMaterial = ctx.make_shader_mat("""
shader_type particles;
void start() {
	TRANSFORM = mat4(1.0);
	float px = (INDEX == 0u) ? -1.0 : 1.0;
	TRANSFORM[3].xyz = vec3(px, 0.5, 0.0);
	CUSTOM = vec4(0.0);
	COLOR = vec4(1.0, 0.0, 0.0, 1.0);
}
void process() {
	if (CUSTOM.x < 0.5) {
		emit_subparticle(
			TRANSFORM,
			vec3(0.0),
			vec4(0.2, 0.9, 0.35, 1.0),
			vec4(0.0),
			FLAG_EMIT_POSITION | FLAG_EMIT_COLOR
		);
		CUSTOM.x = 1.0;
	} else {
		ACTIVE = false;
	}
}
""")
	var gp_parent := GPUParticles3D.new()
	gp_parent.name = "SubParent"
	_setup_gpu_particles(gp_parent, 2, 2.0, parent_proc, quad)
	gp_parent.local_coords = false
	gp_parent.emitting = false
	vp.add_child(gp_parent)
	gp_parent.sub_emitter = gp_parent.get_path_to(gp_child)

	# GDScript emit_particle() node on bottom row.
	var gp_script := GPUParticles3D.new()
	_setup_gpu_particles(gp_script, 4, 2.0, child_proc, quad)
	gp_script.emitting = false
	vp.add_child(gp_script)

	# Let initial particle buffers allocate and clear before emitting.
	await ctx.wait_frames(2)

	var script_col_l := Color(0.95, 0.3, 0.15, 1.0)
	var script_col_r := Color(0.2, 0.45, 0.95, 1.0)
	gp_script.emit_particle(
		Transform3D(Basis.IDENTITY, Vector3(-1.0, -0.5, 0.0)),
		Vector3.ZERO,
		script_col_l,
		Color.BLACK,
		GPUParticles3D.EMIT_FLAG_POSITION | GPUParticles3D.EMIT_FLAG_COLOR
	)
	gp_script.emit_particle(
		Transform3D(Basis.IDENTITY, Vector3(1.0, -0.5, 0.0)),
		Vector3.ZERO,
		script_col_r,
		Color.BLACK,
		GPUParticles3D.EMIT_FLAG_POSITION | GPUParticles3D.EMIT_FLAG_COLOR
	)

	# Step 1: parent runs 1 step so emit_subparticle() populates child's emission buffer without a
	# subsequent parent step clearing it; script emitter consumes its 2 manual particles.
	gp_parent.request_particles_process(0.03125)
	gp_script.request_particles_process(0.0, 0.03125)
	await ctx.wait_frames(1)

	# Step 2: child consumes the sub-particles emitted by parent.
	gp_child.request_particles_process(0.0, 0.03125)
	await ctx.wait_frames(1)

	# Step 3: parent runs a second step and sets ACTIVE = false so only child particles remain.
	gp_parent.request_particles_process(0.0, 0.03125)

	var img: Image = await ctx.read_viewport(vp)
	ctx.expect_all_pixels_valid("sub_emitters_valid", img)

	var sub_l: Vector2i = ctx.world_to_pixel(Vector2(-1.0, 0.5), vp_sz, ortho)
	var sub_r: Vector2i = ctx.world_to_pixel(Vector2(1.0, 0.5), vp_sz, ortho)
	var sub_mid: Vector2i = ctx.world_to_pixel(Vector2(0.0, 0.5), vp_sz, ortho)
	ctx.expect_pixel_rgb("sub_emitter_left", img, sub_l.x, sub_l.y, sub_col, ctx.TOL_HDR)
	ctx.expect_pixel_rgb("sub_emitter_right", img, sub_r.x, sub_r.y, sub_col, ctx.TOL_HDR)
	ctx.expect_pixel_rgb("sub_emitter_mid_empty", img, sub_mid.x, sub_mid.y, Color.BLACK, ctx.TOL_HDR)

	var scr_l: Vector2i = ctx.world_to_pixel(Vector2(-1.0, -0.5), vp_sz, ortho)
	var scr_r: Vector2i = ctx.world_to_pixel(Vector2(1.0, -0.5), vp_sz, ortho)
	var scr_mid: Vector2i = ctx.world_to_pixel(Vector2(0.0, -0.5), vp_sz, ortho)
	ctx.expect_pixel_rgb("emit_particle_left", img, scr_l.x, scr_l.y, script_col_l, ctx.TOL_HDR)
	ctx.expect_pixel_rgb("emit_particle_right", img, scr_r.x, scr_r.y, script_col_r, ctx.TOL_HDR)
	ctx.expect_pixel_rgb("emit_particle_mid_empty", img, scr_mid.x, scr_mid.y, Color.BLACK, ctx.TOL_HDR)
	return true


static func check_collision_and_attractors(ctx) -> bool:
	# 1. Colliders: 4 columns across X = [-3, -1, +1, +3] in one viewport (128x64, ortho=4.0, X in [-4, 4], Y in [-2, 2]).
	#    Col 0 (x=-3): unblocked control (falls past y=0 down to y≈-0.94).
	#    Col 1 (x=-1): GPUParticlesCollisionBox3D with top at y=0.0.
	#    Col 2 (x=+1): GPUParticlesCollisionSphere3D with top at y=0.0.
	#    Col 3 (x=+3): GPUParticlesCollisionHeightField3D with floor mesh on layer 2 (top at y=0.0).
	#    Camera cull_mask = 1 so the HeightField floor mesh on layer 2 is invisible to the camera.
	var vp_sz := Vector2i(128, 64)
	var ortho := 4.0  # 16 px/unit.
	var sc: Dictionary = ctx.make_3d_scene(vp_sz, ortho, false, Color.BLACK)
	var vp: SubViewport = sc["vp"]
	var cam: Camera3D = sc["cam"]
	cam.cull_mask = 1

	var p_col := Color(0.2, 0.9, 0.4, 1.0)
	var fall_proc: ShaderMaterial = ctx.make_shader_mat("""
shader_type particles;
void start() {
	TRANSFORM = mat4(1.0);
	TRANSFORM[3].xyz = vec3(-3.0 + float(INDEX) * 2.0, 1.0, 0.0);
	VELOCITY = vec3(0.0, -2.0, 0.0);
	COLOR = vec4(1.0);
}
void process() {
	if (COLLIDED) {
		TRANSFORM[3].xyz += COLLISION_NORMAL * COLLISION_DEPTH;
		VELOCITY = vec3(0.0);
	}
}
""")
	var p_quad: QuadMesh = ctx.make_quad_mesh(0.4, 0.4)
	p_quad.material = ctx.make_unshaded_mat(p_col)

	var gp := GPUParticles3D.new()
	_setup_gpu_particles(gp, 4, 3.0, fall_proc, p_quad)
	gp.local_coords = false
	gp.collision_base_size = 0.1
	gp.layers = 1
	gp.emitting = true
	vp.add_child(gp)

	# Box collider at x = -1, top at y = 0.0.
	var c_box := GPUParticlesCollisionBox3D.new()
	c_box.size = Vector3(1.2, 0.5, 1.2)
	c_box.position = Vector3(-1.0, -0.25, 0.0)
	vp.add_child(c_box)

	# Sphere collider at x = +1, radius 0.5 centered at y = -0.5 -> top at y = 0.0.
	var c_sph := GPUParticlesCollisionSphere3D.new()
	c_sph.radius = 0.5
	c_sph.position = Vector3(1.0, -0.5, 0.0)
	vp.add_child(c_sph)

	# HeightField collider at x = +3, capturing a flat box mesh on layer 2 with top at y = 0.0.
	var hf_floor := MeshInstance3D.new()
	var hf_box := BoxMesh.new()
	hf_box.size = Vector3(1.4, 0.5, 1.4)
	hf_floor.mesh = hf_box
	hf_floor.position = Vector3(3.0, -0.25, 0.0)
	hf_floor.layers = 2
	vp.add_child(hf_floor)

	var c_hf := GPUParticlesCollisionHeightField3D.new()
	c_hf.size = Vector3(1.5, 2.0, 1.5)
	c_hf.position = Vector3(3.0, 0.0, 0.0)
	c_hf.heightfield_mask = 2
	c_hf.update_mode = GPUParticlesCollisionHeightField3D.UPDATE_MODE_ALWAYS
	vp.add_child(c_hf)

	# Wait a few frames so the HeightField depth map is baked before simulating the fall.
	await ctx.wait_frames(3)
	gp.request_particles_process(1.0)
	var img_col: Image = await ctx.read_viewport(vp)

	# Col 0 (control): x in [0, 32), must have fallen into the bottom half (y > 36, below world y=-0.25).
	var b_ctrl: Dictionary = ctx.find_non_black_bounds(img_col, Rect2i(0, 36, 32, 28))
	ctx.expect_true("control_fell_below", b_ctrl["count"] >= 16, str(b_ctrl["count"]), ">= 16 px")

	# Cols 1, 2, 3 (Box, Sphere, HeightField): particle must be stopped above y=0 (px y in [16..35]),
	# and NOTHING may be below (px y in [38..64), i.e., world y < -0.375).
	var col_names: Array[String] = ["box_collider", "sphere_collider", "heightfield_collider"]
	for c_idx in range(3):
		var x0 := (c_idx + 1) * 32
		var above: Dictionary = ctx.find_non_black_bounds(img_col, Rect2i(x0, 16, 32, 22))
		ctx.expect_true(
			"%s_stopped_on_top" % col_names[c_idx],
			above["count"] >= 16,
			str(above["count"]),
			">= 16 px"
		)
		ctx.expect_rect_black("%s_none_below" % col_names[c_idx], img_col, Rect2i(x0, 38, 32, 26))

	# 2. Attractor: GPUParticlesAttractorSphere3D pulls a stationary particle to its side (+X).
	var vp_a_sz := Vector2i(64, 32)
	var sc_a: Dictionary = ctx.make_3d_scene(vp_a_sz, 2.0, false, Color.BLACK)
	var vp_a: SubViewport = sc_a["vp"]

	var attr_col := Color(0.95, 0.75, 0.15, 1.0)
	var attr_proc: ShaderMaterial = ctx.make_shader_mat("""
shader_type particles;
void start() {
	TRANSFORM = mat4(1.0);
	TRANSFORM[3].xyz = vec3(-0.6, 0.0, 0.0);
	VELOCITY = vec3(0.0);
	COLOR = vec4(1.0);
}
void process() {
	VELOCITY += ATTRACTOR_FORCE * DELTA;
}
""")
	var q_attr: QuadMesh = ctx.make_quad_mesh(0.4, 0.4)
	q_attr.material = ctx.make_unshaded_mat(attr_col)

	var gp_a := GPUParticles3D.new()
	_setup_gpu_particles(gp_a, 1, 2.0, attr_proc, q_attr)
	gp_a.local_coords = false
	gp_a.emitting = true
	vp_a.add_child(gp_a)

	var attr := GPUParticlesAttractorSphere3D.new()
	attr.position = Vector3(0.8, 0.0, 0.0)
	attr.radius = 2.5
	attr.strength = 12.0
	attr.attenuation = 1.0
	vp_a.add_child(attr)

	await ctx.wait_frames(2)
	gp_a.request_particles_process(0.5)
	var img_a: Image = await ctx.read_viewport(vp_a)

	# Starting spot x=-0.6 (px 22) must be empty; particle must have moved into the right half (x >= 32).
	var p_a_start: Vector2i = ctx.world_to_pixel(Vector2(-0.6, 0.0), vp_a_sz, 2.0)
	ctx.expect_pixel_rgb("attractor_left_start_empty", img_a, p_a_start.x, p_a_start.y, Color.BLACK)
	var b_right: Dictionary = ctx.find_non_black_bounds(img_a, Rect2i(32, 0, 32, 32))
	ctx.expect_true("attractor_pulled_right", b_right["count"] >= 16, str(b_right["count"]), ">= 16 px")
	return true


static func check_process_material(ctx) -> bool:
	# ParticleProcessMaterial: gravity=0, direction=(1,0,0), spread=0, fixed velocity=4.0,
	# linear color_ramp Red->Blue, linear scale_curve 0.5->2.5 over lifetime=1.0.
	var vp_sz := Vector2i(128, 64)
	var ortho := 4.0  # X in [-4, 4], Y in [-2, 2], 16 px/unit.
	var sc: Dictionary = ctx.make_3d_scene(vp_sz, ortho, true, Color.BLACK)
	var vp: SubViewport = sc["vp"]

	var pm := ParticleProcessMaterial.new()
	pm.gravity = Vector3.ZERO
	pm.direction = Vector3(1.0, 0.0, 0.0)
	pm.spread = 0.0
	pm.initial_velocity_min = 4.0
	pm.initial_velocity_max = 4.0

	var grad := Gradient.new()
	grad.set_offset(0, 0.0)
	grad.set_color(0, Color(0.95, 0.2, 0.1, 1.0))
	grad.set_offset(1, 1.0)
	grad.set_color(1, Color(0.1, 0.2, 0.95, 1.0))
	var grad_tex := GradientTexture1D.new()
	grad_tex.gradient = grad
	pm.color_ramp = grad_tex

	var curve := Curve.new()
	curve.min_value = 0.0
	curve.max_value = 3.0
	curve.add_point(Vector2(0.0, 0.5))
	curve.add_point(Vector2(1.0, 2.5))
	var curve_tex := CurveTexture.new()
	curve_tex.curve = curve
	pm.scale_curve = curve_tex

	var quad: QuadMesh = ctx.make_quad_mesh(1.0, 1.0)
	quad.material = ctx.make_shader_mat(SHADER_COLOR_LINEAR)

	var gp := GPUParticles3D.new()
	_setup_gpu_particles(gp, 1, 1.0, pm, quad)
	gp.position = Vector3(-2.0, 0.0, 0.0)
	gp.emitting = true
	vp.add_child(gp)

	# Phase 1: t = 0.5 s -> moved ~+2.0 units from -2.0 to ~0.0 (px x ≈ 64), scale ≈ 1.5 (24 px wide),
	# color_ramp midpoint ≈ (0.5, 0.0, 0.5).
	gp.request_particles_process(0.5)
	var img1: Image = await ctx.read_viewport(vp)
	ctx.expect_all_pixels_valid("pm_t05_valid", img1)

	var b1: Dictionary = ctx.find_non_black_bounds(img1, Rect2i(0, 0, vp_sz.x, vp_sz.y))
	var exp_x1: float = float(ctx.world_to_pixel(Vector2(0.0, 0.0), vp_sz, ortho).x)
	var exp_y: float = float(ctx.world_to_pixel(Vector2(0.0, 0.0), vp_sz, ortho).y)
	ctx.expect_true("pm_t05_visible", b1["count"] > 0, str(b1["count"]), "> 0")
	ctx.expect_true(
		"pm_t05_pos_x",
		absf(b1["cx"] - exp_x1) <= 4.0,
		"%.1f" % b1["cx"],
		"%.1f +- 4.0" % exp_x1
	)
	ctx.expect_true(
		"pm_t05_pos_y",
		absf(b1["cy"] - exp_y) <= 2.0,
		"%.1f" % b1["cy"],
		"%.1f +- 2.0" % exp_y
	)
	var w1: int = b1["max_x"] - b1["min_x"] + 1
	ctx.expect_true("pm_t05_scale_width", w1 >= 20 and w1 <= 28, str(w1), "in [20, 28]")
	var c1: Color = img1.get_pixel(int(round(b1["cx"])), int(round(b1["cy"])))
	ctx.expect_color_rgb("pm_t05_color_ramp", c1, Color(0.525, 0.2, 0.525), 0.08)

	# Phase 2: advance +0.25 s to t = 0.75 s -> moves ~+1.0 unit (+16 px) to x ≈ 80,
	# scale grows to ~2.0 (~32 px wide), color shifts blue (b > r).
	gp.request_particles_process(0.25)
	var img2: Image = await ctx.read_viewport(vp)
	ctx.expect_all_pixels_valid("pm_t075_valid", img2)

	var b2: Dictionary = ctx.find_non_black_bounds(img2, Rect2i(0, 0, vp_sz.x, vp_sz.y))
	var exp_x2: float = float(ctx.world_to_pixel(Vector2(1.0, 0.0), vp_sz, ortho).x)
	ctx.expect_true(
		"pm_t075_pos_x",
		absf(b2["cx"] - exp_x2) <= 4.0,
		"%.1f" % b2["cx"],
		"%.1f +- 4.0" % exp_x2
	)
	var w2: int = b2["max_x"] - b2["min_x"] + 1
	ctx.expect_true("pm_t075_scale_grew", w2 >= w1 + 5 and w2 <= 36, "w2=%d w1=%d" % [w2, w1], "in [%d, 36]" % (w1 + 5))
	var c2: Color = img2.get_pixel(int(round(b2["cx"])), int(round(b2["cy"])))
	ctx.expect_color_rgb("pm_t075_color_ramp", c2, Color(0.3125, 0.2, 0.7375), 0.08)
	# Origin at x=-2.0 (px 32) must be empty.
	ctx.expect_pixel_rgb("pm_origin_empty", img2, 32, 32, Color.BLACK, ctx.TOL_HDR)
	return true


static func check_particles_2d(ctx) -> bool:
	# 1. Texture sheet (2x2 CanvasItemMaterial particles_animation) + VELOCITY in 2D.
	# 2. local_coords ON vs OFF when the GPUParticles2D node moves after emission.
	var vp_sz := Vector2i(96, 72)
	var vp: SubViewport = ctx.make_viewport(vp_sz)
	var bg := ColorRect.new()
	bg.size = Vector2(vp_sz)
	bg.color = Color.BLACK
	vp.add_child(bg)

	# 2x2 sprite sheet (16x16 total, each frame 8x8).
	var frame_cols: Array[Color] = [
		Color(0.9, 0.15, 0.15, 1.0),
		Color(0.15, 0.85, 0.2, 1.0),
		Color(0.2, 0.3, 0.95, 1.0),
		Color(0.95, 0.85, 0.1, 1.0),
	]
	var sheet_img := Image.create(16, 16, false, Image.FORMAT_RGBA8)
	sheet_img.fill_rect(Rect2i(0, 0, 8, 8), frame_cols[0])
	sheet_img.fill_rect(Rect2i(8, 0, 8, 8), frame_cols[1])
	sheet_img.fill_rect(Rect2i(0, 8, 8, 8), frame_cols[2])
	sheet_img.fill_rect(Rect2i(8, 8, 8, 8), frame_cols[3])
	var sheet_tex := ImageTexture.create_from_image(sheet_img)

	var anim_mat := CanvasItemMaterial.new()
	anim_mat.particles_animation = true
	anim_mat.particles_anim_h_frames = 2
	anim_mat.particles_anim_v_frames = 2
	anim_mat.particles_anim_loop = false

	var sheet_proc: ShaderMaterial = ctx.make_shader_mat("""
shader_type particles;
void start() {
	TRANSFORM = mat4(1.0);
	TRANSFORM[3].xy = vec2(12.0 + float(INDEX) * 24.0, 6.0);
	VELOCITY = vec3(0.0, 32.0, 0.0);
	COLOR = vec4(1.0);
	CUSTOM = vec4(0.0, 0.0, (float(INDEX) + 0.1) / 4.0, 1.0);
}
void process() {
}
""")
	var gp_sheet := GPUParticles2D.new()
	gp_sheet.amount = 4
	gp_sheet.lifetime = 2.0
	gp_sheet.explosiveness = 1.0
	gp_sheet.fixed_fps = 32
	gp_sheet.fract_delta = false
	gp_sheet.interpolate = false
	gp_sheet.speed_scale = 0.0
	gp_sheet.local_coords = true
	gp_sheet.visibility_rect = Rect2(-128, -128, 256, 256)
	gp_sheet.texture = sheet_tex
	gp_sheet.material = anim_mat
	gp_sheet.process_material = sheet_proc
	gp_sheet.emitting = true
	vp.add_child(gp_sheet)

	# local_coords ON (y = 42) and OFF (y = 58): emit at x=20, then move node to x=72.
	var white_tex := ImageTexture.create_from_image(
		ctx.make_solid_image(10, 10, Image.FORMAT_RGBA8, Color.WHITE)
	)
	var lc_proc: ShaderMaterial = ctx.make_shader_mat("""
shader_type particles;
void start() {
	TRANSFORM = EMISSION_TRANSFORM;
	VELOCITY = vec3(0.0);
	COLOR = vec4(1.0);
}
void process() {
}
""")
	var col_local := Color(0.15, 0.9, 0.85, 1.0)
	var gp_local := GPUParticles2D.new()
	gp_local.position = Vector2(20.0, 42.0)
	gp_local.amount = 1
	gp_local.lifetime = 2.0
	gp_local.explosiveness = 1.0
	gp_local.fixed_fps = 32
	gp_local.fract_delta = false
	gp_local.interpolate = false
	gp_local.speed_scale = 0.0
	gp_local.local_coords = true
	gp_local.visibility_rect = Rect2(-128, -128, 256, 256)
	gp_local.texture = white_tex
	gp_local.modulate = col_local
	gp_local.process_material = lc_proc
	gp_local.emitting = true
	vp.add_child(gp_local)

	var col_global := Color(0.9, 0.35, 0.85, 1.0)
	var gp_global := GPUParticles2D.new()
	gp_global.position = Vector2(20.0, 58.0)
	gp_global.amount = 1
	gp_global.lifetime = 2.0
	gp_global.explosiveness = 1.0
	gp_global.fixed_fps = 32
	gp_global.fract_delta = false
	gp_global.interpolate = false
	gp_global.speed_scale = 0.0
	gp_global.local_coords = false
	gp_global.visibility_rect = Rect2(-128, -128, 256, 256)
	gp_global.texture = white_tex
	gp_global.modulate = col_global
	gp_global.process_material = lc_proc
	gp_global.emitting = true
	vp.add_child(gp_global)

	# Emit initial particles: sheet moves 15 * (32/32) = +15 px down (y=6 -> y=21); local & global emit at x=20.
	gp_sheet.request_particles_process(0.5)
	gp_local.request_particles_process(0.125)
	gp_global.request_particles_process(0.125)
	await ctx.wait_frames(3)

	# Now move both nodes to x = 72 without restarting!
	gp_local.position = Vector2(72.0, 42.0)
	gp_global.position = Vector2(72.0, 58.0)
	var img: Image = await ctx.read_viewport(vp)

	# Verify texture sheet frames 0..3 at moved y = 21 and start y = 6 empty.
	for i in range(4):
		var px := 12 + i * 24
		ctx.expect_pixel_rgb("sheet_frame_%d" % i, img, px, 21, frame_cols[i])
		ctx.expect_pixel_rgb("sheet_start_%d_empty" % i, img, px, 6, Color.BLACK)

	# local_coords = true: particle followed the node from x=20 to x=72.
	ctx.expect_pixel_rgb("local_coords_on_old_empty", img, 20, 42, Color.BLACK)
	ctx.expect_pixel_rgb("local_coords_on_moved", img, 72, 42, col_local)

	# local_coords = false: particle stayed at original world x=20 while node moved to x=72.
	ctx.expect_pixel_rgb("local_coords_off_stayed", img, 20, 58, col_global)
	ctx.expect_pixel_rgb("local_coords_off_new_empty", img, 72, 58, Color.BLACK)
	return true


static func check_cpu_particles(ctx) -> bool:
	# 1. CPUParticles2D with spread = 0, gravity = 0, fixed velocity.
	var vp2_sz := Vector2i(96, 48)
	var vp2: SubViewport = ctx.make_viewport(vp2_sz)
	var bg2 := ColorRect.new()
	bg2.size = Vector2(vp2_sz)
	bg2.color = Color.BLACK
	vp2.add_child(bg2)

	var col2 := Color(0.2, 0.9, 0.35, 1.0)
	var cpu2 := CPUParticles2D.new()
	cpu2.position = Vector2(16.0, 24.0)
	cpu2.amount = 1
	cpu2.lifetime = 1.0
	cpu2.explosiveness = 1.0
	cpu2.fixed_fps = 32
	cpu2.fract_delta = false
	cpu2.speed_scale = 0.0
	cpu2.local_coords = true
	cpu2.gravity = Vector2.ZERO
	cpu2.direction = Vector2(1.0, 0.0)
	cpu2.spread = 0.0
	cpu2.initial_velocity_min = 64.0
	cpu2.initial_velocity_max = 64.0
	cpu2.texture = ImageTexture.create_from_image(
		ctx.make_solid_image(10, 10, Image.FORMAT_RGBA8, Color.WHITE)
	)
	cpu2.color = col2
	cpu2.emitting = true
	vp2.add_child(cpu2)

	cpu2.request_particles_process(0.5)
	var img2: Image = await ctx.read_viewport(vp2)
	var b2: Dictionary = ctx.find_non_black_bounds(img2, Rect2i(0, 0, vp2_sz.x, vp2_sz.y))
	ctx.expect_true("cpu2d_visible", b2["count"] >= 60, str(b2["count"]), ">= 60 px")
	# Expect particle around x = 16 + 32 = 48 (within +-4 px for step integration convention).
	ctx.expect_true(
		"cpu2d_pos_x",
		absf(b2["cx"] - 48.0) <= 4.0,
		"%.1f" % b2["cx"],
		"48.0 +- 4.0"
	)
	ctx.expect_true(
		"cpu2d_pos_y",
		absf(b2["cy"] - 24.0) <= 2.0,
		"%.1f" % b2["cy"],
		"24.0 +- 2.0"
	)
	ctx.expect_pixel_rgb("cpu2d_color", img2, int(round(b2["cx"])), int(round(b2["cy"])), col2)
	ctx.expect_pixel_rgb("cpu2d_start_empty", img2, 16, 24, Color.BLACK)
	ctx.expect_pixel_rgb("cpu2d_far_empty", img2, 82, 24, Color.BLACK)

	# 2. CPUParticles3D with spread = 0, gravity = 0, fixed velocity.
	var vp3_sz := Vector2i(96, 48)
	var ortho := 2.0  # X in [-2, 2], Y in [-1, 1], 24 px/unit.
	var sc3: Dictionary = ctx.make_3d_scene(vp3_sz, ortho, false, Color.BLACK)
	var vp3: SubViewport = sc3["vp"]

	var col3 := Color(0.95, 0.4, 0.15, 1.0)
	var q3: QuadMesh = ctx.make_quad_mesh(0.45, 0.45)
	q3.material = ctx.make_unshaded_mat(col3)

	var cpu3 := CPUParticles3D.new()
	cpu3.position = Vector3(-1.0, 0.0, 0.0)
	cpu3.amount = 1
	cpu3.lifetime = 1.0
	cpu3.explosiveness = 1.0
	cpu3.fixed_fps = 32
	cpu3.fract_delta = false
	cpu3.speed_scale = 0.0
	cpu3.local_coords = true
	cpu3.gravity = Vector3.ZERO
	cpu3.direction = Vector3(1.0, 0.0, 0.0)
	cpu3.spread = 0.0
	cpu3.initial_velocity_min = 4.0
	cpu3.initial_velocity_max = 4.0
	cpu3.mesh = q3
	cpu3.emitting = true
	vp3.add_child(cpu3)

	cpu3.request_particles_process(0.5)
	var img3: Image = await ctx.read_viewport(vp3)
	var b3: Dictionary = ctx.find_non_black_bounds(img3, Rect2i(0, 0, vp3_sz.x, vp3_sz.y))
	var exp3: Vector2i = ctx.world_to_pixel(Vector2(1.0, 0.0), vp3_sz, ortho)
	var start3: Vector2i = ctx.world_to_pixel(Vector2(-1.0, 0.0), vp3_sz, ortho)
	ctx.expect_true("cpu3d_visible", b3["count"] >= 60, str(b3["count"]), ">= 60 px")
	ctx.expect_true(
		"cpu3d_pos_x",
		absf(b3["cx"] - float(exp3.x)) <= 4.0,
		"%.1f" % b3["cx"],
		"%.1f +- 4.0" % float(exp3.x)
	)
	ctx.expect_true(
		"cpu3d_pos_y",
		absf(b3["cy"] - float(exp3.y)) <= 2.0,
		"%.1f" % b3["cy"],
		"%.1f +- 2.0" % float(exp3.y)
	)
	ctx.expect_pixel_rgb("cpu3d_color", img3, int(round(b3["cx"])), int(round(b3["cy"])), col3)
	ctx.expect_pixel_rgb("cpu3d_start_empty", img3, start3.x, start3.y, Color.BLACK)
	return true
