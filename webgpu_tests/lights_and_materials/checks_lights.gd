extends RefCounted
## Checks for clustered lighting (many_lights), light projectors, light parameters,
## and specular reflection / roughness spread.

const PALETTE: Array[Color] = [
	Color(1.0, 0.0, 0.0),
	Color(0.0, 1.0, 0.0),
	Color(0.0, 0.0, 1.0),
	Color(1.0, 1.0, 0.0),
	Color(0.0, 1.0, 1.0),
	Color(1.0, 0.0, 1.0),
]

const MANY_LIGHTS_LIT_MIN := 0.30
const MANY_LIGHTS_DARK_MAX := 0.03


static func _cell_world_pos(ix: int, iz: int, cols: int, rows: int, spacing: float) -> Vector3:
	return Vector3(
		(float(ix) - float(cols - 1) * 0.5) * spacing,
		0.0,
		(float(iz) - float(rows - 1) * 0.5) * spacing
	)


static func _verify_light_cell(
	ctx, img: Image, cam: Camera3D, label: String, world_pos: Vector3, expected: Color, is_dark: bool
) -> void:
	var sp := cam.unproject_position(world_pos)
	var px := int(roundf(sp.x))
	var py := int(roundf(sp.y))
	if px < 1 or py < 1 or px >= img.get_width() - 1 or py >= img.get_height() - 1:
		ctx.record_error(label, "projected (%d,%d) out of viewport" % [px, py], "inside viewport")
		return
	var got: Color = img.get_pixel(px, py)
	if is_dark:
		ctx.expect_color_rgb(label, got, Color.BLACK)
		return
	var ok := true
	if expected.r > 0.5:
		ok = ok and got.r > MANY_LIGHTS_LIT_MIN
	else:
		ok = ok and got.r < MANY_LIGHTS_DARK_MAX
	if expected.g > 0.5:
		ok = ok and got.g > MANY_LIGHTS_LIT_MIN
	else:
		ok = ok and got.g < MANY_LIGHTS_DARK_MAX
	if expected.b > 0.5:
		ok = ok and got.b > MANY_LIGHTS_LIT_MIN
	else:
		ok = ok and got.b < MANY_LIGHTS_DARK_MAX
	ctx.expect_true(
		label,
		ok,
		ctx.fmt_color(got),
		"lit channels > %.2f, off channels < %.2f for %s" % [
			MANY_LIGHTS_LIT_MIN, MANY_LIGHTS_DARK_MAX, ctx.fmt_color(expected)
		]
	)


