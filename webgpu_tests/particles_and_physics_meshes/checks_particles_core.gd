extends RefCounted
## Core GPU 3D particle checks: process shaders, amounts/lifecycle, draw order,
## draw passes, billboard alignment, and ribbon/tube trails.

const SHADER_COLOR_LINEAR := """
shader_type spatial;
render_mode unshaded, cull_disabled;
void fragment() {
	ALBEDO = COLOR.rgb;
}
"""

const SHADER_COLOR_AND_CUSTOM := """
shader_type spatial;
render_mode unshaded, cull_disabled;
varying vec4 v_custom;
void vertex() {
	v_custom = INSTANCE_CUSTOM;
}
void fragment() {
	ALBEDO = (UV.y < 0.5) ? COLOR.rgb : v_custom.rgb;
}
"""

const SHADER_ALPHA_LINEAR := """
shader_type spatial;
render_mode unshaded, cull_disabled, blend_mix, depth_draw_never;
void fragment() {
	ALBEDO = COLOR.rgb;
	ALPHA = COLOR.a;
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


static func check_particles_3d_process(ctx) -> bool:
	# 1. start()/process() writing TRANSFORM, COLOR, CUSTOM, VELOCITY; ACTIVE = false;
	#    RESTART flags; INDEX, NUMBER, DELTA with fixed_fps; uniform + texture uniform.
	var vp_sz := Vector2i(64, 48)
	var ortho := 3.0  # Y in [-1.5, 1.5], X in [-2.0, 2.0], 16 px/unit.
	var sc: Dictionary = ctx.make_3d_scene(vp_sz, ortho, true, Color.BLACK)
	var vp: SubViewport = sc["vp"]

	var tex_cols: Array[Color] = [
		Color(0.4, 0.1, 0.0, 1.0),
		Color(0.0, 0.5, 0.1, 1.0),
		Color(0.1, 0.1, 0.6, 1.0),
		Color(0.3, 0.3, 0.0, 1.0),
	]
	var tex_img := Image.create(4, 1, false, Image.FORMAT_RGBA8)
	for i in range(4):
		tex_img.set_pixel(i, 0, tex_cols[i])
	var u_tex := ImageTexture.create_from_image(tex_img)

	var proc_mat: ShaderMaterial = ctx.make_shader_mat("""
shader_type particles;
uniform vec3 u_tint;
uniform sampler2D u_tex : filter_nearest, repeat_disable;

void start() {
	bool all_restart = RESTART_POSITION && RESTART_ROT_SCALE && RESTART_VELOCITY && RESTART_COLOR && RESTART_CUSTOM;
	TRANSFORM = mat4(1.0);
	TRANSFORM[3].xyz = vec3(-1.5 + float(INDEX), -0.5, 0.0);
	VELOCITY = vec3(0.0, 2.0, 0.0);
	vec4 t = texture(u_tex, vec2((float(INDEX) + 0.5) / 4.0, 0.5));
	COLOR = vec4(t.rgb + u_tint, 1.0);
	CUSTOM = vec4(all_restart ? 0.9 : 0.1, clamp(float(NUMBER) / 8.0, 0.0, 1.0), clamp(DELTA * 16.0, 0.0, 1.0), 1.0);
}

