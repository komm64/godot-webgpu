extends Node
## RenderingDevice texture format checks.
## Verifies that every texture format the driver reports as supported holds and
## returns the right values across upload, fetch, readback, render targets,
## storage writes, linear filtering, compressed blocks, depth attachments,
## mipmaps/array layers, and texture types.

const USAGE_SAMPLE_UPDATE := (
	RenderingDevice.TEXTURE_USAGE_SAMPLING_BIT
	| RenderingDevice.TEXTURE_USAGE_CAN_UPDATE_BIT
)
const USAGE_READBACK := (
	RenderingDevice.TEXTURE_USAGE_SAMPLING_BIT
	| RenderingDevice.TEXTURE_USAGE_CAN_UPDATE_BIT
	| RenderingDevice.TEXTURE_USAGE_CAN_COPY_FROM_BIT
)
const USAGE_COLOR_ATT := (
	RenderingDevice.TEXTURE_USAGE_COLOR_ATTACHMENT_BIT
	| RenderingDevice.TEXTURE_USAGE_CAN_COPY_FROM_BIT
)
const USAGE_STORAGE := (
	RenderingDevice.TEXTURE_USAGE_STORAGE_BIT
	| RenderingDevice.TEXTURE_USAGE_CAN_COPY_FROM_BIT
)
const USAGE_DEPTH_SAMPLED := (
	RenderingDevice.TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
	| RenderingDevice.TEXTURE_USAGE_SAMPLING_BIT
)

# Relative tolerance for exact linear formats (Vulkan allows <= 1.5 ULP on
# UNORM/SNORM conversion; 1e-6 covers float32 rounding with margin).
const EXACT_REL_TOL := 1e-6
# Absolute tolerance for sRGB formats. Vulkan allows up to 0.5 ULP in sRGB
# space (~0.0045 linear near 1.0); NVIDIA Vulkan's hardware LUT returns
# 127/128 = 0.9921875 for byte 254 vs exact 0.9911021 (diff 0.001085, just
# over 1/1024), so 1/512 covers both LUT and formula implementations.
const SRGB_TOL := 1.0 / 512.0
# Absolute tolerance for 5-bit and 6-bit packed UNORM formats (R5G6B5,
# R5G5B5A1, A1R5G5B5, ...): GPUs commonly expand 5/6-bit channels to 8-bit
# via bit replication before dividing by 255, differing from v/max by up to
# ~0.0023 (< 1/255). 4-bit UNORM expands identically (17*v/255 == v/15).
const PACKED_56_TOL := 1.0 / 255.0
# Absolute tolerance for linear filtering midpoint (hardware texture units
# commonly quantize filter weights to 8-bit fixed point).
const LINEAR_FILTER_TOL := 1.0 / 128.0
# Absolute tolerance for depth formats (1 step of D16_UNORM = 1/65535).
const DEPTH_TOL := 1.0 / 65535.0
# WebGPU stores 16-bit normalized render targets and storage images as half
# floats (11-bit significand). GPUs may truncate instead of rounding to nearest,
# so the error is up to 1/2048 on [-1, 1], plus one step of the 16-bit readback.
const WEB_NORM16_TOL := 1.0 / 2048.0 + 1.0 / 32767.0

var _rd: RenderingDevice
var _adapter_name := ""
var _resources: Array[RID] = []
var _failed_checks: Array[String] = []
var _current_name := ""
var _check_errors: Array[String] = []
var _check_skipped: Array[String] = []
var _check_skip_reason := ""
var _pending := 0
var _expected_count := 0
var _require_readback := true
var _check_done := false
var _formats: Array[Dictionary] = []


func _ready() -> void:
	if RenderingServer.get_rendering_device() == null:
		print("Texture format check: FAILED (no RenderingDevice)")
		if not OS.has_feature("web"):
			get_tree().quit(1)
		return

	_adapter_name = RenderingServer.get_video_adapter_name()
	_formats = _build_format_table()

	var checks: Array[Dictionary] = [
		{"name": "required", "fn": _check_required, "readback": false},
		{"name": "upload_and_fetch_float", "fn": _check_upload_and_fetch_float, "readback": true},
		{"name": "upload_and_fetch_uint", "fn": _check_upload_and_fetch_uint, "readback": true},
		{"name": "upload_and_fetch_sint", "fn": _check_upload_and_fetch_sint, "readback": true},
		{"name": "readback", "fn": _check_readback, "readback": true},
		{"name": "render_target", "fn": _check_render_target, "readback": true},
		{"name": "storage_write", "fn": _check_storage_write, "readback": true},
		{"name": "linear_filter", "fn": _check_linear_filter, "readback": true},
		{"name": "compressed", "fn": _check_compressed, "readback": true},
		{"name": "depth_formats", "fn": _check_depth_formats, "readback": true},
		{"name": "mips_and_layers", "fn": _check_mips_and_layers, "readback": true},
		{"name": "texture_types", "fn": _check_texture_types, "readback": true},
		{"name": "webgpu_texture_shapes", "fn": _check_webgpu_texture_shapes, "readback": false},
	]

	for check in checks:
		_current_name = check["name"]
		_check_errors = []
		_check_skipped = []
		_check_skip_reason = ""
		_pending = 0
		_expected_count = 0
		_require_readback = check["readback"]
		_check_done = false
		RenderingServer.call_on_render_thread(_run_check.bind(check["fn"]))
		while not _check_done:
			await RenderingServer.frame_post_draw
		RenderingServer.call_on_render_thread(_release_resources)
		await RenderingServer.frame_post_draw

	if _failed_checks.is_empty():
		print("Texture format check: passed")
	else:
		print("Texture format check: FAILED (%s)" % ", ".join(_failed_checks))

	if not OS.has_feature("web"):
		get_tree().quit(0 if _failed_checks.is_empty() else 1)


func _run_check(fn: Callable) -> void:
	_rd = RenderingServer.get_rendering_device()
	fn.call()
	if _check_skip_reason.is_empty() and _require_readback and _expected_count == 0 and _check_errors.is_empty():
		_fail_item("check", "no readback queued (all formats unsupported?)")
	if _pending == 0:
		call_deferred("_finish_check")


func _release_resources() -> void:
	_resources.reverse()
	for rid in _resources:
		if rid.is_valid():
			_rd.free_rid(rid)
	_resources.clear()


func _keep(rid: RID, label: String = "") -> RID:
	if rid.is_valid():
		_resources.append(rid)
	else:
		_fail_item(label if not label.is_empty() else "resource", "invalid RID returned")
	return rid


func _fail_item(label: String, detail: String) -> void:
	print("  FAIL [%s] %s: %s" % [_current_name, label, detail])
	if not _check_errors.has(label):
		_check_errors.append(label)


func _finish_check() -> void:
	if not _check_skip_reason.is_empty():
		print("skipped: %s: %s" % [_current_name, _check_skip_reason])
		_check_done = true
		return
	var skip_text := "none" if _check_skipped.is_empty() else ", ".join(_check_skipped)
	print("skipped formats (%s): %s" % [_current_name, skip_text])
	if _check_errors.is_empty():
		print("ok: ", _current_name)
	else:
		print("FAILED: %s: %s" % [_current_name, ", ".join(_check_errors)])
		_failed_checks.append(_current_name)
	_check_done = true


func _done_one() -> void:
	_pending -= 1
	if _pending == 0:
		call_deferred("_finish_check")


# ---------------------------------------------------------------------------
# Format table: uncompressed colour formats (UNORM, SNORM, SRGB, SFLOAT,
# UFLOAT, UINT, SINT, and packed/X-padded kinds).
# USCALED/SSCALED (vertex-only on desktop Vulkan), 64-bit formats (GLSL
# samplers only return 32-bit vec4/uvec4/ivec4), and YCbCr multi-planar
# formats (no sampler YCbCr conversion in RenderingDevice) are left out.
# ---------------------------------------------------------------------------

func _fmt_ch(id: RenderingDevice.DataFormat, fmt_name: String, bpt: int, kind: String,
		layout: String, order: Array[int], glsl_img: String = "") -> Dictionary:
	var can_blend := (kind == "unorm" or kind == "snorm" or kind == "srgb"
			or (kind == "sfloat" and layout == "ch16"))
	return {
		"id": id,
		"name": fmt_name,
		"bpt": bpt,
		"kind": kind,
		"layout": layout,
		"order": order,
		"glsl_img": glsl_img,
		"blendable": can_blend,
		"x_mask": 0,
	}


func _fmt_packed(id: RenderingDevice.DataFormat, fmt_name: String, bpt: int, kind: String,
		bits: Array[int], shifts: Array[int], glsl_img: String = "") -> Dictionary:
	var can_blend := (kind == "unorm" or kind == "snorm" or kind == "srgb")
	return {
		"id": id,
		"name": fmt_name,
		"bpt": bpt,
		"kind": kind,
		"layout": "packed",
		"bits": bits,
		"shifts": shifts,
		"glsl_img": glsl_img,
		"blendable": can_blend,
		"x_mask": 0,
	}


func _fmt_special(id: RenderingDevice.DataFormat, fmt_name: String, bpt: int, kind: String,
		layout: String, glsl_img: String = "", can_blend: bool = false,
		data_bits: int = 0, x_mask: int = 0, ch_count: int = 0) -> Dictionary:
	return {
		"id": id,
		"name": fmt_name,
		"bpt": bpt,
		"kind": kind,
		"layout": layout,
		"glsl_img": glsl_img,
		"blendable": can_blend,
		"data_bits": data_bits,
		"x_mask": x_mask,
		"ch_count": ch_count,
	}