static func check_many_lights(ctx) -> bool:
	# 20 x 16 = 320 grid cells: 200 OmniLight3D, 100 SpotLight3D, and 20 dark cells.
	const COLS := 20
	const ROWS := 16
	const SPACING := 2.0

	var vp: SubViewport = ctx.make_viewport(Vector2i(160, 160))
	ctx.add_world_env(vp, ctx.make_flat_env(Color.BLACK))

	var floor_mi := MeshInstance3D.new()
	var floor_plane := PlaneMesh.new()
	floor_plane.size = Vector2(COLS * SPACING + 8.0, ROWS * SPACING + 8.0)
	floor_mi.mesh = floor_plane
	floor_mi.material_override = ctx.make_diffuse_mat(Color.WHITE)
	vp.add_child(floor_mi)

	# Explicitly reserve 20 dark cells (including some in each camera view).
	var dark_cells: Dictionary = {}
	var reserved_dark: Array[Vector2i] = [
		Vector2i(9, 7), Vector2i(10, 8), Vector2i(8, 8), Vector2i(11, 7),
		Vector2i(14, 10), Vector2i(15, 11), Vector2i(13, 11), Vector2i(16, 10),
		Vector2i(4, 4), Vector2i(5, 5), Vector2i(3, 5), Vector2i(6, 4),
		Vector2i(0, 0), Vector2i(19, 0), Vector2i(0, 15), Vector2i(19, 15),
		Vector2i(2, 12), Vector2i(3, 12), Vector2i(17, 3), Vector2i(18, 3),
	]
	for dc in reserved_dark:
		dark_cells[dc] = true

	var cell_colors: Dictionary = {}
	var omni_count := 0
	var spot_count := 0

	for iz in range(ROWS):
		for ix in range(COLS):
			var key := Vector2i(ix, iz)
			if dark_cells.has(key):
				continue
			var pos := _cell_world_pos(ix, iz, COLS, ROWS, SPACING)
			var col := PALETTE[(ix + iz * 3) % PALETTE.size()]
			cell_colors[key] = col

			# Alternate omni and spot until 100 spots and 200 omnis are placed.
			var make_spot := ((ix + iz) % 3 == 0) and spot_count < 100
			if not make_spot and omni_count >= 200:
				make_spot = true

			if make_spot:
				var sl := SpotLight3D.new()
				sl.position = Vector3(pos.x, 0.55, pos.z)
				sl.rotation_degrees = Vector3(-90.0, 0.0, 0.0)
				sl.spot_range = 1.05
				sl.spot_angle = 40.0
				sl.spot_angle_attenuation = 0.5
				sl.spot_attenuation = 0.5
				sl.light_color = col
				sl.light_energy = 4.0
				sl.shadow_enabled = false
				vp.add_child(sl)
				spot_count += 1
			else:
				var ol := OmniLight3D.new()
				ol.position = Vector3(pos.x, 0.45, pos.z)
				ol.omni_range = 0.90
				ol.omni_attenuation = 0.5
				ol.light_color = col
				ol.light_energy = 4.0
				ol.shadow_enabled = false
				vp.add_child(ol)
				omni_count += 1

	ctx.expect_true(
		"light_counts",
		omni_count == 200 and spot_count == 100,
		"omni=%d spot=%d" % [omni_count, spot_count],
		"omni=200 spot=100"
	)

	# View 1: perspective camera angled down over central patch (ix in 8..11, iz in 6..9).
	var cam := Camera3D.new()
	cam.projection = Camera3D.PROJECTION_PERSPECTIVE
	cam.fov = 55.0
	cam.near = 0.2
	cam.far = 100.0
	cam.current = true
	vp.add_child(cam)
	var center1 := _cell_world_pos(9, 7, COLS, ROWS, SPACING) + Vector3(1.0, 0.0, 1.0)
	cam.look_at_from_position(center1 + Vector3(0.0, 9.0, 4.5), center1, Vector3.UP)

	var img1: Image = await ctx.read_viewport(vp)
	var sample_view1: Array[Vector2i] = [
		Vector2i(8, 6), Vector2i(9, 6), Vector2i(10, 6), Vector2i(11, 6),
		Vector2i(8, 7), Vector2i(9, 7), Vector2i(10, 7), Vector2i(11, 7),
		Vector2i(8, 8), Vector2i(9, 8), Vector2i(10, 8), Vector2i(11, 8),
	]
	for cell in sample_view1:
		var is_dark := dark_cells.has(cell)
		var col: Color = Color.BLACK if is_dark else cell_colors[cell]
		_verify_light_cell(
			ctx,
			img1,
			cam,
			"view1_cell_%d_%d" % [cell.x, cell.y],
			_cell_world_pos(cell.x, cell.y, COLS, ROWS, SPACING),
			col,
			is_dark
		)

	# View 2: move and turn camera (90 deg yaw) over another patch (ix in 13..16, iz in 9..12).
	var center2 := _cell_world_pos(14, 10, COLS, ROWS, SPACING) + Vector3(1.0, 0.0, 1.0)
	cam.look_at_from_position(center2 + Vector3(4.5, 9.0, 0.0), center2, Vector3.UP)

	var img2: Image = await ctx.read_viewport(vp)
	var sample_view2: Array[Vector2i] = [
		Vector2i(13, 9), Vector2i(14, 9), Vector2i(15, 9), Vector2i(16, 9),
		Vector2i(13, 10), Vector2i(14, 10), Vector2i(15, 10), Vector2i(16, 10),
		Vector2i(13, 11), Vector2i(14, 11), Vector2i(15, 11), Vector2i(16, 11),
	]
	for cell in sample_view2:
		var is_dark := dark_cells.has(cell)
		var col: Color = Color.BLACK if is_dark else cell_colors[cell]
		_verify_light_cell(
			ctx,
			img2,
			cam,
			"view2_cell_%d_%d" % [cell.x, cell.y],
			_cell_world_pos(cell.x, cell.y, COLS, ROWS, SPACING),
			col,
			is_dark
		)
	return true