void process() {
	CUSTOM.y = clamp(float(NUMBER) / 8.0, 0.0, 1.0);
	CUSTOM.z = clamp(DELTA * 16.0, 0.0, 1.0);
	if (INDEX == 2u && TRANSFORM[3].y > -0.1) {
		ACTIVE = false;
	}
}
""")
	var tint1 := Vector3(0.2, 0.1, 0.3)
	proc_mat.set_shader_parameter("u_tint", tint1)
	proc_mat.set_shader_parameter("u_tex", u_tex)

	var quad: QuadMesh = ctx.make_quad_mesh(0.6, 0.6)
	quad.material = ctx.make_shader_mat(SHADER_COLOR_AND_CUSTOM)

	var gp := GPUParticles3D.new()
	_setup_gpu_particles(gp, 4, 1.0, proc_mat, quad)
	gp.emitting = true
	vp.add_child(gp)

	# 0.5 s at 32 fps = 16 steps: step 0 runs start() at y=-0.5, steps 1..15 add 15 * (2.0/32.0) = +0.9375 -> y=+0.4375.
	gp.request_particles_process(0.5)
	var img1: Image = await ctx.read_viewport(vp)
	ctx.expect_all_pixels_valid("cycle0_valid", img1)

	var expected_y := -0.5 + 15.0 * (2.0 / 32.0)
	for i in range(4):
		var wx := -1.5 + float(i)
		var p_top: Vector2i = ctx.world_to_pixel(Vector2(wx, expected_y + 0.15), vp_sz, ortho)
		var p_bot: Vector2i = ctx.world_to_pixel(Vector2(wx, expected_y - 0.15), vp_sz, ortho)
		var p_start: Vector2i = ctx.world_to_pixel(Vector2(wx, -0.5), vp_sz, ortho)
		ctx.expect_pixel_rgb("cycle0_p%d_start_empty" % i, img1, p_start.x, p_start.y, Color.BLACK, ctx.TOL_HDR)
		if i == 2:
			# Particle 2 was deactivated via ACTIVE = false.
			ctx.expect_pixel_rgb("cycle0_p2_inactive_top", img1, p_top.x, p_top.y, Color.BLACK, ctx.TOL_HDR)
			ctx.expect_pixel_rgb("cycle0_p2_inactive_bot", img1, p_bot.x, p_bot.y, Color.BLACK, ctx.TOL_HDR)
		else:
			var exp_col := Color(
				tex_cols[i].r + tint1.x,
				tex_cols[i].g + tint1.y,
				tex_cols[i].b + tint1.z
			)
			var exp_cust := Color(0.9, float(i) / 8.0, 0.5)
			ctx.expect_pixel_rgb("cycle0_p%d_color" % i, img1, p_top.x, p_top.y, exp_col, ctx.TOL_HDR)
			ctx.expect_pixel_rgb("cycle0_p%d_custom" % i, img1, p_bot.x, p_bot.y, exp_cust, ctx.TOL_HDR)

	# Phase 2: update uniform u_tint and advance 1 full lifetime (1.0 s = 32 steps) so particles
	# restart in cycle 1 with NUMBER = 4 + INDEX and land at the same expected_y.
	var tint2 := Vector3(0.45, 0.25, 0.15)
	proc_mat.set_shader_parameter("u_tint", tint2)
	gp.request_particles_process(1.0)
	var img2: Image = await ctx.read_viewport(vp)
	ctx.expect_all_pixels_valid("cycle1_valid", img2)

	for i in [0, 1, 3]:
		var wx := -1.5 + float(i)
		var p_top: Vector2i = ctx.world_to_pixel(Vector2(wx, expected_y + 0.15), vp_sz, ortho)
		var p_bot: Vector2i = ctx.world_to_pixel(Vector2(wx, expected_y - 0.15), vp_sz, ortho)
		var exp_col := Color(
			tex_cols[i].r + tint2.x,
			tex_cols[i].g + tint2.y,
			tex_cols[i].b + tint2.z
		)
		var exp_cust := Color(0.9, float(4 + i) / 8.0, 0.5)
		ctx.expect_pixel_rgb("cycle1_p%d_color" % i, img2, p_top.x, p_top.y, exp_col, ctx.TOL_HDR)
		ctx.expect_pixel_rgb("cycle1_p%d_custom" % i, img2, p_bot.x, p_bot.y, exp_cust, ctx.TOL_HDR)

	# 2. Selective RESTART_* flags via emit_particle (EMIT_FLAG_POSITION | EMIT_FLAG_COLOR only).
	var vp2_sz := Vector2i(48, 24)
	var sc2: Dictionary = ctx.make_3d_scene(vp2_sz, 2.0, true, Color.BLACK)
	var vp2: SubViewport = sc2["vp"]

	var flag_mat: ShaderMaterial = ctx.make_shader_mat("""