func _build_format_table() -> Array[Dictionary]:
	var RD := RenderingDevice
	var t: Array[Dictionary] = []

	# Packed 8-bit and 16-bit UNORM formats.
	# Component order in Vulkan *_PACK* names is MSB to LSB of the host word.
	t.append(_fmt_packed(RD.DATA_FORMAT_R4G4_UNORM_PACK8, "R4G4_UNORM_PACK8", 1, "unorm", [4, 4, 0, 0], [4, 0, 0, 0]))
	t.append(_fmt_packed(RD.DATA_FORMAT_R4G4B4A4_UNORM_PACK16, "R4G4B4A4_UNORM_PACK16", 2, "unorm", [4, 4, 4, 4], [12, 8, 4, 0]))
	t.append(_fmt_packed(RD.DATA_FORMAT_B4G4R4A4_UNORM_PACK16, "B4G4R4A4_UNORM_PACK16", 2, "unorm", [4, 4, 4, 4], [4, 8, 12, 0]))
	t.append(_fmt_packed(RD.DATA_FORMAT_R5G6B5_UNORM_PACK16, "R5G6B5_UNORM_PACK16", 2, "unorm", [5, 6, 5, 0], [11, 5, 0, 0]))
	t.append(_fmt_packed(RD.DATA_FORMAT_B5G6R5_UNORM_PACK16, "B5G6R5_UNORM_PACK16", 2, "unorm", [5, 6, 5, 0], [0, 5, 11, 0]))
	t.append(_fmt_packed(RD.DATA_FORMAT_R5G5B5A1_UNORM_PACK16, "R5G5B5A1_UNORM_PACK16", 2, "unorm", [5, 5, 5, 1], [11, 6, 1, 0]))
	t.append(_fmt_packed(RD.DATA_FORMAT_B5G5R5A1_UNORM_PACK16, "B5G5R5A1_UNORM_PACK16", 2, "unorm", [5, 5, 5, 1], [1, 6, 11, 0]))
	t.append(_fmt_packed(RD.DATA_FORMAT_A1R5G5B5_UNORM_PACK16, "A1R5G5B5_UNORM_PACK16", 2, "unorm", [5, 5, 5, 1], [10, 5, 0, 15]))

	# 8-bit per channel formats.
	var o_r: Array[int] = [0]
	var o_rg: Array[int] = [0, 1]
	var o_rgb: Array[int] = [0, 1, 2]
	var o_bgr: Array[int] = [2, 1, 0]
	var o_rgba: Array[int] = [0, 1, 2, 3]
	var o_bgra: Array[int] = [2, 1, 0, 3]

	t.append(_fmt_ch(RD.DATA_FORMAT_R8_UNORM, "R8_UNORM", 1, "unorm", "ch8", o_r, "r8"))
	t.append(_fmt_ch(RD.DATA_FORMAT_R8_SNORM, "R8_SNORM", 1, "snorm", "ch8", o_r, "r8_snorm"))
	t.append(_fmt_ch(RD.DATA_FORMAT_R8_UINT, "R8_UINT", 1, "uint", "ch8", o_r, "r8ui"))
	t.append(_fmt_ch(RD.DATA_FORMAT_R8_SINT, "R8_SINT", 1, "sint", "ch8", o_r, "r8i"))
	t.append(_fmt_ch(RD.DATA_FORMAT_R8_SRGB, "R8_SRGB", 1, "srgb", "ch8", o_r))

	t.append(_fmt_ch(RD.DATA_FORMAT_R8G8_UNORM, "R8G8_UNORM", 2, "unorm", "ch8", o_rg, "rg8"))
	t.append(_fmt_ch(RD.DATA_FORMAT_R8G8_SNORM, "R8G8_SNORM", 2, "snorm", "ch8", o_rg, "rg8_snorm"))
	t.append(_fmt_ch(RD.DATA_FORMAT_R8G8_UINT, "R8G8_UINT", 2, "uint", "ch8", o_rg, "rg8ui"))
	t.append(_fmt_ch(RD.DATA_FORMAT_R8G8_SINT, "R8G8_SINT", 2, "sint", "ch8", o_rg, "rg8i"))
	t.append(_fmt_ch(RD.DATA_FORMAT_R8G8_SRGB, "R8G8_SRGB", 2, "srgb", "ch8", o_rg))

	t.append(_fmt_ch(RD.DATA_FORMAT_R8G8B8_UNORM, "R8G8B8_UNORM", 3, "unorm", "ch8", o_rgb))
	t.append(_fmt_ch(RD.DATA_FORMAT_R8G8B8_SNORM, "R8G8B8_SNORM", 3, "snorm", "ch8", o_rgb))
	t.append(_fmt_ch(RD.DATA_FORMAT_R8G8B8_UINT, "R8G8B8_UINT", 3, "uint", "ch8", o_rgb))
	t.append(_fmt_ch(RD.DATA_FORMAT_R8G8B8_SINT, "R8G8B8_SINT", 3, "sint", "ch8", o_rgb))
	t.append(_fmt_ch(RD.DATA_FORMAT_R8G8B8_SRGB, "R8G8B8_SRGB", 3, "srgb", "ch8", o_rgb))

	t.append(_fmt_ch(RD.DATA_FORMAT_B8G8R8_UNORM, "B8G8R8_UNORM", 3, "unorm", "ch8", o_bgr))
	t.append(_fmt_ch(RD.DATA_FORMAT_B8G8R8_SNORM, "B8G8R8_SNORM", 3, "snorm", "ch8", o_bgr))
	t.append(_fmt_ch(RD.DATA_FORMAT_B8G8R8_UINT, "B8G8R8_UINT", 3, "uint", "ch8", o_bgr))
	t.append(_fmt_ch(RD.DATA_FORMAT_B8G8R8_SINT, "B8G8R8_SINT", 3, "sint", "ch8", o_bgr))
	t.append(_fmt_ch(RD.DATA_FORMAT_B8G8R8_SRGB, "B8G8R8_SRGB", 3, "srgb", "ch8", o_bgr))

	t.append(_fmt_ch(RD.DATA_FORMAT_R8G8B8A8_UNORM, "R8G8B8A8_UNORM", 4, "unorm", "ch8", o_rgba, "rgba8"))
	t.append(_fmt_ch(RD.DATA_FORMAT_R8G8B8A8_SNORM, "R8G8B8A8_SNORM", 4, "snorm", "ch8", o_rgba, "rgba8_snorm"))
	t.append(_fmt_ch(RD.DATA_FORMAT_R8G8B8A8_UINT, "R8G8B8A8_UINT", 4, "uint", "ch8", o_rgba, "rgba8ui"))
	t.append(_fmt_ch(RD.DATA_FORMAT_R8G8B8A8_SINT, "R8G8B8A8_SINT", 4, "sint", "ch8", o_rgba, "rgba8i"))
	t.append(_fmt_ch(RD.DATA_FORMAT_R8G8B8A8_SRGB, "R8G8B8A8_SRGB", 4, "srgb", "ch8", o_rgba))

	t.append(_fmt_ch(RD.DATA_FORMAT_B8G8R8A8_UNORM, "B8G8R8A8_UNORM", 4, "unorm", "ch8", o_bgra))
	t.append(_fmt_ch(RD.DATA_FORMAT_B8G8R8A8_SNORM, "B8G8R8A8_SNORM", 4, "snorm", "ch8", o_bgra))
	t.append(_fmt_ch(RD.DATA_FORMAT_B8G8R8A8_UINT, "B8G8R8A8_UINT", 4, "uint", "ch8", o_bgra))
	t.append(_fmt_ch(RD.DATA_FORMAT_B8G8R8A8_SINT, "B8G8R8A8_SINT", 4, "sint", "ch8", o_bgra))
	t.append(_fmt_ch(RD.DATA_FORMAT_B8G8R8A8_SRGB, "B8G8R8A8_SRGB", 4, "srgb", "ch8", o_bgra))

	# A8B8G8R8_PACK32: 0xAABBGGRR in host word -> little-endian bytes R, G, B, A.
	t.append(_fmt_ch(RD.DATA_FORMAT_A8B8G8R8_UNORM_PACK32, "A8B8G8R8_UNORM_PACK32", 4, "unorm", "ch8", o_rgba))
	t.append(_fmt_ch(RD.DATA_FORMAT_A8B8G8R8_SNORM_PACK32, "A8B8G8R8_SNORM_PACK32", 4, "snorm", "ch8", o_rgba))
	t.append(_fmt_ch(RD.DATA_FORMAT_A8B8G8R8_UINT_PACK32, "A8B8G8R8_UINT_PACK32", 4, "uint", "ch8", o_rgba))
	t.append(_fmt_ch(RD.DATA_FORMAT_A8B8G8R8_SINT_PACK32, "A8B8G8R8_SINT_PACK32", 4, "sint", "ch8", o_rgba))
	t.append(_fmt_ch(RD.DATA_FORMAT_A8B8G8R8_SRGB_PACK32, "A8B8G8R8_SRGB_PACK32", 4, "srgb", "ch8", o_rgba))

	# Packed 32-bit 2/10/10/10 formats.
	t.append(_fmt_packed(RD.DATA_FORMAT_A2R10G10B10_UNORM_PACK32, "A2R10G10B10_UNORM_PACK32", 4, "unorm", [10, 10, 10, 2], [20, 10, 0, 30]))
	t.append(_fmt_packed(RD.DATA_FORMAT_A2R10G10B10_SNORM_PACK32, "A2R10G10B10_SNORM_PACK32", 4, "snorm", [10, 10, 10, 2], [20, 10, 0, 30]))
	t.append(_fmt_packed(RD.DATA_FORMAT_A2R10G10B10_UINT_PACK32, "A2R10G10B10_UINT_PACK32", 4, "uint", [10, 10, 10, 2], [20, 10, 0, 30]))
	t.append(_fmt_packed(RD.DATA_FORMAT_A2R10G10B10_SINT_PACK32, "A2R10G10B10_SINT_PACK32", 4, "sint", [10, 10, 10, 2], [20, 10, 0, 30]))

	t.append(_fmt_packed(RD.DATA_FORMAT_A2B10G10R10_UNORM_PACK32, "A2B10G10R10_UNORM_PACK32", 4, "unorm", [10, 10, 10, 2], [0, 10, 20, 30], "rgb10_a2"))
	t.append(_fmt_packed(RD.DATA_FORMAT_A2B10G10R10_SNORM_PACK32, "A2B10G10R10_SNORM_PACK32", 4, "snorm", [10, 10, 10, 2], [0, 10, 20, 30]))
	t.append(_fmt_packed(RD.DATA_FORMAT_A2B10G10R10_UINT_PACK32, "A2B10G10R10_UINT_PACK32", 4, "uint", [10, 10, 10, 2], [0, 10, 20, 30], "rgb10_a2ui"))
	t.append(_fmt_packed(RD.DATA_FORMAT_A2B10G10R10_SINT_PACK32, "A2B10G10R10_SINT_PACK32", 4, "sint", [10, 10, 10, 2], [0, 10, 20, 30]))

	# 16-bit per channel formats.
	t.append(_fmt_ch(RD.DATA_FORMAT_R16_UNORM, "R16_UNORM", 2, "unorm", "ch16", o_r, "r16"))
	t.append(_fmt_ch(RD.DATA_FORMAT_R16_SNORM, "R16_SNORM", 2, "snorm", "ch16", o_r, "r16_snorm"))
	t.append(_fmt_ch(RD.DATA_FORMAT_R16_UINT, "R16_UINT", 2, "uint", "ch16", o_r, "r16ui"))
	t.append(_fmt_ch(RD.DATA_FORMAT_R16_SINT, "R16_SINT", 2, "sint", "ch16", o_r, "r16i"))
	t.append(_fmt_ch(RD.DATA_FORMAT_R16_SFLOAT, "R16_SFLOAT", 2, "sfloat", "ch16", o_r, "r16f"))

	t.append(_fmt_ch(RD.DATA_FORMAT_R16G16_UNORM, "R16G16_UNORM", 4, "unorm", "ch16", o_rg, "rg16"))
	t.append(_fmt_ch(RD.DATA_FORMAT_R16G16_SNORM, "R16G16_SNORM", 4, "snorm", "ch16", o_rg, "rg16_snorm"))
	t.append(_fmt_ch(RD.DATA_FORMAT_R16G16_UINT, "R16G16_UINT", 4, "uint", "ch16", o_rg, "rg16ui"))
	t.append(_fmt_ch(RD.DATA_FORMAT_R16G16_SINT, "R16G16_SINT", 4, "sint", "ch16", o_rg, "rg16i"))
	t.append(_fmt_ch(RD.DATA_FORMAT_R16G16_SFLOAT, "R16G16_SFLOAT", 4, "sfloat", "ch16", o_rg, "rg16f"))

	t.append(_fmt_ch(RD.DATA_FORMAT_R16G16B16_UNORM, "R16G16B16_UNORM", 6, "unorm", "ch16", o_rgb))
	t.append(_fmt_ch(RD.DATA_FORMAT_R16G16B16_SNORM, "R16G16B16_SNORM", 6, "snorm", "ch16", o_rgb))
	t.append(_fmt_ch(RD.DATA_FORMAT_R16G16B16_UINT, "R16G16B16_UINT", 6, "uint", "ch16", o_rgb))
	t.append(_fmt_ch(RD.DATA_FORMAT_R16G16B16_SINT, "R16G16B16_SINT", 6, "sint", "ch16", o_rgb))
	t.append(_fmt_ch(RD.DATA_FORMAT_R16G16B16_SFLOAT, "R16G16B16_SFLOAT", 6, "sfloat", "ch16", o_rgb))

	t.append(_fmt_ch(RD.DATA_FORMAT_R16G16B16A16_UNORM, "R16G16B16A16_UNORM", 8, "unorm", "ch16", o_rgba, "rgba16"))
	t.append(_fmt_ch(RD.DATA_FORMAT_R16G16B16A16_SNORM, "R16G16B16A16_SNORM", 8, "snorm", "ch16", o_rgba, "rgba16_snorm"))
	t.append(_fmt_ch(RD.DATA_FORMAT_R16G16B16A16_UINT, "R16G16B16A16_UINT", 8, "uint", "ch16", o_rgba, "rgba16ui"))
	t.append(_fmt_ch(RD.DATA_FORMAT_R16G16B16A16_SINT, "R16G16B16A16_SINT", 8, "sint", "ch16", o_rgba, "rgba16i"))
	t.append(_fmt_ch(RD.DATA_FORMAT_R16G16B16A16_SFLOAT, "R16G16B16A16_SFLOAT", 8, "sfloat", "ch16", o_rgba, "rgba16f"))

	# 32-bit per channel formats.
	t.append(_fmt_ch(RD.DATA_FORMAT_R32_UINT, "R32_UINT", 4, "uint", "ch32", o_r, "r32ui"))
	t.append(_fmt_ch(RD.DATA_FORMAT_R32_SINT, "R32_SINT", 4, "sint", "ch32", o_r, "r32i"))
	t.append(_fmt_ch(RD.DATA_FORMAT_R32_SFLOAT, "R32_SFLOAT", 4, "sfloat", "ch32", o_r, "r32f"))

	t.append(_fmt_ch(RD.DATA_FORMAT_R32G32_UINT, "R32G32_UINT", 8, "uint", "ch32", o_rg, "rg32ui"))
	t.append(_fmt_ch(RD.DATA_FORMAT_R32G32_SINT, "R32G32_SINT", 8, "sint", "ch32", o_rg, "rg32i"))
	t.append(_fmt_ch(RD.DATA_FORMAT_R32G32_SFLOAT, "R32G32_SFLOAT", 8, "sfloat", "ch32", o_rg, "rg32f"))

	t.append(_fmt_ch(RD.DATA_FORMAT_R32G32B32_UINT, "R32G32B32_UINT", 12, "uint", "ch32", o_rgb))
	t.append(_fmt_ch(RD.DATA_FORMAT_R32G32B32_SINT, "R32G32B32_SINT", 12, "sint", "ch32", o_rgb))
	t.append(_fmt_ch(RD.DATA_FORMAT_R32G32B32_SFLOAT, "R32G32B32_SFLOAT", 12, "sfloat", "ch32", o_rgb))

	t.append(_fmt_ch(RD.DATA_FORMAT_R32G32B32A32_UINT, "R32G32B32A32_UINT", 16, "uint", "ch32", o_rgba, "rgba32ui"))
	t.append(_fmt_ch(RD.DATA_FORMAT_R32G32B32A32_SINT, "R32G32B32A32_SINT", 16, "sint", "ch32", o_rgba, "rgba32i"))
	t.append(_fmt_ch(RD.DATA_FORMAT_R32G32B32A32_SFLOAT, "R32G32B32A32_SFLOAT", 16, "sfloat", "ch32", o_rgba, "rgba32f"))

	# Packed 32-bit unsigned float formats.
	t.append(_fmt_special(RD.DATA_FORMAT_B10G11R11_UFLOAT_PACK32, "B10G11R11_UFLOAT_PACK32", 4, "ufloat", "b10g11r11", "r11f_g11f_b10f", true))
	t.append(_fmt_special(RD.DATA_FORMAT_E5B9G9R9_UFLOAT_PACK32, "E5B9G9R9_UFLOAT_PACK32", 4, "ufloat", "e5b9g9r9", "", false))

	# 10-bit and 12-bit UNORM formats padded with unused X bits in a 16-bit word.
	# Multi-channel R10X6G10X6 / R10X6G10X6B10X6A10X6 and R12X4G12X4 /
	# R12X4G12X4B12X4A12X4 are left out because stock Godot 4.7.2 returns 2
	# bytes/texel for all of them in get_image_format_pixel_size, rejecting
	# valid 4- and 8-byte/texel uploads.
	t.append(_fmt_special(RD.DATA_FORMAT_R10X6_UNORM_PACK16, "R10X6_UNORM_PACK16", 2, "unorm", "xpad16", "", true, 10, 0xFFC0, 1))
	t.append(_fmt_special(RD.DATA_FORMAT_R12X4_UNORM_PACK16, "R12X4_UNORM_PACK16", 2, "unorm", "xpad16", "", true, 12, 0xFFF0, 1))

	return t


func _is_float_kind(kind: String) -> bool:
	return kind != "uint" and kind != "sint"


# ---------------------------------------------------------------------------
# GDScript decoders and encoders
# ---------------------------------------------------------------------------

func _sign_extend(val: int, bit_width: int) -> int:
	var mask := (1 << bit_width) - 1
	var v := val & mask
	var sign_bit := 1 << (bit_width - 1)
	return v - (1 << bit_width) if (v & sign_bit) != 0 else v


func _srgb_to_linear(c: float) -> float:
	if c <= 0.04045:
		return c / 12.92
	return pow((c + 0.055) / 1.055, 2.4)


func _decode_f16(bits: int) -> float:
	var sign_bit := (bits >> 15) & 1
	var exp_bits := (bits >> 10) & 0x1F
	var mant := bits & 0x3FF
	var val := 0.0
	if exp_bits == 0:
		val = (float(mant) / 1024.0) * pow(2.0, -14.0)
	elif exp_bits == 31:
		val = INF if mant == 0 else NAN
	else:
		val = (1.0 + float(mant) / 1024.0) * pow(2.0, float(exp_bits - 15))
	return -val if sign_bit != 0 else val


func _encode_f16(val: float) -> int:
	var tmp := PackedByteArray()
	tmp.resize(4)
	tmp.encode_float(0, val)
	var u := tmp.decode_u32(0)
	var sign_bit := (u >> 31) & 1
	var exp32 := (u >> 23) & 0xFF
	var mant32 := u & 0x7FFFFF
	if exp32 == 0:
		return sign_bit << 15
	var exp16 := exp32 - 127 + 15
	if exp16 <= 0:
		return sign_bit << 15
	if exp16 >= 31:
		return (sign_bit << 15) | (30 << 10) | 0x3FF
	return (sign_bit << 15) | (exp16 << 10) | (mant32 >> 13)


func _decode_ufloat(bits: int, mant_bits: int) -> float:
	var exp_bits := (bits >> mant_bits) & 0x1F
	var mant := bits & ((1 << mant_bits) - 1)
	var denom := float(1 << mant_bits)
	if exp_bits == 0:
		return (float(mant) / denom) * pow(2.0, -14.0)
	return (1.0 + float(mant) / denom) * pow(2.0, float(exp_bits - 15))


func _decode_texel_float(fmt: Dictionary, data: PackedByteArray, texel_idx: int) -> Array[float]:
	var out: Array[float] = [0.0, 0.0, 0.0, 1.0]
	var off: int = texel_idx * fmt["bpt"]
	var layout: String = fmt["layout"]
	var kind: String = fmt["kind"]

	if layout == "ch8" or layout == "ch16" or layout == "ch32":
		var order: Array[int] = fmt["order"]
		var elem_bytes := 1 if layout == "ch8" else (2 if layout == "ch16" else 4)
		for i in order.size():
			var ch := order[i]
			var eoff := off + i * elem_bytes
			if kind == "unorm":
				var raw := data[eoff] if elem_bytes == 1 else data.decode_u16(eoff)
				var max_v := 255.0 if elem_bytes == 1 else 65535.0
				out[ch] = float(raw) / max_v
			elif kind == "srgb":
				var raw := float(data[eoff]) / 255.0
				out[ch] = raw if ch == 3 else _srgb_to_linear(raw)
			elif kind == "snorm":
				var raw := _sign_extend(data[eoff], 8) if elem_bytes == 1 else _sign_extend(data.decode_u16(eoff), 16)
				var max_v := 127.0 if elem_bytes == 1 else 32767.0
				out[ch] = maxf(float(raw) / max_v, -1.0)
			elif kind == "sfloat":
				out[ch] = _decode_f16(data.decode_u16(eoff)) if elem_bytes == 2 else data.decode_float(eoff)
	elif layout == "packed":
		var bpt: int = fmt["bpt"]
		var word := data[off] if bpt == 1 else (data.decode_u16(off) if bpt == 2 else data.decode_u32(off))
		var bits: Array[int] = fmt["bits"]
		var shifts: Array[int] = fmt["shifts"]
		for ch in 4:
			var bw := bits[ch]
			if bw == 0:
				continue
			var raw := (word >> shifts[ch]) & ((1 << bw) - 1)
			if kind == "unorm":
				out[ch] = float(raw) / float((1 << bw) - 1)
			elif kind == "snorm":
				var sv := _sign_extend(raw, bw)
				out[ch] = maxf(float(sv) / float((1 << (bw - 1)) - 1), -1.0)
	elif layout == "b10g11r11":
		var word := data.decode_u32(off)
		out[0] = _decode_ufloat(word & 0x7FF, 6)
		out[1] = _decode_ufloat((word >> 11) & 0x7FF, 6)
		out[2] = _decode_ufloat((word >> 22) & 0x3FF, 5)
		out[3] = 1.0
	elif layout == "e5b9g9r9":
		var word := data.decode_u32(off)
		var r := word & 0x1FF
		var g := (word >> 9) & 0x1FF
		var b := (word >> 18) & 0x1FF
		var e := (word >> 27) & 0x1F
		var scale := pow(2.0, float(e - 24))
		out[0] = float(r) * scale
		out[1] = float(g) * scale
		out[2] = float(b) * scale
		out[3] = 1.0
	elif layout == "xpad16":
		# Per Vulkan spec, R10X6 / R12X4 UNORM normalize the 16-bit container
		# (with the low X padding bits treated as 0) by 65535.0, not (1<<bits)-1.
		var x_mask: int = fmt["x_mask"]
		var ch_count: int = fmt["ch_count"]
		for ch in ch_count:
			var raw := data.decode_u16(off + ch * 2) & x_mask
			out[ch] = float(raw) / 65535.0

	return out