static func check_projectors(ctx) -> bool:
	# Projector texture: left half bright red, right half bright blue, with mipmaps.
	var proj_img: Image = ctx.make_split_image(
		64, 64, Color(1.0, 0.0, 0.0, 1.0), Color(0.0, 0.0, 1.0, 1.0), true
	)
	var proj_tex := ImageTexture.create_from_image(proj_img)

	# 1. SpotLight3D with projector shining onto a white matte quad at z = 0.
	# Godot requires shadow_enabled = true for light projectors.
	var vp_spot: SubViewport = ctx.make_viewport(
		Vector2i(64, 32), {"positional_shadow_atlas_size": 2048}
	)
	ctx.add_world_env(vp_spot, ctx.make_flat_env(Color.BLACK))
	vp_spot.add_child(ctx.make_ortho_camera(2.0, 5.0))

	var wall_s := MeshInstance3D.new()
	wall_s.mesh = ctx.make_quad_mesh(6.0, 6.0)
	wall_s.cast_shadow = GeometryInstance3D.SHADOW_CASTING_SETTING_OFF
	wall_s.material_override = ctx.make_diffuse_mat(Color.WHITE)
	vp_spot.add_child(wall_s)

	var spot := SpotLight3D.new()
	spot.position = Vector3(0.0, 0.0, 3.0)
	spot.spot_range = 10.0
	spot.spot_angle = 50.0
	spot.spot_attenuation = 0.2
	spot.spot_angle_attenuation = 0.1
	spot.light_energy = 4.0
	spot.shadow_enabled = true
	spot.light_projector = proj_tex
	vp_spot.add_child(spot)

	var img_s: Image = await ctx.read_viewport(vp_spot)
	var s_left := img_s.get_pixel(16, 16)
	var s_right := img_s.get_pixel(48, 16)
	ctx.expect_true(
		"spot_projector_left_red",
		s_left.r > 0.35 and s_left.b < 0.05 and s_left.g < 0.05,
		ctx.fmt_color(s_left),
		"red > 0.35, green/blue < 0.05"
	)
	ctx.expect_true(
		"spot_projector_right_blue",
		s_right.b > 0.35 and s_right.r < 0.05 and s_right.g < 0.05,
		ctx.fmt_color(s_right),
		"blue > 0.35, red/green < 0.05"
	)

	# 2. OmniLight3D with its own panorama projector texture at (0, 0, 1.5).
	# Use a distinct ImageTexture from the spot light so the decal atlas converts it
	# from equirectangular panorama to dual-paraboloid; left half lands red, right half blue.
	var omni_proj_tex := ImageTexture.create_from_image(
		ctx.make_split_image(
			64, 32, Color(1.0, 0.0, 0.0, 1.0), Color(0.0, 0.0, 1.0, 1.0), true
		)
	)
	var vp_omni: SubViewport = ctx.make_viewport(
		Vector2i(64, 32), {"positional_shadow_atlas_size": 2048}
	)
	ctx.add_world_env(vp_omni, ctx.make_flat_env(Color.BLACK))
	vp_omni.add_child(ctx.make_ortho_camera(2.0, 5.0))

	var wall_o := MeshInstance3D.new()
	wall_o.mesh = ctx.make_quad_mesh(6.0, 6.0)
	wall_o.cast_shadow = GeometryInstance3D.SHADOW_CASTING_SETTING_OFF
	wall_o.material_override = ctx.make_diffuse_mat(Color.WHITE)
	vp_omni.add_child(wall_o)

	var omni := OmniLight3D.new()
	omni.position = Vector3(0.0, 0.0, 1.5)
	omni.omni_range = 10.0
	omni.omni_attenuation = 0.2
	omni.light_energy = 4.0
	omni.shadow_enabled = true
	omni.light_projector = omni_proj_tex
	vp_omni.add_child(omni)

	var img_o: Image = await ctx.read_viewport(vp_omni)
	var o_left := img_o.get_pixel(14, 16)
	var o_right := img_o.get_pixel(50, 16)
	ctx.expect_true(
		"omni_projector_left_red",
		o_left.r > 0.30 and o_left.b < 0.05 and o_left.g < 0.05,
		ctx.fmt_color(o_left),
		"red > 0.30, green/blue < 0.05"
	)
	ctx.expect_true(
		"omni_projector_right_blue",
		o_right.b > 0.30 and o_right.r < 0.05 and o_right.g < 0.05,
		ctx.fmt_color(o_right),
		"blue > 0.30, red/green < 0.05"
	)
	return true