shader_type particles;
void start() {
	bool ok_flags = (!RESTART_POSITION) && (!RESTART_COLOR) && RESTART_ROT_SCALE && RESTART_VELOCITY && RESTART_CUSTOM;
	if (RESTART_POSITION) {
		TRANSFORM[3].xyz = vec3(1.0, 0.0, 0.0);
	}
	if (RESTART_COLOR) {
		COLOR = vec4(1.0, 0.0, 0.0, 1.0);
	}
	CUSTOM = vec4(ok_flags ? 0.85 : 0.15, 0.4, 0.2, 1.0);
}
void process() {
}
""")
	var gp_flags := GPUParticles3D.new()
	_setup_gpu_particles(gp_flags, 2, 2.0, flag_mat, quad)
	gp_flags.emitting = false
	vp2.add_child(gp_flags)
	await ctx.wait_frames(2)

	var emitted_col := Color(0.15, 0.8, 0.45, 1.0)
	gp_flags.emit_particle(
		Transform3D(Basis.IDENTITY, Vector3(-1.0, 0.0, 0.0)),
		Vector3.ZERO,
		emitted_col,
		Color.BLACK,
		GPUParticles3D.EMIT_FLAG_POSITION | GPUParticles3D.EMIT_FLAG_COLOR
	)
	gp_flags.request_particles_process(0.0, 0.03125)
	var img_f: Image = await ctx.read_viewport(vp2)
	ctx.expect_all_pixels_valid("restart_flags_valid", img_f)
	var pf_top: Vector2i = ctx.world_to_pixel(Vector2(-1.0, 0.15), vp2_sz, 2.0)
	var pf_bot: Vector2i = ctx.world_to_pixel(Vector2(-1.0, -0.15), vp2_sz, 2.0)
	var pf_wrong: Vector2i = ctx.world_to_pixel(Vector2(1.0, 0.0), vp2_sz, 2.0)
	ctx.expect_pixel_rgb("restart_flags_kept_color", img_f, pf_top.x, pf_top.y, emitted_col, ctx.TOL_HDR)
	ctx.expect_pixel_rgb("restart_flags_mask_ok", img_f, pf_bot.x, pf_bot.y, Color(0.85, 0.4, 0.2), ctx.TOL_HDR)
	ctx.expect_pixel_rgb("restart_flags_not_reset_pos", img_f, pf_wrong.x, pf_wrong.y, Color.BLACK, ctx.TOL_HDR)
	return true


static func check_particle_amounts(ctx) -> bool:
	# 1. 1 particle, runtime amount change to 4, amount_ratio, emitting off, one_shot + restart().
	var vp_sz := Vector2i(64, 16)
	var ortho := 2.0  # X in [-4, 4], Y in [-1, 1]; 4 slots at x = -3, -1, 1, 3 -> px x = 8, 24, 40, 56.
	var sc: Dictionary = ctx.make_3d_scene(vp_sz, ortho, true, Color.BLACK)
	var vp: SubViewport = sc["vp"]

	var p_col := Color(0.2, 0.85, 0.35, 1.0)
	var proc_mat: ShaderMaterial = ctx.make_shader_mat("""