func _decode_texel_int(fmt: Dictionary, data: PackedByteArray, texel_idx: int) -> Array[int]:
	var out: Array[int] = [0, 0, 0, 1]
	var off: int = texel_idx * fmt["bpt"]
	var layout: String = fmt["layout"]
	var is_signed: bool = (fmt["kind"] == "sint")

	if layout == "ch8" or layout == "ch16" or layout == "ch32":
		var order: Array[int] = fmt["order"]
		var elem_bytes := 1 if layout == "ch8" else (2 if layout == "ch16" else 4)
		for i in order.size():
			var ch := order[i]
			var eoff := off + i * elem_bytes
			if elem_bytes == 1:
				out[ch] = _sign_extend(data[eoff], 8) if is_signed else data[eoff]
			elif elem_bytes == 2:
				out[ch] = _sign_extend(data.decode_u16(eoff), 16) if is_signed else data.decode_u16(eoff)
			else:
				out[ch] = data.decode_s32(eoff) if is_signed else data.decode_u32(eoff)
	elif layout == "packed":
		var word := data.decode_u32(off)
		var bits: Array[int] = fmt["bits"]
		var shifts: Array[int] = fmt["shifts"]
		for ch in 4:
			var bw := bits[ch]
			if bw == 0:
				continue
			var raw := (word >> shifts[ch]) & ((1 << bw) - 1)
			out[ch] = _sign_extend(raw, bw) if is_signed else raw

	return out


func _channel_bit_widths(fmt: Dictionary) -> Array[int]:
	var layout: String = fmt["layout"]
	if layout == "packed":
		return fmt["bits"]
	if layout == "ch8" or layout == "ch16" or layout == "ch32":
		var bw := 8 if layout == "ch8" else (16 if layout == "ch16" else 32)
		var res: Array[int] = [0, 0, 0, 0]
		for ch in fmt["order"]:
			res[ch] = bw
		return res
	if layout == "b10g11r11":
		return [11, 11, 10, 0]
	if layout == "e5b9g9r9":
		return [9, 9, 9, 0]
	if layout == "xpad16":
		var res: Array[int] = [0, 0, 0, 0]
		for ch in fmt["ch_count"]:
			res[ch] = fmt["data_bits"]
		return res
	return [0, 0, 0, 0]


func _unorm_sample_values(bw: int, idx: int, ch: int) -> int:
	var max_v := (1 << bw) - 1
	if bw == 1:
		return (idx + ch) & 1
	var table: Array[int] = [
		0,
		max_v,
		1,
		max_v - 1,
		max_v / 2,
		max_v / 3,
		(max_v * 2) / 3,
		max_v / 4,
		(max_v * 3) / 4,
		max_v / 5,
		(max_v * 2) / 5,
		(max_v * 3) / 5,
		(max_v * 4) / 5,
		max_v / 7,
		(max_v * 5) / 7,
		(max_v * 6) / 7,
	]
	return table[(idx + ch * 3) % table.size()]


func _snorm_sample_values(bw: int, idx: int, ch: int) -> int:
	var max_v := (1 << (bw - 1)) - 1
	var min_v := -(1 << (bw - 1))
	if bw == 2:
		var t2: Array[int] = [0, 1, -1, -2]
		return t2[(idx + ch) & 3]
	var table: Array[int] = [
		0,
		max_v,
		-max_v,
		min_v,
		1,
		-1,
		max_v / 2,
		-max_v / 2,
		max_v / 3,
		-max_v / 3,
		(max_v * 2) / 3,
		-(max_v * 2) / 3,
		max_v / 4,
		-max_v / 4,
		(max_v * 3) / 4,
		-(max_v * 3) / 4,
	]
	return table[(idx + ch * 3) % table.size()]


func _uint_sample_values(bw: int, idx: int, ch: int) -> int:
	var max_v := (1 << bw) - 1 if bw < 32 else 0xFFFFFFFF
	var table: Array[int] = [
		0,
		max_v,
		1,
		max_v - 1,
		max_v >> 1,
		(max_v >> 1) + 1,
		max_v >> 2,
		(max_v >> 2) * 3,
		max_v / 3,
		(max_v / 3) * 2,
		max_v / 5,
		(max_v / 5) * 4,
		max_v / 7,
		(max_v / 7) * 5,
		2 if max_v >= 2 else max_v,
		max_v - 2 if max_v >= 2 else 0,
	]
	return table[(idx + ch * 3) % table.size()]


func _sint_sample_values(bw: int, idx: int, ch: int) -> int:
	var max_v := (1 << (bw - 1)) - 1
	var min_v := -(1 << (bw - 1))
	if bw == 2:
		var t2: Array[int] = [0, 1, -1, -2]
		return t2[(idx + ch) & 3]
	var table: Array[int] = [
		0,
		max_v,
		min_v,
		-max_v,
		1,
		-1,
		max_v - 1,
		min_v + 1,
		max_v / 2,
		min_v / 2,
		max_v / 3,
		min_v / 3,
		(max_v / 3) * 2,
		(min_v / 3) * 2,
		max_v / 5,
		min_v / 5,
	]
	return table[(idx + ch * 3) % table.size()]


func _f16_sample_values(idx: int, ch: int) -> float:
	# Exact binary16 normal values: zero, +/-1, fractions, smallest normal 2^-14, big +/-65504.
	var table: Array[float] = [
		0.0, 1.0, -1.0, 0.5,
		-0.25, 2.5, -3.75, pow(2.0, -14.0),
		-pow(2.0, -14.0), 65504.0, -65504.0, 1024.0,
		-512.0, 0.125, -0.0625, 16384.0,
	]
	return table[(idx + ch * 3) % table.size()]


func _f32_sample_values(idx: int, ch: int) -> float:
	# Exact binary32 normal values: zero, +/-1, fractions, small 2^-20, big +/-1048576.
	var table: Array[float] = [
		0.0, 1.0, -1.0, 0.5,
		-0.25, 2.5, -3.75, pow(2.0, -20.0),
		-pow(2.0, -20.0), 1048576.0, -1048576.0, 12345.5,
		-54321.25, 0.00390625, -0.001953125, 65536.0,
	]
	return table[(idx + ch * 3) % table.size()]


func _make_texels_4x4(fmt: Dictionary) -> PackedByteArray:
	var bpt: int = fmt["bpt"]
	var out := PackedByteArray()
	out.resize(16 * bpt)
	out.fill(0)
	var layout: String = fmt["layout"]
	var kind: String = fmt["kind"]

	for idx in 16:
		var off := idx * bpt
		if layout == "ch8" or layout == "ch16" or layout == "ch32":
			var order: Array[int] = fmt["order"]
			var elem_bytes := 1 if layout == "ch8" else (2 if layout == "ch16" else 4)
			var bw := elem_bytes * 8
			for i in order.size():
				var ch := order[i]
				var eoff := off + i * elem_bytes
				if kind == "unorm" or kind == "srgb":
					var v := _unorm_sample_values(bw, idx, ch)
					if elem_bytes == 1:
						out[eoff] = v
					else:
						out.encode_u16(eoff, v)
				elif kind == "snorm":
					var v := _snorm_sample_values(bw, idx, ch)
					if elem_bytes == 1:
						out[eoff] = v & 0xFF
					else:
						out.encode_u16(eoff, v & 0xFFFF)
				elif kind == "uint":
					var v := _uint_sample_values(bw, idx, ch)
					if elem_bytes == 1:
						out[eoff] = v
					elif elem_bytes == 2:
						out.encode_u16(eoff, v)
					else:
						out.encode_u32(eoff, v)
				elif kind == "sint":
					var v := _sint_sample_values(bw, idx, ch)
					if elem_bytes == 1:
						out[eoff] = v & 0xFF
					elif elem_bytes == 2:
						out.encode_u16(eoff, v & 0xFFFF)
					else:
						out.encode_s32(eoff, v)
				elif kind == "sfloat":
					if elem_bytes == 2:
						out.encode_u16(eoff, _encode_f16(_f16_sample_values(idx, ch)))
					else:
						out.encode_float(eoff, _f32_sample_values(idx, ch))
		elif layout == "packed":
			var bits: Array[int] = fmt["bits"]
			var shifts: Array[int] = fmt["shifts"]
			var word := 0
			for ch in 4:
				var bw := bits[ch]
				if bw == 0:
					continue
				var v := 0
				if kind == "unorm":
					v = _unorm_sample_values(bw, idx, ch)
				elif kind == "snorm":
					v = _snorm_sample_values(bw, idx, ch) & ((1 << bw) - 1)
				elif kind == "uint":
					v = _uint_sample_values(bw, idx, ch) & ((1 << bw) - 1)
				elif kind == "sint":
					v = _sint_sample_values(bw, idx, ch) & ((1 << bw) - 1)
				word |= (v & ((1 << bw) - 1)) << shifts[ch]
			if bpt == 1:
				out[off] = word & 0xFF
			elif bpt == 2:
				out.encode_u16(off, word & 0xFFFF)
			else:
				out.encode_u32(off, word & 0xFFFFFFFF)
		elif layout == "b10g11r11":
			# 5-bit exponent (1..30, avoiding 31=Inf/NaN) + 6/6/5-bit mantissa.
			var exps: Array[int] = [0, 1, 13, 14, 15, 16, 17, 19, 21, 24, 27, 30, 15, 16, 12, 29]
			var r_e := exps[idx]
			var g_e := exps[(idx + 5) % 16]
			var b_e := exps[(idx + 10) % 16]
			var r_m := 0 if r_e == 0 else ((idx * 13 + 7) & 63)
			var g_m := 0 if g_e == 0 else ((idx * 19 + 11) & 63)
			var b_m := 0 if b_e == 0 else ((idx * 7 + 5) & 31)
			if r_e == 30:
				r_m = 63
			if g_e == 30:
				g_m = 63
			if b_e == 30:
				b_m = 31
			var word := ((r_e << 6) | r_m) | (((g_e << 6) | g_m) << 11) | (((b_e << 5) | b_m) << 22)
			out.encode_u32(off, word)
		elif layout == "e5b9g9r9":
			# Shared 5-bit exponent (0..31) with 9-bit R, G, B mantissas.
			var shared_exps: Array[int] = [0, 10, 15, 18, 20, 22, 24, 25, 26, 27, 28, 29, 30, 31, 12, 24]
			var e := shared_exps[idx]
			var r := 0 if idx == 0 else (511 if idx == 13 else ((idx * 37 + 19) & 511))
			var g := 0 if idx == 0 else (400 if idx == 13 else ((idx * 71 + 103) & 511))
			var b := 0 if idx == 0 else (256 if idx == 13 else ((idx * 113 + 211) & 511))
			var word := r | (g << 9) | (b << 18) | (e << 27)
			out.encode_u32(off, word)
		elif layout == "xpad16":
			var data_bits: int = fmt["data_bits"]
			var pad_bits := 16 - data_bits
			var ch_count: int = fmt["ch_count"]
			for ch in ch_count:
				var v := _unorm_sample_values(data_bits, idx, ch)
				# Put zero in the unused X padding bits.
				out.encode_u16(off + ch * 2, v << pad_bits)

	return out


func _make_texels_2x1_linear(fmt: Dictionary) -> PackedByteArray:
	# Moderate in-range values for 2x1 linear filtering midpoint check.
	var bpt: int = fmt["bpt"]
	var out := PackedByteArray()
	out.resize(2 * bpt)
	out.fill(0)
	var layout: String = fmt["layout"]
	var kind: String = fmt["kind"]

	for idx in 2:
		var off := idx * bpt
		if layout == "ch8" or layout == "ch16" or layout == "ch32":
			var order: Array[int] = fmt["order"]
			var elem_bytes := 1 if layout == "ch8" else (2 if layout == "ch16" else 4)
			var bw := elem_bytes * 8
			for i in order.size():
				var ch := order[i]
				var eoff := off + i * elem_bytes
				if kind == "unorm" or kind == "srgb":
					var max_v := (1 << bw) - 1
					var frac := (0.15 + ch * 0.2) if idx == 0 else (0.85 - ch * 0.15)
					var v := clampi(roundi(frac * max_v), 0, max_v)
					if elem_bytes == 1:
						out[eoff] = v
					else:
						out.encode_u16(eoff, v)
				elif kind == "snorm":
					var max_v := (1 << (bw - 1)) - 1
					var frac := (-0.75 + ch * 0.25) if idx == 0 else (0.75 - ch * 0.2)
					var v := clampi(roundi(frac * max_v), -max_v, max_v)
					if elem_bytes == 1:
						out[eoff] = v & 0xFF
					else:
						out.encode_u16(eoff, v & 0xFFFF)
				elif kind == "sfloat":
					var f0: Array[float] = [-0.5, 0.25, 1.5, -1.0]
					var f1: Array[float] = [1.5, -0.75, 0.5, 2.0]
					var fv := f0[ch] if idx == 0 else f1[ch]
					if elem_bytes == 2:
						out.encode_u16(eoff, _encode_f16(fv))
					else:
						out.encode_float(eoff, fv)
		elif layout == "packed":
			var bits: Array[int] = fmt["bits"]
			var shifts: Array[int] = fmt["shifts"]
			var word := 0
			for ch in 4:
				var bw := bits[ch]
				if bw == 0:
					continue
				var v := 0
				if kind == "unorm":
					var max_v := (1 << bw) - 1
					if bw == 1:
						v = idx
					else:
						var frac := (0.2 + ch * 0.15) if idx == 0 else (0.8 - ch * 0.15)
						v = clampi(roundi(frac * max_v), 0, max_v)
				elif kind == "snorm":
					var max_v := (1 << (bw - 1)) - 1
					if bw == 2:
						v = (-1 if idx == 0 else 1) & 3
					else:
						var frac := (-0.6 + ch * 0.2) if idx == 0 else (0.6 - ch * 0.15)
						v = clampi(roundi(frac * max_v), -max_v, max_v) & ((1 << bw) - 1)
				word |= (v & ((1 << bw) - 1)) << shifts[ch]
			if bpt == 1:
				out[off] = word & 0xFF
			elif bpt == 2:
				out.encode_u16(off, word & 0xFFFF)
			else:
				out.encode_u32(off, word & 0xFFFFFFFF)
		elif layout == "b10g11r11":
			# Exact moderate floats: texel 0 = (0.25, 1.0, 2.0), texel 1 = (1.75, 0.5, 0.25).
			var w0 := ((13 << 6) | 0) | (((15 << 6) | 0) << 11) | (((16 << 5) | 0) << 22)
			var w1 := ((15 << 6) | 48) | (((14 << 6) | 0) << 11) | (((13 << 5) | 0) << 22)
			out.encode_u32(off, w0 if idx == 0 else w1)
		elif layout == "e5b9g9r9":
			# Shared exponent E=16 (scale 2^-8): texel 0 = (64, 128, 256)/256, texel 1 = (320, 256, 64)/256.
			var w0 := 64 | (128 << 9) | (256 << 18) | (16 << 27)
			var w1 := 320 | (256 << 9) | (64 << 18) | (16 << 27)
			out.encode_u32(off, w0 if idx == 0 else w1)
		elif layout == "xpad16":
			var data_bits: int = fmt["data_bits"]
			var pad_bits := 16 - data_bits
			var max_v := (1 << data_bits) - 1
			var ch_count: int = fmt["ch_count"]
			for ch in ch_count:
				var frac := (0.2 + ch * 0.15) if idx == 0 else (0.8 - ch * 0.15)
				var v := clampi(roundi(frac * max_v), 0, max_v)
				out.encode_u16(off + ch * 2, v << pad_bits)

	return out


# ---------------------------------------------------------------------------
# RenderingDevice helpers
# ---------------------------------------------------------------------------

func _load_shader_version(path: String, version: StringName = &"") -> RID:
	var file := load(path) as RDShaderFile
	if file == null:
		_fail_item(path, "missing imported RDShaderFile")
		return RID()
	var spirv := file.get_spirv(version)
	if spirv == null:
		_fail_item(path + ":" + String(version), "null SPIR-V")
		return RID()
	if not spirv.compile_error_compute.is_empty():
		_fail_item(path + ":" + String(version), "compute compile error: " + spirv.compile_error_compute)
		return RID()
	if not spirv.compile_error_vertex.is_empty():
		_fail_item(path + ":" + String(version), "vertex compile error: " + spirv.compile_error_vertex)
		return RID()
	if not spirv.compile_error_fragment.is_empty():
		_fail_item(path + ":" + String(version), "fragment compile error: " + spirv.compile_error_fragment)
		return RID()
	return _keep(_rd.shader_create_from_spirv(spirv), path + ":" + String(version))