static func check_light_parameters(ctx) -> bool:
	# 1. light_energy (linear proportionality in an HDR 2D viewport).
	var vp_e: SubViewport = ctx.make_viewport(Vector2i(24, 24), {"use_hdr_2d": true})
	ctx.add_world_env(vp_e, ctx.make_flat_env(Color.BLACK))
	vp_e.add_child(ctx.make_ortho_camera(2.0, 5.0))

	var q_e := MeshInstance3D.new()
	q_e.mesh = ctx.make_quad_mesh(4.0, 4.0)
	q_e.material_override = ctx.make_diffuse_mat(Color.WHITE)
	vp_e.add_child(q_e)

	var dl_e := DirectionalLight3D.new()
	dl_e.light_color = Color.WHITE
	dl_e.light_energy = 0.5
	vp_e.add_child(dl_e)

	var img_e1: Image = await ctx.read_viewport(vp_e)
	ctx.expect_all_hdr_pixels_valid("energy_hdr_valid_1", img_e1)
	var c_e1 := img_e1.get_pixel(12, 12)

	dl_e.light_energy = 1.5
	var img_e2: Image = await ctx.read_viewport(vp_e)
	ctx.expect_all_hdr_pixels_valid("energy_hdr_valid_2", img_e2)
	var c_e2 := img_e2.get_pixel(12, 12)

	ctx.expect_true(
		"light_energy_3x_linear",
		c_e1.r > 0.05 and absf(c_e2.r - c_e1.r * 3.0) < 0.02,
		"e0.5=%.4f e1.5=%.4f (ratio=%.3f)" % [c_e1.r, c_e2.r, c_e2.r / maxf(c_e1.r, 0.0001)],
		"e1.5 ~= 3.0 * e0.5 (tol 0.02)"
	)

	# 2. light_negative: positive base directional light + negative omni over left half.
	var vp_n: SubViewport = ctx.make_viewport(Vector2i(48, 24))
	ctx.add_world_env(vp_n, ctx.make_flat_env(Color.BLACK))
	vp_n.add_child(ctx.make_ortho_camera(2.0, 5.0))

	var q_n := MeshInstance3D.new()
	q_n.mesh = ctx.make_quad_mesh(6.0, 4.0)
	q_n.material_override = ctx.make_diffuse_mat(Color.WHITE)
	vp_n.add_child(q_n)

	var dl_n := DirectionalLight3D.new()
	dl_n.light_energy = 1.5
	vp_n.add_child(dl_n)

	var neg := OmniLight3D.new()
	neg.position = Vector3(-1.2, 0.0, 0.8)
	neg.omni_range = 1.6
	neg.omni_attenuation = 0.5
	neg.light_energy = 3.0
	neg.light_negative = true
	vp_n.add_child(neg)

	var img_n: Image = await ctx.read_viewport(vp_n)
	var n_left := img_n.get_pixel(10, 12)
	var n_right := img_n.get_pixel(40, 12)
	ctx.expect_true(
		"light_negative_darkens_left",
		n_right.r > 0.55 and n_left.r < n_right.r - 0.30,
		"left=%.4f right=%.4f" % [n_left.r, n_right.r],
		"right > 0.55 and left < right - 0.30"
	)

	# 3. light_specular = 0 removes specular highlight.
	var vp_sp: SubViewport = ctx.make_viewport(Vector2i(48, 48))
	ctx.add_world_env(vp_sp, ctx.make_flat_env(Color.BLACK))
	var cam_sp: Camera3D = ctx.make_persp_camera(
		45.0, Vector3(0.0, 2.0, 4.0), Vector3.ZERO
	)
	vp_sp.add_child(cam_sp)

	var floor_sp := MeshInstance3D.new()
	var pl_sp := PlaneMesh.new()
	pl_sp.size = Vector2(10.0, 10.0)
	floor_sp.mesh = pl_sp
	var smat := StandardMaterial3D.new()
	smat.albedo_color = Color(0.05, 0.05, 0.05, 1.0)
	smat.roughness = 0.08
	smat.metallic = 0.0
	floor_sp.material_override = smat
	vp_sp.add_child(floor_sp)

	var dl_sp := DirectionalLight3D.new()
	dl_sp.light_energy = 2.0
	dl_sp.light_specular = 1.0
	vp_sp.add_child(dl_sp)
	dl_sp.look_at_from_position(Vector3(0.0, 2.0, -4.0), Vector3.ZERO, Vector3.UP)

	var img_sp1: Image = await ctx.read_viewport(vp_sp)
	# Read inside the highlight, but in the far triangle of the plane: SwiftShader loses the
	# highlight in the near one, with the Vulkan driver too.
	var sp_pixel := Vector2i(22, 21)
	var sp_on := img_sp1.get_pixelv(sp_pixel)

	dl_sp.light_specular = 0.0
	var img_sp0: Image = await ctx.read_viewport(vp_sp)
	var sp_off := img_sp0.get_pixelv(sp_pixel)

	ctx.expect_true(
		"light_specular_zero_removes_highlight",
		sp_on.r > 0.50 and sp_off.r < sp_on.r - 0.35 and sp_off.r < 0.25,
		"spec1=%.4f spec0=%.4f" % [sp_on.r, sp_off.r],
		"spec1 > 0.50, spec0 < spec1 - 0.35 and < 0.25"
	)

	# 4. Attenuation (closer is brighter, higher attenuation falls off faster).
	var vp_at: SubViewport = ctx.make_viewport(Vector2i(64, 16))
	ctx.add_world_env(vp_at, ctx.make_flat_env(Color.BLACK))
	var cam_at := Camera3D.new()
	cam_at.projection = Camera3D.PROJECTION_ORTHOGONAL
	cam_at.size = 2.0
	cam_at.position = Vector3(3.0, 5.0, 0.0)
	cam_at.rotation_degrees = Vector3(-90.0, 0.0, 0.0)
	cam_at.current = true
	vp_at.add_child(cam_at)

	var floor_at := MeshInstance3D.new()
	var pl_at := PlaneMesh.new()
	pl_at.size = Vector2(20.0, 6.0)
	floor_at.mesh = pl_at
	floor_at.material_override = ctx.make_diffuse_mat(Color.WHITE)
	vp_at.add_child(floor_at)

	var ol_at := OmniLight3D.new()
	ol_at.position = Vector3(0.0, 0.8, 0.0)
	ol_at.omni_range = 8.0
	ol_at.omni_attenuation = 1.0
	ol_at.light_energy = 2.0
	vp_at.add_child(ol_at)

	# Ortho 64x16 size=2 centered at x=3 -> X in [-1, 7].
	# px=8 -> X=0.0 (directly under light), px=28 -> X=2.5 (mid), px=52 -> X=5.5 (far).
	var img_at1: Image = await ctx.read_viewport(vp_at)
	var at_near := img_at1.get_pixel(8, 8).r
	var at_mid := img_at1.get_pixel(28, 8).r
	var at_far := img_at1.get_pixel(52, 8).r
	ctx.expect_true(
		"attenuation_closer_brighter",
		at_near > at_mid + 0.15 and at_mid > at_far + 0.05,
		"near=%.4f mid=%.4f far=%.4f" % [at_near, at_mid, at_far],
		"near > mid + 0.15 and mid > far + 0.05"
	)

	ol_at.omni_attenuation = 2.5
	var img_at2: Image = await ctx.read_viewport(vp_at)
	var at_mid_steep := img_at2.get_pixel(28, 8).r
	ctx.expect_true(
		"attenuation_exponent_darkens_mid",
		at_mid_steep < at_mid - 0.08,
		"att1.0=%.4f att2.5=%.4f" % [at_mid, at_mid_steep],
		"att2.5 < att1.0 - 0.08"
	)

	# 5. Distance fade on OmniLight3D.
	var vp_df: SubViewport = ctx.make_viewport(Vector2i(24, 24))
	ctx.add_world_env(vp_df, ctx.make_flat_env(Color.BLACK))
	var cam_df: Camera3D = ctx.make_ortho_camera(2.0, 2.0)
	vp_df.add_child(cam_df)

	var q_df := MeshInstance3D.new()
	q_df.mesh = ctx.make_quad_mesh(4.0, 4.0)
	q_df.material_override = ctx.make_diffuse_mat(Color.WHITE)
	vp_df.add_child(q_df)

	var ol_df := OmniLight3D.new()
	ol_df.position = Vector3(0.0, 0.0, 1.0)
	ol_df.omni_range = 6.0
	ol_df.omni_attenuation = 0.2
	ol_df.light_energy = 0.85
	ol_df.distance_fade_enabled = true
	ol_df.distance_fade_begin = 4.0
	ol_df.distance_fade_length = 4.0
	vp_df.add_child(ol_df)

	# Camera at z = 2.5 -> distance to light (z=1) is 1.5 (< 4.0 -> full brightness).
	cam_df.position = Vector3(0.0, 0.0, 2.5)
	var img_df_near: Image = await ctx.read_viewport(vp_df)
	var df_near := img_df_near.get_pixel(12, 12).r

	# Camera at z = 7.0 -> distance to light is 6.0 (halfway through fade [4..8]).
	cam_df.position = Vector3(0.0, 0.0, 7.0)
	var img_df_mid: Image = await ctx.read_viewport(vp_df)
	var df_mid := img_df_mid.get_pixel(12, 12).r

	# Camera at z = 13.0 -> distance to light is 12.0 (> 8.0 -> completely faded out).
	cam_df.position = Vector3(0.0, 0.0, 13.0)
	var img_df_far: Image = await ctx.read_viewport(vp_df)
	var df_far := img_df_far.get_pixel(12, 12)

	ctx.expect_true(
		"distance_fade_near_to_mid",
		df_near > 0.50 and df_mid < df_near - 0.12 and df_mid > 0.10,
		"near=%.4f mid=%.4f" % [df_near, df_mid],
		"near > 0.50, 0.10 < mid < near - 0.12"
	)
	ctx.expect_color_rgb("distance_fade_far_dark", df_far, Color.BLACK)
	return true