shader_type particles;
void start() {
	TRANSFORM = mat4(1.0);
	TRANSFORM[3].xyz = vec3(-3.0 + float(INDEX) * 2.0, 0.0, 0.0);
	COLOR = vec4(0.2, 0.85, 0.35, 1.0);
	CUSTOM = vec4(0.0);
	if ((float(INDEX) + 0.5) / 4.0 > AMOUNT_RATIO) {
		ACTIVE = false;
	}
}
void process() {
	CUSTOM.y += DELTA / LIFETIME;
	if (CUSTOM.y >= 1.0) {
		ACTIVE = false;
	}
}
""")
	var quad: QuadMesh = ctx.make_quad_mesh(1.0, 1.0)
	quad.material = ctx.make_shader_mat(SHADER_COLOR_LINEAR)

	var gp := GPUParticles3D.new()
	_setup_gpu_particles(gp, 1, 0.5, proc_mat, quad)
	gp.amount_ratio = 1.0
	gp.emitting = true
	vp.add_child(gp)

	var slot_x: Array[int] = [8, 24, 40, 56]

	# Step A: 1 particle.
	gp.request_particles_process(0.125)
	var img_1: Image = await ctx.read_viewport(vp)
	ctx.expect_pixel_rgb("amount_1_slot0", img_1, slot_x[0], 8, p_col, ctx.TOL_HDR)
	for s in range(1, 4):
		ctx.expect_pixel_rgb("amount_1_slot%d_empty" % s, img_1, slot_x[s], 8, Color.BLACK, ctx.TOL_HDR)

	# Step B: change amount to 4 at run time.
	gp.amount = 4
	gp.request_particles_process(0.125)
	var img_4: Image = await ctx.read_viewport(vp)
	for s in range(4):
		ctx.expect_pixel_rgb("amount_4_slot%d" % s, img_4, slot_x[s], 8, p_col, ctx.TOL_HDR)

	# Step C: amount_ratio = 0.5 -> only slots 0 and 1 active.
	gp.amount_ratio = 0.5
	gp.restart()
	gp.request_particles_process(0.125)
	var img_ratio: Image = await ctx.read_viewport(vp)
	ctx.expect_pixel_rgb("ratio_half_slot0", img_ratio, slot_x[0], 8, p_col, ctx.TOL_HDR)
	ctx.expect_pixel_rgb("ratio_half_slot1", img_ratio, slot_x[1], 8, p_col, ctx.TOL_HDR)
	ctx.expect_pixel_rgb("ratio_half_slot2_empty", img_ratio, slot_x[2], 8, Color.BLACK, ctx.TOL_HDR)
	ctx.expect_pixel_rgb("ratio_half_slot3_empty", img_ratio, slot_x[3], 8, Color.BLACK, ctx.TOL_HDR)

	# Step D: emitting = false -> existing particles expire and none restart.
	# Advance via RenderingServer.particles_request_process_time(rid, t, 0.0) so we do not
	# overwrite gp.emitting (GPUParticles3D.request_particles_process forces emitting = true/false).
	gp.amount_ratio = 1.0
	gp.emitting = false
	RenderingServer.particles_request_process_time(gp.get_base(), 0.625, 0.0)
	var img_off: Image = await ctx.read_viewport(vp)
	for s in range(4):
		ctx.expect_pixel_rgb("emitting_off_slot%d_empty" % s, img_off, slot_x[s], 8, Color.BLACK, ctx.TOL_HDR)

	# Step E: one_shot with restart().
	gp.one_shot = true
	gp.restart()
	gp.request_particles_process(0.125)
	var img_os_on: Image = await ctx.read_viewport(vp)
	for s in range(4):
		ctx.expect_pixel_rgb("oneshot_active_slot%d" % s, img_os_on, slot_x[s], 8, p_col, ctx.TOL_HDR)

	gp.request_particles_process(0.625)
	var img_os_done: Image = await ctx.read_viewport(vp)
	for s in range(4):
		ctx.expect_pixel_rgb("oneshot_expired_slot%d" % s, img_os_done, slot_x[s], 8, Color.BLACK, ctx.TOL_HDR)

	gp.restart()
	gp.request_particles_process(0.125)
	var img_os_re: Image = await ctx.read_viewport(vp)
	for s in range(4):
		ctx.expect_pixel_rgb("oneshot_restarted_slot%d" % s, img_os_re, slot_x[s], 8, p_col, ctx.TOL_HDR)

	# 2. 5000 particles in a 100x50 grid (1 world unit = 1 pixel).
	var vp5k_sz := Vector2i(100, 50)
	var sc5k: Dictionary = ctx.make_3d_scene(vp5k_sz, 50.0, true, Color.BLACK)
	var vp5k: SubViewport = sc5k["vp"]

	var proc_5k: ShaderMaterial = ctx.make_shader_mat("""