func _make_sampler(linear: bool) -> RID:
	var state := RDSamplerState.new()
	var filt := RenderingDevice.SAMPLER_FILTER_LINEAR if linear else RenderingDevice.SAMPLER_FILTER_NEAREST
	state.mag_filter = filt
	state.min_filter = filt
	state.mip_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	state.repeat_u = RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE
	state.repeat_v = RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE
	state.repeat_w = RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE
	state.min_lod = 0.0
	state.max_lod = 16.0
	return _keep(_rd.sampler_create(state), "sampler")


func _make_tex_2d(w: int, h: int, fmt_id: RenderingDevice.DataFormat, usage: int,
		data: Array[PackedByteArray] = [], label: String = "") -> RID:
	var tf := RDTextureFormat.new()
	tf.width = w
	tf.height = h
	tf.format = fmt_id
	tf.usage_bits = usage
	return _keep(_rd.texture_create(tf, RDTextureView.new(), data), label)


func _u_sampler_tex(binding: int, sampler: RID, tex: RID) -> RDUniform:
	var u := RDUniform.new()
	u.uniform_type = RenderingDevice.UNIFORM_TYPE_SAMPLER_WITH_TEXTURE
	u.binding = binding
	u.add_id(sampler)
	u.add_id(tex)
	return u


func _u_storage_buf(binding: int, buf: RID) -> RDUniform:
	var u := RDUniform.new()
	u.uniform_type = RenderingDevice.UNIFORM_TYPE_STORAGE_BUFFER
	u.binding = binding
	u.add_id(buf)
	return u


func _u_image(binding: int, tex: RID) -> RDUniform:
	var u := RDUniform.new()
	u.uniform_type = RenderingDevice.UNIFORM_TYPE_IMAGE
	u.binding = binding
	u.add_id(tex)
	return u


func _pack_ivec4(a: int, b: int, c: int, d: int) -> PackedByteArray:
	var out := PackedByteArray()
	out.resize(16)
	out.encode_s32(0, a)
	out.encode_s32(4, b)
	out.encode_s32(8, c)
	out.encode_s32(12, d)
	return out


func _pack_uvec4(a: int, b: int, c: int, d: int) -> PackedByteArray:
	var out := PackedByteArray()
	out.resize(16)
	out.encode_u32(0, a)
	out.encode_u32(4, b)
	out.encode_u32(8, c)
	out.encode_u32(12, d)
	return out


func _pack_vec4(a: float, b: float, c: float, d: float) -> PackedByteArray:
	var out := PackedByteArray()
	out.resize(16)
	out.encode_float(0, a)
	out.encode_float(4, b)
	out.encode_float(8, c)
	out.encode_float(12, d)
	return out


func _float_close(got: float, want: float, is_srgb_rgb: bool, abs_tol_override: float = -1.0) -> bool:
	if is_nan(got) or is_inf(got):
		return false
	if abs_tol_override >= 0.0:
		return absf(got - want) <= abs_tol_override
	if is_srgb_rgb:
		return absf(got - want) <= SRGB_TOL
	if want == 0.0:
		return absf(got) <= EXACT_REL_TOL
	return absf(got - want) <= maxf(EXACT_REL_TOL * absf(want), 1e-7)


func _web_norm16_tol(fmt: Dictionary) -> float:
	if not OS.has_feature("web"):
		return -1.0
	match fmt["id"]:
		RenderingDevice.DATA_FORMAT_R16_UNORM, RenderingDevice.DATA_FORMAT_R16_SNORM, \
		RenderingDevice.DATA_FORMAT_R16G16_UNORM, RenderingDevice.DATA_FORMAT_R16G16_SNORM, \
		RenderingDevice.DATA_FORMAT_R16G16B16A16_UNORM, RenderingDevice.DATA_FORMAT_R16G16B16A16_SNORM:
			return WEB_NORM16_TOL
	return -1.0


func _fmt_vec4(v: Array[float]) -> String:
	return "(%.6f, %.6f, %.6f, %.6f)" % [v[0], v[1], v[2], v[3]]


func _fmt_ivec4(v: Array[int]) -> String:
	return "(%d, %d, %d, %d)" % [v[0], v[1], v[2], v[3]]


# ---------------------------------------------------------------------------
# 1. required
# ---------------------------------------------------------------------------

func _check_required() -> void:
	var RD := RenderingDevice
	var sample_required: Array = [
		[RD.DATA_FORMAT_R8_UNORM, "R8_UNORM"],
		[RD.DATA_FORMAT_R8G8_UNORM, "R8G8_UNORM"],
		[RD.DATA_FORMAT_R8G8B8A8_UNORM, "R8G8B8A8_UNORM"],
		[RD.DATA_FORMAT_R8G8B8A8_SRGB, "R8G8B8A8_SRGB"],
		[RD.DATA_FORMAT_R16_SFLOAT, "R16_SFLOAT"],
		[RD.DATA_FORMAT_R16G16_SFLOAT, "R16G16_SFLOAT"],
		[RD.DATA_FORMAT_R16G16B16A16_SFLOAT, "R16G16B16A16_SFLOAT"],
		[RD.DATA_FORMAT_R32_SFLOAT, "R32_SFLOAT"],
		[RD.DATA_FORMAT_R32_UINT, "R32_UINT"],
		[RD.DATA_FORMAT_A2B10G10R10_UNORM_PACK32, "A2B10G10R10_UNORM_PACK32"],
		[RD.DATA_FORMAT_B10G11R11_UFLOAT_PACK32, "B10G11R11_UFLOAT_PACK32"],
		[RD.DATA_FORMAT_E5B9G9R9_UFLOAT_PACK32, "E5B9G9R9_UFLOAT_PACK32"],
	]
	for entry in sample_required:
		if not _rd.texture_is_format_supported_for_usage(entry[0], USAGE_SAMPLE_UPDATE):
			_fail_item(entry[1], "unsupported for sampling + update")

	var att_and_storage: Array = [
		[RD.DATA_FORMAT_R8G8B8A8_UNORM, "R8G8B8A8_UNORM"],
		[RD.DATA_FORMAT_R16G16B16A16_SFLOAT, "R16G16B16A16_SFLOAT"],
		[RD.DATA_FORMAT_R32_SFLOAT, "R32_SFLOAT"],
		[RD.DATA_FORMAT_R32_UINT, "R32_UINT"],
	]
	for entry in att_and_storage:
		if not _rd.texture_is_format_supported_for_usage(entry[0], RD.TEXTURE_USAGE_COLOR_ATTACHMENT_BIT):
			_fail_item(entry[1] + " (color_attachment)", "unsupported for color attachment")
		if not _rd.texture_is_format_supported_for_usage(entry[0], RD.TEXTURE_USAGE_STORAGE_BIT):
			_fail_item(entry[1] + " (storage)", "unsupported for storage")


# ---------------------------------------------------------------------------
# 2. upload_and_fetch_float
# ---------------------------------------------------------------------------

func _check_upload_and_fetch_float() -> void:
	var shader := _load_shader_version("res://fetch_2d.glsl", &"float_tex")
	if not shader.is_valid():
		return
	var pipe := _keep(_rd.compute_pipeline_create(shader), "fetch_float_pipe")
	var sampler := _make_sampler(false)

	for fmt in _formats:
		if not _is_float_kind(fmt["kind"]):
			continue
		var fname: String = fmt["name"]
		if not _rd.texture_is_format_supported_for_usage(fmt["id"], USAGE_SAMPLE_UPDATE):
			_check_skipped.append(fname)
			continue

		var tex := _make_tex_2d(4, 4, fmt["id"], USAGE_SAMPLE_UPDATE, [], fname)
		if not tex.is_valid():
			continue
		var src_bytes := _make_texels_4x4(fmt)
		var uerr := _rd.texture_update(tex, 0, src_bytes)
		if uerr != OK:
			_fail_item(fname, "texture_update failed with error %d" % uerr)
			continue

		var out_buf := _keep(_rd.storage_buffer_create(16 * 16), fname + "_out")
		var uset := _keep(_rd.uniform_set_create([
			_u_sampler_tex(0, sampler, tex),
			_u_storage_buf(1, out_buf),
		], shader, 0), fname + "_uset")
		if not out_buf.is_valid() or not uset.is_valid():
			continue

		var pc := _pack_ivec4(4, 4, 0, 0)
		var cl := _rd.compute_list_begin()
		_rd.compute_list_bind_compute_pipeline(cl, pipe)
		_rd.compute_list_bind_uniform_set(cl, uset, 0)
		_rd.compute_list_set_push_constant(cl, pc, pc.size())
		_rd.compute_list_dispatch(cl, 1, 1, 1)
		_rd.compute_list_end()

		var expected: Array = []
		for i in 16:
			expected.append(_decode_texel_float(fmt, src_bytes, i))

		var tol_override := -1.0
		if fmt["layout"] == "packed" and fmt["bpt"] == 2 and fmt["bits"][0] == 5:
			tol_override = PACKED_56_TOL

		_pending += 1
		_expected_count += 1
		var err := _rd.buffer_get_data_async(out_buf, _on_fetch_float_readback.bind(fname, 4, 4, expected, fmt["kind"] == "srgb", tol_override))
		if err != OK:
			_fail_item(fname, "buffer_get_data_async error %d" % err)
			_done_one()


func _on_fetch_float_readback(actual: PackedByteArray, fname: String, w: int, h: int,
		expected: Array, is_srgb: bool, abs_tol_override: float) -> void:
	var count := w * h
	if actual.size() != count * 16:
		_fail_item(fname, "readback size %d, expected %d" % [actual.size(), count * 16])
		_done_one()
		return
	for idx in count:
		var got: Array[float] = [
			actual.decode_float(idx * 16 + 0),
			actual.decode_float(idx * 16 + 4),
			actual.decode_float(idx * 16 + 8),
			actual.decode_float(idx * 16 + 12),
		]
		var want: Array[float] = expected[idx]
		var bad := false
		for ch in 4:
			if not _float_close(got[ch], want[ch], is_srgb and ch < 3, abs_tol_override):
				bad = true
				break
		if bad:
			var px := idx % w
			var py := idx / w
			_fail_item(fname, "texel (%d,%d) got %s, expected %s" % [px, py, _fmt_vec4(got), _fmt_vec4(want)])
			break
	_done_one()


# ---------------------------------------------------------------------------
# 3. upload_and_fetch_uint & 4. upload_and_fetch_sint
# ---------------------------------------------------------------------------

func _check_upload_and_fetch_uint() -> void:
	_run_upload_and_fetch_int("uint", &"uint_tex")


func _check_upload_and_fetch_sint() -> void:
	_run_upload_and_fetch_int("sint", &"sint_tex")


func _run_upload_and_fetch_int(target_kind: String, version: StringName) -> void:
	var shader := _load_shader_version("res://fetch_2d.glsl", version)
	if not shader.is_valid():
		return
	var pipe := _keep(_rd.compute_pipeline_create(shader), "fetch_" + target_kind + "_pipe")
	var sampler := _make_sampler(false)
	var is_signed := (target_kind == "sint")

	for fmt in _formats:
		if fmt["kind"] != target_kind:
			continue
		var fname: String = fmt["name"]
		if not _rd.texture_is_format_supported_for_usage(fmt["id"], USAGE_SAMPLE_UPDATE):
			_check_skipped.append(fname)
			continue

		var tex := _make_tex_2d(4, 4, fmt["id"], USAGE_SAMPLE_UPDATE, [], fname)
		if not tex.is_valid():
			continue
		var src_bytes := _make_texels_4x4(fmt)
		var uerr := _rd.texture_update(tex, 0, src_bytes)
		if uerr != OK:
			_fail_item(fname, "texture_update failed with error %d" % uerr)
			continue

		var out_buf := _keep(_rd.storage_buffer_create(16 * 16), fname + "_out")
		var uset := _keep(_rd.uniform_set_create([
			_u_sampler_tex(0, sampler, tex),
			_u_storage_buf(1, out_buf),
		], shader, 0), fname + "_uset")
		if not out_buf.is_valid() or not uset.is_valid():
			continue

		var pc := _pack_ivec4(4, 4, 0, 0)
		var cl := _rd.compute_list_begin()
		_rd.compute_list_bind_compute_pipeline(cl, pipe)
		_rd.compute_list_bind_uniform_set(cl, uset, 0)
		_rd.compute_list_set_push_constant(cl, pc, pc.size())
		_rd.compute_list_dispatch(cl, 1, 1, 1)
		_rd.compute_list_end()

		var expected: Array = []
		for i in 16:
			expected.append(_decode_texel_int(fmt, src_bytes, i))

		_pending += 1
		_expected_count += 1
		var err := _rd.buffer_get_data_async(out_buf, _on_fetch_int_readback.bind(fname, expected, is_signed))
		if err != OK:
			_fail_item(fname, "buffer_get_data_async error %d" % err)
			_done_one()


func _on_fetch_int_readback(actual: PackedByteArray, fname: String, expected: Array, is_signed: bool) -> void:
	if actual.size() != 16 * 16:
		_fail_item(fname, "readback size %d, expected 256" % actual.size())
		_done_one()
		return
	for idx in 16:
		var got: Array[int] = [0, 0, 0, 0]
		for ch in 4:
			var boff := idx * 16 + ch * 4
			got[ch] = actual.decode_s32(boff) if is_signed else actual.decode_u32(boff)
		var want: Array[int] = expected[idx]
		if got != want:
			_fail_item(fname, "texel (%d,%d) got %s, expected %s" % [idx % 4, idx / 4, _fmt_ivec4(got), _fmt_ivec4(want)])
			break
	_done_one()


# ---------------------------------------------------------------------------
# 5. readback
# ---------------------------------------------------------------------------

func _check_readback() -> void:
	for fmt in _formats:
		var fname: String = fmt["name"]
		if not _rd.texture_is_format_supported_for_usage(fmt["id"], USAGE_READBACK):
			_check_skipped.append(fname)
			continue

		var tex := _make_tex_2d(4, 4, fmt["id"], USAGE_READBACK, [], fname)
		if not tex.is_valid():
			continue
		var src_bytes := _make_texels_4x4(fmt)
		var uerr := _rd.texture_update(tex, 0, src_bytes)
		if uerr != OK:
			_fail_item(fname, "texture_update failed with error %d" % uerr)
			continue

		_pending += 1
		_expected_count += 1
		var err := _rd.texture_get_data_async(tex, 0, _on_raw_readback.bind(fname, src_bytes, fmt["bpt"], fmt["x_mask"]))
		if err != OK:
			_fail_item(fname, "texture_get_data_async error %d" % err)
			_done_one()


func _on_raw_readback(actual: PackedByteArray, fname: String, expected: PackedByteArray,
		bpt: int, x_mask: int) -> void:
	if actual.size() != expected.size():
		_fail_item(fname, "readback size %d, expected %d" % [actual.size(), expected.size()])
		_done_one()
		return
	if x_mask != 0:
		# X-padded 16-bit formats (R10X6 / R12X4) leave the low padding bits
		# undefined in hardware, so compare only the active data bits.
		for idx in 16:
			var base := idx * bpt
			var words := bpt / 2
			var bad := false
			for w_i in words:
				var gw := actual.decode_u16(base + w_i * 2) & x_mask
				var ew := expected.decode_u16(base + w_i * 2) & x_mask
				if gw != ew:
					_fail_item(fname, "texel (%d,%d) word %d got 0x%04x, expected 0x%04x" % [idx % 4, idx / 4, w_i, gw, ew])
					bad = true
					break
			if bad:
				break
	else:
		for idx in 16:
			var base := idx * bpt
			var got_slice := actual.slice(base, base + bpt)
			var exp_slice := expected.slice(base, base + bpt)
			if got_slice != exp_slice:
				_fail_item(fname, "texel (%d,%d) got 0x%s, expected 0x%s" % [idx % 4, idx / 4, got_slice.hex_encode(), exp_slice.hex_encode()])
				break
	_done_one()


# ---------------------------------------------------------------------------
# 6. render_target
# Note: RenderingDevice does not expose a format usage flag for colour blending
# (VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT). Integer formats cannot blend
# and 32-bit float blending is optional in Vulkan/WebGPU, so the additive blend
# second pass runs on UNORM, SNORM, SRGB, 16-bit SFLOAT, and B10G11R11_UFLOAT.
# ---------------------------------------------------------------------------

