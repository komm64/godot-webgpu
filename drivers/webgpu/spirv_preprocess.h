/**************************************************************************/
/*  spirv_preprocess.h                                                    */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/* Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.                  */
/*                                                                        */
/* Permission is hereby granted, free of charge, to any person obtaining  */
/* a copy of this software and associated documentation files (the        */
/* "Software"), to deal in the Software without restriction, including    */
/* without limitation the rights to use, copy, modify, merge, publish,    */
/* distribute, sublicense, and/or sell copies of the Software, and to     */
/* permit persons to whom the Software is furnished to do so, subject to  */
/* the following conditions:                                              */
/*                                                                        */
/* The above copyright notice and this permission notice shall be         */
/* included in all copies or substantial portions of the Software.        */
/*                                                                        */
/* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,        */
/* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF     */
/* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. */
/* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY   */
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,   */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

#pragma once

#include "core/templates/vector.h"

#include <cstdint>
#include <cstring>
#include <string>

namespace spirv_preprocess {

// Result struct for fix_depth2_images, which returns both the modified
// SPIR-V bytes and a list of (image_type_id, dim, arrayed) tuples for
// any depth=2 images that were changed.
struct DepthImageFixResult {
	Vector<uint8_t> bytes;
	struct DepthImageInfo {
		uint32_t image_type_id;
		uint32_t dim;
		uint32_t arrayed;
	};
	Vector<DepthImageInfo> depth_images;
};

// Evaluate OpSpecConstantOp instructions with default values and replace
// them with regular OpConstant instructions. Also converts OpSpecConstant*
// to their non-specialization equivalents and strips SpecId decorations.
Vector<uint8_t> freeze_spec_constant_ops(const Vector<uint8_t> &p_bytes);

// Convert push-constant variables to storage buffer (read-only) at
// descriptor set 3, binding 120 (the ring-buffer slot used by the
// WebGPU backend).
Vector<uint8_t> convert_push_constants_to_uniforms(const Vector<uint8_t> &p_bytes);

// Rewrite OpCopyLogical (SPIR-V 1.4+) to OpCopyObject.
// OpCopyLogical copies between logically equivalent struct types with
// different decorations; OpCopyObject is the simpler equivalent.
Vector<uint8_t> rewrite_copy_logical(const Vector<uint8_t> &p_bytes);

// Rewrite OpTerminateInvocation (SPV_KHR_terminate_invocation) to OpKill.
// OpTerminateInvocation has defined helper-invocation semantics but some
// frontends do not support it; OpKill is the SPIR-V 1.0 equivalent.
Vector<uint8_t> rewrite_terminate_invocation(const Vector<uint8_t> &p_bytes);

// Split combined image+sampler variables into separate image and sampler
// variables. Rewrites bindings (original binding N becomes sampler=N*2,
// image=N*2+1), inserts new types/variables, and replaces OpLoad of
// combined vars with separate loads + OpSampledImage.
Vector<uint8_t> split_combined_samplers(const Vector<uint8_t> &p_bytes);

// Fix OpTypeImage with depth=2 (unknown) by setting depth=1 (explicit
// depth). Returns the modified bytes and info about changed image types.
DepthImageFixResult fix_depth2_images(const Vector<uint8_t> &p_bytes);

// Negate the Y component of gl_Position in vertex shaders.
// Compensates for the difference between Vulkan's Y-down NDC (which
// Godot's GLSL shaders target) and WebGPU's Y-up NDC.
// Without this, all rendered content appears flipped vertically.
// Tint has no built-in coordinate space adjustment option, so this
// is done as a SPIR-V preprocessing pass instead.
Vector<uint8_t> negate_position_y(const Vector<uint8_t> &p_bytes);

// Strip OpDecorate/OpMemberDecorate for decorations unsupported by Tint:
// Restrict (19) — memory hint from glslang, no WGSL equivalent.
// Volatile (21) — on Forward+'s volumetric fog buffers; WGSL storage
//   accesses already reach memory (no caching across invocations to defeat).
// InputAttachmentIndex (43) — Vulkan subpass inputs, no WebGPU equivalent.
Vector<uint8_t> strip_restrict_decoration(const Vector<uint8_t> &p_bytes);

// Turn a BuiltIn input that WGSL lacks and Tint rejects into a Private
// variable, which reads as zero/false:
// - PointCoord (16): the renderers emulate point size with quads when
//   SUPPORTS_POINT_SIZE is false, so gl_PointCoord only remains in branches
//   that never run.
// - HelperInvocation (23): Forward+'s cluster_render.glsl skips helper
//   invocations' atomics with it. Helper invocations' writes have no effect,
//   so reading false is safe (as with sc_use_helper_check off on Apple).
Vector<uint8_t> privatize_builtin_input(const Vector<uint8_t> &p_bytes, uint32_t p_builtin);

// Lower subgroup operations as if each subgroup had one invocation: a
// broadcast or a reduction returns its own value, a ballot sets bit 0 when
// the predicate holds. Tint's SPIR-V reader doesn't take them and WebGPU
// subgroups are optional. Forward+ uses them only to merge work across
// invocations, so the result is the same, without that saving.
Vector<uint8_t> lower_subgroup_ops(const Vector<uint8_t> &p_bytes);

// Replace OpMemoryBarrier with OpNop. Tint does not support
// OpMemoryBarrier (SPIR-V 225); WGSL has no direct equivalent.
// workgroupBarrier() (from OpControlBarrier) covers synchronization.
Vector<uint8_t> strip_memory_barrier(const Vector<uint8_t> &p_bytes);

// Replace OpIsNan and OpIsInf (from GLSL isnan()/isinf()), which Tint does
// not translate: isnan(x) becomes !(x == x) and isinf(x) becomes
// x > FLT_MAX || x < -FLT_MAX, for 32-bit float scalars and vectors.
Vector<uint8_t> rewrite_is_inf_nan(const Vector<uint8_t> &p_bytes);

// Replace non-finite (infinity, NaN) float constants with FLT_MAX/MIN.
// Tint asserts std::isfinite on all float literal values.
Vector<uint8_t> fix_nonfinite_literals(const Vector<uint8_t> &p_bytes);

// Texture arrays (`texture3D sdf_cascades[8]`) become one variable per element
// so a dynamic index reads the right element: element 0 keeps the array's
// binding, element k (1 .. ARRAY_ELEMENTS_MAX - 1) moves to
// array_element_binding(binding, k). Indexing turns into a switch over the
// elements. Only TEXTURE uniforms (even bindings after split_combined_samplers)
// are expanded, and only as many elements as fit p_texture_budget sampled
// textures per stage; the rest keep the old single-element flattening.
inline constexpr uint32_t ARRAY_ELEMENTS_MAX = 16;
inline constexpr uint32_t ARRAY_ELEMENT_BINDING_BASE = 600;
inline constexpr uint32_t MIN_TEXTURE_BUDGET = 16;
inline constexpr uint32_t DEFAULT_TEXTURE_BUDGET = 48;
inline constexpr uint32_t array_element_binding(uint32_t p_binding, uint32_t p_index) {
	return ARRAY_ELEMENT_BINDING_BASE + (p_binding / 2) * ARRAY_ELEMENTS_MAX + p_index;
}
Vector<uint8_t> expand_texture_arrays(const Vector<uint8_t> &p_bytes, uint32_t p_texture_budget, bool *r_budget_dependent = nullptr);
// Sampled textures a stage may use (maxSampledTexturesPerShaderStage), capped
// at DEFAULT_TEXTURE_BUDGET. prepare_for_tint passes it to expand_texture_arrays.
void set_texture_budget(uint32_t p_budget);
uint32_t get_texture_budget();

// Unwrap arrays of handle types (images, samplers, sampled images)
// into single variables. Tint does not support arrays of handle types.
// Rewrites pointer types, removes access chains, and updates loads.
Vector<uint8_t> flatten_binding_arrays(const Vector<uint8_t> &p_bytes);

// Assign an explicit storage format to formatless storage images
// (GL_EXT_shader_image_load_formatted / SpvImageFormatUnknown). WGSL requires
// an explicit texel format on every texture_storage_* declaration.
Vector<uint8_t> fix_unknown_storage_image_format(const Vector<uint8_t> &p_bytes);

// Lower 2D r32ui/r32i storage images that use OpImageTexelPointer (image
// atomics) to StorageBuffer structs ({stride, width, height, pad, data[]})
// so Tint can translate them to WGSL buffer atomics. The driver copies the
// texture to/from a backing buffer around compute dispatches.
Vector<uint8_t> lower_image_atomics(const Vector<uint8_t> &p_bytes);
// Lowers atomics on images lower_image_atomics() can't take (e.g. 3D) to a texel read and
// write, like the shaders' NO_IMAGE_ATOMICS fallbacks. Returns the input when another use remains.
Vector<uint8_t> lower_image_atomics_to_read_write(const Vector<uint8_t> &p_bytes);

// Infer read-only storage buffers by analyzing write operations.
// Adds OpDecorate NonWritable to StorageBuffer variables that are never
// written to (no OpStore, OpAtomicStore, OpCopyMemory, etc.). This allows
// Tint to emit var<storage, read> instead of var<storage, read_write>.
Vector<uint8_t> infer_readonly_storage(const Vector<uint8_t> &p_bytes);

// Inline every call to a function whose parameter or return type is an
// opaque type (Image, Sampler, or SampledImage) using SPIRV-Tools' own
// CreateInlineOpaquePass(), rather than a hand-rolled SPIR-V rewrite.
//
// Works around a real bug in Tint's SPIR-V reader: when a texture is
// forwarded through a helper function that itself has multiple call
// sites, Tint's ConvertUserCall (thirdparty/tint/.../lower/texture.cc)
// can leave the *original*, un-forked function body reachable -- a
// second call site's argument-resolution chain isn't always discovered
// independently of the first, so the original is never destroyed, and
// its still-unresolved texture-typed FunctionParam later crashes Tint
// with `internal compiler error: TINT_ASSERT(tex_ty)` deep in
// ProcessCoords. See webgpu_notes/TASKS.md Task 8.2 for the full
// investigation (including a from-first-principles attempt to patch
// Tint directly, which turned out to require Tint's destroy-check to
// reason transitively about caller liveness -- bigger, riskier surgery
// on code every shader compile depends on). Removing texture-parameter
// helper functions before Tint ever sees them sidesteps the whole bug
// class instead.
//
// Must run before any pass that restructures texture/sampler bindings
// (e.g. split_combined_samplers) so those passes only ever see the
// post-inlining, flattened form -- this is why it runs first in the
// pipeline.
Vector<uint8_t> inline_opaque_functions(const Vector<uint8_t> &p_bytes);

// Strip OpDecorate NonReadable from StorageBuffer-class variables (leaves
// it untouched on images/textures, where WGSL's write-only storage
// texture mode is valid and Tint handles it fine).
//
// GLSL's `writeonly buffer` qualifier (used e.g. by skeleton.glsl's
// dst_vertices and particles_copy.glsl's Transforms output buffers) makes
// glslang emit NonReadable on the SPIR-V variable. Tint's WGSL writer then
// tries to emit `var<storage, write>` for it -- but WGSL storage buffers
// only support `read` or `read_write`, never a write-only access mode
// (unlike storage textures). This produces a hard Tint error: "vars in
// the 'storage' address space must have access 'read' or 'read-write'".
// Since WGSL can't express write-only buffers at all, the only fix is to
// stop asking for it -- treat these buffers as read_write in the
// generated WGSL, which is semantically equivalent from the shader's
// perspective (it never reads from them anyway).
Vector<uint8_t> strip_writeonly_storage_decoration(const Vector<uint8_t> &p_bytes);

// Move the constant first stored to a function-scope array variable into the
// variable's initializer, when that store is the variable's first use and
// sits in the function's entry block. Tint then writes `var a = array(...)`
// instead of `var a : array<...>;` plus a later `a = array(...)`; Firefox
// (wgpu, D3D12) on Intel GPUs reads the latter's dynamically indexed
// elements wrong (Godot's canvas quads collapse).
Vector<uint8_t> initialize_local_arrays(const Vector<uint8_t> &p_bytes);

// Remove resource (UniformConstant/Uniform/StorageBuffer) global variables
// -- and any code that becomes dead as a result -- that this stage's entry
// point never actually reads, via SPIRV-Tools' CreateAggressiveDCEPass().
//
// Godot compiles each shader stage from the same GLSL source with shared
// uniform/texture declarations pulled in via common includes. A texture
// sampled only by the fragment shader is still *declared* as a global in
// the vertex-stage SPIR-V module -- the declaration is textually
// unconditional in the shared header, even though the vertex entry point's
// code never touches it. Left un-eliminated, that declaration survives
// unchanged all the way to Tint's WGSL output, making the driver's
// per-stage WGSL scan (wgsl_binding_stages in
// rendering_device_driver_webgpu.cpp) see it as "used by this stage" and
// mark its WGPUBindGroupLayoutEntry visible to that stage -- overcounting
// it against that stage's resource limits. See webgpu_notes/TASKS.md
// Task 8.7: SceneForwardMobileShaderRD's vertex stage was claiming 18
// samplers (exceeding WebGPU's 16-per-stage floor) purely from unused
// declarations pulled in from shared includes; only its fragment stage
// actually samples that many.
//
// preserve_interface=true so Input/Output variables (vertex attributes,
// gl_Position, etc.) are never touched -- only resource globals are
// eligible for removal. preserve_spec_constants=true so specialization
// constants stay declared regardless of per-stage usage (matches the
// existing override-ID handling in shader_create_from_container(), which
// already tolerates unreferenced overrides). Runs last in the pipeline
// (after every binding-index-rewriting pass) so it only ever sees, and
// only ever needs to react to, the final preprocessed form.
Vector<uint8_t> eliminate_dead_resources(const Vector<uint8_t> &p_bytes);

// The WebGPU-unsupported feature the module uses (multiview's gl_ViewIndex,
// image atomics, 64-bit floats, integers other than 32-bit), or nullptr. Tint stops the process on these instead of
// reporting an error. Godot only picks such variants when the device reports
// the feature, but the shader baker translates every variant.
const char *find_unsupported_feature(const Vector<uint8_t> &p_bytes);

// True when the module declares any specialization constant.
bool has_spec_constants(const Vector<uint8_t> &p_bytes);

// True when Tint can turn every specialization constant into a WGSL override:
// it maps scalar OpSpecConstant* and OpSpecConstantOp, but not composites.
bool spec_constants_fit_overrides(const Vector<uint8_t> &p_bytes);

// Run every pass above, in order, to turn glslang SPIR-V into input Tint
// accepts. The driver and the wgsl_cli precompile tool both use this.
// Specialization constants are kept for Tint to turn into WGSL overrides, so
// pipelines can set them without translating the shader again, unless
// p_freeze_spec_constants bakes in their default values instead.
Vector<uint8_t> prepare_for_tint(const Vector<uint8_t> &p_bytes, bool p_freeze_spec_constants, bool *r_budget_dependent = nullptr);

// First line of WGSL translated with frozen specialization constants. The
// driver translates such stages again for every specialization.
inline constexpr char FROZEN_SPEC_CONSTANTS_MARKER[] = "// Specialization constants frozen to their defaults.\n";

inline bool has_frozen_spec_constants(const char *p_wgsl) {
	return std::strncmp(p_wgsl, FROZEN_SPEC_CONSTANTS_MARKER, sizeof(FROZEN_SPEC_CONSTANTS_MARKER) - 1) == 0;
}

// Keep the marker with the WGSL across the precompiled table and both caches.
// It follows the frozen-constants marker, which must stay on the first line.
std::string wgsl_markers(bool p_frozen, bool p_budget_dependent);
bool has_texture_budget(const char *p_wgsl);
bool matches_texture_budget(const char *p_wgsl, uint32_t p_budget);

} // namespace spirv_preprocess