shader_type particles;
void start() {
	uint col = INDEX % 100u;
	uint row = INDEX / 100u;
	TRANSFORM = mat4(1.0);
	TRANSFORM[3].xyz = vec3(-49.5 + float(col), 24.5 - float(row), 0.0);
	COLOR = vec4(float(col) / 99.0, float(row) / 49.0, 0.5, 1.0);
}
void process() {
}
""")
	var quad_1: QuadMesh = ctx.make_quad_mesh(1.0, 1.0)
	quad_1.material = ctx.make_shader_mat(SHADER_COLOR_LINEAR)

	var gp5k := GPUParticles3D.new()
	_setup_gpu_particles(gp5k, 5000, 2.0, proc_5k, quad_1, 60.0)
	gp5k.emitting = true
	vp5k.add_child(gp5k)

	gp5k.request_particles_process(0.125)
	var img5k: Image = await ctx.read_viewport(vp5k)
	ctx.expect_all_pixels_valid("amount_5000_valid", img5k)
	var probes: Array[Vector2i] = [
		Vector2i(0, 0),
		Vector2i(99, 0),
		Vector2i(0, 49),
		Vector2i(50, 25),
		Vector2i(73, 31),
		Vector2i(99, 49),
	]
	for p in probes:
		var exp_c := Color(float(p.x) / 99.0, float(p.y) / 49.0, 0.5)
		ctx.expect_pixel_rgb("amount_5000_px_%d_%d" % [p.x, p.y], img5k, p.x, p.y, exp_c, ctx.TOL_HDR)
	return true


static func check_draw_order_and_passes(ctx) -> bool:
	# 1. Draw order by INDEX vs VIEW_DEPTH with alpha blending.
	# Particle 0: red (1, 0, 0, 0.5) closer at z=+0.5.
	# Particle 1: blue (0, 0, 1, 0.5) farther at z=-0.5.
	# Over black in linear space:
	#   INDEX order (P0 then P1): 0.5*blue + 0.5*(0.5*red) = (0.25, 0.0, 0.5).
	#   VIEW_DEPTH order (P1 then P0): 0.5*red + 0.5*(0.5*blue) = (0.5, 0.0, 0.25).
	var vp_sz := Vector2i(64, 32)
	var sc: Dictionary = ctx.make_3d_scene(vp_sz, 2.0, true, Color.BLACK)
	var vp: SubViewport = sc["vp"]

	var order_proc: ShaderMaterial = ctx.make_shader_mat("""
shader_type particles;
void start() {
	TRANSFORM = mat4(1.0);
	if (INDEX == 0u) {
		TRANSFORM[3].xyz = vec3(0.0, 0.0, 0.5);
		COLOR = vec4(1.0, 0.0, 0.0, 0.5);
	} else {
		TRANSFORM[3].xyz = vec3(0.0, 0.0, -0.5);
		COLOR = vec4(0.0, 0.0, 1.0, 0.5);
	}
}
void process() {
}
""")
	var alpha_quad: QuadMesh = ctx.make_quad_mesh(1.2, 1.2)
	alpha_quad.material = ctx.make_shader_mat(SHADER_ALPHA_LINEAR)

	var gp_idx := GPUParticles3D.new()
	_setup_gpu_particles(gp_idx, 2, 2.0, order_proc, alpha_quad)
	gp_idx.draw_order = GPUParticles3D.DRAW_ORDER_INDEX
	gp_idx.position = Vector3(-1.0, 0.0, 0.0)
	gp_idx.emitting = true
	vp.add_child(gp_idx)

	var gp_depth := GPUParticles3D.new()
	_setup_gpu_particles(gp_depth, 2, 2.0, order_proc, alpha_quad)
	gp_depth.draw_order = GPUParticles3D.DRAW_ORDER_VIEW_DEPTH
	gp_depth.position = Vector3(1.0, 0.0, 0.0)
	gp_depth.emitting = true
	vp.add_child(gp_depth)

	gp_idx.request_particles_process(0.125)
	gp_depth.request_particles_process(0.125)
	var img_ord: Image = await ctx.read_viewport(vp)
	ctx.expect_all_pixels_valid("draw_order_valid", img_ord)
	ctx.expect_pixel_rgb("draw_order_index", img_ord, 16, 16, Color(0.25, 0.0, 0.5), ctx.TOL_HDR)
	ctx.expect_pixel_rgb("draw_order_view_depth", img_ord, 48, 16, Color(0.5, 0.0, 0.25), ctx.TOL_HDR)

	# 2. Two draw passes on one GPUParticles3D.
	var sc_p: Dictionary = ctx.make_3d_scene(vp_sz, 2.0, false, Color.BLACK)
	var vp_p: SubViewport = sc_p["vp"]

	var pass1_col := Color(0.15, 0.85, 0.3, 1.0)
	var pass2_col := Color(0.95, 0.8, 0.15, 1.0)
	var q_p1: QuadMesh = ctx.make_quad_mesh(0.8, 0.8)
	q_p1.center_offset = Vector3(-0.9, 0.0, 0.0)
	q_p1.material = ctx.make_unshaded_mat(pass1_col)
	var q_p2: QuadMesh = ctx.make_quad_mesh(0.8, 0.8)
	q_p2.center_offset = Vector3(0.9, 0.0, 0.0)
	q_p2.material = ctx.make_unshaded_mat(pass2_col)

	var static_proc: ShaderMaterial = ctx.make_shader_mat("""