func _rt_colors_for_format(fmt: Dictionary) -> Dictionary:
	# Returns pass1 and pass2 push-constant payloads and expected decoded RGBA.
	var kind: String = fmt["kind"]
	var layout: String = fmt["layout"]
	var widths := _channel_bit_widths(fmt)

	if kind == "uint":
		var u: Array[int] = [0, 0, 0, 1]
		var bases: Array[int] = [201, 153, 77, 255]
		for ch in 4:
			var bw := widths[ch]
			if bw == 0:
				continue
			if bw == 2:
				u[ch] = 2
			elif bw == 8:
				u[ch] = bases[ch]
			elif bw == 10:
				u[ch] = [701, 503, 307, 2][ch]
			elif bw == 16:
				u[ch] = [50001, 32769, 12345, 65535][ch]
			else:
				u[ch] = [3000000001, 2000000002, 1000000003, 0xFFFFFFFF][ch]
		return {"is_int": true, "pc1": _pack_uvec4(u[0], u[1], u[2], u[3]), "exp1": u}

	if kind == "sint":
		var s: Array[int] = [0, 0, 0, 1]
		for ch in 4:
			var bw := widths[ch]
			if bw == 0:
				continue
			if bw == 2:
				s[ch] = -1
			elif bw == 8:
				s[ch] = [-128, 127, -42, 85][ch]
			elif bw == 10:
				s[ch] = [-401, 307, -151, -1][ch]
			elif bw == 16:
				s[ch] = [-30001, 25002, -12345, 32767][ch]
			else:
				s[ch] = [-2000000001, 1500000002, -987654321, 2147483647][ch]
		return {"is_int": true, "pc1": _pack_ivec4(s[0], s[1], s[2], s[3]), "exp1": s}

	var c1: Array[float] = [0.0, 0.0, 0.0, 1.0]
	var c2: Array[float] = [0.0, 0.0, 0.0, 0.0]
	var e1: Array[float] = [0.0, 0.0, 0.0, 1.0]
	var e2: Array[float] = [0.0, 0.0, 0.0, 1.0]

	if kind == "unorm":
		var f1 := [0.2, 0.35, 0.15, 0.25]
		var f2 := [0.4, 0.25, 0.5, 0.5]
		for ch in 4:
			var bw := widths[ch]
			if bw == 0:
				continue
			var max_v := (1 << bw) - 1
			if bw == 1:
				c1[ch] = 1.0
				c2[ch] = 0.0
				e1[ch] = 1.0
				e2[ch] = 1.0
			elif bw == 2:
				c1[ch] = 1.0 / 3.0
				c2[ch] = 1.0 / 3.0
				e1[ch] = 1.0 / 3.0
				e2[ch] = 2.0 / 3.0
			else:
				var q1 := maxi(1, roundi(f1[ch] * max_v))
				var q2 := maxi(1, roundi(f2[ch] * max_v))
				if q1 + q2 > max_v:
					q2 = max_v - q1
				c1[ch] = float(q1) / float(max_v)
				c2[ch] = float(q2) / float(max_v)
				e1[ch] = c1[ch]
				e2[ch] = float(q1 + q2) / float(max_v)
	elif kind == "snorm":
		var f1 := [-0.35, 0.25, -0.2, 0.4]
		var f2 := [0.6, 0.3, -0.35, -0.2]
		for ch in 4:
			var bw := widths[ch]
			if bw == 0:
				continue
			var max_v := (1 << (bw - 1)) - 1
			if bw == 2:
				c1[ch] = -1.0
				c2[ch] = 1.0
				e1[ch] = -1.0
				e2[ch] = 0.0
			else:
				var q1 := clampi(roundi(f1[ch] * max_v), -max_v, max_v)
				var q2 := clampi(roundi(f2[ch] * max_v), -max_v, max_v)
				c1[ch] = float(q1) / float(max_v)
				c2[ch] = float(q2) / float(max_v)
				e1[ch] = c1[ch]
				e2[ch] = float(clampi(q1 + q2, -max_v, max_v)) / float(max_v)
	elif kind == "srgb":
		# Pick exact sRGB byte codepoints for both pass 1 and the linear sum in pass 2.
		var b1 := [64, 128, 96, 80]
		var b2 := [160, 200, 180, 170]
		for ch in 4:
			if widths[ch] == 0:
				continue
			if ch == 3:
				c1[ch] = float(b1[ch]) / 255.0
				c2[ch] = float(b2[ch] - b1[ch]) / 255.0
				e1[ch] = c1[ch]
				e2[ch] = float(b2[ch]) / 255.0
			else:
				var lin1 := _srgb_to_linear(float(b1[ch]) / 255.0)
				var lin2 := _srgb_to_linear(float(b2[ch]) / 255.0)
				c1[ch] = lin1
				c2[ch] = lin2 - lin1
				e1[ch] = lin1
				e2[ch] = lin2
	elif kind == "sfloat":
		var v1 := [0.25, -0.5, 1.5, 2.0]
		var v2 := [0.5, 1.5, -1.25, 1.5]
		for ch in 4:
			if widths[ch] == 0:
				continue
			c1[ch] = v1[ch]
			c2[ch] = v2[ch]
			e1[ch] = v1[ch]
			e2[ch] = v1[ch] + v2[ch]
	elif layout == "b10g11r11" or layout == "e5b9g9r9":
		var v1 := [0.25, 0.5, 1.5, 1.0]
		var v2 := [0.5, 1.25, 0.75, 0.0]
		for ch in 3:
			c1[ch] = v1[ch]
			c2[ch] = v2[ch]
			e1[ch] = v1[ch]
			e2[ch] = v1[ch] + v2[ch]

	return {
		"is_int": false,
		"pc1": _pack_vec4(c1[0], c1[1], c1[2], c1[3]),
		"pc2": _pack_vec4(c2[0], c2[1], c2[2], c2[3]),
		"exp1": e1,
		"exp2": e2,
	}


func _make_rt_pipeline(shader: RID, fb_fmt: int, additive_blend: bool, label: String) -> RID:
	var rast := RDPipelineRasterizationState.new()
	rast.cull_mode = RenderingDevice.POLYGON_CULL_DISABLED
	var bs := RDPipelineColorBlendState.new()
	var att := RDPipelineColorBlendStateAttachment.new()
	if additive_blend:
		att.enable_blend = true
		att.src_color_blend_factor = RenderingDevice.BLEND_FACTOR_ONE
		att.dst_color_blend_factor = RenderingDevice.BLEND_FACTOR_ONE
		att.color_blend_op = RenderingDevice.BLEND_OP_ADD
		att.src_alpha_blend_factor = RenderingDevice.BLEND_FACTOR_ONE
		att.dst_alpha_blend_factor = RenderingDevice.BLEND_FACTOR_ONE
		att.alpha_blend_op = RenderingDevice.BLEND_OP_ADD
	bs.attachments.append(att)
	return _keep(_rd.render_pipeline_create(
		shader, fb_fmt, RenderingDevice.INVALID_ID, RenderingDevice.RENDER_PRIMITIVE_TRIANGLES,
		rast, RDPipelineMultisampleState.new(), RDPipelineDepthStencilState.new(), bs
	), label)


func _check_render_target() -> void:
	var sh_float := _load_shader_version("res://render_target.glsl", &"float_out")
	var sh_uint := _load_shader_version("res://render_target.glsl", &"uint_out")
	var sh_sint := _load_shader_version("res://render_target.glsl", &"sint_out")
	if not sh_float.is_valid() or not sh_uint.is_valid() or not sh_sint.is_valid():
		return

	for fmt in _formats:
		var fname: String = fmt["name"]
		if not _rd.texture_is_format_supported_for_usage(fmt["id"], USAGE_COLOR_ATT):
			_check_skipped.append(fname)
			continue

		var tex := _make_tex_2d(4, 4, fmt["id"], USAGE_COLOR_ATT, [], fname)
		if not tex.is_valid():
			continue
		var fb := _keep(_rd.framebuffer_create([tex]), fname + "_fb")
		if not fb.is_valid():
			continue
		var fb_fmt := _rd.framebuffer_get_format(fb)

		var kind: String = fmt["kind"]
		var shader := sh_uint if kind == "uint" else (sh_sint if kind == "sint" else sh_float)
		var pipe1 := _make_rt_pipeline(shader, fb_fmt, false, fname + "_pipe1")
		if not pipe1.is_valid():
			continue

		var cfg := _rt_colors_for_format(fmt)
		var pc1: PackedByteArray = cfg["pc1"]

		# Pass 1: clear and draw constant colour.
		var dl1 := _rd.draw_list_begin(fb, RenderingDevice.DRAW_CLEAR_COLOR_ALL, PackedColorArray([Color(0, 0, 0, 0)]))
		_rd.draw_list_bind_render_pipeline(dl1, pipe1)
		_rd.draw_list_set_push_constant(dl1, pc1, pc1.size())
		_rd.draw_list_draw(dl1, false, 1, 3)
		_rd.draw_list_end()

		_pending += 1
		_expected_count += 1
		var err1 := _rd.texture_get_data_async(tex, 0, _on_rt_readback.bind(fmt, fname, cfg["exp1"], cfg["is_int"]))
		if err1 != OK:
			_fail_item(fname, "texture_get_data_async pass 1 error %d" % err1)
			_done_one()

		# Pass 2: additive blending on blendable formats.
		if fmt["blendable"]:
			var pipe2 := _make_rt_pipeline(shader, fb_fmt, true, fname + "_pipe2")
			if not pipe2.is_valid():
				continue
			var pc2: PackedByteArray = cfg["pc2"]
			var dl2 := _rd.draw_list_begin(fb, RenderingDevice.DRAW_DEFAULT_ALL)
			_rd.draw_list_bind_render_pipeline(dl2, pipe2)
			_rd.draw_list_set_push_constant(dl2, pc2, pc2.size())
			_rd.draw_list_draw(dl2, false, 1, 3)
			_rd.draw_list_end()

			_pending += 1
			_expected_count += 1
			var err2 := _rd.texture_get_data_async(tex, 0, _on_rt_readback.bind(fmt, fname + " (blend)", cfg["exp2"], false))
			if err2 != OK:
				_fail_item(fname + " (blend)", "texture_get_data_async pass 2 error %d" % err2)
				_done_one()


func _on_rt_readback(actual: PackedByteArray, fmt: Dictionary, label: String, expected: Array, is_int: bool) -> void:
	var expected_size: int = 16 * fmt["bpt"]
	if actual.size() != expected_size:
		_fail_item(label, "readback size %d, expected %d" % [actual.size(), expected_size])
		_done_one()
		return
	var is_srgb: bool = (fmt["kind"] == "srgb")
	# On the web, 16-bit normalized targets may be backed by half floats.
	var tol_override := _web_norm16_tol(fmt)
	for idx in 16:
		if is_int:
			var got := _decode_texel_int(fmt, actual, idx)
			if got != expected:
				_fail_item(label, "texel (%d,%d) got %s, expected %s" % [idx % 4, idx / 4, _fmt_ivec4(got), _fmt_ivec4(expected)])
				break
		else:
			var got := _decode_texel_float(fmt, actual, idx)
			var bad := false
			for ch in 4:
				if not _float_close(got[ch], expected[ch], is_srgb and ch < 3, tol_override):
					bad = true
					break
			if bad:
				_fail_item(label, "texel (%d,%d) got %s, expected %s" % [idx % 4, idx / 4, _fmt_vec4(got), _fmt_vec4(expected)])
				break
	_done_one()


# ---------------------------------------------------------------------------
# 7. storage_write
# ---------------------------------------------------------------------------

func _check_storage_write() -> void:
	for fmt in _formats:
		var glsl_img: String = fmt["glsl_img"]
		if glsl_img.is_empty():
			continue
		var fname: String = fmt["name"]
		if not _rd.texture_is_format_supported_for_usage(fmt["id"], USAGE_STORAGE):
			_check_skipped.append(fname)
			continue

		var shader := _load_shader_version("res://storage_write.glsl", StringName(glsl_img))
		if not shader.is_valid():
			continue
		var pipe := _keep(_rd.compute_pipeline_create(shader), fname + "_pipe")
		var tex := _make_tex_2d(4, 4, fmt["id"], USAGE_STORAGE, [], fname)
		if not pipe.is_valid() or not tex.is_valid():
			continue

		# Build 16 exact representable values by encoding & decoding our 4x4 pattern.
		var ref_bytes := _make_texels_4x4(fmt)
		var kind: String = fmt["kind"]
		var is_int := (kind == "uint" or kind == "sint")
		var in_bytes := PackedByteArray()
		in_bytes.resize(16 * 16)
		var expected: Array = []
		for i in 16:
			if is_int:
				var iv := _decode_texel_int(fmt, ref_bytes, i)
				expected.append(iv)
				for ch in 4:
					if kind == "sint":
						in_bytes.encode_s32(i * 16 + ch * 4, iv[ch])
					else:
						in_bytes.encode_u32(i * 16 + ch * 4, iv[ch])
			else:
				var fv := _decode_texel_float(fmt, ref_bytes, i)
				expected.append(fv)
				for ch in 4:
					in_bytes.encode_float(i * 16 + ch * 4, fv[ch])

		var in_buf := _keep(_rd.storage_buffer_create(in_bytes.size(), in_bytes), fname + "_in")
		var uset := _keep(_rd.uniform_set_create([
			_u_image(0, tex),
			_u_storage_buf(1, in_buf),
		], shader, 0), fname + "_uset")
		if not in_buf.is_valid() or not uset.is_valid():
			continue

		var cl := _rd.compute_list_begin()
		_rd.compute_list_bind_compute_pipeline(cl, pipe)
		_rd.compute_list_bind_uniform_set(cl, uset, 0)
		_rd.compute_list_dispatch(cl, 1, 1, 1)
		_rd.compute_list_end()

		_pending += 1
		_expected_count += 1
		var err := _rd.texture_get_data_async(tex, 0, _on_storage_readback.bind(fmt, fname, expected, is_int))
		if err != OK:
			_fail_item(fname, "texture_get_data_async error %d" % err)
			_done_one()


func _on_storage_readback(actual: PackedByteArray, fmt: Dictionary, fname: String, expected: Array, is_int: bool) -> void:
	var expected_size: int = 16 * fmt["bpt"]
	if actual.size() != expected_size:
		_fail_item(fname, "readback size %d, expected %d" % [actual.size(), expected_size])
		_done_one()
		return
	# On the web, 16-bit normalized storage images may be backed by half floats.
	var tol_override := _web_norm16_tol(fmt)
	for idx in 16:
		if is_int:
			var got := _decode_texel_int(fmt, actual, idx)
			var want: Array[int] = expected[idx]
			if got != want:
				_fail_item(fname, "texel (%d,%d) got %s, expected %s" % [idx % 4, idx / 4, _fmt_ivec4(got), _fmt_ivec4(want)])
				break
		else:
			var got := _decode_texel_float(fmt, actual, idx)
			var want: Array[float] = expected[idx]
			var bad := false
			for ch in 4:
				if not _float_close(got[ch], want[ch], false, tol_override):
					bad = true
					break
			if bad:
				_fail_item(fname, "texel (%d,%d) got %s, expected %s" % [idx % 4, idx / 4, _fmt_vec4(got), _fmt_vec4(want)])
				break
	_done_one()


# ---------------------------------------------------------------------------
# 8. linear_filter
# ---------------------------------------------------------------------------

func _check_linear_filter() -> void:
	var shader := _load_shader_version("res://sample_linear.glsl")
	if not shader.is_valid():
		return
	var pipe := _keep(_rd.compute_pipeline_create(shader), "linear_filter_pipe")
	var sampler := _make_sampler(true)

	for fmt in _formats:
		if not _is_float_kind(fmt["kind"]):
			continue
		var fname: String = fmt["name"]
		if not _rd.texture_is_format_supported_for_usage(fmt["id"], USAGE_SAMPLE_UPDATE):
			_check_skipped.append(fname + " (usage)")
			continue
		if not _rd.sampler_is_format_supported_for_filter(fmt["id"], RenderingDevice.SAMPLER_FILTER_LINEAR):
			_check_skipped.append(fname + " (no linear)")
			continue

		var tex := _make_tex_2d(2, 1, fmt["id"], USAGE_SAMPLE_UPDATE, [], fname)
		if not tex.is_valid():
			continue
		var src_bytes := _make_texels_2x1_linear(fmt)
		var uerr := _rd.texture_update(tex, 0, src_bytes)
		if uerr != OK:
			_fail_item(fname, "texture_update failed with error %d" % uerr)
			continue

		var out_buf := _keep(_rd.storage_buffer_create(16), fname + "_out")
		var uset := _keep(_rd.uniform_set_create([
			_u_sampler_tex(0, sampler, tex),
			_u_storage_buf(1, out_buf),
		], shader, 0), fname + "_uset")
		if not out_buf.is_valid() or not uset.is_valid():
			continue

		var cl := _rd.compute_list_begin()
		_rd.compute_list_bind_compute_pipeline(cl, pipe)
		_rd.compute_list_bind_uniform_set(cl, uset, 0)
		_rd.compute_list_dispatch(cl, 1, 1, 1)
		_rd.compute_list_end()

		# sRGB conversion happens before filtering, so average the decoded linear values.
		var v0 := _decode_texel_float(fmt, src_bytes, 0)
		var v1 := _decode_texel_float(fmt, src_bytes, 1)
		var avg: Array[float] = [
			0.5 * (v0[0] + v1[0]),
			0.5 * (v0[1] + v1[1]),
			0.5 * (v0[2] + v1[2]),
			0.5 * (v0[3] + v1[3]),
		]

		_pending += 1
		_expected_count += 1
		var err := _rd.buffer_get_data_async(out_buf, _on_fetch_float_readback.bind(fname, 1, 1, [avg], false, LINEAR_FILTER_TOL))
		if err != OK:
			_fail_item(fname, "buffer_get_data_async error %d" % err)
			_done_one()