static func check_area_and_specular(ctx) -> bool:
	# Smooth floor plane lit at exact mirror reflection angle at screen center (48, 24).
	# Use an HDR 2D viewport so the narrow specular peak does not clip at 1.0.
	var vp: SubViewport = ctx.make_viewport(Vector2i(96, 48), {"use_hdr_2d": true})
	ctx.add_world_env(vp, ctx.make_flat_env(Color.BLACK))
	var cam: Camera3D = ctx.make_persp_camera(45.0, Vector3(0.0, 2.0, 4.0), Vector3.ZERO)
	vp.add_child(cam)

	var floor_mi := MeshInstance3D.new()
	var plane := PlaneMesh.new()
	plane.size = Vector2(12.0, 12.0)
	floor_mi.mesh = plane
	var mat := StandardMaterial3D.new()
	mat.albedo_color = Color(0.04, 0.04, 0.04, 1.0)
	mat.metallic = 0.0
	mat.roughness = 0.08
	mat.specular_mode = BaseMaterial3D.SPECULAR_SCHLICK_GGX
	floor_mi.material_override = mat
	vp.add_child(floor_mi)

	var dl := DirectionalLight3D.new()
	dl.light_color = Color.WHITE
	dl.light_energy = 2.0
	vp.add_child(dl)
	dl.look_at_from_position(Vector3(0.0, 2.0, -4.0), Vector3.ZERO, Vector3.UP)

	# 1. Smooth surface: strong highlight at mirror center, dark off-angle.
	var img_smooth: Image = await ctx.read_viewport(vp)
	ctx.expect_all_hdr_pixels_valid("specular_smooth_hdr_valid", img_smooth)
	var smooth_center := img_smooth.get_pixel(48, 24).r
	var smooth_side := img_smooth.get_pixel(10, 24).r
	var smooth_wing := img_smooth.get_pixel(34, 24).r
	ctx.expect_true(
		"smooth_highlight_at_mirror",
		smooth_center > 1.5 and smooth_side < 0.05,
		"center=%.4f side=%.4f" % [smooth_center, smooth_side],
		"center > 1.5 and side < 0.05"
	)

	# 2. Specular disabled: highlight vanishes.
	mat.specular_mode = BaseMaterial3D.SPECULAR_DISABLED
	var img_nospec: Image = await ctx.read_viewport(vp)
	ctx.expect_all_hdr_pixels_valid("specular_disabled_hdr_valid", img_nospec)
	var nospec_center := img_nospec.get_pixel(48, 24).r
	ctx.expect_true(
		"specular_disabled_no_highlight",
		nospec_center < 0.05 and nospec_center < smooth_center - 1.0,
		"nospec=%.4f smooth=%.4f" % [nospec_center, smooth_center],
		"< 0.05 and < smooth - 1.0"
	)

	# 3. Roughness spreads the highlight: lower peak at center, brighter in the wing.
	mat.specular_mode = BaseMaterial3D.SPECULAR_SCHLICK_GGX
	mat.roughness = 0.35
	var img_rough: Image = await ctx.read_viewport(vp)
	ctx.expect_all_hdr_pixels_valid("specular_rough_hdr_valid", img_rough)
	var rough_center := img_rough.get_pixel(48, 24).r
	var rough_wing := img_rough.get_pixel(34, 24).r
	ctx.expect_true(
		"roughness_lowers_peak",
		rough_center < smooth_center * 0.4,
		"rough_center=%.4f smooth_center=%.4f" % [rough_center, smooth_center],
		"< 0.4 * smooth_center"
	)
	ctx.expect_true(
		"roughness_spreads_wing",
		rough_wing > smooth_wing + 0.02,
		"rough_wing=%.4f smooth_wing=%.4f" % [rough_wing, smooth_wing],
		"> smooth_wing + 0.02"
	)
	return true