shader_type particles;
void start() {
	TRANSFORM = mat4(1.0);
	COLOR = vec4(1.0);
}
void process() {
}
""")
	var gp_passes := GPUParticles3D.new()
	_setup_gpu_particles(gp_passes, 1, 2.0, static_proc, q_p1)
	gp_passes.draw_passes = 2
	gp_passes.draw_pass_2 = q_p2
	gp_passes.emitting = true
	vp_p.add_child(gp_passes)

	gp_passes.request_particles_process(0.125)
	var img_p: Image = await ctx.read_viewport(vp_p)
	var p1_px: Vector2i = ctx.world_to_pixel(Vector2(-0.9, 0.0), vp_sz, 2.0)
	var p2_px: Vector2i = ctx.world_to_pixel(Vector2(0.9, 0.0), vp_sz, 2.0)
	var gap_px: Vector2i = ctx.world_to_pixel(Vector2(0.0, 0.0), vp_sz, 2.0)
	ctx.expect_pixel_rgb("two_passes_pass1", img_p, p1_px.x, p1_px.y, pass1_col)
	ctx.expect_pixel_rgb("two_passes_pass2", img_p, p2_px.x, p2_px.y, pass2_col)
	ctx.expect_pixel_rgb("two_passes_gap", img_p, gap_px.x, gap_px.y, Color.BLACK)

	# 3. transform_align billboard: camera along +X looking toward origin (-X);
	#    an XY-plane QuadMesh is edge-on unless Z_BILLBOARD rotates it to face the camera.
	var vp_bb: SubViewport = ctx.make_viewport(Vector2i(32, 32))
	ctx.add_world_env(vp_bb, ctx.make_flat_env(Color.BLACK))
	var cam_bb := Camera3D.new()
	cam_bb.projection = Camera3D.PROJECTION_ORTHOGONAL
	cam_bb.size = 2.0
	cam_bb.near = 0.05
	cam_bb.far = 50.0
	cam_bb.transform = Transform3D().looking_at(Vector3(-1.0, 0.0, 0.0), Vector3.UP)
	cam_bb.position = Vector3(5.0, 0.0, 0.0)
	cam_bb.current = true
	vp_bb.add_child(cam_bb)

	var bb_col := Color(0.85, 0.25, 0.75, 1.0)
	var q_bb: QuadMesh = ctx.make_quad_mesh(1.0, 1.0)
	q_bb.material = ctx.make_unshaded_mat(bb_col)

	var gp_bb := GPUParticles3D.new()
	_setup_gpu_particles(gp_bb, 1, 2.0, static_proc, q_bb)
	gp_bb.transform_align = GPUParticles3D.TRANSFORM_ALIGN_DISABLED
	gp_bb.emitting = true
	vp_bb.add_child(gp_bb)

	gp_bb.request_particles_process(0.125)
	var img_bb_off: Image = await ctx.read_viewport(vp_bb)
	ctx.expect_pixel_rgb("billboard_off_edge_on", img_bb_off, 16, 16, Color.BLACK)

	gp_bb.transform_align = GPUParticles3D.TRANSFORM_ALIGN_Z_BILLBOARD
	var img_bb_on: Image = await ctx.read_viewport(vp_bb)
	ctx.expect_pixel_rgb("billboard_on_facing", img_bb_on, 16, 16, bb_col)
	return true


static func check_trails(ctx) -> bool:
	# RibbonTrailMesh (top row) and TubeTrailMesh (bottom row) behind a particle moving along +X.
	var vp_sz := Vector2i(80, 40)
	var ortho := 2.0  # X in [-2, 2], Y in [-1, 1], 20 px/unit.
	var sc: Dictionary = ctx.make_3d_scene(vp_sz, ortho, false, Color.BLACK)
	var vp: SubViewport = sc["vp"]

	var move_proc: ShaderMaterial = ctx.make_shader_mat("""