# ---------------------------------------------------------------------------
# 9. compressed
# Solid-colour 4x4 blocks for BC1, BC3, BC4, BC5, BC6H, BC7, ETC2, EAC, ASTC 4x4.
# Two 4x4 blocks side by side (8x4 texture) per format to test multiple values.
# ---------------------------------------------------------------------------

func _hex_bytes(hex_str: String) -> PackedByteArray:
	return hex_str.replace(" ", "").hex_decode()


func _compressed_cases() -> Array[Dictionary]:
	var RD := RenderingDevice
	# BC1 color block A: c0 = RGB565(24,32,8) = 0xC408 (LE: 08 C4), c1 = 0x0000 (c0 > c1 => 4-color opaque),
	# indices = 0 (all texels use c0). Expanded 8-bit: R=198/255, G=130/255, B=66/255, A=1.0.
	const BC1_BLK_A := "08c4 0000 00000000"
	# BC1 color block B: c0 = RGB565(8,48,24) = 0x4618 (LE: 18 46), c1 = 0x0000, indices = 0.
	# Expanded 8-bit: R=66/255, G=195/255, B=198/255, A=1.0.
	const BC1_BLK_B := "1846 0000 00000000"
	# BC1 punchthrough transparent block: c0 = 0x0000 <= c1 = 0xC408, all indices = 3 (0xFFFFFFFF) => (0,0,0,0).
	const BC1_BLK_TRANS := "0000 08c4 ffffffff"

	var bc1_a: Array[float] = [198.0 / 255.0, 130.0 / 255.0, 66.0 / 255.0, 1.0]
	var bc1_b: Array[float] = [66.0 / 255.0, 195.0 / 255.0, 198.0 / 255.0, 1.0]
	var bc1_a_srgb: Array[float] = [_srgb_to_linear(bc1_a[0]), _srgb_to_linear(bc1_a[1]), _srgb_to_linear(bc1_a[2]), 1.0]
	var bc1_b_srgb: Array[float] = [_srgb_to_linear(bc1_b[0]), _srgb_to_linear(bc1_b[1]), _srgb_to_linear(bc1_b[2]), 1.0]
	var zero_rgba: Array[float] = [0.0, 0.0, 0.0, 0.0]

	# BC3 alpha blocks: a0 = 180 (0xB4), a1 = 0, indices = 0 => A = 180/255;
	#                   a0 = 96  (0x60), a1 = 0, indices = 0 => A = 96/255.
	const BC3_A_180 := "b4 00 000000000000"
	const BC3_A_96 := "60 00 000000000000"

	# BC4 UNORM: r0 = 200 (0xC8), r1 = 0, indices = 0 => 200/255; r0 = 64 (0x40) => 64/255.
	const BC4_U_200 := "c8 00 000000000000"
	const BC4_U_64 := "40 00 000000000000"
	# BC4 SNORM: r0 = -64 (0xC0), r1 = 0, indices = 0 => -64/127; r0 = +96 (0x60) => +96/127.
	const BC4_S_M64 := "c0 00 000000000000"
	const BC4_S_P96 := "60 00 000000000000"

	# BC5 extra green blocks: UNORM 100 (0x64) / 220 (0xDC), SNORM +96 (0x60) / -96 (0xA0).
	const BC4_U_100 := "64 00 000000000000"
	const BC4_U_220 := "dc 00 000000000000"
	const BC4_S_M96 := "a0 00 000000000000"

	# BC6H Mode 11 (5-bit mode 00011 = 0x03, 1 subset, 10-bit untransformed endpoints, all index bits 0 => endpoint 0).
	# Bit packing (LE): bits 0..4 = 3, bits 5..14 = rw, bits 15..24 = gw, bits 25..34 = bw, bits 35..127 = 0.
	# UFLOAT block A: rw=495 (1.0), gw=462 (0.500488), bw=429 (0.250488) ->
	#   lo32 = 3 | (495<<5) | (462<<15) | ((429 & 0x7F)<<25) = 0x5AE73DE3; hi32 = 429 >> 7 = 0x00000003.
	const BC6H_U_A := "e33de75a 03000000 00000000 00000000"
	# UFLOAT block B: rw=429 (0.250488), gw=495 (1.0), bw=462 (0.500488) ->
	#   lo32 = 3 | (429<<5) | (495<<15) | ((462 & 0x7F)<<25) = 0x9CF7B5A3; hi32 = 462 >> 7 = 0x00000003.
	const BC6H_U_B := "a3b5f79c 03000000 00000000 00000000"
	# SFLOAT block A: rw=+247 (0x0F7 -> 0.992676), gw=-214 (10-bit 0x32A -> -0.248413), bw=+231 (0x0E7 -> 0.508301) ->
	#   lo32 = 3 | (0x0F7<<5) | (0x32A<<15) | ((0x0E7 & 0x7F)<<25) = 0xCF951EE3; hi32 = 0x0E7 >> 7 = 0x00000001.
	const BC6H_S_A := "e31e95cf 01000000 00000000 00000000"
	# SFLOAT block B: rw=-214 (0x32A -> -0.248413), gw=+247 (0x0F7 -> 0.992676), bw=-231 (10-bit 0x319 -> -0.508301) ->
	#   lo32 = 3 | (0x32A<<5) | (0x0F7<<15) | ((0x319 & 0x7F)<<25) = 0x327BE543; hi32 = 0x319 >> 7 = 0x00000006.
	const BC6H_S_B := "43e57b32 06000000 00000000 00000000"

	# BC7 Mode 6 (7-bit mode 0x40, 1 subset, 7-bit R0/R1/G0/G1/B0/B1/A0/A1 + P0/P1, indices = 0 => endpoint 0).
	# Endpoint 0 channel = (C0 << 1) | P0. Bit positions: mode=0..6, R0=7..13, G0=21..27, B0=35..41, A0=49..55, P0=63.
	# Block A: R0=100, G0=64, B0=32, A0=90, P0=1 => RGBA = (201, 129, 65, 181)/255.
	#   lo32 = 0x40 | (100<<7) | (64<<21) = 0x08003240; hi32 = (32<<3) | (90<<17) | (1<<31) = 0x80B40100.
	const BC7_BLK_A := "40320008 0001b480 00000000 00000000"
	# Block B: R0=25, G0=110, B0=75, A0=120, P0=0 => RGBA = (50, 220, 150, 240)/255.
	#   lo32 = 0x40 | (25<<7) | (110<<21) = 0x0DC00CC0; hi32 = (75<<3) | (120<<17) = 0x00F00258.
	const BC7_BLK_B := "c00cc00d 5802f000 00000000 00000000"

	# ETC2 RGB8 differential mode (big-endian): R0/G0/B0 in top 5 bits of bytes 0..2, dR=dG=dB=0,
	# byte 3 = 0x02 (table1=0, table2=0, diff/opaque=1, flip=0), msb=0, lsb=0 => modifier +2 on all texels.
	# Block A: R0=24 -> (198+2)=200, G0=16 -> (132+2)=134, B0=8 -> (66+2)=68. Bytes: C0 80 40 02 0000 0000.
	const ETC2_RGB_A := "c0 80 40 02 0000 0000"
	# Block B: R0=8 -> (66+2)=68, G0=24 -> (198+2)=200, B0=20 -> (165+2)=167. Bytes: 40 C0 A0 02 0000 0000.
	const ETC2_RGB_B := "40 c0 a0 02 0000 0000"
	# ETC2 RGB8A1 punchthrough transparent block: opaque=0 (byte 3 = 0x00), msb=0xFFFF, lsb=0x0000 => (0,0,0,0).
	const ETC2_A1_TRANS := "c0 80 40 00 ffff 0000"
	# ETC2 RGBA8 alpha prefix (EAC 8-bit, big-endian): base=180 (0xB4), mult=0, table=0, indices=0 => A = 180/255;
	#                                                  base=96  (0x60), mult=0, table=0, indices=0 => A = 96/255.
	const ETC2_ALPHA_180 := "b4 00 000000000000"
	const ETC2_ALPHA_96 := "60 00 000000000000"

	var etc_a: Array[float] = [200.0 / 255.0, 134.0 / 255.0, 68.0 / 255.0, 1.0]
	var etc_b: Array[float] = [68.0 / 255.0, 200.0 / 255.0, 167.0 / 255.0, 1.0]
	var etc_a_srgb: Array[float] = [_srgb_to_linear(etc_a[0]), _srgb_to_linear(etc_a[1]), _srgb_to_linear(etc_a[2]), 1.0]
	var etc_b_srgb: Array[float] = [_srgb_to_linear(etc_b[0]), _srgb_to_linear(etc_b[1]), _srgb_to_linear(etc_b[2]), 1.0]

	# EAC R11 (big-endian): mult=0, table=0 (index 0 => modifier -3), all indices = 0.
	# UNORM: (base * 8 + 4 - 3) / 2047. Base 128 (0x80) => 1025/2047; base 64 (0x40) => 513/2047; base 200 (0xC8) => 1601/2047.
	const EAC_U_128 := "80 00 000000000000"
	const EAC_U_64 := "40 00 000000000000"
	const EAC_U_200 := "c8 00 000000000000"
	# SNORM: (base * 8 - 3) / 1023. Base -64 (0xC0) => -515/1023; base +80 (0x50) => +637/1023; base -32 (0xE0) => -259/1023.
	const EAC_S_M64 := "c0 00 000000000000"
	const EAC_S_P80 := "50 00 000000000000"
	const EAC_S_M32 := "e0 00 000000000000"

	# ASTC 4x4 void-extent constant-colour blocks (LE):
	# LDR header (D=0, no extent coords): FC FD FF FF FF FF FF FF, followed by 4x u16 RGBA.
	# Block A: R=0xC0C0, G=0x8080, B=0x4040, A=0xE0E0 => exact 8-bit (192, 128, 64, 224)/255 for both UNORM and SRGB.
	const ASTC_LDR_A := "fcfdffffffffffff c0c0 8080 4040 e0e0"
	# Block B: R=0x4040, G=0xD0D0, B=0x9090, A=0x6060 => exact 8-bit (64, 208, 144, 96)/255.
	const ASTC_LDR_B := "fcfdffffffffffff 4040 d0d0 9090 6060"
	# HDR header (D=1): FC FF FF FF FF FF FF FF, followed by 4x f16 RGBA.
	# Block A: (1.0=0x3C00, -0.5=0xB800, 2.0=0x4000, 0.5=0x3800).
	const ASTC_HDR_A := "fcffffffffffffff 003c 00b8 0040 0038"
	# Block B: (-1.0=0xBC00, 0.25=0x3400, 4.0=0x4400, 1.0=0x3C00).
	const ASTC_HDR_B := "fcffffffffffffff 00bc 0034 0044 003c"

	var bc7_a: Array[float] = [201.0 / 255.0, 129.0 / 255.0, 65.0 / 255.0, 181.0 / 255.0]
	var bc7_b: Array[float] = [50.0 / 255.0, 220.0 / 255.0, 150.0 / 255.0, 240.0 / 255.0]
	var astc_a: Array[float] = [192.0 / 255.0, 128.0 / 255.0, 64.0 / 255.0, 224.0 / 255.0]
	var astc_b: Array[float] = [64.0 / 255.0, 208.0 / 255.0, 144.0 / 255.0, 96.0 / 255.0]

	return [
		{
			"family": "BC1", "id": RD.DATA_FORMAT_BC1_RGB_UNORM_BLOCK, "name": "BC1_RGB_UNORM_BLOCK",
			"bytes": _hex_bytes(BC1_BLK_A + BC1_BLK_B), "c0": bc1_a, "c1": bc1_b, "tol": 1.0 / 31.0,
		},
		{
			"family": "BC1", "id": RD.DATA_FORMAT_BC1_RGB_SRGB_BLOCK, "name": "BC1_RGB_SRGB_BLOCK",
			"bytes": _hex_bytes(BC1_BLK_A + BC1_BLK_B), "c0": bc1_a_srgb, "c1": bc1_b_srgb, "tol": 1.0 / 31.0,
		},
		{
			"family": "BC1", "id": RD.DATA_FORMAT_BC1_RGBA_UNORM_BLOCK, "name": "BC1_RGBA_UNORM_BLOCK",
			"bytes": _hex_bytes(BC1_BLK_A + BC1_BLK_TRANS), "c0": bc1_a, "c1": zero_rgba, "tol": 1.0 / 31.0,
		},
		{
			"family": "BC1", "id": RD.DATA_FORMAT_BC1_RGBA_SRGB_BLOCK, "name": "BC1_RGBA_SRGB_BLOCK",
			"bytes": _hex_bytes(BC1_BLK_A + BC1_BLK_TRANS), "c0": bc1_a_srgb, "c1": zero_rgba, "tol": 1.0 / 31.0,
		},
		{
			"family": "BC3", "id": RD.DATA_FORMAT_BC3_UNORM_BLOCK, "name": "BC3_UNORM_BLOCK",
			"bytes": _hex_bytes(BC3_A_180 + BC1_BLK_A + BC3_A_96 + BC1_BLK_B),
			"c0": [bc1_a[0], bc1_a[1], bc1_a[2], 180.0 / 255.0] as Array[float],
			"c1": [bc1_b[0], bc1_b[1], bc1_b[2], 96.0 / 255.0] as Array[float],
			"tol": 1.0 / 31.0,
		},
		{
			"family": "BC3", "id": RD.DATA_FORMAT_BC3_SRGB_BLOCK, "name": "BC3_SRGB_BLOCK",
			"bytes": _hex_bytes(BC3_A_180 + BC1_BLK_A + BC3_A_96 + BC1_BLK_B),
			"c0": [bc1_a_srgb[0], bc1_a_srgb[1], bc1_a_srgb[2], 180.0 / 255.0] as Array[float],
			"c1": [bc1_b_srgb[0], bc1_b_srgb[1], bc1_b_srgb[2], 96.0 / 255.0] as Array[float],
			"tol": 1.0 / 31.0,
		},
		{
			"family": "BC4", "id": RD.DATA_FORMAT_BC4_UNORM_BLOCK, "name": "BC4_UNORM_BLOCK",
			"bytes": _hex_bytes(BC4_U_200 + BC4_U_64),
			"c0": [200.0 / 255.0, 0.0, 0.0, 1.0] as Array[float],
			"c1": [64.0 / 255.0, 0.0, 0.0, 1.0] as Array[float],
			"tol": 1.0 / 255.0,
		},
		{
			"family": "BC4", "id": RD.DATA_FORMAT_BC4_SNORM_BLOCK, "name": "BC4_SNORM_BLOCK",
			"bytes": _hex_bytes(BC4_S_M64 + BC4_S_P96),
			"c0": [-64.0 / 127.0, 0.0, 0.0, 1.0] as Array[float],
			"c1": [96.0 / 127.0, 0.0, 0.0, 1.0] as Array[float],
			"tol": 1.0 / 127.0,
		},
		{
			"family": "BC5", "id": RD.DATA_FORMAT_BC5_UNORM_BLOCK, "name": "BC5_UNORM_BLOCK",
			"bytes": _hex_bytes(BC4_U_200 + BC4_U_100 + BC4_U_64 + BC4_U_220),
			"c0": [200.0 / 255.0, 100.0 / 255.0, 0.0, 1.0] as Array[float],
			"c1": [64.0 / 255.0, 220.0 / 255.0, 0.0, 1.0] as Array[float],
			"tol": 1.0 / 255.0,
		},
		{
			"family": "BC5", "id": RD.DATA_FORMAT_BC5_SNORM_BLOCK, "name": "BC5_SNORM_BLOCK",
			"bytes": _hex_bytes(BC4_S_M64 + BC4_S_P96 + BC4_S_P96 + BC4_S_M96),
			"c0": [-64.0 / 127.0, 96.0 / 127.0, 0.0, 1.0] as Array[float],
			"c1": [96.0 / 127.0, -96.0 / 127.0, 0.0, 1.0] as Array[float],
			"tol": 1.0 / 127.0,
		},
		{
			"family": "BC6H", "id": RD.DATA_FORMAT_BC6H_UFLOAT_BLOCK, "name": "BC6H_UFLOAT_BLOCK",
			"bytes": _hex_bytes(BC6H_U_A + BC6H_U_B),
			"c0": [1.0, _decode_f16(0x3801), _decode_f16(0x3402), 1.0] as Array[float],
			"c1": [_decode_f16(0x3402), 1.0, _decode_f16(0x3801), 1.0] as Array[float],
			"tol": 1.0 / 256.0,
		},
		{
			"family": "BC6H", "id": RD.DATA_FORMAT_BC6H_SFLOAT_BLOCK, "name": "BC6H_SFLOAT_BLOCK",
			"bytes": _hex_bytes(BC6H_S_A + BC6H_S_B),
			"c0": [_decode_f16(0x3BF1), -_decode_f16(0x33F3), _decode_f16(0x3811), 1.0] as Array[float],
			"c1": [-_decode_f16(0x33F3), _decode_f16(0x3BF1), -_decode_f16(0x3811), 1.0] as Array[float],
			"tol": 1.0 / 256.0,
		},
		{
			"family": "BC7", "id": RD.DATA_FORMAT_BC7_UNORM_BLOCK, "name": "BC7_UNORM_BLOCK",
			"bytes": _hex_bytes(BC7_BLK_A + BC7_BLK_B),
			"c0": bc7_a, "c1": bc7_b, "tol": 1.0 / 255.0,
		},
		{
			"family": "BC7", "id": RD.DATA_FORMAT_BC7_SRGB_BLOCK, "name": "BC7_SRGB_BLOCK",
			"bytes": _hex_bytes(BC7_BLK_A + BC7_BLK_B),
			"c0": [_srgb_to_linear(bc7_a[0]), _srgb_to_linear(bc7_a[1]), _srgb_to_linear(bc7_a[2]), bc7_a[3]] as Array[float],
			"c1": [_srgb_to_linear(bc7_b[0]), _srgb_to_linear(bc7_b[1]), _srgb_to_linear(bc7_b[2]), bc7_b[3]] as Array[float],
			"tol": 1.0 / 128.0,
		},
		{
			"family": "ETC2", "id": RD.DATA_FORMAT_ETC2_R8G8B8_UNORM_BLOCK, "name": "ETC2_R8G8B8_UNORM_BLOCK",
			"bytes": _hex_bytes(ETC2_RGB_A + ETC2_RGB_B), "c0": etc_a, "c1": etc_b, "tol": 1.0 / 255.0,
		},
		{
			"family": "ETC2", "id": RD.DATA_FORMAT_ETC2_R8G8B8_SRGB_BLOCK, "name": "ETC2_R8G8B8_SRGB_BLOCK",
			"bytes": _hex_bytes(ETC2_RGB_A + ETC2_RGB_B), "c0": etc_a_srgb, "c1": etc_b_srgb, "tol": 1.0 / 128.0,
		},
		{
			"family": "ETC2", "id": RD.DATA_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK, "name": "ETC2_R8G8B8A1_UNORM_BLOCK",
			"bytes": _hex_bytes(ETC2_RGB_A + ETC2_A1_TRANS), "c0": etc_a, "c1": zero_rgba, "tol": 1.0 / 255.0,
		},
		{
			"family": "ETC2", "id": RD.DATA_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK, "name": "ETC2_R8G8B8A1_SRGB_BLOCK",
			"bytes": _hex_bytes(ETC2_RGB_A + ETC2_A1_TRANS), "c0": etc_a_srgb, "c1": zero_rgba, "tol": 1.0 / 128.0,
		},
		{
			"family": "ETC2", "id": RD.DATA_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK, "name": "ETC2_R8G8B8A8_UNORM_BLOCK",
			"bytes": _hex_bytes(ETC2_ALPHA_180 + ETC2_RGB_A + ETC2_ALPHA_96 + ETC2_RGB_B),
			"c0": [etc_a[0], etc_a[1], etc_a[2], 180.0 / 255.0] as Array[float],
			"c1": [etc_b[0], etc_b[1], etc_b[2], 96.0 / 255.0] as Array[float],
			"tol": 1.0 / 255.0,
		},
		{
			"family": "ETC2", "id": RD.DATA_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK, "name": "ETC2_R8G8B8A8_SRGB_BLOCK",
			"bytes": _hex_bytes(ETC2_ALPHA_180 + ETC2_RGB_A + ETC2_ALPHA_96 + ETC2_RGB_B),
			"c0": [etc_a_srgb[0], etc_a_srgb[1], etc_a_srgb[2], 180.0 / 255.0] as Array[float],
			"c1": [etc_b_srgb[0], etc_b_srgb[1], etc_b_srgb[2], 96.0 / 255.0] as Array[float],
			"tol": 1.0 / 128.0,
		},
		{
			"family": "EAC", "id": RD.DATA_FORMAT_EAC_R11_UNORM_BLOCK, "name": "EAC_R11_UNORM_BLOCK",
			"bytes": _hex_bytes(EAC_U_128 + EAC_U_64),
			"c0": [1025.0 / 2047.0, 0.0, 0.0, 1.0] as Array[float],
			"c1": [513.0 / 2047.0, 0.0, 0.0, 1.0] as Array[float],
			"tol": 1.0 / 1024.0,
		},
		{
			"family": "EAC", "id": RD.DATA_FORMAT_EAC_R11_SNORM_BLOCK, "name": "EAC_R11_SNORM_BLOCK",
			"bytes": _hex_bytes(EAC_S_M64 + EAC_S_P80),
			"c0": [-515.0 / 1023.0, 0.0, 0.0, 1.0] as Array[float],
			"c1": [637.0 / 1023.0, 0.0, 0.0, 1.0] as Array[float],
			"tol": 1.0 / 512.0,
		},
		{
			"family": "EAC", "id": RD.DATA_FORMAT_EAC_R11G11_UNORM_BLOCK, "name": "EAC_R11G11_UNORM_BLOCK",
			"bytes": _hex_bytes(EAC_U_128 + EAC_U_200 + EAC_U_64 + EAC_U_128),
			"c0": [1025.0 / 2047.0, 1601.0 / 2047.0, 0.0, 1.0] as Array[float],
			"c1": [513.0 / 2047.0, 1025.0 / 2047.0, 0.0, 1.0] as Array[float],
			"tol": 1.0 / 1024.0,
		},
		{
			"family": "EAC", "id": RD.DATA_FORMAT_EAC_R11G11_SNORM_BLOCK, "name": "EAC_R11G11_SNORM_BLOCK",
			"bytes": _hex_bytes(EAC_S_M64 + EAC_S_P80 + EAC_S_P80 + EAC_S_M32),
			"c0": [-515.0 / 1023.0, 637.0 / 1023.0, 0.0, 1.0] as Array[float],
			"c1": [637.0 / 1023.0, -259.0 / 1023.0, 0.0, 1.0] as Array[float],
			"tol": 1.0 / 512.0,
		},
		{
			"family": "ASTC_4x4", "id": RD.DATA_FORMAT_ASTC_4x4_UNORM_BLOCK, "name": "ASTC_4x4_UNORM_BLOCK",
			"bytes": _hex_bytes(ASTC_LDR_A + ASTC_LDR_B), "c0": astc_a, "c1": astc_b, "tol": 1.0 / 255.0,
		},
		{
			"family": "ASTC_4x4", "id": RD.DATA_FORMAT_ASTC_4x4_SRGB_BLOCK, "name": "ASTC_4x4_SRGB_BLOCK",
			"bytes": _hex_bytes(ASTC_LDR_A + ASTC_LDR_B),
			"c0": [_srgb_to_linear(astc_a[0]), _srgb_to_linear(astc_a[1]), _srgb_to_linear(astc_a[2]), astc_a[3]] as Array[float],
			"c1": [_srgb_to_linear(astc_b[0]), _srgb_to_linear(astc_b[1]), _srgb_to_linear(astc_b[2]), astc_b[3]] as Array[float],
			"tol": 1.0 / 128.0,
		},
		{
			"family": "ASTC_4x4_HDR", "id": RD.DATA_FORMAT_ASTC_4x4_SFLOAT_BLOCK, "name": "ASTC_4x4_SFLOAT_BLOCK",
			"bytes": _hex_bytes(ASTC_HDR_A + ASTC_HDR_B),
			"c0": [1.0, -0.5, 2.0, 0.5] as Array[float],
			"c1": [-1.0, 0.25, 4.0, 1.0] as Array[float],
			"tol": 1.0 / 256.0,
		},
	]


func _check_compressed() -> void:
	if _adapter_name.to_lower().contains("swiftshader"):
		_check_skip_reason = "SwiftShader returns wrong decoded data for compressed block formats"
		return
	var shader := _load_shader_version("res://fetch_2d.glsl", &"float_tex")
	if not shader.is_valid():
		return
	var pipe := _keep(_rd.compute_pipeline_create(shader), "compressed_pipe")
	var sampler := _make_sampler(false)

	var skipped_families: Array[String] = []
	for c in _compressed_cases():
		var fname: String = c["name"]
		var family: String = c["family"]
		if not _rd.texture_is_format_supported_for_usage(c["id"], USAGE_SAMPLE_UPDATE):
			if not skipped_families.has(family):
				skipped_families.append(family)
			continue

		var tex := _make_tex_2d(8, 4, c["id"], USAGE_SAMPLE_UPDATE, [c["bytes"]], fname)
		if not tex.is_valid():
			continue
		var out_buf := _keep(_rd.storage_buffer_create(32 * 16), fname + "_out")
		var uset := _keep(_rd.uniform_set_create([
			_u_sampler_tex(0, sampler, tex),
			_u_storage_buf(1, out_buf),
		], shader, 0), fname + "_uset")
		if not out_buf.is_valid() or not uset.is_valid():
			continue

		var pc := _pack_ivec4(8, 4, 0, 0)
		var cl := _rd.compute_list_begin()
		_rd.compute_list_bind_compute_pipeline(cl, pipe)
		_rd.compute_list_bind_uniform_set(cl, uset, 0)
		_rd.compute_list_set_push_constant(cl, pc, pc.size())
		_rd.compute_list_dispatch(cl, 1, 1, 1)
		_rd.compute_list_end()

		var expected: Array = []
		for y in 4:
			for x in 8:
				expected.append(c["c0"] if x < 4 else c["c1"])

		_pending += 1
		_expected_count += 1
		var err := _rd.buffer_get_data_async(out_buf, _on_fetch_float_readback.bind(fname, 8, 4, expected, false, c["tol"]))
		if err != OK:
			_fail_item(fname, "buffer_get_data_async error %d" % err)
			_done_one()

	for fam in skipped_families:
		_check_skipped.append(fam)


# ---------------------------------------------------------------------------
# 10. depth_formats
# ---------------------------------------------------------------------------

func _check_depth_formats() -> void:
	var sh_draw := _load_shader_version("res://depth_half.glsl")
	var sh_fetch := _load_shader_version("res://fetch_2d.glsl", &"float_tex")
	if not sh_draw.is_valid() or not sh_fetch.is_valid():
		return
	var fetch_pipe := _keep(_rd.compute_pipeline_create(sh_fetch), "depth_fetch_pipe")
	var sampler := _make_sampler(false)

	var RD := RenderingDevice
	var depth_fmts: Array = [
		[RD.DATA_FORMAT_D16_UNORM, "D16_UNORM", false],
		[RD.DATA_FORMAT_X8_D24_UNORM_PACK32, "X8_D24_UNORM_PACK32", false],
		[RD.DATA_FORMAT_D32_SFLOAT, "D32_SFLOAT", false],
		[RD.DATA_FORMAT_D24_UNORM_S8_UINT, "D24_UNORM_S8_UINT", true],
		[RD.DATA_FORMAT_D32_SFLOAT_S8_UINT, "D32_SFLOAT_S8_UINT", true],
	]

	for entry in depth_fmts:
		var fmt_id: RenderingDevice.DataFormat = entry[0]
		var fname: String = entry[1]
		var has_stencil: bool = entry[2]
		if not _rd.texture_is_format_supported_for_usage(fmt_id, USAGE_DEPTH_SAMPLED):
			_check_skipped.append(fname)
			continue

		var tex := _make_tex_2d(4, 4, fmt_id, USAGE_DEPTH_SAMPLED, [], fname)
		if not tex.is_valid():
			continue
		var fb := _keep(_rd.framebuffer_create([tex]), fname + "_fb")
		if not fb.is_valid():
			continue
		var fb_fmt := _rd.framebuffer_get_format(fb)

		var rast := RDPipelineRasterizationState.new()
		rast.cull_mode = RD.POLYGON_CULL_DISABLED
		var ds := RDPipelineDepthStencilState.new()
		ds.enable_depth_test = true
		ds.enable_depth_write = true
		ds.depth_compare_operator = RD.COMPARE_OP_ALWAYS
		var draw_pipe := _keep(_rd.render_pipeline_create(
			sh_draw, fb_fmt, RD.INVALID_ID, RD.RENDER_PRIMITIVE_TRIANGLES,
			rast, RDPipelineMultisampleState.new(), ds, RDPipelineColorBlendState.new()
		), fname + "_draw_pipe")
		if not draw_pipe.is_valid():
			continue

		var clear_flags := RD.DRAW_CLEAR_DEPTH | (RD.DRAW_CLEAR_STENCIL if has_stencil else 0)
		var dl := _rd.draw_list_begin(fb, clear_flags, PackedColorArray(), 0.25, 0)
		_rd.draw_list_bind_render_pipeline(dl, draw_pipe)
		_rd.draw_list_draw(dl, false, 1, 3)
		_rd.draw_list_end()

		var out_buf := _keep(_rd.storage_buffer_create(16 * 16), fname + "_out")
		var uset := _keep(_rd.uniform_set_create([
			_u_sampler_tex(0, sampler, tex),
			_u_storage_buf(1, out_buf),
		], sh_fetch, 0), fname + "_uset")
		if not out_buf.is_valid() or not uset.is_valid():
			continue

		var pc := _pack_ivec4(4, 4, 0, 0)
		var cl := _rd.compute_list_begin()
		_rd.compute_list_bind_compute_pipeline(cl, fetch_pipe)
		_rd.compute_list_bind_uniform_set(cl, uset, 0)
		_rd.compute_list_set_push_constant(cl, pc, pc.size())
		_rd.compute_list_dispatch(cl, 1, 1, 1)
		_rd.compute_list_end()

		_pending += 1
		_expected_count += 1
		var err := _rd.buffer_get_data_async(out_buf, _on_depth_readback.bind(fname))
		if err != OK:
			_fail_item(fname, "buffer_get_data_async error %d" % err)
			_done_one()


func _on_depth_readback(actual: PackedByteArray, fname: String) -> void:
	if actual.size() != 16 * 16:
		_fail_item(fname, "readback size %d, expected 256" % actual.size())
		_done_one()
		return
	for y in 4:
		var failed := false
		for x in 4:
			var idx := y * 4 + x
			var got := actual.decode_float(idx * 16)
			var want := 0.25 if x < 2 else 0.75
			if is_nan(got) or absf(got - want) > DEPTH_TOL:
				_fail_item(fname, "texel (%d,%d) got %.6f, expected %.6f" % [x, y, got, want])
				failed = true
				break
		if failed:
			break
	_done_one()


# ---------------------------------------------------------------------------
# 11. mips_and_layers
# One format each for 1, 2, 4, 8, and 16 bytes per texel: 5x3 array, 3 layers,
# 3 mips (5x3, 2x1, 1x1 = 18 texels/layer), uploaded at creation, all fetched
# and read back.
# ---------------------------------------------------------------------------

func _find_format(fmt_id: RenderingDevice.DataFormat) -> Dictionary:
	for fmt in _formats:
		if fmt["id"] == fmt_id:
			return fmt
	return {}


func _make_mip_layer_bytes(fmt: Dictionary, layer: int) -> PackedByteArray:
	var bpt: int = fmt["bpt"]
	var out := PackedByteArray()
	out.resize(18 * bpt)
	var kind: String = fmt["kind"]
	var layout: String = fmt["layout"]
	var order: Array[int] = fmt["order"]

	for t in 18:
		var off := t * bpt
		var seed_v := layer * 61 + t * 13 + 5
		if kind == "unorm":
			for i in order.size():
				out[off + i] = (seed_v + i * 37) & 0xFF
		elif kind == "sfloat" and layout == "ch16":
			for i in order.size():
				# 216 distinct exact finite binary16 values across all layers, mips, and channels.
				var k := (layer * 18 + t) * 4 + i
				var fv := float(k - 108) / 16.0
				out.encode_u16(off + i * 2, _encode_f16(fv))
		elif kind == "sfloat" and layout == "ch32":
			for i in order.size():
				var k := (layer * 18 + t) * 4 + i
				var fv := float(k - 108) / 32.0
				out.encode_float(off + i * 4, fv)
	return out