shader_type particles;
void start() {
	TRANSFORM = mat4(1.0);
	TRANSFORM[3].xyz = vec3(-1.5, 0.0, 0.0);
	VELOCITY = vec3(3.0, 0.0, 0.0);
	COLOR = vec4(1.0);
}
void process() {
}
""")

	var ribbon_col := Color(0.15, 0.85, 0.9, 1.0)
	var ribbon_mat: StandardMaterial3D = ctx.make_unshaded_mat(ribbon_col)
	ribbon_mat.use_particle_trails = true
	var ribbon_mesh := RibbonTrailMesh.new()
	ribbon_mesh.shape = RibbonTrailMesh.SHAPE_CROSS
	ribbon_mesh.size = 0.45
	ribbon_mesh.sections = 8
	ribbon_mesh.section_length = 0.2
	ribbon_mesh.section_segments = 3
	ribbon_mesh.material = ribbon_mat

	var gp_ribbon := GPUParticles3D.new()
	_setup_gpu_particles(gp_ribbon, 1, 2.0, move_proc, ribbon_mesh)
	gp_ribbon.position = Vector3(0.0, 0.5, 0.0)
	gp_ribbon.trail_enabled = true
	gp_ribbon.trail_lifetime = 0.5
	gp_ribbon.transform_align = GPUParticles3D.TRANSFORM_ALIGN_Y_TO_VELOCITY
	gp_ribbon.speed_scale = 0.001
	gp_ribbon.emitting = true
	vp.add_child(gp_ribbon)

	var tube_col := Color(0.95, 0.45, 0.15, 1.0)
	var tube_mat: StandardMaterial3D = ctx.make_unshaded_mat(tube_col)
	tube_mat.use_particle_trails = true
	var tube_mesh := TubeTrailMesh.new()
	tube_mesh.radius = 0.22
	tube_mesh.radial_steps = 8
	tube_mesh.sections = 8
	tube_mesh.section_length = 0.2
	tube_mesh.section_rings = 3
	tube_mesh.material = tube_mat

	var gp_tube := GPUParticles3D.new()
	_setup_gpu_particles(gp_tube, 1, 2.0, move_proc, tube_mesh)
	gp_tube.position = Vector3(0.0, -0.5, 0.0)
	gp_tube.trail_enabled = true
	gp_tube.trail_lifetime = 0.5
	gp_tube.transform_align = GPUParticles3D.TRANSFORM_ALIGN_Y_TO_VELOCITY
	gp_tube.speed_scale = 0.001
	gp_tube.emitting = true
	vp.add_child(gp_tube)

	# 0.75 s at 32 fps = 24 steps -> head moves from x=-1.5 to x≈+0.66; trail of 0.5 s spans ~1.5 units behind head.
	gp_ribbon.request_particles_process(0.75)
	gp_tube.request_particles_process(0.75)
	var img: Image = await ctx.read_viewport(vp)

	var rib_y: int = ctx.world_to_pixel(Vector2(0.0, 0.5), vp_sz, ortho).y
	var tub_y: int = ctx.world_to_pixel(Vector2(0.0, -0.5), vp_sz, ortho).y
	var gap_y: int = ctx.world_to_pixel(Vector2(0.0, 0.0), vp_sz, ortho).y

	# Pixels behind the moving head (x = +0.2 and x = -0.3) must be covered by the trail.
	for wx in [0.2, -0.3]:
		var px_x: int = ctx.world_to_pixel(Vector2(wx, 0.0), vp_sz, ortho).x
		ctx.expect_pixel_rgb("ribbon_trail_x%.1f" % wx, img, px_x, rib_y, ribbon_col)
		ctx.expect_pixel_rgb("tube_trail_x%.1f" % wx, img, px_x, tub_y, tube_col)

	# Ahead of the moving head (x = +1.4) and gap between rows must be black.
	var ahead_x: int = ctx.world_to_pixel(Vector2(1.4, 0.0), vp_sz, ortho).x
	ctx.expect_pixel_rgb("ribbon_ahead_empty", img, ahead_x, rib_y, Color.BLACK)
	ctx.expect_pixel_rgb("tube_ahead_empty", img, ahead_x, tub_y, Color.BLACK)
	ctx.expect_pixel_rgb("trails_gap_empty", img, 40, gap_y, Color.BLACK)
	return true