func _check_mips_and_layers() -> void:
	var shader := _load_shader_version("res://fetch_array_mips.glsl")
	if not shader.is_valid():
		return
	var pipe := _keep(_rd.compute_pipeline_create(shader), "mips_layers_pipe")
	var sampler := _make_sampler(false)

	var RD := RenderingDevice
	var fmt_ids: Array[RenderingDevice.DataFormat] = [
		RD.DATA_FORMAT_R8_UNORM, # 1 byte/texel
		RD.DATA_FORMAT_R8G8_UNORM, # 2 bytes/texel
		RD.DATA_FORMAT_R8G8B8A8_UNORM, # 4 bytes/texel
		RD.DATA_FORMAT_R16G16B16A16_SFLOAT, # 8 bytes/texel
		RD.DATA_FORMAT_R32G32B32A32_SFLOAT, # 16 bytes/texel
	]

	for fmt_id in fmt_ids:
		var fmt := _find_format(fmt_id)
		var fname: String = fmt["name"]
		if not _rd.texture_is_format_supported_for_usage(fmt_id, USAGE_READBACK):
			_check_skipped.append(fname)
			continue

		var layers_data: Array[PackedByteArray] = []
		var expected_fetch: Array = []
		for layer in 3:
			var lbytes := _make_mip_layer_bytes(fmt, layer)
			layers_data.append(lbytes)
			for t in 18:
				expected_fetch.append(_decode_texel_float(fmt, lbytes, t))

		var tf := RDTextureFormat.new()
		tf.width = 5
		tf.height = 3
		tf.array_layers = 3
		tf.mipmaps = 3
		tf.texture_type = RD.TEXTURE_TYPE_2D_ARRAY
		tf.format = fmt_id
		tf.usage_bits = USAGE_READBACK
		var tex := _keep(_rd.texture_create(tf, RDTextureView.new(), layers_data), fname)
		if not tex.is_valid():
			continue

		var out_buf := _keep(_rd.storage_buffer_create(54 * 16), fname + "_out")
		var uset := _keep(_rd.uniform_set_create([
			_u_sampler_tex(0, sampler, tex),
			_u_storage_buf(1, out_buf),
		], shader, 0), fname + "_uset")
		if not out_buf.is_valid() or not uset.is_valid():
			continue

		var cl := _rd.compute_list_begin()
		_rd.compute_list_bind_compute_pipeline(cl, pipe)
		_rd.compute_list_bind_uniform_set(cl, uset, 0)
		_rd.compute_list_dispatch(cl, 1, 1, 1)
		_rd.compute_list_end()

		_pending += 1
		_expected_count += 1
		var ferr := _rd.buffer_get_data_async(out_buf, _on_fetch_float_readback.bind(fname + " (fetch)", 54, 1, expected_fetch, false, -1.0))
		if ferr != OK:
			_fail_item(fname + " (fetch)", "buffer_get_data_async error %d" % ferr)
			_done_one()

		for layer in 3:
			_pending += 1
			_expected_count += 1
			var rerr := _rd.texture_get_data_async(tex, layer, _on_mip_layer_readback.bind(fname, layer, layers_data[layer], fmt["bpt"]))
			if rerr != OK:
				_fail_item("%s layer %d" % [fname, layer], "texture_get_data_async error %d" % rerr)
				_done_one()


func _on_mip_layer_readback(actual: PackedByteArray, fname: String, layer: int, expected: PackedByteArray, bpt: int) -> void:
	if actual.size() != expected.size():
		_fail_item("%s layer %d" % [fname, layer], "readback size %d, expected %d" % [actual.size(), expected.size()])
		_done_one()
		return
	# Compare mip 0 (5x3 = 15 texels) and mip 1 (2x1 = 2 texels). Mip 2 (1x1,
	# texel #17) is left out of texture_get_data_async comparison because stock
	# Godot 4.7.2 computes `h = STEPIFY(height >> mip, block_h)` without
	# `MAX(1u, ...)` during async download unpack, so `3 >> 2 == 0` skips
	# copying mip 2. Mip 2 is still verified by the compute texelFetch above.
	for t in 17:
		var base := t * bpt
		var got_slice := actual.slice(base, base + bpt)
		var exp_slice := expected.slice(base, base + bpt)
		if got_slice != exp_slice:
			_fail_item("%s layer %d" % [fname, layer], "texel #%d got 0x%s, expected 0x%s" % [t, got_slice.hex_encode(), exp_slice.hex_encode()])
			break
	_done_one()


# ---------------------------------------------------------------------------
# 12. texture_types
# 1D (if supported), 2D array, cube, cube array, and 3D of R8G8B8A8_UNORM.
# ---------------------------------------------------------------------------

func _solid_rgba8(w: int, h: int, r: int, g: int, b: int, a: int) -> PackedByteArray:
	var out := PackedByteArray()
	out.resize(w * h * 4)
	for i in w * h:
		out[i * 4 + 0] = r
		out[i * 4 + 1] = g
		out[i * 4 + 2] = b
		out[i * 4 + 3] = a
	return out


func _rgba8_float(r: int, g: int, b: int, a: int) -> Array[float]:
	return [float(r) / 255.0, float(g) / 255.0, float(b) / 255.0, float(a) / 255.0]


func _dispatch_type_sample(version: StringName, sampler: RID, tex: RID,
		label: String, expected: Array) -> void:
	var shader := _load_shader_version("res://sample_types.glsl", version)
	if not shader.is_valid():
		return
	var pipe := _keep(_rd.compute_pipeline_create(shader), label + "_pipe")
	var out_buf := _keep(_rd.storage_buffer_create(expected.size() * 16), label + "_out")
	var uset := _keep(_rd.uniform_set_create([
		_u_sampler_tex(0, sampler, tex),
		_u_storage_buf(1, out_buf),
	], shader, 0), label + "_uset")
	if not pipe.is_valid() or not out_buf.is_valid() or not uset.is_valid():
		return

	var cl := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl, pipe)
	_rd.compute_list_bind_uniform_set(cl, uset, 0)
	_rd.compute_list_dispatch(cl, 1, 1, 1)
	_rd.compute_list_end()

	_pending += 1
	_expected_count += 1
	var err := _rd.buffer_get_data_async(out_buf, _on_fetch_float_readback.bind(label, expected.size(), 1, expected, false, -1.0))
	if err != OK:
		_fail_item(label, "buffer_get_data_async error %d" % err)
		_done_one()


func _check_texture_types() -> void:
	var RD := RenderingDevice
	var fmt_id := RD.DATA_FORMAT_R8G8B8A8_UNORM
	if not _rd.texture_is_format_supported_for_usage(fmt_id, USAGE_SAMPLE_UPDATE):
		_check_skipped.append("R8G8B8A8_UNORM")
		return
	var sampler := _make_sampler(false)

	# 1D texture (4x1).
	var d1 := PackedByteArray([
		20, 40, 60, 255,
		80, 100, 120, 200,
		140, 160, 180, 150,
		200, 220, 240, 100,
	])
	var tf1 := RDTextureFormat.new()
	tf1.width = 4
	tf1.height = 1
	tf1.texture_type = RD.TEXTURE_TYPE_1D
	tf1.format = fmt_id
	tf1.usage_bits = USAGE_SAMPLE_UPDATE
	var tex1 := _rd.texture_create(tf1, RDTextureView.new(), [d1])
	if tex1.is_valid():
		_resources.append(tex1)
		var exp1: Array = [
			_rgba8_float(20, 40, 60, 255),
			_rgba8_float(80, 100, 120, 200),
			_rgba8_float(140, 160, 180, 150),
			_rgba8_float(200, 220, 240, 100),
		]
		_dispatch_type_sample(&"t1d", sampler, tex1, "TEXTURE_TYPE_1D", exp1)
	else:
		_check_skipped.append("TEXTURE_TYPE_1D")

	# 2D array (4x4, 3 layers).
	var arr_data: Array[PackedByteArray] = [
		_solid_rgba8(4, 4, 30, 60, 90, 255),
		_solid_rgba8(4, 4, 120, 150, 180, 200),
		_solid_rgba8(4, 4, 210, 230, 250, 140),
	]
	var tf_arr := RDTextureFormat.new()
	tf_arr.width = 4
	tf_arr.height = 4
	tf_arr.array_layers = 3
	tf_arr.texture_type = RD.TEXTURE_TYPE_2D_ARRAY
	tf_arr.format = fmt_id
	tf_arr.usage_bits = USAGE_SAMPLE_UPDATE
	var tex_arr := _keep(_rd.texture_create(tf_arr, RDTextureView.new(), arr_data), "TEXTURE_TYPE_2D_ARRAY")
	if tex_arr.is_valid():
		_dispatch_type_sample(&"t2d_arr", sampler, tex_arr, "TEXTURE_TYPE_2D_ARRAY", [
			_rgba8_float(30, 60, 90, 255),
			_rgba8_float(120, 150, 180, 200),
			_rgba8_float(210, 230, 250, 140),
		])

	# Cube (4x4, 6 faces: +X, -X, +Y, -Y, +Z, -Z).
	var cube_data: Array[PackedByteArray] = []
	var cube_exp: Array = []
	for f in 6:
		var r := 30 + f * 35
		var g := 220 - f * 30
		var b := 50 + f * 25
		var a := 255 - f * 20
		cube_data.append(_solid_rgba8(4, 4, r, g, b, a))
		cube_exp.append(_rgba8_float(r, g, b, a))
	var tf_cube := RDTextureFormat.new()
	tf_cube.width = 4
	tf_cube.height = 4
	tf_cube.array_layers = 6
	tf_cube.texture_type = RD.TEXTURE_TYPE_CUBE
	tf_cube.format = fmt_id
	tf_cube.usage_bits = USAGE_SAMPLE_UPDATE
	var tex_cube := _keep(_rd.texture_create(tf_cube, RDTextureView.new(), cube_data), "TEXTURE_TYPE_CUBE")
	if tex_cube.is_valid():
		_dispatch_type_sample(&"tcube", sampler, tex_cube, "TEXTURE_TYPE_CUBE", cube_exp)

	# Cube array (4x4, 2 cubes = 12 layers).
	var ca_data: Array[PackedByteArray] = []
	var ca_exp: Array = []
	for layer in 12:
		var r := 15 + layer * 20
		var g := 240 - layer * 18
		var b := 40 + (layer % 6) * 35
		var a := 250 - layer * 12
		ca_data.append(_solid_rgba8(4, 4, r, g, b, a))
		ca_exp.append(_rgba8_float(r, g, b, a))
	var tf_ca := RDTextureFormat.new()
	tf_ca.width = 4
	tf_ca.height = 4
	tf_ca.array_layers = 12
	tf_ca.texture_type = RD.TEXTURE_TYPE_CUBE_ARRAY
	tf_ca.format = fmt_id
	tf_ca.usage_bits = USAGE_SAMPLE_UPDATE
	var tex_ca := _keep(_rd.texture_create(tf_ca, RDTextureView.new(), ca_data), "TEXTURE_TYPE_CUBE_ARRAY")
	if tex_ca.is_valid():
		_dispatch_type_sample(&"tcube_arr", sampler, tex_ca, "TEXTURE_TYPE_CUBE_ARRAY", ca_exp)

	# 3D texture (4x4x4).
	var d3 := PackedByteArray()
	var exp3: Array = []
	for z in 4:
		var r := 40 + z * 55
		var g := 210 - z * 45
		var b := 70 + z * 40
		var a := 255 - z * 30
		d3.append_array(_solid_rgba8(4, 4, r, g, b, a))
		exp3.append(_rgba8_float(r, g, b, a))
	var tf3 := RDTextureFormat.new()
	tf3.width = 4
	tf3.height = 4
	tf3.depth = 4
	tf3.texture_type = RD.TEXTURE_TYPE_3D
	tf3.format = fmt_id
	tf3.usage_bits = USAGE_SAMPLE_UPDATE
	var tex3 := _keep(_rd.texture_create(tf3, RDTextureView.new(), [d3]), "TEXTURE_TYPE_3D")
	if tex3.is_valid():
		_dispatch_type_sample(&"t3d", sampler, tex3, "TEXTURE_TYPE_3D", exp3)


# These descriptors must be rejected before WebGPU creates an invalid resource.
# Other backends may support them.
func _check_webgpu_texture_shapes() -> void:
	if RenderingServer.get_current_rendering_driver_name() != "webgpu":
		_check_skip_reason = "WebGPU-specific texture restrictions"
		return

	var fmt := RDTextureFormat.new()
	fmt.width = 4
	fmt.height = 4
	fmt.format = RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM
	fmt.usage_bits = RenderingDevice.TEXTURE_USAGE_COLOR_ATTACHMENT_BIT
	fmt.texture_type = RenderingDevice.TEXTURE_TYPE_1D
	_expect_invalid_texture(fmt, "1D color attachment")

	fmt.usage_bits = RenderingDevice.TEXTURE_USAGE_SAMPLING_BIT
	fmt.format = RenderingDevice.DATA_FORMAT_D32_SFLOAT
	_expect_invalid_texture(fmt, "1D depth texture")

	for compressed in [RenderingDevice.DATA_FORMAT_BC1_RGB_UNORM_BLOCK,
			RenderingDevice.DATA_FORMAT_ETC2_R8G8B8_UNORM_BLOCK,
			RenderingDevice.DATA_FORMAT_ASTC_4x4_UNORM_BLOCK]:
		if _rd.texture_is_format_supported_for_usage(compressed, fmt.usage_bits):
			fmt.format = compressed
			_expect_invalid_texture(fmt, "compressed 1D format %d" % compressed)

	fmt.format = RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM
	_keep(_rd.texture_create(fmt, RDTextureView.new()), "ordinary sampled 1D texture")

	fmt.usage_bits = RenderingDevice.TEXTURE_USAGE_COLOR_ATTACHMENT_BIT
	fmt.texture_type = RenderingDevice.TEXTURE_TYPE_2D_ARRAY
	fmt.array_layers = 2
	fmt.samples = RenderingDevice.TEXTURE_SAMPLES_4
	_expect_invalid_texture(fmt, "multisampled 2D array")

	fmt.texture_type = RenderingDevice.TEXTURE_TYPE_2D
	fmt.array_layers = 1
	fmt.mipmaps = 2
	_expect_invalid_texture(fmt, "multisampled mip chain")
	fmt.mipmaps = 1
	_keep(_rd.texture_create(fmt, RDTextureView.new()), "ordinary multisampled 2D attachment")

	# Only 4x exists, only for attachments, and not for every format.
	const COLOR := RenderingDevice.TEXTURE_USAGE_COLOR_ATTACHMENT_BIT
	const DEPTH := RenderingDevice.TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
	const STORAGE := RenderingDevice.TEXTURE_USAGE_STORAGE_BIT
	const SAMPLED := RenderingDevice.TEXTURE_USAGE_SAMPLING_BIT
	for item in [
		["rgba8 color", RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, COLOR, true],
		["rgba16f color and sampled", RenderingDevice.DATA_FORMAT_R16G16B16A16_SFLOAT, COLOR | SAMPLED, true],
		["d32 depth", RenderingDevice.DATA_FORMAT_D32_SFLOAT, DEPTH, true],
		["rgba8 sampled only", RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, SAMPLED, false],
		["rgba8 color and storage", RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, COLOR | STORAGE, false],
		["r32ui color", RenderingDevice.DATA_FORMAT_R32_UINT, COLOR, false],
		["rgba32f color", RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT, COLOR, false],
	]:
		fmt.format = item[1]
		fmt.usage_bits = item[2]
		fmt.samples = RenderingDevice.TEXTURE_SAMPLES_8
		var expected := RenderingDevice.TEXTURE_SAMPLES_4 if item[3] else RenderingDevice.TEXTURE_SAMPLES_1
		var samples := _rd.texture_get_nearest_supported_samples(fmt)
		if samples != expected:
			_fail_item(item[0], "nearest sample count is %d, expected %d" % [samples, expected])
		_keep(_rd.texture_create(fmt, RDTextureView.new()), "%s with 8 samples requested" % item[0])


func _expect_invalid_texture(fmt: RDTextureFormat, label: String) -> void:
	var rid := _rd.texture_create(fmt, RDTextureView.new())
	if rid.is_valid():
		_resources.append(rid)
		_fail_item(label, "invalid WebGPU descriptor returned a valid RID")
