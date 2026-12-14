/**************************************************************************/
/*  rendering_device_driver_webgpu.cpp                                    */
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

#ifdef WEBGPU_ENABLED

#include "rendering_device_driver_webgpu.h"
#include "rendering_context_driver_webgpu.h"
#include "rendering_shader_container_webgpu.h"
#include "pixel_formats_webgpu.h"
#include "spirv_preprocess.h"
#include "spirv_to_wgsl.h"

#include "core/config/project_settings.h"
#include "core/io/dir_access.h"
#include "core/io/file_access.h"
#include "core/object/worker_thread_pool.h"
#include "core/os/mutex.h"
#include "core/os/os.h"
#include "core/templates/hash_map.h"
#include "core/templates/safe_refcount.h"
#include "core/version.h"
#include "core/templates/hashfuncs.h"

#include "platform/web/web_jspi.h"

#include <cstdio>
#include <webgpu/webgpu.h>
#include <emscripten/emscripten.h>
#include <cstdlib>
#include <cstring>
#include <vector>

// Releasing a WebGPU object only drops the JS reference; its GPU memory waits
// for the garbage collector, which does not keep up with per-frame churn (on
// D3D12 each small buffer holds at least 64 KB, #80). So owned buffers and
// query sets are destroyed when freed. RD defers driver frees until the
// frame's GPU work completed, and in-flight submissions keep their resources.
// Do not use these on a buffer an unsubmitted command encoder may still use.
static inline void _wgpu_buffer_free(WGPUBuffer p_buffer) {
	wgpuBufferDestroy(p_buffer);
	wgpuBufferRelease(p_buffer);
}

static inline void _wgpu_query_set_free(WGPUQuerySet p_query_set) {
	wgpuQuerySetDestroy(p_query_set);
	wgpuQuerySetRelease(p_query_set);
}

// Define WEBGPU_VERBOSE to enable diagnostic console.log prints in the browser.
// These are disabled by default for production builds.
// #define WEBGPU_VERBOSE

#ifdef WEBGPU_VERBOSE
#define WEBGPU_DIAG(...) EM_ASM(__VA_ARGS__)
#define WEBGPU_DIAG_INT(...) EM_ASM_INT(__VA_ARGS__)
#else
#define WEBGPU_DIAG(...) ((void)0)
#define WEBGPU_DIAG_INT(...) 0
#endif

// Forward declaration for timestamp readback callback (defined below command_timestamp_query_pool_reset).
static void _timestamp_readback_callback(WGPUMapAsyncStatus p_status, WGPUStringView p_message, void *p_userdata1, void *p_userdata2);

static void _fence_work_done(void *p_userdata) {
	WGFence *fence = (WGFence *)p_userdata;
	if (!fence) {
		return;
	}

	fence->work_done_pending = false;

	// Fence was freed while this callback was in flight — clean up.
	if (fence->freed) {
		delete fence;
		return;
	}

	fence->signaled = true;
}

// Emscripten 4.x uses the three-argument callback while 5.x adds a message.
// Keep both overloads so assignment to WGPUQueueWorkDoneCallback selects the
// signature declared by the active WebGPU headers.
[[maybe_unused]] static void _fence_work_done_callback(WGPUQueueWorkDoneStatus p_status, void *p_userdata1, void *p_userdata2) {
	(void)p_status;
	(void)p_userdata2;
	_fence_work_done(p_userdata1);
}

[[maybe_unused]] static void _fence_work_done_callback(WGPUQueueWorkDoneStatus p_status, WGPUStringView p_message, void *p_userdata1, void *p_userdata2) {
	(void)p_status;
	(void)p_message;
	(void)p_userdata2;
	_fence_work_done(p_userdata1);
}

// Parse "@group(G[u]) @binding(B[u])" from a WGSL string.
// Handles the optional 'u'/'i' suffix that Tint emits for integer literals.
// Returns true and sets r_grp/r_bnd on success.
bool RenderingDeviceDriverWebGPU::_storage_format_supports_read_write(const char *p_wgsl_format, size_t p_len) const {
	if (!has_rw_storage_textures) {
		return false;
	}
	static const char *always[] = { "r32float", "r32uint", "r32sint" };
	static const char *tier2[] = { "r8unorm", "r8uint", "r8sint", "rgba8unorm", "rgba8uint", "rgba8sint",
		"r16uint", "r16sint", "r16float", "rgba16uint", "rgba16sint", "rgba16float",
		"rgba32uint", "rgba32sint", "rgba32float" };
	for (const char *f : always) {
		if (strlen(f) == p_len && strncmp(f, p_wgsl_format, p_len) == 0) {
			return true;
		}
	}
	if (has_texture_formats_tier2) {
		for (const char *f : tier2) {
			if (strlen(f) == p_len && strncmp(f, p_wgsl_format, p_len) == 0) {
				return true;
			}
		}
	}
	return false;
}

// True when every read_write storage texture declared in the WGSL can be bound
// as read_write directly, so the shader does not need the write + read-shadow split.
bool RenderingDeviceDriverWebGPU::_wgsl_read_write_storage_supported(const char *p_wgsl) const {
	for (const char *p = strstr(p_wgsl, "texture_storage_"); p; p = strstr(p + 1, "texture_storage_")) {
		const char *lt = strchr(p, '<');
		const char *gt = lt ? strchr(lt, '>') : nullptr;
		const char *comma = lt ? strchr(lt, ',') : nullptr;
		if (!gt || !comma || comma > gt) {
			continue;
		}
		const char *acc = comma + 1;
		while (*acc == ' ') {
			acc++;
		}
		if (strncmp(acc, "read_write", 10) != 0) {
			continue;
		}
		const char *fmt = lt + 1;
		while (*fmt == ' ') {
			fmt++;
		}
		const char *fmt_end = comma;
		while (fmt_end > fmt && fmt_end[-1] == ' ') {
			fmt_end--;
		}
		if (!_storage_format_supports_read_write(fmt, fmt_end - fmt)) {
			return false;
		}
	}
	return true;
}

static bool parse_group_binding(const char *p, unsigned int &r_grp, unsigned int &r_bnd) {
	if (strncmp(p, "@group(", 7) != 0) {
		return false;
	}
	const char *g = p + 7;
	char *end = nullptr;
	unsigned long grp = strtoul(g, &end, 10);
	if (end == g) {
		return false;
	}
	if (*end == 'u' || *end == 'i') {
		end++;
	}
	if (*end != ')') {
		return false;
	}
	end++; // skip ')'
	while (*end == ' ') {
		end++;
	}
	if (strncmp(end, "@binding(", 9) != 0) {
		return false;
	}
	const char *b = end + 9;
	unsigned long bnd = strtoul(b, &end, 10);
	if (end == b) {
		return false;
	}
	if (*end == 'u' || *end == 'i') {
		end++;
	}
	if (*end != ')') {
		return false;
	}
	r_grp = (unsigned int)grp;
	r_bnd = (unsigned int)bnd;
	return true;
}

// WebGPU forbids writable storage buffers in vertex shaders, and Tint emits
// read_write for every SSBO without NonWritable. Demote them to read in render
// stages (same string length), except in fragment WGSL for bindings in
// p_fragment_only, so fragment shaders can still write those.
// Texture array elements past 0 that have their own binding (see
// spirv_preprocess::expand_texture_arrays), for an array of p_length.
static uint32_t _texture_array_extra_count(uint32_t p_binding, uint32_t p_length) {
	if (p_length < 2 || spirv_preprocess::array_element_binding(p_binding, spirv_preprocess::ARRAY_ELEMENTS_MAX - 1) >= 1000) {
		return 0;
	}
	return MIN(p_length, spirv_preprocess::ARRAY_ELEMENTS_MAX) - 1;
}

static void _demote_render_storage(char *p_wgsl, bool p_fragment, const LocalVector<uint32_t> &p_fragment_only) {
	char *q = p_wgsl;
	while ((q = strstr(q, "var<storage, read_write>")) != nullptr) {
		bool demote = true;
		if (p_fragment) {
			const char *decl = q;
			while (decl > p_wgsl && decl > q - 64 && strncmp(decl, "@group(", 7) != 0) {
				decl--;
			}
			unsigned int grp = 0, bnd = 0;
			demote = !(parse_group_binding(decl, grp, bnd) && p_fragment_only.has(((uint32_t)grp << 16) | (uint32_t)bnd));
		}
		if (demote) {
			memcpy(q, "var<storage, read>      ", 24);
		}
		q += 24;
	}
}

static bool _wgsl_ident_char(char p_c) {
	return p_c == '_' || (p_c >= 'a' && p_c <= 'z') || (p_c >= 'A' && p_c <= 'Z') || (p_c >= '0' && p_c <= '9');
}

// WebGPU samples a depth texture only through a non-filtering or comparison
// sampler; Vulkan takes any sampler. Godot reads the shadow atlas through
// SAMPLER_LINEAR_CLAMP, the sampler that fog, lightmaps and the screen-space
// buffers also use, so making that binding non-filtering turns all of them
// nearest. Instead, every plain sample of a depth texture (a global, or a
// function parameter of depth type) takes a nearest sampler of its own, at
// p_binding in one group, and the original sampler binding stays filtering.
// r_group holds that group: when it is empty, the lowest group of a depth
// texture is chosen and inserted, so all stages and specializations of a shader
// agree. Returns the WGSL, reallocated when changed.
static char *_split_depth_samplers(char *p_wgsl, uint32_t p_binding, HashSet<uint32_t> &r_group) {
	if (strstr(p_wgsl, "texture_depth_") == nullptr) {
		return p_wgsl;
	}
	auto skip_spaces = [](const char *p_c) {
		while (*p_c == ' ' || *p_c == '\n' || *p_c == '\t') {
			p_c++;
		}
		return p_c;
	};
	auto ident_end = [](const char *p_c) {
		while (_wgsl_ident_char(*p_c)) {
			p_c++;
		}
		return p_c;
	};
	auto is_depth_type = [](const char *p_type) {
		return strncmp(p_type, "texture_depth_", 14) == 0 && strncmp(p_type, "texture_depth_multisampled", 26) != 0;
	};

	// Global declarations: "@group(G) @binding(B) var NAME : TYPE;".
	const char *first_decl = nullptr;
	HashSet<String> depth_globals;
	uint32_t depth_group = UINT32_MAX;
	for (const char *q = strstr(p_wgsl, "@group("); q != nullptr; q = strstr(q + 1, "@group(")) {
		unsigned int grp = 0, bnd = 0;
		const char *semi = strchr(q, ';');
		const char *var = strstr(q, " var ");
		if (!parse_group_binding(q, grp, bnd) || semi == nullptr || var == nullptr || var > semi) {
			continue;
		}
		if (first_decl == nullptr) {
			first_decl = q;
		}
		const char *name = var + 5;
		const char *name_end = ident_end(name);
		const char *type = name_end;
		while (*type == ' ' || *type == ':') {
			type++;
		}
		if (is_depth_type(type)) {
			depth_globals.insert(String::utf8(name, (int)(name_end - name)));
			depth_group = MIN(depth_group, (uint32_t)grp);
		}
	}
	if (first_decl == nullptr || (depth_globals.is_empty() && r_group.is_empty())) {
		return p_wgsl;
	}

	// Sampler arguments of plain sample calls on a depth texture. textureGather
	// on a depth texture takes (texture, sampler, ...) too; handle arguments are
	// always plain identifiers.
	LocalVector<const char *> sampler_args;
	HashSet<String> depth_params; // Of the function being scanned.
	static const char *const fns[] = { "textureSample(", "textureSampleLevel(", "textureSampleBias(", "textureSampleGrad(", "textureGather(" };
	for (const char *p = first_decl; *p; p++) {
		if (p > p_wgsl && _wgsl_ident_char(p[-1])) {
			continue;
		}
		if (strncmp(p, "fn ", 3) == 0) {
			// "fn NAME(a : T, b : U) ...": collect its depth texture parameters.
			depth_params.clear();
			const char *c = strchr(p, '(');
			const char *close = c ? strchr(c, ')') : nullptr;
			while (c && close && c < close) {
				const char *param = skip_spaces(c + 1);
				const char *param_end = ident_end(param);
				const char *type = skip_spaces(param_end);
				if (*type == ':' && is_depth_type(skip_spaces(type + 1))) {
					depth_params.insert(String::utf8(param, (int)(param_end - param)));
				}
				c = strchr(param, ',');
			}
			continue;
		}
		if (*p != 't') {
			continue;
		}
		for (const char *fn : fns) {
			const size_t fn_len = strlen(fn);
			if (strncmp(p, fn, fn_len) != 0) {
				continue;
			}
			const char *tex = skip_spaces(p + fn_len);
			const char *tex_end = ident_end(tex);
			const char *samp = skip_spaces(tex_end);
			const String tex_name = String::utf8(tex, (int)(tex_end - tex));
			if (*samp == ',' && (depth_globals.has(tex_name) || depth_params.has(tex_name))) {
				sampler_args.push_back(skip_spaces(samp + 1));
			}
			break;
		}
	}
	if (sampler_args.is_empty()) {
		return p_wgsl;
	}
	if (r_group.is_empty()) {
		r_group.insert(depth_group);
	}
	const String sampler_name = "depth_nearest_sampler";

	String out = String::utf8(p_wgsl, (int)(first_decl - p_wgsl));
	out += vformat("@group(%d) @binding(%d) var %s : sampler;\n", *r_group.begin(), p_binding, sampler_name);
	const char *from = first_decl;
	for (const char *at : sampler_args) {
		out += String::utf8(from, (int)(at - from));
		out += sampler_name;
		from = ident_end(at);
	}
	out += String::utf8(from);
	free(p_wgsl);
	const CharString cs = out.utf8();
	char *result = (char *)malloc(cs.length() + 1);
	memcpy(result, cs.get_data(), cs.length() + 1);
	return result;
}

static WGPUBindGroupLayoutEntry _depth_nearest_sampler_layout_entry(uint32_t p_binding, WGPUShaderStage p_visibility) {
	WGPUBindGroupLayoutEntry entry = {};
	entry.binding = p_binding;
	entry.visibility = p_visibility;
	entry.sampler.type = WGPUSamplerBindingType_NonFiltering;
	return entry;
}

// =============================================================================
// SPIR-V → WGSL conversion (Tint + SPIR-V preprocessing)
// =============================================================================
//
// emdawnwebgpu only accepts WGSL, so every shader stage must be converted from
// SPIR-V. Tint (C++, linked directly into the engine WASM) handles the
// conversion. Twelve SPIR-V preprocessing passes (push constant rewriting,
// sampler splitting, Y-flip, etc.) run before Tint's SpirvToWgsl.
//
// Cache lives for process lifetime — the SPIR-V → WGSL mapping is independent
// of the WebGPU device, and a single process never creates more than ~1k
// distinct shaders, so unbounded growth is fine in practice.
// Uses a 64-bit key (two MurmurHash3 passes with different seeds) to avoid
// birthday-paradox collisions that a 32-bit hash would risk at ~1k entries.
static Mutex _spv_to_wgsl_cache_mutex;
static HashMap<uint64_t, String> _spv_to_wgsl_cache;
static uint32_t _spv_to_wgsl_cache_hits = 0;
static uint32_t _spv_to_wgsl_cache_misses = 0;

// Cumulative shader/pipeline creation cost, reported in the [PERF] log line.
// Timed with performance.now(), which is what the startup cost is measured in.
struct WGCreationStats {
	uint32_t shaders_requested = 0, shaders = 0, spec_modules = 0, render_pipelines = 0, compute_pipelines = 0;
	double shader_ms = 0, tint_ms = 0, spec_ms = 0, render_pipeline_ms = 0, compute_pipeline_ms = 0;
};
static WGCreationStats _creation_stats;

struct WGScopedMs {
	double &acc;
	double t0;
	explicit WGScopedMs(double &r_acc) : acc(r_acc), t0(emscripten_get_now()) {}
	~WGScopedMs() { acc += emscripten_get_now() - t0; }
};
static uint32_t _spv_to_wgsl_precompiled_hits = 0;

// Build-time precompiled WGSL lookup table (generated by wgsl_precompile.py).
// Sorted by hash for binary search.
#include "wgsl_precompiled.gen.h"

// Binary search the precompiled table for a matching SPIR-V hash.
static const char *_lookup_precompiled_wgsl(uint64_t p_spv_hash) {
	if (_wgsl_precompiled_count == 0) {
		return nullptr;
	}
	uint32_t lo = 0;
	uint32_t hi = _wgsl_precompiled_count;
	while (lo < hi) {
		uint32_t mid = lo + (hi - lo) / 2;
		if (_wgsl_precompiled[mid].spv_hash < p_spv_hash) {
			lo = mid + 1;
		} else if (_wgsl_precompiled[mid].spv_hash > p_spv_hash) {
			hi = mid;
		} else {
			return _wgsl_precompiled[mid].wgsl;
		}
	}
	return nullptr;
}

// Run SPIR-V preprocessing passes and translate to WGSL via Tint.
// Returns a malloc'd null-terminated WGSL string, or nullptr on failure.
static char *_translate_spirv_to_wgsl(const uint8_t *p_spv_ptr, int p_spv_size, bool p_report_errors) {
	String error;
	char *out = webgpu_spirv_to_wgsl(p_spv_ptr, p_spv_size, &error);
	if (!out && p_report_errors) {
		error = error.replace("\n", " | ");
		if (error.length() > 1500) {
			error = error.left(1500) + "... [truncated]";
		}
		ERR_PRINT(vformat("Tint SPIR-V→WGSL failed: %s", error));
	}
	return out;
}

static uint32_t _spv_to_wgsl_disk_hits = 0;
// Legacy "baked" meant every container carrying WGSL, not just exported data.
static SafeNumeric<uint32_t> _wgsl_container_stages;
static SafeFlag _wgsl_profile_enabled;

// Two different populations: the origin of bytes actually consumed by lazy
// shader builds, and work done by the lower-level WGSL lookup (also used for
// unbuilt variants and specializations). Never add lookup hits to stage hits.
struct WGSLDiagnostics {
	uint32_t resource_stages = 0, user_stages = 0, runtime_stages = 0, unspecified_stages = 0;
	uint32_t fallback_requests = 0, failed_translations = 0;
	uint32_t worker_lookups = 0, other_lookups = 0;
	double first_start_ms = 0, last_end_ms = 0, worker_sum_ms = 0, other_sum_ms = 0;

	void record_stage(RenderingShaderContainer::BytecodeSource p_source, bool p_has_wgsl) {
		if (!p_has_wgsl) {
			fallback_requests++;
			return;
		}
		using Source = RenderingShaderContainer::BytecodeSource;
		switch (p_source) {
			case Source::RESOURCE_CACHE: resource_stages++; break;
			case Source::USER_CACHE: user_stages++; break;
			case Source::RUNTIME: runtime_stages++; break;
			case Source::UNSPECIFIED: unspecified_stages++; break;
		}
	}

	void record_lookup(double p_start, double p_end, bool p_worker) {
		if (!(worker_lookups || other_lookups) || p_start < first_start_ms) {
			first_start_ms = p_start;
		}
		if (p_end > last_end_ms) {
			last_end_ms = p_end;
		}
		if (p_worker) {
			worker_lookups++;
			worker_sum_ms += p_end - p_start;
		} else {
			other_lookups++;
			other_sum_ms += p_end - p_start;
		}
	}

	double lookup_span_ms() const { return last_end_ms - first_start_ms; }
};

// Guarded by _spv_to_wgsl_cache_mutex, including the snapshot for the log.
static WGSLDiagnostics _wgsl_stats;

// Persistent WGSL cache next to the engine's shader cache (IndexedDB-backed on
// the web), so a repeat visit skips Tint. Keyed by build, since the WGSL depends
// on this driver's SPIR-V preprocessing and the bundled Tint. Empty when the
// shader cache is disabled or the folder cannot be created.
static String _wgsl_disk_cache_dir() {
	MutexLock lock(_spv_to_wgsl_cache_mutex);
	static String dir;
	static bool initialized = false;
	if (initialized) {
		return dir;
	}
	initialized = true;
	if (!bool(GLOBAL_GET("rendering/shader_compiler/shader_cache/enabled"))) {
		return dir;
	}
	const String root = "user://shader_cache";
	const String name = "webgpu_wgsl_" + String(GODOT_VERSION_HASH).left(12);
	if (DirAccess::make_dir_recursive_absolute(root.path_join(name)) != OK) {
		return dir;
	}
	dir = root.path_join(name);
	// Drop caches written by other builds.
	Ref<DirAccess> da = DirAccess::open(root);
	if (da.is_valid()) {
		for (const String &sub : da->get_directories()) {
			if (sub.begins_with("webgpu_wgsl_") && sub != name && da->change_dir(sub) == OK) {
				da->erase_contents_recursive();
				da->change_dir("..");
				da->remove(sub);
			}
		}
	}
	return dir;
}

static char *_malloc_wgsl(const CharString &p_wgsl) {
	size_t len = (size_t)p_wgsl.length() + 1;
	char *out = (char *)malloc(len);
	if (out) {
		memcpy(out, p_wgsl.get_data(), len);
	}
	return out;
}

static char *_spv_to_wgsl_lookup(const uint8_t *p_spv_ptr, int p_spv_size, bool p_report_errors) {
	uint32_t hash_lo = hash_murmur3_buffer(p_spv_ptr, p_spv_size);
	uint32_t hash_hi = hash_murmur3_buffer(p_spv_ptr, p_spv_size, 0x9E3779B9);
	uint64_t spv_hash = ((uint64_t)hash_hi << 32) | hash_lo;
	// The precompiled table assumes the default texture budget.
	if (spirv_preprocess::get_texture_budget() != spirv_preprocess::DEFAULT_TEXTURE_BUDGET) {
		spv_hash ^= 0x9E3779B97F4A7C15ULL * (spirv_preprocess::get_texture_budget() + 1);
	}

	// 1. Check in-memory cache (hits on repeated calls within same session).
	{
		MutexLock lock(_spv_to_wgsl_cache_mutex);
		const String *cached = _spv_to_wgsl_cache.getptr(spv_hash);
		if (cached) {
			_spv_to_wgsl_cache_hits++;
			return _malloc_wgsl(cached->utf8());
		}
	}

	// 2. Check build-time precompiled table (eliminates runtime translation for ubershaders).
	const char *precompiled = _lookup_precompiled_wgsl(spv_hash);
	if (precompiled) {
		[[maybe_unused]] uint32_t precompiled_hits = 0;
		{
			MutexLock lock(_spv_to_wgsl_cache_mutex);
			_spv_to_wgsl_precompiled_hits++;
			precompiled_hits = _spv_to_wgsl_precompiled_hits;
			_spv_to_wgsl_cache[spv_hash] = String(precompiled);
		}
		WEBGPU_DIAG({
			if ($0 <= 5 || ($0 % 50) === 0) {
				console.log('[SHADER] Precompiled WGSL hit #' + $0);
			}
		}, precompiled_hits);
		size_t len = strlen(precompiled) + 1;
		char *out = (char *)malloc(len);
		if (!out) return nullptr;
		memcpy(out, precompiled, len);
		return out;
	}

	// 3. Check the persistent cache from an earlier run of this build.
	const String disk_dir = _wgsl_disk_cache_dir();
	const String disk_path = disk_dir.is_empty() ? String() : disk_dir.path_join(String::num_uint64(spv_hash, 16) + ".wgsl");
	if (!disk_path.is_empty() && FileAccess::exists(disk_path)) {
		String wgsl = FileAccess::get_file_as_string(disk_path);
		if (!wgsl.is_empty()) {
			{
				MutexLock lock(_spv_to_wgsl_cache_mutex);
				_spv_to_wgsl_disk_hits++;
				_spv_to_wgsl_cache[spv_hash] = wgsl;
			}
			return _malloc_wgsl(wgsl.utf8());
		}
	}

	// 4. Fall back to Tint (for specialized shaders and shaders not in the table).
	const double tint_start = emscripten_get_now();
	char *wgsl_str = _translate_spirv_to_wgsl(p_spv_ptr, p_spv_size, p_report_errors);
	const double tint_ms = emscripten_get_now() - tint_start;

	bool write_disk = false;
	[[maybe_unused]] uint32_t precompiled_hits = 0;
	[[maybe_unused]] uint32_t cache_hits = 0;
	[[maybe_unused]] uint32_t cache_misses = 0;
	{
		MutexLock lock(_spv_to_wgsl_cache_mutex);
		_spv_to_wgsl_cache_misses++;
		if (!wgsl_str) {
			_wgsl_stats.failed_translations++;
		}
		_creation_stats.tint_ms += tint_ms;
		if (wgsl_str && !_spv_to_wgsl_cache.has(spv_hash)) {
			_spv_to_wgsl_cache[spv_hash] = String(wgsl_str);
			write_disk = !disk_path.is_empty();
		}
		precompiled_hits = _spv_to_wgsl_precompiled_hits;
		cache_hits = _spv_to_wgsl_cache_hits;
		cache_misses = _spv_to_wgsl_cache_misses;
	}
	print_verbose(vformat("WebGPU: Tint translated SPIR-V %016x (%d bytes) in %.1f ms", spv_hash, p_spv_size, tint_ms));

	if (write_disk) {
		Ref<FileAccess> f = FileAccess::open(disk_path, FileAccess::WRITE);
		if (f.is_valid()) {
			f->store_buffer((const uint8_t *)wgsl_str, strlen(wgsl_str));
		}
	}

	WEBGPU_DIAG({
		if ($2 <= 5 || ($2 % 50) === 0) {
			console.log('[SHADER] WGSL stats: precompiled_hits=' + $0 + ' cache_hits=' + $1 + ' tint_misses=' + $2);
		}
	}, precompiled_hits, cache_hits, cache_misses);

	return wgsl_str;
}

static char *_spv_to_wgsl_cached(const uint8_t *p_spv_ptr, int p_spv_size, bool p_report_errors = true) {
	if (!_wgsl_profile_enabled.is_set()) {
		return _spv_to_wgsl_lookup(p_spv_ptr, p_spv_size, p_report_errors);
	}
	// Workers can have different performance.timeOrigin values. Use a common
	// timeline; do not sum overlapping durations and call that elapsed time.
	WorkerThreadPool *pool = WorkerThreadPool::get_singleton();
	const bool worker = pool && pool->get_thread_index() >= 0;
	const double start = EM_ASM_DOUBLE({ return performance.timeOrigin + performance.now(); });
	char *result = _spv_to_wgsl_lookup(p_spv_ptr, p_spv_size, p_report_errors);
	const double end = EM_ASM_DOUBLE({ return performance.timeOrigin + performance.now(); });
	MutexLock lock(_spv_to_wgsl_cache_mutex);
	_wgsl_stats.record_lookup(start, end, worker);
	return result;
}

char *webgpu_spirv_to_wgsl_cached(const uint8_t *p_spv, int p_size) {
	// Containers translate every variant, used or not; a failure is reported when the driver translates it again for use.
	return _spv_to_wgsl_cached(p_spv, p_size, false);
}

// =============================================================================
// Storage Texture Format Validation
// =============================================================================

// Returns true if the WebGPU texture format is a depth or depth/stencil format.
// WebGPU only has 1x and 4x multisampling. Like the Vulkan driver, fall back to
// the closest supported count below the requested one.
static uint32_t _supported_sample_count(RDD::TextureSamples p_samples) {
	return p_samples >= RDD::TEXTURE_SAMPLES_4 ? 4u : 1u;
}

static bool _is_depth_format(WGPUTextureFormat p_format) {
	switch (p_format) {
		case WGPUTextureFormat_Depth16Unorm:
		case WGPUTextureFormat_Depth24Plus:
		case WGPUTextureFormat_Depth24PlusStencil8:
		case WGPUTextureFormat_Depth32Float:
		case WGPUTextureFormat_Depth32FloatStencil8:
			return true;
		default:
			return false;
	}
}

// Returns true for 32-bit float formats that require the float32-filterable
// feature for linear sampling (R32Float, RG32Float, RGBA32Float).
static bool _is_integer_format(WGPUTextureFormat p_format) {
	switch (p_format) {
		case WGPUTextureFormat_R8Uint:
		case WGPUTextureFormat_R8Sint:
		case WGPUTextureFormat_R16Uint:
		case WGPUTextureFormat_R16Sint:
		case WGPUTextureFormat_R32Uint:
		case WGPUTextureFormat_R32Sint:
		case WGPUTextureFormat_RG8Uint:
		case WGPUTextureFormat_RG8Sint:
		case WGPUTextureFormat_RG16Uint:
		case WGPUTextureFormat_RG16Sint:
		case WGPUTextureFormat_RG32Uint:
		case WGPUTextureFormat_RG32Sint:
		case WGPUTextureFormat_RGBA8Uint:
		case WGPUTextureFormat_RGBA8Sint:
		case WGPUTextureFormat_RGBA16Uint:
		case WGPUTextureFormat_RGBA16Sint:
		case WGPUTextureFormat_RGBA32Uint:
		case WGPUTextureFormat_RGBA32Sint:
		case WGPUTextureFormat_RGB10A2Uint:
			return true;
		default:
			return false;
	}
}

static bool _is_float32_format(WGPUTextureFormat p_format) {
	switch (p_format) {
		case WGPUTextureFormat_R32Float:
		case WGPUTextureFormat_RG32Float:
		case WGPUTextureFormat_RGBA32Float:
			return true;
		default:
			return false;
	}
}

// Maps a WGPUTextureFormat to the WGPUTextureSampleType needed for a sampled
// texture BGL entry. Integer formats → Uint/Sint, everything else → UnfilterableFloat.
static WGPUTextureSampleType _texture_sample_type_for_format(WGPUTextureFormat p_format) {
	switch (p_format) {
		case WGPUTextureFormat_R8Uint:
		case WGPUTextureFormat_RG8Uint:
		case WGPUTextureFormat_R16Uint:
		case WGPUTextureFormat_RG16Uint:
		case WGPUTextureFormat_R32Uint:
		case WGPUTextureFormat_RGBA8Uint:
		case WGPUTextureFormat_RG32Uint:
		case WGPUTextureFormat_RGBA16Uint:
		case WGPUTextureFormat_RGBA32Uint:
			return WGPUTextureSampleType_Uint;
		case WGPUTextureFormat_R8Sint:
		case WGPUTextureFormat_RG8Sint:
		case WGPUTextureFormat_R16Sint:
		case WGPUTextureFormat_RG16Sint:
		case WGPUTextureFormat_R32Sint:
		case WGPUTextureFormat_RGBA8Sint:
		case WGPUTextureFormat_RG32Sint:
		case WGPUTextureFormat_RGBA16Sint:
		case WGPUTextureFormat_RGBA32Sint:
			return WGPUTextureSampleType_Sint;
		default:
			return WGPUTextureSampleType_UnfilterableFloat;
	}
}

// =============================================================================
// Constructor / Destructor
// =============================================================================

// The browser compiles asynchronous pipelines on worker threads above normal
// priority, so too many at once take every core from the page's main thread.
// Like native background pipeline compilation (low priority WorkerThreadPool
// tasks), only a share of the cores compile at once; the rest wait in order.
struct WGQueuedPipeline {
	RenderingDeviceDriverWebGPU *owner;
	WGPipelineWrapper *pipeline;
};

static struct {
	uint32_t in_flight = 0;
	uint32_t max = 1;
	LocalVector<WGQueuedPipeline> queue;
} _async_pipelines;

RenderingDeviceDriverWebGPU::RenderingDeviceDriverWebGPU(RenderingContextDriverWebGPU *p_context_driver) {
	context_driver = p_context_driver;
	const int cores = OS::get_singleton()->get_processor_count();
	const float ratio = GLOBAL_GET("threading/worker_pool/low_priority_thread_ratio");
	_async_pipelines.max = CLAMP(int(cores * ratio), 1, MAX(cores - 1, 1));
}

RenderingDeviceDriverWebGPU::~RenderingDeviceDriverWebGPU() {
	// Only queued work refers back to the driver. Cancel it before releasing
	// any resources. In-flight callbacks own their wrappers, not this driver.
	for (uint32_t i = _async_pipelines.queue.size(); i > 0; i--) {
		const WGQueuedPipeline job = _async_pipelines.queue[i - 1];
		if (job.owner == this) {
			_async_pipelines.queue.remove_at(i - 1);
			job.pipeline->queued = false;
			job.pipeline->async_pending--;
			if (job.pipeline->freed && !job.pipeline->async_pending) {
				delete job.pipeline;
			}
		}
	}

	// Release push constant resources.
	if (push_constant_bind_group) {
		wgpuBindGroupRelease(push_constant_bind_group);
		push_constant_bind_group = nullptr;
	}
	if (push_constant_bind_group_layout) {
		wgpuBindGroupLayoutRelease(push_constant_bind_group_layout);
		push_constant_bind_group_layout = nullptr;
	}
	if (push_constant_ring_buffer) {
		_wgpu_buffer_free(push_constant_ring_buffer);
		push_constant_ring_buffer = nullptr;
	}
	if (empty_bind_group) {
		wgpuBindGroupRelease(empty_bind_group);
		empty_bind_group = nullptr;
	}
	for (KeyValue<String, WGPURenderPipeline> &kv : area_clear_pipelines) {
		wgpuRenderPipelineRelease(kv.value);
	}
	area_clear_pipelines.clear();
	if (area_clear_bind_group) {
		wgpuBindGroupRelease(area_clear_bind_group);
		area_clear_bind_group = nullptr;
	}
	if (area_clear_buffer) {
		_wgpu_buffer_free(area_clear_buffer);
		area_clear_buffer = nullptr;
	}
	if (area_clear_layout) {
		wgpuPipelineLayoutRelease(area_clear_layout);
		area_clear_layout = nullptr;
	}
	if (area_clear_bgl) {
		wgpuBindGroupLayoutRelease(area_clear_bgl);
		area_clear_bgl = nullptr;
	}
	if (empty_bind_group_layout) {
		wgpuBindGroupLayoutRelease(empty_bind_group_layout);
		empty_bind_group_layout = nullptr;
	}
	if (empty_pass_view) {
		wgpuTextureViewRelease(empty_pass_view);
		empty_pass_view = nullptr;
	}
	if (empty_pass_texture) {
		wgpuTextureDestroy(empty_pass_texture);
		wgpuTextureRelease(empty_pass_texture);
		empty_pass_texture = nullptr;
	}
	if (reinterpret_copy_buffer) {
		_wgpu_buffer_free(reinterpret_copy_buffer);
		reinterpret_copy_buffer = nullptr;
		reinterpret_copy_buffer_size = 0;
	}
	if (clear_zero_buffer) {
		_wgpu_buffer_free(clear_zero_buffer);
		clear_zero_buffer = nullptr;
		clear_zero_buffer_size = 0;
	}
	if (r4g4b4a4_unpack_pipeline) {
		wgpuComputePipelineRelease(r4g4b4a4_unpack_pipeline);
		r4g4b4a4_unpack_pipeline = nullptr;
	}
	if (r4g4b4a4_unpack_bgl) {
		wgpuBindGroupLayoutRelease(r4g4b4a4_unpack_bgl);
		r4g4b4a4_unpack_bgl = nullptr;
	}

	// Release fallback textures and views.
	if (fallback_float_texture_view) {
		wgpuTextureViewRelease(fallback_float_texture_view);
		fallback_float_texture_view = nullptr;
	}
	if (fallback_float_texture) {
		wgpuTextureRelease(fallback_float_texture);
		fallback_float_texture = nullptr;
	}
	if (fallback_cube_texture_view) {
		wgpuTextureViewRelease(fallback_cube_texture_view);
		fallback_cube_texture_view = nullptr;
	}
	if (fallback_cube_texture) {
		wgpuTextureRelease(fallback_cube_texture);
		fallback_cube_texture = nullptr;
	}
	if (fallback_ms_texture_view) {
		wgpuTextureViewRelease(fallback_ms_texture_view);
		fallback_ms_texture_view = nullptr;
	}
	if (fallback_ms_texture) {
		wgpuTextureRelease(fallback_ms_texture);
		fallback_ms_texture = nullptr;
	}
	for (const KeyValue<uint64_t, WGPUTextureView> &kv : fallback_sampled_views) {
		if (kv.value) {
			wgpuTextureViewRelease(kv.value);
		}
	}
	fallback_sampled_views.clear();
	for (const KeyValue<uint64_t, WGPUTexture> &kv : fallback_sampled_textures) {
		if (kv.value) {
			wgpuTextureDestroy(kv.value);
			wgpuTextureRelease(kv.value);
		}
	}
	fallback_sampled_textures.clear();

	// Release dummy samplers.
	if (dummy_filtering_sampler) {
		wgpuSamplerRelease(dummy_filtering_sampler);
		dummy_filtering_sampler = nullptr;
	}
	if (dummy_comparison_sampler) {
		wgpuSamplerRelease(dummy_comparison_sampler);
		dummy_comparison_sampler = nullptr;
	}
	if (dummy_nonfiltering_sampler) {
		wgpuSamplerRelease(dummy_nonfiltering_sampler);
		dummy_nonfiltering_sampler = nullptr;
	}
	for (const KeyValue<uint64_t, WGPUTextureView> &kv : unused_storage_views) {
		wgpuTextureViewRelease(kv.value);
	}
	unused_storage_views.clear();
	for (const KeyValue<uint64_t, WGPUTexture> &kv : unused_storage_textures) {
		wgpuTextureDestroy(kv.value);
		wgpuTextureRelease(kv.value);
	}
	unused_storage_textures.clear();

	// Release aliasing stub buffer.
	if (aliasing_stub_buffer) {
		_wgpu_buffer_free(aliasing_stub_buffer);
		aliasing_stub_buffer = nullptr;
	}

	// Clean up readback cache — release persistent staging buffers and shadow memory.
	for (KeyValue<uint64_t, ReadbackEntry *> &kv : _readback_cache) {
		ReadbackEntry *entry = kv.value;
		if (entry->staging) {
			_wgpu_buffer_free(entry->staging);
		}
		if (entry->shadow) {
			memfree(entry->shadow);
		}
		memdelete(entry);
	}
	_readback_cache.clear();

	if (shader_container_format) {
		memdelete(shader_container_format);
		shader_container_format = nullptr;
	}
}

// =============================================================================
// GENERIC
// =============================================================================

Error RenderingDeviceDriverWebGPU::initialize(uint32_t p_device_index, uint32_t p_frame_count) {
	device = context_driver->get_device();
	queue = context_driver->get_queue();
	ERR_FAIL_COND_V(device == nullptr, ERR_CANT_CREATE);
	ERR_FAIL_COND_V(queue == nullptr, ERR_CANT_CREATE);

	frame_count = p_frame_count;

	// Read the page setting on the main thread, never in a worker lookup.
	// The profiler opts into timing without the expensive validation patches.
	if (MAIN_THREAD_EM_ASM_INT({
		return globalThis['godotWebGPUProfileWGSL'] === true ||
			(typeof location !== 'undefined' && /[?&]webgpu_diag(=|&|$)/.test(location.search)) ? 1 : 0;
	})) {
		_wgsl_profile_enabled.set();
	}

	// Query device limits.
	_check_capabilities();

	// Create push constant ring buffer.
	{
		WGPUBufferDescriptor desc = {};
		desc.size = PUSH_CONSTANT_RING_SIZE;
		desc.usage = WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst;
		desc.mappedAtCreation = false;
		push_constant_ring_buffer = wgpuDeviceCreateBuffer(device, &desc);
		ERR_FAIL_COND_V(push_constant_ring_buffer == nullptr, ERR_CANT_CREATE);
	}

	// Create a universal push constant bind group layout:
	//   PUSH_CONSTANT_RING_BINDING, all stages, uniform buffer with dynamic offset.
	// All shaders with push constants use this same layout for their push
	// constant slot in the pipeline layout (hasDynamicOffset=true allows
	// reusing one bind group with different ring buffer offsets per draw).
	{
		WGPUBindGroupLayoutEntry pc_entry = {};
		pc_entry.binding = PUSH_CONSTANT_RING_BINDING;
		pc_entry.visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment | WGPUShaderStage_Compute;
		pc_entry.buffer.type = WGPUBufferBindingType_ReadOnlyStorage;
		pc_entry.buffer.hasDynamicOffset = true;
		pc_entry.buffer.minBindingSize = 0; // Flexible — works for any push constant size.

		WGPUBindGroupLayoutDescriptor layout_desc = {};
		layout_desc.entryCount = 1;
		layout_desc.entries = &pc_entry;
		push_constant_bind_group_layout = wgpuDeviceCreateBindGroupLayout(device, &layout_desc);
		ERR_FAIL_COND_V(push_constant_bind_group_layout == nullptr, ERR_CANT_CREATE);

		// Create the bind group (backed by the ring buffer).
		// Dynamic offset is applied at bind time via SetBindGroup(..., 1, &offset).
		WGPUBindGroupEntry bg_entry = {};
		bg_entry.binding = PUSH_CONSTANT_RING_BINDING;
		bg_entry.buffer = push_constant_ring_buffer;
		bg_entry.offset = 0;
		bg_entry.size = PUSH_CONSTANT_SLOT_ALIGNMENT;

		WGPUBindGroupDescriptor bg_desc = {};
		bg_desc.layout = push_constant_bind_group_layout;
		bg_desc.entryCount = 1;
		bg_desc.entries = &bg_entry;
		push_constant_bind_group = wgpuDeviceCreateBindGroup(device, &bg_desc);
		ERR_FAIL_COND_V(push_constant_bind_group == nullptr, ERR_CANT_CREATE);
	}

	// Create a persistent empty bind group for pipeline layout gaps.
	// Firefox/wgpu requires all bind group slots to be set before draw calls,
	// even if the BGL at that slot has zero entries.
	{
		WGPUBindGroupLayoutDescriptor empty_desc = {};
		empty_desc.entryCount = 0;
		empty_bind_group_layout = wgpuDeviceCreateBindGroupLayout(device, &empty_desc);
		ERR_FAIL_COND_V(empty_bind_group_layout == nullptr, ERR_CANT_CREATE);

		WGPUBindGroupDescriptor bg_desc = {};
		bg_desc.layout = empty_bind_group_layout;
		bg_desc.entryCount = 0;
		empty_bind_group = wgpuDeviceCreateBindGroup(device, &bg_desc);
		ERR_FAIL_COND_V(empty_bind_group == nullptr, ERR_CANT_CREATE);
	}

	// Create a small fallback float texture (4x4, RGBA8Unorm, all zeros).
	// Used when Godot provides a depth-format fallback texture to a BGL entry
	// that expects Float sample type. WebGPU requires format/sample-type match.
	{
		WGPUTextureDescriptor td = {};
		td.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
		td.dimension = WGPUTextureDimension_2D;
		td.size = { 4, 4, 1 };
		td.format = WGPUTextureFormat_RGBA8Unorm;
		td.mipLevelCount = 1;
		td.sampleCount = 1;
		fallback_float_texture = wgpuDeviceCreateTexture(device, &td);
		if (fallback_float_texture) {
			WGPUTextureViewDescriptor vd = {};
			vd.format = WGPUTextureFormat_RGBA8Unorm;
			vd.dimension = WGPUTextureViewDimension_2D;
			vd.mipLevelCount = 1;
			vd.arrayLayerCount = 1;
			vd.aspect = WGPUTextureAspect_All;
			fallback_float_texture_view = wgpuTextureCreateView(fallback_float_texture, &vd);
		}
	}

	// Create fallback cube texture (4x4, 6 layers) for BGL entries expecting Cube views.
	{
		WGPUTextureDescriptor td = {};
		td.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
		td.dimension = WGPUTextureDimension_2D;
		td.size = { 4, 4, 6 };
		td.format = WGPUTextureFormat_RGBA8Unorm;
		td.mipLevelCount = 1;
		td.sampleCount = 1;
		fallback_cube_texture = wgpuDeviceCreateTexture(device, &td);
		if (fallback_cube_texture) {
			WGPUTextureViewDescriptor vd = {};
			vd.format = WGPUTextureFormat_RGBA8Unorm;
			vd.dimension = WGPUTextureViewDimension_Cube;
			vd.mipLevelCount = 1;
			vd.arrayLayerCount = 6;
			vd.aspect = WGPUTextureAspect_All;
			fallback_cube_texture_view = wgpuTextureCreateView(fallback_cube_texture, &vd);
		}
	}

	// Create fallback multisampled texture (4x4, 4x MSAA, RenderAttachment usage
	// required for MSAA textures). Bound when a multisampled slot gets a texture
	// that isn't multisampled. The shader reads zeros but no GPU errors.
	{
		WGPUTextureDescriptor td = {};
		// MSAA textures require RenderAttachment usage; we never render to this
		// texture but the usage flag is still required by the WebGPU spec.
		td.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_RenderAttachment;
		td.dimension = WGPUTextureDimension_2D;
		td.size = { 4, 4, 1 };
		td.format = WGPUTextureFormat_R32Float; // Non-filterable float.
		td.mipLevelCount = 1;
		td.sampleCount = 4;
		fallback_ms_texture = wgpuDeviceCreateTexture(device, &td);
		if (fallback_ms_texture) {
			WGPUTextureViewDescriptor vd = {};
			vd.format = WGPUTextureFormat_R32Float;
			vd.dimension = WGPUTextureViewDimension_2D;
			vd.mipLevelCount = 1;
			vd.arrayLayerCount = 1;
			vd.aspect = WGPUTextureAspect_All;
			fallback_ms_texture_view = wgpuTextureCreateView(fallback_ms_texture, &vd);
		}
	}

	// Create dummy samplers for BGL rebinding.
	// When a bind group must be re-created with a different BGL (Comparison↔Filtering),
	// these dummy samplers are substituted for the mismatched entries.
	{
		WGPUSamplerDescriptor sd = {};
		sd.addressModeU = WGPUAddressMode_ClampToEdge;
		sd.addressModeV = WGPUAddressMode_ClampToEdge;
		sd.addressModeW = WGPUAddressMode_ClampToEdge;
		sd.magFilter = WGPUFilterMode_Linear;
		sd.minFilter = WGPUFilterMode_Linear;
		sd.mipmapFilter = WGPUMipmapFilterMode_Linear;
		sd.maxAnisotropy = 1;
		dummy_filtering_sampler = wgpuDeviceCreateSampler(device, &sd);

		WGPUSamplerDescriptor csd = {};
		csd.addressModeU = WGPUAddressMode_ClampToEdge;
		csd.addressModeV = WGPUAddressMode_ClampToEdge;
		csd.addressModeW = WGPUAddressMode_ClampToEdge;
		csd.magFilter = WGPUFilterMode_Linear;
		csd.minFilter = WGPUFilterMode_Linear;
		csd.mipmapFilter = WGPUMipmapFilterMode_Linear;
		csd.maxAnisotropy = 1;
		csd.compare = WGPUCompareFunction_Less;
		dummy_comparison_sampler = wgpuDeviceCreateSampler(device, &csd);

		// Nearest/non-filtering: substituted whenever a shader's own BGL requires
		// NonFiltering (a sampler statically used with a texture_depth_* via a
		// non-comparison sample call — see webgpu_notes/TASKS.md Task 8.9).
		WGPUSamplerDescriptor nfd = {};
		nfd.addressModeU = WGPUAddressMode_ClampToEdge;
		nfd.addressModeV = WGPUAddressMode_ClampToEdge;
		nfd.addressModeW = WGPUAddressMode_ClampToEdge;
		nfd.magFilter = WGPUFilterMode_Nearest;
		nfd.minFilter = WGPUFilterMode_Nearest;
		nfd.mipmapFilter = WGPUMipmapFilterMode_Nearest;
		nfd.maxAnisotropy = 1;
		dummy_nonfiltering_sampler = wgpuDeviceCreateSampler(device, &nfd);
	}

	// Create aliasing stub buffer — substituted for duplicate writable storage buffer bindings
	// in the same uniform set. WebGPU forbids two writable storage bindings that alias the same
	// underlying buffer (Vulkan allows it via barriers). When Godot passes the same buffer for
	// both SourceEmission and DestEmission in the particle compute shader, we redirect the
	// second occurrence to this dummy buffer so the bind group passes validation.
	{
		WGPUBufferDescriptor stub_desc = {};
		stub_desc.size = ALIASING_STUB_BUFFER_SIZE;
		stub_desc.usage = WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst;
		aliasing_stub_buffer = wgpuDeviceCreateBuffer(device, &stub_desc);
	}

	// Create shader container format.
	shader_container_format = memnew(RenderingShaderContainerFormatWebGPU);

	// Always-on: uncaptured error listener so WebGPU validation errors appear
	// in the browser console before any abort(). Lightweight — no extra API calls.
	MAIN_THREAD_EM_ASM({
		var d = Module['preinitializedWebGPUDevice'];
		if (d && !d._uncapturedPatched) {
			d.addEventListener('uncapturederror', function(e) {
				console.error('[Godot-WebGPU] uncaptured error: ' + e.error.constructor.name + ' | ' + e.error.message);
			});
			d._uncapturedPatched = true;
		}
		if (d && d.lost && !d._lostPatched) {
			d.lost.then(function(info) {
				console.error('[Godot-WebGPU] DEVICE LOST: reason=' + info.reason + ' | ' + info.message);
			});
			d._lostPatched = true;
		}
	});

	// Install main-thread JS diagnostic patches early — as soon as the device is
	// ready, before any pipelines are created. This ensures we intercept EVERY
	// createRenderPipeline/createShaderModule/createBindGroupLayout call. We also
	// kick off a parallel createRenderPipelineAsync() to catch validation errors
	// that the error-scope path misses (Dawn may defer validation past popErrorScope).
	//
	// Opt-in because the parallel async pipeline creation
	// doubles every render-pipeline compile, and the per-module getCompilationInfo()
	// forces a sync compile path. On shiny_gen with ~383 shaders, leaving these on
	// adds ~12s to startup. Off by default; turn it on per page load with the
	// URL query "?webgpu_diag" (no rebuild needed, e.g. on a phone).
	MAIN_THREAD_EM_ASM({
		if (typeof location === 'undefined' || !/[?&]webgpu_diag(=|&|$)/.test(location.search)) return;
		var d = Module['preinitializedWebGPUDevice'];
		if (!d) { console.error('[DIAG-PATCH] preinitializedWebGPUDevice missing'); return; }

		// Always-on uncaptured error logger.
		if (!d._uncapturedPatched) {
			d.addEventListener('uncapturederror', function(e) {
				console.error('[Godot] WebGPU uncaptured error: ' + e.error.constructor.name);
				console.error(e.error.message);
			});
			d._uncapturedPatched = true;
		}

		if (!d._pipelinePatched) {
			var origCreate = d.createRenderPipeline.bind(d);
			var origCreateAsync = d.createRenderPipelineAsync.bind(d);
			var pipeCount = 0;
			d.createRenderPipeline = function(desc) {
				var myId = pipeCount++;
				var label = (desc && desc.label) || '(unlabeled)';
				// Error-scope path (may miss deferred-validation errors).
				d.pushErrorScope('validation');
				var pipeline = origCreate(desc);
				d.popErrorScope().then(function(err) {
					if (err) {
						console.error('[JS-PCREATE-FAIL#' + myId + '] label="' + label + '" | ' + err.message.substring(0, 2000));
					}
				});
				// Parallel async path (authoritative — catches all validation errors).
				origCreateAsync(desc).then(function(_p) {
					// Success — no-op.
				}, function(err) {
					var msg = (err && err.message) ? err.message : String(err);
					console.error('[JS-PCREATE-ASYNC-FAIL#' + myId + '] label="' + label + '" | ' + msg.substring(0, 2000));
					// Dump what the failing pipeline was built from: the layout as
					// group/binding/visibility/type and each stage's resource declarations
					// (full WGSL for the first failure only).
					var plyt = desc.layout && desc.layout._diagBgls;
					if (plyt) {
						for (var g = 0; g < plyt.length; g++) {
							var es = (plyt[g] && plyt[g]._diagEntries) || [];
							console.error('[JS-PFAIL-LAYOUT#' + myId + '] group ' + g + (plyt[g] ? '' : ' null') + ': ' + es.map(function(e) {
								var t = e.buffer ? 'buf:' + (e.buffer.type || 'uniform') + (e.buffer.hasDynamicOffset ? ':dyn' : '') : e.sampler ? 'smp:' + (e.sampler.type || 'filtering') : e.texture ? 'tex:' + (e.texture.sampleType || 'float') + ':' + (e.texture.viewDimension || '2d') + (e.texture.multisampled ? ':ms' : '') : e.storageTexture ? 'stex:' + e.storageTexture.format + ':' + (e.storageTexture.access || 'write-only') : '?';
								return e.binding + 'v' + e.visibility + ' ' + t;
							}).join(', '));
						}
					} else {
						console.error('[JS-PFAIL-LAYOUT#' + myId + '] layout=' + (desc.layout === 'auto' ? 'auto' : 'untracked'));
					}
					[['vs', desc.vertex], ['fs', desc.fragment]].forEach(function(st) {
						var code = st[1] && st[1].module && st[1].module._diagCode;
						if (!code) return;
						var decls = code.split('\n').filter(function(l) { return /@group|override|^fn |^@(vertex|fragment)/.test(l); });
						console.error('[JS-PFAIL-' + st[0] + '#' + myId + '] entry=' + st[1].entryPoint + ' constants=' + JSON.stringify(st[1].constants || {}) + '\n' + decls.join('\n'));
						if (!d._diagFullDumped) console.error('[JS-PFAIL-' + st[0] + '-FULL#' + myId + ']\n' + code);
					});
					d._diagFullDumped = true;
				});
				// Log every ENTER so we can correlate JS IDs with Godot pipe#N.
				console.log('[JS-PCREATE-ENTER#' + myId + '] label="' + label + '"');
				return pipeline;
			};
			d._pipelinePatched = true;
			console.log('[DIAG-PATCH] createRenderPipeline patched on main thread (initialize)');
		}

		if (!d._shaderModPatched) {
			var origCreateMod = d.createShaderModule.bind(d);
			var modCount = 0;
			d.createShaderModule = function(desc) {
				var myId = modCount++;
				var label = (desc && desc.label) || '(unlabeled)';
				d.pushErrorScope('validation');
				var mod = origCreateMod(desc);
				if (mod) mod._diagCode = desc.code;
				d.popErrorScope().then(function(err) {
					if (err) {
						console.error('[JS-SMCREATE-FAIL#' + myId + '] label="' + label + '" | ' + err.message.substring(0, 2000));
					}
				});
				if (mod && mod.getCompilationInfo) {
					mod.getCompilationInfo().then(function(info) {
						if (!info || !info.messages || info.messages.length === 0) return;
						for (var i = 0; i < info.messages.length; i++) {
							var m = info.messages[i];
							if (m.type === 'error') {
								console.error('[JS-SMCOMPILE-ERR#' + myId + '] label="' + label + '" line=' + m.lineNum + ':' + m.linePos + ' | ' + m.message.substring(0, 1200));
							}
						}
					});
				}
				return mod;
			};
			d._shaderModPatched = true;
			console.log('[DIAG-PATCH] createShaderModule patched on main thread (initialize)');
		}

		if (!d._bglPatched) {
			var origBGL = d.createBindGroupLayout.bind(d);
			d.createBindGroupLayout = function(desc) {
				var label = (desc && desc.label) || '(unlabeled)';
				d.pushErrorScope('validation');
				var layout = origBGL(desc);
				if (layout) layout._diagEntries = desc.entries;
				d.popErrorScope().then(function(err) {
					if (err) {
						console.error('[JS-BGL-FAIL] label="' + label + '" | ' + err.message.substring(0, 2000));
					}
				});
				return layout;
			};
			d._bglPatched = true;
		}

		if (!d._plytPatched) {
			var origPLYT = d.createPipelineLayout.bind(d);
			d.createPipelineLayout = function(desc) {
				var label = (desc && desc.label) || '(unlabeled)';
				d.pushErrorScope('validation');
				var layout = origPLYT(desc);
				if (layout) layout._diagBgls = desc.bindGroupLayouts;
				d.popErrorScope().then(function(err) {
					if (err) {
						console.error('[JS-PLYT-FAIL] label="' + label + '" | ' + err.message.substring(0, 2000));
					}
				});
				return layout;
			};
			d._plytPatched = true;
		}
	});

	return OK;
}

void RenderingDeviceDriverWebGPU::_check_capabilities() {
	capabilities.device_family = DEVICE_UNKNOWN;
	capabilities.version_major = 1;
	capabilities.version_minor = 0;

	// Query actual device limits.
	device_limits = WGPU_LIMITS_INIT;
	WGPUStatus status = wgpuDeviceGetLimits(device, &device_limits);
	if (status != WGPUStatus_Success) {
		WARN_PRINT("WebGPU: Failed to query device limits, using spec minimums.");
	}
	// Texture arrays expand into one binding per element up to this many
	// sampled textures per stage (see spirv_preprocess::expand_texture_arrays).
	spirv_preprocess::set_texture_budget(device_limits.maxSampledTexturesPerShaderStage);

	// Timestamp queries: engine.js requests timestamp-query when the adapter has it.
	// Results are read back asynchronously, so the profiler shows values a few frames old.
	timestamp_supported = wgpuDeviceHasFeature(device, WGPUFeatureName_TimestampQuery);

	// float32-filterable: required for linear sampling of R32Float / RG32Float / RGBA32Float.
	// Forward Mobile's HDR post-processing path samples 32F render targets with linear
	// samplers, so without this feature those samplers must fall back to NEAREST.
	// Feature name enum value 13 per WebGPU spec (not yet in the emdawnwebgpu 4.0.10 header enum).
	float32_filterable_supported = wgpuDeviceHasFeature(device, (WGPUFeatureName)13);
	if (float32_filterable_supported) {
		print_verbose("WebGPU: float32-filterable feature is available.");
	} else {
		WARN_PRINT("WebGPU: float32-filterable feature NOT available — 32F linear sampling will fall back to nearest.");
	}

	// float32-blendable: required for blending on R32Float / RG32Float / RGBA32Float
	// render targets. Without this, blend operations on float32 targets silently fail
	// (particles, post-processing compositing).
	// Feature name enum value 14 per WebGPU spec (0x0E, not yet in emdawnwebgpu 4.0.10 header).
	float32_blendable_supported = wgpuDeviceHasFeature(device, (WGPUFeatureName)14);
	if (float32_blendable_supported) {
		print_verbose("WebGPU: float32-blendable feature is available.");
	} else {
		WARN_PRINT("WebGPU: float32-blendable feature NOT available — blend on float32 targets will be disabled.");
	}

	// texture-formats-tier1: adds storage binding support for r8unorm, rg8unorm, etc.
	// The emdawnwebgpu 4.0.10 header lacks the WGPUFeatureName enum value for this
	// feature, so query the JS device object directly.
	has_texture_formats_tier1 = (bool)EM_ASM_INT({
		var d = Module['preinitializedWebGPUDevice'];
		return (d && d.features && d.features.has('texture-formats-tier1')) ? 1 : 0;
	});
	if (has_texture_formats_tier1) {
		print_verbose("WebGPU: texture-formats-tier1 feature is available — r8/rg8 storage formats supported natively.");
	}

	// readonly_and_readwrite_storage_textures is a WGSL language feature, not a
	// device feature: it allows read and read_write access modes on storage
	// textures. read_write is valid for r32* formats, and with
	// texture-formats-tier2 also for the 8/16/32-bit RGBA and R formats.
	has_rw_storage_textures = (bool)EM_ASM_INT({
		var l = (typeof navigator !== 'undefined' && navigator.gpu) ? navigator.gpu.wgslLanguageFeatures : null;
		return (l && l.has('readonly_and_readwrite_storage_textures')) ? 1 : 0;
	});
	has_texture_formats_tier2 = (bool)EM_ASM_INT({
		var d = Module['preinitializedWebGPUDevice'];
		return (d && d.features && d.features.has('texture-formats-tier2')) ? 1 : 0;
	});
	// Not in the emdawnwebgpu header either; views that need it are made in JS.
	has_texture_component_swizzle = (bool)EM_ASM_INT({
		var d = Module['preinitializedWebGPUDevice'];
		return (d && d.features && d.features.has('texture-component-swizzle')) ? 1 : 0;
	});
	if (has_rw_storage_textures) {
		print_verbose("WebGPU: readonly-and-readwrite-storage-textures feature is available.");
	} else {
		print_verbose("WebGPU: readonly-and-readwrite-storage-textures NOT available — will split read_write storage textures.");
	}

	// Optional texture-compression families. The JS shell opts in to these when
	// the adapter supports them; we must match that here so Godot only advertises
	// the corresponding DataFormats when they'll actually work.
	has_texture_compression_bc = wgpuDeviceHasFeature(device, WGPUFeatureName_TextureCompressionBC);
	has_texture_compression_etc2 = wgpuDeviceHasFeature(device, WGPUFeatureName_TextureCompressionETC2);
	has_texture_compression_astc = wgpuDeviceHasFeature(device, WGPUFeatureName_TextureCompressionASTC);
	if (has_texture_compression_bc) {
		print_verbose("WebGPU: texture-compression-bc feature is available.");
	}
	if (has_texture_compression_etc2) {
		print_verbose("WebGPU: texture-compression-etc2 feature is available.");
	}
	if (has_texture_compression_astc) {
		print_verbose("WebGPU: texture-compression-astc feature is available.");
	}

	// Multiview not supported in WebGPU.
	multiview_capabilities.is_supported = false;

	// Fragment shading rate not supported.
	fsr_capabilities = {};

	// Fragment density map not supported.
	fdm_capabilities = {};
}

// =============================================================================
// BUFFERS
// =============================================================================

RDD::BufferID RenderingDeviceDriverWebGPU::buffer_create(uint64_t p_size, BitField<BufferUsageBits> p_usage, MemoryAllocationType p_allocation_type, uint64_t p_frames_drawn) {
	WGBuffer *buf = new WGBuffer();

	// WebGPU buffer sizes must be a multiple of 4.
	uint64_t aligned_size = (p_size + 3) & ~3ULL;

	// Task 7.5: BUFFER_USAGE_DYNAMIC_PERSISTENT_BIT means Godot wants to rotate
	// through `frame_count` slices of this buffer. Each slice must be aligned to
	// the device's minUniformBufferOffsetAlignment (typically 256) because the
	// slice offset is passed as a dynamic offset to wgpuRenderPassEncoderSetBindGroup,
	// and dynamic offsets must be multiples of that alignment. Without this
	// alignment pass, the original Phase 7 commit (8d48436801) would fail validation
	// whenever p_size was not already a 256-multiple.
	const bool is_dynamic_persistent = p_usage.has_flag(BUFFER_USAGE_DYNAMIC_PERSISTENT_BIT);
	if (is_dynamic_persistent && frame_count > 1) {
		uint32_t alignment = device_limits.minUniformBufferOffsetAlignment;
		if (alignment == 0 || alignment == WGPU_LIMIT_U32_UNDEFINED) {
			alignment = 256; // WebGPU spec default minimum.
		}
		aligned_size = (aligned_size + alignment - 1) & ~(uint64_t)(alignment - 1);
		buf->per_frame_size = aligned_size;
		aligned_size *= frame_count;
		buf->frame_idx = 0; // Mark as dynamic — first slice is index 0.
	}

	buf->usage = _buffer_usage_to_wgpu(p_usage);
	buf->usage |= WGPUBufferUsage_CopyDst; // Always allow writes.
	buf->size = aligned_size;

	// Don't add MapRead to generic CPU buffers — it conflicts with CopySrc.
	// Compute readback uses buffer_get_data_direct() which creates its own
	// staging buffer with the correct CopyDst|MapRead usage.
	//
	// Task 7.8: Narrow exception — a "CPU + TRANSFER_TO + no TRANSFER_FROM"
	// buffer is a pure GPU→CPU staging buffer (dest-only, never the source of
	// another copy). For these, WebGPU spec permits MapRead (since CopySrc is
	// not present, there's no CopySrc↔MapRead conflict), and the existing
	// buffer_map() async-readback codepath needs MapRead to be valid.
	const bool wants_transfer_to = p_usage.has_flag(BUFFER_USAGE_TRANSFER_TO_BIT);
	const bool wants_transfer_from = p_usage.has_flag(BUFFER_USAGE_TRANSFER_FROM_BIT);
	if (p_allocation_type == MEMORY_ALLOCATION_TYPE_CPU && wants_transfer_to && !wants_transfer_from) {
		buf->is_readback = true;
		buf->usage |= WGPUBufferUsage_MapRead;
		// CopySrc must NOT be set for MapRead to be legal; _buffer_usage_to_wgpu
		// derives CopySrc from TRANSFER_FROM_BIT, which we've just confirmed is off.
	}

	WGPUBufferDescriptor desc = {};
	desc.size = aligned_size;
	desc.usage = buf->usage;
	desc.mappedAtCreation = false;

	buf->handle = wgpuDeviceCreateBuffer(device, &desc);
	if (buf->handle == nullptr) {
		delete buf;
		ERR_FAIL_V(BufferID());
	}
	memory_used += buf->size;

	return BufferID(buf);
}

RDD::BufferID RenderingDeviceDriverWebGPU::buffer_create_with_data(uint64_t p_size, BitField<BufferUsageBits> p_usage, MemoryAllocationType p_allocation_type, const uint8_t *p_data, uint64_t p_data_size) {
	WGBuffer *buf = new WGBuffer();

	uint64_t aligned_size = (p_size + 3) & ~3ULL;

	buf->usage = _buffer_usage_to_wgpu(p_usage);
	buf->usage |= WGPUBufferUsage_CopyDst; // Always allow writes.
	buf->size = aligned_size;

	WGPUBufferDescriptor desc = {};
	desc.size = aligned_size;
	desc.usage = buf->usage;
	desc.mappedAtCreation = true;

	buf->handle = wgpuDeviceCreateBuffer(device, &desc);
	if (buf->handle == nullptr) {
		delete buf;
		ERR_FAIL_V(BufferID());
	}

	// Write initial data directly into the mapped range — no staging buffer,
	// no wgpuQueueWriteBuffer, no command encoder copy needed.
	void *mapped = wgpuBufferGetMappedRange(buf->handle, 0, aligned_size);
	if (mapped) {
		memcpy(mapped, p_data, p_data_size);
		// Zero-fill any padding between data end and aligned buffer size.
		if (aligned_size > p_data_size) {
			memset((uint8_t *)mapped + p_data_size, 0, aligned_size - p_data_size);
		}
	}
	wgpuBufferUnmap(buf->handle);
	memory_used += buf->size;

	return BufferID(buf);
}

bool RenderingDeviceDriverWebGPU::buffer_set_texel_format(BufferID p_buffer, DataFormat p_format) {
	// WebGPU has no texel buffer views. Stub: store format, emulate later if needed.
	return true;
}

void RenderingDeviceDriverWebGPU::buffer_free(BufferID p_buffer) {
	WGBuffer *buf = (WGBuffer *)(p_buffer.id);
	ERR_FAIL_NULL(buf);
	memory_used -= buf->size;

	// Drop any readback-cache entry for this buffer.
	uint64_t key = (uint64_t)(uintptr_t)buf;
	if (_readback_cache.has(key)) {
		ReadbackEntry *entry = _readback_cache[key];
		if (!entry->map_complete) {
			entry->cancelled = true;
		} else {
			if (entry->staging) {
				_wgpu_buffer_free(entry->staging);
			}
			if (entry->shadow) {
				memfree(entry->shadow);
			}
			memdelete(entry);
		}
		_readback_cache.erase(key);
	}

	// If an async map callback is in flight for this buffer, mark it freed
	// and let the callback handle cleanup (use-after-free prevention).
	if (buf->map_pending) {
		buf->freed = true;
		return;
	}

	if (buf->handle) {
		_wgpu_buffer_free(buf->handle);
	}
	if (buf->shadow_map) {
		memfree(buf->shadow_map);
	}
	delete buf;
}

uint64_t RenderingDeviceDriverWebGPU::buffer_get_allocation_size(BufferID p_buffer) {
	WGBuffer *buf = (WGBuffer *)(p_buffer.id);
	ERR_FAIL_NULL_V(buf, 0);
	return buf->size;
}

// Callback for deferred buffer map readback (same signature as _timestamp_readback_callback).
// Copies GPU buffer data into the WGBuffer shadow_map when the async map resolves.
static void _buffer_deferred_map_cb(WGPUMapAsyncStatus p_status, WGPUStringView p_message, void *p_userdata1, void *p_userdata2) {
	WGBuffer *buf = (WGBuffer *)p_userdata1;
	if (!buf) return;

	buf->map_pending = false;

	// Buffer was freed while this async map was in flight.
	if (buf->freed) {
		if (buf->handle) {
			if (p_status == WGPUMapAsyncStatus_Success) {
				wgpuBufferUnmap(buf->handle);
			}
			_wgpu_buffer_free(buf->handle);
		}
		if (buf->shadow_map) {
			memfree(buf->shadow_map);
		}
		delete buf;
		return;
	}

	if (p_status == WGPUMapAsyncStatus_Success) {
		const void *mapped = wgpuBufferGetConstMappedRange(buf->handle, 0, buf->size);
		if (mapped && buf->shadow_map) {
			memcpy(buf->shadow_map, mapped, buf->size);
		}
		wgpuBufferUnmap(buf->handle);
	} else {
		ERR_PRINT(vformat("WebGPU _buffer_deferred_map_cb: FAILED status=%d", (int)p_status));
	}
	buf->map_complete = true;
}

uint8_t *RenderingDeviceDriverWebGPU::buffer_map(BufferID p_buffer) {
	WGBuffer *buf = (WGBuffer *)(p_buffer.id);
	ERR_FAIL_NULL_V(buf, nullptr);

	// For readback buffers (staging buffers used by buffer_get_data), perform
	// async map to get actual GPU data.  This is critical for compute shader
	// readback, screenshot capture, and any CPU-side read of GPU results.
	//
	// The pattern: wgpuBufferMapAsync with AllowSpontaneous callback mode,
	// then wgpuQueueSubmit (empty) to flush, followed by polling via
	// wgpuBufferGetMapState until the map completes.
	if (buf->is_readback && buf->handle) {
		// WebGPU async readback: the buffer may have been mapped by
		// buffer_initiate_async_map() (called after GPU submit). We try
		// ProcessEvents to deliver any pending callbacks, and also check the
		// map state directly — if the buffer is Mapped, we can read it now
		// even if the C callback hasn't fired yet.
		if (!buf->shadow_map) {
			buf->shadow_map = (uint8_t *)memalloc(buf->size);
			memset(buf->shadow_map, 0, buf->size);
		}

		// Try to deliver pending callbacks.
		WGPUInstance inst = context_driver ? context_driver->get_instance() : nullptr;
		if (inst) {
			wgpuInstanceProcessEvents(inst);
		}

		// If the callback already fired, shadow has data.
		if (buf->map_complete) {
			buf->map_complete = false;
			return buf->shadow_map;
		}

		// Callback didn't fire, but check if the buffer is mapped anyway.
		// emdawnwebgpu may have completed the map at the JS level even
		// though the C callback hasn't been delivered yet.
		WGPUBufferMapState state = wgpuBufferGetMapState(buf->handle);
		if (state == WGPUBufferMapState_Mapped) {
			const void *mapped = wgpuBufferGetConstMappedRange(buf->handle, 0, buf->size);
			if (mapped) {
				memcpy(buf->shadow_map, mapped, buf->size);
				// Buffer was mapped at JS level before C callback fired.
			}
			wgpuBufferUnmap(buf->handle);
			return buf->shadow_map;
		}

		return buf->shadow_map;
	}

	// For non-readback buffers, use the shadow CPU buffer (for upload staging).
	// Mark dirty so buffer_unmap() will flush to GPU.
	if (!buf->shadow_map) {
		buf->shadow_map = (uint8_t *)memalloc(buf->size);
		memset(buf->shadow_map, 0, buf->size);
	}
	buf->map_dirty = true;
	return buf->shadow_map;
}

// Upload a shadow range to the GPU. (The redundant-upload skip that used to live
// here was removed once the 2D instance buffer stopped flushing its empty tail —
// the remaining uploads are small enough that content-hashing them wasn't worth
// the cache-invalidation complexity. See buffer_flush() / renderer_canvas_render.)
void RenderingDeviceDriverWebGPU::_buffer_flush_range(WGBuffer *p_buf, uint64_t p_offset, uint64_t p_size) {
	if (p_size == 0) {
		return;
	}
	wgpuQueueWriteBuffer(queue, p_buf->handle, p_offset, p_buf->shadow_map + p_offset, p_size);
}

void RenderingDeviceDriverWebGPU::buffer_unmap(BufferID p_buffer) {
	WGBuffer *buf = (WGBuffer *)(p_buffer.id);
	ERR_FAIL_NULL(buf);
	if (buf->shadow_map && buf->map_dirty) {
		// Flush only the dirty range if one was set, otherwise fall back to the
		// full buffer. command_copy_buffer_to_texture and command_copy_buffer
		// clear map_dirty after handling the transfer themselves, so in practice
		// this path is only hit for persistent dynamic buffers or unknown callers.
		uint64_t flush_offset = 0;
		uint64_t flush_size = buf->size;
		if (buf->dirty_end > buf->dirty_offset) {
			flush_offset = buf->dirty_offset;
			flush_size = buf->dirty_end - buf->dirty_offset;
		}
		_buffer_flush_range(buf, flush_offset, flush_size);
		buf->map_dirty = false;
		buf->dirty_offset = 0;
		buf->dirty_end = 0;
	}
}

uint8_t *RenderingDeviceDriverWebGPU::buffer_persistent_map_advance(BufferID p_buffer, uint64_t p_frames_drawn) {
	WGBuffer *buf = (WGBuffer *)(p_buffer.id);
	ERR_FAIL_NULL_V(buf, nullptr);
	if (!buf->shadow_map) {
		buf->shadow_map = (uint8_t *)memalloc(buf->size);
		memset(buf->shadow_map, 0, buf->size);
	}
	// Task 7.5: For dynamic persistent buffers, rotate to the next slice and
	// return a pointer into that slice. Godot writes one frame's worth of data
	// here, and the GPU reads from `frame_idx * per_frame_size` via dynamic offset.
	if (buf->is_dynamic() && buf->per_frame_size > 0 && frame_count > 1) {
		buf->frame_idx = (buf->frame_idx + 1) % frame_count;
		uint64_t slice_offset = (uint64_t)buf->frame_idx * buf->per_frame_size;
		// Set dirty range to just this frame's slice so buffer_flush() only
		// writes per_frame_size bytes instead of the entire multi-frame buffer.
		buf->dirty_offset = slice_offset;
		buf->dirty_end = slice_offset + buf->per_frame_size;
		return buf->shadow_map + slice_offset;
	}
	return buf->shadow_map;
}

uint64_t RenderingDeviceDriverWebGPU::buffer_get_dynamic_offsets(Span<BufferID> p_buffers) {
	// Task 7.5: Standalone path — packs frame_idx for each dynamic buffer into
	// 2-bit shifted slots (matching the Vulkan pattern). Consumed by the render
	// graph for buffers passed to command_render_bind_vertex_buffers (which
	// currently doesn't honor dynamic offsets on WebGPU; harmless to return here).
	uint64_t mask = 0;
	uint64_t shift = 0;
	for (const BufferID &bid : p_buffers) {
		const WGBuffer *buf = (const WGBuffer *)bid.id;
		if (!buf || !buf->is_dynamic()) {
			continue;
		}
		mask |= (uint64_t)buf->frame_idx << shift;
		shift += 2; // Matches Vulkan: frame_count never exceeds 4.
	}
	return mask;
}

void RenderingDeviceDriverWebGPU::buffer_flush(BufferID p_buffer, uint32_t p_used_size) {
	WGBuffer *buf = (WGBuffer *)(p_buffer.id);
	if (buf && buf->shadow_map) {
		// Flush only the dirty range if one was set (e.g., by
		// buffer_persistent_map_advance), otherwise fall back to full buffer.
		uint64_t flush_offset = 0;
		uint64_t flush_size = buf->size;
		if (buf->dirty_end > buf->dirty_offset) {
			flush_offset = buf->dirty_offset;
			flush_size = buf->dirty_end - buf->dirty_offset;
		} else if (buf->is_dynamic() && buf->per_frame_size > 0) {
			// dirty was already cleared by an earlier flush this frame. Dynamic
			// slices can be flushed more than once per frame (the 2D instance
			// buffer appends across multiple _render_batch_items calls without a
			// new map_advance), so the live data is still in the current slice —
			// flush from there, NOT from offset 0.
			flush_offset = (uint64_t)buf->frame_idx * buf->per_frame_size;
			flush_size = buf->per_frame_size;
		}
		// Upload only the bytes the caller actually wrote this frame. Persistent
		// slices (e.g. the 2D instance buffer) mark the whole ~2MB slice dirty but
		// typically write only a few hundred instances — uploading the empty tail
		// every frame was the dominant web CPU cost (wgpuQueueWriteBuffer).
		if (p_used_size != UINT32_MAX && (uint64_t)p_used_size < flush_size) {
			flush_size = p_used_size;
		}
		_buffer_flush_range(buf, flush_offset, flush_size);
		buf->dirty_offset = 0;
		buf->dirty_end = 0;
	}
}

void RenderingDeviceDriverWebGPU::buffer_write_direct(BufferID p_buffer, uint64_t p_offset, uint64_t p_size, const void *p_data) {
	WGBuffer *buf = (WGBuffer *)(p_buffer.id);
	ERR_FAIL_NULL(buf);
	uint64_t aligned_size = (p_size + 3) & ~3ULL;
	wgpuQueueWriteBuffer(queue, buf->handle, p_offset, p_data, aligned_size);
}

uint64_t RenderingDeviceDriverWebGPU::buffer_get_device_address(BufferID p_buffer) {
	return 0; // No device addresses in WebGPU.
}

void RenderingDeviceDriverWebGPU::buffer_initiate_async_map(BufferID p_buffer) {
	WGBuffer *buf = (WGBuffer *)(p_buffer.id);
	if (!buf || !buf->is_readback || !buf->handle) {
		WARN_PRINT("WebGPU buffer_initiate_async_map: skipped (null/not-readback)");
		return;
	}

	// Consume any completed previous map so shadow_map has its data,
	// then start a fresh map for the data the GPU just wrote.
	if (buf->map_complete) {
		buf->map_complete = false;
	}

	// Only initiate if the buffer isn't already pending a map.
	WGPUBufferMapState state = wgpuBufferGetMapState(buf->handle);
	if (state == WGPUBufferMapState_Unmapped) {
		if (!buf->shadow_map) {
			buf->shadow_map = (uint8_t *)memalloc(buf->size);
			memset(buf->shadow_map, 0, buf->size);
		}
		buf->map_pending = true;
		WGPUBufferMapCallbackInfo cb = {};
		cb.mode = WGPUCallbackMode_AllowSpontaneous;
		cb.callback = _buffer_deferred_map_cb;
		cb.userdata1 = buf;
		wgpuBufferMapAsync(buf->handle, WGPUMapMode_Read, 0, buf->size, cb);
	} else {
		// Buffer already pending or mapped, skip duplicate mapAsync.
	}
}

bool RenderingDeviceDriverWebGPU::buffer_map_ready(BufferID p_buffer) {
	WGBuffer *buf = (WGBuffer *)(p_buffer.id);
	if (!buf || !buf->is_readback || !buf->handle || !buf->map_pending) {
		return true;
	}
	// Deliver the map callback if the browser has resolved the map already.
	WGPUInstance inst = context_driver ? context_driver->get_instance() : nullptr;
	if (inst) {
		wgpuInstanceProcessEvents(inst);
	}
	return !buf->map_pending || wgpuBufferGetMapState(buf->handle) == WGPUBufferMapState_Mapped;
}

uint32_t RenderingDeviceDriverWebGPU::texture_get_gpu_pixel_size(TextureID p_texture) {
	WGTexture *tex = (WGTexture *)(p_texture.id);
	if (!tex || tex->rd_format == DATA_FORMAT_MAX) {
		return 0;
	}
	uint32_t gpu_size = wgpu_format_pixel_size(tex->format);
	uint32_t rd_size = get_image_format_pixel_size(tex->rd_format);
	return (gpu_size != rd_size) ? gpu_size : 0;
}

void RenderingDeviceDriverWebGPU::texture_readback_convert(TextureID p_texture,
		const uint8_t *p_src, uint32_t p_src_pitch,
		uint8_t *p_dst, uint32_t p_dst_pitch,
		uint32_t p_width, uint32_t p_height) {
	WGTexture *tex = (WGTexture *)(p_texture.id);
	if (!tex) {
		return;
	}
	uint32_t gpu_size = wgpu_format_pixel_size(tex->format);
	uint32_t rd_size = get_image_format_pixel_size(tex->rd_format);
	if (gpu_size == rd_size) {
		// No conversion needed — straight copy.
		for (uint32_t y = 0; y < p_height; y++) {
			memcpy(p_dst + y * p_dst_pitch, p_src + y * p_src_pitch, p_width * rd_size);
		}
		return;
	}

	// Float16 → Float32 readback: reverse of the float32→float16 downgrade.
	bool is_f16_to_f32 = false;
	uint32_t f16_channels = 0;
	if (tex->format == WGPUTextureFormat_R16Float &&
			tex->rd_format == DATA_FORMAT_R32_SFLOAT) {
		is_f16_to_f32 = true;
		f16_channels = 1;
	} else if (tex->format == WGPUTextureFormat_RG16Float &&
			tex->rd_format == DATA_FORMAT_R32G32_SFLOAT) {
		is_f16_to_f32 = true;
		f16_channels = 2;
	} else if (tex->format == WGPUTextureFormat_RGBA16Float &&
			tex->rd_format == DATA_FORMAT_R32G32B32A32_SFLOAT) {
		is_f16_to_f32 = true;
		f16_channels = 4;
	}

	if (is_f16_to_f32) {
		for (uint32_t y = 0; y < p_height; y++) {
			const uint16_t *src_row = (const uint16_t *)(p_src + y * p_src_pitch);
			float *dst_row = (float *)(p_dst + y * p_dst_pitch);
			for (uint32_t x = 0; x < p_width; x++) {
				for (uint32_t c = 0; c < f16_channels; c++) {
					dst_row[x * f16_channels + c] = Math::half_to_float(src_row[x * f16_channels + c]);
				}
			}
		}
		return;
	}

	// R8/RG8 promoted to R32Float/RG32Float: convert float [0,1] → uint8 [0,255]
	// R8/RG8 promoted to R32Uint/RG32Uint: convert uint32 → uint8
	uint32_t channels = rd_size; // For R8 = 1 channel, RG8 = 2 channels, etc.
	bool is_float = (tex->format == WGPUTextureFormat_R32Float ||
			tex->format == WGPUTextureFormat_RG32Float);
	bool is_uint = (tex->format == WGPUTextureFormat_R32Uint ||
			tex->format == WGPUTextureFormat_RG32Uint);
	bool is_sint = (tex->format == WGPUTextureFormat_R32Sint ||
			tex->format == WGPUTextureFormat_RG32Sint);

	for (uint32_t y = 0; y < p_height; y++) {
		const uint8_t *src_row = p_src + y * p_src_pitch;
		uint8_t *dst_row = p_dst + y * p_dst_pitch;
		for (uint32_t x = 0; x < p_width; x++) {
			for (uint32_t c = 0; c < channels; c++) {
				uint32_t src_offset = (x * channels + c) * 4; // 4 bytes per component (32-bit)
				uint32_t dst_offset = x * channels + c;
				if (is_float) {
					float f;
					memcpy(&f, src_row + src_offset, 4);
					f = CLAMP(f, 0.0f, 1.0f);
					dst_row[dst_offset] = (uint8_t)(f * 255.0f + 0.5f);
				} else if (is_uint) {
					uint32_t u;
					memcpy(&u, src_row + src_offset, 4);
					dst_row[dst_offset] = (uint8_t)MIN(u, 255u);
				} else if (is_sint) {
					int32_t s;
					memcpy(&s, src_row + src_offset, 4);
					dst_row[dst_offset] = (uint8_t)CLAMP(s, 0, 127);
				}
			}
		}
	}
}

void RenderingDeviceDriverWebGPU::texture_upload_convert(TextureID p_texture,
		const uint8_t *p_src, uint32_t p_src_pitch,
		uint8_t *p_dst, uint32_t p_dst_pitch,
		uint32_t p_width, uint32_t p_height) {
	WGTexture *tex = (WGTexture *)(p_texture.id);
	if (!tex) {
		return;
	}
	uint32_t gpu_size = wgpu_format_pixel_size(tex->format);
	uint32_t rd_size = get_image_format_pixel_size(tex->rd_format);
	if (gpu_size == rd_size) {
		for (uint32_t y = 0; y < p_height; y++) {
			memcpy(p_dst + y * p_dst_pitch, p_src + y * p_src_pitch, p_width * rd_size);
		}
		return;
	}

	// Float32 → Float16 downgrade: convert f32 data to f16 for devices
	// lacking float32-filterable (e.g. CurveTextures on Adreno).
	bool is_f32_to_f16 = false;
	uint32_t f16_channels = 0;
	if (tex->format == WGPUTextureFormat_R16Float &&
			tex->rd_format == DATA_FORMAT_R32_SFLOAT) {
		is_f32_to_f16 = true;
		f16_channels = 1;
	} else if (tex->format == WGPUTextureFormat_RG16Float &&
			tex->rd_format == DATA_FORMAT_R32G32_SFLOAT) {
		is_f32_to_f16 = true;
		f16_channels = 2;
	} else if (tex->format == WGPUTextureFormat_RGBA16Float &&
			tex->rd_format == DATA_FORMAT_R32G32B32A32_SFLOAT) {
		is_f32_to_f16 = true;
		f16_channels = 4;
	}

	if (is_f32_to_f16) {
		WEBGPU_DIAG({ console.log('[F32-UPLOAD] f32→f16 ch=' + $0 + ' w=' + $1 + ' h=' + $2 + ' src_pitch=' + $3 + ' dst_pitch=' + $4 + ' gpu_fmt=' + $5 + ' rd_fmt=' + $6); },
				(int)f16_channels, (int)p_width, (int)p_height, (int)p_src_pitch, (int)p_dst_pitch, (int)tex->format, (int)tex->rd_format);
		for (uint32_t y = 0; y < p_height; y++) {
			const float *src_row = (const float *)(p_src + y * p_src_pitch);
			uint16_t *dst_row = (uint16_t *)(p_dst + y * p_dst_pitch);
			for (uint32_t x = 0; x < p_width; x++) {
				for (uint32_t c = 0; c < f16_channels; c++) {
					dst_row[x * f16_channels + c] = Math::make_half_float(src_row[x * f16_channels + c]);
				}
			}
		}
		return;
	}

	// Log if we reach here unexpectedly for a format-downgraded texture.
	if (tex->format == WGPUTextureFormat_R16Float || tex->format == WGPUTextureFormat_RG16Float || tex->format == WGPUTextureFormat_RGBA16Float) {
		WEBGPU_DIAG({ console.error('[F32-UPLOAD-MISS] NO conversion for gpu_fmt=' + $0 + ' rd_fmt=' + $1 + ' gpu_size=' + $2 + ' rd_size=' + $3); },
				(int)tex->format, (int)tex->rd_format, (int)gpu_size, (int)rd_size);
	}

	// R8/RG8 promoted to R32Float/RG32Float: convert uint8 [0,255] → float [0,1]
	uint32_t channels = rd_size;
	bool is_float = (tex->format == WGPUTextureFormat_R32Float ||
			tex->format == WGPUTextureFormat_RG32Float);
	bool is_uint = (tex->format == WGPUTextureFormat_R32Uint ||
			tex->format == WGPUTextureFormat_RG32Uint);
	bool is_sint = (tex->format == WGPUTextureFormat_R32Sint ||
			tex->format == WGPUTextureFormat_RG32Sint);

	for (uint32_t y = 0; y < p_height; y++) {
		const uint8_t *src_row = p_src + y * p_src_pitch;
		uint8_t *dst_row = p_dst + y * p_dst_pitch;
		for (uint32_t x = 0; x < p_width; x++) {
			for (uint32_t c = 0; c < channels; c++) {
				uint32_t src_offset = x * channels + c;
				uint32_t dst_offset = (x * channels + c) * 4;
				if (is_float) {
					float f = (float)src_row[src_offset] / 255.0f;
					memcpy(dst_row + dst_offset, &f, 4);
				} else if (is_uint) {
					uint32_t u = src_row[src_offset];
					memcpy(dst_row + dst_offset, &u, 4);
				} else if (is_sint) {
					int32_t s = (int32_t)src_row[src_offset];
					memcpy(dst_row + dst_offset, &s, 4);
				}
			}
		}
	}
}

// =============================================================================
// ASYNC BUFFER READBACK (WebGPU-specific)
// =============================================================================

void RenderingDeviceDriverWebGPU::_readback_map_cb(WGPUMapAsyncStatus p_status, WGPUStringView p_message, void *p_userdata1, void *p_userdata2) {
	ReadbackEntry *entry = (ReadbackEntry *)p_userdata1;
	if (!entry) return;

	// Source was freed while the async map was in flight. Clean up the
	// orphaned entry that was kept alive specifically for this callback.
	if (entry->cancelled) {
		if (entry->staging) {
			if (p_status == WGPUMapAsyncStatus_Success) {
				wgpuBufferUnmap(entry->staging);
			}
			_wgpu_buffer_free(entry->staging);
		}
		if (entry->shadow) {
			memfree(entry->shadow);
		}
		memdelete(entry);
		return;
	}

	if (!entry->staging) return;

	if (p_status == WGPUMapAsyncStatus_Success) {
		const void *mapped = wgpuBufferGetConstMappedRange(entry->staging, 0, entry->size);
		if (mapped && entry->shadow) {
			memcpy(entry->shadow, mapped, entry->size);
			entry->has_data = true;
		}
		wgpuBufferUnmap(entry->staging);
	}
	entry->map_pending = false;
	entry->map_complete = true;
	web_jspi_wake(); // texture_get_data may be waiting for it.
}

bool RenderingDeviceDriverWebGPU::buffer_get_data_direct(BufferID p_buffer, uint64_t p_offset, uint64_t p_size, Vector<uint8_t> &r_data) {
	WGBuffer *buf = (WGBuffer *)(p_buffer.id);
	ERR_FAIL_NULL_V(buf, false);

	uint64_t key = (uint64_t)(uintptr_t)buf;
	ReadbackEntry *entry = nullptr;

	if (_readback_cache.has(key)) {
		entry = _readback_cache[key];
	}

	// If we have completed readback data from a previous frame, return it.
	if (entry && entry->has_data && entry->map_complete) {
		r_data.resize(p_size);
		memcpy(r_data.ptrw(), entry->shadow + p_offset, p_size);

		// Initiate a new readback for this frame's data.
		entry->map_complete = false;
		entry->map_pending = true;
		// Copy GPU buffer → persistent staging buffer.
		WGPUCommandEncoderDescriptor enc_desc = {};
		WGPUCommandEncoder encoder = wgpuDeviceCreateCommandEncoder(device, &enc_desc);
		wgpuCommandEncoderCopyBufferToBuffer(encoder, buf->handle, 0, entry->staging, 0, entry->size);
		WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(encoder, nullptr);
		wgpuQueueSubmit(queue, 1, &cmd);
		wgpuCommandBufferRelease(cmd);
		wgpuCommandEncoderRelease(encoder);

		// Initiate async map for next readback.
		WGPUBufferMapCallbackInfo cb = {};
		cb.mode = WGPUCallbackMode_AllowSpontaneous;
		cb.callback = _readback_map_cb;
		cb.userdata1 = entry;
		wgpuBufferMapAsync(entry->staging, WGPUMapMode_Read, 0, entry->size, cb);

		return true;
	}

	// First call for this buffer, or readback not yet complete.
	// Create persistent staging buffer and initiate first readback.
	if (!entry) {
		entry = memnew(ReadbackEntry);
		entry->size = buf->size;
		entry->shadow = (uint8_t *)memalloc(buf->size);
		memset(entry->shadow, 0, buf->size);

		// Create persistent staging buffer with CopyDst + MapRead.
		WGPUBufferDescriptor desc = {};
		desc.size = (buf->size + 3) & ~3ULL;
		desc.usage = WGPUBufferUsage_CopyDst | WGPUBufferUsage_MapRead;
		entry->staging = wgpuDeviceCreateBuffer(device, &desc);
		if (!entry->staging) {
			memfree(entry->shadow);
			memdelete(entry);
			ERR_FAIL_V_MSG(false, "WebGPU: buffer_get_data_direct: failed to create staging buffer.");
		}
		entry->map_complete = false;
		entry->has_data = false;

		_readback_cache[key] = entry;
	}

	if (!entry->map_complete && !entry->map_pending) {
		// Copy GPU buffer → persistent staging buffer.
		entry->map_pending = true;
		WGPUCommandEncoderDescriptor enc_desc = {};
		WGPUCommandEncoder encoder = wgpuDeviceCreateCommandEncoder(device, &enc_desc);
		wgpuCommandEncoderCopyBufferToBuffer(encoder, buf->handle, 0, entry->staging, 0, entry->size);
		WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(encoder, nullptr);
		wgpuQueueSubmit(queue, 1, &cmd);
		wgpuCommandBufferRelease(cmd);
		wgpuCommandEncoderRelease(encoder);

		// Initiate async map.
		WGPUBufferMapCallbackInfo cb = {};
		cb.mode = WGPUCallbackMode_AllowSpontaneous;
		cb.callback = _readback_map_cb;
		cb.userdata1 = entry;
		wgpuBufferMapAsync(entry->staging, WGPUMapMode_Read, 0, entry->size, cb);
	}

	// Return previous frame's data if available, otherwise signal "not ready"
	// by returning empty data (false → caller sees failure, not misleading zeros).
	if (entry->has_data) {
		r_data.resize(p_size);
		memcpy(r_data.ptrw(), entry->shadow + p_offset, p_size);
		return true;
	} else {
		r_data.clear();
		return false; // Not ready — data will be available next frame.
	}
}

WGPUBufferUsage RenderingDeviceDriverWebGPU::_buffer_usage_to_wgpu(BitField<BufferUsageBits> p_usage) const {
	WGPUBufferUsage flags = 0;
	if (p_usage.has_flag(BUFFER_USAGE_TRANSFER_FROM_BIT)) {
		flags |= WGPUBufferUsage_CopySrc;
	}
	if (p_usage.has_flag(BUFFER_USAGE_TRANSFER_TO_BIT)) {
		flags |= WGPUBufferUsage_CopyDst;
	}
	if (p_usage.has_flag(BUFFER_USAGE_UNIFORM_BIT)) {
		flags |= WGPUBufferUsage_Uniform;
	}
	if (p_usage.has_flag(BUFFER_USAGE_STORAGE_BIT) || p_usage.has_flag(BUFFER_USAGE_TEXEL_BIT)) {
		flags |= WGPUBufferUsage_Storage;
	}
	if (p_usage.has_flag(BUFFER_USAGE_INDEX_BIT)) {
		flags |= WGPUBufferUsage_Index;
	}
	if (p_usage.has_flag(BUFFER_USAGE_VERTEX_BIT)) {
		flags |= WGPUBufferUsage_Vertex;
	}
	if (p_usage.has_flag(BUFFER_USAGE_INDIRECT_BIT)) {
		flags |= WGPUBufferUsage_Indirect;
	}
	return flags;
}

// =============================================================================
// TEXTURES
// =============================================================================

// Returns the sRGB counterpart format for view compatibility, or Undefined if none.
static WGPUTextureFormat _get_srgb_view_format(WGPUTextureFormat p_format) {
	switch (p_format) {
		case WGPUTextureFormat_RGBA8Unorm: return WGPUTextureFormat_RGBA8UnormSrgb;
		case WGPUTextureFormat_RGBA8UnormSrgb: return WGPUTextureFormat_RGBA8Unorm;
		case WGPUTextureFormat_BGRA8Unorm: return WGPUTextureFormat_BGRA8UnormSrgb;
		case WGPUTextureFormat_BGRA8UnormSrgb: return WGPUTextureFormat_BGRA8Unorm;
		case WGPUTextureFormat_BC1RGBAUnorm: return WGPUTextureFormat_BC1RGBAUnormSrgb;
		case WGPUTextureFormat_BC1RGBAUnormSrgb: return WGPUTextureFormat_BC1RGBAUnorm;
		case WGPUTextureFormat_BC2RGBAUnorm: return WGPUTextureFormat_BC2RGBAUnormSrgb;
		case WGPUTextureFormat_BC2RGBAUnormSrgb: return WGPUTextureFormat_BC2RGBAUnorm;
		case WGPUTextureFormat_BC3RGBAUnorm: return WGPUTextureFormat_BC3RGBAUnormSrgb;
		case WGPUTextureFormat_BC3RGBAUnormSrgb: return WGPUTextureFormat_BC3RGBAUnorm;
		case WGPUTextureFormat_ETC2RGB8Unorm: return WGPUTextureFormat_ETC2RGB8UnormSrgb;
		case WGPUTextureFormat_ETC2RGB8UnormSrgb: return WGPUTextureFormat_ETC2RGB8Unorm;
		case WGPUTextureFormat_ETC2RGB8A1Unorm: return WGPUTextureFormat_ETC2RGB8A1UnormSrgb;
		case WGPUTextureFormat_ETC2RGB8A1UnormSrgb: return WGPUTextureFormat_ETC2RGB8A1Unorm;
		case WGPUTextureFormat_ETC2RGBA8Unorm: return WGPUTextureFormat_ETC2RGBA8UnormSrgb;
		case WGPUTextureFormat_ETC2RGBA8UnormSrgb: return WGPUTextureFormat_ETC2RGBA8Unorm;
		default: return WGPUTextureFormat_Undefined;
	}
}

RDD::TextureID RenderingDeviceDriverWebGPU::texture_create(const TextureFormat &p_format, const TextureView &p_view) {
	WGTexture *tex = new WGTexture();

	tex->format = _data_format_to_wgpu(p_format.format);
	tex->rd_format = p_format.format;
	tex->dimension = _texture_type_to_dimension(p_format.texture_type);
	tex->view_dimension = _texture_type_to_view_dimension(p_format.texture_type);
	tex->width = p_format.width;
	tex->height = p_format.height;
	tex->depth = p_format.depth;
	tex->mipmaps = p_format.mipmaps;
	tex->layers = p_format.array_layers;
	tex->sample_count = _supported_sample_count(p_format.samples);
	tex->usage = _texture_usage_to_wgpu(p_format.usage_bits);

	// WebGPU does not support R8/RG8/R16/RG16 (and RG11B10Ufloat without tier1)
	// as storage texel formats. Promote them when storage binding is needed.
	if (tex->usage & WGPUTextureUsage_StorageBinding) {
		tex->format = _promote_storage_format(tex->format);
		// Shaders split read_write storage textures the device cannot bind
		// directly (see _wgsl_read_write_storage_supported), convert read-only
		// ones when the WGSL feature is missing, and emulate 2D r32ui/r32i
		// image atomics via copyTextureToBuffer/copyBufferToTexture. Those need
		// CopySrc, CopyDst, and TextureBinding. Which shaders need them is only
		// known at shader creation, so always add them.
		tex->usage |= WGPUTextureUsage_CopySrc | WGPUTextureUsage_CopyDst | WGPUTextureUsage_TextureBinding;
	}

	// When float32-filterable is not supported (e.g. Adreno GPU), float32
	// textures cannot use linear filtering and get substituted with blank
	// fallbacks at bind time, losing all data.  Downgrade to float16 which
	// is universally filterable and preserves the data with sufficient
	// precision.  Only target textures that are not storage/render-attachment/
	// multisampled (those need exact format matching with compute shaders).
	if (!float32_filterable_supported &&
			!(tex->usage & WGPUTextureUsage_StorageBinding) &&
			!(tex->usage & WGPUTextureUsage_RenderAttachment) &&
			tex->sample_count == 1) {
		if (tex->format == WGPUTextureFormat_RGBA32Float) {
			tex->format = WGPUTextureFormat_RGBA16Float;
			WEBGPU_DIAG({ console.log('[F32-DOWNGRADE] RGBA32Float→RGBA16Float size=' + $0 + 'x' + $1 + ' usage=0x' + ($2).toString(16)); },
					(int)tex->width, (int)tex->height, (int)tex->usage);
		} else if (tex->format == WGPUTextureFormat_RG32Float) {
			tex->format = WGPUTextureFormat_RG16Float;
			WEBGPU_DIAG({ console.log('[F32-DOWNGRADE] RG32Float→RG16Float size=' + $0 + 'x' + $1 + ' usage=0x' + ($2).toString(16)); },
					(int)tex->width, (int)tex->height, (int)tex->usage);
		} else if (tex->format == WGPUTextureFormat_R32Float) {
			tex->format = WGPUTextureFormat_R16Float;
			WEBGPU_DIAG({ console.log('[F32-DOWNGRADE] R32Float→R16Float size=' + $0 + 'x' + $1 + ' usage=0x' + ($2).toString(16)); },
					(int)tex->width, (int)tex->height, (int)tex->usage);
		}
	}

	// WebGPU has no texture component swizzle (unlike Vulkan's VkComponentSwizzle).
	// Textures with non-identity swizzles (e.g., R8 with R→all broadcast) must be
	// handled at a higher level. The driver stores the swizzle for potential future
	// use but does NOT promote the format (Godot's upload data wouldn't match).
	// See: servers/rendering/renderer_rd/storage_rd/texture_storage.cpp which
	// handles swizzle emulation for backends that don't support it natively.

	// R4G4B4A4_UNORM_PACK16 does not exist in WebGPU and is backed by RGBA8Unorm.
	// Allow StorageBinding so cross-format copies from R16_UINT/R32Uint can unpack
	// the packed 4-bit channels via a compute pass.
	if (p_format.format == DATA_FORMAT_R4G4B4A4_UNORM_PACK16) {
		tex->usage |= WGPUTextureUsage_StorageBinding;
	}

	WGPUTextureDescriptor desc = {};
	desc.dimension = tex->dimension;
	desc.format = tex->format;
	desc.size.width = tex->width;
	desc.size.height = tex->height;
	desc.size.depthOrArrayLayers = (tex->dimension == WGPUTextureDimension_3D) ? tex->depth : tex->layers;
	desc.mipLevelCount = tex->mipmaps;
	desc.sampleCount = tex->sample_count;
	desc.usage = tex->usage;

	// Allow reinterpretation between sRGB and linear variants via texture views.
	// sRGB viewFormats are incompatible with StorageBinding in WebGPU/Dawn,
	// so skip adding them for storage textures.
	WGPUTextureFormat srgb_compat = _get_srgb_view_format(tex->format);
	if (srgb_compat != WGPUTextureFormat_Undefined && !(tex->usage & WGPUTextureUsage_StorageBinding)) {
		desc.viewFormatCount = 1;
		desc.viewFormats = &srgb_compat;
	}

	// Set a fallback label in the descriptor BEFORE creation so Dawn's error
	// formatter picks it up — Chrome/Dawn uses descriptor.label at creation time
	// for error messages, NOT the mutable GPUObjectBase.label property that
	// wgpuTextureSetLabel updates. Includes a monotonic counter so separate
	// allocations with identical dimensions are distinguishable in the logs.
	static uint32_t _tex_create_counter = 0;
	uint32_t _tex_id = _tex_create_counter++;
	char _tex_fallback[128];
	snprintf(_tex_fallback, sizeof(_tex_fallback), "unnamed#%u %ux%ux%u mip%u fmt%d usage0x%x",
			_tex_id, tex->width, tex->height, tex->layers, tex->mipmaps, (int)tex->format, (unsigned)tex->usage);
	desc.label = { _tex_fallback, WGPU_STRLEN };

	tex->handle = wgpuDeviceCreateTexture(device, &desc);
	if (tex->handle == nullptr) {
		delete tex;
		ERR_FAIL_V(TextureID());
	}
	tex->view_source = tex->handle; // Always the owning WGPUTexture; inherited by shared/sliced textures.
	tex->debug_create_id = _tex_id;

	// Create default view.
	WGPUTextureViewDescriptor view_desc = {};
	view_desc.format = tex->format;
	view_desc.dimension = tex->view_dimension;
	view_desc.baseMipLevel = 0;
	view_desc.mipLevelCount = tex->mipmaps;
	view_desc.baseArrayLayer = 0;
	view_desc.arrayLayerCount = tex->layers;
	view_desc.aspect = WGPUTextureAspect_All;

	tex->default_view = wgpuTextureCreateView(tex->handle, &view_desc);
	if (tex->default_view == nullptr) {
		wgpuTextureRelease(tex->handle);
		delete tex;
		ERR_FAIL_V_MSG(TextureID(), "WebGPU: wgpuTextureCreateView failed for default view.");
	}
	_create_sampled_view(tex, view_desc, p_view);

	tex->allocation_size = (uint64_t)get_image_format_required_size(p_format.format, tex->width, tex->height, tex->depth, tex->mipmaps) * tex->layers * tex->sample_count;
	memory_used += tex->allocation_size;

	return TextureID(tex);
}

RDD::TextureID RenderingDeviceDriverWebGPU::texture_create_from_extension(uint64_t p_native_texture, TextureType p_type, DataFormat p_format, uint32_t p_array_layers, bool p_depth_stencil, uint32_t p_mipmaps) {
	ERR_FAIL_COND_V_MSG(p_native_texture == 0 || p_native_texture > UINT32_MAX, TextureID(), "WebGPU: external texture key must fit in a non-zero uint32_t.");

	// The HTML shell and Godot share Module.preinitializedWebGPUDevice. The shell
	// registers GPUTexture objects by integer key; emdawnwebgpu then wraps the JS
	// object as a regular WGPUTexture handle usable by the RenderingDevice driver.
	WGPUTexture imported_texture = (WGPUTexture)(uintptr_t)EM_ASM_PTR({
		var textures = globalThis.GodotWebGPUExternalTextures;
		if (!(textures instanceof Map)) {
			console.error("WebGPU: globalThis.GodotWebGPUExternalTextures is not a Map.");
			return 0;
		}
		var texture = textures.get($0);
		if (!texture) {
			console.error("WebGPU: no external GPUTexture registered for key " + $0 + ".");
			return 0;
		}
		return WebGPU["importJsTexture"](texture);
	}, (uint32_t)p_native_texture);
	ERR_FAIL_NULL_V_MSG(imported_texture, TextureID(), "WebGPU: failed to import external browser GPUTexture.");

	WGTexture *tex = new WGTexture();
	tex->handle = imported_texture;
	tex->view_source = imported_texture;
	tex->format = wgpuTextureGetFormat(imported_texture);
	tex->rd_format = p_format;
	tex->dimension = wgpuTextureGetDimension(imported_texture);
	tex->view_dimension = _texture_type_to_view_dimension(p_type);
	tex->width = wgpuTextureGetWidth(imported_texture);
	tex->height = wgpuTextureGetHeight(imported_texture);
	const uint32_t depth_or_layers = wgpuTextureGetDepthOrArrayLayers(imported_texture);
	tex->depth = (tex->dimension == WGPUTextureDimension_3D) ? depth_or_layers : 1;
	tex->layers = (tex->dimension == WGPUTextureDimension_3D) ? 1 : depth_or_layers;
	tex->mipmaps = wgpuTextureGetMipLevelCount(imported_texture);
	tex->sample_count = wgpuTextureGetSampleCount(imported_texture);
	tex->usage = wgpuTextureGetUsage(imported_texture);
	tex->is_external = true;

	const WGPUTextureFormat expected_format = _data_format_to_wgpu(p_format);
	if (tex->format != expected_format || tex->layers != p_array_layers || tex->mipmaps != p_mipmaps) {
		const String mismatch = vformat("WebGPU: external texture metadata mismatch (format %d/%d, layers %u/%u, mipmaps %u/%u).",
				(int)tex->format, (int)expected_format, tex->layers, p_array_layers, tex->mipmaps, p_mipmaps);
		wgpuTextureRelease(imported_texture);
		delete tex;
		ERR_FAIL_V_MSG(TextureID(), mismatch);
	}

	WGPUTextureViewDescriptor view_desc = {};
	view_desc.format = tex->format;
	view_desc.dimension = tex->view_dimension;
	view_desc.baseMipLevel = 0;
	view_desc.mipLevelCount = tex->mipmaps;
	view_desc.baseArrayLayer = 0;
	view_desc.arrayLayerCount = tex->layers;
	view_desc.aspect = p_depth_stencil ? WGPUTextureAspect_DepthOnly : WGPUTextureAspect_All;
	tex->default_view = wgpuTextureCreateView(imported_texture, &view_desc);
	if (tex->default_view == nullptr) {
		wgpuTextureRelease(imported_texture);
		delete tex;
		ERR_FAIL_V_MSG(TextureID(), "WebGPU: failed to create a view for the external browser GPUTexture.");
	}

	return TextureID(tex);
}

// Returns true if the format is an sRGB variant.
static bool _is_srgb_format(WGPUTextureFormat p_format) {
	switch (p_format) {
		case WGPUTextureFormat_RGBA8UnormSrgb:
		case WGPUTextureFormat_BGRA8UnormSrgb:
		case WGPUTextureFormat_BC1RGBAUnormSrgb:
		case WGPUTextureFormat_BC2RGBAUnormSrgb:
		case WGPUTextureFormat_BC3RGBAUnormSrgb:
		case WGPUTextureFormat_ETC2RGB8UnormSrgb:
		case WGPUTextureFormat_ETC2RGB8A1UnormSrgb:
		case WGPUTextureFormat_ETC2RGBA8UnormSrgb:
			return true;
		default:
			return false;
	}
}

// RD views can swizzle components (e.g. alpha forced to one for opaque render
// targets, R broadcast for L8 images). WebGPU does that only with the
// texture-component-swizzle feature, which the emdawnwebgpu header predates,
// so the view is made on the JS object and imported.
void RenderingDeviceDriverWebGPU::_create_sampled_view(WGTexture *p_tex, const WGPUTextureViewDescriptor &p_desc, const TextureView &p_view) {
	const TextureSwizzle swizzle[4] = { p_view.swizzle_r, p_view.swizzle_g, p_view.swizzle_b, p_view.swizzle_a };
	char str[5] = "rgba";
	bool identity = true;
	for (int i = 0; i < 4; i++) {
		switch (swizzle[i]) {
			case TEXTURE_SWIZZLE_ZERO: str[i] = '0'; break;
			case TEXTURE_SWIZZLE_ONE: str[i] = '1'; break;
			case TEXTURE_SWIZZLE_R: str[i] = 'r'; break;
			case TEXTURE_SWIZZLE_G: str[i] = 'g'; break;
			case TEXTURE_SWIZZLE_B: str[i] = 'b'; break;
			case TEXTURE_SWIZZLE_A: str[i] = 'a'; break;
			default: break;
		}
		identity = identity && str[i] == "rgba"[i];
	}
	if (identity || !has_texture_component_swizzle || p_tex->sample_count > 1 || _is_depth_format(p_desc.format)) {
		return;
	}
	p_tex->sampled_view = (WGPUTextureView)(uintptr_t)EM_ASM_PTR({
		var t = WebGPU.getJsObject($0);
		var v = t.createView({
			"format": WebGPU.TextureFormat[$1],
			"dimension": WebGPU.TextureViewDimension[$2],
			"baseMipLevel": $3, "mipLevelCount": $4,
			"baseArrayLayer": $5, "arrayLayerCount": $6,
			"swizzle": UTF8ToString($7),
		});
		return WebGPU.importJsTextureView(v);
	}, p_tex->view_source, (int)p_desc.format, (int)p_desc.dimension, p_desc.baseMipLevel, p_desc.mipLevelCount, p_desc.baseArrayLayer, p_desc.arrayLayerCount, str);
}

RDD::TextureID RenderingDeviceDriverWebGPU::texture_create_shared(TextureID p_original_texture, const TextureView &p_view) {
	WGTexture *orig = (WGTexture *)(p_original_texture.id);
	ERR_FAIL_NULL_V(orig, TextureID());

	WGTexture *tex = new WGTexture();
	*tex = *orig; // Copy base properties.
	tex->allocation_size = 0; // The original owns the memory.
	tex->atomic_buffer = nullptr;
	tex->atomic_buffer_size = 0;
	tex->atomic_buffer_stride = 0;

	// Create a new view with potentially different format.
	// Preserve orig->format when the view does not reinterpret the format, so
	// promoted storage formats (e.g. RG8Uint -> RG32Uint) keep their GPU format.
	WGPUTextureViewDescriptor view_desc = {};
	if (p_view.format != DATA_FORMAT_MAX && p_view.format != orig->rd_format) {
		view_desc.format = _data_format_to_wgpu(p_view.format);
		tex->format = view_desc.format;
		tex->rd_format = p_view.format;
	} else {
		view_desc.format = orig->format;
	}
	view_desc.dimension = tex->view_dimension;
	view_desc.baseMipLevel = 0;
	view_desc.mipLevelCount = tex->mipmaps;
	view_desc.baseArrayLayer = 0;
	view_desc.arrayLayerCount = tex->layers;
	view_desc.aspect = WGPUTextureAspect_All;

	// sRGB formats are incompatible with StorageBinding in WebGPU.
	// If creating an sRGB view of a storage texture, fall back to linear format.
	// A storage texture was created with its format promoted (R16Float -> R32Float, ...); promote the view the same way.
	if (orig->usage & WGPUTextureUsage_StorageBinding) {
		view_desc.format = _is_srgb_format(view_desc.format) ? orig->format : _promote_storage_format(view_desc.format);
		tex->format = view_desc.format;
	}

	// view_source was already inherited from orig via *tex = *orig.
	if (tex->view_source == nullptr) {
		delete tex;
		ERR_FAIL_V_MSG(TextureID(), "WebGPU: texture_create_shared: original texture has no GPU handle (view_source is null).");
	}
	tex->default_view = wgpuTextureCreateView(tex->view_source, &view_desc);
	if (tex->default_view == nullptr) {
		delete tex;
		ERR_FAIL_V_MSG(TextureID(), "WebGPU: wgpuTextureCreateView failed for shared texture view.");
	}
	tex->sampled_view = nullptr; // Not the original's.
	_create_sampled_view(tex, view_desc, p_view);
	tex->handle = nullptr; // Shared texture does not own the WGPUTexture.

	return TextureID(tex);
}

RDD::TextureID RenderingDeviceDriverWebGPU::texture_create_shared_from_slice(TextureID p_original_texture, const TextureView &p_view, TextureSliceType p_slice_type, uint32_t p_layer, uint32_t p_layers, uint32_t p_mipmap, uint32_t p_mipmaps) {
	WGTexture *orig = (WGTexture *)(p_original_texture.id);
	ERR_FAIL_NULL_V(orig, TextureID());

	WGTexture *tex = new WGTexture();
	*tex = *orig;
	tex->allocation_size = 0; // The original owns the memory.
	tex->sampled_view = nullptr; // Not the original's.
	tex->atomic_buffer = nullptr;
	tex->atomic_buffer_size = 0;
	tex->atomic_buffer_stride = 0;

	WGPUTextureViewDescriptor view_desc = {};
	if (p_view.format != DATA_FORMAT_MAX && p_view.format != orig->rd_format) {
		view_desc.format = _data_format_to_wgpu(p_view.format);
		tex->format = view_desc.format;
		tex->rd_format = p_view.format;
	} else {
		view_desc.format = orig->format;
	}
	view_desc.baseMipLevel = p_mipmap;
	view_desc.mipLevelCount = p_mipmaps;
	view_desc.baseArrayLayer = p_layer;
	view_desc.arrayLayerCount = p_layers;
	view_desc.aspect = WGPUTextureAspect_All;

	switch (p_slice_type) {
		case TEXTURE_SLICE_2D:
			view_desc.dimension = WGPUTextureViewDimension_2D;
			break;
		case TEXTURE_SLICE_CUBEMAP:
			view_desc.dimension = WGPUTextureViewDimension_Cube;
			break;
		case TEXTURE_SLICE_3D:
			view_desc.dimension = WGPUTextureViewDimension_3D;
			break;
		case TEXTURE_SLICE_2D_ARRAY:
			view_desc.dimension = WGPUTextureViewDimension_2DArray;
			break;
		default:
			view_desc.dimension = orig->view_dimension;
			break;
	}

	// view_source was already inherited from orig via *tex = *orig.
	if (tex->view_source == nullptr) {
		delete tex;
		ERR_FAIL_V_MSG(TextureID(), "WebGPU: texture_create_shared_from_slice: original texture has no GPU handle (view_source is null).");
	}

	// sRGB formats are incompatible with StorageBinding in WebGPU.
	// Fall back to the parent's linear format if sRGB is requested on a storage texture.
	// A storage texture was created with its format promoted (R16Float -> R32Float, ...); promote the view the same way.
	if (orig->usage & WGPUTextureUsage_StorageBinding) {
		view_desc.format = _is_srgb_format(view_desc.format) ? orig->format : _promote_storage_format(view_desc.format);
		tex->format = view_desc.format;
	}

	tex->default_view = wgpuTextureCreateView(tex->view_source, &view_desc);
	if (tex->default_view == nullptr) {
		delete tex;
		ERR_FAIL_V_MSG(TextureID(), "WebGPU: wgpuTextureCreateView failed for sliced texture view.");
	}
	tex->handle = nullptr;
	tex->layers = p_layers;
	tex->mipmaps = p_mipmaps;

	// Update slice-specific metadata so downstream code (uniform set creation,
	// dimension fixups, allocation queries, subresource tracking) sees the
	// correct subresource instead of the parent's full extent.
	//
	// Bug this fixes: without this, tex->view_dimension still says 2DArray
	// (inherited from parent), so uniform_set_create's SAMPLER_WITH_TEXTURE
	// fixup thinks the slice doesn't match shader-expected 2D and re-creates
	// a view from view_source with baseMipLevel=0/baseArrayLayer=0 — i.e.
	// ignoring the slice and sampling the parent's mip 0 layer 0.
	tex->view_dimension = view_desc.dimension;

	// Track the slice's base offset into the parent, so future dimension
	// fixups can create correct subresource views rather than resetting to 0.
	tex->base_mipmap = p_mipmap;
	tex->base_layer = p_layer;

	// Update width/height to the mip level's extent so allocation-size and
	// similar queries return values for the actual subresource.
	for (uint32_t m = 0; m < p_mipmap; m++) {
		tex->width = MAX(1u, tex->width >> 1);
		tex->height = MAX(1u, tex->height >> 1);
		if (tex->depth > 1) {
			tex->depth = MAX(1u, tex->depth >> 1);
		}
	}

	return TextureID(tex);
}

// ---- Float copies of depth textures ----

WGPUTextureView RenderingDeviceDriverWebGPU::_depth_float_copy_view(WGTexture *p_tex) {
	// One 2D level and layer covers the depth buffers RD samples this way.
	if (p_tex == nullptr || p_tex->view_source == nullptr || p_tex->sample_count != 1 ||
			p_tex->view_dimension != WGPUTextureViewDimension_2D || p_tex->base_mipmap != 0 || p_tex->base_layer != 0 ||
			!(p_tex->usage & WGPUTextureUsage_TextureBinding)) {
		return nullptr;
	}
	if (DepthFloatCopy *existing = depth_float_copies.getptr(p_tex->view_source)) {
		return existing->view;
	}
	const WGPUTextureFormat format = float32_filterable_supported ? WGPUTextureFormat_R32Float : WGPUTextureFormat_R16Float;

	if (depth_copy_pipeline == nullptr) {
		static const char *code =
				"@group(0) @binding(0) var depth: texture_depth_2d;\n"
				"@vertex fn vs(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f {\n"
				"  let uv = vec2f(f32((i << 1u) & 2u), f32(i & 2u));\n"
				"  return vec4f(uv * 2.0 - 1.0, 0.0, 1.0);\n"
				"}\n"
				"@fragment fn fs(@builtin(position) p: vec4f) -> @location(0) vec4f {\n"
				"  return vec4f(textureLoad(depth, vec2i(p.xy), 0), 0.0, 0.0, 1.0);\n"
				"}\n";
		WGPUShaderSourceWGSL wgsl = {};
		wgsl.chain.sType = WGPUSType_ShaderSourceWGSL;
		wgsl.code = { code, WGPU_STRLEN };
		WGPUShaderModuleDescriptor md = {};
		md.nextInChain = &wgsl.chain;
		md.label = { "depth_float_copy", WGPU_STRLEN };
		WGPUShaderModule module = wgpuDeviceCreateShaderModule(device, &md);

		WGPUBindGroupLayoutEntry entry = {};
		entry.binding = 0;
		entry.visibility = WGPUShaderStage_Fragment;
		entry.texture.sampleType = WGPUTextureSampleType_Depth;
		entry.texture.viewDimension = WGPUTextureViewDimension_2D;
		WGPUBindGroupLayoutDescriptor bgl_desc = {};
		bgl_desc.entryCount = 1;
		bgl_desc.entries = &entry;
		depth_copy_bgl = wgpuDeviceCreateBindGroupLayout(device, &bgl_desc);

		WGPUPipelineLayoutDescriptor pl_desc = {};
		pl_desc.bindGroupLayoutCount = 1;
		pl_desc.bindGroupLayouts = &depth_copy_bgl;
		WGPUPipelineLayout layout = wgpuDeviceCreatePipelineLayout(device, &pl_desc);

		WGPUColorTargetState target = {};
		target.format = format;
		target.writeMask = WGPUColorWriteMask_All;
		WGPUFragmentState frag = {};
		frag.module = module;
		frag.entryPoint = { "fs", WGPU_STRLEN };
		frag.targetCount = 1;
		frag.targets = &target;
		WGPURenderPipelineDescriptor desc = {};
		desc.label = { "depth_float_copy", WGPU_STRLEN };
		desc.layout = layout;
		desc.vertex.module = module;
		desc.vertex.entryPoint = { "vs", WGPU_STRLEN };
		desc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
		desc.multisample.count = 1;
		desc.multisample.mask = 0xFFFFFFFFu;
		desc.fragment = &frag;
		depth_copy_pipeline = wgpuDeviceCreateRenderPipeline(device, &desc);
		wgpuPipelineLayoutRelease(layout);
		wgpuShaderModuleRelease(module);
		ERR_FAIL_NULL_V(depth_copy_pipeline, nullptr);
	}

	DepthFloatCopy copy;
	WGPUTextureDescriptor td = {};
	td.label = { "depth_float_copy", WGPU_STRLEN };
	td.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding;
	td.dimension = WGPUTextureDimension_2D;
	td.size = { p_tex->width, p_tex->height, 1 };
	td.format = format;
	td.mipLevelCount = 1;
	td.sampleCount = 1;
	copy.texture = wgpuDeviceCreateTexture(device, &td);
	ERR_FAIL_NULL_V(copy.texture, nullptr);
	copy.view = wgpuTextureCreateView(copy.texture, nullptr);

	WGPUTextureViewDescriptor vd = {};
	vd.dimension = WGPUTextureViewDimension_2D;
	vd.mipLevelCount = 1;
	vd.arrayLayerCount = 1;
	vd.aspect = WGPUTextureAspect_DepthOnly;
	WGPUTextureView depth_view = wgpuTextureCreateView(p_tex->view_source, &vd);
	WGPUBindGroupEntry bge = {};
	bge.binding = 0;
	bge.textureView = depth_view;
	WGPUBindGroupDescriptor bg_desc = {};
	bg_desc.layout = depth_copy_bgl;
	bg_desc.entryCount = 1;
	bg_desc.entries = &bge;
	copy.bind_group = wgpuDeviceCreateBindGroup(device, &bg_desc);
	wgpuTextureViewRelease(depth_view);

	depth_float_copies.insert(p_tex->view_source, copy);
	return copy.view;
}

void RenderingDeviceDriverWebGPU::_mark_depth_float_copies_dirty(WGCommandBuffer *p_cmd) {
	// Only a subpass that cleared or drew into its depth attachment changes it;
	// one that just tests against it leaves the copy valid.
	WGCommandBuffer::RenderState &rs = p_cmd->render_state;
	const bool written = rs.depth_written;
	rs.depth_written = false;
	if (!written || depth_float_copies.is_empty() || rs.render_pass == nullptr || rs.framebuffer == nullptr ||
			rs.current_subpass >= rs.render_pass->subpasses.size()) {
		return;
	}
	const uint32_t idx = rs.render_pass->subpasses[rs.current_subpass].depth_stencil_reference.attachment;
	if (idx == RDD::AttachmentReference::UNUSED || idx >= rs.framebuffer->attachments.size()) {
		return;
	}
	const WGTexture *att = rs.framebuffer->attachments[idx];
	if (att && att->view_source) {
		if (DepthFloatCopy *copy = depth_float_copies.getptr(att->view_source)) {
			copy->dirty = true;
		}
	}
}

// The depth texture a subpass renders into, or null.
WGPUTexture RenderingDeviceDriverWebGPU::_subpass_depth_texture(const WGRenderPass *p_render_pass, const WGFramebuffer *p_framebuffer, uint32_t p_subpass) {
	if (p_render_pass == nullptr || p_framebuffer == nullptr || p_subpass >= p_render_pass->subpasses.size()) {
		return nullptr;
	}
	const uint32_t idx = p_render_pass->subpasses[p_subpass].depth_stencil_reference.attachment;
	if (idx == RDD::AttachmentReference::UNUSED || idx >= p_framebuffer->attachments.size() || p_framebuffer->attachments[idx] == nullptr) {
		return nullptr;
	}
	return p_framebuffer->attachments[idx]->view_source;
}

// Refreshes the dirty copies before a pass. p_keep_dirty is the depth
// attachment of that pass: a pass cannot sample its own attachment (a feedback
// loop on Vulkan too), so its copy waits for the next pass. Several shadow
// passes into one atlas then copy it once, not once per pass.
void RenderingDeviceDriverWebGPU::_refresh_depth_float_copies(WGCommandBuffer *p_cmd, WGPUTexture p_keep_dirty) {
	bool ended = false;
	for (KeyValue<WGPUTexture, DepthFloatCopy> &kv : depth_float_copies) {
		DepthFloatCopy &copy = kv.value;
		if (!copy.dirty || kv.key == p_keep_dirty) {
			continue;
		}
		if (!ended) {
			p_cmd->end_active_encoder();
			p_cmd->invalidate_bind_groups();
			ended = true;
		}
		perf.depth_copies++;
		WGPURenderPassColorAttachment att = {};
		att.view = copy.view;
		att.depthSlice = WGPU_DEPTH_SLICE_UNDEFINED;
		att.loadOp = WGPULoadOp_Clear;
		att.storeOp = WGPUStoreOp_Store;
		WGPURenderPassDescriptor rp_desc = {};
		rp_desc.colorAttachmentCount = 1;
		rp_desc.colorAttachments = &att;
		WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(p_cmd->encoder, &rp_desc);
		wgpuRenderPassEncoderSetPipeline(pass, depth_copy_pipeline);
		wgpuRenderPassEncoderSetBindGroup(pass, 0, copy.bind_group, 0, nullptr);
		wgpuRenderPassEncoderDraw(pass, 3, 1, 0, 0);
		wgpuRenderPassEncoderEnd(pass);
		wgpuRenderPassEncoderRelease(pass);
		copy.dirty = false;
	}
}

void RenderingDeviceDriverWebGPU::_free_depth_float_copy(WGPUTexture p_handle) {
	if (DepthFloatCopy *copy = depth_float_copies.getptr(p_handle)) {
		wgpuBindGroupRelease(copy->bind_group);
		wgpuTextureViewRelease(copy->view);
		wgpuTextureDestroy(copy->texture);
		wgpuTextureRelease(copy->texture);
		depth_float_copies.erase(p_handle);
	}
}

void RenderingDeviceDriverWebGPU::texture_free(TextureID p_texture) {
	WGTexture *tex = (WGTexture *)(p_texture.id);
	ERR_FAIL_NULL(tex);

	// Drop any readback-cache entries keyed on this texture before its
	// pointer can be recycled by a future allocation. The cache key is
	// (uintptr_t)tex ^ (layer << 48) — see texture_get_data — so we mask
	// the high 16 bits when comparing to match across all layers.
	// If an async map is still in flight (!map_complete), we can't free the
	// entry here — the callback holds a pointer to it. Instead, mark it
	// cancelled; the callback will release the staging buffer/shadow and
	// delete the entry when it fires.
	{
		const uint64_t LAYER_MASK = 0xFFFF000000000000ULL;
		const uint64_t base = (uint64_t)(uintptr_t)tex;
		LocalVector<uint64_t> to_remove;
		for (KeyValue<uint64_t, ReadbackEntry *> &kv : _readback_cache) {
			if ((kv.key & ~LAYER_MASK) == (base & ~LAYER_MASK)) {
				ReadbackEntry *entry = kv.value;
				if (!entry->map_complete) {
					// Async map still in flight — let the callback clean up.
					entry->cancelled = true;
				} else {
					if (entry->staging) {
						_wgpu_buffer_free(entry->staging);
					}
					if (entry->shadow) {
						memfree(entry->shadow);
					}
					memdelete(entry);
				}
				to_remove.push_back(kv.key);
			}
		}
		for (uint64_t k : to_remove) {
			_readback_cache.erase(k);
		}
	}

	// Remove any rw_shadow_copy_map entries keyed on this texture's handle,
	// so stale handles can't match a recycled WGPUTexture later.
	if (tex->handle) {
		rw_shadow_copy_map.erase(tex->handle);
		_free_depth_float_copy(tex->handle);
	}

	if (tex->atomic_buffer) {
		_wgpu_buffer_free(tex->atomic_buffer);
		tex->atomic_buffer = nullptr;
		tex->atomic_buffer_size = 0;
		tex->atomic_buffer_stride = 0;
	}
	if (tex->default_view) {
		wgpuTextureViewRelease(tex->default_view);
	}
	if (tex->sampled_view) {
		wgpuTextureViewRelease(tex->sampled_view);
	}
	if (tex->handle && !tex->is_from_swap_chain) {
		// Destroy eagerly: wgpuTextureRelease only drops the JS-side reference,
		// leaving actual GPU memory reclamation to the browser's GC. Under
		// per-frame texture churn (e.g. uniform sets rebuilt every frame) GC
		// cannot keep up and dedicated VRAM balloons by GBs until the GPU
		// process dies. handle != nullptr means this WGTexture owns the GPU
		// texture (shared/sliced views carry view_source instead), and RD
		// defers driver-level frees until the frame's work completed, so an
		// eager destroy is safe here.
		if (!tex->is_external) {
			wgpuTextureDestroy(tex->handle);
		}
		wgpuTextureRelease(tex->handle);
	}
	memory_used -= tex->allocation_size;
	delete tex;
}

uint64_t RenderingDeviceDriverWebGPU::texture_get_allocation_size(TextureID p_texture) {
	WGTexture *tex = (WGTexture *)(p_texture.id);
	ERR_FAIL_NULL_V(tex, 0);
	// Use Godot's format-aware helper (handles compressed block sizes, mipmaps,
	// and per-format bpp). Fall back to a conservative bpp=4 estimate when the
	// rd_format wasn't stored (shared/sliced views, etc.).
	if (tex->rd_format != DATA_FORMAT_MAX) {
		uint64_t layer_size = get_image_format_required_size(tex->rd_format, tex->width, tex->height, tex->depth, tex->mipmaps);
		return layer_size * tex->layers;
	}
	return (uint64_t)tex->width * tex->height * tex->depth * tex->layers * 4;
}

void RenderingDeviceDriverWebGPU::texture_get_copyable_layout(TextureID p_texture, const TextureSubresource &p_subresource, TextureCopyableLayout *r_layout) {
	WGTexture *tex = (WGTexture *)(p_texture.id);
	ERR_FAIL_NULL(tex);
	ERR_FAIL_NULL(r_layout);

	uint32_t mip_width = MAX(1u, tex->width >> p_subresource.mipmap);
	uint32_t mip_height = MAX(1u, tex->height >> p_subresource.mipmap);
	uint32_t row_bytes = 0;
	uint32_t rows_for_size = mip_height;

	if (tex->rd_format != DATA_FORMAT_MAX) {
		// Compressed formats (BCn / ETC2 / ASTC) pack their data in fixed-size
		// blocks. Row pitch is (blocks_wide * block_byte_size) and "height" is
		// measured in blocks for the copy layout.
		uint32_t block_w = 1, block_h = 1;
		get_compressed_image_format_block_dimensions(tex->rd_format, block_w, block_h);
		if (block_w > 1 || block_h > 1) {
			uint32_t block_byte_size = get_compressed_image_format_block_byte_size(tex->rd_format);
			uint32_t blocks_wide = (mip_width + block_w - 1) / block_w;
			uint32_t blocks_tall = (mip_height + block_h - 1) / block_h;
			row_bytes = blocks_wide * block_byte_size;
			rows_for_size = blocks_tall;
		} else {
			// Use the actual GPU format's pixel size, not the original rd_format.
			// R8/RG8/R16/RG16 textures with STORAGE usage are promoted to 32-bit
			// equivalents (e.g. R8Unorm → R32Float), so the GPU-side bpp differs.
			row_bytes = mip_width * wgpu_format_pixel_size(tex->format);
		}
	} else {
		row_bytes = mip_width * 4; // Conservative fallback.
	}

	// WebGPU requires 256-byte row alignment for buffer <-> texture copies.
	r_layout->row_pitch = ((row_bytes + 255) / 256) * 256;
	r_layout->size = (uint64_t)r_layout->row_pitch * rows_for_size;
}

Vector<uint8_t> RenderingDeviceDriverWebGPU::texture_get_data(TextureID p_texture, uint32_t p_layer) {
	WGTexture *tex = (WGTexture *)(p_texture.id);
	ERR_FAIL_NULL_V(tex, Vector<uint8_t>());

	// Same frame-deferred readback pattern as buffer_get_data_direct.
	// First call: copy texture → staging buffer, initiate async map, return zeros.
	// Subsequent calls: return cached data from completed async map.

	uint64_t key = (uint64_t)(uintptr_t)tex ^ ((uint64_t)p_layer << 48);
	ReadbackEntry *entry = nullptr;

	if (_readback_cache.has(key)) {
		entry = _readback_cache[key];
	}

	// Two pixel sizes: the original Godot format (rd_bpp) for the output
	// Vector, and the actual GPU format (gpu_bpp) for staging buffer sizing
	// and the CopyTextureToBuffer stride. These diverge when the driver
	// promotes storage formats (R8→R32Float) or downgrades float32→float16.
	uint32_t rd_bpp = (tex->rd_format != DATA_FORMAT_MAX) ? get_image_format_pixel_size(tex->rd_format) : 4;
	if (rd_bpp == 0) {
		rd_bpp = 4;
	}
	uint32_t gpu_bpp = wgpu_format_pixel_size(tex->format);
	if (gpu_bpp == 0) {
		gpu_bpp = rd_bpp;
	}
	// All mipmaps, tightly packed one after another as on other drivers. In the
	// staging buffer each mip starts at a 256-byte aligned offset with 256-byte
	// aligned rows (a WebGPU copy requirement).
	struct MipLayout {
		uint32_t w, h, row_pitch;
		uint64_t offset;
	};
	LocalVector<MipLayout> mips;
	uint64_t buffer_size = 0;
	uint64_t result_size = 0;
	for (uint32_t m = 0; m < MAX(tex->mipmaps, 1u); m++) {
		MipLayout ml;
		ml.w = MAX(tex->width >> m, 1u);
		ml.h = MAX(tex->height >> m, 1u);
		ml.row_pitch = ((ml.w * gpu_bpp + 255) / 256) * 256;
		ml.offset = buffer_size;
		mips.push_back(ml);
		buffer_size += (((uint64_t)ml.row_pitch * ml.h + 255) / 256) * 256;
		result_size += (uint64_t)ml.w * ml.h * rd_bpp;
	}

	// If a readback is in flight, deliver pending callbacks and then probe the
	// buffer's map state directly. emdawnwebgpu may have completed the map at
	// the JS level even though the C callback hasn't been delivered yet (same
	// trick as buffer_map). If mapped, copy data into shadow and mark complete.
	if (entry && !entry->map_complete && entry->map_pending) {
		WGPUInstance inst = context_driver ? context_driver->get_instance() : nullptr;
		if (inst) wgpuInstanceProcessEvents(inst);
		if (!entry->map_complete) {
			WGPUBufferMapState state = wgpuBufferGetMapState(entry->staging);
			if (state == WGPUBufferMapState_Mapped) {
				const void *mapped = wgpuBufferGetConstMappedRange(entry->staging, 0, entry->size);
				if (mapped && entry->shadow) {
					memcpy(entry->shadow, mapped, entry->size);
					entry->has_data = true;
				}
				wgpuBufferUnmap(entry->staging);
				entry->map_pending = false;
				entry->map_complete = true;
			}
		}
	}

	// Return cached data if previous readback completed.
	if (entry && entry->has_data && entry->map_complete) {
		Vector<uint8_t> result;
		result.resize(result_size);
		uint8_t *dst = result.ptrw();

		for (const MipLayout &ml : mips) {
			const uint8_t *src = entry->shadow + ml.offset;
			uint32_t tight_row = ml.w * rd_bpp;
			if (gpu_bpp != rd_bpp) {
				// Format was promoted or downgraded — convert GPU data back to
				// the original Godot format (e.g. R32Float→R8, Float16→Float32).
				texture_readback_convert(p_texture, src, ml.row_pitch, dst, tight_row, ml.w, ml.h);
			} else {
				// No format divergence — un-pad from staging to tightly packed output.
				for (uint32_t y = 0; y < ml.h; y++) {
					memcpy(dst + y * tight_row, src + y * ml.row_pitch, tight_row);
				}
			}
			dst += (uint64_t)tight_row * ml.h;
		}

		// Mark consumed; do NOT auto-requeue. Each top-level call (e.g.
		// viewport.get_texture().get_image()) should reflect GPU state at call
		// time, not the previous call's snapshot. The next call to
		// texture_get_data falls through to the queue-fresh-copy path below.
		// For continuous readback the caller can simply call again next frame
		// and will get a fresh capture (one-frame extra latency, but always
		// current). Earlier streaming-style auto-requeue here caused
		// scroll-screenshot to show t_(n-1) on subsequent scrolls because the
		// post-Path-A copy snapshotted the *post-scroll* frame, not the next
		// pre-scroll frame.
		entry->has_data = false;

		return result;
	}

	// First call — create staging buffer and initiate readback.
	if (!entry) {
		entry = memnew(ReadbackEntry);
		entry->size = buffer_size;
		entry->shadow = (uint8_t *)memalloc(buffer_size);
		memset(entry->shadow, 0, buffer_size);

		WGPUBufferDescriptor desc = {};
		desc.size = (buffer_size + 3) & ~3ULL;
		desc.usage = WGPUBufferUsage_CopyDst | WGPUBufferUsage_MapRead;
		entry->staging = wgpuDeviceCreateBuffer(device, &desc);
		if (!entry->staging) {
			memfree(entry->shadow);
			memdelete(entry);
			ERR_FAIL_V_MSG(Vector<uint8_t>(), "WebGPU: texture_get_data: failed to create staging buffer.");
		}
		entry->map_complete = false;
		entry->has_data = false;

		_readback_cache[key] = entry;
	} else if (!entry->map_complete) {
		// Readback in flight from a previous call. Don't queue another copy /
		// mapAsync — wgpuBufferMapAsync on an already-pending buffer is a
		// validation error. Return empty to signal "not ready" — callers must
		// handle this (null Image) rather than receiving misleading zeros.
		return _readback_wait(entry) ? texture_get_data(p_texture, p_layer) : Vector<uint8_t>();
	}

	// Reaching here means: either a brand-new entry, or an existing entry
	// whose data was just consumed by Path A (has_data=false, map_complete=true).
	// In the latter case we're about to issue a fresh mapAsync, so reset
	// map_complete first — otherwise the next call's in-flight check would
	// see stale state.
	entry->map_complete = false;
	entry->map_pending = true;
	entry->has_data = false;

	// Copy texture to staging buffer.
	WGPUCommandEncoderDescriptor enc_desc = {};
	WGPUCommandEncoder encoder = wgpuDeviceCreateCommandEncoder(device, &enc_desc);
	for (uint32_t m = 0; m < mips.size(); m++) {
		const MipLayout &ml = mips[m];
		WGPUTexelCopyTextureInfo src_info = {};
		src_info.texture = tex->gpu_handle();
		src_info.mipLevel = tex->base_mipmap + m;
		src_info.origin = { 0, 0, p_layer };
		WGPUTexelCopyBufferInfo dst_info = {};
		dst_info.buffer = entry->staging;
		dst_info.layout.offset = ml.offset;
		dst_info.layout.bytesPerRow = ml.row_pitch;
		dst_info.layout.rowsPerImage = ml.h;
		WGPUExtent3D extent = { ml.w, ml.h, 1 };
		wgpuCommandEncoderCopyTextureToBuffer(encoder, &src_info, &dst_info, &extent);
	}
	WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(encoder, nullptr);
	wgpuQueueSubmit(queue, 1, &cmd);
	wgpuCommandBufferRelease(cmd);
	wgpuCommandEncoderRelease(encoder);

	WGPUBufferMapCallbackInfo cb = {};
	cb.mode = WGPUCallbackMode_AllowSpontaneous;
	cb.callback = _readback_map_cb;
	cb.userdata1 = entry;
	wgpuBufferMapAsync(entry->staging, WGPUMapMode_Read, 0, entry->size, cb);

	// Where the main loop runs through a promise (JSPI), wait for the map so the
	// caller gets the data now, as on other drivers (Texture2D.get_image() is
	// often called once, for example to build a texture array). Not while the
	// frame holds a swap chain texture or a resized canvas is unpresented; see
	// _pipeline_build().
	if (_readback_wait(entry)) {
		return texture_get_data(p_texture, p_layer); // Returns the mapped data.
	}

	// Return empty on first call — signals "not ready" to the caller.
	// Data will be available on the next call after frame_post_draw.
	return Vector<uint8_t>();
}

bool RenderingDeviceDriverWebGPU::_readback_wait(ReadbackEntry *p_entry) {
	// Unlike _pipeline_build(), this also waits while a canvas is unpresented
	// (e.g. at startup): returning no data is wrong, whereas a blank canvas for a
	// moment only looks wrong. A held swap chain texture would break the frame.
	while (!p_entry->map_complete && !_swapchain_texture_held && web_jspi_can_wait()) {
		web_boot_trace_note(WEB_BOOT_TRACE_READBACK_WAIT, 0);
		web_jspi_wait();
	}
	return p_entry->map_complete && p_entry->has_data;
}

BitField<RDD::TextureUsageBits> RenderingDeviceDriverWebGPU::texture_get_usages_supported_by_format(DataFormat p_format, bool p_cpu_readable) {
	// If there's no WebGPU equivalent, the format is unsupported.
	if (_data_format_to_wgpu(p_format) == WGPUTextureFormat_Undefined) {
		return 0;
	}
	// depth32float-stencil8 is an optional feature (requested in engine.js).
	if (p_format == DATA_FORMAT_D32_SFLOAT_S8_UINT && !wgpuDeviceHasFeature(device, WGPUFeatureName_Depth32FloatStencil8)) {
		return 0;
	}

	// These bits apply to every supported format.
	BitField<TextureUsageBits> flags = TEXTURE_USAGE_SAMPLING_BIT | TEXTURE_USAGE_CAN_UPDATE_BIT | TEXTURE_USAGE_CAN_COPY_FROM_BIT | TEXTURE_USAGE_CAN_COPY_TO_BIT;

	// Classify the format into depth/stencil, compressed, or plain color.
	bool is_depth_stencil = false;
	bool is_compressed = false;
	// Which optional compression family the format belongs to (so we can gate on
	// the corresponding adapter feature). Only meaningful when is_compressed.
	bool needs_bc = false;
	bool needs_etc2 = false;
	bool needs_astc = false;

	switch (p_format) {
		// Depth and depth/stencil formats.
		case DATA_FORMAT_D16_UNORM:
		case DATA_FORMAT_X8_D24_UNORM_PACK32:
		case DATA_FORMAT_D32_SFLOAT:
		case DATA_FORMAT_S8_UINT:
		case DATA_FORMAT_D16_UNORM_S8_UINT:
		case DATA_FORMAT_D24_UNORM_S8_UINT:
		case DATA_FORMAT_D32_SFLOAT_S8_UINT:
			is_depth_stencil = true;
			break;

		// BC compressed formats.
		case DATA_FORMAT_BC1_RGB_UNORM_BLOCK:
		case DATA_FORMAT_BC1_RGB_SRGB_BLOCK:
		case DATA_FORMAT_BC1_RGBA_UNORM_BLOCK:
		case DATA_FORMAT_BC1_RGBA_SRGB_BLOCK:
		case DATA_FORMAT_BC2_UNORM_BLOCK:
		case DATA_FORMAT_BC2_SRGB_BLOCK:
		case DATA_FORMAT_BC3_UNORM_BLOCK:
		case DATA_FORMAT_BC3_SRGB_BLOCK:
		case DATA_FORMAT_BC4_UNORM_BLOCK:
		case DATA_FORMAT_BC4_SNORM_BLOCK:
		case DATA_FORMAT_BC5_UNORM_BLOCK:
		case DATA_FORMAT_BC5_SNORM_BLOCK:
		case DATA_FORMAT_BC6H_UFLOAT_BLOCK:
		case DATA_FORMAT_BC6H_SFLOAT_BLOCK:
		case DATA_FORMAT_BC7_UNORM_BLOCK:
		case DATA_FORMAT_BC7_SRGB_BLOCK:
			is_compressed = true;
			needs_bc = true;
			break;
		// ETC2 compressed formats.
		case DATA_FORMAT_ETC2_R8G8B8_UNORM_BLOCK:
		case DATA_FORMAT_ETC2_R8G8B8_SRGB_BLOCK:
		case DATA_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK:
		case DATA_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK:
		case DATA_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK:
		case DATA_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK:
		case DATA_FORMAT_EAC_R11_UNORM_BLOCK:
		case DATA_FORMAT_EAC_R11_SNORM_BLOCK:
		case DATA_FORMAT_EAC_R11G11_UNORM_BLOCK:
		case DATA_FORMAT_EAC_R11G11_SNORM_BLOCK:
			is_compressed = true;
			needs_etc2 = true;
			break;
		// ASTC compressed formats.
		case DATA_FORMAT_ASTC_4x4_UNORM_BLOCK:
		case DATA_FORMAT_ASTC_4x4_SRGB_BLOCK:
		case DATA_FORMAT_ASTC_5x4_UNORM_BLOCK:
		case DATA_FORMAT_ASTC_5x4_SRGB_BLOCK:
		case DATA_FORMAT_ASTC_5x5_UNORM_BLOCK:
		case DATA_FORMAT_ASTC_5x5_SRGB_BLOCK:
		case DATA_FORMAT_ASTC_6x5_UNORM_BLOCK:
		case DATA_FORMAT_ASTC_6x5_SRGB_BLOCK:
		case DATA_FORMAT_ASTC_6x6_UNORM_BLOCK:
		case DATA_FORMAT_ASTC_6x6_SRGB_BLOCK:
		case DATA_FORMAT_ASTC_8x5_UNORM_BLOCK:
		case DATA_FORMAT_ASTC_8x5_SRGB_BLOCK:
		case DATA_FORMAT_ASTC_8x6_UNORM_BLOCK:
		case DATA_FORMAT_ASTC_8x6_SRGB_BLOCK:
		case DATA_FORMAT_ASTC_8x8_UNORM_BLOCK:
		case DATA_FORMAT_ASTC_8x8_SRGB_BLOCK:
		case DATA_FORMAT_ASTC_10x5_UNORM_BLOCK:
		case DATA_FORMAT_ASTC_10x5_SRGB_BLOCK:
		case DATA_FORMAT_ASTC_10x6_UNORM_BLOCK:
		case DATA_FORMAT_ASTC_10x6_SRGB_BLOCK:
		case DATA_FORMAT_ASTC_10x8_UNORM_BLOCK:
		case DATA_FORMAT_ASTC_10x8_SRGB_BLOCK:
		case DATA_FORMAT_ASTC_10x10_UNORM_BLOCK:
		case DATA_FORMAT_ASTC_10x10_SRGB_BLOCK:
		case DATA_FORMAT_ASTC_12x10_UNORM_BLOCK:
		case DATA_FORMAT_ASTC_12x10_SRGB_BLOCK:
		case DATA_FORMAT_ASTC_12x12_UNORM_BLOCK:
		case DATA_FORMAT_ASTC_12x12_SRGB_BLOCK:
			is_compressed = true;
			needs_astc = true;
			break;

		default:
			break;
	}

	if (is_depth_stencil) {
		flags.set_flag(TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
		// Depth textures can't be updated via CAN_UPDATE (CopyDst is not allowed).
		flags.clear_flag(TEXTURE_USAGE_CAN_UPDATE_BIT);
		return flags;
	}

	if (is_compressed) {
		// Gate on the corresponding optional feature — if the device didn't
		// request it, the WGPU format technically exists in the enum but any
		// attempt to create a texture with it will fail validation. Reporting
		// it as unsupported here lets Godot fall back to CPU decompression.
		if ((needs_bc && !has_texture_compression_bc) ||
				(needs_etc2 && !has_texture_compression_etc2) ||
				(needs_astc && !has_texture_compression_astc)) {
			return 0;
		}
		// Compressed textures: sampling + copy only, no render attachment, no
		// storage. CAN_UPDATE stays set — it maps to WGPUTextureUsage_CopyDst,
		// which is valid for compressed textures (uploaded via queue.writeTexture).
		return flags;
	}

	// Plain color format: render attachment is generally supported.
	flags.set_flag(TEXTURE_USAGE_COLOR_ATTACHMENT_BIT);

	// Storage binding: only formats explicitly listed in the WebGPU spec support it.
	// See https://gpuweb.github.io/gpuweb/#storage-texel-format-capability-matrix
	// Formats not natively supported (R8, RG8, R16, RG16) are included here because
	// Godot's renderer uses them with storage; they are silently upgraded to 32-bit
	// equivalents at WGPUTexture creation time and in WGSL text.
	switch (p_format) {
		case DATA_FORMAT_R8_UNORM:
		case DATA_FORMAT_R8_SNORM:
		case DATA_FORMAT_R8_UINT:
		case DATA_FORMAT_R8_SINT:
		case DATA_FORMAT_R8G8_UNORM:
		case DATA_FORMAT_R8G8_SNORM:
		case DATA_FORMAT_R8G8_UINT:
		case DATA_FORMAT_R8G8_SINT:
		case DATA_FORMAT_R8G8B8A8_UNORM:
		case DATA_FORMAT_R8G8B8A8_SNORM:
		case DATA_FORMAT_R8G8B8A8_UINT:
		case DATA_FORMAT_R8G8B8A8_SINT:
		case DATA_FORMAT_R16_SFLOAT:
		case DATA_FORMAT_R16_SNORM:
		case DATA_FORMAT_R16_UNORM:
		case DATA_FORMAT_R16_UINT:
		case DATA_FORMAT_R16_SINT:
		case DATA_FORMAT_R16G16_SFLOAT:
		case DATA_FORMAT_R16G16_SNORM:
		case DATA_FORMAT_R16G16_UNORM:
		case DATA_FORMAT_R16G16_SINT:
		case DATA_FORMAT_R16G16_UINT:
		case DATA_FORMAT_R16G16B16A16_SFLOAT:
		case DATA_FORMAT_R16G16B16A16_UINT:
		case DATA_FORMAT_R16G16B16A16_SINT:
		case DATA_FORMAT_R32_SFLOAT:
		case DATA_FORMAT_R32_UINT:
		case DATA_FORMAT_R32_SINT:
		case DATA_FORMAT_R32G32_SFLOAT:
		case DATA_FORMAT_R32G32_UINT:
		case DATA_FORMAT_R32G32_SINT:
		case DATA_FORMAT_R32G32B32A32_SFLOAT:
		case DATA_FORMAT_R32G32B32A32_UINT:
		case DATA_FORMAT_R32G32B32A32_SINT:
		case DATA_FORMAT_B10G11R11_UFLOAT_PACK32:
			flags.set_flag(TEXTURE_USAGE_STORAGE_BIT);
			break;
		default:
			break;
	}

	return flags;
}

bool RenderingDeviceDriverWebGPU::texture_can_make_shared_with_format(TextureID p_texture, DataFormat p_format, bool &r_raw_reinterpretation) {
	r_raw_reinterpretation = false;
	WGTexture *tex = (WGTexture *)(p_texture.id);
	ERR_FAIL_NULL_V(tex, true);

	if (p_format == DATA_FORMAT_MAX || p_format == tex->rd_format) {
		return true;
	}

	WGPUTextureFormat dst_fmt = _data_format_to_wgpu(p_format);
	if (dst_fmt == WGPUTextureFormat_Undefined) {
		return false;
	}

	// WebGPU only allows a view format to differ from the texture format by
	// sRGB/linear (same-format views and sRGB pairs keep the existing view path).
	// Any other reinterpretation (e.g. R32_UINT -> RGB9E5Ufloat or
	// R16_UINT -> R4G4B4A4_UNORM_PACK16) uses RenderingDevice's shared_fallback
	// sampled copy, updated via command_copy_texture whenever the source changes.
	if (dst_fmt == tex->format) {
		return true;
	}
	if (_get_srgb_view_format(tex->format) == dst_fmt) {
		return true;
	}
	return false;
}

WGPUTextureUsage RenderingDeviceDriverWebGPU::_texture_usage_to_wgpu(BitField<TextureUsageBits> p_usage) const {
	WGPUTextureUsage flags = 0;
	if (p_usage.has_flag(TEXTURE_USAGE_SAMPLING_BIT)) {
		flags |= WGPUTextureUsage_TextureBinding;
	}
	if (p_usage.has_flag(TEXTURE_USAGE_COLOR_ATTACHMENT_BIT) || p_usage.has_flag(TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)) {
		flags |= WGPUTextureUsage_RenderAttachment;
	}
	if (p_usage.has_flag(TEXTURE_USAGE_STORAGE_BIT) || p_usage.has_flag(TEXTURE_USAGE_STORAGE_ATOMIC_BIT)) {
		flags |= WGPUTextureUsage_StorageBinding;
	}
	if (p_usage.has_flag(TEXTURE_USAGE_CPU_READ_BIT) || p_usage.has_flag(TEXTURE_USAGE_CAN_COPY_FROM_BIT)) {
		flags |= WGPUTextureUsage_CopySrc;
	}
	if (p_usage.has_flag(TEXTURE_USAGE_CAN_UPDATE_BIT) || p_usage.has_flag(TEXTURE_USAGE_CAN_COPY_TO_BIT)) {
		flags |= WGPUTextureUsage_CopyDst;
	}
	return flags;
}

WGPUTextureDimension RenderingDeviceDriverWebGPU::_texture_type_to_dimension(TextureType p_type) const {
	switch (p_type) {
		case TEXTURE_TYPE_1D:
			return WGPUTextureDimension_1D;
		case TEXTURE_TYPE_3D:
			return WGPUTextureDimension_3D;
		default:
			return WGPUTextureDimension_2D;
	}
}

WGPUTextureViewDimension RenderingDeviceDriverWebGPU::_texture_type_to_view_dimension(TextureType p_type) const {
	switch (p_type) {
		case TEXTURE_TYPE_1D:
			return WGPUTextureViewDimension_1D;
		case TEXTURE_TYPE_2D:
			return WGPUTextureViewDimension_2D;
		case TEXTURE_TYPE_3D:
			return WGPUTextureViewDimension_3D;
		case TEXTURE_TYPE_CUBE:
			return WGPUTextureViewDimension_Cube;
		case TEXTURE_TYPE_2D_ARRAY:
			return WGPUTextureViewDimension_2DArray;
		case TEXTURE_TYPE_CUBE_ARRAY:
			return WGPUTextureViewDimension_CubeArray;
		default:
			return WGPUTextureViewDimension_2D;
	}
}

WGPUTextureFormat RenderingDeviceDriverWebGPU::_data_format_to_wgpu(DataFormat p_format) const {
	// O(1) lookup into the static table from pixel_formats_webgpu.h.
	if ((uint32_t)p_format < (uint32_t)DATA_FORMAT_MAX) {
		WGPUTextureFormat fmt = RD_TO_WGPU_FORMAT[(uint32_t)p_format];
		if (fmt != WGPUTextureFormat_Undefined) {
			return fmt;
		}
		// The table maps some formats to Undefined that we can approximate.
		// Fall through to handle these special cases.
	}

	// Fallback approximations for formats not in the base WebGPU spec.
	switch (p_format) {
		// R4G4B4A4_UNORM_PACK16 is not in WebGPU; RGBA8Unorm represents every
		// 4-bit UNORM value (k/15 == (k*17)/255) exactly and is filterable.
		case DATA_FORMAT_R4G4B4A4_UNORM_PACK16: return WGPUTextureFormat_RGBA8Unorm;
		// R16/RG16/RGBA16 Unorm/Snorm: not in emdawnwebgpu 4.0.10, use float fallback.
		case DATA_FORMAT_R16_UNORM:
		case DATA_FORMAT_R16_SNORM: return WGPUTextureFormat_R16Float;
		case DATA_FORMAT_R16G16_UNORM:
		case DATA_FORMAT_R16G16_SNORM: return WGPUTextureFormat_RG16Float;
		case DATA_FORMAT_R16G16B16A16_UNORM:
		case DATA_FORMAT_R16G16B16A16_SNORM: return WGPUTextureFormat_RGBA16Float;
		// No depth16+stencil8 in WebGPU; use depth24plus-stencil8 as nearest approximation.
		case DATA_FORMAT_D16_UNORM_S8_UINT: return WGPUTextureFormat_Depth24PlusStencil8;
		// 3-component (RGB) formats don't exist as WebGPU *texture* formats, only as
		// vertex attribute formats (handled by _data_format_to_wgpu_vertex). Return
		// Undefined silently here — texture_get_usages_supported_by_format probes every
		// DataFormat for texture-usage compat, and we don't want to spam warnings for
		// legitimate vertex-only formats.
		case DATA_FORMAT_R32G32B32_UINT:
		case DATA_FORMAT_R32G32B32_SINT:
		case DATA_FORMAT_R32G32B32_SFLOAT:
		case DATA_FORMAT_R16G16B16_UNORM:
		case DATA_FORMAT_R16G16B16_SNORM:
		case DATA_FORMAT_R16G16B16_UINT:
		case DATA_FORMAT_R16G16B16_SINT:
		case DATA_FORMAT_R16G16B16_SFLOAT:
		case DATA_FORMAT_R8G8B8_UNORM:
		case DATA_FORMAT_R8G8B8_SNORM:
		case DATA_FORMAT_R8G8B8_UINT:
		case DATA_FORMAT_R8G8B8_SINT:
			return WGPUTextureFormat_Undefined;
		default: {
			static thread_local LocalVector<int> warned_formats;
			int ifmt = (int)p_format;
			bool already_warned = false;
			for (uint32_t i = 0; i < warned_formats.size(); i++) {
				if (warned_formats[i] == ifmt) { already_warned = true; break; }
			}
			if (!already_warned) {
				warned_formats.push_back(ifmt);
				WARN_PRINT(vformat("WebGPU: Unsupported DataFormat %d (further occurrences suppressed)", ifmt));
			}
			return WGPUTextureFormat_Undefined;
		}
	}
}

// WebGPU does not support R8/RG8/R16/RG16 as storage texel formats. Any texture or
// render target that must carry STORAGE usage has to be created as a 32-bit variant
// instead. This helper centralizes that promotion so texture_create() and
// render_pipeline_create() stay in sync — otherwise a texture upgraded to R32Float
// gets bound to a pipeline that was built for R8Unorm and every submit fails with a
// GPUValidationError. Canvas SDF (R8_UNORM + STORAGE_BIT + COLOR_ATTACHMENT_BIT) is
// the motivating case.
WGPUTextureFormat RenderingDeviceDriverWebGPU::_promote_storage_format(WGPUTextureFormat p_format) const {
	switch (p_format) {
		// 8-bit formats: with texture-formats-tier1, these are valid storage texel
		// formats natively. Keeping the original format preserves blendable/filterable
		// properties (R32Float is not blendable on Adreno without float32-blendable).
		// The WGSL r8/rg8 replacement is also tier1-conditional, so shader and texture
		// formats stay in sync.
		case WGPUTextureFormat_R8Unorm:
		case WGPUTextureFormat_R8Snorm:
			if (has_texture_formats_tier1) { return p_format; }
			return WGPUTextureFormat_R32Float;
		case WGPUTextureFormat_R8Uint:
			if (has_texture_formats_tier1) { return p_format; }
			return WGPUTextureFormat_R32Uint;
		case WGPUTextureFormat_R8Sint:
			if (has_texture_formats_tier1) { return p_format; }
			return WGPUTextureFormat_R32Sint;
		case WGPUTextureFormat_RG8Unorm:
		case WGPUTextureFormat_RG8Snorm:
			if (has_texture_formats_tier1) { return p_format; }
			return WGPUTextureFormat_RG32Float;
		case WGPUTextureFormat_RG8Uint:
			if (has_texture_formats_tier1) { return p_format; }
			return WGPUTextureFormat_RG32Uint;
		case WGPUTextureFormat_RG8Sint:
			if (has_texture_formats_tier1) { return p_format; }
			return WGPUTextureFormat_RG32Sint;
		// 16-bit formats: always promote. Shaders reference the 32-bit version
		// and there is no matching WGSL replacement for these.
		case WGPUTextureFormat_R16Float:
		// R16Snorm/R16Unorm not in base emdawnwebgpu 4.0.10 headers
			return WGPUTextureFormat_R32Float;
		case WGPUTextureFormat_R16Uint:
			return WGPUTextureFormat_R32Uint;
		case WGPUTextureFormat_R16Sint:
			return WGPUTextureFormat_R32Sint;
		case WGPUTextureFormat_RG16Float:
		// RG16Snorm/RG16Unorm not in base emdawnwebgpu 4.0.10 headers
			return WGPUTextureFormat_RG32Float;
		case WGPUTextureFormat_RG16Uint:
			return WGPUTextureFormat_RG32Uint;
		case WGPUTextureFormat_RG16Sint:
			return WGPUTextureFormat_RG32Sint;
		case WGPUTextureFormat_RG11B10Ufloat:
			if (has_texture_formats_tier1) { return p_format; }
			return WGPUTextureFormat_RGBA16Float;
		// RGBA16Snorm/RGBA16Unorm not in base emdawnwebgpu 4.0.10 headers
		default:
			return p_format;
	}
}

RDD::DataFormat RenderingDeviceDriverWebGPU::_wgpu_to_data_format(WGPUTextureFormat p_format) const {
	// TODO: Full reverse mapping. For now, handle common cases.
	switch (p_format) {
		case WGPUTextureFormat_BGRA8Unorm: return DATA_FORMAT_B8G8R8A8_UNORM;
		case WGPUTextureFormat_RGBA8Unorm: return DATA_FORMAT_R8G8B8A8_UNORM;
		default: return DATA_FORMAT_MAX;
	}
}

WGPUVertexFormat RenderingDeviceDriverWebGPU::_data_format_to_wgpu_vertex(DataFormat p_format) {
	switch (p_format) {
		case DATA_FORMAT_R32_SFLOAT: return WGPUVertexFormat_Float32;
		case DATA_FORMAT_R32G32_SFLOAT: return WGPUVertexFormat_Float32x2;
		case DATA_FORMAT_R32G32B32_SFLOAT: return WGPUVertexFormat_Float32x3;
		case DATA_FORMAT_R32G32B32A32_SFLOAT: return WGPUVertexFormat_Float32x4;
		case DATA_FORMAT_R32_UINT: return WGPUVertexFormat_Uint32;
		case DATA_FORMAT_R32G32_UINT: return WGPUVertexFormat_Uint32x2;
		case DATA_FORMAT_R32G32B32_UINT: return WGPUVertexFormat_Uint32x3;
		case DATA_FORMAT_R32G32B32A32_UINT: return WGPUVertexFormat_Uint32x4;
		case DATA_FORMAT_R32_SINT: return WGPUVertexFormat_Sint32;
		case DATA_FORMAT_R32G32_SINT: return WGPUVertexFormat_Sint32x2;
		case DATA_FORMAT_R32G32B32_SINT: return WGPUVertexFormat_Sint32x3;
		case DATA_FORMAT_R32G32B32A32_SINT: return WGPUVertexFormat_Sint32x4;
		case DATA_FORMAT_R16G16_SFLOAT: return WGPUVertexFormat_Float16x2;
		case DATA_FORMAT_R16G16B16A16_SFLOAT: return WGPUVertexFormat_Float16x4;
		case DATA_FORMAT_R16G16_UINT: return WGPUVertexFormat_Uint16x2;
		case DATA_FORMAT_R16G16B16A16_UINT: return WGPUVertexFormat_Uint16x4;
		case DATA_FORMAT_R16G16_SINT: return WGPUVertexFormat_Sint16x2;
		case DATA_FORMAT_R16G16B16A16_SINT: return WGPUVertexFormat_Sint16x4;
		case DATA_FORMAT_R16G16_UNORM: return WGPUVertexFormat_Unorm16x2;
		case DATA_FORMAT_R16G16B16A16_UNORM: return WGPUVertexFormat_Unorm16x4;
		case DATA_FORMAT_R16G16_SNORM: return WGPUVertexFormat_Snorm16x2;
		case DATA_FORMAT_R16G16B16A16_SNORM: return WGPUVertexFormat_Snorm16x4;
		case DATA_FORMAT_R8G8_UNORM: return WGPUVertexFormat_Unorm8x2;
		case DATA_FORMAT_R8G8B8A8_UNORM: return WGPUVertexFormat_Unorm8x4;
		case DATA_FORMAT_R8G8_SNORM: return WGPUVertexFormat_Snorm8x2;
		case DATA_FORMAT_R8G8B8A8_SNORM: return WGPUVertexFormat_Snorm8x4;
		case DATA_FORMAT_R8G8_UINT: return WGPUVertexFormat_Uint8x2;
		case DATA_FORMAT_R8G8B8A8_UINT: return WGPUVertexFormat_Uint8x4;
		case DATA_FORMAT_R8G8_SINT: return WGPUVertexFormat_Sint8x2;
		case DATA_FORMAT_R8G8B8A8_SINT: return WGPUVertexFormat_Sint8x4;
		case DATA_FORMAT_A2B10G10R10_UNORM_PACK32: return WGPUVertexFormat_Unorm10_10_10_2;
		default:
			WARN_PRINT(vformat("WebGPU: Unsupported vertex DataFormat %d", (int)p_format));
			return (WGPUVertexFormat)0;
	}
}

// =============================================================================
// SAMPLERS
// =============================================================================

RDD::SamplerID RenderingDeviceDriverWebGPU::sampler_create(const SamplerState &p_state) {
	WGPUSamplerDescriptor desc = {};

	auto map_filter = [](SamplerFilter f) -> WGPUFilterMode {
		return (f == SAMPLER_FILTER_LINEAR) ? WGPUFilterMode_Linear : WGPUFilterMode_Nearest;
	};
	auto map_address = [](SamplerRepeatMode m) -> WGPUAddressMode {
		switch (m) {
			case SAMPLER_REPEAT_MODE_REPEAT: return WGPUAddressMode_Repeat;
			case SAMPLER_REPEAT_MODE_MIRRORED_REPEAT: return WGPUAddressMode_MirrorRepeat;
			default: return WGPUAddressMode_ClampToEdge;
		}
	};
	auto map_compare = [](CompareOperator op) -> WGPUCompareFunction {
		switch (op) {
			case COMPARE_OP_NEVER: return WGPUCompareFunction_Never;
			case COMPARE_OP_LESS: return WGPUCompareFunction_Less;
			case COMPARE_OP_EQUAL: return WGPUCompareFunction_Equal;
			case COMPARE_OP_LESS_OR_EQUAL: return WGPUCompareFunction_LessEqual;
			case COMPARE_OP_GREATER: return WGPUCompareFunction_Greater;
			case COMPARE_OP_NOT_EQUAL: return WGPUCompareFunction_NotEqual;
			case COMPARE_OP_GREATER_OR_EQUAL: return WGPUCompareFunction_GreaterEqual;
			case COMPARE_OP_ALWAYS: return WGPUCompareFunction_Always;
			default: return WGPUCompareFunction_Undefined;
		}
	};

	desc.magFilter = map_filter(p_state.mag_filter);
	desc.minFilter = map_filter(p_state.min_filter);
	desc.mipmapFilter = (p_state.mip_filter == SAMPLER_FILTER_LINEAR) ? WGPUMipmapFilterMode_Linear : WGPUMipmapFilterMode_Nearest;
	desc.addressModeU = map_address(p_state.repeat_u);
	desc.addressModeV = map_address(p_state.repeat_v);
	desc.addressModeW = map_address(p_state.repeat_w);
	// WebGPU rejects a negative clamp. The LOD never goes below 0, so 0 clamps
	// the same (Forward+ samplers use -1000).
	desc.lodMinClamp = MAX(p_state.min_lod, 0.0f);
	desc.lodMaxClamp = MAX(p_state.max_lod, desc.lodMinClamp);

	if (p_state.enable_compare) {
		desc.compare = map_compare(p_state.compare_op);
	}

	if (p_state.use_anisotropy) {
		desc.maxAnisotropy = (uint16_t)p_state.anisotropy_max;
		// WebGPU requires minFilter, magFilter, and mipmapFilter to all be
		// Linear when maxAnisotropy > 1.
		if (desc.maxAnisotropy > 1) {
			desc.minFilter = WGPUFilterMode_Linear;
			desc.magFilter = WGPUFilterMode_Linear;
			desc.mipmapFilter = WGPUMipmapFilterMode_Linear;
		}
	} else {
		desc.maxAnisotropy = 1;
	}

	WGPUSampler sampler = wgpuDeviceCreateSampler(device, &desc);
	ERR_FAIL_COND_V(sampler == nullptr, SamplerID());
	if (p_state.enable_compare) {
		comparison_samplers.insert(sampler);
	}

	// Store the WGPUSampler handle directly as the ID (no wrapper struct needed).
	return SamplerID((uint64_t)sampler);
}

void RenderingDeviceDriverWebGPU::sampler_free(SamplerID p_sampler) {
	WGPUSampler sampler = (WGPUSampler)(p_sampler.id);
	if (sampler) {
		comparison_samplers.erase(sampler);
		wgpuSamplerRelease(sampler);
	}
}

// The sampler type p_shader's layout has at p_binding of p_set. A combined
// sampler+texture is recorded under its texture's binding (p_binding + 1).
WGPUSamplerBindingType RenderingDeviceDriverWebGPU::_layout_sampler_type(const WGShader *p_shader, uint32_t p_set, uint32_t p_binding) {
	if (p_shader == nullptr || p_set >= (uint32_t)p_shader->bind_group_infos.size()) {
		return WGPUSamplerBindingType_BindingNotUsed;
	}
	for (const auto &bge : p_shader->bind_group_infos[p_set].entries) {
		if (bge.layout_entry.binding == p_binding && bge.layout_entry.sampler.type != WGPUSamplerBindingType_BindingNotUsed) {
			return bge.layout_entry.sampler.type;
		}
	}
	for (const auto &bge : p_shader->bind_group_infos[p_set].entries) {
		if (bge.layout_entry.binding == p_binding + 1 && bge.godot_type == RDD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE) {
			return bge.combined_sampler_type;
		}
	}
	return WGPUSamplerBindingType_BindingNotUsed;
}

// The sampler to bind where a layout expects p_type. NonFiltering always gets
// the nearest dummy (Godot has no such concept, see dummy_nonfiltering_sampler);
// a comparison sampler where plain sampling is expected, or the reverse, gets
// the matching dummy.
WGPUSampler RenderingDeviceDriverWebGPU::_sampler_for_binding(WGPUSampler p_sampler, WGPUSamplerBindingType p_type) const {
	if (p_sampler == nullptr) {
		return p_sampler;
	}
	const bool is_comparison = comparison_samplers.has(p_sampler) || p_sampler == dummy_comparison_sampler;
	switch (p_type) {
		case WGPUSamplerBindingType_NonFiltering:
			return dummy_nonfiltering_sampler ? dummy_nonfiltering_sampler : p_sampler;
		case WGPUSamplerBindingType_Filtering:
			return (is_comparison && dummy_filtering_sampler) ? dummy_filtering_sampler : p_sampler;
		case WGPUSamplerBindingType_Comparison:
			return (!is_comparison && dummy_comparison_sampler) ? dummy_comparison_sampler : p_sampler;
		default:
			return p_sampler;
	}
}

bool RenderingDeviceDriverWebGPU::sampler_is_format_supported_for_filter(DataFormat p_format, SamplerFilter p_filter) {
	if (p_filter == SAMPLER_FILTER_NEAREST) {
		return true; // All formats support nearest filtering.
	}
	// Linear filtering rules on WebGPU:
	//   - 32-bit float formats (R32F / RG32F / RGBA32F) require the "float32-filterable"
	//     optional feature. Without it the sampler must use NEAREST.
	//   - Integer formats (UINT / SINT) are never filterable in any API.
	//   - All other formats (8/16-bit normalized, 16F, SRGB, BCn/ETC2/ASTC, depth) are
	//     filterable on any spec-compliant WebGPU implementation.
	switch (p_format) {
		// 32-bit float formats — gated on the float32-filterable optional feature.
		case DATA_FORMAT_R32_SFLOAT:
		case DATA_FORMAT_R32G32_SFLOAT:
		case DATA_FORMAT_R32G32B32_SFLOAT:
		case DATA_FORMAT_R32G32B32A32_SFLOAT:
			return float32_filterable_supported;

		// Integer formats — never filterable.
		case DATA_FORMAT_R8_UINT:
		case DATA_FORMAT_R8_SINT:
		case DATA_FORMAT_R8G8_UINT:
		case DATA_FORMAT_R8G8_SINT:
		case DATA_FORMAT_R8G8B8A8_UINT:
		case DATA_FORMAT_R8G8B8A8_SINT:
		case DATA_FORMAT_R16_UINT:
		case DATA_FORMAT_R16_SINT:
		case DATA_FORMAT_R16G16_UINT:
		case DATA_FORMAT_R16G16_SINT:
		case DATA_FORMAT_R16G16B16A16_UINT:
		case DATA_FORMAT_R16G16B16A16_SINT:
		case DATA_FORMAT_R32_UINT:
		case DATA_FORMAT_R32_SINT:
		case DATA_FORMAT_R32G32_UINT:
		case DATA_FORMAT_R32G32_SINT:
		case DATA_FORMAT_R32G32B32A32_UINT:
		case DATA_FORMAT_R32G32B32A32_SINT:
			return false;

		default:
			return true;
	}
}

// =============================================================================
// VERTEX FORMAT
// =============================================================================

RDD::VertexFormatID RenderingDeviceDriverWebGPU::vertex_format_create(Span<VertexAttribute> p_vertex_attribs, const VertexAttributeBindingsMap &p_vertex_bindings) {
	WGVertexFormat *vf = new WGVertexFormat();

	// Build attribute list.
	for (uint32_t i = 0; i < p_vertex_attribs.size(); i++) {
		const VertexAttribute &va = p_vertex_attribs[i];
		WGVertexFormat::Attribute attr;
		attr.location = va.location;
		attr.format = _data_format_to_wgpu_vertex(va.format);
		attr.offset = va.offset;
		attr.binding = (va.binding == UINT32_MAX) ? i : va.binding;
		vf->attributes.push_back(attr);
	}

	// Build binding list from p_vertex_bindings map.
	if (!p_vertex_bindings.is_empty()) {
		uint32_t max_binding = 0;
		for (const KeyValue<uint32_t, VertexAttributeBinding> &kv : p_vertex_bindings) {
			max_binding = MAX(max_binding, kv.key);
		}
		vf->bindings.resize(max_binding + 1);
		for (const KeyValue<uint32_t, VertexAttributeBinding> &kv : p_vertex_bindings) {
			vf->bindings[kv.key].stride = kv.value.stride;
			vf->bindings[kv.key].step_mode = (kv.value.frequency == VERTEX_FREQUENCY_INSTANCE)
					? WGPUVertexStepMode_Instance
					: WGPUVertexStepMode_Vertex;
		}
	} else {
		// Build bindings from vertex attribute data (stride/frequency stored per-attribute in older API).
		HashMap<uint32_t, bool> seen;
		for (uint32_t i = 0; i < p_vertex_attribs.size(); i++) {
			const VertexAttribute &va = p_vertex_attribs[i];
			uint32_t binding = (va.binding == UINT32_MAX) ? i : va.binding;
			if (!seen.has(binding)) {
				if (vf->bindings.size() <= binding) {
					vf->bindings.resize(binding + 1);
				}
				vf->bindings[binding].stride = va.stride;
				vf->bindings[binding].step_mode = (va.frequency == VERTEX_FREQUENCY_INSTANCE)
						? WGPUVertexStepMode_Instance
						: WGPUVertexStepMode_Vertex;
				seen[binding] = true;
			}
		}
	}

	return VertexFormatID(vf);
}

void RenderingDeviceDriverWebGPU::vertex_format_free(VertexFormatID p_vertex_format) {
	WGVertexFormat *vf = (WGVertexFormat *)(p_vertex_format.id);
	delete vf;
}

// =============================================================================
// BARRIERS (ALL NO-OPS)
// =============================================================================

void RenderingDeviceDriverWebGPU::command_pipeline_barrier(
		CommandBufferID p_cmd_buffer,
		BitField<PipelineStageBits> p_src_stages,
		BitField<PipelineStageBits> p_dst_stages,
		VectorView<MemoryAccessBarrier> p_memory_barriers,
		VectorView<BufferBarrier> p_buffer_barriers,
		VectorView<TextureBarrier> p_texture_barriers,
		VectorView<AccelerationStructureBarrier> p_acceleration_structure_barriers) {
	// No-op: WebGPU handles synchronization automatically. Acceleration structures
	// are not supported by this driver (no ray tracing on WebGPU).
}

// =============================================================================
// RAY TRACING (UNSUPPORTED — WebGPU has no ray tracing API)
// =============================================================================
// RenderingDevice gates all of these behind has_feature(SUPPORTS_RAYTRACING_PIPELINE)
// and has_feature(SUPPORTS_RAY_QUERY), both false for this driver (see has_feature()
// below), so these should never be called in practice.
// =============================================================================

RDD::AccelerationStructureID RenderingDeviceDriverWebGPU::blas_create(VectorView<AccelerationStructureGeometry> p_geometries, BitField<AccelerationStructureFlagBits> p_flags) {
	ERR_FAIL_V_MSG(AccelerationStructureID(), "Ray tracing is not supported by the WebGPU rendering driver.");
}

RDD::AccelerationStructureID RenderingDeviceDriverWebGPU::tlas_create(uint32_t p_max_instance_count, BitField<AccelerationStructureFlagBits> p_flags) {
	ERR_FAIL_V_MSG(AccelerationStructureID(), "Ray tracing is not supported by the WebGPU rendering driver.");
}

void RenderingDeviceDriverWebGPU::acceleration_structure_instance_write(uint8_t *r_driver_instance, const AccelerationStructureInstance &p_instance) {
	ERR_FAIL_MSG("Ray tracing is not supported by the WebGPU rendering driver.");
}

void RenderingDeviceDriverWebGPU::acceleration_structure_free(AccelerationStructureID p_acceleration_structure) {
	// No-op: nothing was ever created.
}

uint32_t RenderingDeviceDriverWebGPU::acceleration_structure_get_scratch_size_bytes(AccelerationStructureID p_acceleration_structure) {
	return 0;
}

RDD::RaytracingPipelineID RenderingDeviceDriverWebGPU::raytracing_pipeline_create(VectorView<PipelineShader> p_shaders, VectorView<uint32_t> p_raygen_shader_indices, VectorView<uint32_t> p_miss_shader_indices, VectorView<HitGroup> p_hit_groups, uint32_t p_max_trace_recursion_depth, ShaderID p_layout_defining_shader) {
	ERR_FAIL_V_MSG(RaytracingPipelineID(), "Ray tracing is not supported by the WebGPU rendering driver.");
}

void RenderingDeviceDriverWebGPU::raytracing_pipeline_free(RaytracingPipelineID p_pipeline) {
	// No-op: nothing was ever created.
}

bool RenderingDeviceDriverWebGPU::raytracing_pipeline_get_shader_group_handles(RaytracingPipelineID p_pipeline, uint32_t p_group_index_offset, VectorView<uint32_t> p_group_indices, uint8_t *r_data, uint32_t p_data_stride_bytes) {
	ERR_FAIL_V_MSG(false, "Ray tracing is not supported by the WebGPU rendering driver.");
}

void RenderingDeviceDriverWebGPU::command_build_blas(CommandBufferID p_cmd_buffer, AccelerationStructureID p_acceleration_structure, BufferID p_scratch_buffer) {
	ERR_FAIL_MSG("Ray tracing is not supported by the WebGPU rendering driver.");
}

void RenderingDeviceDriverWebGPU::command_build_tlas(CommandBufferID p_cmd_buffer, AccelerationStructureID p_acceleration_structure, BufferID p_scratch_buffer, BufferID p_instance_buffer, uint32_t p_instance_offset, uint32_t p_instance_count) {
	ERR_FAIL_MSG("Ray tracing is not supported by the WebGPU rendering driver.");
}

void RenderingDeviceDriverWebGPU::command_bind_raytracing_pipeline(CommandBufferID p_cmd_buffer, RaytracingPipelineID p_pipeline) {
	ERR_FAIL_MSG("Ray tracing is not supported by the WebGPU rendering driver.");
}

void RenderingDeviceDriverWebGPU::command_bind_raytracing_uniform_set(CommandBufferID p_cmd_buffer, UniformSetID p_uniform_set, ShaderID p_shader, uint32_t p_set_index) {
	ERR_FAIL_MSG("Ray tracing is not supported by the WebGPU rendering driver.");
}

void RenderingDeviceDriverWebGPU::command_trace_rays(CommandBufferID p_cmd_buffer, const ShaderBindingTable &p_raygen_sbt, const ShaderBindingTable &p_miss_sbt, const ShaderBindingTable &p_hit_sbt, uint32_t p_width, uint32_t p_height, uint32_t p_depth) {
	ERR_FAIL_MSG("Ray tracing is not supported by the WebGPU rendering driver.");
}

// =============================================================================
// FENCES
// =============================================================================

RDD::FenceID RenderingDeviceDriverWebGPU::fence_create() {
	WGFence *fence = new WGFence();
	return FenceID(fence);
}

Error RenderingDeviceDriverWebGPU::fence_wait(FenceID p_fence) {
	WGFence *fence = (WGFence *)(p_fence.id);
	ERR_FAIL_NULL_V(fence, ERR_INVALID_PARAMETER);

	// In the browser's single-threaded model, GPU work submitted via
	// wgpuQueueSubmit completes asynchronously.  The emdawnwebgpu
	// implementation resolves AllowSpontaneous callbacks during
	// wgpuInstanceProcessEvents.  Poll the instance to allow the
	// work-done callback (registered in command_queue_execute_and_present)
	// to fire and set fence->signaled = true.
	WGPUInstance inst = context_driver ? context_driver->get_instance() : nullptr;
	if (inst) {
		wgpuInstanceProcessEvents(inst);
	}

	// On single-threaded WASM, the callback may not fire until the next
	// browser event loop tick. Between frames the GPU typically completes
	// the previous frame's work, so the callback fires during processEvents
	// above. If it hasn't fired yet, we force-signal to avoid deadlock —
	// the engine calls fence_wait at frame start for the *previous* frame's
	// fence, so the GPU has had a full frame duration to finish.
	if (!fence->signaled) {
		fence->signaled = true;
	}
	return OK;
}

void RenderingDeviceDriverWebGPU::fence_free(FenceID p_fence) {
	WGFence *fence = (WGFence *)(p_fence.id);
	if (!fence) {
		return;
	}

	// If an async work-done callback is in flight, mark freed and let
	// the callback handle deletion (use-after-free prevention).
	if (fence->work_done_pending) {
		fence->freed = true;
		return;
	}

	delete fence;
}

// =============================================================================
// SEMAPHORES (NO-OPS - single queue)
// =============================================================================

RDD::SemaphoreID RenderingDeviceDriverWebGPU::semaphore_create() {
	WGSemaphore *sem = new WGSemaphore();
	return SemaphoreID(sem);
}

void RenderingDeviceDriverWebGPU::semaphore_free(SemaphoreID p_semaphore) {
	WGSemaphore *sem = (WGSemaphore *)(p_semaphore.id);
	delete sem;
}

// =============================================================================
// COMMAND BUFFERS
// =============================================================================

RDD::CommandQueueFamilyID RenderingDeviceDriverWebGPU::command_queue_family_get(BitField<CommandQueueFamilyBits> p_cmd_queue_family_bits, RenderingContextDriver::SurfaceID p_surface) {
	return CommandQueueFamilyID(1); // Single family that supports everything.
}

RDD::CommandQueueID RenderingDeviceDriverWebGPU::command_queue_create(CommandQueueFamilyID p_cmd_queue_family, bool p_identify_as_main_queue) {
	WGCommandQueue *cq = new WGCommandQueue();
	cq->queue = queue; // Share the single device queue.
	return CommandQueueID(cq);
}

Error RenderingDeviceDriverWebGPU::command_queue_execute_and_present(CommandQueueID p_cmd_queue, VectorView<SemaphoreID> p_wait_semaphores, VectorView<CommandBufferID> p_cmd_buffers, VectorView<SemaphoreID> p_cmd_semaphores, FenceID p_cmd_fence, VectorView<SwapChainID> p_swap_chains) {
	// Submit all command buffers.
	LocalVector<WGPUCommandBuffer> wgpu_cmd_buffers;
	for (uint32_t i = 0; i < p_cmd_buffers.size(); i++) {
		WGCommandBuffer *cmd = (WGCommandBuffer *)(p_cmd_buffers[i].id);
		if (cmd && cmd->finished_buffer) {
			wgpu_cmd_buffers.push_back(cmd->finished_buffer);
		}
	}

	if (wgpu_cmd_buffers.size() > 0) {
		// Flush batched push constant data to GPU before submitting command buffers.
		if (push_constant_shadow_dirty_start < push_constant_shadow_dirty_end) {
			wgpuQueueWriteBuffer(queue, push_constant_ring_buffer, push_constant_shadow_dirty_start,
					push_constant_shadow + push_constant_shadow_dirty_start,
					push_constant_shadow_dirty_end - push_constant_shadow_dirty_start);
			push_constant_shadow_dirty_start = UINT32_MAX;
			push_constant_shadow_dirty_end = 0;
		}

		wgpuQueueSubmit(queue, wgpu_cmd_buffers.size(), wgpu_cmd_buffers.ptr());
		// Diagnostic: log submit count for the first few frames.
#ifdef WEBGPU_VERBOSE
		static int _submit_log = 0;
		if (_submit_log < 10) {
			EM_ASM({ console.log('[DIAG-SUBMIT] frame=' + $0 + ' cmds=' + $1); },
					_submit_log, (int)wgpu_cmd_buffers.size());
			_submit_log++;
		}
#endif // WEBGPU_VERBOSE
	}

	// Signal fence when GPU work completes via async callback.
	if (p_cmd_fence) {
		WGFence *fence = (WGFence *)(p_cmd_fence.id);
		if (fence) {
			fence->signaled = false;
			fence->work_done_pending = true;
			WGPUQueueWorkDoneCallbackInfo cb = {};
			cb.mode = WGPUCallbackMode_AllowSpontaneous;
			cb.callback = _fence_work_done_callback;
			cb.userdata1 = fence;
			cb.userdata2 = nullptr;
			wgpuQueueOnSubmittedWorkDone(queue, cb);
		}
	}

	// Present swap chains.
	for (uint32_t i = 0; i < p_swap_chains.size(); i++) {
		WGSwapChain *sc = (WGSwapChain *)(p_swap_chains[i].id);
		if (sc && sc->surface) {
#ifndef __EMSCRIPTEN__
			wgpuSurfacePresent(sc->surface);
#endif
			// Release the surface texture and view so the browser can composite the
			// frame within this requestAnimationFrame callback. If we hold onto the
			// texture reference until next frame's acquire, the browser won't present
			// the rendered content.
			if (sc->current_view) {
				wgpuTextureViewRelease(sc->current_view);
				sc->current_view = nullptr;
			}
			if (sc->current_texture) {
				wgpuTextureRelease(sc->current_texture);
				sc->current_texture = nullptr;
				_swapchain_unpresented = false; // This frame reaches the canvas.
				web_boot_trace_note(WEB_BOOT_TRACE_PRESENT, 0);
			}
			_swapchain_texture_held = false;
		}
	}

	// Release finished command buffers after submit. Queue submission retains
	// everything needed for execution, but does not transfer ownership of the
	// command buffer handles to the queue.
	for (uint32_t i = 0; i < p_cmd_buffers.size(); i++) {
		WGCommandBuffer *cmd = (WGCommandBuffer *)(p_cmd_buffers[i].id);
		if (cmd) {
			// Trigger async readback for any query pools that had timestamps resolved.
			for (uint32_t j = 0; j < cmd->written_query_pools.size(); j++) {
				WGQueryPool *pool = cmd->written_query_pools[j];
				if (pool->readback_pending && pool->readback_buffer) {
					// Only issue mapAsync if the buffer is actually in Unmapped state.
					// If a previous map is still pending (GPU hasn't completed), skip.
					WGPUBufferMapState state = wgpuBufferGetMapState(pool->readback_buffer);
					if (state != WGPUBufferMapState_Unmapped) {
						continue;
					}
					pool->map_generation++;
					WGPUBufferMapCallbackInfo cb_info = {};
					cb_info.mode = WGPUCallbackMode_AllowSpontaneous;
					cb_info.callback = _timestamp_readback_callback;
					cb_info.userdata1 = pool;
					cb_info.userdata2 = (void *)(uintptr_t)pool->map_generation;
					wgpuBufferMapAsync(pool->readback_buffer, WGPUMapMode_Read, 0, sizeof(uint64_t) * pool->count, cb_info);
				}
			}
			cmd->written_query_pools.clear();
			if (cmd->finished_buffer) {
				wgpuCommandBufferRelease(cmd->finished_buffer);
			}
			cmd->finished_buffer = nullptr;
		}
	}

	return OK;
}

void RenderingDeviceDriverWebGPU::command_queue_free(CommandQueueID p_cmd_queue) {
	WGCommandQueue *cq = (WGCommandQueue *)(p_cmd_queue.id);
	delete cq;
}

RDD::CommandPoolID RenderingDeviceDriverWebGPU::command_pool_create(CommandQueueFamilyID p_cmd_queue_family, CommandBufferType p_cmd_buffer_type) {
	WGCommandPool *pool = new WGCommandPool();
	pool->buffer_type = p_cmd_buffer_type;
	return CommandPoolID(pool);
}

static void _command_buffer_reset(WGCommandBuffer *p_cmd) {
	p_cmd->end_active_encoder();

	if (p_cmd->encoder) {
		wgpuCommandEncoderRelease(p_cmd->encoder);
		p_cmd->encoder = nullptr;
	}
	if (p_cmd->finished_buffer) {
		wgpuCommandBufferRelease(p_cmd->finished_buffer);
		p_cmd->finished_buffer = nullptr;
	}

	p_cmd->written_query_pools.clear();

	p_cmd->push_constants_dirty = false;
	p_cmd->push_constant_data_len = 0;
	p_cmd->invalidate_bind_groups();
}

bool RenderingDeviceDriverWebGPU::command_pool_reset(CommandPoolID p_cmd_pool) {
	WGCommandPool *pool = (WGCommandPool *)(p_cmd_pool.id);
	ERR_FAIL_NULL_V(pool, false);

	for (WGCommandBuffer *cmd : pool->command_buffers) {
		_command_buffer_reset(cmd);
	}
	return true;
}

void RenderingDeviceDriverWebGPU::command_pool_free(CommandPoolID p_cmd_pool) {
	WGCommandPool *pool = (WGCommandPool *)(p_cmd_pool.id);
	ERR_FAIL_NULL(pool);

	for (WGCommandBuffer *cmd : pool->command_buffers) {
		_command_buffer_reset(cmd);
		delete cmd;
	}
	delete pool;
}

RDD::CommandBufferID RenderingDeviceDriverWebGPU::command_buffer_create(CommandPoolID p_cmd_pool) {
	WGCommandPool *pool = (WGCommandPool *)(p_cmd_pool.id);
	ERR_FAIL_NULL_V(pool, CommandBufferID());

	WGCommandBuffer *cmd = new WGCommandBuffer();
	pool->command_buffers.push_back(cmd);
	return CommandBufferID(cmd);
}

bool RenderingDeviceDriverWebGPU::command_buffer_begin(CommandBufferID p_cmd_buffer) {
	WGCommandBuffer *cmd = (WGCommandBuffer *)(p_cmd_buffer.id);
	ERR_FAIL_NULL_V(cmd, false);

	_command_buffer_reset(cmd);

	WGPUCommandEncoderDescriptor desc = {};
	cmd->encoder = wgpuDeviceCreateCommandEncoder(device, &desc);
	ERR_FAIL_COND_V(cmd->encoder == nullptr, false);

	cmd->active_encoder = WGCommandBuffer::NONE;

	return true;
}

bool RenderingDeviceDriverWebGPU::command_buffer_begin_secondary(CommandBufferID p_cmd_buffer, RenderPassID p_render_pass, uint32_t p_subpass, FramebufferID p_framebuffer) {
	// WebGPU has no secondary command buffers. Treat as primary.
	return command_buffer_begin(p_cmd_buffer);
}

void RenderingDeviceDriverWebGPU::command_buffer_end(CommandBufferID p_cmd_buffer) {
	WGCommandBuffer *cmd = (WGCommandBuffer *)(p_cmd_buffer.id);
	ERR_FAIL_NULL(cmd);

	// End any active render/compute pass.
	cmd->end_active_encoder();

	// Resolve any query pools that had timestamps written during this command buffer.
	for (uint32_t i = 0; i < cmd->written_query_pools.size(); i++) {
		WGQueryPool *pool = cmd->written_query_pools[i];
		if (!pool->readback_buffer) {
			continue;
		}

		// Ensure the readback buffer is in Unmapped state before encoding a copy to it.
		// The previous frame's mapAsync may still be pending if the GPU hasn't completed.
		// If it is, skip this frame's resolve+copy; the results stay a frame older.
		WGPUBufferMapState map_state = wgpuBufferGetMapState(pool->readback_buffer);
		if (map_state != WGPUBufferMapState_Unmapped) {
			// Try to drain pending callbacks first.
			WGPUInstance inst = context_driver ? context_driver->get_instance() : nullptr;
			if (inst) {
				wgpuInstanceProcessEvents(inst);
			}
			map_state = wgpuBufferGetMapState(pool->readback_buffer);

			// Do not unmap a pending map: its abort races the next mapAsync in
			// emdawnwebgpu and leaves the buffer mapped for good. Skip this frame.
			if (map_state != WGPUBufferMapState_Unmapped) {
				pool->readback_pending = false;
				continue;
			}
		}
		pool->readback_pending = false;

		wgpuCommandEncoderResolveQuerySet(cmd->encoder, pool->handle, 0, pool->count, pool->resolve_buffer, 0);
		uint64_t byte_size = sizeof(uint64_t) * pool->count;
		wgpuCommandEncoderCopyBufferToBuffer(cmd->encoder, pool->resolve_buffer, 0, pool->readback_buffer, 0, byte_size);
		pool->readback_pending = true;
	}

	// Finish the command encoder.
	if (cmd->encoder) {
		cmd->finished_buffer = wgpuCommandEncoderFinish(cmd->encoder, nullptr);
		wgpuCommandEncoderRelease(cmd->encoder);
		cmd->encoder = nullptr;
	}
}

void RenderingDeviceDriverWebGPU::command_buffer_execute_secondary(CommandBufferID p_cmd_buffer, VectorView<CommandBufferID> p_secondary_cmd_buffers) {
	// No-op: WebGPU has no secondary command buffers.
}

// =============================================================================
// SWAP CHAIN
// =============================================================================

RDD::SwapChainID RenderingDeviceDriverWebGPU::swap_chain_create(RenderingContextDriver::SurfaceID p_surface) {
	WGSwapChain *sc = new WGSwapChain();
	sc->surface = context_driver->surface_get_handle(p_surface);
	sc->surface_id = p_surface;
	sc->format = WGPUTextureFormat_BGRA8Unorm; // Standard format for browser canvas.

	// Create a render pass descriptor for this swap chain.
	// Used by swap_chain_get_render_pass() so the RD layer can create compatible pipelines.
	WGRenderPass *rp = new WGRenderPass();
	RDD::Attachment att;
	att.format = DATA_FORMAT_B8G8R8A8_UNORM;
	att.samples = TEXTURE_SAMPLES_1;
	att.load_op = ATTACHMENT_LOAD_OP_CLEAR;
	att.store_op = ATTACHMENT_STORE_OP_STORE;
	att.stencil_load_op = ATTACHMENT_LOAD_OP_DONT_CARE;
	att.stencil_store_op = ATTACHMENT_STORE_OP_DONT_CARE;
	att.initial_layout = TEXTURE_LAYOUT_UNDEFINED;
	att.final_layout = TEXTURE_LAYOUT_UNDEFINED;
	rp->attachments.push_back(att);

	WGRenderPass::SubpassInfo subpass;
	RDD::AttachmentReference color_ref;
	color_ref.attachment = 0;
	color_ref.layout = TEXTURE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	subpass.color_references.push_back(color_ref);
	rp->subpasses.push_back(subpass);
	rp->is_swap_chain_pass = true;
	sc->render_pass = rp;

	return SwapChainID(sc);
}

Error RenderingDeviceDriverWebGPU::swap_chain_resize(CommandQueueID p_cmd_queue, SwapChainID p_swap_chain, uint32_t p_desired_framebuffer_count) {
	WGSwapChain *sc = (WGSwapChain *)(p_swap_chain.id);
	ERR_FAIL_NULL_V(sc, ERR_INVALID_PARAMETER);
	ERR_FAIL_COND_V(sc->surface == nullptr, ERR_INVALID_PARAMETER);

	uint32_t width = context_driver->surface_get_width(sc->surface_id);
	uint32_t height = context_driver->surface_get_height(sc->surface_id);
	if (width == 0 || height == 0) {
		return ERR_SKIP; // Canvas not yet sized.
	}

	// If previously configured, unconfigure first to reconfigure with new dimensions.
	if (sc->configured) {
		wgpuSurfaceUnconfigure(sc->surface);
		sc->configured = false;
		_swapchain_texture_held = false;
	}

	WGPUSurfaceConfiguration config = {};
	config.device = device;
	config.format = sc->format;
	config.usage = WGPUTextureUsage_RenderAttachment;
	config.alphaMode = WGPUCompositeAlphaMode_Opaque;
	config.presentMode = WGPUPresentMode_Fifo; // Browser always vsyncs via requestAnimationFrame.
	config.width = width;
	config.height = height;
	wgpuSurfaceConfigure(sc->surface, &config);

	// Uncaptured error listener + monkey patches are installed in initialize().

	sc->width = width;
	sc->height = height;
	sc->configured = true;
	_swapchain_unpresented = true;
	// Clear the needs_resize flag so swap_chain_acquire_framebuffer doesn't
	context_driver->surface_set_needs_resize(sc->surface_id, false);
	return OK;
}

RDD::FramebufferID RenderingDeviceDriverWebGPU::swap_chain_acquire_framebuffer(CommandQueueID p_cmd_queue, SwapChainID p_swap_chain, bool &r_resize_required) {
	WGSwapChain *sc = (WGSwapChain *)(p_swap_chain.id);
	ERR_FAIL_NULL_V(sc, FramebufferID());
	if (!sc->configured || context_driver->surface_get_needs_resize(sc->surface_id)) {
		// Not yet sized or surface dimensions changed — request a resize.
		if (!sc->configured) {
			print_verbose("WebGPU: swap_chain_acquire_framebuffer: not configured, requesting resize");
		}
		r_resize_required = true;
		return FramebufferID();
	}

	// Release resources from the previous frame.
	if (sc->current_framebuffer) {
		delete sc->current_framebuffer;
		sc->current_framebuffer = nullptr;
	}
	if (sc->current_view) {
		wgpuTextureViewRelease(sc->current_view);
		sc->current_view = nullptr;
	}
	if (sc->current_texture) {
		wgpuTextureRelease(sc->current_texture);
		sc->current_texture = nullptr;
	}
	_swapchain_texture_held = false;

	// Acquire the next swap chain texture.
	WGPUSurfaceTexture surface_texture = {};
	wgpuSurfaceGetCurrentTexture(sc->surface, &surface_texture);

	// Diagnostic: log surface texture status for the first few frames.
	static int _st_log = 0;
	if (_st_log < 10) {
		WEBGPU_DIAG({ console.log('[SURFACE] status=' + $0 + ' texture=' + ($1 ? 'valid' : 'NULL')); },
				(int)surface_texture.status, (int)(surface_texture.texture != nullptr));
		_st_log++;
	}

	if (surface_texture.status == WGPUSurfaceGetCurrentTextureStatus_Lost) {
		ERR_PRINT_ONCE("WebGPU: surface lost — device or surface is no longer usable.");
		return FramebufferID();
	}

	if (surface_texture.status == WGPUSurfaceGetCurrentTextureStatus_SuccessSuboptimal ||
			surface_texture.status == WGPUSurfaceGetCurrentTextureStatus_Outdated) {
		WARN_PRINT_ONCE(vformat("WebGPU: wgpuSurfaceGetCurrentTexture: resize-needed status=%d", (int)surface_texture.status));
		r_resize_required = true;
		return FramebufferID();
	}
	if (surface_texture.status != WGPUSurfaceGetCurrentTextureStatus_SuccessOptimal) {
		WARN_PRINT_ONCE(vformat("WebGPU: wgpuSurfaceGetCurrentTexture: unexpected status=%d", (int)surface_texture.status));
		return FramebufferID();
	}

	sc->current_texture = surface_texture.texture;
	_swapchain_texture_held = true;

	// Get actual surface texture dimensions. On web, wgpuSurfaceConfigure may be called
	// with OS physical-pixel dimensions (e.g. 1152×648 on HiDPI), but the browser canvas
	// may be CSS-sized (e.g. 756×417). wgpuTextureGetWidth gives the real GPU texture size.
	uint32_t actual_w = wgpuTextureGetWidth(sc->current_texture);
	uint32_t actual_h = wgpuTextureGetHeight(sc->current_texture);
	if (actual_w != sc->width || actual_h != sc->height) {
		WARN_PRINT_ONCE(vformat("WebGPU: surface texture (%d x %d) differs from configured (%d x %d) — using actual size",
				actual_w, actual_h, sc->width, sc->height));
		sc->width = actual_w;
		sc->height = actual_h;
		// Sync the context driver's stored surface dimensions so that screen_get_width/height
		// (used by the blit dst_rect normalization) returns the actual canvas size, not the
		// configured HiDPI physical-pixel size. Without this, the blit only covers a fraction
		// of the swap chain surface.
		context_driver->surface_set_size(sc->surface_id, actual_w, actual_h);
	}

	// Create a view for this frame's swap chain texture.
	WGPUTextureViewDescriptor view_desc = {};
	view_desc.format = sc->format;
	view_desc.dimension = WGPUTextureViewDimension_2D;
	view_desc.baseMipLevel = 0;
	view_desc.mipLevelCount = 1;
	view_desc.baseArrayLayer = 0;
	view_desc.arrayLayerCount = 1;
	view_desc.aspect = WGPUTextureAspect_All;
	sc->current_view = wgpuTextureCreateView(sc->current_texture, &view_desc);
	ERR_FAIL_COND_V(sc->current_view == nullptr, FramebufferID());

	// Wrap in a WGFramebuffer. The WGTexture pointer is null since we manage
	// the texture lifetime through the swap chain, not the framebuffer.
	WGFramebuffer *fb = new WGFramebuffer();
	fb->render_pass = sc->render_pass;
	fb->width = sc->width;
	fb->height = sc->height;
	fb->attachments.push_back(nullptr);
	fb->attachment_views.push_back(sc->current_view);
	sc->current_framebuffer = fb;

	r_resize_required = false;
	return FramebufferID(fb);
}

RDD::RenderPassID RenderingDeviceDriverWebGPU::swap_chain_get_render_pass(SwapChainID p_swap_chain) {
	WGSwapChain *sc = (WGSwapChain *)(p_swap_chain.id);
	ERR_FAIL_NULL_V(sc, RenderPassID());
	return RenderPassID(sc->render_pass);
}

RDD::DataFormat RenderingDeviceDriverWebGPU::swap_chain_get_format(SwapChainID p_swap_chain) {
	WGSwapChain *sc = (WGSwapChain *)(p_swap_chain.id);
	ERR_FAIL_NULL_V(sc, DATA_FORMAT_MAX);
	return _wgpu_to_data_format(sc->format);
}

RDD::ColorSpace RenderingDeviceDriverWebGPU::swap_chain_get_color_space(SwapChainID p_swap_chain) {
	// Browser canvas surfaces are always sRGB.
	return COLOR_SPACE_REC709_NONLINEAR_SRGB;
}

bool RenderingDeviceDriverWebGPU::swap_chain_get_hdr_output_supported(SwapChainID p_swap_chain) {
	return false; // Not supported by this driver.
}

void RenderingDeviceDriverWebGPU::swap_chain_free(SwapChainID p_swap_chain) {
	WGSwapChain *sc = (WGSwapChain *)(p_swap_chain.id);
	ERR_FAIL_NULL(sc);
	if (sc->current_framebuffer) {
		delete sc->current_framebuffer;
	}
	if (sc->current_view) {
		wgpuTextureViewRelease(sc->current_view);
	}
	if (sc->current_texture) {
		wgpuTextureRelease(sc->current_texture);
	}
	_swapchain_texture_held = false;
	if (sc->render_pass) {
		delete sc->render_pass;
	}
	if (sc->surface && sc->configured) {
		wgpuSurfaceUnconfigure(sc->surface);
	}
	delete sc;
}

// =============================================================================
// FRAMEBUFFER
// =============================================================================

void RenderingDeviceDriverWebGPU::_add_empty_pass_target(LocalVector<WGPURenderPassColorAttachment> &r_color_attachments, bool p_has_depth_stencil, const WGFramebuffer *p_fb) {
	if (!r_color_attachments.is_empty() || p_has_depth_stencil || p_fb == nullptr) {
		return;
	}
	const uint32_t w = MAX(p_fb->width, 1u);
	const uint32_t h = MAX(p_fb->height, 1u);
	if (empty_pass_texture == nullptr || empty_pass_width != w || empty_pass_height != h) {
		if (empty_pass_view) {
			wgpuTextureViewRelease(empty_pass_view);
		}
		if (empty_pass_texture) {
			wgpuTextureRelease(empty_pass_texture); // Passes already encoded keep their reference.
		}
		WGPUTextureDescriptor td = {};
		td.label = { "empty pass target", WGPU_STRLEN };
		td.usage = WGPUTextureUsage_RenderAttachment;
		td.dimension = WGPUTextureDimension_2D;
		td.size = { w, h, 1 };
		td.format = WGPUTextureFormat_R8Unorm;
		td.mipLevelCount = 1;
		td.sampleCount = 1;
		empty_pass_texture = wgpuDeviceCreateTexture(device, &td);
		empty_pass_view = wgpuTextureCreateView(empty_pass_texture, nullptr);
		empty_pass_width = w;
		empty_pass_height = h;
	}
	WGPURenderPassColorAttachment att = {};
	att.view = empty_pass_view;
	att.depthSlice = WGPU_DEPTH_SLICE_UNDEFINED;
	att.loadOp = WGPULoadOp_Clear;
	att.storeOp = WGPUStoreOp_Discard;
	r_color_attachments.push_back(att);
}

RDD::FramebufferID RenderingDeviceDriverWebGPU::framebuffer_create(RenderPassID p_render_pass, VectorView<TextureID> p_attachments, uint32_t p_width, uint32_t p_height) {
	WGFramebuffer *fb = new WGFramebuffer();
	fb->render_pass = (WGRenderPass *)(p_render_pass.id);
	fb->width = p_width;
	fb->height = p_height;

	for (uint32_t i = 0; i < p_attachments.size(); i++) {
		WGTexture *tex = (WGTexture *)(p_attachments[i].id);
		fb->attachments.push_back(tex);
		fb->attachment_views.push_back(tex ? tex->default_view : nullptr);
	}

	return FramebufferID(fb);
}

void RenderingDeviceDriverWebGPU::framebuffer_free(FramebufferID p_framebuffer) {
	WGFramebuffer *fb = (WGFramebuffer *)(p_framebuffer.id);
	delete fb;
}

// =============================================================================
// SHADER
// =============================================================================

// Helper: map Godot stage mask bits to WGPUShaderStage visibility flags.
// After Tint processing (comparison splitting, type changes), the WGSL shader
// may reference bindings in stages not predicted by the original SPIR-V reflection.
// To avoid visibility mismatches, OR in both Vertex and Fragment for any render
// shader that uses either stage. Compute stays separate.
static WGPUShaderStage _stages_to_wgpu_visibility(uint32_t p_stage_mask) {
	WGPUShaderStage vis = WGPUShaderStage_None;
	bool has_render = (p_stage_mask & ((1u << RDD::SHADER_STAGE_VERTEX) | (1u << RDD::SHADER_STAGE_FRAGMENT) |
			(1u << RDD::SHADER_STAGE_TESSELATION_CONTROL) | (1u << RDD::SHADER_STAGE_TESSELATION_EVALUATION))) != 0;
	if (has_render) {
		vis = (WGPUShaderStage)(WGPUShaderStage_Vertex | WGPUShaderStage_Fragment);
	}
	if (p_stage_mask & (1u << RDD::SHADER_STAGE_COMPUTE)) {
		vis = (WGPUShaderStage)(vis | WGPUShaderStage_Compute);
	}
	return vis;
}

RDD::ShaderID RenderingDeviceDriverWebGPU::shader_create_from_container(const Ref<RenderingShaderContainer> &p_shader_container, const Vector<ImmutableSampler> &p_immutable_samplers) {
	ERR_FAIL_COND_V(p_shader_container.is_null(), ShaderID());
	const Ref<RenderingShaderContainerWebGPU> container = p_shader_container;
	ERR_FAIL_COND_V(container.is_null(), ShaderID());
	// Return a cache miss while ShaderRD can still recompile the group, not
	// a pending shader that will fail when the first pipeline needs it.
	ERR_FAIL_COND_V_MSG(!container->is_texture_budget_compatible(), ShaderID(),
			vformat("WebGPU: shader '%s' has no usable WGSL or SPIR-V for the device's texture budget (%d). Re-bake with the matching editor and template.", String(container->shader_name.get_data()), spirv_preprocess::get_texture_budget()));
	_creation_stats.shaders_requested++;

	WGShader *shader = new WGShader();
	shader->name = String(p_shader_container->shader_name.ptr());
	shader->pending_container = p_shader_container;
	shader->pending_immutable_samplers = p_immutable_samplers;
	return ShaderID(shader);
}

bool RenderingDeviceDriverWebGPU::_shader_ensure_built(WGShader *p_shader) {
	if (p_shader->pending_container.is_valid()) {
		Ref<RenderingShaderContainer> container = p_shader->pending_container;
		Vector<ImmutableSampler> samplers = p_shader->pending_immutable_samplers;
		p_shader->pending_container.unref();
		p_shader->pending_immutable_samplers.clear();
		p_shader->build_failed = !_shader_build(p_shader, container, samplers);
	}
	return !p_shader->build_failed;
}

// Moves the push constant ring's declaration from group 3 to p_group (one
// digit, see _shader_build) in a WGSL string, in place. Tint writes the
// numbers with a "u" suffix, spirv-cross without; a miss leaves the shader on
// group 3 while the layout has the ring in p_group, which WebKit rejects
// ("Shader is incompatible with layout pipeline").
static void _move_push_constant_group(char *p_wgsl, uint32_t p_group) {
	static const char *const decls[] = { "@group(3u) @binding(120u)", "@group(3) @binding(120)" }; // PUSH_CONSTANT_RING_BINDING
	if (p_wgsl == nullptr || p_group == 3 || p_group > 9) {
		return;
	}
	for (const char *decl : decls) {
		for (char *q = strstr(p_wgsl, decl); q != nullptr; q = strstr(q + 1, decl)) {
			q[7] = char('0' + p_group);
		}
	}
}

bool RenderingDeviceDriverWebGPU::_shader_build(WGShader *shader, const Ref<RenderingShaderContainer> &p_shader_container, const Vector<ImmutableSampler> &p_immutable_samplers) {
	_creation_stats.shaders++;
	WGScopedMs timer(_creation_stats.shader_ms);

	Ref<RenderingShaderContainerWebGPU> wg_container = p_shader_container;
	RenderingDeviceCommons::ShaderReflection shader_refl = p_shader_container->get_shader_reflection();
	shader->fragment_only_storage.clear();
	for (int set = 0; set < shader_refl.uniform_sets.size(); set++) {
		for (const RenderingDeviceCommons::ShaderUniform &u : shader_refl.uniform_sets[set]) {
			if (u.type == RDD::UNIFORM_TYPE_STORAGE_BUFFER && ((uint32_t)u.stages & RDD::SHADER_STAGE_VERTEX_BIT) == 0) {
				shader->fragment_only_storage.push_back(((uint32_t)set << 16) | (u.binding * 2)); // WGSL binding, see the BGL keys.
			}
		}
	}

	shader->push_constant_bind_group = wg_container->get_push_constant_bind_group();
	// The push constant ring shares group 3 with the shader's set 3. Firefox
	// (wgpu on D3D12) fails some of those pipelines ("The parameter is
	// incorrect"), so where the device has a free group, the ring gets its own.
	if (shader->push_constant_bind_group == 3 && shader_refl.uniform_sets.size() > 3 && !shader_refl.uniform_sets[3].is_empty() &&
			(uint32_t)shader_refl.uniform_sets.size() < MIN(device_limits.maxBindGroups, 10u)) {
		shader->push_constant_bind_group = shader_refl.uniform_sets.size();
	}
	shader->push_constant_binding = wg_container->get_push_constant_binding();
	shader->push_constant_size = shader_refl.push_constant_size;

	print_verbose(vformat("WebGPU: shader_create_from_container '%s' (%d stages, push_const_size=%d)", shader->name, (int)p_shader_container->shaders.size(), (int)shader_refl.push_constant_size));

	String error_text;

	// Maps (set_index << 16 | binding) to the WGSL texture view dimension detected from Tint output.
	// Used so SAMPLER_WITH_TEXTURE and TEXTURE BGL entries get the correct viewDimension.
	HashMap<uint32_t, WGPUTextureViewDimension> wgsl_tex_dims;

	// Maps (set_index << 16 | binding) → true if the WGSL storage buffer is read-only (var<storage, read>),
	// false if read-write (var<storage, read_write>). Used to correctly set BGL buffer type for SSBOs.
	HashMap<uint32_t, bool> wgsl_ssbo_readonly;

	// Maps (set_index << 16 | binding) → storage texture access mode detected from Tint WGSL output.
	// Tint emits: texture_storage_2d<format, write/read/read_write>. Used for IMAGE BGL entries.
	HashMap<uint32_t, WGPUStorageTextureAccess> wgsl_storage_tex_access;

	// Maps (set_index << 16 | binding) → storage texture format (from WGSL scan). Used for IMAGE BGL entries.
	HashMap<uint32_t, WGPUTextureFormat> wgsl_storage_tex_format;

	// Storage image bindings lowered to storage buffers for 2D r32ui/r32i image atomics.
	HashSet<uint32_t> wgsl_atomic_image_bindings;

	// Maps (set_index << 16 | binding) → true if Tint output has var<uniform> (e.g. for texture buffers).
	HashMap<uint32_t, bool> wgsl_is_uniform;

	// Maps (set_index << 16 | binding) → true if the WGSL has texture_depth_* at this binding.
	HashMap<uint32_t, bool> wgsl_is_depth_texture;

	// Maps (set_index << 16 | binding) → true if the WGSL has sampler_comparison at this binding.
	HashMap<uint32_t, bool> wgsl_is_comparison_sampler;

	// Maps (set_index << 16 | binding) → true if the WGSL has texture_multisampled_*
	// or texture_depth_multisampled_* at this binding. Used so BGL entries set
	// texture.multisampled=true to match sampler2DMS (GLSL) bindings.
	HashMap<uint32_t, bool> wgsl_is_multisampled_texture;
	// Maps (set_index << 16 | binding) → Uint/Sint for texture_*<u32> / <i32> (usampler / isampler).
	HashMap<uint32_t, WGPUTextureSampleType> wgsl_int_sample_type;
	auto sampled_type = [&](uint32_t k, bool is_ms, bool is_depth) -> WGPUTextureSampleType {
		if (is_depth) {
			return WGPUTextureSampleType_Depth;
		}
		if (wgsl_int_sample_type.has(k)) {
			return wgsl_int_sample_type[k];
		}
		return is_ms ? WGPUTextureSampleType_UnfilterableFloat : WGPUTextureSampleType_Float;
	};

	// Depth alias bindings: Tint splits mixed-usage depth textures into two globals
	// (one Depth at binding B, one Float alias at binding B+1). Track (set,B+1) pairs
	// so we can add extra BGL and bind group entries.
	// Maps (set_index << 16 | alias_binding) → depth_binding (the adjacent depth texture).
	HashMap<uint32_t, uint32_t> wgsl_depth_alias_bindings;

	// Maps a WGSL variable name (as Tint names it, e.g. "depth_tex" or "v_3") to its
	// (set_index << 16 | binding) key. Tint does NOT always split a depth texture that's
	// sampled both ways (textureSampleCompare *and* plain textureSample) into a separate
	// alias variable the way wgsl_depth_alias_bindings above expects -- it can just as
	// validly keep a single texture_depth_2d variable and call regular textureSample() on
	// it directly with a different, non-comparison sampler variable. This map lets the
	// call-site scan below (populating wgsl_sampler_needs_nonfiltering) resolve a texture
	// or sampler *name* seen in a textureSample(...) call back to the binding key its BGL
	// entry was built from. See webgpu_notes/TASKS.md Task 8.8.
	HashMap<String, uint32_t> wgsl_var_binding_key;

	// Maps (set_index << 16 | binding) → true if this sampler binding is statically passed
	// to a non-comparison sample call (textureSample/textureSampleLevel/textureSampleBias/
	// textureSampleGrad) together with a texture this scan has already marked Depth
	// (wgsl_is_depth_texture). WebGPU requires such a sampler's WGPUSamplerBindingType to be
	// NonFiltering, never Filtering -- GPUs commonly can't linearly filter depth formats, so
	// Dawn rejects "Texture binding ... is TextureSampleType::Depth but used statically with
	// a sampler ... that's SamplerBindingType::Filtering" at CreateRenderPipeline time. WGSL
	// itself permits calling plain textureSample() on a texture_depth_2d (it's a completely
	// valid, separate code path from textureSampleCompare() on the same variable -- e.g. a
	// depth prepass or SSAO effect reading raw depth alongside a shadow comparison
	// elsewhere in the same shader), so this can't be inferred from the texture's or
	// sampler's own declared WGSL type alone; it requires looking at the actual call sites.
	// See webgpu_notes/TASKS.md Task 8.8.
	HashMap<uint32_t, bool> wgsl_sampler_needs_nonfiltering;

	// Maps (set_index << 16 | binding) → WGPUShaderStage bitmask of stages that actually
	// declare this binding in their WGSL. Each SPIR-V stage is translated to WGSL
	// independently, so a @group/@binding only shows up in a given stage's WGSL text if
	// that resource is reachable from that stage's entry point — this gives accurate
	// per-stage BGL visibility for every uniform type (buffers, samplers, textures),
	// instead of the coarse "both Vertex and Fragment" fallback in
	// _stages_to_wgpu_visibility(). That coarse fallback overcounts fragment-only
	// samplers/textures against WebGPU's low per-stage limits (e.g. Metal enforces just
	// 8 storage buffers and 16 samplers per shader stage) and can make an otherwise-valid
	// shader's pipeline layout creation fail outright.
	HashMap<uint32_t, uint32_t> wgsl_binding_stages;

	// Read-write storage texture splits: maps (set << 16 | write_binding) → shadow_read_binding.
	// Populated when readonly-and-readwrite-storage-textures is unavailable.
	HashMap<uint32_t, uint32_t> wgsl_rw_storage_splits;

	// Groups given a nearest sampler for depth textures (see _split_depth_samplers).
	HashSet<uint32_t> depth_nearest_groups;

	// Read-only storage texture → sampled texture conversions.
	// Set of (set << 16 | binding) keys for read-only storage textures converted to texture_2d.
	HashSet<uint32_t> wgsl_read_storage_to_sampled;

	// --- Create one WGPUShaderModule per stage ---
	bool detected_override_declarations = false;
	Vector<RenderingShaderContainer::Shader> &stage_shaders = p_shader_container->shaders;
	for (int i = 0; i < stage_shaders.size(); i++) {
		const RenderingShaderContainer::Shader &s = stage_shaders[i];

		// The code_compressed_bytes holds raw SPIR-V (no compression — code_decompressed_size == 0).
		const PackedByteArray &spv_bytes = s.code_compressed_bytes;
		const CharString container_wgsl = wg_container->get_stage_wgsl(i);
		if (spv_bytes.is_empty() && (container_wgsl.length() == 0 || spirv_preprocess::has_frozen_spec_constants(container_wgsl.get_data()))) {
			error_text = "WebGPU: empty SPIR-V for shader stage.";
			break;
		}
		if (spv_bytes.size() % 4 != 0) {
			error_text = "WebGPU: SPIR-V size must be a multiple of 4.";
			break;
		}

		// emdawnwebgpu does NOT support WGPUShaderSourceSPIRV — it's a thin wrapper
		// around the browser's WebGPU API which only accepts WGSL.
		// We convert SPIR-V → WGSL at runtime using Tint (C++, linked directly).
		// Many shader stages share SPIR-V bytes; _spv_to_wgsl_cached looks up a
		// process-lifetime cache before invoking Tint (see helper definition).
		// Runtime workers can populate exactly the same payload as an export.
		const bool has_wgsl = container_wgsl.length() > 0;
		char *wgsl_str = has_wgsl ? _malloc_wgsl(container_wgsl) : _spv_to_wgsl_cached(spv_bytes.ptr(), (int)spv_bytes.size());
		if (has_wgsl) {
			_wgsl_container_stages.increment();
		}
		if (_wgsl_profile_enabled.is_set() && (!has_wgsl || wgsl_str != nullptr)) {
			MutexLock lock(_spv_to_wgsl_cache_mutex);
			_wgsl_stats.record_stage(p_shader_container->bytecode_source, has_wgsl);
		}

		// Stages translated with frozen specialization constants are translated
		// again for each specialization; the others take them as WGSL overrides.
		if (wgsl_str != nullptr && spirv_preprocess::has_frozen_spec_constants(wgsl_str)) {
			shader->stage_spirv[(int)s.shader_stage] = spv_bytes;
		}

		if (wgsl_str == nullptr) {
			error_text = vformat("WebGPU: SPIR-V→WGSL conversion failed for stage %d.", (int)s.shader_stage);
			break;
		}

		// DEPTH_ALIAS parsing removed — depth=2 images are now depth=1 in SPIR-V,
		// and a single texture_depth_2d variable handles both sampling modes.

		// Remap unsupported tier1 storage texture format names in WGSL.
		// r8*, rg8*, and rg11b10ufloat are not valid base WebGPU storage texel
		// formats — remap to core equivalents. With texture-formats-tier1 these
		// formats are valid natively, so skip the remap.
		if (!has_texture_formats_tier1 &&
				(strstr(wgsl_str, "r8unorm") || strstr(wgsl_str, "r8snorm") ||
				strstr(wgsl_str, "r8uint") || strstr(wgsl_str, "r8sint") ||
				strstr(wgsl_str, "rg8unorm") || strstr(wgsl_str, "rg8snorm") ||
				strstr(wgsl_str, "rg8uint") || strstr(wgsl_str, "rg8sint") ||
				strstr(wgsl_str, "rg11b10ufloat"))) {
			String ws(wgsl_str);
			ws = ws.replace("rg11b10ufloat", "rgba16float");
			ws = ws.replace("rg8unorm", "rg32float");
			ws = ws.replace("rg8snorm", "rg32float");
			ws = ws.replace("rg8uint", "rg32uint");
			ws = ws.replace("rg8sint", "rg32sint");
			ws = ws.replace("r8unorm", "r32float");
			ws = ws.replace("r8snorm", "r32float");
			ws = ws.replace("r8uint", "r32uint");
			ws = ws.replace("r8sint", "r32sint");
			free(wgsl_str);
			CharString cs = ws.utf8();
			wgsl_str = (char *)malloc(cs.length() + 1);
			memcpy(wgsl_str, cs.get_data(), cs.length() + 1);
		}

		// If texture-formats-tier1 is not available, remap 16-bit SNORM/UNORM storage
		// texture format names to their float equivalents in the WGSL text. The format
		// string lengths are preserved (pad with spaces) so scan offsets remain valid.
		// r16snorm  → r16float  (same 8 chars)
		// r16unorm  → r16float  (same 8 chars)
		// rg16snorm → rg16float (same 9 chars — "rg16float" is 9 chars, perfect)
		// rg16unorm → rg16float (same 9 chars)
		// rgba16snorm → rgba16float (11 vs 11 — perfect)
		// rgba16unorm → rgba16float (11 vs 11 — perfect)
		if (!has_texture_formats_tier1) {
			char *q = wgsl_str;
			while (*q) {
				if (strncmp(q, "rgba16snorm", 11) == 0) { memcpy(q, "rgba16float", 11); q += 11; }
				else if (strncmp(q, "rgba16unorm", 11) == 0) { memcpy(q, "rgba16float", 11); q += 11; }
				else if (strncmp(q, "rg16snorm", 9) == 0) { memcpy(q, "rg16float", 9); q += 9; }
				else if (strncmp(q, "rg16unorm", 9) == 0) { memcpy(q, "rg16float", 9); q += 9; }
				else if (strncmp(q, "r16snorm", 8) == 0) { memcpy(q, "r16float", 8); q += 8; }
				else if (strncmp(q, "r16unorm", 8) == 0) { memcpy(q, "r16float", 8); q += 8; }
				else { q++; }
			}
		}

		// WebGPU only supports a limited set of storage texel formats (see spec §26.1.1).
		// 16-bit single/dual-channel formats (r16*, rg16*) are NOT valid for storage.
		// Remap them to 32-bit equivalents. Also handles rgba16snorm/unorm → rgba32float.
		// Format names only appear in texture_storage_*<format, access> declarations in WGSL.
		// All replacements preserve string length (in-place memcpy).
		{
			char *q = wgsl_str;
			while (*q) {
				// RGBA16 snorm/unorm → rgba16float (rgba16float IS a valid storage format)
				if (strncmp(q, "rgba16snorm", 11) == 0) { memcpy(q, "rgba16float", 11); q += 11; }
				else if (strncmp(q, "rgba16unorm", 11) == 0) { memcpy(q, "rgba16float", 11); q += 11; }
				// RG16 all variants → rg32 equivalents
				else if (strncmp(q, "rg16float", 9) == 0) { memcpy(q, "rg32float", 9); q += 9; }
				else if (strncmp(q, "rg16snorm", 9) == 0) { memcpy(q, "rg32float", 9); q += 9; }
				else if (strncmp(q, "rg16unorm", 9) == 0) { memcpy(q, "rg32float", 9); q += 9; }
				else if (strncmp(q, "rg16uint", 8) == 0) { memcpy(q, "rg32uint", 8); q += 8; }
				else if (strncmp(q, "rg16sint", 8) == 0) { memcpy(q, "rg32sint", 8); q += 8; }
				// R16 all variants → r32 equivalents
				else if (strncmp(q, "r16float", 8) == 0) { memcpy(q, "r32float", 8); q += 8; }
				else if (strncmp(q, "r16snorm", 8) == 0) { memcpy(q, "r32float", 8); q += 8; }
				else if (strncmp(q, "r16unorm", 8) == 0) { memcpy(q, "r32float", 8); q += 8; }
				else if (strncmp(q, "r16uint", 7) == 0) { memcpy(q, "r32uint", 7); q += 7; }
				else if (strncmp(q, "r16sint", 7) == 0) { memcpy(q, "r32sint", 7); q += 7; }
				else { q++; }
			}
		}

		_move_push_constant_group(wgsl_str, shader->push_constant_bind_group);
		wgsl_str = _split_depth_samplers(wgsl_str, DEPTH_NEAREST_SAMPLER_BINDING, depth_nearest_groups);
		if (s.shader_stage == RDD::SHADER_STAGE_VERTEX || s.shader_stage == RDD::SHADER_STAGE_FRAGMENT) {
			_demote_render_storage(wgsl_str, s.shader_stage == RDD::SHADER_STAGE_FRAGMENT, shader->fragment_only_storage);
		}

		// Chrome doesn't support the 'sized_binding_array' WGSL language feature.
		// Tint converts GLSL sampler arrays like "sampler2DArray tex[N]" to
		// "binding_array<texture_2d_array<f32>, N>" in WGSL. Fix: replace
		// "binding_array<T, N>" with just "T", and fix "varname[expr]" → "varname".
		// For N>1 (e.g. lightmap_textures[16]), this degrades to single-element
		// access — acceptable on web where multi-lightmap scenes are rare.
		if (strstr(wgsl_str, "binding_array<")) {
			String ws(wgsl_str);
			Vector<String> binding_array_vars;
			int64_t search_from = 0;
			while (true) {
				int64_t ba_pos = ws.find(": binding_array<", search_from);
				if (ba_pos == -1) break;
				int64_t inner_start = ba_pos + (int64_t)strlen(": binding_array<");
				int depth = 1;
				int64_t p = inner_start;
				int64_t ws_len = (int64_t)ws.length();
				while (p < ws_len && depth > 0) {
					char32_t c = ws[p];
					if (c == '<') depth++;
					else if (c == '>') depth--;
					p++;
				}
				// ws[inner_start .. p-2] = "TYPE, COUNT"
				String inner = ws.substr(inner_start, p - 1 - inner_start);
				int64_t last_comma = inner.rfind(",");
				if (last_comma == -1) { search_from = p; continue; }
				String type_part = inner.substr(0, last_comma).strip_edges();
				{
					// Extract variable name (identifier immediately before the ':')
					int64_t name_end = ba_pos;
					while (name_end > 0 && ws[name_end - 1] == ' ') name_end--;
					int64_t name_start = name_end;
					while (name_start > 0) {
						char32_t c = ws[name_start - 1];
						if (c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))
							name_start--;
						else break;
					}
					String var_name = ws.substr(name_start, name_end - name_start);
					if (!var_name.is_empty()) {
						binding_array_vars.push_back(var_name);
					}
					// Replace ": binding_array<TYPE, N>" with ": TYPE"
					String new_type = ": " + type_part;
					ws = ws.substr(0, ba_pos) + new_type + ws.substr(p);
					search_from = ba_pos + (int64_t)new_type.length();
				}
			}
			// Replace VAR_NAME[any_expr] with VAR_NAME for all unwrapped binding arrays.
			// Tint may use a variable index (e.g. varname[_e889]) not just varname[0].
			for (const String &var : binding_array_vars) {
				int64_t vlen = (int64_t)var.length();
				int64_t search_pos = 0;
				while (true) {
					String needle = var + "[";
					int64_t idx_pos = ws.find(needle, search_pos);
					if (idx_pos == -1) break;
					// Ensure 'var' is not a suffix of a longer identifier
					if (idx_pos > 0) {
						char32_t before = ws[idx_pos - 1];
						if (before == '_' || (before >= 'a' && before <= 'z') || (before >= 'A' && before <= 'Z') || (before >= '0' && before <= '9')) {
							search_pos = idx_pos + 1;
							continue;
						}
					}
					// Scan past the matching ']'
					int64_t p = idx_pos + vlen + 1; // skip var + '['
					int depth = 1;
					int64_t ws_len2 = (int64_t)ws.length();
					while (p < ws_len2 && depth > 0) {
						if (ws[p] == '[') depth++;
						else if (ws[p] == ']') depth--;
						p++;
					}
					ws = ws.substr(0, idx_pos) + var + ws.substr(p);
					search_pos = idx_pos + vlen;
				}
			}
			free(wgsl_str);
			CharString cs = ws.utf8();
			wgsl_str = (char *)malloc(cs.length() + 1);
			memcpy(wgsl_str, cs.get_data(), cs.length() + 1);
		}

		// When readonly-and-readwrite-storage-textures is not available, split
		// read_write storage textures into separate write + read (shadow) bindings.
		// Safari rejects read_write storage texture access at BGL validation.
		// The shadow read binding uses the odd slot (B+1) which is free for IMAGE
		// types due to preprocessing's binding doubling (even=resource, odd=sampler for combined).
		if (strstr(wgsl_str, "read_write>") && !_wgsl_read_write_storage_supported(wgsl_str)) {
			struct RWSplitInfo {
				uint32_t grp, bnd;
				String var_name, dim_type, fmt;
			};
			LocalVector<RWSplitInfo> rw_infos;

			// Scan for texture_storage_*<fmt,read_write> declarations.
			{
				const char *p = wgsl_str;
				while ((p = strstr(p, "@group(")) != nullptr) {
					unsigned int grp = 0, bnd = 0;
					if (!parse_group_binding(p, grp, bnd)) { p++; continue; }
					const char *semi = strchr(p, ';');
					if (!semi) { p++; continue; }
					const char *rw = strstr(p, "read_write>");
					if (!rw || rw >= semi) { p = semi; continue; }
					const char *ts = strstr(p, "texture_storage_");
					if (!ts || ts >= semi) { p = semi; continue; }
					// Variable name: "var NAME:"
					const char *vp = strstr(p, "var ");
					if (!vp || vp > ts) { p = semi; continue; }
					vp += 4;
					const char *colon = strchr(vp, ':');
					if (!colon || colon > ts) { p = semi; continue; }
					const char *ne = colon;
					while (ne > vp && (*(ne - 1) == ' ' || *(ne - 1) == '\t')) ne--;
					if (ne <= vp) { p = semi; continue; }
					// Dim type: texture_storage_Xd
					const char *lt = strchr(ts, '<');
					if (!lt || lt > rw) { p = semi; continue; }
					// Format: between < and , before read_write
					const char *comma = strchr(lt + 1, ',');
					if (!comma || comma >= rw) { p = semi; continue; }
					int fmt_len = (int)(comma - lt - 1);
					if (fmt_len <= 0 || fmt_len >= 64) { p = semi; continue; }

					RWSplitInfo info;
					info.grp = grp;
					info.bnd = bnd;
					{ char buf[256]; int len = (int)(ne - vp); if (len > 255) len = 255; memcpy(buf, vp, len); buf[len] = '\0'; info.var_name = buf; }
					{ char buf[256]; int len = (int)(lt - ts); if (len > 255) len = 255; memcpy(buf, ts, len); buf[len] = '\0'; info.dim_type = buf; }
					{ char buf[64]; if (fmt_len > 63) fmt_len = 63; memcpy(buf, lt + 1, fmt_len); buf[fmt_len] = '\0'; info.fmt = String(buf).strip_edges(); }
					CharString fmt_cs = info.fmt.utf8();
					if (_storage_format_supports_read_write(fmt_cs.get_data(), (size_t)fmt_cs.length())) {
						// Keep formats the device supports natively as read_write (needed for
						// intra-dispatch readback such as SPD mip 5).
						p = semi;
						continue;
					}
					rw_infos.push_back(info);
					p = semi;
				}
			}

			if (rw_infos.size() > 0) {
				String ws(wgsl_str);
				for (const RWSplitInfo &info : rw_infos) {
					uint32_t shadow_bnd = info.bnd + 1;
					String shadow_name = info.var_name + "_rw_in";

					// 1. Replace read_write with write in the declaration.
					ws = ws.replace(
							info.dim_type + "<" + info.fmt + ",read_write>",
							info.dim_type + "<" + info.fmt + ",write>");
					ws = ws.replace(
							info.dim_type + "<" + info.fmt + ", read_write>",
							info.dim_type + "<" + info.fmt + ", write>");

					// 2. Insert shadow read binding as a sampled texture (not storage).
					// ReadOnly storage textures require the readonly-and-readwrite-storage-textures
					// feature which Firefox lacks. A regular sampled texture works everywhere.
					String write_pat = info.dim_type + "<" + info.fmt + ",write>;";
					int64_t wt_pos = ws.find(write_pat);
					if (wt_pos == -1) {
						write_pat = info.dim_type + "<" + info.fmt + ", write>;";
						wt_pos = ws.find(write_pat);
					}
					if (wt_pos != -1) {
						int64_t insert_pos = wt_pos + write_pat.length();
						// Map texture_storage_Xd → texture_Xd and determine component type.
						String sampled_dim = info.dim_type.replace("texture_storage_", "texture_");
						String comp_type = "f32";
						if (info.fmt.find("uint") != -1) {
							comp_type = "u32";
						} else if (info.fmt.find("sint") != -1) {
							comp_type = "i32";
						}
						String shadow_decl = "\n@group(" + itos(info.grp) + ") @binding(" + itos(shadow_bnd) + ") \nvar " + shadow_name + ": " + sampled_dim + "<" + comp_type + ">;";
						ws = ws.substr(0, insert_pos) + shadow_decl + ws.substr(insert_pos);
					}

					// 3. Redirect textureLoad to the shadow (not textureStore).
					ws = ws.replace("textureLoad(" + info.var_name + ",", "textureLoad(" + shadow_name + ",");
					ws = ws.replace("textureLoad(" + info.var_name + ")", "textureLoad(" + shadow_name + ")");

					// 4. Sampled textures need a mip level parameter in textureLoad.
					// textureLoad(shadow, coords) → textureLoad(shadow, coords, 0)
					{
						String search = "textureLoad(" + shadow_name;
						int64_t pos = 0;
						while ((pos = ws.find(search, pos)) != -1) {
							int64_t paren_start = pos + String("textureLoad").length();
							int depth = 0;
							int64_t insert_mip = -1;
							for (int64_t k = paren_start; k < ws.length(); k++) {
								if (ws[k] == '(') {
									depth++;
								} else if (ws[k] == ')') {
									depth--;
									if (depth == 0) {
										insert_mip = k;
										break;
									}
								}
							}
							if (insert_mip != -1) {
								ws = ws.substr(0, insert_mip) + ", 0" + ws.substr(insert_mip);
								pos = insert_mip + 3;
							} else {
								pos += search.length();
							}
						}
					}

					// Record the split for BGL/bind-group creation.
					uint32_t key = ((uint32_t)info.grp << 16) | info.bnd;
					wgsl_rw_storage_splits[key] = shadow_bnd;
				}
				// Log the transformed WGSL for debugging.
				WEBGPU_DIAG({ console.log('[RW-SPLIT] Split ' + $0 + ' read_write storage texture(s)'); },
						(int)rw_infos.size());
				print_verbose("WebGPU rw_storage split WGSL:\n" + ws);

				free(wgsl_str);
				CharString cs = ws.utf8();
				wgsl_str = (char *)malloc(cs.length() + 1);
				memcpy(wgsl_str, cs.get_data(), cs.length() + 1);
			}
		}

		// When readonly-and-readwrite-storage-textures is not available, convert
		// read-only storage textures to sampled textures. Firefox/wgpu rejects
		// texture_storage_*<fmt, read> without the feature.
		if (!has_rw_storage_textures && (strstr(wgsl_str, ", read>") || strstr(wgsl_str, ",read>"))) {
			struct ReadOnlyInfo {
				uint32_t grp, bnd;
				String var_name, dim_type, fmt;
			};
			LocalVector<ReadOnlyInfo> ro_infos;

			// Scan for texture_storage_*<fmt, read> declarations.
			{
				const char *p = wgsl_str;
				while ((p = strstr(p, "@group(")) != nullptr) {
					unsigned int grp = 0, bnd = 0;
					if (!parse_group_binding(p, grp, bnd)) { p++; continue; }
					const char *semi = strchr(p, ';');
					if (!semi) { p++; continue; }
					// Look for ", read>" or ",read>" but NOT "read_write>"
					const char *rd = strstr(p, ",read>");
					if (!rd || rd >= semi) {
						rd = strstr(p, ", read>");
					}
					if (!rd || rd >= semi) { p = semi; continue; }
					// Make sure it's not read_write (already handled above).
					if (rd > wgsl_str && *(rd - 1) == '_') { p = semi; continue; } // part of "read_write"
					// Check for "read_write>" pattern — skip if found.
					const char *rw_check = strstr(p, "read_write>");
					if (rw_check && rw_check < semi && rw_check < rd) { p = semi; continue; }

					const char *ts = strstr(p, "texture_storage_");
					if (!ts || ts >= semi) { p = semi; continue; }
					// Variable name: "var NAME:"
					const char *vp = strstr(p, "var ");
					if (!vp || vp > ts) { p = semi; continue; }
					vp += 4;
					const char *colon = strchr(vp, ':');
					if (!colon || colon > ts) { p = semi; continue; }
					const char *ne = colon;
					while (ne > vp && (*(ne - 1) == ' ' || *(ne - 1) == '\t')) ne--;
					if (ne <= vp) { p = semi; continue; }
					// Dim type: texture_storage_Xd
					const char *lt = strchr(ts, '<');
					if (!lt || lt > rd) { p = semi; continue; }
					// Format: between < and , before read
					// Note: rd points to ",read>" (includes comma) so comma == rd is expected.
					// Use > not >= so the format-access separator comma is correctly accepted.
					const char *comma = strchr(lt + 1, ',');
					if (!comma || comma > rd) { p = semi; continue; }
					int fmt_len = (int)(comma - lt - 1);
					if (fmt_len <= 0 || fmt_len >= 64) { p = semi; continue; }

					ReadOnlyInfo info;
					info.grp = grp;
					info.bnd = bnd;
					{ char buf[256]; int len = (int)(ne - vp); if (len > 255) len = 255; memcpy(buf, vp, len); buf[len] = '\0'; info.var_name = buf; }
					{ char buf[256]; int len = (int)(lt - ts); if (len > 255) len = 255; memcpy(buf, ts, len); buf[len] = '\0'; info.dim_type = buf; }
					{ char buf[64]; if (fmt_len > 63) fmt_len = 63; memcpy(buf, lt + 1, fmt_len); buf[fmt_len] = '\0'; info.fmt = String(buf).strip_edges(); }
					ro_infos.push_back(info);
					p = semi;
				}
			}

			if (ro_infos.size() > 0) {
				String ws(wgsl_str);
				for (const ReadOnlyInfo &info : ro_infos) {
					// Map texture_storage_Xd → texture_Xd and determine component type.
					String sampled_dim = info.dim_type.replace("texture_storage_", "texture_");
					String comp_type = "f32";
					if (info.fmt.find("uint") != -1) {
						comp_type = "u32";
					} else if (info.fmt.find("sint") != -1) {
						comp_type = "i32";
					}

					// Replace the full declaration:
					//   texture_storage_Xd<fmt, read> → texture_Xd<comp_type>
					// Try both spacing variants.
					String old_decl = info.dim_type + "<" + info.fmt + ", read>";
					String new_decl = sampled_dim + "<" + comp_type + ">";
					ws = ws.replace(old_decl, new_decl);
					old_decl = info.dim_type + "<" + info.fmt + ",read>";
					ws = ws.replace(old_decl, new_decl);

					// Add mip level parameter to textureLoad calls for this variable.
					// textureLoad(var, coords) → textureLoad(var, coords, 0)
					{
						String search = "textureLoad(" + info.var_name;
						int64_t pos = 0;
						while ((pos = ws.find(search, pos)) != -1) {
							int64_t paren_start = pos + String("textureLoad").length();
							int depth = 0;
							int64_t insert_mip = -1;
							for (int64_t k = paren_start; k < ws.length(); k++) {
								if (ws[k] == '(') {
									depth++;
								} else if (ws[k] == ')') {
									depth--;
									if (depth == 0) {
										insert_mip = k;
										break;
									}
								}
							}
							if (insert_mip != -1) {
								ws = ws.substr(0, insert_mip) + ", 0" + ws.substr(insert_mip);
								pos = insert_mip + 3;
							} else {
								pos += search.length();
							}
						}
					}

					// Record the conversion for BGL creation and populate the
					// format map so the BGL entry gets the correct sample type.
					// The WGSL declaration is about to be removed, so the later
					// format-scanning pass won't find it — we must record it now.
					uint32_t key = ((uint32_t)info.grp << 16) | info.bnd;
					wgsl_read_storage_to_sampled.insert(key);
					{
						WGPUTextureFormat tf = WGPUTextureFormat_RGBA8Unorm; // fallback
						if (info.fmt == "rgba8unorm") tf = WGPUTextureFormat_RGBA8Unorm;
						else if (info.fmt == "rgba8snorm") tf = WGPUTextureFormat_RGBA8Snorm;
						else if (info.fmt == "rgba8uint") tf = WGPUTextureFormat_RGBA8Uint;
						else if (info.fmt == "rgba8sint") tf = WGPUTextureFormat_RGBA8Sint;
						else if (info.fmt == "rgba16float") tf = WGPUTextureFormat_RGBA16Float;
						else if (info.fmt == "rgba16uint") tf = WGPUTextureFormat_RGBA16Uint;
						else if (info.fmt == "rgba16sint") tf = WGPUTextureFormat_RGBA16Sint;
						else if (info.fmt == "rgba32float") tf = WGPUTextureFormat_RGBA32Float;
						else if (info.fmt == "rgba32uint") tf = WGPUTextureFormat_RGBA32Uint;
						else if (info.fmt == "rgba32sint") tf = WGPUTextureFormat_RGBA32Sint;
						else if (info.fmt == "rg32float") tf = WGPUTextureFormat_RG32Float;
						else if (info.fmt == "rg32uint") tf = WGPUTextureFormat_RG32Uint;
						else if (info.fmt == "rg32sint") tf = WGPUTextureFormat_RG32Sint;
						else if (info.fmt == "r32float") tf = WGPUTextureFormat_R32Float;
						else if (info.fmt == "r32uint") tf = WGPUTextureFormat_R32Uint;
						else if (info.fmt == "r32sint") tf = WGPUTextureFormat_R32Sint;
						else if (info.fmt == "r8unorm") tf = WGPUTextureFormat_R8Unorm;
						else if (info.fmt == "r8snorm") tf = WGPUTextureFormat_R8Snorm;
						else if (info.fmt == "r8uint") tf = WGPUTextureFormat_R8Uint;
						else if (info.fmt == "r8sint") tf = WGPUTextureFormat_R8Sint;
						else if (info.fmt == "rg8unorm") tf = WGPUTextureFormat_RG8Unorm;
						else if (info.fmt == "rg8snorm") tf = WGPUTextureFormat_RG8Snorm;
						else if (info.fmt == "rg8uint") tf = WGPUTextureFormat_RG8Uint;
						else if (info.fmt == "rg8sint") tf = WGPUTextureFormat_RG8Sint;
						else if (info.fmt == "bgra8unorm") tf = WGPUTextureFormat_BGRA8Unorm;
						else if (info.fmt == "rg11b10ufloat") tf = WGPUTextureFormat_RG11B10Ufloat;
						wgsl_storage_tex_format[key] = tf;
					}
				}
				WEBGPU_DIAG({ console.log('[READ-CONVERT] Converted ' + $0 + ' read-only storage texture(s) to sampled'); },
					(int)ro_infos.size());
				print_verbose("WebGPU read_storage→sampled WGSL:\n" + ws);

				free(wgsl_str);
				CharString cs = ws.utf8();
				wgsl_str = (char *)malloc(cs.length() + 1);
				memcpy(wgsl_str, cs.get_data(), cs.length() + 1);
			}
		}

		WGPUShaderSourceWGSL wgsl_source = {};
		wgsl_source.chain.sType = WGPUSType_ShaderSourceWGSL;
		wgsl_source.code = WGPUStringView{ wgsl_str, WGPU_STRLEN };

		WGPUShaderModuleDescriptor mod_desc = {};
		mod_desc.nextInChain = (WGPUChainedStruct *)&wgsl_source;

		// Label the module so Dawn error messages (and JS-side patch logs) identify it.
		String _mod_label = "mod:" + shader->name + ":stg" + itos((int)s.shader_stage);
		CharString _mod_label_cs = _mod_label.utf8();
		mod_desc.label = { _mod_label_cs.get_data(), WGPU_STRLEN };

		WGPUShaderModule mod = wgpuDeviceCreateShaderModule(device, &mod_desc);


		// Scan WGSL for texture dimension declarations so the BGL uses the right viewDimension.
		// Tint format: "@group(G) @binding(B) var NAME: texture_TYPE<...>;"
		// Also detects sampler / sampler_comparison types.
		{
			const char *p = wgsl_str;
			while ((p = strstr(p, "@group(")) != nullptr) {
				unsigned int grp = 0, bnd = 0;
				if (parse_group_binding(p, grp, bnd)) {
					// Find the ':' that separates the variable name from the type.
					// This avoids matching "sampler" in variable names like "shadow_sampler".
					const char *colon = strchr(p, ':');
					const char *semi = strchr(p, ';');
					if (!semi) { p++; continue; }
					const char *type_start = colon && colon < semi ? colon + 1 : p;
					const char *limit = semi; // scan up to the semicolon

					const char *fwd = type_start;
					const char *tp = nullptr;
					const char *sp = nullptr; // sampler type position
					while (fwd < limit && *fwd) {
						if (!tp && strncmp(fwd, "texture_", 8) == 0) { tp = fwd; break; }
						if (!sp && strncmp(fwd, "sampler_comparison", 18) == 0) { sp = fwd; break; }
						if (!sp && strncmp(fwd, "sampler", 7) == 0 && fwd[7] != '_') { sp = fwd; break; }
						fwd++;
					}
					// Check for comparison sampler (sampler_comparison type).
					if (sp && strncmp(sp, "sampler_comparison", 18) == 0) {
						uint32_t key = ((uint32_t)grp << 16) | (uint32_t)bnd;
						wgsl_is_comparison_sampler[key] = true;
					}
					if (tp && strncmp(tp, "texture_storage", 15) != 0) {
						const char *lt = strchr(tp, '<');
						if (lt && lt < limit && (strncmp(lt + 1, "u32", 3) == 0 || strncmp(lt + 1, "i32", 3) == 0)) {
							wgsl_int_sample_type[((uint32_t)grp << 16) | (uint32_t)bnd] = lt[1] == 'u' ? WGPUTextureSampleType_Uint : WGPUTextureSampleType_Sint;
						}
					}
					if (tp) {
						WGPUTextureViewDimension dim = WGPUTextureViewDimension_Undefined;
						// Multisampled variants first (must precede plain texture_2d / texture_depth_2d).
						if (strncmp(tp, "texture_depth_multisampled_2d", 29) == 0) {
							dim = WGPUTextureViewDimension_2D;
							uint32_t key = ((uint32_t)grp << 16) | (uint32_t)bnd;
							wgsl_is_multisampled_texture[key] = true;
						} else if (strncmp(tp, "texture_multisampled_2d", 23) == 0) {
							dim = WGPUTextureViewDimension_2D;
							uint32_t key = ((uint32_t)grp << 16) | (uint32_t)bnd;
							wgsl_is_multisampled_texture[key] = true;
						} else if (strncmp(tp, "texture_depth_2d_array", 22) == 0) {
							dim = WGPUTextureViewDimension_2DArray;
						} else if (strncmp(tp, "texture_depth_cube_array", 24) == 0) {
							dim = WGPUTextureViewDimension_CubeArray;
						} else if (strncmp(tp, "texture_depth_cube", 18) == 0) {
							dim = WGPUTextureViewDimension_Cube;
						} else if (strncmp(tp, "texture_depth_2d", 16) == 0) {
							dim = WGPUTextureViewDimension_2D;
						} else if (strncmp(tp, "texture_2d_array", 16) == 0) {
							dim = WGPUTextureViewDimension_2DArray;
						} else if (strncmp(tp, "texture_cube_array", 18) == 0) {
							dim = WGPUTextureViewDimension_CubeArray;
						} else if (strncmp(tp, "texture_cube", 12) == 0) {
							dim = WGPUTextureViewDimension_Cube;
						} else if (strncmp(tp, "texture_3d", 10) == 0) {
							dim = WGPUTextureViewDimension_3D;
						} else if (strncmp(tp, "texture_2d", 10) == 0) {
							dim = WGPUTextureViewDimension_2D;
						} else if (strncmp(tp, "texture_1d", 10) == 0) {
							dim = WGPUTextureViewDimension_1D;
						} else if (strncmp(tp, "texture_storage_2d_array", 24) == 0) {
							dim = WGPUTextureViewDimension_2DArray;
						} else if (strncmp(tp, "texture_storage_cube_array", 26) == 0) {
							dim = WGPUTextureViewDimension_CubeArray;
						} else if (strncmp(tp, "texture_storage_2d", 18) == 0) {
							dim = WGPUTextureViewDimension_2D;
						} else if (strncmp(tp, "texture_storage_3d", 18) == 0) {
							dim = WGPUTextureViewDimension_3D;
						}
						if (dim != WGPUTextureViewDimension_Undefined) {
							uint32_t key = ((uint32_t)grp << 16) | (uint32_t)bnd;
							if (!wgsl_tex_dims.has(key)) {
								wgsl_tex_dims[key] = dim;
							} else if (wgsl_tex_dims[key] != dim) {
								// Different stages have different types for the same binding — use the later stage value.
								wgsl_tex_dims[key] = dim;
							}
						}
						// Check if this is a depth texture (texture_depth_*).
						if (tp && strncmp(tp, "texture_depth_", 14) == 0) {
							uint32_t key = ((uint32_t)grp << 16) | (uint32_t)bnd;
							wgsl_is_depth_texture[key] = true;
						}
					}
					// Check for depth alias variable: Tint names it "*_depth_alias".
					// The variable name is between "var " and ":".
					{
						const char *var_kw = strstr(p, "var ");
						if (var_kw && var_kw < semi) {
							const char *name_start = var_kw + 4;
							// Skip any <...> (e.g., var<uniform>)
							if (*name_start == '<') {
								const char *gt = strchr(name_start, '>');
								if (gt && gt < semi) {
									name_start = gt + 1;
									while (name_start < semi && *name_start == ' ') { name_start++; }
								}
							}
							int name_len = 0;
							const char *nc = name_start;
							while (nc < semi && *nc != ':' && *nc != ' ') { nc++; name_len++; }
							if (name_len > 0) {
								uint32_t key = ((uint32_t)grp << 16) | (uint32_t)bnd;
								wgsl_var_binding_key[String::utf8(name_start, name_len)] = key;
							}
							if (name_len > 12) { // "_depth_alias" is 12 chars
								const char *suffix = name_start + name_len - 12;
								if (strncmp(suffix, "_depth_alias", 12) == 0) {
									uint32_t alias_key = ((uint32_t)grp << 16) | (uint32_t)bnd;
									uint32_t depth_bnd = bnd > 0 ? bnd - 1 : 0;
									wgsl_depth_alias_bindings[alias_key] = depth_bnd;
								}
							}
						}
					}
				}
				p++;
			}
		}

		// Find samplers statically passed to a non-comparison sample call together
		// with a texture already marked Depth above (wgsl_is_depth_texture) -- these
		// need WGPUSamplerBindingType_NonFiltering, not the default Filtering. See
		// wgsl_sampler_needs_nonfiltering's declaration for why this can't be inferred
		// from either variable's own declared WGSL type. textureSampleCompare /
		// textureSampleCompareLevel are deliberately excluded: those pair a texture
		// with a sampler_comparison, already handled by wgsl_is_comparison_sampler.
		// textureGather( is included -- its texture_depth_2d overload (Task 7.22)
		// is (tex, sampler, coords), same shape as the others, and was missing here
		// entirely: found via a real Chrome run against ss_effects_downsample.glsl,
		// whose source_depth is read via a mix of texelFetch (no sampler reference
		// in WGSL at all, so nothing to detect) and textureGather (which does
		// reference the sampler, but wasn't scanned) -- the paired sampler kept its
		// default Filtering type, which WebGPU rejects for any static use with a
		// Depth-sampleType texture binding. See webgpu_notes/TASKS.md Task 9.5 Round 10.
		{
			static const char *const non_compare_fns[] = {
				"textureSample(", "textureSampleLevel(", "textureSampleBias(", "textureSampleGrad(", "textureGather("
			};
			for (const char *fn : non_compare_fns) {
				const size_t fn_len = strlen(fn);
				const char *p = wgsl_str;
				while ((p = strstr(p, fn)) != nullptr) {
					const char *args = p + fn_len;
					p = args;
					// Handle-typed call arguments in Tint's WGSL output are always plain
					// identifiers (variable/parameter references) -- WGSL doesn't allow
					// computed expressions for texture/sampler handles -- so a simple
					// identifier scan is sufficient here.
					auto read_ident = [&args]() -> String {
						while (*args == ' ' || *args == '\t' || *args == '\n') { args++; }
						const char *start = args;
						while ((*args >= 'a' && *args <= 'z') || (*args >= 'A' && *args <= 'Z') || (*args >= '0' && *args <= '9') || *args == '_') { args++; }
						return String::utf8(start, (int)(args - start));
					};
					String tex_name = read_ident();
					while (*args == ' ') { args++; }
					if (*args != ',' || tex_name.is_empty()) {
						continue;
					}
					args++;
					String samp_name = read_ident();
					if (samp_name.is_empty() || !wgsl_var_binding_key.has(tex_name) || !wgsl_var_binding_key.has(samp_name)) {
						continue;
					}
					uint32_t tex_key = wgsl_var_binding_key[tex_name];
					if (wgsl_is_depth_texture.has(tex_key) && wgsl_is_depth_texture[tex_key]) {
						wgsl_sampler_needs_nonfiltering[wgsl_var_binding_key[samp_name]] = true;
					}
				}
			}
		}

		// Which WGPUShaderStage this stage's separately-translated WGSL module
		// corresponds to. Used below (see wgsl_binding_stages) to record, per binding,
		// which stages actually declare it.
		WGPUShaderStage current_wgpu_stage = WGPUShaderStage_None;
		if (s.shader_stage == RDD::SHADER_STAGE_VERTEX) { current_wgpu_stage = WGPUShaderStage_Vertex; }
		else if (s.shader_stage == RDD::SHADER_STAGE_FRAGMENT) { current_wgpu_stage = WGPUShaderStage_Fragment; }
		else if (s.shader_stage == RDD::SHADER_STAGE_COMPUTE) { current_wgpu_stage = WGPUShaderStage_Compute; }

		// Scan WGSL for storage buffer access modes and uniform bindings.
		// Tint actual output formats:
		//   - Read-write: "var<storage, read_write>"  (space after comma)
		//   - Read-only:  "var<storage>"              (NO access modifier — Tint omits "read" for LOAD-only)
		{
			const char *p = wgsl_str;
			while ((p = strstr(p, "@group(")) != nullptr) {
				unsigned int grp = 0, bnd = 0;
				if (parse_group_binding(p, grp, bnd)) {
					uint32_t stage_key = ((uint32_t)grp << 16) | (uint32_t)bnd;
					if (wgsl_binding_stages.has(stage_key)) {
						wgsl_binding_stages[stage_key] |= (uint32_t)current_wgpu_stage;
					} else {
						wgsl_binding_stages[stage_key] = (uint32_t)current_wgpu_stage;
					}

					const char *fwd = p;
					const char *limit = fwd + 256;
					while (fwd < limit && *fwd && *fwd != ';') {
						if (strncmp(fwd, "var<storage, read_write>", 24) == 0 ||
								strncmp(fwd, "var<storage,read_write>", 23) == 0) {
							uint32_t key = ((uint32_t)grp << 16) | (uint32_t)bnd;
							wgsl_ssbo_readonly[key] = false;
							break;
						} else if (strncmp(fwd, "var<storage, read>", 18) == 0 ||
								strncmp(fwd, "var<storage,read>", 17) == 0) {
							uint32_t key = ((uint32_t)grp << 16) | (uint32_t)bnd;
							wgsl_ssbo_readonly[key] = true;
							break;
						} else if (strncmp(fwd, "var<storage>", 12) == 0) {
							uint32_t key = ((uint32_t)grp << 16) | (uint32_t)bnd;
							wgsl_ssbo_readonly[key] = true;
							break;
						} else if (strncmp(fwd, "var<uniform", 11) == 0) {
							uint32_t key = ((uint32_t)grp << 16) | (uint32_t)bnd;
							wgsl_is_uniform[key] = true;
							break;
						}
						fwd++;
					}
				}
				p++;
			}
		}

		// Scan WGSL for storage texture access mode and format.
		// Tint format: "@group(G) @binding(B) var name: texture_storage_*<format, access>;"
		{
			const char *p = wgsl_str;
			while ((p = strstr(p, "@group(")) != nullptr) {
				unsigned int grp = 0, bnd = 0;
				if (parse_group_binding(p, grp, bnd)) {
					const char *fwd = p;
					const char *limit = fwd + 300;
					while (fwd < limit && *fwd && *fwd != ';') {
						if (strncmp(fwd, "texture_storage_", 16) == 0) {
							const char *lt = strchr(fwd, '<');
							if (lt && lt < limit) {
								// Extract format (between < and ,)
								const char *comma = strchr(lt + 1, ',');
								if (comma && comma < limit) {
									uint32_t key = ((uint32_t)grp << 16) | (uint32_t)bnd;
									// Parse format name
									const char *fmt = lt + 1;
									WGPUTextureFormat tf = WGPUTextureFormat_RGBA8Unorm; // fallback
									if (strncmp(fmt, "rgba8unorm,", 11) == 0) tf = WGPUTextureFormat_RGBA8Unorm;
									else if (strncmp(fmt, "rgba8snorm,", 11) == 0) tf = WGPUTextureFormat_RGBA8Snorm;
									else if (strncmp(fmt, "rgba8uint,", 10) == 0) tf = WGPUTextureFormat_RGBA8Uint;
									else if (strncmp(fmt, "rgba8sint,", 10) == 0) tf = WGPUTextureFormat_RGBA8Sint;
									else if (strncmp(fmt, "rgba16float,", 12) == 0) tf = WGPUTextureFormat_RGBA16Float;
									else if (strncmp(fmt, "rgba16uint,", 11) == 0) tf = WGPUTextureFormat_RGBA16Uint;
									else if (strncmp(fmt, "rgba16sint,", 11) == 0) tf = WGPUTextureFormat_RGBA16Sint;
									else if (strncmp(fmt, "rgba32float,", 12) == 0) tf = WGPUTextureFormat_RGBA32Float;
									else if (strncmp(fmt, "rgba32uint,", 11) == 0) tf = WGPUTextureFormat_RGBA32Uint;
									else if (strncmp(fmt, "rgba32sint,", 11) == 0) tf = WGPUTextureFormat_RGBA32Sint;
									else if (strncmp(fmt, "rg32float,", 10) == 0) tf = WGPUTextureFormat_RG32Float;
									else if (strncmp(fmt, "rg32uint,", 9) == 0) tf = WGPUTextureFormat_RG32Uint;
									else if (strncmp(fmt, "rg32sint,", 9) == 0) tf = WGPUTextureFormat_RG32Sint;
									else if (strncmp(fmt, "r32float,", 9) == 0) tf = WGPUTextureFormat_R32Float;
									else if (strncmp(fmt, "r32uint,", 8) == 0) tf = WGPUTextureFormat_R32Uint;
									else if (strncmp(fmt, "r32sint,", 8) == 0) tf = WGPUTextureFormat_R32Sint;
									else if (strncmp(fmt, "r16float,", 9) == 0) tf = WGPUTextureFormat_R16Float;
									else if (strncmp(fmt, "r16uint,", 8) == 0) tf = WGPUTextureFormat_R16Uint;
									else if (strncmp(fmt, "r16sint,", 8) == 0) tf = WGPUTextureFormat_R16Sint;
									else if (strncmp(fmt, "r16snorm,", 9) == 0) tf = WGPUTextureFormat_R16Float; // Fallback
									else if (strncmp(fmt, "r16unorm,", 9) == 0) tf = WGPUTextureFormat_R16Float; // Fallback
									else if (strncmp(fmt, "r8unorm,", 8) == 0) tf = WGPUTextureFormat_R8Unorm;
									else if (strncmp(fmt, "r8snorm,", 8) == 0) tf = WGPUTextureFormat_R8Snorm;
									else if (strncmp(fmt, "r8uint,", 7) == 0) tf = WGPUTextureFormat_R8Uint;
									else if (strncmp(fmt, "r8sint,", 7) == 0) tf = WGPUTextureFormat_R8Sint;
									else if (strncmp(fmt, "rg8unorm,", 9) == 0) tf = WGPUTextureFormat_RG8Unorm;
									else if (strncmp(fmt, "rg8snorm,", 9) == 0) tf = WGPUTextureFormat_RG8Snorm;
									else if (strncmp(fmt, "rg8uint,", 8) == 0) tf = WGPUTextureFormat_RG8Uint;
									else if (strncmp(fmt, "rg8sint,", 8) == 0) tf = WGPUTextureFormat_RG8Sint;
									else if (strncmp(fmt, "rg16float,", 10) == 0) tf = WGPUTextureFormat_RG16Float;
									else if (strncmp(fmt, "rg16uint,", 9) == 0) tf = WGPUTextureFormat_RG16Uint;
									else if (strncmp(fmt, "rg16sint,", 9) == 0) tf = WGPUTextureFormat_RG16Sint;
									else if (strncmp(fmt, "rg16snorm,", 10) == 0) tf = WGPUTextureFormat_RG16Float; // Fallback
									else if (strncmp(fmt, "rg16unorm,", 10) == 0) tf = WGPUTextureFormat_RG16Float; // Fallback
									else if (strncmp(fmt, "rgba16snorm,", 12) == 0) tf = WGPUTextureFormat_RGBA16Float; // Fallback
									else if (strncmp(fmt, "rgba16unorm,", 12) == 0) tf = WGPUTextureFormat_RGBA16Float; // Fallback
									else if (strncmp(fmt, "bgra8unorm,", 11) == 0) tf = WGPUTextureFormat_BGRA8Unorm;
									else if (strncmp(fmt, "rg11b10ufloat,", 14) == 0) tf = WGPUTextureFormat_RG11B10Ufloat;
									wgsl_storage_tex_format[key] = tf;
									// Parse access mode (after comma, skip space)
									const char *acc = comma + 1;
									while (*acc == ' ') acc++;
									WGPUStorageTextureAccess access = WGPUStorageTextureAccess_Undefined;
									if (strncmp(acc, "read_write>", 11) == 0) access = WGPUStorageTextureAccess_ReadWrite;
									else if (strncmp(acc, "write>", 6) == 0) access = WGPUStorageTextureAccess_WriteOnly;
									else if (strncmp(acc, "read>", 5) == 0) access = WGPUStorageTextureAccess_ReadOnly;
									if (access != WGPUStorageTextureAccess_Undefined) {
										wgsl_storage_tex_access[key] = access;
									}
								}
							}
							break;
						}
						fwd++;
					}
				}
				p++;
			}
		}

		// Extract per-stage override constant IDs from WGSL (@id(N) override ...).
		// These are present when Tint preserved specialization constants as overrides.
		// Only include overrides whose variable is actually referenced in the shader
		// body (beyond the declaration line). Safari's WebGPU WGSL→MSL compiler
		// crashes when pipeline constants are passed for unreferenced overrides.
		{
			const char *scan = wgsl_str;
			while ((scan = strstr(scan, "@id(")) != nullptr) {
				scan += 4; // skip "@id("
				uint32_t oid = 0;
				bool has_digits = false;
				while (*scan >= '0' && *scan <= '9') {
					oid = oid * 10 + (*scan - '0');
					scan++;
					has_digits = true;
				}
				if (has_digits && *scan == ')') {
					detected_override_declarations = true;
					// Extract variable name: skip ") override " then read name up to ":".
					const char *p = scan + 1; // skip ')'
					while (*p == ' ' || *p == '\t' || *p == '\n') p++;
					if (strncmp(p, "override", 8) == 0) {
						p += 8;
						while (*p == ' ' || *p == '\t') p++;
						const char *name_start = p;
						while (*p != ':' && *p != '\0' && *p != ' ' && *p != '\n') p++;
						int name_len = (int)(p - name_start);
						if (name_len > 0 && name_len < 256) {
							// Copy the variable name to a null-terminated buffer for strstr.
							char name_buf[256];
							memcpy(name_buf, name_start, name_len);
							name_buf[name_len] = '\0';
							// Check if this variable name is referenced beyond its declaration.
							// Search from after the declaration line (past the ';').
							const char *decl_end = p;
							while (*decl_end && *decl_end != '\n') decl_end++;
							bool found_usage = false;
							const char *search = decl_end;
							while ((search = strstr(search, name_buf)) != nullptr) {
								// Verify it's a whole-word match (not a substring of another identifier).
								if (search + name_len <= wgsl_str + strlen(wgsl_str)) {
									char before = (search > wgsl_str) ? *(search - 1) : ' ';
									char after = *(search + name_len);
									bool boundary_before = !(before >= 'a' && before <= 'z') && !(before >= 'A' && before <= 'Z') && !(before >= '0' && before <= '9') && before != '_';
									bool boundary_after = !(after >= 'a' && after <= 'z') && !(after >= 'A' && after <= 'Z') && !(after >= '0' && after <= '9') && after != '_';
									if (boundary_before && boundary_after) {
										found_usage = true;
										break;
									}
								}
								search++;
							}
							if (found_usage) {
								shader->stage_override_ids[s.shader_stage].insert(oid);
							}
						} else {
							// Fallback: couldn't parse name, include the override to be safe.
							shader->stage_override_ids[s.shader_stage].insert(oid);
						}
					} else {
						// Not followed by "override" keyword — include to be safe.
						shader->stage_override_ids[s.shader_stage].insert(oid);
					}
				}
			}
		}

		free(wgsl_str); // Free the EM_ASM-allocated string.
		if (mod == nullptr) {
			error_text = vformat("WebGPU: wgpuDeviceCreateShaderModule failed for stage %d.", (int)s.shader_stage);
			break;
		}

		if (s.shader_stage < 6) {
			shader->stage_modules[s.shader_stage] = mod;
		}
		// Set the legacy module alias to the first created module.
		if (!shader->module) {
			shader->module = mod;
		}
	}

	shader->has_override_declarations = detected_override_declarations;
	if (detected_override_declarations) {
		print_verbose(vformat("WebGPU: shader '%s' has override declarations — will use pipeline constants for specialization.", shader->name));
	}

	if (!error_text.is_empty()) {
		goto cleanup;
	}

	{ // Block scope: variables here (LocalVector, String) have non-trivial
	  // destructors and must not be jumped over by goto.

	// --- Build WGPUBindGroupLayout for each descriptor set ---
	const uint32_t set_count = (uint32_t)shader_refl.uniform_sets.size();
	shader->bind_group_infos.resize(set_count);
	shader->bind_group_layouts.resize(set_count);

	// Resolves per-stage BGL visibility for a given (set<<16|binding) key from the
	// actual per-stage WGSL scan (wgsl_binding_stages), falling back to the coarse
	// per-uniform-type visibility (p_fallback, from Godot's SPIR-V reflection) only
	// when no stage's translated WGSL was scanned at all. See wgsl_binding_stages
	// declaration above for why this matters more than it might look.
	// Function-scoped (not loop-local) so the merged push-constant-group rebuild
	// below (the `for (uint32_t i = 0; i < total_groups; i++)` loop) can reuse it too.
	auto resolve_stage_visibility = [&](uint32_t p_key, WGPUShaderStage p_fallback) -> WGPUShaderStage {
		if (wgsl_binding_stages.has(p_key)) {
			return (WGPUShaderStage)wgsl_binding_stages[p_key];
		} else if (!wgsl_binding_stages.is_empty()) {
			// Declared in SPIR-V reflection but not found in any translated stage's
			// WGSL — not actually reachable from any entry point. Visibility None
			// doesn't count against any stage's resource limit.
			return (WGPUShaderStage)0;
		}
		return p_fallback;
	};
	// Resolves a sampler binding's WGPUSamplerBindingType: Comparison if
	// wgsl_is_comparison_sampler detected it, NonFiltering if the call-site scan
	// found it statically paired with a Depth texture (wgsl_sampler_needs_nonfiltering
	// — see that map's declaration for why WebGPU requires this), otherwise the
	// ordinary Filtering default. Function-scoped for the same reason as above.
	auto resolve_sampler_type = [&](uint32_t p_key) -> WGPUSamplerBindingType {
		if (wgsl_is_comparison_sampler.has(p_key) && wgsl_is_comparison_sampler[p_key]) {
			return WGPUSamplerBindingType_Comparison;
		}
		if (wgsl_sampler_needs_nonfiltering.has(p_key) && wgsl_sampler_needs_nonfiltering[p_key]) {
			return WGPUSamplerBindingType_NonFiltering;
		}
		return WGPUSamplerBindingType_Filtering;
	};

	for (uint32_t set = 0; set < set_count; set++) {
		const Vector<RenderingDeviceCommons::ShaderUniform> &set_uniforms = shader_refl.uniform_sets[set];

		// Count entries — combined sampler+texture expands to 2 entries each.
		uint32_t entry_count = 0;
		for (int i = 0; i < set_uniforms.size(); i++) {
			if (set_uniforms[i].type == RDD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE) {
				entry_count += 2; // Sampler + texture.
			} else {
				entry_count += 1;
			}
		}


		LocalVector<WGPUBindGroupLayoutEntry> entries;
		entries.resize(entry_count);

		WGShader::BindGroupInfo &bgi = shader->bind_group_infos[set];
		bgi.entries.resize(set_uniforms.size());

		// Texture array elements past 0, added after the set's own entries.
		LocalVector<WGShader::BindGroupEntry> array_elements;
		uint32_t e_idx = 0;
		for (int u_idx = 0; u_idx < set_uniforms.size(); u_idx++) {
			const RenderingDeviceCommons::ShaderUniform &u = set_uniforms[u_idx];
			WGShader::BindGroupEntry &bge = bgi.entries[u_idx];
			WGPUShaderStage vis = _stages_to_wgpu_visibility((uint32_t)u.stages);

			bge.godot_type = u.type;

			switch (u.type) {
				case RDD::UNIFORM_TYPE_SAMPLER: {
					WGPUBindGroupLayoutEntry &entry = entries[e_idx++];
					entry = {};
					entry.binding = u.binding * 2; // Preprocessing doubles all non-combined bindings.
					uint32_t k = ((uint32_t)set << 16) | (u.binding * 2);
					entry.visibility = resolve_stage_visibility(k, vis);
					// FLATTEN-BA pass removes all binding_array<T,N> from WGSL,
					// so layout entries are always non-array (no bindingArraySize).
					entry.sampler.type = resolve_sampler_type(k);
					bge.layout_entry = entry;
					bge.array_length = 1;
				} break;

				case RDD::UNIFORM_TYPE_TEXTURE:
				case RDD::UNIFORM_TYPE_INPUT_ATTACHMENT: {
					WGPUBindGroupLayoutEntry &entry = entries[e_idx++];
					entry = {};
					entry.binding = u.binding * 2; // Preprocessing doubles all non-combined bindings.
					uint32_t k = ((uint32_t)set << 16) | (u.binding * 2);
					entry.visibility = resolve_stage_visibility(k, vis);
					// FLATTEN-BA pass removes all binding_array<T,N> from WGSL,
					// so layout entries are always non-array (no bindingArraySize).
					bool is_ms = wgsl_is_multisampled_texture.has(k) && wgsl_is_multisampled_texture[k];
					bool is_depth = wgsl_is_depth_texture.has(k) && wgsl_is_depth_texture[k];
					// Multisampled float textures must use UnfilterableFloat, not Float
					// (filtering is illegal for MSAA textures in WebGPU).
					entry.texture.sampleType = sampled_type(k, is_ms, is_depth);
					entry.texture.viewDimension = wgsl_tex_dims.has(k) ? wgsl_tex_dims[k] : WGPUTextureViewDimension_2D;
					entry.texture.multisampled = is_ms;
					bge.layout_entry = entry;
					bge.array_length = 1;
					for (uint32_t elem = 1; elem <= _texture_array_extra_count(u.binding * 2, u.length); elem++) {
						WGShader::BindGroupEntry extra = bge;
						const uint32_t ek = ((uint32_t)set << 16) | spirv_preprocess::array_element_binding(u.binding * 2, elem);
						extra.layout_entry.binding = ek & 0xFFFF;
						extra.layout_entry.visibility = resolve_stage_visibility(ek, WGPUShaderStage_None);
						extra.layout_entry.texture.sampleType = sampled_type(ek, is_ms, is_depth);
						extra.layout_entry.texture.viewDimension = wgsl_tex_dims.has(ek) ? wgsl_tex_dims[ek] : entry.texture.viewDimension;
						array_elements.push_back(extra);
					}
				} break;

				case RDD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE: {
					// Combined sampler+texture split by our SPIR-V preprocessor:
					// Sampler at binding*2+0, texture at binding*2+1 in the modified SPIR-V → matches Tint WGSL output.
					WGPUBindGroupLayoutEntry &samp_entry = entries[e_idx++];
					samp_entry = {};
					samp_entry.binding = u.binding * 2 + 0;
					uint32_t k0 = ((uint32_t)set << 16) | (u.binding * 2 + 0);
					samp_entry.visibility = resolve_stage_visibility(k0, vis);
					samp_entry.sampler.type = resolve_sampler_type(k0);

					WGPUBindGroupLayoutEntry &tex_entry = entries[e_idx++];
					tex_entry = {};
					tex_entry.binding = u.binding * 2 + 1;
					uint32_t k1 = ((uint32_t)set << 16) | (u.binding * 2 + 1);
					tex_entry.visibility = resolve_stage_visibility(k1, vis);
					{ bool is_ms = wgsl_is_multisampled_texture.has(k1) && wgsl_is_multisampled_texture[k1];
					  bool is_depth = wgsl_is_depth_texture.has(k1) && wgsl_is_depth_texture[k1];
					  // Multisampled float textures must use UnfilterableFloat
					  // (filtering is illegal for MSAA textures in WebGPU).
					  tex_entry.texture.sampleType = sampled_type(k1, is_ms, is_depth);
					  tex_entry.texture.viewDimension = wgsl_tex_dims.has(k1) ? wgsl_tex_dims[k1] : WGPUTextureViewDimension_2D;
					  tex_entry.texture.multisampled = is_ms;
					  // MSAA texture bindings with UnfilterableFloat require a NonFiltering sampler —
					  // override the sampler for this combined binding.
					  if (is_ms && !is_depth) {
						  samp_entry.sampler.type = WGPUSamplerBindingType_NonFiltering;
					  }
					}

					bge.layout_entry = tex_entry; // Store texture entry as the primary.
					bge.combined_sampler_type = samp_entry.sampler.type;
				} break;

				case RDD::UNIFORM_TYPE_IMAGE: {
					WGPUBindGroupLayoutEntry &entry = entries[e_idx++];
					entry = {};
					entry.binding = u.binding * 2; // Preprocessing doubles all non-combined bindings.
					uint32_t k = ((uint32_t)set << 16) | (u.binding * 2);
					entry.visibility = resolve_stage_visibility(k, vis);
					if (wgsl_ssbo_readonly.has(k)) {
						// 2D r32ui/r32i storage image using image atomics was lowered to a storage buffer.
						entry.buffer.type = wgsl_ssbo_readonly[k] ? WGPUBufferBindingType_ReadOnlyStorage : WGPUBufferBindingType_Storage;
						entry.buffer.hasDynamicOffset = false;
						entry.buffer.minBindingSize = 0;
						wgsl_atomic_image_bindings.insert(k);
					} else if (wgsl_read_storage_to_sampled.has(k)) {
						// Read-only storage texture was converted to sampled texture_2d.
						// Create a sampled texture BGL entry instead of storage.
						WGPUTextureFormat fmt = wgsl_storage_tex_format.has(k) ? wgsl_storage_tex_format[k] : WGPUTextureFormat_RGBA8Unorm;
						entry.texture.sampleType = _texture_sample_type_for_format(fmt);
						entry.texture.viewDimension = wgsl_tex_dims.has(k) ? wgsl_tex_dims[k] : WGPUTextureViewDimension_2D;
						entry.texture.multisampled = false;
					} else {
						WGPUTextureFormat fmt = wgsl_storage_tex_format.has(k) ? wgsl_storage_tex_format[k] : WGPUTextureFormat_RGBA8Unorm;
						WGPUStorageTextureAccess access = wgsl_storage_tex_access.has(k)
							? wgsl_storage_tex_access[k]
							: (u.writable ? WGPUStorageTextureAccess_WriteOnly : WGPUStorageTextureAccess_ReadOnly);
						entry.storageTexture.access = access;
						entry.storageTexture.format = fmt;
						entry.storageTexture.viewDimension = wgsl_tex_dims.has(k) ? wgsl_tex_dims[k] : WGPUTextureViewDimension_2D;
					}
					bge.layout_entry = entry;
				} break;

				case RDD::UNIFORM_TYPE_UNIFORM_BUFFER: {
					WGPUBindGroupLayoutEntry &entry = entries[e_idx++];
					entry = {};
					entry.binding = u.binding * 2; // Preprocessing doubles all non-combined bindings.
					entry.visibility = resolve_stage_visibility(((uint32_t)set << 16) | (u.binding * 2), vis);
					entry.buffer.type = WGPUBufferBindingType_Uniform;
					entry.buffer.hasDynamicOffset = false;
					entry.buffer.minBindingSize = 0;
					bge.layout_entry = entry;
				} break;

				case RDD::UNIFORM_TYPE_STORAGE_BUFFER: {
					WGPUBindGroupLayoutEntry &entry = entries[e_idx++];
					entry = {};
					entry.binding = u.binding * 2; // Preprocessing doubles all non-combined bindings.
					uint32_t k = ((uint32_t)set << 16) | (u.binding * 2);
					entry.visibility = resolve_stage_visibility(k, vis);
					// Check if WGSL scan shows this is actually a storage texture.
					if (wgsl_storage_tex_format.has(k)) {
						WGPUTextureFormat fmt = wgsl_storage_tex_format[k];
						WGPUStorageTextureAccess access = wgsl_storage_tex_access.has(k)
							? wgsl_storage_tex_access[k]
							: (u.writable ? WGPUStorageTextureAccess_WriteOnly : WGPUStorageTextureAccess_ReadOnly);
						entry.storageTexture.access = access;
						entry.storageTexture.format = fmt;
						entry.storageTexture.viewDimension = wgsl_tex_dims.has(k) ? wgsl_tex_dims[k] : WGPUTextureViewDimension_2D;

					} else if (wgsl_is_uniform.has(k) && wgsl_is_uniform[k]) {
						// Tint emitted var<uniform> for this binding.
						entry.buffer.type = WGPUBufferBindingType_Uniform;
					} else {
						bool is_readonly = wgsl_ssbo_readonly.has(k) ? wgsl_ssbo_readonly[k] : !u.writable;
						entry.buffer.type = is_readonly ? WGPUBufferBindingType_ReadOnlyStorage : WGPUBufferBindingType_Storage;
					}
					bge.layout_entry = entry;
				} break;

				// Task 7.5: Dynamic variants — hasDynamicOffset=true allows the
				// bind group to be set with per-frame offsets via wgpuRenderPassEncoderSetBindGroup.
				case RDD::UNIFORM_TYPE_UNIFORM_BUFFER_DYNAMIC: {
					WGPUBindGroupLayoutEntry &entry = entries[e_idx++];
					entry = {};
					entry.binding = u.binding * 2; // Preprocessing doubles all non-combined bindings.
					entry.visibility = resolve_stage_visibility(((uint32_t)set << 16) | (u.binding * 2), vis);
					entry.buffer.type = WGPUBufferBindingType_Uniform;
					entry.buffer.hasDynamicOffset = true;
					entry.buffer.minBindingSize = 0;
					bge.layout_entry = entry;
				} break;

				case RDD::UNIFORM_TYPE_STORAGE_BUFFER_DYNAMIC: {
					WGPUBindGroupLayoutEntry &entry = entries[e_idx++];
					entry = {};
					entry.binding = u.binding * 2; // Preprocessing doubles all non-combined bindings.
					uint32_t k = ((uint32_t)set << 16) | (u.binding * 2);
					entry.visibility = resolve_stage_visibility(k, vis);
					bool is_storage_tex = false;
					{ if (wgsl_storage_tex_format.has(k)) {
						  is_storage_tex = true;
						  WGPUTextureFormat fmt = wgsl_storage_tex_format[k];
						  WGPUStorageTextureAccess access = wgsl_storage_tex_access.has(k)
							  ? wgsl_storage_tex_access[k]
							  : (u.writable ? WGPUStorageTextureAccess_WriteOnly : WGPUStorageTextureAccess_ReadOnly);
						  entry.storageTexture.access = access;
						  entry.storageTexture.format = fmt;
						  entry.storageTexture.viewDimension = wgsl_tex_dims.has(k) ? wgsl_tex_dims[k] : WGPUTextureViewDimension_2D;
					  } else if (wgsl_is_uniform.has(k) && wgsl_is_uniform[k]) {
						  entry.buffer.type = WGPUBufferBindingType_Uniform;
					  } else {
						  bool is_readonly = wgsl_ssbo_readonly.has(k) ? wgsl_ssbo_readonly[k] : !u.writable;
						  entry.buffer.type = is_readonly ? WGPUBufferBindingType_ReadOnlyStorage : WGPUBufferBindingType_Storage;
					  } }
					// Only buffer bindings support dynamic offsets; storage textures must not set it.
					entry.buffer.hasDynamicOffset = !is_storage_tex;
					entry.buffer.minBindingSize = 0;
					bge.layout_entry = entry;
				} break;

				// WebGPU has no texel buffers (TBOs); emulate as uniform or storage buffers based on WGSL.
				case RDD::UNIFORM_TYPE_TEXTURE_BUFFER:
				case RDD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE_BUFFER: {
					WGPUBindGroupLayoutEntry &entry = entries[e_idx++];
					entry = {};
					entry.binding = u.binding * 2; // Preprocessing doubles all non-combined bindings.
					uint32_t k = ((uint32_t)set << 16) | (u.binding * 2);
					entry.visibility = resolve_stage_visibility(k, vis);
					// Tint may convert TBOs to var<uniform> or var<storage,read> depending on usage.
					{ if (wgsl_is_uniform.has(k) && wgsl_is_uniform[k]) {
						  entry.buffer.type = WGPUBufferBindingType_Uniform;
					  } else if (wgsl_ssbo_readonly.has(k)) {
						  entry.buffer.type = wgsl_ssbo_readonly[k] ? WGPUBufferBindingType_ReadOnlyStorage : WGPUBufferBindingType_Storage;
					  } else {
						  entry.buffer.type = WGPUBufferBindingType_ReadOnlyStorage; // default fallback
					  } }
					entry.buffer.hasDynamicOffset = false;
					entry.buffer.minBindingSize = 0;
					bge.layout_entry = entry;
				} break;

				case RDD::UNIFORM_TYPE_IMAGE_BUFFER: {
					WGPUBindGroupLayoutEntry &entry = entries[e_idx++];
					entry = {};
					entry.binding = u.binding * 2; // Preprocessing doubles all non-combined bindings.
					uint32_t k = ((uint32_t)set << 16) | (u.binding * 2);
					entry.visibility = resolve_stage_visibility(k, vis);
					// Tint may convert image buffers to texture_storage_*.
					if (wgsl_storage_tex_format.has(k)) {
						WGPUTextureFormat fmt = wgsl_storage_tex_format[k];
						WGPUStorageTextureAccess access = wgsl_storage_tex_access.has(k)
							? wgsl_storage_tex_access[k]
							: (u.writable ? WGPUStorageTextureAccess_WriteOnly : WGPUStorageTextureAccess_ReadOnly);
						entry.storageTexture.access = access;
						entry.storageTexture.format = fmt;
						entry.storageTexture.viewDimension = wgsl_tex_dims.has(k) ? wgsl_tex_dims[k] : WGPUTextureViewDimension_2D;
					} else {
						entry.buffer.type = WGPUBufferBindingType_Storage;
						entry.buffer.hasDynamicOffset = false;
						entry.buffer.minBindingSize = 0;
					}
					bge.layout_entry = entry;
				} break;

				default:
					WARN_PRINT_ONCE(vformat("WebGPU: unhandled uniform type %d in bind group layout.", (int)u.type));
					WGPUBindGroupLayoutEntry &entry = entries[e_idx++];
					entry = {};
					entry.binding = u.binding * 2; // Preprocessing doubles all non-combined bindings.
					entry.visibility = vis;
					entry.buffer.type = WGPUBufferBindingType_Uniform;
					bge.layout_entry = entry;
					break;
			}
		}

		// Add BGL entries for depth alias variables.
		// Tint splits mixed-usage depth textures: original→Depth at binding B,
		// clone→Float at binding B+1 (named "*_depth_alias").
		for (const KeyValue<uint32_t, uint32_t> &kv : wgsl_depth_alias_bindings) {
			uint32_t alias_key = kv.key;
			uint32_t alias_grp = alias_key >> 16;
			uint32_t alias_bnd = alias_key & 0xFFFF;
			if (alias_grp != set) {
				continue;
			}
			WGPUBindGroupLayoutEntry alias_entry = {};
			alias_entry.binding = alias_bnd;
			alias_entry.visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
			alias_entry.texture.sampleType = WGPUTextureSampleType_Float;
			alias_entry.texture.viewDimension = wgsl_tex_dims.has(alias_key) ? wgsl_tex_dims[alias_key] : WGPUTextureViewDimension_2D;
			alias_entry.texture.multisampled = false;
			entries.push_back(alias_entry);
		}

		for (const WGShader::BindGroupEntry &extra : array_elements) {
			entries.push_back(extra.layout_entry);
			bgi.entries.push_back(extra);
		}

		// Add BGL entries for read_write storage texture shadow read bindings.
		// Each shadow is a sampled texture at (write_binding + 1), NOT a ReadOnly
		// storage texture, because ReadOnly access requires the
		// readonly-and-readwrite-storage-textures feature which Firefox lacks.
		for (const KeyValue<uint32_t, uint32_t> &kv : wgsl_rw_storage_splits) {
			uint32_t write_key = kv.key;
			uint32_t shadow_bnd = kv.value;
			uint32_t split_grp = write_key >> 16;
			if (split_grp != set) {
				continue;
			}
			uint32_t shadow_key = ((uint32_t)split_grp << 16) | shadow_bnd;
			WGPUTextureFormat shadow_fmt = wgsl_storage_tex_format.has(write_key) ? wgsl_storage_tex_format[write_key] : WGPUTextureFormat_RGBA8Unorm;
			WGPUBindGroupLayoutEntry shadow_entry = {};
			shadow_entry.binding = shadow_bnd;
			shadow_entry.visibility = resolve_stage_visibility(shadow_key, WGPUShaderStage_Compute);
			shadow_entry.texture.sampleType = _texture_sample_type_for_format(shadow_fmt);
			shadow_entry.texture.viewDimension = wgsl_tex_dims.has(shadow_key) ? wgsl_tex_dims[shadow_key] : WGPUTextureViewDimension_2D;
			shadow_entry.texture.multisampled = false;
			entries.push_back(shadow_entry);
		}

		if (depth_nearest_groups.has(set)) {
			entries.push_back(_depth_nearest_sampler_layout_entry(DEPTH_NEAREST_SAMPLER_BINDING, resolve_stage_visibility(((uint32_t)set << 16) | DEPTH_NEAREST_SAMPLER_BINDING, WGPUShaderStage_Fragment)));
		}

		// Log any duplicate binding indices for debugging.
		for (uint32_t a = 0; a < entries.size(); a++) {
			for (uint32_t b = a + 1; b < entries.size(); b++) {
				if (entries[a].binding == entries[b].binding) {
					WEBGPU_DIAG({ console.error('[BGL-DUP] set=' + $0 + ' binding=' + $1 + ' idx_a=' + $2 + ' idx_b=' + $3); },
							(int)set, (int)entries[a].binding, (int)a, (int)b);
				}
			}
		}

		WGPUBindGroupLayoutDescriptor layout_desc = {};
		layout_desc.entryCount = entries.size();
		layout_desc.entries = entries.size() > 0 ? entries.ptr() : nullptr;

		// Label the BGL so JS-side patch logs identify it.
		String _bgl_label = "bgl:" + shader->name + ":set" + itos((int)set);
		CharString _bgl_label_cs = _bgl_label.utf8();
		layout_desc.label = { _bgl_label_cs.get_data(), WGPU_STRLEN };

		shader->bind_group_layouts[set] = wgpuDeviceCreateBindGroupLayout(device, &layout_desc);
		if (shader->bind_group_layouts[set] == nullptr) {
			error_text = "WebGPU: wgpuDeviceCreateBindGroupLayout failed.";
			goto cleanup;
		}
	}

	// Store depth alias bindings on the shader for use during uniform_set_create.
	shader->depth_alias_bindings = wgsl_depth_alias_bindings;

	// Store read_write storage texture splits for bind group creation.
	shader->rw_storage_splits = wgsl_rw_storage_splits;
	shader->depth_nearest_groups = depth_nearest_groups;
	shader->read_storage_to_sampled = wgsl_read_storage_to_sampled;
	shader->atomic_image_bindings = wgsl_atomic_image_bindings;

	// --- Build WGPUPipelineLayout ---
	// The number of bind groups in the pipeline layout must cover:
	//   - All descriptor sets (0 .. set_count - 1)
	//   - The push constant bind group slot (if any)
	const bool has_pc = wg_container->has_push_constants();
	const uint32_t pc_group = has_pc ? shader->push_constant_bind_group : UINT32_MAX;
	const uint32_t total_groups = has_pc ? MAX(set_count, pc_group + 1) : set_count;

	LocalVector<WGPUBindGroupLayout> all_layouts;
	all_layouts.resize(total_groups);

	// Use the persistent empty layout for gap slots between sets and push constant slot.

	for (uint32_t i = 0; i < total_groups; i++) {
		if (has_pc && i == pc_group) {
			// Build a merged layout: the shader's own group entries (material uniforms,
			// textures, etc.) PLUS the PC ring-buffer entry at binding 0 with hasDynamicOffset.
			// This is needed because calling setBindGroup() twice for the same group index
			// overrides the first binding — we must combine both into one layout/bind group.
			bool has_existing = (i < set_count && i < (uint32_t)shader->bind_group_infos.size() &&
					!shader->bind_group_infos[i].entries.is_empty());
			if (has_existing) {
				// Rebuild all layout entries for this group (both sampler AND texture for
				// combined types — bge.layout_entry only stores the texture entry).
				LocalVector<WGPUBindGroupLayoutEntry> merged_entries;
				const Vector<RenderingDeviceCommons::ShaderUniform> &pc_uniforms = shader_refl.uniform_sets[i];
				for (int u_idx2 = 0; u_idx2 < pc_uniforms.size(); u_idx2++) {
					const RenderingDeviceCommons::ShaderUniform &pu = pc_uniforms[u_idx2];
					WGPUShaderStage pvis_fallback = _stages_to_wgpu_visibility((uint32_t)pu.stages);
					if (pu.type == RDD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE) {
						WGPUBindGroupLayoutEntry se = {}, te = {};
						se.binding = pu.binding * 2 + 0;
						se.visibility = resolve_stage_visibility(((uint32_t)i << 16) | (pu.binding * 2 + 0), pvis_fallback);
						{ uint32_t k = ((uint32_t)i << 16) | (pu.binding * 2 + 0);
						  se.sampler.type = resolve_sampler_type(k); }
						te.binding = pu.binding * 2 + 1;
						te.visibility = resolve_stage_visibility(((uint32_t)i << 16) | (pu.binding * 2 + 1), pvis_fallback);
						{ uint32_t k = ((uint32_t)i << 16) | (pu.binding * 2 + 1);
						  bool is_ms = wgsl_is_multisampled_texture.has(k) && wgsl_is_multisampled_texture[k];
						  bool is_depth = wgsl_is_depth_texture.has(k) && wgsl_is_depth_texture[k];
						  te.texture.sampleType = sampled_type(k, is_ms, is_depth);
						  te.texture.viewDimension = wgsl_tex_dims.has(k) ? wgsl_tex_dims[k] : WGPUTextureViewDimension_2D;
						  te.texture.multisampled = is_ms;
						  if (is_ms && !is_depth) {
							  se.sampler.type = WGPUSamplerBindingType_NonFiltering;
						  }
						}
						merged_entries.push_back(se);
						merged_entries.push_back(te);
					} else {
						// For all other types, just copy the existing bge.layout_entry.
						merged_entries.push_back(shader->bind_group_infos[i].entries[u_idx2].layout_entry);
					}
				}
				for (uint32_t e = pc_uniforms.size(); e < shader->bind_group_infos[i].entries.size(); e++) {
					merged_entries.push_back(shader->bind_group_infos[i].entries[e].layout_entry); // Texture array elements.
				}
				// Add the PC ring-buffer entry: PUSH_CONSTANT_RING_BINDING, uniform, hasDynamicOffset=true.
				// Safety: skip if any existing entry is already at PUSH_CONSTANT_RING_BINDING.
				bool has_pc_binding = false;
				for (const auto &me : merged_entries) { if (me.binding == PUSH_CONSTANT_RING_BINDING) { has_pc_binding = true; break; } }
				WGPUBindGroupLayoutEntry pc_entry = {};
				pc_entry.binding = PUSH_CONSTANT_RING_BINDING;
				pc_entry.visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment | WGPUShaderStage_Compute;
				pc_entry.buffer.type = WGPUBufferBindingType_ReadOnlyStorage;
				pc_entry.buffer.hasDynamicOffset = true;
				pc_entry.buffer.minBindingSize = 0;
				if (!has_pc_binding) {
					merged_entries.push_back(pc_entry);
				}

				// Add depth alias entries to the merged layout.
				for (const KeyValue<uint32_t, uint32_t> &kv : wgsl_depth_alias_bindings) {
					uint32_t alias_grp = kv.key >> 16;
					uint32_t alias_bnd = kv.key & 0xFFFF;
					if (alias_grp != i) { continue; }
					WGPUBindGroupLayoutEntry ae = {};
					ae.binding = alias_bnd;
					ae.visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
					ae.texture.sampleType = WGPUTextureSampleType_Float;
					ae.texture.viewDimension = wgsl_tex_dims.has(kv.key) ? wgsl_tex_dims[kv.key] : WGPUTextureViewDimension_2D;
					ae.texture.multisampled = false;
					merged_entries.push_back(ae);
				}
				// Add rw_storage split entries to the merged layout (sampled texture, not ReadOnly storage).
				for (const KeyValue<uint32_t, uint32_t> &kv : wgsl_rw_storage_splits) {
					uint32_t write_key = kv.key;
					uint32_t split_grp = write_key >> 16;
					uint32_t shadow_bnd = kv.value;
					if (split_grp != i) { continue; }
					uint32_t shadow_key = ((uint32_t)split_grp << 16) | shadow_bnd;
					WGPUTextureFormat shadow_fmt = wgsl_storage_tex_format.has(write_key) ? wgsl_storage_tex_format[write_key] : WGPUTextureFormat_RGBA8Unorm;
					WGPUBindGroupLayoutEntry se = {};
					se.binding = shadow_bnd;
					se.visibility = resolve_stage_visibility(shadow_key, WGPUShaderStage_Compute);
					se.texture.sampleType = _texture_sample_type_for_format(shadow_fmt);
					se.texture.viewDimension = wgsl_tex_dims.has(shadow_key) ? wgsl_tex_dims[shadow_key] : WGPUTextureViewDimension_2D;
					se.texture.multisampled = false;
					merged_entries.push_back(se);
				}
				if (depth_nearest_groups.has(i)) {
					merged_entries.push_back(_depth_nearest_sampler_layout_entry(DEPTH_NEAREST_SAMPLER_BINDING, resolve_stage_visibility(((uint32_t)i << 16) | DEPTH_NEAREST_SAMPLER_BINDING, WGPUShaderStage_Fragment)));
				}

				WGPUBindGroupLayoutDescriptor merged_desc = {};
				merged_desc.entryCount = merged_entries.size();
				merged_desc.entries = merged_entries.ptr();
				shader->merged_pc_group_layout = wgpuDeviceCreateBindGroupLayout(device, &merged_desc);
				if (!shader->merged_pc_group_layout) {
					error_text = "WebGPU: failed to create merged PC+material bind group layout.";
					goto cleanup;
				}
				all_layouts[i] = shader->merged_pc_group_layout;
			} else {
				// No material uniforms at this group — use the universal PC-only layout.
				all_layouts[i] = push_constant_bind_group_layout;
			}
		} else if (i < set_count) {
			// Check if this set is empty (no uniforms defined in GLSL).
			// E.g., CanvasShaderRD has sets 0, 2, 3 but no set 1.
			bool is_empty_set = (i >= (uint32_t)shader->bind_group_infos.size() ||
					shader->bind_group_infos[i].entries.is_empty());
			if (is_empty_set) {
				all_layouts[i] = empty_bind_group_layout;
				shader->gap_bind_group_indices.push_back(i);
			} else {
				all_layouts[i] = shader->bind_group_layouts[i];
			}
		} else {
			// Gap slot — use empty layout and record for pre-binding at draw time.
			all_layouts[i] = empty_bind_group_layout;
			shader->gap_bind_group_indices.push_back(i);
		}
	}

	WGPUPipelineLayoutDescriptor pl_desc = {};
	pl_desc.bindGroupLayoutCount = total_groups;
	pl_desc.bindGroupLayouts = all_layouts.size() > 0 ? all_layouts.ptr() : nullptr;

	// Label the pipeline layout for JS-side patch logs.
	String _pl_label = "plyt:" + shader->name;
	CharString _pl_label_cs = _pl_label.utf8();
	pl_desc.label = { _pl_label_cs.get_data(), WGPU_STRLEN };

	shader->pipeline_layout = wgpuDeviceCreatePipelineLayout(device, &pl_desc);
	if (shader->pipeline_layout == nullptr) {
		error_text = "WebGPU: wgpuDeviceCreatePipelineLayout failed.";
		goto cleanup;
	}

	return true;

	} // End block scope.

cleanup:
	// Clean up partially-constructed shader (mirrors shader_free).
	for (int i = 0; i < 6; i++) {
		if (shader->stage_modules[i]) {
			wgpuShaderModuleRelease(shader->stage_modules[i]);
		}
	}
	if (shader->pipeline_layout) {
		wgpuPipelineLayoutRelease(shader->pipeline_layout);
	}
	for (WGPUBindGroupLayout &layout : shader->bind_group_layouts) {
		if (layout) {
			wgpuBindGroupLayoutRelease(layout);
		}
	}
	if (shader->merged_pc_group_layout) {
		wgpuBindGroupLayoutRelease(shader->merged_pc_group_layout);
	}
	for (int i = 0; i < 6; i++) {
		shader->stage_modules[i] = nullptr;
	}
	shader->module = nullptr;
	shader->pipeline_layout = nullptr;
	shader->bind_group_layouts.clear();
	shader->merged_pc_group_layout = nullptr;
	ERR_FAIL_V_MSG(false, vformat("%s (shader '%s')", error_text, shader->name));
}

uint32_t RenderingDeviceDriverWebGPU::shader_get_layout_hash(ShaderID p_shader) {
	WGShader *shader = (WGShader *)(p_shader.id);
	if (!shader) return 0;
	// Every shader has its own pipeline layout, so the shader itself identifies it
	// (its layout may not exist yet, see _shader_ensure_built).
	return (uint32_t)(uint64_t)(void *)shader;
}

void RenderingDeviceDriverWebGPU::shader_free(ShaderID p_shader) {
	WGShader *shader = (WGShader *)(p_shader.id);
	ERR_FAIL_NULL(shader);
	for (int i = 0; i < 6; i++) {
		if (shader->stage_modules[i]) {
			wgpuShaderModuleRelease(shader->stage_modules[i]);
			shader->stage_modules[i] = nullptr;
		}
	}
	if (shader->pipeline_layout) {
		wgpuPipelineLayoutRelease(shader->pipeline_layout);
	}
	for (WGPUBindGroupLayout &layout : shader->bind_group_layouts) {
		if (layout) {
			wgpuBindGroupLayoutRelease(layout);
		}
	}
	if (shader->merged_pc_group_layout) {
		wgpuBindGroupLayoutRelease(shader->merged_pc_group_layout);
	}
	delete shader;
}

void RenderingDeviceDriverWebGPU::shader_destroy_modules(ShaderID p_shader) {
	// Kept until shader_free(): pipelines are created at their first bind
	// (see WGPipelineWrapper::deferred), which may come after this call.
}

// =============================================================================
// UNIFORM SET
// =============================================================================

WGPUTextureView RenderingDeviceDriverWebGPU::_get_fallback_sampled_view(WGPUTextureSampleType p_sample_type, WGPUTextureViewDimension p_dimension) {
	if (p_dimension == WGPUTextureViewDimension_Undefined) {
		p_dimension = WGPUTextureViewDimension_2D;
	}
	if (p_sample_type == WGPUTextureSampleType_Float || p_sample_type == WGPUTextureSampleType_UnfilterableFloat ||
			p_sample_type == WGPUTextureSampleType_BindingNotUsed || p_sample_type == WGPUTextureSampleType_Undefined) {
		if (p_dimension == WGPUTextureViewDimension_2D && fallback_float_texture_view) {
			return fallback_float_texture_view;
		}
		if (p_dimension == WGPUTextureViewDimension_Cube && fallback_cube_texture_view) {
			return fallback_cube_texture_view;
		}
	}
	WGPUTextureFormat fmt = WGPUTextureFormat_RGBA8Unorm;
	if (p_sample_type == WGPUTextureSampleType_Uint) {
		fmt = WGPUTextureFormat_R8Uint;
	} else if (p_sample_type == WGPUTextureSampleType_Sint) {
		fmt = WGPUTextureFormat_R8Sint;
	} else if (p_sample_type == WGPUTextureSampleType_Depth) {
		fmt = WGPUTextureFormat_Depth32Float;
	}
	const uint64_t key = ((uint64_t)fmt << 8) | (uint64_t)p_dimension;
	if (WGPUTextureView *view = fallback_sampled_views.getptr(key)) {
		return *view;
	}
	WGPUTextureDescriptor td = {};
	td.usage = WGPUTextureUsage_TextureBinding;
	td.dimension = (p_dimension == WGPUTextureViewDimension_1D) ? WGPUTextureDimension_1D
			: ((p_dimension == WGPUTextureViewDimension_3D) ? WGPUTextureDimension_3D : WGPUTextureDimension_2D);
	const uint32_t layers = (p_dimension == WGPUTextureViewDimension_Cube || p_dimension == WGPUTextureViewDimension_CubeArray) ? 6u : 1u;
	td.size = { 1, 1, layers };
	td.format = fmt;
	td.mipLevelCount = 1;
	td.sampleCount = 1;
	WGPUTexture texture = wgpuDeviceCreateTexture(device, &td);
	ERR_FAIL_NULL_V(texture, nullptr);
	WGPUTextureViewDescriptor vd = {};
	vd.format = fmt;
	vd.dimension = p_dimension;
	vd.mipLevelCount = 1;
	vd.arrayLayerCount = (p_dimension == WGPUTextureViewDimension_3D) ? 1u : layers;
	vd.aspect = (p_sample_type == WGPUTextureSampleType_Depth) ? WGPUTextureAspect_DepthOnly : WGPUTextureAspect_All;
	WGPUTextureView view = wgpuTextureCreateView(texture, &vd);
	fallback_sampled_textures[key] = texture;
	fallback_sampled_views[key] = view;
	return view;
}

bool RenderingDeviceDriverWebGPU::_is_fallback_sampled_view(WGPUTextureView p_view) const {
	if (!p_view) {
		return false;
	}
	if (p_view == fallback_float_texture_view || p_view == fallback_cube_texture_view || p_view == fallback_ms_texture_view) {
		return true;
	}
	for (const KeyValue<uint64_t, WGPUTextureView> &kv : fallback_sampled_views) {
		if (kv.value == p_view) {
			return true;
		}
	}
	return false;
}

WGPUTextureView RenderingDeviceDriverWebGPU::_get_unused_storage_view(uint32_t p_binding, WGPUTextureFormat p_format, WGPUTextureViewDimension p_dimension) {
	if (p_dimension == WGPUTextureViewDimension_Undefined) {
		p_dimension = WGPUTextureViewDimension_2D;
	}
	const uint64_t key = ((uint64_t)p_binding << 32) | ((uint64_t)p_format << 8) | (uint64_t)p_dimension;
	if (WGPUTextureView *view = unused_storage_views.getptr(key)) {
		return *view;
	}
	WGPUTextureDescriptor td = {};
	td.usage = WGPUTextureUsage_StorageBinding;
	td.dimension = (p_dimension == WGPUTextureViewDimension_1D) ? WGPUTextureDimension_1D
			: ((p_dimension == WGPUTextureViewDimension_3D) ? WGPUTextureDimension_3D : WGPUTextureDimension_2D);
	td.size = { 1, 1, 1 };
	td.format = p_format;
	td.mipLevelCount = 1;
	td.sampleCount = 1;
	WGPUTexture texture = wgpuDeviceCreateTexture(device, &td);
	ERR_FAIL_NULL_V(texture, nullptr);
	WGPUTextureViewDescriptor vd = {};
	vd.format = p_format;
	vd.dimension = p_dimension;
	vd.mipLevelCount = 1;
	vd.arrayLayerCount = 1;
	vd.aspect = WGPUTextureAspect_All;
	WGPUTextureView view = wgpuTextureCreateView(texture, &vd);
	unused_storage_textures[key] = texture;
	unused_storage_views[key] = view;
	return view;
}

WGPUTextureView RenderingDeviceDriverWebGPU::_unused_storage_substitute(const WGShader *p_shader, uint32_t p_set, uint32_t p_binding, const WGTexture *p_texture) {
	if (!p_shader || !p_texture || p_set >= p_shader->bind_group_infos.size()) {
		return nullptr;
	}
	for (const WGShader::BindGroupEntry &bge : p_shader->bind_group_infos[p_set].entries) {
		const WGPUBindGroupLayoutEntry &le = bge.layout_entry;
		if (le.binding != p_binding || le.storageTexture.format == WGPUTextureFormat_Undefined) {
			continue;
		}
		if (le.storageTexture.format == p_texture->format && le.storageTexture.viewDimension == p_texture->view_dimension) {
			continue;
		}
		if (le.visibility == WGPUShaderStage_None) {
			return _get_unused_storage_view(p_binding, le.storageTexture.format, le.storageTexture.viewDimension);
		}
		// A used storage image must match the shader's format qualifier (Vulkan requires it too).
		// WebGPU rejects the bind group, so name the binding instead of failing silently.
		if (le.storageTexture.format != p_texture->format) {
			ERR_PRINT(vformat("WebGPU: storage image at set %d binding %d has format 0x%x, but the shader declares 0x%x.",
					p_set, p_binding / 2, (int)p_texture->format, (int)le.storageTexture.format));
		}
		return nullptr;
	}
	return nullptr;
}

static bool _is_int_sample_mismatch(WGPUTextureFormat p_format, WGPUTextureSampleType p_expected) {
	WGPUTextureSampleType actual = _texture_sample_type_for_format(p_format);
	if (p_expected == WGPUTextureSampleType_Float || p_expected == WGPUTextureSampleType_UnfilterableFloat) {
		return actual == WGPUTextureSampleType_Uint || actual == WGPUTextureSampleType_Sint;
	}
	if (p_expected == WGPUTextureSampleType_Uint || p_expected == WGPUTextureSampleType_Sint) {
		return actual != p_expected;
	}
	return false;
}

RDD::UniformSetID RenderingDeviceDriverWebGPU::uniform_set_create(VectorView<BoundUniform> p_uniforms, ShaderID p_shader, uint32_t p_set_index, int p_linear_pool_index) {
	WGShader *shader = (WGShader *)(p_shader.id);
	ERR_FAIL_NULL_V(shader, UniformSetID());
	ERR_FAIL_COND_V(!_shader_ensure_built(shader), UniformSetID());
	ERR_FAIL_COND_V(p_set_index >= (uint32_t)shader->bind_group_layouts.size(), UniformSetID());

	WGPUBindGroupLayout layout = shader->bind_group_layouts[p_set_index];
	ERR_FAIL_NULL_V(layout, UniformSetID());

	// If this set is also the push constant group AND the shader has a merged layout
	// (PC ring buffer + material uniforms combined), switch to the merged layout.
	// We will also inject a PC ring buffer entry into the entries array below.
	const bool is_pc_group = (shader->push_constant_size > 0 &&
			p_set_index == shader->push_constant_bind_group &&
			shader->merged_pc_group_layout != nullptr);
	if (is_pc_group) {
		layout = shader->merged_pc_group_layout;
	}

	// Each BoundUniform may expand to one or two WGPUBindGroupEntry items.
	LocalVector<WGPUBindGroupEntry> entries;
	entries.reserve(p_uniforms.size() * 2);

	// Allocate the uniform set early so texture handlers can store temp views.
	WGUniformSet *us = new WGUniformSet();
	us->set_index = p_set_index;

	// Track WGPUBuffer handles that have already been bound as STORAGE_BUFFER in this set.
	// WebGPU forbids aliased writable storage buffer bindings in a single dispatch
	// (Vulkan allows this via barriers). When the same buffer appears a second time,
	// redirect it to aliasing_stub_buffer so the bind group passes validation.
	HashMap<WGPUBuffer, uint32_t> dup_storage_seen; // buffer handle → first uniform index

	for (uint32_t i = 0; i < p_uniforms.size(); i++) {
		const BoundUniform &uniform = p_uniforms[i];
		// WebGPU has no immutable sampler concept — always provide the sampler
		// in the bind group (unlike Vulkan where it's baked into the pipeline layout).

		switch (uniform.type) {
			case UNIFORM_TYPE_SAMPLER: {
				// Tint flattens binding arrays to single resources, so only provide
				// the first sampler. Multiple IDs at the same binding means a
				// binding array which is reduced to 1 element.
				if (uniform.ids.size() > 0) {
					WGPUBindGroupEntry entry = {};
					entry.binding = uniform.binding * 2;
					entry.sampler = (WGPUSampler)(uniform.ids[0].id);

					// If this shader's own BGL determined the binding is used statically
					// with a depth texture via non-comparison sampling, it requires
					// WGPUSamplerBindingType_NonFiltering (see Task 8.8/8.9). Godot has no
					// NonFiltering concept at the material level and just passes whatever
					// (usually linear-filtering) sampler RID the uniform set was given for
					// this slot -- substitute the dedicated nearest dummy sampler instead,
					// unconditionally, since any filtering sampler here fails validation.
					entry.sampler = _sampler_for_binding(entry.sampler, _layout_sampler_type(shader, p_set_index, entry.binding));

					entries.push_back(entry);
				}
			} break;

			case UNIFORM_TYPE_TEXTURE:
			case UNIFORM_TYPE_INPUT_ATTACHMENT: {
				// Element 0 of a texture array keeps the binding; the elements
				// expand_texture_arrays gave their own variables follow.
				const uint32_t elem_count = 1 + _texture_array_extra_count(uniform.binding * 2, uniform.ids.size());
				for (uint32_t elem = 0; elem < elem_count; elem++) {
					const uint32_t elem_binding = elem == 0 ? uniform.binding * 2 : spirv_preprocess::array_element_binding(uniform.binding * 2, elem);
					WGPUTextureViewDimension expected_dim = WGPUTextureViewDimension_Undefined;
					WGPUTextureSampleType expected_sample = WGPUTextureSampleType_Undefined;
					bool expected_reads = false;
					if (p_set_index < (uint32_t)shader->bind_group_infos.size()) {
						for (const auto &bge : shader->bind_group_infos[p_set_index].entries) {
							if (bge.layout_entry.binding == elem_binding) {
								expected_dim = bge.layout_entry.texture.viewDimension;
								expected_sample = bge.layout_entry.texture.sampleType;
								expected_reads = bge.layout_entry.visibility != WGPUShaderStage_None;
								break;
							}
						}
					}
					if (elem < uniform.ids.size()) {
						WGTexture *tex = (WGTexture *)(uniform.ids[elem].id);
						if (tex != nullptr) {
							WGPUBindGroupEntry entry = {};
							entry.binding = elem_binding;

							// Fix depth/float mismatch: if layout expects Float but
							// texture has a depth format (common with Godot's depth
							// fallback textures), substitute a float fallback texture.
							WGPUTextureView depth_copy = nullptr;
							if (expected_sample == WGPUTextureSampleType_Float && _is_depth_format(tex->format) &&
									expected_dim == WGPUTextureViewDimension_2D && expected_reads) {
								depth_copy = _depth_float_copy_view(tex);
							}
							if (depth_copy) {
								entry.textureView = depth_copy;
							} else if (expected_sample == WGPUTextureSampleType_Float &&
									_is_depth_format(tex->format)) {
								entry.textureView = _get_fallback_sampled_view(expected_sample, expected_dim);
							} else if (expected_sample == WGPUTextureSampleType_Float &&
									!float32_filterable_supported &&
									_is_float32_format(tex->format)) {
								// R32Float/RG32Float/RGBA32Float textures are unfilterable
								// without the float32-filterable feature (e.g., Android Chrome
								// on Adreno). Substitute a filterable RGBA8 fallback to avoid
								// validation errors. The texture data is lost but rendering
								// continues without GPU errors.
								entry.textureView = _get_fallback_sampled_view(expected_sample, expected_dim);
							} else if (_is_int_sample_mismatch(tex->format, expected_sample)) {
								// Integer/float sample-type mismatch (e.g., an unused utexture
								// whose layout defaulted to Float, or a float fallback bound to
								// a Uint/Sint slot). Substitute a matching fallback view.
								entry.textureView = _get_fallback_sampled_view(expected_sample, expected_dim);
							} else if (expected_dim != WGPUTextureViewDimension_Undefined &&
									expected_dim != tex->view_dimension) {
								// Fix dimension mismatch: if the layout expects a different dimension
								// than the texture's default view (e.g., 2D vs Cube), create a
								// compatible view or use a fallback texture.
								bool dim_class_incompatible =
										(expected_dim == WGPUTextureViewDimension_Cube && tex->layers < 6) ||
										(tex->dimension == WGPUTextureDimension_3D && expected_dim != WGPUTextureViewDimension_3D) ||
										(tex->dimension != WGPUTextureDimension_3D && expected_dim == WGPUTextureViewDimension_3D);
								if (dim_class_incompatible) {
									entry.textureView = _get_fallback_sampled_view(expected_sample, expected_dim);
								} else if (tex->view_source != nullptr) {
									// Use slice base offsets so slice views don't
									// silently remap to mip 0 / layer 0 of the parent.
									WGPUTextureViewDescriptor vd = {};
									vd.format = tex->format;
									vd.dimension = expected_dim;
									vd.baseMipLevel = tex->base_mipmap;
									vd.mipLevelCount = tex->mipmaps;
									vd.baseArrayLayer = tex->base_layer;
									vd.arrayLayerCount = (expected_dim == WGPUTextureViewDimension_2D) ? 1 : tex->layers;
									vd.aspect = WGPUTextureAspect_All;
									WGPUTextureView fixed_view = wgpuTextureCreateView(tex->view_source, &vd);
									if (fixed_view) {
										entry.textureView = fixed_view;
										us->temp_views.push_back(fixed_view);
									} else {
										entry.textureView = tex->default_view;
									}
								} else {
									entry.textureView = tex->default_view;
								}
							} else {
								entry.textureView = tex->default_view;
							}
							if (entry.textureView == tex->default_view && tex->sampled_view) {
								entry.textureView = tex->sampled_view;
							}
							us->bound_textures[entry.binding] = tex;
							entries.push_back(entry);
						}
					}
				}
			} break;

			case UNIFORM_TYPE_SAMPLER_WITH_TEXTURE: {
				// Godot pairs sampler+texture as ids[j*2] / ids[j*2+1].
				// WebGPU needs separate sampler and texture entries.
				// Sampler at binding*2+j*2+0, texture at binding*2+j*2+1 (matches layout and SPIR-V preprocessor).
				// Look up expected texture dimension and sample type from the shader layout.
				WGPUTextureViewDimension swt_expected_dim = WGPUTextureViewDimension_Undefined;
				WGPUTextureSampleType swt_expected_sample = WGPUTextureSampleType_Undefined;
				bool swt_expected_ms = false;
				WGPUSamplerBindingType swt_expected_sampler = WGPUSamplerBindingType_BindingNotUsed;
				if (p_set_index < (uint32_t)shader->bind_group_infos.size()) {
					uint32_t tex_binding = uniform.binding * 2 + 1;
					uint32_t samp_binding = uniform.binding * 2 + 0;
					for (const auto &bge : shader->bind_group_infos[p_set_index].entries) {
						if (bge.layout_entry.binding == tex_binding) {
							swt_expected_dim = bge.layout_entry.texture.viewDimension;
							swt_expected_sample = bge.layout_entry.texture.sampleType;
							swt_expected_ms = (bool)bge.layout_entry.texture.multisampled;
						}
					}
					swt_expected_sampler = _layout_sampler_type(shader, p_set_index, samp_binding);
				}
				for (uint32_t j = 0; j < uniform.ids.size() / 2; j++) {
					WGPUSampler sampler = (WGPUSampler)(uniform.ids[j * 2 + 0].id);
					WGTexture *tex = (WGTexture *)(uniform.ids[j * 2 + 1].id);
					if (sampler) {
						WGPUBindGroupEntry se = {};
						se.binding = uniform.binding * 2 + j * 2 + 0;
						// See the analogous substitution in the standalone UNIFORM_TYPE_SAMPLER
						// case above (Task 8.8/8.9) — Godot has no NonFiltering concept and just
						// passes whatever sampler RID it has for this slot.
						se.sampler = _sampler_for_binding(sampler, swt_expected_sampler);
						entries.push_back(se);
					}
					if (tex && tex->default_view) {
						WGPUBindGroupEntry te = {};
						te.binding = uniform.binding * 2 + j * 2 + 1;
						// A multisampled slot needs a multisampled texture; substitute the
						// MSAA fallback when the bound one isn't.
						bool tex_is_ms = (tex->sample_count > 1);
						if (swt_expected_ms && !tex_is_ms && fallback_ms_texture_view != nullptr) {
							te.textureView = fallback_ms_texture_view;
						} else if (swt_expected_ms && _is_depth_format(tex->format)) {
							// sampler2DMS on an MSAA depth buffer (ResolveRasterShaderRD).
							// WebGPU lets the depth aspect bind as unfilterable-float, but
							// only through a single-aspect view.
							WGPUTextureViewDescriptor vd = {};
							vd.dimension = WGPUTextureViewDimension_2D;
							vd.baseMipLevel = tex->base_mipmap;
							vd.mipLevelCount = 1;
							vd.baseArrayLayer = tex->base_layer;
							vd.arrayLayerCount = 1;
							vd.aspect = WGPUTextureAspect_DepthOnly;
							WGPUTextureView depth_view = wgpuTextureCreateView(tex->view_source, &vd);
							if (depth_view) {
								us->temp_views.push_back(depth_view);
							}
							te.textureView = depth_view ? depth_view : tex->default_view;
						} else if (_is_depth_format(tex->format) && swt_expected_sample == WGPUTextureSampleType_Float &&
								swt_expected_dim == WGPUTextureViewDimension_2D &&
								_depth_float_copy_view(tex) != nullptr) {
							te.textureView = _depth_float_copy_view(tex);
						} else if (_is_depth_format(tex->format) && swt_expected_sample == WGPUTextureSampleType_Float) {
							te.textureView = _get_fallback_sampled_view(swt_expected_sample, swt_expected_dim);
						} else if (swt_expected_sample == WGPUTextureSampleType_Float &&
								!float32_filterable_supported &&
								_is_float32_format(tex->format)) {
							// R32Float/RG32Float/RGBA32Float unfilterable without feature.
							te.textureView = _get_fallback_sampled_view(swt_expected_sample, swt_expected_dim);
						} else if (_is_int_sample_mismatch(tex->format, swt_expected_sample)) {
							te.textureView = _get_fallback_sampled_view(swt_expected_sample, swt_expected_dim);
						} else if (swt_expected_dim != WGPUTextureViewDimension_Undefined &&
								swt_expected_dim != tex->view_dimension) {
							// Fix dimension mismatch (e.g., Cube↔2D with fallback textures).
							bool dim_class_incompatible =
									(swt_expected_dim == WGPUTextureViewDimension_Cube && tex->layers < 6) ||
									(tex->dimension == WGPUTextureDimension_3D && swt_expected_dim != WGPUTextureViewDimension_3D) ||
									(tex->dimension != WGPUTextureDimension_3D && swt_expected_dim == WGPUTextureViewDimension_3D);
							if (dim_class_incompatible) {
								te.textureView = _get_fallback_sampled_view(swt_expected_sample, swt_expected_dim);
							} else if (tex->view_source != nullptr) {
								// Use slice base offsets so slice views don't
								// silently remap to mip 0 / layer 0 of the parent.
								WGPUTextureViewDescriptor vd = {};
								vd.format = tex->format;
								vd.dimension = swt_expected_dim;
								vd.baseMipLevel = tex->base_mipmap;
								vd.mipLevelCount = tex->mipmaps;
								vd.baseArrayLayer = tex->base_layer;
								vd.arrayLayerCount = (swt_expected_dim == WGPUTextureViewDimension_2D) ? 1 : tex->layers;
								vd.aspect = WGPUTextureAspect_All;
								WGPUTextureView fixed_view = wgpuTextureCreateView(tex->view_source, &vd);
								if (fixed_view) {
									te.textureView = fixed_view;
									us->temp_views.push_back(fixed_view);
								} else {
									te.textureView = tex->default_view;
								}
							} else {
								te.textureView = tex->default_view;
							}
						} else {
							te.textureView = tex->default_view;
						}
						if (te.textureView == tex->default_view && tex->sampled_view) {
							te.textureView = tex->sampled_view;
						}
						us->bound_textures[te.binding] = tex;
						entries.push_back(te);
					}
				}
			} break;

			case UNIFORM_TYPE_IMAGE: {
				// Tint flattens binding arrays to single resources.
				// Only provide the first image for array bindings.
				if (uniform.ids.size() > 0) {
					WGTexture *tex = (WGTexture *)(uniform.ids[0].id);
					if (tex != nullptr) {
						WGPUBindGroupEntry entry = {};
						entry.binding = uniform.binding * 2;
						uint32_t k = ((uint32_t)p_set_index << 16) | entry.binding;
						if (shader->atomic_image_bindings.has(k)) {
							WGPUBuffer atomic_buf = _ensure_atomic_image_buffer(tex);
							if (atomic_buf) {
								entry.buffer = atomic_buf;
								entry.offset = 0;
								entry.size = tex->atomic_buffer_size;
								us->atomic_image_syncs.push_back(tex);
								entries.push_back(entry);
							}
						} else {
							entry.textureView = tex->default_view;
							if (WGPUTextureView substitute = _unused_storage_substitute(shader, p_set_index, entry.binding, tex)) {
								entry.textureView = substitute;
							}
							us->bound_textures[entry.binding] = tex;
							entries.push_back(entry);
						}
					}
				}
			} break;

			case UNIFORM_TYPE_UNIFORM_BUFFER: {
				WGBuffer *buf = (WGBuffer *)(uniform.ids[0].id);
				ERR_CONTINUE_MSG(buf == nullptr, "WebGPU: null buffer in uniform set.");
				WGPUBindGroupEntry entry = {};
				entry.binding = uniform.binding * 2; // Preprocessing doubles all non-combined bindings.
				entry.buffer = buf->handle;
				entry.offset = 0;
				entry.size = buf->size;
				entries.push_back(entry);
			} break;

			case UNIFORM_TYPE_STORAGE_BUFFER: {
				WGBuffer *buf = (WGBuffer *)(uniform.ids[0].id);
				ERR_CONTINUE_MSG(buf == nullptr, "WebGPU: null buffer in storage uniform.");
				WGPUBindGroupEntry entry = {};
				entry.binding = uniform.binding * 2; // Preprocessing doubles all non-combined bindings.
				entry.offset = 0;
				// Alias detection: if this exact WGPUBuffer handle was already added as a
				// storage binding in this set, redirect the duplicate to the stub buffer.
				// This avoids the WebGPU "writable storage buffer aliasing" validation error
				// that fires when e.g. the particle system passes the same buffer for both
				// SourceEmission (binding 2) and DestEmission (binding 3).
				if (aliasing_stub_buffer && dup_storage_seen.has(buf->handle)) {
					static bool alias_stub_logged = false;
					if (!alias_stub_logged) {
						alias_stub_logged = true;
						WEBGPU_DIAG({ console.warn('[ALIAS-STUB] Writable storage buffer aliasing at set=' + $0 + ' binding=' + $1 + ', redirected to stub buffer'); },
								(int)p_set_index, (int)uniform.binding);
					}
					entry.buffer = aliasing_stub_buffer;
					entry.size = ALIASING_STUB_BUFFER_SIZE;
				} else {
					dup_storage_seen[buf->handle] = i;
					entry.buffer = buf->handle;
					entry.size = buf->size;
				}
				entries.push_back(entry);
			} break;

			case UNIFORM_TYPE_UNIFORM_BUFFER_DYNAMIC:
			case UNIFORM_TYPE_STORAGE_BUFFER_DYNAMIC: {
				WGBuffer *buf = (WGBuffer *)(uniform.ids[0].id);
				ERR_CONTINUE_MSG(buf == nullptr, "WebGPU: null buffer in dynamic uniform.");
				WGPUBindGroupEntry entry = {};
				entry.binding = uniform.binding * 2;
				entry.buffer = buf->handle;
				entry.offset = 0;
				// Task 7.5: For dynamic persistent buffers, bind ONE slice (per_frame_size),
				// not the full physical allocation. The rest of the buffer holds the other
				// frames' slices, reached via the dynamic offset at bind time.
				if (buf->is_dynamic() && buf->per_frame_size > 0) {
					entry.size = buf->per_frame_size;
					us->dynamic_buffers.push_back(buf);
				} else {
					entry.size = buf->size;
				}
				entries.push_back(entry);
			} break;

			case UNIFORM_TYPE_TEXTURE_BUFFER:
			case UNIFORM_TYPE_SAMPLER_WITH_TEXTURE_BUFFER: {
				// Tint converts texture buffers to uniform/storage buffers. Bind as buffer.
				WGBuffer *buf = (WGBuffer *)(uniform.ids[0].id);
				ERR_CONTINUE_MSG(buf == nullptr, "WebGPU: null buffer in texture buffer uniform.");
				WGPUBindGroupEntry entry = {};
				entry.binding = uniform.binding * 2;
				entry.buffer = buf->handle;
				entry.offset = 0;
				entry.size = buf->size;
				entries.push_back(entry);
			} break;

			case UNIFORM_TYPE_IMAGE_BUFFER: {
				WGBuffer *buf = (WGBuffer *)(uniform.ids[0].id);
				ERR_CONTINUE_MSG(buf == nullptr, "WebGPU: null buffer in image buffer uniform.");
				WGPUBindGroupEntry entry = {};
				entry.binding = uniform.binding * 2;
				entry.buffer = buf->handle;
				entry.offset = 0;
				entry.size = buf->size;
				entries.push_back(entry);
			} break;

			default: {
				WARN_PRINT_ONCE(vformat("WebGPU: unhandled uniform type %d in uniform_set_create.", (int)uniform.type));
			} break;
		}
	}

	// Add depth alias bind group entries: for each depth alias binding, provide
	// the same texture view as the paired depth texture at (alias_binding - 1).
	for (const KeyValue<uint32_t, uint32_t> &kv : shader->depth_alias_bindings) {
		uint32_t alias_grp = kv.key >> 16;
		uint32_t alias_bnd = kv.key & 0xFFFF;
		uint32_t depth_bnd = kv.value;
		if (alias_grp != p_set_index) {
			continue;
		}
		// Find the texture view from the depth texture entry.
		WGPUTextureView alias_view = nullptr;
		for (const auto &e : entries) {
			if (e.binding == depth_bnd && e.textureView != nullptr) {
				alias_view = e.textureView;
				break;
			}
		}
		if (alias_view) {
			WGPUBindGroupEntry alias_entry = {};
			alias_entry.binding = alias_bnd;
			// The alias is supposed to sample depth as Float, but alias_view may
			// point at a Depth-format texture. Substitute the float fallback.
			if (alias_view == fallback_float_texture_view) {
				alias_entry.textureView = alias_view; // Already substituted.
			} else {
				// Check if the source texture view came from a depth-format texture.
				// We can't query the view's format, so check if the alias BGL expects Float.
				// For safety, always use fallback for depth alias entries since
				// they always represent Float sampling of depth data.
				if (fallback_float_texture_view != nullptr) {
					alias_entry.textureView = fallback_float_texture_view;
				} else {
					alias_entry.textureView = alias_view;
				}
			}
			entries.push_back(alias_entry);
		}
	}

	// Add shadow read bindings for read_write storage texture splits.
	// For each split, create a read-only shadow texture and bind it at the
	// shadow read slot. The shadow is kept in sync by texture uploads and by
	// post-dispatch source->shadow copies for compute writes.
	for (const KeyValue<uint32_t, uint32_t> &kv : shader->rw_storage_splits) {
		uint32_t split_grp = kv.key >> 16;
		uint32_t write_bnd = kv.key & 0xFFFF;
		uint32_t shadow_bnd = kv.value;
		if (split_grp != p_set_index) {
			continue;
		}
		// Find the original texture from the write binding.
		WGTexture *orig_tex = nullptr;
		if (us->bound_textures.has(write_bnd)) {
			orig_tex = us->bound_textures[write_bnd];
		}
		if (!orig_tex) {
			continue;
		}
		// Create a shadow texture with the same format and size.
		WGPUTextureDescriptor shadow_desc = {};
		shadow_desc.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
		shadow_desc.dimension = orig_tex->dimension;
		shadow_desc.size.width = orig_tex->width;
		shadow_desc.size.height = orig_tex->height;
		shadow_desc.size.depthOrArrayLayers = (orig_tex->dimension == WGPUTextureDimension_3D) ? orig_tex->depth : orig_tex->layers;
		shadow_desc.format = orig_tex->format;
		shadow_desc.mipLevelCount = orig_tex->mipmaps;
		shadow_desc.sampleCount = orig_tex->sample_count;
		WGPUTexture shadow_tex = wgpuDeviceCreateTexture(device, &shadow_desc);
		if (!shadow_tex) {
			WARN_PRINT("WebGPU: failed to create shadow read texture for rw_storage split.");
			continue;
		}
		// NOTE: We intentionally do NOT copy original→shadow here.
		// The shadow will be populated by command_copy_buffer_to_texture
		// (called from texture_update) before any compute dispatch reads it.
		// An eager copy here races with later wgpuQueueWriteTexture on
		// Firefox/wgpu, overwriting shadow data with zeros.
		// Create a view and bind it at the shadow slot.
		WGPUTextureViewDescriptor vd = {};
		vd.format = orig_tex->format;
		vd.dimension = orig_tex->view_dimension;
		vd.baseMipLevel = 0;
		vd.mipLevelCount = orig_tex->mipmaps;
		vd.baseArrayLayer = 0;
		vd.arrayLayerCount = orig_tex->layers;
		vd.aspect = WGPUTextureAspect_All;
		WGPUTextureView shadow_view = wgpuTextureCreateView(shadow_tex, &vd);
		if (shadow_view) {
			WGPUBindGroupEntry shadow_entry = {};
			shadow_entry.binding = shadow_bnd;
			shadow_entry.textureView = shadow_view;
			entries.push_back(shadow_entry);
			us->rw_shadow_textures.push_back(shadow_tex);
			us->rw_shadow_views.push_back(shadow_view);
			us->rw_shadow_syncs.push_back({ orig_tex, shadow_tex });
			// Register in the driver-level map so future texture_update calls
			// on the source also copy to this shadow.
			rw_shadow_copy_map[orig_tex->gpu_handle()].push_back({ orig_tex, shadow_tex });
			us->rw_shadow_registrations.push_back({ orig_tex->gpu_handle(), shadow_tex });
		} else {
			wgpuTextureRelease(shadow_tex);
		}
	}

	if (shader->depth_nearest_groups.has(p_set_index)) {
		WGPUBindGroupEntry nearest_entry = {};
		nearest_entry.binding = DEPTH_NEAREST_SAMPLER_BINDING;
		nearest_entry.sampler = dummy_nonfiltering_sampler;
		entries.push_back(nearest_entry);
	}

	// If this is the merged PC group, inject the push constant ring buffer at PUSH_CONSTANT_RING_BINDING.
	// Dynamic offset is 0 here; _flush_push_constants will rebind with the correct offset.
	if (is_pc_group) {
		WGPUBindGroupEntry pc_entry = {};
		pc_entry.binding = PUSH_CONSTANT_RING_BINDING;
		pc_entry.buffer = push_constant_ring_buffer;
		pc_entry.offset = 0;
		pc_entry.size = PUSH_CONSTANT_SLOT_ALIGNMENT;
		entries.push_back(pc_entry);
	}

	// Log any duplicate binding indices in bind group entries.
	for (uint32_t a = 0; a < entries.size(); a++) {
		for (uint32_t b = a + 1; b < entries.size(); b++) {
			if (entries[a].binding == entries[b].binding) {
				WEBGPU_DIAG({ console.error('[BG-DUP] set=' + $0 + ' binding=' + $1 + ' idx_a=' + $2 + ' idx_b=' + $3); },
						(int)p_set_index, (int)entries[a].binding, (int)a, (int)b);
			}
		}
	}

	WGPUBindGroupDescriptor bg_desc = {};
	bg_desc.layout = layout;
	bg_desc.entryCount = entries.size();
	bg_desc.entries = entries.size() > 0 ? entries.ptr() : nullptr;

	WGPUBindGroup bg = wgpuDeviceCreateBindGroup(device, &bg_desc);
	perf.bind_groups_created++;
	if (bg == nullptr) {
		delete us;
		ERR_FAIL_V_MSG(UniformSetID(), "WebGPU: wgpuDeviceCreateBindGroup failed.");
	}

	us->handle = bg;
	// Cache entries and source shader for potential BGL rebinding.
	us->cached_entries.resize(entries.size());
	for (uint32_t i = 0; i < entries.size(); i++) {
		us->cached_entries[i] = entries[i];
	}
	us->source_shader = shader;
	return UniformSetID(us);
}

WGPUBindGroup RenderingDeviceDriverWebGPU::_get_compatible_bind_group(WGUniformSet *p_us, WGShader *p_target_shader, uint32_t p_set_idx) {
	// Fast path: same shader or no shader info.
	if (!p_target_shader || p_us->source_shader == p_target_shader) {
		return p_us->handle;
	}
	if (p_set_idx >= (uint32_t)p_target_shader->bind_group_layouts.size()) {
		return p_us->handle;
	}

	// Check if the pipeline shader uses the same BGL or a merged PC layout.
	WGPUBindGroupLayout target_layout = p_target_shader->bind_group_layouts[p_set_idx];
	if (p_target_shader->merged_pc_group_layout && p_set_idx == p_target_shader->push_constant_bind_group) {
		target_layout = p_target_shader->merged_pc_group_layout;
	}

	// If source shader uses the same BGL, no rebind needed.
	WGPUBindGroupLayout source_layout = nullptr;
	if (p_us->source_shader && p_set_idx < (uint32_t)p_us->source_shader->bind_group_layouts.size()) {
		source_layout = p_us->source_shader->bind_group_layouts[p_set_idx];
		if (p_us->source_shader->merged_pc_group_layout && p_set_idx == p_us->source_shader->push_constant_bind_group) {
			source_layout = p_us->source_shader->merged_pc_group_layout;
		}
	}
	if (source_layout == target_layout) {
		return p_us->handle;
	}

	// Check rebind cache.
	if (p_us->rebind_cache.has(target_layout)) {
		return p_us->rebind_cache[target_layout];
	}

	// Build adapted entries: copy cached entries and fix sampler type mismatches.
	LocalVector<WGPUBindGroupEntry> adapted;
	adapted.resize(p_us->cached_entries.size());
	for (uint32_t i = 0; i < p_us->cached_entries.size(); i++) {
		adapted[i] = p_us->cached_entries[i];
	}

	// Check sampler and texture entries for type mismatches between source and target BGLs.
	if (p_set_idx < (uint32_t)p_target_shader->bind_group_infos.size()) {
		for (auto &entry : adapted) {
			// --- Sampler adaptation ---
			if (entry.sampler != nullptr) {
				WGPUSamplerBindingType target_samp_type = _layout_sampler_type(p_target_shader, p_set_idx, entry.binding);
				if (target_samp_type == WGPUSamplerBindingType_BindingNotUsed) {
					target_samp_type = _layout_sampler_type(p_us->source_shader, p_set_idx, entry.binding);
				}

				// The dummies the source substituted are recognized as well.
				entry.sampler = _sampler_for_binding(entry.sampler, target_samp_type);
			}

			// --- Texture view adaptation ---
			// A storage image the target shader does not use has a placeholder
			// layout format; bind a matching placeholder view.
			// The reverse also happens: the source shader did not use it, the
			// target does, so put the real texture back.
			if (entry.textureView != nullptr && p_us->bound_textures.has(entry.binding)) {
				WGTexture *bound = p_us->bound_textures[entry.binding];
				if (WGPUTextureView substitute = _unused_storage_substitute(p_target_shader, p_set_idx, entry.binding, bound)) {
					entry.textureView = substitute;
				} else if (bound) {
					for (const KeyValue<uint64_t, WGPUTextureView> &kv : unused_storage_views) {
						if (kv.value == entry.textureView) {
							entry.textureView = bound->default_view;
							break;
						}
					}
				}
			}
			// Adapt sampled texture sample type and view dimension between source and target BGLs.
			if (entry.textureView != nullptr) {
				WGPUTextureSampleType target_tex_sample = WGPUTextureSampleType_BindingNotUsed;
				WGPUTextureViewDimension target_dim = WGPUTextureViewDimension_Undefined;
				bool target_reads = false;
				for (const auto &bge : p_target_shader->bind_group_infos[p_set_idx].entries) {
					if (bge.layout_entry.binding == entry.binding &&
							bge.layout_entry.texture.sampleType != WGPUTextureSampleType_BindingNotUsed) {
						target_tex_sample = bge.layout_entry.texture.sampleType;
						target_dim = bge.layout_entry.texture.viewDimension;
						target_reads = bge.layout_entry.visibility != WGPUShaderStage_None;
						break;
					}
				}
				WGPUTextureSampleType source_tex_sample = WGPUTextureSampleType_BindingNotUsed;
				WGPUTextureViewDimension source_dim = WGPUTextureViewDimension_Undefined;
				if (p_us->source_shader && p_set_idx < (uint32_t)p_us->source_shader->bind_group_infos.size()) {
					for (const auto &bge : p_us->source_shader->bind_group_infos[p_set_idx].entries) {
						if (bge.layout_entry.binding == entry.binding &&
								bge.layout_entry.texture.sampleType != WGPUTextureSampleType_BindingNotUsed) {
							source_tex_sample = bge.layout_entry.texture.sampleType;
							source_dim = bge.layout_entry.texture.viewDimension;
							break;
						}
					}
				}
				WGTexture *bound = p_us->bound_textures.has(entry.binding) ? p_us->bound_textures[entry.binding] : nullptr;
				bool substituted_sample_fallback = false;
				// Source was Depth (or bound texture is depth), target expects Float → bind
				// the depth texture's float copy, or the fallback when it cannot have one.
				if ((source_tex_sample == WGPUTextureSampleType_Depth || (bound && _is_depth_format(bound->format))) &&
						target_tex_sample == WGPUTextureSampleType_Float) {
					// A copy is only worth its per-frame refresh when the shader reads it.
					WGPUTextureView depth_copy = target_reads ? _depth_float_copy_view(bound) : nullptr;
					if (depth_copy) {
						entry.textureView = depth_copy;
					} else if (WGPUTextureView fb = _get_fallback_sampled_view(target_tex_sample, target_dim)) {
						entry.textureView = fb;
					}
					substituted_sample_fallback = true;
				} else if (bound && target_tex_sample != WGPUTextureSampleType_BindingNotUsed &&
						(_is_int_sample_mismatch(bound->format, target_tex_sample) ||
								(target_tex_sample == WGPUTextureSampleType_Float && !float32_filterable_supported && _is_float32_format(bound->format)))) {
					if (WGPUTextureView fb = _get_fallback_sampled_view(target_tex_sample, target_dim)) {
						entry.textureView = fb;
					}
					substituted_sample_fallback = true;
				} else if (bound && target_tex_sample != WGPUTextureSampleType_BindingNotUsed && _is_fallback_sampled_view(entry.textureView)) {
					// Source shader substituted a fallback (e.g. because this binding was
					// unused there), but the bound texture is compatible with target_tex_sample.
					entry.textureView = bound->sampled_view ? bound->sampled_view : bound->default_view;
					source_dim = bound->view_dimension;
				}

				// --- Texture view dimension adaptation ---
				// If the target BGL expects a different dimension (e.g. 2D vs Cube),
				// create a compatible view from the original texture.
				if (!substituted_sample_fallback && target_dim != WGPUTextureViewDimension_Undefined && bound) {
					const WGPUTextureViewDimension current_dim =
							source_dim != WGPUTextureViewDimension_Undefined ? source_dim : bound->view_dimension;
					if (current_dim != target_dim && target_dim == bound->view_dimension && bound->default_view &&
							!_is_fallback_sampled_view(entry.textureView)) {
						entry.textureView = bound->sampled_view ? bound->sampled_view : bound->default_view;
					} else if (current_dim != target_dim && bound->view_source) {
						bool dim_class_incompatible =
								(bound->dimension == WGPUTextureDimension_3D && target_dim != WGPUTextureViewDimension_3D) ||
								(bound->dimension != WGPUTextureDimension_3D && target_dim == WGPUTextureViewDimension_3D) ||
								(target_dim == WGPUTextureViewDimension_Cube && bound->layers < 6);
						if (dim_class_incompatible) {
							if (WGPUTextureView fb = _get_fallback_sampled_view(target_tex_sample, target_dim)) {
								entry.textureView = fb;
							}
						} else {
							// Use slice base offsets so slice views don't
							// silently remap to mip 0 / layer 0 of the parent.
							WGPUTextureViewDescriptor vd = {};
							vd.format = bound->format;
							vd.dimension = target_dim;
							vd.baseMipLevel = bound->base_mipmap;
							vd.mipLevelCount = bound->mipmaps;
							vd.baseArrayLayer = bound->base_layer;
							vd.arrayLayerCount = (target_dim == WGPUTextureViewDimension_2D) ? 1 : bound->layers;
							vd.aspect = WGPUTextureAspect_All;
							WGPUTextureView fixed = wgpuTextureCreateView(bound->view_source, &vd);
							if (fixed) {
								entry.textureView = fixed;
								p_us->temp_views.push_back(fixed);
							}
						}
					}
				}
			}
		}
	}

	// Collect valid binding indices from the target BGL.
	// The target BGL includes entries from bind_group_infos (reflecting Godot uniforms)
	// plus depth alias entries and potentially a push constant entry.
	HashSet<uint32_t> target_bindings;
	if (p_set_idx < (uint32_t)p_target_shader->bind_group_infos.size()) {
		for (const auto &bge : p_target_shader->bind_group_infos[p_set_idx].entries) {
			target_bindings.insert(bge.layout_entry.binding);
			// For SWT, the layout_entry stores the texture binding; the sampler is at binding-1.
			if (bge.godot_type == RDD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE) {
				target_bindings.insert(bge.layout_entry.binding - 1); // Sampler binding.
			}
		}
	}
	// Add depth alias bindings.
	for (const KeyValue<uint32_t, uint32_t> &kv : p_target_shader->depth_alias_bindings) {
		uint32_t alias_grp = kv.key >> 16;
		uint32_t alias_bnd = kv.key & 0xFFFF;
		if (alias_grp == p_set_idx) {
			target_bindings.insert(alias_bnd);
		}
	}
	// Add rw_storage shadow read bindings.
	for (const KeyValue<uint32_t, uint32_t> &kv : p_target_shader->rw_storage_splits) {
		uint32_t split_grp = kv.key >> 16;
		if (split_grp == p_set_idx) {
			target_bindings.insert(kv.value);
		}
	}
	// Add push constant ring buffer binding if this is the PC group.
	const bool target_needs_pc = (p_target_shader->merged_pc_group_layout && p_set_idx == p_target_shader->push_constant_bind_group);
	if (target_needs_pc) {
		target_bindings.insert(PUSH_CONSTANT_RING_BINDING);
	}
	// The nearest depth sampler is the driver's own, so the source may not have it.
	const bool target_depth_nearest = p_target_shader->depth_nearest_groups.has(p_set_idx);
	if (target_depth_nearest) {
		target_bindings.insert(DEPTH_NEAREST_SAMPLER_BINDING);
	}

	// Filter adapted entries: only keep entries whose binding exists in the target BGL.
	LocalVector<WGPUBindGroupEntry> filtered;
	bool has_pc_entry = false;
	for (const auto &e : adapted) {
		if (target_bindings.has(e.binding)) {
			if (e.binding == PUSH_CONSTANT_RING_BINDING) {
				has_pc_entry = true;
			}
			filtered.push_back(e);
		}
	}
	if (target_needs_pc && !has_pc_entry) {
		WGPUBindGroupEntry pc_entry = {};
		pc_entry.binding = PUSH_CONSTANT_RING_BINDING;
		pc_entry.buffer = push_constant_ring_buffer;
		pc_entry.offset = 0;
		pc_entry.size = PUSH_CONSTANT_SLOT_ALIGNMENT;
		filtered.push_back(pc_entry);
	}
	if (target_depth_nearest && !(p_us->source_shader && p_us->source_shader->depth_nearest_groups.has(p_set_idx))) {
		WGPUBindGroupEntry nearest_entry = {};
		nearest_entry.binding = DEPTH_NEAREST_SAMPLER_BINDING;
		nearest_entry.sampler = dummy_nonfiltering_sampler;
		filtered.push_back(nearest_entry);
	}

	// Create re-bound bind group with target layout.
	perf.bind_group_cache_misses++;
	WGPUBindGroupDescriptor desc = {};
	desc.layout = target_layout;
	desc.entryCount = filtered.size();
	desc.entries = filtered.size() > 0 ? filtered.ptr() : nullptr;
	WGPUBindGroup bg = wgpuDeviceCreateBindGroup(device, &desc);
	if (!bg) {
		WARN_PRINT(vformat("WebGPU: bind group rebind failed for set=%d src=%s tgt=%s entries=%d",
				(int)p_set_idx,
				p_us->source_shader ? p_us->source_shader->name : String("null"),
				p_target_shader->name,
				(int)filtered.size()));
	}
	p_us->rebind_cache[target_layout] = bg; // Cache even if null.
	return bg ? bg : p_us->handle;
}

void RenderingDeviceDriverWebGPU::uniform_set_free(UniformSetID p_uniform_set) {
	WGUniformSet *us = (WGUniformSet *)(p_uniform_set.id);
	ERR_FAIL_NULL(us);
	for (WGPUTextureView v : us->temp_views) {
		if (v) {
			wgpuTextureViewRelease(v);
		}
	}
	// Release shadow read textures/views from read_write storage splits.
	for (WGPUTextureView v : us->rw_shadow_views) {
		if (v) {
			wgpuTextureViewRelease(v);
		}
	}
	for (WGPUTexture t : us->rw_shadow_textures) {
		if (t) {
			// Shadow read textures are owned exclusively by this uniform set.
			// Destroy eagerly for the same reason as texture_free: Release
			// alone leaves VRAM reclamation to JS GC, which cannot keep up
			// when uniform sets (and thus shadows) are rebuilt per frame.
			wgpuTextureDestroy(t);
			wgpuTextureRelease(t);
		}
	}
	// Deregister shadow copy targets from the driver-level map.
	for (const WGUniformSet::RWShadowRegistration &reg : us->rw_shadow_registrations) {
		if (rw_shadow_copy_map.has(reg.source)) {
			LocalVector<RWShadowCopyTarget> &targets = rw_shadow_copy_map[reg.source];
			for (int i = (int)targets.size() - 1; i >= 0; i--) {
				if (targets[i].shadow == reg.shadow) {
					targets.remove_at(i);
					break;
				}
			}
			if (targets.is_empty()) {
				rw_shadow_copy_map.erase(reg.source);
			}
		}
	}
	// Release cached rebind bind groups.
	for (const KeyValue<WGPUBindGroupLayout, WGPUBindGroup> &kv : us->rebind_cache) {
		if (kv.value) {
			wgpuBindGroupRelease(kv.value);
		}
	}
	if (us->handle) {
		wgpuBindGroupRelease(us->handle);
	}
	delete us;
}

uint32_t RenderingDeviceDriverWebGPU::uniform_sets_get_dynamic_offsets(VectorView<UniformSetID> p_uniform_sets, ShaderID p_shader, uint32_t p_first_set_index, uint32_t p_set_count) const {
	// Task 7.5: Pack frame_idx for every dynamic buffer across the given sets into
	// 4-bit slots of a single uint32_t mask. Matches the Vulkan driver's encoding —
	// command_bind_*_uniform_sets reads the same mask and unpacks (frame_idx & 0xF).
	uint32_t mask = 0;
	uint32_t shift = 0;
	for (uint32_t i = 0; i < p_set_count; i++) {
		const WGUniformSet *us = (const WGUniformSet *)p_uniform_sets[i].id;
		if (!us) {
			continue;
		}
		for (const WGBuffer *buf : us->dynamic_buffers) {
			if (!buf) continue;
			mask |= (buf->frame_idx & 0xFu) << shift;
			shift += 4u;
		}
	}
	return mask;
}

void RenderingDeviceDriverWebGPU::command_uniform_set_prepare_for_use(CommandBufferID p_cmd_buffer, UniformSetID p_uniform_set, ShaderID p_shader, uint32_t p_set_index) {
	// No-op: WebGPU doesn't need explicit preparation.
}

static bool rw_storage_views_match(const WGTexture *p_a, const WGTexture *p_b) {
	if (p_a == p_b) {
		return true;
	}
	return p_a && p_b && p_a->gpu_handle() == p_b->gpu_handle() &&
			p_a->base_mipmap == p_b->base_mipmap && p_a->mipmaps == p_b->mipmaps &&
			p_a->base_layer == p_b->base_layer && p_a->layers == p_b->layers &&
			p_a->width == p_b->width && p_a->height == p_b->height && p_a->depth == p_b->depth &&
			p_a->dimension == p_b->dimension && p_a->view_dimension == p_b->view_dimension &&
			p_a->format == p_b->format && p_a->sample_count == p_b->sample_count;
}

void RenderingDeviceDriverWebGPU::_copy_texture_to_rw_shadow(WGCommandBuffer *p_cmd_buf, const WGTexture *p_source, WGPUTexture p_shadow) {
	ERR_FAIL_NULL(p_cmd_buf);
	ERR_FAIL_NULL(p_source);
	ERR_FAIL_NULL(p_shadow);

	WGPUTexture source_handle = p_source->gpu_handle();
	ERR_FAIL_NULL(source_handle);

	for (uint32_t mip = 0; mip < p_source->mipmaps; mip++) {
		uint32_t width = MAX(1u, p_source->width >> mip);
		uint32_t height = MAX(1u, p_source->height >> mip);

		WGPUTexelCopyTextureInfo src = {};
		src.texture = source_handle;
		src.mipLevel = p_source->base_mipmap + mip;
		src.aspect = WGPUTextureAspect_All;

		WGPUTexelCopyTextureInfo dst = {};
		dst.texture = p_shadow;
		dst.mipLevel = mip;
		dst.origin = { 0, 0, 0 };
		dst.aspect = WGPUTextureAspect_All;

		if (p_source->dimension == WGPUTextureDimension_3D) {
			uint32_t depth = MAX(1u, p_source->depth >> mip);
			src.origin = { 0, 0, p_source->base_layer };
			WGPUExtent3D extent = { width, height, depth };
			wgpuCommandEncoderCopyTextureToTexture(p_cmd_buf->encoder, &src, &dst, &extent);
		} else {
			for (uint32_t layer = 0; layer < p_source->layers; layer++) {
				src.origin = { 0, 0, p_source->base_layer + layer };
				dst.origin = { 0, 0, layer };
				WGPUExtent3D extent = { width, height, 1 };
				wgpuCommandEncoderCopyTextureToTexture(p_cmd_buf->encoder, &src, &dst, &extent);
			}
		}
	}
}

void RenderingDeviceDriverWebGPU::_restore_compute_pass_after_encoder_break(WGCommandBuffer *p_cmd_buf, WGPipelineWrapper *p_pipeline) {
	if (!p_pipeline || !p_pipeline->compute_handle) {
		return;
	}

	// Restore the compute pass state so consecutive dispatches without explicit
	// rebinds continue to work after an inter-dispatch copy.
	WGPUComputePassDescriptor pass_desc = {};
	p_cmd_buf->compute_encoder = wgpuCommandEncoderBeginComputePass(p_cmd_buf->encoder, &pass_desc);
	p_cmd_buf->active_encoder = WGCommandBuffer::COMPUTE;
	wgpuComputePassEncoderSetPipeline(p_cmd_buf->compute_encoder, p_pipeline->compute_handle);

	WGShader *shader = p_pipeline->shader;
	if (shader) {
		for (uint32_t gap_idx : shader->gap_bind_group_indices) {
			wgpuComputePassEncoderSetBindGroup(p_cmd_buf->compute_encoder, gap_idx, empty_bind_group, 0, nullptr);
		}
	}

	for (uint32_t i = 0; i < WGCommandBuffer::MAX_BIND_GROUPS; i++) {
		const WGCommandBuffer::BoundGroupState &bs = p_cmd_buf->last_bound_state[i];
		if (bs.group) {
			wgpuComputePassEncoderSetBindGroup(p_cmd_buf->compute_encoder, i, bs.group, bs.dynamic_offset_count, bs.dynamic_offsets);
			p_cmd_buf->bound_bind_groups[i] = bs.group;
		}
	}

	if (shader && shader->push_constant_size > 0 && shader->push_constant_bind_group != UINT32_MAX) {
		bool use_merged = (shader->merged_pc_group_layout && p_cmd_buf->current_pc_bind_group != nullptr);
		WGPUBindGroup pc_bind_group_to_use = use_merged ? p_cmd_buf->current_pc_bind_group : push_constant_bind_group;
		if (pc_bind_group_to_use) {
			uint32_t dyn_offsets[WGCommandBuffer::MAX_PC_GROUP_MATERIAL_DYN + 1] = {};
			uint32_t num_dyn_offsets = 1;
			if (use_merged && p_cmd_buf->pc_group_material_dyn_count > 0) {
				uint32_t mat_count = p_cmd_buf->pc_group_material_dyn_count;
				if (mat_count > WGCommandBuffer::MAX_PC_GROUP_MATERIAL_DYN) {
					mat_count = WGCommandBuffer::MAX_PC_GROUP_MATERIAL_DYN;
				}
				for (uint32_t j = 0; j < mat_count; j++) {
					dyn_offsets[j] = p_cmd_buf->pc_group_material_dyn_offsets[j];
				}
				dyn_offsets[mat_count] = p_cmd_buf->last_flushed_pc_offset;
				num_dyn_offsets = mat_count + 1;
			} else {
				dyn_offsets[0] = p_cmd_buf->last_flushed_pc_offset;
			}
			wgpuComputePassEncoderSetBindGroup(p_cmd_buf->compute_encoder, shader->push_constant_bind_group, pc_bind_group_to_use, num_dyn_offsets, dyn_offsets);
		}
	}
}

static constexpr uint64_t ATOMIC_IMAGE_DATA_OFFSET = 32; // 16-byte header + 16-byte OOB trash (data[0..3]).

WGPUBuffer RenderingDeviceDriverWebGPU::_ensure_atomic_image_buffer(WGTexture *p_tex) {
	ERR_FAIL_NULL_V(p_tex, nullptr);
	if (p_tex->atomic_buffer) {
		return p_tex->atomic_buffer;
	}
	const uint32_t width = MAX(1u, p_tex->width);
	const uint32_t height = MAX(1u, p_tex->height);
	// bytesPerRow must be a multiple of 256 bytes (64 u32 texels) for copyTextureToBuffer / copyBufferToTexture.
	const uint32_t stride = (width + 63u) & ~63u;
	const uint64_t size = ATOMIC_IMAGE_DATA_OFFSET + (uint64_t)stride * height * 4u;

	WGPUBufferDescriptor desc = {};
	desc.usage = WGPUBufferUsage_Storage | WGPUBufferUsage_CopySrc | WGPUBufferUsage_CopyDst;
	desc.size = size;
	WGPUBuffer buf = wgpuDeviceCreateBuffer(device, &desc);
	if (!buf) {
		ERR_PRINT("WebGPU: failed to create atomic image backing buffer.");
		return nullptr;
	}
	const uint32_t header[8] = { stride, width, height, 0, 0, 0, 0, 0 };
	wgpuQueueWriteBuffer(queue, buf, 0, header, sizeof(header));

	p_tex->atomic_buffer = buf;
	p_tex->atomic_buffer_size = size;
	p_tex->atomic_buffer_stride = stride;
	return buf;
}

void RenderingDeviceDriverWebGPU::_sync_atomic_image_buffers_for_compute_dispatch(WGCommandBuffer *p_cmd_buf, bool p_to_texture) {
	ERR_FAIL_NULL(p_cmd_buf);
	if (p_cmd_buf->active_encoder != WGCommandBuffer::COMPUTE) {
		return;
	}

	bool needs_sync = false;
	for (uint32_t i = 0; i < WGCommandBuffer::MAX_BIND_GROUPS; i++) {
		const WGUniformSet *us = p_cmd_buf->last_bound_state[i].uniform_set;
		if (us && !us->atomic_image_syncs.is_empty()) {
			needs_sync = true;
			break;
		}
	}
	if (!needs_sync) {
		return;
	}

	WGPipelineWrapper *pipeline = p_cmd_buf->render_state.current_pipeline;
	p_cmd_buf->end_active_encoder();

	LocalVector<WGTexture *> synced;
	for (uint32_t i = 0; i < WGCommandBuffer::MAX_BIND_GROUPS; i++) {
		const WGUniformSet *us = p_cmd_buf->last_bound_state[i].uniform_set;
		if (!us) {
			continue;
		}
		for (WGTexture *tex : us->atomic_image_syncs) {
			if (!tex || !tex->atomic_buffer || !tex->gpu_handle()) {
				continue;
			}
			bool seen = false;
			for (WGTexture *s : synced) {
				if (s == tex) {
					seen = true;
					break;
				}
			}
			if (seen) {
				continue;
			}
			synced.push_back(tex);

			WGPUTexelCopyTextureInfo tex_info = {};
			tex_info.texture = tex->gpu_handle();
			tex_info.mipLevel = tex->base_mipmap;
			tex_info.origin = { 0, 0, tex->base_layer };
			tex_info.aspect = WGPUTextureAspect_All;

			WGPUTexelCopyBufferInfo buf_info = {};
			buf_info.buffer = tex->atomic_buffer;
			buf_info.layout.offset = ATOMIC_IMAGE_DATA_OFFSET;
			buf_info.layout.bytesPerRow = tex->atomic_buffer_stride * 4u;
			buf_info.layout.rowsPerImage = MAX(1u, tex->height);

			WGPUExtent3D extent = { MAX(1u, tex->width), MAX(1u, tex->height), 1 };
			if (p_to_texture) {
				wgpuCommandEncoderCopyBufferToTexture(p_cmd_buf->encoder, &buf_info, &tex_info, &extent);
			} else {
				wgpuCommandEncoderCopyTextureToBuffer(p_cmd_buf->encoder, &tex_info, &buf_info, &extent);
			}
		}
	}

	_restore_compute_pass_after_encoder_break(p_cmd_buf, pipeline);
}

void RenderingDeviceDriverWebGPU::_sync_rw_storage_texture_shadows_after_compute_dispatch(WGCommandBuffer *p_cmd_buf) {
	ERR_FAIL_NULL(p_cmd_buf);
	if (p_cmd_buf->active_encoder != WGCommandBuffer::COMPUTE) {
		return;
	}

	bool needs_sync = false;
	for (uint32_t i = 0; i < WGCommandBuffer::MAX_BIND_GROUPS; i++) {
		const WGUniformSet *us = p_cmd_buf->last_bound_state[i].uniform_set;
		if (us && !us->rw_shadow_syncs.is_empty()) {
			needs_sync = true;
			break;
		}
	}
	if (!needs_sync) {
		return;
	}

	WGPipelineWrapper *pipeline = p_cmd_buf->render_state.current_pipeline;

	// End the compute pass so the following texture copies form a new WebGPU
	// synchronization scope ordered after the dispatch that wrote the source.
	p_cmd_buf->end_active_encoder();

	LocalVector<WGPUTexture> copied_shadows;
	for (uint32_t i = 0; i < WGCommandBuffer::MAX_BIND_GROUPS; i++) {
		const WGUniformSet *us = p_cmd_buf->last_bound_state[i].uniform_set;
		if (!us) {
			continue;
		}
		for (const WGUniformSet::RWShadowSync &sync : us->rw_shadow_syncs) {
			if (!sync.source || !sync.shadow) {
				continue;
			}
			// Different shaders may bind the same read_write storage texture
			// through different uniform sets. Every set owns its own sampled
			// shadow, so updating only the set used by the writer leaves the
			// next shader reading stale data. Fan the write out to every shadow
			// registered for this source texture.
			const LocalVector<RWShadowCopyTarget> *registered =
					rw_shadow_copy_map.getptr(sync.source->gpu_handle());
			if (!registered) {
				continue;
			}
			for (const RWShadowCopyTarget &target : *registered) {
				if (!rw_storage_views_match(sync.source, target.source)) {
					continue;
				}
				WGPUTexture shadow = target.shadow;
				bool already_copied = false;
				for (WGPUTexture copied : copied_shadows) {
					if (copied == shadow) {
						already_copied = true;
						break;
					}
				}
				if (already_copied) {
					continue;
				}
				_copy_texture_to_rw_shadow(p_cmd_buf, sync.source, shadow);
				copied_shadows.push_back(shadow);
			}
		}
	}

	_restore_compute_pass_after_encoder_break(p_cmd_buf, pipeline);
}

// =============================================================================
// TRANSFER
// =============================================================================

void RenderingDeviceDriverWebGPU::command_clear_buffer(CommandBufferID p_cmd_buffer, BufferID p_buffer, uint64_t p_offset, uint64_t p_size) {
	WGCommandBuffer *cmd = (WGCommandBuffer *)(p_cmd_buffer.id);
	WGBuffer *buf = (WGBuffer *)(p_buffer.id);
	ERR_FAIL_NULL(cmd);
	ERR_FAIL_NULL(buf);

	cmd->end_active_encoder();

	uint64_t size = (p_size == BUFFER_WHOLE_SIZE) ? (buf->size - p_offset) : p_size;
	size = (size + 3) & ~3ULL; // Must be multiple of 4.
	wgpuCommandEncoderClearBuffer(cmd->encoder, buf->handle, p_offset, size);
}

void RenderingDeviceDriverWebGPU::command_copy_buffer(CommandBufferID p_cmd_buffer, BufferID p_src_buffer, BufferID p_dst_buffer, VectorView<BufferCopyRegion> p_regions) {
	WGCommandBuffer *cmd = (WGCommandBuffer *)(p_cmd_buffer.id);
	WGBuffer *src = (WGBuffer *)(p_src_buffer.id);
	WGBuffer *dst = (WGBuffer *)(p_dst_buffer.id);
	ERR_FAIL_NULL(cmd);
	ERR_FAIL_NULL(src);
	ERR_FAIL_NULL(dst);

	// If the source buffer has a shadow map (CPU-side staging buffer), flush
	// the shadow map to the staging buffer's GPU handle first via the queue,
	// then use the command encoder to copy staging→dst.  We must NOT write
	// directly to dst via wgpuQueueWriteBuffer because writeBuffer calls are
	// NOT ordered relative to draw commands within the same submission — they
	// all take effect before any draw, so every canvas in the frame would see
	// the last-written value rather than the per-canvas value.  Using the
	// encoder copy preserves the staging→dst copy order relative to draws.
	if (src->shadow_map) {
		for (uint32_t i = 0; i < p_regions.size(); i++) {
			const BufferCopyRegion &region = p_regions[i];
			uint64_t size = (region.size + 3) & ~3ULL;
			wgpuQueueWriteBuffer(queue, src->handle, region.src_offset, src->shadow_map + region.src_offset, size);
		}
		// The specific regions have been flushed above. Clear map_dirty so the
		// subsequent buffer_unmap() doesn't redundantly flush the entire buffer.
		src->map_dirty = false;
		// Fall through to encoder copy below.
	}

	cmd->end_active_encoder();

	for (uint32_t i = 0; i < p_regions.size(); i++) {
		const BufferCopyRegion &region = p_regions[i];
		uint64_t size = (region.size + 3) & ~3ULL;
		wgpuCommandEncoderCopyBufferToBuffer(cmd->encoder, src->handle, region.src_offset, dst->handle, region.dst_offset, size);
	}
}

static _FORCE_INLINE_ uint32_t _texture_copy_origin_z(const WGTexture *p_texture, uint32_t p_layer, uint32_t p_offset_z) {
	// WebGPU folds a 3D texture's Z offset and a layered texture's array layer
	// into the same origin.z field. RenderingDevice keeps them separate.
	return p_texture->dimension == WGPUTextureDimension_3D ? p_offset_z : p_layer;
}

void RenderingDeviceDriverWebGPU::_unpack_r4g4b4a4_copy(WGCommandBuffer *p_cmd, WGTexture *p_src, WGTexture *p_dst, const TextureCopyRegion &p_region, const WGPUExtent3D &p_extent) {
	if (r4g4b4a4_unpack_pipeline == nullptr) {
		static const char *code =
				"@group(0) @binding(0) var src_tex: texture_3d<u32>;\n"
				"@group(0) @binding(1) var dst_tex: texture_storage_3d<rgba8unorm, write>;\n"
				"@compute @workgroup_size(4, 4, 4)\n"
				"fn main(@builtin(global_invocation_id) id: vec3<u32>) {\n"
				"  let dims = textureDimensions(dst_tex);\n"
				"  if (any(id >= dims)) { return; }\n"
				"  let v = textureLoad(src_tex, vec3<i32>(id), 0).r;\n"
				"  let c = vec4<f32>(\n"
				"    f32((v >> 12u) & 0xFu),\n"
				"    f32((v >> 8u) & 0xFu),\n"
				"    f32((v >> 4u) & 0xFu),\n"
				"    f32(v & 0xFu)\n"
				"  ) / 15.0;\n"
				"  textureStore(dst_tex, vec3<i32>(id), c);\n"
				"}\n";
		WGPUShaderSourceWGSL wgsl = {};
		wgsl.chain.sType = WGPUSType_ShaderSourceWGSL;
		wgsl.code = { code, WGPU_STRLEN };
		WGPUShaderModuleDescriptor md = {};
		md.nextInChain = &wgsl.chain;
		md.label = { "r4g4b4a4_unpack", WGPU_STRLEN };
		WGPUShaderModule module = wgpuDeviceCreateShaderModule(device, &md);
		ERR_FAIL_NULL(module);

		WGPUBindGroupLayoutEntry entries[2] = {};
		entries[0].binding = 0;
		entries[0].visibility = WGPUShaderStage_Compute;
		entries[0].texture.sampleType = WGPUTextureSampleType_Uint;
		entries[0].texture.viewDimension = WGPUTextureViewDimension_3D;
		entries[0].texture.multisampled = false;

		entries[1].binding = 1;
		entries[1].visibility = WGPUShaderStage_Compute;
		entries[1].storageTexture.access = WGPUStorageTextureAccess_WriteOnly;
		entries[1].storageTexture.format = WGPUTextureFormat_RGBA8Unorm;
		entries[1].storageTexture.viewDimension = WGPUTextureViewDimension_3D;

		WGPUBindGroupLayoutDescriptor bgl_desc = {};
		bgl_desc.entryCount = 2;
		bgl_desc.entries = entries;
		r4g4b4a4_unpack_bgl = wgpuDeviceCreateBindGroupLayout(device, &bgl_desc);

		WGPUPipelineLayoutDescriptor pl_desc = {};
		pl_desc.bindGroupLayoutCount = 1;
		pl_desc.bindGroupLayouts = &r4g4b4a4_unpack_bgl;
		WGPUPipelineLayout layout = wgpuDeviceCreatePipelineLayout(device, &pl_desc);

		WGPUComputePipelineDescriptor cp_desc = {};
		cp_desc.label = { "r4g4b4a4_unpack", WGPU_STRLEN };
		cp_desc.layout = layout;
		cp_desc.compute.module = module;
		cp_desc.compute.entryPoint = { "main", WGPU_STRLEN };
		r4g4b4a4_unpack_pipeline = wgpuDeviceCreateComputePipeline(device, &cp_desc);

		wgpuPipelineLayoutRelease(layout);
		wgpuShaderModuleRelease(module);
		ERR_FAIL_NULL(r4g4b4a4_unpack_pipeline);
	}

	WGPUTextureViewDescriptor src_vd = {};
	src_vd.format = p_src->format;
	src_vd.dimension = WGPUTextureViewDimension_3D;
	src_vd.baseMipLevel = p_region.src_subresources.mipmap;
	src_vd.mipLevelCount = 1;
	src_vd.baseArrayLayer = 0;
	src_vd.arrayLayerCount = 1;
	src_vd.aspect = WGPUTextureAspect_All;
	WGPUTextureView src_view = wgpuTextureCreateView(p_src->gpu_handle(), &src_vd);

	WGPUTextureViewDescriptor dst_vd = {};
	dst_vd.format = p_dst->format;
	dst_vd.dimension = WGPUTextureViewDimension_3D;
	dst_vd.baseMipLevel = p_region.dst_subresources.mipmap;
	dst_vd.mipLevelCount = 1;
	dst_vd.baseArrayLayer = 0;
	dst_vd.arrayLayerCount = 1;
	dst_vd.aspect = WGPUTextureAspect_All;
	WGPUTextureView dst_view = wgpuTextureCreateView(p_dst->gpu_handle(), &dst_vd);

	if (src_view && dst_view) {
		WGPUBindGroupEntry bg_entries[2] = {};
		bg_entries[0].binding = 0;
		bg_entries[0].textureView = src_view;
		bg_entries[1].binding = 1;
		bg_entries[1].textureView = dst_view;

		WGPUBindGroupDescriptor bg_desc = {};
		bg_desc.layout = r4g4b4a4_unpack_bgl;
		bg_desc.entryCount = 2;
		bg_desc.entries = bg_entries;
		WGPUBindGroup bg = wgpuDeviceCreateBindGroup(device, &bg_desc);
		if (bg) {
			p_cmd->invalidate_bind_groups();
			WGPUComputePassDescriptor pass_desc = {};
			WGPUComputePassEncoder pass = wgpuCommandEncoderBeginComputePass(p_cmd->encoder, &pass_desc);
			wgpuComputePassEncoderSetPipeline(pass, r4g4b4a4_unpack_pipeline);
			wgpuComputePassEncoderSetBindGroup(pass, 0, bg, 0, nullptr);
			wgpuComputePassEncoderDispatchWorkgroups(pass, (p_extent.width + 3u) / 4u, (p_extent.height + 3u) / 4u, (p_extent.depthOrArrayLayers + 3u) / 4u);
			wgpuComputePassEncoderEnd(pass);
			wgpuComputePassEncoderRelease(pass);
			wgpuBindGroupRelease(bg);
		}
	}

	if (src_view) {
		wgpuTextureViewRelease(src_view);
	}
	if (dst_view) {
		wgpuTextureViewRelease(dst_view);
	}
}

void RenderingDeviceDriverWebGPU::command_copy_texture(CommandBufferID p_cmd_buffer, TextureID p_src_texture, TextureLayout p_src_texture_layout, TextureID p_dst_texture, TextureLayout p_dst_texture_layout, VectorView<TextureCopyRegion> p_regions) {
	WGCommandBuffer *cmd = (WGCommandBuffer *)(p_cmd_buffer.id);
	WGTexture *src = (WGTexture *)(p_src_texture.id);
	WGTexture *dst = (WGTexture *)(p_dst_texture.id);
	ERR_FAIL_NULL(cmd);
	ERR_FAIL_NULL(src);
	ERR_FAIL_NULL(dst);

	cmd->end_active_encoder();

	for (uint32_t i = 0; i < p_regions.size(); i++) {
		const TextureCopyRegion &region = p_regions[i];

		WGPUTexelCopyTextureInfo src_copy = {};
		src_copy.texture = src->gpu_handle();
		src_copy.mipLevel = region.src_subresources.mipmap;
		src_copy.origin = { (uint32_t)region.src_offset.x, (uint32_t)region.src_offset.y,
			_texture_copy_origin_z(src, region.src_subresources.base_layer, (uint32_t)region.src_offset.z) };
		src_copy.aspect = WGPUTextureAspect_All;

		WGPUTexelCopyTextureInfo dst_copy = {};
		dst_copy.texture = dst->gpu_handle();
		dst_copy.mipLevel = region.dst_subresources.mipmap;
		dst_copy.origin = { (uint32_t)region.dst_offset.x, (uint32_t)region.dst_offset.y,
			_texture_copy_origin_z(dst, region.dst_subresources.base_layer, (uint32_t)region.dst_offset.z) };
		dst_copy.aspect = WGPUTextureAspect_All;

		const uint32_t copy_depth = (src->dimension == WGPUTextureDimension_3D)
				? (uint32_t)region.size.z
				: MAX(1u, region.src_subresources.layer_count);
		WGPUExtent3D extent = { (uint32_t)region.size.x, (uint32_t)region.size.y, copy_depth };

		if (src->format == dst->format) {
			wgpuCommandEncoderCopyTextureToTexture(cmd->encoder, &src_copy, &dst_copy, &extent);
		} else if ((src->format == WGPUTextureFormat_R32Uint || src->format == WGPUTextureFormat_R16Uint) &&
				dst->rd_format == DATA_FORMAT_R4G4B4A4_UNORM_PACK16 &&
				dst->format == WGPUTextureFormat_RGBA8Unorm &&
				src->dimension == WGPUTextureDimension_3D && dst->dimension == WGPUTextureDimension_3D) {
			_unpack_r4g4b4a4_copy(cmd, src, dst, region, extent);
		} else {
			// Cross-format bit-reinterpreting copy (e.g. R32Uint -> RGB9E5Ufloat):
			// WebGPU rejects CopyTextureToTexture between different formats, so copy
			// raw bytes through a reusable GPU scratch buffer.
			const uint32_t src_bpp = wgpu_format_pixel_size(src->format);
			const uint32_t dst_bpp = wgpu_format_pixel_size(dst->format);
			if (src_bpp > 0 && src_bpp == dst_bpp) {
				const uint32_t bytes_per_row = ((extent.width * src_bpp + 255u) / 256u) * 256u;
				const uint64_t needed_size = (uint64_t)bytes_per_row * extent.height * extent.depthOrArrayLayers;
				if (!reinterpret_copy_buffer || reinterpret_copy_buffer_size < needed_size) {
					if (reinterpret_copy_buffer) {
						// Earlier copies in this command encoder may still reference it.
						wgpuBufferRelease(reinterpret_copy_buffer);
					}
					WGPUBufferDescriptor bd = {};
					bd.label = { "reinterpret_copy_buffer", WGPU_STRLEN };
					bd.usage = WGPUBufferUsage_CopySrc | WGPUBufferUsage_CopyDst;
					bd.size = needed_size;
					reinterpret_copy_buffer = wgpuDeviceCreateBuffer(device, &bd);
					reinterpret_copy_buffer_size = reinterpret_copy_buffer ? needed_size : 0;
				}
				ERR_CONTINUE_MSG(!reinterpret_copy_buffer, "WebGPU: failed to allocate scratch buffer for cross-format texture copy.");

				WGPUTexelCopyBufferInfo buf_info = {};
				buf_info.buffer = reinterpret_copy_buffer;
				buf_info.layout.offset = 0;
				buf_info.layout.bytesPerRow = bytes_per_row;
				buf_info.layout.rowsPerImage = extent.height;
				wgpuCommandEncoderCopyTextureToBuffer(cmd->encoder, &src_copy, &buf_info, &extent);
				wgpuCommandEncoderCopyBufferToTexture(cmd->encoder, &buf_info, &dst_copy, &extent);
			} else {
				ERR_PRINT(vformat("WebGPU: command_copy_texture cannot copy between incompatible formats %d and %d.", (int)src->format, (int)dst->format));
			}
		}
	}
}

void RenderingDeviceDriverWebGPU::command_resolve_texture(CommandBufferID p_cmd_buffer, TextureID p_src_texture, TextureLayout p_src_texture_layout, uint32_t p_src_layer, uint32_t p_src_mipmap, TextureID p_dst_texture, TextureLayout p_dst_texture_layout, uint32_t p_dst_layer, uint32_t p_dst_mipmap) {
	// WebGPU has no resolve command: resolving happens when a render pass ends
	// with a resolveTarget. An empty pass that loads the multisampled texture
	// and resolves it does the same as vkCmdResolveImage.
	WGCommandBuffer *cmd = (WGCommandBuffer *)(p_cmd_buffer.id);
	WGTexture *src = (WGTexture *)(p_src_texture.id);
	WGTexture *dst = (WGTexture *)(p_dst_texture.id);
	ERR_FAIL_NULL(cmd);
	ERR_FAIL_NULL(src);
	ERR_FAIL_NULL(dst);
	ERR_FAIL_COND_MSG(_is_depth_format(src->format), "WebGPU cannot resolve depth/stencil textures.");
	ERR_FAIL_COND_MSG(src->format != dst->format, "WebGPU resolve needs the source and destination to share one format.");

	cmd->end_active_encoder();

	WGPUTextureViewDescriptor view_desc = {};
	view_desc.format = src->format;
	view_desc.dimension = WGPUTextureViewDimension_2D;
	view_desc.mipLevelCount = 1;
	view_desc.arrayLayerCount = 1;
	view_desc.aspect = WGPUTextureAspect_All;

	view_desc.baseMipLevel = p_src_mipmap;
	view_desc.baseArrayLayer = p_src_layer;
	WGPUTextureView src_view = wgpuTextureCreateView(src->gpu_handle(), &view_desc);

	// A resolve target must be a render attachment. RenderingDevice only asks
	// the destination for TEXTURE_USAGE_CAN_COPY_TO_BIT, so resolve into a
	// temporary texture and copy when the destination cannot be one.
	const bool direct = (dst->usage & WGPUTextureUsage_RenderAttachment) != 0;
	WGPUTexture temp = nullptr;
	WGPUTextureView dst_view = nullptr;
	if (direct) {
		view_desc.baseMipLevel = p_dst_mipmap;
		view_desc.baseArrayLayer = p_dst_layer;
		dst_view = wgpuTextureCreateView(dst->gpu_handle(), &view_desc);
	} else {
		WGPUTextureDescriptor temp_desc = {};
		temp_desc.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_CopySrc;
		temp_desc.dimension = WGPUTextureDimension_2D;
		temp_desc.size = { src->width, src->height, 1 };
		temp_desc.format = src->format;
		temp_desc.mipLevelCount = 1;
		temp_desc.sampleCount = 1;
		temp = wgpuDeviceCreateTexture(device, &temp_desc);
		dst_view = wgpuTextureCreateView(temp, nullptr);
	}

	WGPURenderPassColorAttachment color_att = {};
	color_att.view = src_view;
	color_att.resolveTarget = dst_view;
	color_att.depthSlice = WGPU_DEPTH_SLICE_UNDEFINED;
	color_att.loadOp = WGPULoadOp_Load;
	color_att.storeOp = WGPUStoreOp_Store;

	WGPURenderPassDescriptor rp_desc = {};
	rp_desc.colorAttachmentCount = 1;
	rp_desc.colorAttachments = &color_att;

	WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(cmd->encoder, &rp_desc);
	wgpuRenderPassEncoderEnd(pass);
	wgpuRenderPassEncoderRelease(pass);
	wgpuTextureViewRelease(src_view);
	wgpuTextureViewRelease(dst_view);

	if (!direct) {
		WGPUTexelCopyTextureInfo temp_copy = {};
		temp_copy.texture = temp;
		temp_copy.aspect = WGPUTextureAspect_All;
		WGPUTexelCopyTextureInfo dst_copy = {};
		dst_copy.texture = dst->gpu_handle();
		dst_copy.mipLevel = p_dst_mipmap;
		dst_copy.origin = { 0, 0, _texture_copy_origin_z(dst, p_dst_layer, 0) };
		dst_copy.aspect = WGPUTextureAspect_All;
		const WGPUExtent3D extent = { MIN(src->width, MAX(1u, dst->width >> p_dst_mipmap)), MIN(src->height, MAX(1u, dst->height >> p_dst_mipmap)), 1 };
		wgpuCommandEncoderCopyTextureToTexture(cmd->encoder, &temp_copy, &dst_copy, &extent);
		// The encoder keeps the texture alive until the commands finish.
		wgpuTextureRelease(temp);
	}
}

// Return the byte size of a single texel for a given WGPUTextureFormat.
// Returns 0 for compressed or unknown formats.
static uint32_t _wgpu_format_byte_size(WGPUTextureFormat p_format) {
	switch (p_format) {
		case WGPUTextureFormat_R8Unorm:
		case WGPUTextureFormat_R8Snorm:
		case WGPUTextureFormat_R8Uint:
		case WGPUTextureFormat_R8Sint:
			return 1;
		case WGPUTextureFormat_R16Uint:
		case WGPUTextureFormat_R16Sint:
		case WGPUTextureFormat_R16Float:
		case WGPUTextureFormat_RG8Unorm:
		case WGPUTextureFormat_RG8Snorm:
		case WGPUTextureFormat_RG8Uint:
		case WGPUTextureFormat_RG8Sint:
			return 2;
		case WGPUTextureFormat_R32Float:
		case WGPUTextureFormat_R32Uint:
		case WGPUTextureFormat_R32Sint:
		case WGPUTextureFormat_RG16Uint:
		case WGPUTextureFormat_RG16Sint:
		case WGPUTextureFormat_RG16Float:
		case WGPUTextureFormat_RGBA8Unorm:
		case WGPUTextureFormat_RGBA8UnormSrgb:
		case WGPUTextureFormat_RGBA8Snorm:
		case WGPUTextureFormat_RGBA8Uint:
		case WGPUTextureFormat_RGBA8Sint:
		case WGPUTextureFormat_BGRA8Unorm:
		case WGPUTextureFormat_BGRA8UnormSrgb:
		case WGPUTextureFormat_RGB10A2Unorm:
		case WGPUTextureFormat_RG11B10Ufloat:
		case WGPUTextureFormat_RGB9E5Ufloat:
			return 4;
		case WGPUTextureFormat_RG32Float:
		case WGPUTextureFormat_RG32Uint:
		case WGPUTextureFormat_RG32Sint:
		case WGPUTextureFormat_RGBA16Uint:
		case WGPUTextureFormat_RGBA16Sint:
		case WGPUTextureFormat_RGBA16Float:
			return 8;
		case WGPUTextureFormat_RGBA32Float:
		case WGPUTextureFormat_RGBA32Uint:
		case WGPUTextureFormat_RGBA32Sint:
			return 16;
		default:
			return 0;
	}
}

// Encode a clear Color into the raw texel bytes for a given WGPUTextureFormat.
// r_texel must point to at least 16 bytes and be pre-zeroed.
static void _encode_clear_texel(WGPUTextureFormat p_format, const Color &p_color, uint8_t *r_texel) {
	switch (p_format) {
		// Float32 formats.
		case WGPUTextureFormat_R32Float: {
			float v = p_color.r;
			memcpy(r_texel, &v, 4);
		} break;
		case WGPUTextureFormat_RG32Float: {
			float v[2] = { p_color.r, p_color.g };
			memcpy(r_texel, v, 8);
		} break;
		case WGPUTextureFormat_RGBA32Float: {
			float v[4] = { p_color.r, p_color.g, p_color.b, p_color.a };
			memcpy(r_texel, v, 16);
		} break;

		// Uint32 formats.
		case WGPUTextureFormat_R32Uint: {
			uint32_t v = (uint32_t)p_color.r;
			memcpy(r_texel, &v, 4);
		} break;
		case WGPUTextureFormat_RG32Uint: {
			uint32_t v[2] = { (uint32_t)p_color.r, (uint32_t)p_color.g };
			memcpy(r_texel, v, 8);
		} break;
		case WGPUTextureFormat_RGBA32Uint: {
			uint32_t v[4] = { (uint32_t)p_color.r, (uint32_t)p_color.g, (uint32_t)p_color.b, (uint32_t)p_color.a };
			memcpy(r_texel, v, 16);
		} break;

		// Sint32 formats.
		case WGPUTextureFormat_R32Sint: {
			int32_t v = (int32_t)p_color.r;
			memcpy(r_texel, &v, 4);
		} break;
		case WGPUTextureFormat_RG32Sint: {
			int32_t v[2] = { (int32_t)p_color.r, (int32_t)p_color.g };
			memcpy(r_texel, v, 8);
		} break;
		case WGPUTextureFormat_RGBA32Sint: {
			int32_t v[4] = { (int32_t)p_color.r, (int32_t)p_color.g, (int32_t)p_color.b, (int32_t)p_color.a };
			memcpy(r_texel, v, 16);
		} break;

		// Unorm8 formats.
		case WGPUTextureFormat_R8Unorm: {
			r_texel[0] = (uint8_t)CLAMP(p_color.r * 255.0f, 0.0f, 255.0f);
		} break;
		case WGPUTextureFormat_RG8Unorm: {
			r_texel[0] = (uint8_t)CLAMP(p_color.r * 255.0f, 0.0f, 255.0f);
			r_texel[1] = (uint8_t)CLAMP(p_color.g * 255.0f, 0.0f, 255.0f);
		} break;
		case WGPUTextureFormat_RGBA8Unorm:
		case WGPUTextureFormat_RGBA8UnormSrgb: {
			r_texel[0] = (uint8_t)CLAMP(p_color.r * 255.0f, 0.0f, 255.0f);
			r_texel[1] = (uint8_t)CLAMP(p_color.g * 255.0f, 0.0f, 255.0f);
			r_texel[2] = (uint8_t)CLAMP(p_color.b * 255.0f, 0.0f, 255.0f);
			r_texel[3] = (uint8_t)CLAMP(p_color.a * 255.0f, 0.0f, 255.0f);
		} break;
		case WGPUTextureFormat_BGRA8Unorm:
		case WGPUTextureFormat_BGRA8UnormSrgb: {
			r_texel[0] = (uint8_t)CLAMP(p_color.b * 255.0f, 0.0f, 255.0f);
			r_texel[1] = (uint8_t)CLAMP(p_color.g * 255.0f, 0.0f, 255.0f);
			r_texel[2] = (uint8_t)CLAMP(p_color.r * 255.0f, 0.0f, 255.0f);
			r_texel[3] = (uint8_t)CLAMP(p_color.a * 255.0f, 0.0f, 255.0f);
		} break;

		// Float16 formats.
		case WGPUTextureFormat_R16Float: {
			uint16_t v = Math::make_half_float(p_color.r);
			memcpy(r_texel, &v, 2);
		} break;
		case WGPUTextureFormat_RG16Float: {
			uint16_t v[2] = { Math::make_half_float(p_color.r), Math::make_half_float(p_color.g) };
			memcpy(r_texel, v, 4);
		} break;
		case WGPUTextureFormat_RGBA16Float: {
			uint16_t v[4] = { Math::make_half_float(p_color.r), Math::make_half_float(p_color.g),
				Math::make_half_float(p_color.b), Math::make_half_float(p_color.a) };
			memcpy(r_texel, v, 8);
		} break;

		// Uint16 formats.
		case WGPUTextureFormat_R16Uint: {
			uint16_t v = (uint16_t)p_color.r;
			memcpy(r_texel, &v, 2);
		} break;
		case WGPUTextureFormat_RG16Uint: {
			uint16_t v[2] = { (uint16_t)p_color.r, (uint16_t)p_color.g };
			memcpy(r_texel, v, 4);
		} break;
		case WGPUTextureFormat_RGBA16Uint: {
			uint16_t v[4] = { (uint16_t)p_color.r, (uint16_t)p_color.g,
				(uint16_t)p_color.b, (uint16_t)p_color.a };
			memcpy(r_texel, v, 8);
		} break;

		default:
			// Zero-fill for unhandled formats (already zeroed).
			break;
	}
}

void RenderingDeviceDriverWebGPU::command_clear_color_texture(CommandBufferID p_cmd_buffer, TextureID p_texture, TextureLayout p_texture_layout, const Color &p_color, const TextureSubresourceRange &p_subresources) {
	WGCommandBuffer *cmd = (WGCommandBuffer *)(p_cmd_buffer.id);
	WGTexture *tex = (WGTexture *)(p_texture.id);
	ERR_FAIL_NULL(cmd);
	ERR_FAIL_NULL(tex);

	cmd->end_active_encoder();

	if (tex->usage & WGPUTextureUsage_RenderAttachment) {
		// Fast path: clear via a zero-draw render pass (requires RenderAttachment usage).
		for (uint32_t mip = p_subresources.base_mipmap; mip < p_subresources.base_mipmap + p_subresources.mipmap_count; mip++) {
			for (uint32_t layer = p_subresources.base_layer; layer < p_subresources.base_layer + p_subresources.layer_count; layer++) {
				// A single-subresource 2D texture's default view is exactly the
				// attachment view needed here. Reusing it avoids creating a short-lived
				// GPUTextureView on every clear (and the corresponding JavaScript GC
				// pressure in browser builds).
				const bool use_default_view = tex->handle != nullptr &&
						mip == 0 && layer == 0 &&
						tex->mipmaps == 1 && tex->layers == 1 &&
						tex->view_dimension == WGPUTextureViewDimension_2D;
				WGPUTextureView view = tex->default_view;
				if (!use_default_view) {
					WGPUTextureViewDescriptor view_desc = {};
					view_desc.format = tex->format;
					view_desc.dimension = WGPUTextureViewDimension_2D;
					view_desc.baseMipLevel = mip;
					view_desc.mipLevelCount = 1;
					view_desc.baseArrayLayer = layer;
					view_desc.arrayLayerCount = 1;
					view_desc.aspect = WGPUTextureAspect_All;
					view = wgpuTextureCreateView(tex->view_source, &view_desc);
				}

				WGPURenderPassColorAttachment color_att = {};
				color_att.view = view;
				color_att.depthSlice = WGPU_DEPTH_SLICE_UNDEFINED;
				color_att.loadOp = WGPULoadOp_Clear;
				color_att.storeOp = WGPUStoreOp_Store;
				color_att.clearValue = { p_color.r, p_color.g, p_color.b, p_color.a };

				WGPURenderPassDescriptor rp_desc = {};
				rp_desc.colorAttachmentCount = 1;
				rp_desc.colorAttachments = &color_att;

				WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(cmd->encoder, &rp_desc);
				wgpuRenderPassEncoderEnd(pass);
				wgpuRenderPassEncoderRelease(pass);
				if (!use_default_view) {
					wgpuTextureViewRelease(view);
				}
			}
		}
	} else {
		// Fallback for textures without RenderAttachment usage (e.g. storage-only
		// compute textures). Uses wgpuQueueWriteTexture to fill with the clear color.
		ERR_FAIL_COND_MSG(!(tex->usage & WGPUTextureUsage_CopyDst),
				"Cannot clear texture: texture has neither RenderAttachment nor CopyDst usage.");

		uint32_t bpp = _wgpu_format_byte_size(tex->format);
		ERR_FAIL_COND_MSG(bpp == 0,
				"Cannot clear texture via writeTexture: unsupported format.");

		bool is_zero = (p_color.r == 0.0f && p_color.g == 0.0f && p_color.b == 0.0f && p_color.a == 0.0f);

		if (is_zero) {
			// Record zero clears in command-buffer order via a reusable zero-initialized
			// GPU buffer so clears between passes (e.g. SDFGI cascade voxelization) do
			// not race ahead of earlier commands on the queue timeline.
			for (uint32_t mip = p_subresources.base_mipmap; mip < p_subresources.base_mipmap + p_subresources.mipmap_count; mip++) {
				const uint32_t w = MAX(1u, tex->width >> mip);
				const uint32_t h = MAX(1u, tex->height >> mip);
				const uint32_t bytes_per_row = ((w * bpp + 255u) / 256u) * 256u;
				const uint64_t slice_size = (uint64_t)bytes_per_row * h;
				if (!clear_zero_buffer || clear_zero_buffer_size < slice_size) {
					if (clear_zero_buffer) {
						wgpuBufferRelease(clear_zero_buffer);
					}
					WGPUBufferDescriptor bd = {};
					bd.label = { "clear_zero_buffer", WGPU_STRLEN };
					bd.usage = WGPUBufferUsage_CopySrc;
					bd.size = slice_size;
					clear_zero_buffer = wgpuDeviceCreateBuffer(device, &bd);
					clear_zero_buffer_size = clear_zero_buffer ? slice_size : 0;
				}
				ERR_FAIL_NULL_MSG(clear_zero_buffer, "WebGPU: failed to allocate zero buffer for texture clear.");

				WGPUTexelCopyBufferInfo src_buf = {};
				src_buf.buffer = clear_zero_buffer;
				src_buf.layout.offset = 0;
				src_buf.layout.bytesPerRow = bytes_per_row;
				src_buf.layout.rowsPerImage = h;

				WGPUTexelCopyTextureInfo dst = {};
				dst.texture = tex->gpu_handle();
				dst.mipLevel = mip;
				dst.aspect = WGPUTextureAspect_All;

				WGPUExtent3D extent = { w, h, 1 };
				if (tex->dimension == WGPUTextureDimension_3D) {
					const uint32_t d = MAX(1u, tex->depth >> mip);
					for (uint32_t z = 0; z < d; z++) {
						dst.origin = { 0, 0, z };
						wgpuCommandEncoderCopyBufferToTexture(cmd->encoder, &src_buf, &dst, &extent);
					}
				} else {
					for (uint32_t layer = p_subresources.base_layer; layer < p_subresources.base_layer + p_subresources.layer_count; layer++) {
						dst.origin = { 0, 0, layer };
						wgpuCommandEncoderCopyBufferToTexture(cmd->encoder, &src_buf, &dst, &extent);
					}
				}
			}
			WGPUTexture handle = tex->gpu_handle();
			if (rw_shadow_copy_map.has(handle)) {
				for (const RWShadowCopyTarget &target : rw_shadow_copy_map[handle]) {
					_copy_texture_to_rw_shadow(cmd, target.source, target.shadow);
				}
			}
		} else {
			// Encode one texel of the clear color.
			uint8_t texel[16] = {};
			_encode_clear_texel(tex->format, p_color, texel);

			for (uint32_t mip = p_subresources.base_mipmap; mip < p_subresources.base_mipmap + p_subresources.mipmap_count; mip++) {
				for (uint32_t layer = p_subresources.base_layer; layer < p_subresources.base_layer + p_subresources.layer_count; layer++) {
					uint32_t w = MAX(1u, tex->width >> mip);
					uint32_t h = MAX(1u, tex->height >> mip);
					uint32_t row_bytes = w * bpp;

					// Fill a CPU buffer with the clear texel pattern.
					Vector<uint8_t> data;
					data.resize(row_bytes * h);
					uint8_t *ptr = data.ptrw();

					for (uint32_t y = 0; y < h; y++) {
						for (uint32_t x = 0; x < w; x++) {
							memcpy(ptr + y * row_bytes + x * bpp, texel, bpp);
						}
					}

					WGPUTexelCopyTextureInfo dst = {};
					dst.texture = tex->gpu_handle();
					dst.mipLevel = mip;
					dst.origin = { 0, 0, layer };
					dst.aspect = WGPUTextureAspect_All;

					WGPUTexelCopyBufferLayout layout = {};
					layout.offset = 0;
					layout.bytesPerRow = row_bytes;
					layout.rowsPerImage = h;

					WGPUExtent3D extent = { w, h, 1 };
					if (tex->dimension == WGPUTextureDimension_3D) {
						const uint32_t d = MAX(1u, tex->depth >> mip);
						for (uint32_t z = 0; z < d; z++) {
							dst.origin = { 0, 0, z };
							wgpuQueueWriteTexture(queue, &dst, ptr, data.size(), &layout, &extent);
						}
					} else {
						wgpuQueueWriteTexture(queue, &dst, ptr, data.size(), &layout, &extent);
					}
				}
			}
		}
	}
}

void RenderingDeviceDriverWebGPU::command_clear_depth_stencil_texture(CommandBufferID p_cmd_buffer, TextureID p_texture, TextureLayout p_texture_layout, float p_depth, uint8_t p_stencil, const TextureSubresourceRange &p_subresources) {
	WGCommandBuffer *cmd = (WGCommandBuffer *)(p_cmd_buffer.id);
	WGTexture *tex = (WGTexture *)(p_texture.id);
	ERR_FAIL_NULL(cmd);
	ERR_FAIL_NULL(tex);

	cmd->end_active_encoder();

	bool has_depth = is_depth_format_wgpu(tex->format);
	bool has_stencil = has_stencil_wgpu(tex->format);

	for (uint32_t mip = p_subresources.base_mipmap; mip < p_subresources.base_mipmap + p_subresources.mipmap_count; mip++) {
		for (uint32_t layer = p_subresources.base_layer; layer < p_subresources.base_layer + p_subresources.layer_count; layer++) {
			WGPUTextureViewDescriptor view_desc = {};
			view_desc.format = tex->format;
			view_desc.dimension = WGPUTextureViewDimension_2D;
			view_desc.baseMipLevel = mip;
			view_desc.mipLevelCount = 1;
			view_desc.baseArrayLayer = layer;
			view_desc.arrayLayerCount = 1;
			view_desc.aspect = WGPUTextureAspect_All;

			WGPUTextureView view = wgpuTextureCreateView(tex->view_source, &view_desc);

			WGPURenderPassDepthStencilAttachment ds_att = {};
			ds_att.view = view;
			if (has_depth) {
				ds_att.depthLoadOp = WGPULoadOp_Clear;
				ds_att.depthStoreOp = WGPUStoreOp_Store;
				ds_att.depthClearValue = p_depth;
			} else {
				ds_att.depthLoadOp = WGPULoadOp_Undefined;
				ds_att.depthStoreOp = WGPUStoreOp_Undefined;
				ds_att.depthReadOnly = true;
			}
			if (has_stencil) {
				ds_att.stencilLoadOp = WGPULoadOp_Clear;
				ds_att.stencilStoreOp = WGPUStoreOp_Store;
				ds_att.stencilClearValue = p_stencil;
			} else {
				ds_att.stencilLoadOp = WGPULoadOp_Undefined;
				ds_att.stencilStoreOp = WGPUStoreOp_Undefined;
				ds_att.stencilReadOnly = true;
			}

			WGPURenderPassDescriptor rp_desc = {};
			rp_desc.depthStencilAttachment = &ds_att;

			WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(cmd->encoder, &rp_desc);
			wgpuRenderPassEncoderEnd(pass);
			wgpuRenderPassEncoderRelease(pass);
			wgpuTextureViewRelease(view);
		}
	}
}

void RenderingDeviceDriverWebGPU::command_copy_buffer_to_texture(CommandBufferID p_cmd_buffer, BufferID p_src_buffer, TextureID p_dst_texture, TextureLayout p_dst_texture_layout, VectorView<BufferTextureCopyRegion> p_regions) {
	WGCommandBuffer *cmd = (WGCommandBuffer *)(p_cmd_buffer.id);
	WGBuffer *src = (WGBuffer *)(p_src_buffer.id);
	WGTexture *dst = (WGTexture *)(p_dst_texture.id);
	ERR_FAIL_NULL(cmd);
	ERR_FAIL_NULL(src);
	ERR_FAIL_NULL(dst);

	cmd->end_active_encoder();

	// Compressed formats must pass a block-aligned copy extent. For mip levels
	// smaller than the block size (e.g. a 2x2 mip of a BC3 texture), the physical
	// size is the next block multiple, and WebGPU rejects non-multiple extents.
	uint32_t block_w = 1, block_h = 1;
	if (dst->rd_format != DATA_FORMAT_MAX) {
		get_compressed_image_format_block_dimensions(dst->rd_format, block_w, block_h);
	}

	// When the source buffer has a CPU shadow_map (WebGPU staging buffers),
	// use wgpuQueueWriteTexture to upload data directly from CPU memory
	// to the GPU texture. This bypasses the GPU staging buffer entirely,
	// avoiding the need to flush shadow_map → GPU buffer first.
	const bool use_write_texture = (src->shadow_map != nullptr);

	for (uint32_t i = 0; i < p_regions.size(); i++) {
		const BufferTextureCopyRegion &region = p_regions[i];

		uint32_t copy_w = (uint32_t)region.texture_region_size.x;
		uint32_t copy_h = (uint32_t)region.texture_region_size.y;
		if (block_w > 1 || block_h > 1) {
			copy_w = ((copy_w + block_w - 1) / block_w) * block_w;
			copy_h = ((copy_h + block_h - 1) / block_h) * block_h;
		}

		WGPUTexelCopyTextureInfo dst_copy = {};
		dst_copy.texture = dst->gpu_handle();
		dst_copy.mipLevel = region.texture_subresource.mipmap;
		dst_copy.origin = { (uint32_t)region.texture_offset.x, (uint32_t)region.texture_offset.y,
			_texture_copy_origin_z(dst, region.texture_subresource.layer, (uint32_t)region.texture_offset.z) };
		dst_copy.aspect = WGPUTextureAspect_All;

		WGPUExtent3D extent = { copy_w, copy_h, (uint32_t)region.texture_region_size.z };

		uint32_t aligned_bpr = ((region.row_pitch + 255) / 256) * 256; // 256-byte aligned.
		uint32_t rows_per_image = (block_h > 1) ? (copy_h / block_h) : copy_h;

		if (use_write_texture) {
			// Direct CPU→GPU upload via queue.writeTexture — no GPU staging buffer needed.
			WGPUTexelCopyBufferLayout layout = {};
			layout.offset = 0; // Data pointer already points to the right offset.
			layout.bytesPerRow = aligned_bpr;
			layout.rowsPerImage = rows_per_image;

			const uint8_t *data_ptr = src->shadow_map + region.buffer_offset;
			uint64_t data_size = (uint64_t)aligned_bpr * rows_per_image;

			// Convert 16-bit normalized integer uploads when the GPU texture uses the R16Float fallback.
			if (dst->format == WGPUTextureFormat_R16Float &&
					(dst->rd_format == DATA_FORMAT_R16_SNORM || dst->rd_format == DATA_FORMAT_R16_UNORM)) {
				LocalVector<uint8_t> converted;
				converted.resize(data_size);
				memcpy(converted.ptr(), data_ptr, data_size);
				const bool is_snorm = (dst->rd_format == DATA_FORMAT_R16_SNORM);
				for (uint32_t y = 0; y < rows_per_image; y++) {
					uint16_t *row = reinterpret_cast<uint16_t *>(converted.ptr() + (uint64_t)y * aligned_bpr);
					for (uint32_t x = 0; x < copy_w; x++) {
						float v = is_snorm
								? CLAMP(float(int16_t(row[x])) / 32767.0f, -1.0f, 1.0f)
								: float(row[x]) / 65535.0f;
						row[x] = Math::make_half_float(v);
					}
				}
				wgpuQueueWriteTexture(queue, &dst_copy, converted.ptr(), data_size, &layout, &extent);
			} else {
				wgpuQueueWriteTexture(queue, &dst_copy, data_ptr, data_size, &layout, &extent);
			}
		} else {
			// Standard path: copy from GPU buffer to texture.
			WGPUTexelCopyBufferInfo src_info = {};
			src_info.buffer = src->handle;
			src_info.layout.offset = region.buffer_offset;
			src_info.layout.bytesPerRow = aligned_bpr;
			src_info.layout.rowsPerImage = rows_per_image;

			wgpuCommandEncoderCopyBufferToTexture(cmd->encoder, &src_info, &dst_copy, &extent);
		}
	}

	// When we used the writeTexture path, data went directly from the shadow_map
	// to the GPU texture — the staging buffer's GPU-side copy was never involved.
	// Clear map_dirty so the subsequent buffer_unmap() is a no-op instead of
	// redundantly flushing the entire staging buffer (often 32MB) to the GPU.
	if (use_write_texture) {
		src->map_dirty = false;
	}

	// If the destination texture has read_write storage shadow copies,
	// replay the same writeTexture data to each shadow. This is more
	// reliable than texture-to-texture copy on Firefox/wgpu, which can
	// race with the preceding writeTexture on some implementations.
	WGPUTexture dst_handle = dst->gpu_handle();
	if (use_write_texture && rw_shadow_copy_map.has(dst_handle)) {
		const LocalVector<RWShadowCopyTarget> &targets = rw_shadow_copy_map[dst_handle];
		static int _shadow_write_log = 0;
		if (_shadow_write_log < 10) {
			WEBGPU_DIAG({ console.log('[SHADOW-WRITE] shadow_count=' + $0 + ' regions=' + $1); },
					(int)targets.size(), (int)p_regions.size());
			_shadow_write_log++;
		}
		for (const RWShadowCopyTarget &target : targets) {
			WGPUTexture shadow = target.shadow;
			for (uint32_t i = 0; i < p_regions.size(); i++) {
				const BufferTextureCopyRegion &region = p_regions[i];

				uint32_t s_copy_w = (uint32_t)region.texture_region_size.x;
				uint32_t s_copy_h = (uint32_t)region.texture_region_size.y;
				if (block_w > 1 || block_h > 1) {
					s_copy_w = ((s_copy_w + block_w - 1) / block_w) * block_w;
					s_copy_h = ((s_copy_h + block_h - 1) / block_h) * block_h;
				}

				WGPUTexelCopyTextureInfo shd_copy = {};
				shd_copy.texture = shadow;
				shd_copy.mipLevel = region.texture_subresource.mipmap;
				shd_copy.origin = { (uint32_t)region.texture_offset.x, (uint32_t)region.texture_offset.y,
					_texture_copy_origin_z(dst, region.texture_subresource.layer, (uint32_t)region.texture_offset.z) };
				shd_copy.aspect = WGPUTextureAspect_All;

				uint32_t s_aligned_bpr = ((region.row_pitch + 255) / 256) * 256;
				uint32_t s_rows = (block_h > 1) ? (s_copy_h / block_h) : s_copy_h;

				WGPUTexelCopyBufferLayout shd_layout = {};
				shd_layout.offset = 0;
				shd_layout.bytesPerRow = s_aligned_bpr;
				shd_layout.rowsPerImage = s_rows;

				const uint8_t *data_ptr = src->shadow_map + region.buffer_offset;
				uint64_t data_size = (uint64_t)s_aligned_bpr * s_rows;

				WGPUExtent3D shd_extent = { s_copy_w, s_copy_h, (uint32_t)region.texture_region_size.z };
				wgpuQueueWriteTexture(queue, &shd_copy, data_ptr, data_size, &shd_layout, &shd_extent);
			}
		}
	} else if (!use_write_texture && rw_shadow_copy_map.has(dst_handle)) {
		// GPU buffer path: record shadow copies on the same command encoder so
		// they execute after the preceding buffer-to-texture copy.
		const LocalVector<RWShadowCopyTarget> &targets = rw_shadow_copy_map[dst_handle];
		for (const RWShadowCopyTarget &target : targets) {
			WGPUTexture shadow = target.shadow;
			WGPUTexelCopyTextureInfo shd_src = {};
			shd_src.texture = dst_handle;
			shd_src.mipLevel = 0;
			shd_src.origin = { 0, 0, 0 };
			shd_src.aspect = WGPUTextureAspect_All;
			WGPUTexelCopyTextureInfo shd_dst = {};
			shd_dst.texture = shadow;
			shd_dst.mipLevel = 0;
			shd_dst.origin = { 0, 0, 0 };
			shd_dst.aspect = WGPUTextureAspect_All;
			WGPUExtent3D shd_extent = { dst->width, dst->height, dst->depth };
			wgpuCommandEncoderCopyTextureToTexture(cmd->encoder, &shd_src, &shd_dst, &shd_extent);
		}
	}
}

// Single-call multi-layer buffer→texture upload. The WGSL queue.writeTexture
// API supports `extent.depthOrArrayLayers > 1` for 2D-array textures, with
// consecutive layers laid out at `rowsPerImage * bytesPerRow` byte stride
// in the source buffer. The engine packs all N layers contiguously in the
// staging buffer, so we issue a single wgpuQueueWriteTexture covering
// [layer .. layer+N) instead of looping. Each wgpuQueueWriteTexture call
// crosses wasm→JS→WebGPU and incurs ~9-11 ms fixed overhead, so this saves
// (N-1) × ~10 ms during initial Texture2DArray uploads.
void RenderingDeviceDriverWebGPU::command_copy_buffer_to_texture_layered(CommandBufferID p_cmd_buffer, BufferID p_src_buffer, TextureID p_dst_texture, TextureLayout p_dst_texture_layout, const BufferTextureCopyRegion &p_base_region, uint32_t p_layer_count, uint64_t p_per_layer_byte_stride) {
	WGCommandBuffer *cmd = (WGCommandBuffer *)(p_cmd_buffer.id);
	WGBuffer *src = (WGBuffer *)(p_src_buffer.id);
	WGTexture *dst = (WGTexture *)(p_dst_texture.id);
	ERR_FAIL_NULL(cmd);
	ERR_FAIL_NULL(src);
	ERR_FAIL_NULL(dst);

	if (p_layer_count == 0) {
		return;
	}

	cmd->end_active_encoder();

	// Block-aligned copy extent (matches command_copy_buffer_to_texture).
	uint32_t block_w = 1, block_h = 1;
	if (dst->rd_format != DATA_FORMAT_MAX) {
		get_compressed_image_format_block_dimensions(dst->rd_format, block_w, block_h);
	}

	uint32_t copy_w = (uint32_t)p_base_region.texture_region_size.x;
	uint32_t copy_h = (uint32_t)p_base_region.texture_region_size.y;
	if (block_w > 1 || block_h > 1) {
		copy_w = ((copy_w + block_w - 1) / block_w) * block_w;
		copy_h = ((copy_h + block_h - 1) / block_h) * block_h;
	}

	WGPUTexelCopyTextureInfo dst_copy = {};
	dst_copy.texture = dst->gpu_handle();
	dst_copy.mipLevel = p_base_region.texture_subresource.mipmap;
	// .origin.z is the starting array layer; extent.depthOrArrayLayers covers N.
	dst_copy.origin = { (uint32_t)p_base_region.texture_offset.x, (uint32_t)p_base_region.texture_offset.y,
		_texture_copy_origin_z(dst, p_base_region.texture_subresource.layer, (uint32_t)p_base_region.texture_offset.z) };
	dst_copy.aspect = WGPUTextureAspect_All;

	WGPUExtent3D extent = { copy_w, copy_h, p_layer_count };

	uint32_t aligned_bpr = ((p_base_region.row_pitch + 255) / 256) * 256; // 256-byte aligned per WebGPU spec.
	uint32_t rows_per_image = (block_h > 1) ? (copy_h / block_h) : copy_h;

	// Sanity check: layer stride must match aligned_bpr * rows_per_image, else
	// consecutive layers in staging won't be at the offsets WebGPU expects.
	// _texture_initialize_layered packs with this exact stride.
	const uint64_t expected_stride = (uint64_t)aligned_bpr * rows_per_image;
	if (p_per_layer_byte_stride != expected_stride) {
		// Fall back to the per-layer default behavior — preserves correctness
		// at the cost of the optimization. Should not happen with our caller.
		for (uint32_t i = 0; i < p_layer_count; i++) {
			BufferTextureCopyRegion r = p_base_region;
			r.texture_subresource.layer += i;
			r.buffer_offset += i * p_per_layer_byte_stride;
			command_copy_buffer_to_texture(p_cmd_buffer, p_src_buffer, p_dst_texture, p_dst_texture_layout, r);
		}
		return;
	}

	const bool use_write_texture = (src->shadow_map != nullptr);

	if (use_write_texture) {
		// Direct CPU→GPU upload via queue.writeTexture covering all N layers.
		WGPUTexelCopyBufferLayout layout = {};
		layout.offset = 0;
		layout.bytesPerRow = aligned_bpr;
		layout.rowsPerImage = rows_per_image;

		const uint8_t *data_ptr = src->shadow_map + p_base_region.buffer_offset;
		uint64_t data_size = expected_stride * (uint64_t)p_layer_count;

		wgpuQueueWriteTexture(queue, &dst_copy, data_ptr, data_size, &layout, &extent);

		// Data went directly from shadow_map → GPU texture. Clear map_dirty so
		// buffer_unmap() doesn't redundantly flush the entire staging buffer.
		src->map_dirty = false;
	} else {
		// Standard path: GPU buffer → texture, single command covering N layers.
		WGPUTexelCopyBufferInfo src_info = {};
		src_info.buffer = src->handle;
		src_info.layout.offset = p_base_region.buffer_offset;
		src_info.layout.bytesPerRow = aligned_bpr;
		src_info.layout.rowsPerImage = rows_per_image;

		wgpuCommandEncoderCopyBufferToTexture(cmd->encoder, &src_info, &dst_copy, &extent);
	}
}

// Direct CPU->GPU multi-layer texture write. Mirrors the writeTexture branch
// of command_copy_buffer_to_texture_layered, but takes a CPU pointer directly
// instead of going through a transfer worker's GPU staging buffer + shadow_map.
//
// Save vs transfer-worker path on tier 1024 (75 layers, 300 MB total):
//   - 1x wgpuDeviceCreateBuffer(300 MB) eliminated (peak VRAM -300 MB)
//   - 1x command encoder begin/end eliminated
//   - 1x pipeline-barrier no-op eliminated
//   - The single multi-layer wgpuQueueWriteTexture is the same as before.
void RenderingDeviceDriverWebGPU::texture_initialize_direct_layered(TextureID p_dst_texture, TextureLayout p_dst_layout, const uint8_t *p_cpu_data, uint64_t p_total_size, uint32_t p_aligned_bpr, uint32_t p_rows_per_image, uint32_t p_width, uint32_t p_height, uint32_t p_layer_count, uint32_t p_base_layer, uint32_t p_mip_level) {
	WGTexture *dst = (WGTexture *)(p_dst_texture.id);
	ERR_FAIL_NULL(dst);
	ERR_FAIL_NULL(p_cpu_data);
	if (p_layer_count == 0 || p_total_size == 0) {
		return;
	}

	// Block-aligned copy extent (matches command_copy_buffer_to_texture).
	uint32_t block_w = 1, block_h = 1;
	if (dst->rd_format != DATA_FORMAT_MAX) {
		get_compressed_image_format_block_dimensions(dst->rd_format, block_w, block_h);
	}
	uint32_t copy_w = p_width;
	uint32_t copy_h = p_height;
	if (block_w > 1 || block_h > 1) {
		copy_w = ((copy_w + block_w - 1) / block_w) * block_w;
		copy_h = ((copy_h + block_h - 1) / block_h) * block_h;
	}

	WGPUTexelCopyTextureInfo dst_copy = {};
	dst_copy.texture = dst->gpu_handle();
	dst_copy.mipLevel = p_mip_level;
	dst_copy.origin = { 0, 0, p_base_layer };
	dst_copy.aspect = WGPUTextureAspect_All;

	WGPUExtent3D extent = { copy_w, copy_h, p_layer_count };

	WGPUTexelCopyBufferLayout layout = {};
	layout.offset = 0;
	layout.bytesPerRow = p_aligned_bpr;
	layout.rowsPerImage = p_rows_per_image;

	wgpuQueueWriteTexture(queue, &dst_copy, p_cpu_data, p_total_size, &layout, &extent);
}

void RenderingDeviceDriverWebGPU::command_copy_texture_to_buffer(CommandBufferID p_cmd_buffer, TextureID p_src_texture, TextureLayout p_src_texture_layout, BufferID p_dst_buffer, VectorView<BufferTextureCopyRegion> p_regions) {
	WGCommandBuffer *cmd = (WGCommandBuffer *)(p_cmd_buffer.id);
	WGTexture *src = (WGTexture *)(p_src_texture.id);
	WGBuffer *dst = (WGBuffer *)(p_dst_buffer.id);
	ERR_FAIL_NULL(cmd);
	ERR_FAIL_NULL(src);
	ERR_FAIL_NULL(dst);

	cmd->end_active_encoder();

	// Block-alignment: see command_copy_buffer_to_texture for the rationale.
	uint32_t block_w = 1, block_h = 1;
	if (src->rd_format != DATA_FORMAT_MAX) {
		get_compressed_image_format_block_dimensions(src->rd_format, block_w, block_h);
	}

	for (uint32_t i = 0; i < p_regions.size(); i++) {
		const BufferTextureCopyRegion &region = p_regions[i];

		uint32_t copy_w = (uint32_t)region.texture_region_size.x;
		uint32_t copy_h = (uint32_t)region.texture_region_size.y;
		if (block_w > 1 || block_h > 1) {
			copy_w = ((copy_w + block_w - 1) / block_w) * block_w;
			copy_h = ((copy_h + block_h - 1) / block_h) * block_h;
		}

		WGPUTexelCopyTextureInfo src_copy = {};
		src_copy.texture = src->gpu_handle();
		src_copy.mipLevel = region.texture_subresource.mipmap;
		src_copy.origin = { (uint32_t)region.texture_offset.x, (uint32_t)region.texture_offset.y,
			_texture_copy_origin_z(src, region.texture_subresource.layer, (uint32_t)region.texture_offset.z) };
		src_copy.aspect = WGPUTextureAspect_All;

		// WGPUTexelCopyBufferInfo combines the buffer handle + layout (Dawn API)
		// Use the actual GPU texture's pixel size for bytesPerRow — promoted
		// formats (R8→R32Float etc.) have a different bpp than the engine expects.
		uint32_t gpu_bpp = wgpu_format_pixel_size(src->format);
		uint32_t actual_row_bytes = copy_w * gpu_bpp;
		WGPUTexelCopyBufferInfo dst_info = {};
		dst_info.buffer = dst->handle;
		dst_info.layout.offset = region.buffer_offset;
		dst_info.layout.bytesPerRow = ((actual_row_bytes + 255) / 256) * 256;
		dst_info.layout.rowsPerImage = (block_h > 1) ? (copy_h / block_h) : copy_h;

		WGPUExtent3D extent = { copy_w, copy_h, (uint32_t)region.texture_region_size.z };

		wgpuCommandEncoderCopyTextureToBuffer(cmd->encoder, &src_copy, &dst_info, &extent);
	}
}

// =============================================================================
// PIPELINE
// =============================================================================

void RenderingDeviceDriverWebGPU::pipeline_free(PipelineID p_pipeline) {
	WGPipelineWrapper *pw = (WGPipelineWrapper *)(p_pipeline.id);
	ERR_FAIL_NULL(pw);
	delete pw->deferred;
	pw->deferred = nullptr;
	if (pw->type == WGPipelineWrapper::RENDER) {
		if (pw->render_handle) {
			wgpuRenderPipelineRelease(pw->render_handle);
		}
		if (pw->render_handle_u16) {
			wgpuRenderPipelineRelease(pw->render_handle_u16);
		}
	} else if (pw->type == WGPipelineWrapper::COMPUTE && pw->compute_handle) {
		wgpuComputePipelineRelease(pw->compute_handle);
	}
	// Release any specialized shader modules owned by this pipeline.
	for (int i = 0; i < 6; i++) {
		if (pw->specialized_modules[i]) {
			wgpuShaderModuleRelease(pw->specialized_modules[i]);
		}
	}
	if (pw->async_pending) {
		pw->freed = true; // _render_pipeline_created() deletes it.
		return;
	}
	delete pw;
}

void RenderingDeviceDriverWebGPU::command_bind_push_constants(CommandBufferID p_cmd_buffer, ShaderID p_shader, uint32_t p_first_index, VectorView<uint32_t> p_data) {
	WGCommandBuffer *cmd = (WGCommandBuffer *)(p_cmd_buffer.id);
	ERR_FAIL_NULL(cmd);

	uint32_t offset = p_first_index * sizeof(uint32_t);
	uint32_t size = p_data.size() * sizeof(uint32_t);
	ERR_FAIL_COND(offset + size > WGCommandBuffer::MAX_PUSH_CONSTANT_SIZE);

	memcpy(cmd->push_constant_data + offset, &p_data[0], size);
	cmd->push_constant_data_len = MAX(cmd->push_constant_data_len, offset + size);
	cmd->push_constants_dirty = true;
}

void RenderingDeviceDriverWebGPU::_flush_push_constants(WGCommandBuffer *p_cmd_buf, WGShader *p_shader) {
	if (!p_cmd_buf->push_constants_dirty || p_cmd_buf->push_constant_data_len == 0 || !p_shader) {
		perf.push_constant_skipped++;
		return;
	}
	if (p_shader->push_constant_bind_group == UINT32_MAX || !push_constant_bind_group) {
		p_cmd_buf->push_constants_dirty = false;
		perf.push_constant_skipped++;
		return; // Shader has no push constants.
	}

	perf.push_constant_writes++;

	// Write push constant data to CPU shadow buffer (batched GPU write at submit time).
	uint32_t aligned_size = (p_cmd_buf->push_constant_data_len + PUSH_CONSTANT_SLOT_ALIGNMENT - 1) & ~(PUSH_CONSTANT_SLOT_ALIGNMENT - 1);

	if (push_constant_ring_offset + aligned_size > PUSH_CONSTANT_RING_SIZE) {
		// Ring overflow: flush + submit to freeze all prior dispatches/draws' data, then reset.
		// This guarantees earlier work in the submitted command buffer sees correct push
		// constant values (wgpuQueueWriteBuffer is ordered-before submit).
		perf.ring_overflows++;

		// Remember which encoder type was active so we can restart the correct one.
		const bool was_render = (p_cmd_buf->render_encoder != nullptr);
		const bool was_compute = (p_cmd_buf->compute_encoder != nullptr);

		// 1. Flush any dirty shadow data.
		if (push_constant_shadow_dirty_start < push_constant_shadow_dirty_end) {
			wgpuQueueWriteBuffer(queue, push_constant_ring_buffer, push_constant_shadow_dirty_start,
					push_constant_shadow + push_constant_shadow_dirty_start,
					push_constant_shadow_dirty_end - push_constant_shadow_dirty_start);
			push_constant_shadow_dirty_start = UINT32_MAX;
			push_constant_shadow_dirty_end = 0;
		}

		// 2. End current pass (render or compute) before finishing encoder.
		if (p_cmd_buf->render_encoder) {
			wgpuRenderPassEncoderEnd(p_cmd_buf->render_encoder);
			wgpuRenderPassEncoderRelease(p_cmd_buf->render_encoder);
			p_cmd_buf->render_encoder = nullptr;
		}
		if (p_cmd_buf->compute_encoder) {
			wgpuComputePassEncoderEnd(p_cmd_buf->compute_encoder);
			wgpuComputePassEncoderRelease(p_cmd_buf->compute_encoder);
			p_cmd_buf->compute_encoder = nullptr;
		}

		// 3. Finish + submit the current command buffer (non-blocking).
		if (p_cmd_buf->encoder) {
			WGPUCommandBuffer finished = wgpuCommandEncoderFinish(p_cmd_buf->encoder, nullptr);
			if (finished) {
				wgpuQueueSubmit(queue, 1, &finished);
				wgpuCommandBufferRelease(finished);
			}
			wgpuCommandEncoderRelease(p_cmd_buf->encoder);
			p_cmd_buf->encoder = nullptr;
		}

		// 4. Reset ring offset — submitted data is frozen by queue ordering.
		push_constant_ring_offset = 0;

		// 5. Create fresh encoder.
		p_cmd_buf->encoder = wgpuDeviceCreateCommandEncoder(device, nullptr);

		if (was_compute) {
			// 6a. Restart compute pass and rebind state.
			WGPUComputePassDescriptor cp_desc = {};
			p_cmd_buf->compute_encoder = wgpuCommandEncoderBeginComputePass(p_cmd_buf->encoder, &cp_desc);
			p_cmd_buf->active_encoder = WGCommandBuffer::COMPUTE;

			// Rebind compute pipeline.
			WGPipelineWrapper *pw = p_cmd_buf->render_state.current_pipeline;
			if (pw) {
				wgpuComputePassEncoderSetPipeline(p_cmd_buf->compute_encoder, pw->compute_handle);
				if (pw->shader) {
					for (uint32_t gap_idx : pw->shader->gap_bind_group_indices) {
						wgpuComputePassEncoderSetBindGroup(p_cmd_buf->compute_encoder, gap_idx, empty_bind_group, 0, nullptr);
					}
				}
			}

			// Rebind all bind groups from saved state.
			for (uint32_t i = 0; i < WGCommandBuffer::MAX_BIND_GROUPS; i++) {
				const auto &bs = p_cmd_buf->last_bound_state[i];
				if (bs.group) {
					wgpuComputePassEncoderSetBindGroup(p_cmd_buf->compute_encoder, i, bs.group, bs.dynamic_offset_count, bs.dynamic_offsets);
				}
			}

			// Invalidate redundancy caches.
			for (uint32_t i = 0; i < WGCommandBuffer::MAX_BIND_GROUPS; i++) {
				p_cmd_buf->bound_bind_groups[i] = nullptr;
			}
		} else if (was_render) {
			// 6b. Restart render pass with LoadOp::Load to preserve framebuffer content.
			WGRenderPass *rp = p_cmd_buf->render_state.render_pass;
			WGFramebuffer *fb = p_cmd_buf->render_state.framebuffer;
			if (rp && fb) {
				const WGRenderPass::SubpassInfo &subpass = rp->subpasses[p_cmd_buf->render_state.current_subpass];

				LocalVector<WGPURenderPassColorAttachment> color_attachments;
				for (uint32_t i = 0; i < subpass.color_references.size(); i++) {
					const RDD::AttachmentReference &ref = subpass.color_references[i];
					WGPURenderPassColorAttachment att = {};
					att.depthSlice = WGPU_DEPTH_SLICE_UNDEFINED;

					if (ref.attachment == RDD::AttachmentReference::UNUSED) {
						att.view = nullptr;
						att.loadOp = WGPULoadOp_Load;
						att.storeOp = WGPUStoreOp_Discard;
						color_attachments.push_back(att);
						continue;
					}

					if (ref.attachment < fb->attachment_views.size()) {
						att.view = fb->attachment_views[ref.attachment];
					}
					if (i < subpass.resolve_references.size()) {
						const RDD::AttachmentReference &res_ref = subpass.resolve_references[i];
						if (res_ref.attachment != RDD::AttachmentReference::UNUSED &&
								res_ref.attachment < fb->attachment_views.size()) {
							att.resolveTarget = fb->attachment_views[res_ref.attachment];
						}
					}
					att.loadOp = WGPULoadOp_Load;
					att.storeOp = WGPUStoreOp_Store;
					color_attachments.push_back(att);
				}

				WGPURenderPassDepthStencilAttachment ds_att = {};
				WGPURenderPassDepthStencilAttachment *ds_att_ptr = nullptr;
				const RDD::AttachmentReference &ds_ref = subpass.depth_stencil_reference;
				if (ds_ref.attachment != RDD::AttachmentReference::UNUSED &&
						ds_ref.attachment < fb->attachment_views.size()) {
					ds_att.view = fb->attachment_views[ds_ref.attachment];
					if (ds_ref.attachment < rp->attachments.size()) {
						WGPUTextureFormat wgpu_fmt = _data_format_to_wgpu(rp->attachments[ds_ref.attachment].format);
						bool has_depth = is_depth_format_wgpu(wgpu_fmt);
						bool has_stencil = has_stencil_wgpu(wgpu_fmt);
						if (has_depth) {
							ds_att.depthLoadOp = WGPULoadOp_Load;
							ds_att.depthStoreOp = WGPUStoreOp_Store;
						} else {
							ds_att.depthLoadOp = WGPULoadOp_Undefined;
							ds_att.depthStoreOp = WGPUStoreOp_Undefined;
							ds_att.depthReadOnly = true;
						}
						if (has_stencil) {
							ds_att.stencilLoadOp = WGPULoadOp_Load;
							ds_att.stencilStoreOp = WGPUStoreOp_Store;
						} else {
							ds_att.stencilLoadOp = WGPULoadOp_Undefined;
							ds_att.stencilStoreOp = WGPUStoreOp_Undefined;
							ds_att.stencilReadOnly = true;
						}
					} else {
						ds_att.depthLoadOp = WGPULoadOp_Load;
						ds_att.depthStoreOp = WGPUStoreOp_Store;
						ds_att.depthClearValue = 1.0f;
						ds_att.stencilLoadOp = WGPULoadOp_Load;
						ds_att.stencilStoreOp = WGPUStoreOp_Store;
					}
					ds_att_ptr = &ds_att;
				}

				_add_empty_pass_target(color_attachments, ds_att_ptr != nullptr, fb);
				WGPURenderPassDescriptor pass_desc = {};
				pass_desc.colorAttachmentCount = color_attachments.size();
				pass_desc.colorAttachments = color_attachments.ptr();
				pass_desc.depthStencilAttachment = ds_att_ptr;

				p_cmd_buf->render_encoder = wgpuCommandEncoderBeginRenderPass(p_cmd_buf->encoder, &pass_desc);
				p_cmd_buf->active_encoder = WGCommandBuffer::RENDER;

				// Rebind render pipeline.
				WGPipelineWrapper *pw = p_cmd_buf->render_state.current_pipeline;
				if (pw) {
					wgpuRenderPassEncoderSetPipeline(p_cmd_buf->render_encoder, pw->render_handle);
					wgpuRenderPassEncoderSetStencilReference(p_cmd_buf->render_encoder, pw->stencil_reference);
					if (pw->shader) {
						for (uint32_t gap_idx : pw->shader->gap_bind_group_indices) {
							wgpuRenderPassEncoderSetBindGroup(p_cmd_buf->render_encoder, gap_idx, empty_bind_group, 0, nullptr);
						}
					}
				}

				// Rebind all bind groups from saved state.
				for (uint32_t i = 0; i < WGCommandBuffer::MAX_BIND_GROUPS; i++) {
					const auto &bs = p_cmd_buf->last_bound_state[i];
					if (bs.group) {
						wgpuRenderPassEncoderSetBindGroup(p_cmd_buf->render_encoder, i, bs.group, bs.dynamic_offset_count, bs.dynamic_offsets);
					}
				}

				// Rebind vertex buffers.
				for (uint32_t i = 0; i < WGCommandBuffer::RenderState::MAX_VERTEX_BINDINGS; i++) {
					if (p_cmd_buf->render_state.current_vertex_buffers[i]) {
						wgpuRenderPassEncoderSetVertexBuffer(p_cmd_buf->render_encoder, i,
								p_cmd_buf->render_state.current_vertex_buffers[i],
								p_cmd_buf->render_state.current_vertex_offsets[i], WGPU_WHOLE_SIZE);
					}
				}

				// Rebind index buffer.
				if (p_cmd_buf->render_state.current_index_buffer) {
					wgpuRenderPassEncoderSetIndexBuffer(p_cmd_buf->render_encoder,
							p_cmd_buf->render_state.current_index_buffer,
							p_cmd_buf->render_state.current_index_format,
							p_cmd_buf->render_state.current_index_offset, WGPU_WHOLE_SIZE);
				}

				// Invalidate redundancy caches (state was just rebound fresh).
				for (uint32_t i = 0; i < WGCommandBuffer::MAX_BIND_GROUPS; i++) {
					p_cmd_buf->bound_bind_groups[i] = nullptr;
				}
			}
		}
	}

	memcpy(push_constant_shadow + push_constant_ring_offset, p_cmd_buf->push_constant_data, p_cmd_buf->push_constant_data_len);

	// Track dirty range for batched flush.
	if (push_constant_ring_offset < push_constant_shadow_dirty_start) {
		push_constant_shadow_dirty_start = push_constant_ring_offset;
	}
	uint32_t end = push_constant_ring_offset + aligned_size;
	if (end > push_constant_shadow_dirty_end) {
		push_constant_shadow_dirty_end = end;
	}

	uint32_t dynamic_offset = push_constant_ring_offset;

	// Choose which bind group to rebind at the PC group:
	// - If the shader has a merged layout (material + PC) AND the material uniform set
	//   was previously bound, use that combined bind group.
	// - Otherwise, fall back to the universal PC-only bind group.
	WGPUBindGroup pc_bind_group_to_use;
	bool use_merged = (p_shader->merged_pc_group_layout && p_cmd_buf->current_pc_bind_group != nullptr);
	if (use_merged) {
		pc_bind_group_to_use = p_cmd_buf->current_pc_bind_group;
	} else {
		pc_bind_group_to_use = push_constant_bind_group;
	}

	// Task 7.5: If the merged PC group also contains material dynamic-offset UBOs,
	// we need to preserve those offsets while patching in the new PC ring offset.
	// command_bind_*_uniform_sets saved the material offsets in
	// pc_group_material_dyn_offsets[] in binding order; the PC ring's own dynamic
	// offset is appended last (the PC ring binding is always the highest binding
	// in the merged group — see rendering_shader_container_webgpu.cpp).
	uint32_t dyn_offsets[WGCommandBuffer::MAX_PC_GROUP_MATERIAL_DYN + 1];
	uint32_t num_dyn_offsets;
	if (use_merged && p_cmd_buf->pc_group_material_dyn_count > 0) {
		uint32_t mat_count = p_cmd_buf->pc_group_material_dyn_count;
		if (mat_count > WGCommandBuffer::MAX_PC_GROUP_MATERIAL_DYN) {
			mat_count = WGCommandBuffer::MAX_PC_GROUP_MATERIAL_DYN;
		}
		for (uint32_t j = 0; j < mat_count; j++) {
			dyn_offsets[j] = p_cmd_buf->pc_group_material_dyn_offsets[j];
		}
		dyn_offsets[mat_count] = dynamic_offset;
		num_dyn_offsets = mat_count + 1;
	} else {
		dyn_offsets[0] = dynamic_offset;
		num_dyn_offsets = 1;
	}

	// Bind the push constant ring buffer bind group with the assembled dynamic offsets.
	if (p_cmd_buf->render_encoder) {
		wgpuRenderPassEncoderSetBindGroup(p_cmd_buf->render_encoder, p_shader->push_constant_bind_group, pc_bind_group_to_use, num_dyn_offsets, dyn_offsets);
	} else if (p_cmd_buf->compute_encoder) {
		wgpuComputePassEncoderSetBindGroup(p_cmd_buf->compute_encoder, p_shader->push_constant_bind_group, pc_bind_group_to_use, num_dyn_offsets, dyn_offsets);
	}

	p_cmd_buf->last_flushed_pc_offset = push_constant_ring_offset;
	push_constant_ring_offset += aligned_size;
	p_cmd_buf->push_constants_dirty = false;
}

bool RenderingDeviceDriverWebGPU::pipeline_cache_create(const Vector<uint8_t> &p_data) {
	return true; // No-op.
}

void RenderingDeviceDriverWebGPU::pipeline_cache_free() {
	// No-op.
}

size_t RenderingDeviceDriverWebGPU::pipeline_cache_query_size() {
	// We don't implement a pipeline cache, but must return non-zero so
	// RenderingDevice::update_pipeline_cache() doesn't emit an error every frame.
	return 1;
}

Vector<uint8_t> RenderingDeviceDriverWebGPU::pipeline_cache_serialize() {
	return Vector<uint8_t>();
}

// =============================================================================
// RENDERING
// =============================================================================

RDD::RenderPassID RenderingDeviceDriverWebGPU::render_pass_create(VectorView<Attachment> p_attachments, VectorView<Subpass> p_subpasses, VectorView<SubpassDependency> p_subpass_dependencies, uint32_t p_view_count, AttachmentReference p_fragment_density_map_attachment) {
	WGRenderPass *rp = new WGRenderPass();
	rp->view_count = p_view_count;

	for (uint32_t i = 0; i < p_attachments.size(); i++) {
		rp->attachments.push_back(p_attachments[i]);
	}

	for (uint32_t i = 0; i < p_subpasses.size(); i++) {
		WGRenderPass::SubpassInfo sp;
		sp.color_references = p_subpasses[i].color_references;
		sp.input_references = p_subpasses[i].input_references;
		sp.depth_stencil_reference = p_subpasses[i].depth_stencil_reference;
		sp.resolve_references = p_subpasses[i].resolve_references;
		rp->subpasses.push_back(sp);
	}

	return RenderPassID(rp);
}

void RenderingDeviceDriverWebGPU::render_pass_free(RenderPassID p_render_pass) {
	WGRenderPass *rp = (WGRenderPass *)(p_render_pass.id);
	delete rp;
}

void RenderingDeviceDriverWebGPU::command_begin_render_pass(CommandBufferID p_cmd_buffer, RenderPassID p_render_pass, FramebufferID p_framebuffer, CommandBufferType p_cmd_buffer_type, const Rect2i &p_rect, VectorView<RenderPassClearValue> p_clear_values) {
	WGCommandBuffer *cmd = (WGCommandBuffer *)(p_cmd_buffer.id);
	WGRenderPass *rp = (WGRenderPass *)(p_render_pass.id);
	WGFramebuffer *fb = (WGFramebuffer *)(p_framebuffer.id);
	ERR_FAIL_NULL(cmd);
	ERR_FAIL_NULL(rp);
	ERR_FAIL_NULL(fb);
	_refresh_depth_float_copies(cmd, _subpass_depth_texture(rp, fb, 0));

	perf.render_passes++;

	// End any active encoder.
	cmd->end_active_encoder();

	// Invalidate bind group state tracking (new encoder = clean state).
	cmd->invalidate_bind_groups();

	// Store render state.
	cmd->render_state.render_pass = rp;
	cmd->render_state.framebuffer = fb;
	cmd->render_state.current_subpass = 0;
	cmd->render_state.render_area_x = MAX(p_rect.position.x, 0);
	cmd->render_state.render_area_y = MAX(p_rect.position.y, 0);
	cmd->render_state.render_area_width = p_rect.size.x > 0 ? (uint32_t)p_rect.size.x : fb->width;
	cmd->render_state.render_area_height = p_rect.size.y > 0 ? (uint32_t)p_rect.size.y : fb->height;

	ERR_FAIL_COND(rp->subpasses.size() == 0);
	const WGRenderPass::SubpassInfo &subpass = rp->subpasses[0];

	// Track ONLY subpass-referenced attachments for intra-pass conflict detection.
	// Only textures in the actual render pass descriptor create sync scope constraints.
	cmd->render_state.reset_current_pass_attachments();
	for (uint32_t i = 0; i < subpass.color_references.size(); i++) {
		uint32_t att_idx = subpass.color_references[i].attachment;
		if (att_idx != RDD::AttachmentReference::UNUSED && att_idx < fb->attachments.size()) {
			WGTexture *tex = fb->attachments[att_idx];
			if (tex) {
				cmd->render_state.add_current_pass_attachment(tex->gpu_handle());
			}
		}
	}
	if (subpass.depth_stencil_reference.attachment != RDD::AttachmentReference::UNUSED &&
			subpass.depth_stencil_reference.attachment < fb->attachments.size()) {
		WGTexture *tex = fb->attachments[subpass.depth_stencil_reference.attachment];
		if (tex) {
			cmd->render_state.add_current_pass_attachment(tex->gpu_handle());
		}
	}

	// --- Helper lambdas for op mapping ---
	auto map_load_op = [](AttachmentLoadOp op) -> WGPULoadOp {
		switch (op) {
			case ATTACHMENT_LOAD_OP_LOAD: return WGPULoadOp_Load;
			case ATTACHMENT_LOAD_OP_CLEAR: return WGPULoadOp_Clear;
			default: return WGPULoadOp_Clear; // DONT_CARE → Clear (WebGPU has no DONT_CARE; Clear is safest)
		}
	};
	auto map_store_op = [](AttachmentStoreOp op) -> WGPUStoreOp {
		switch (op) {
			case ATTACHMENT_STORE_OP_STORE: return WGPUStoreOp_Store;
			default: return WGPUStoreOp_Discard; // DONT_CARE
		}
	};

	// --- Build color attachments ---
	// clear_values is indexed by attachment index, matching Vulkan/Godot convention.
	LocalVector<WGPURenderPassColorAttachment> color_attachments;
	for (uint32_t i = 0; i < subpass.color_references.size(); i++) {
		const RDD::AttachmentReference &ref = subpass.color_references[i];

		WGPURenderPassColorAttachment att = {};
		att.depthSlice = WGPU_DEPTH_SLICE_UNDEFINED;

		if (ref.attachment == RDD::AttachmentReference::UNUSED) {
			// Unused attachment slot: provide a dummy null entry.
			att.view = nullptr;
			att.loadOp = WGPULoadOp_Load;
			att.storeOp = WGPUStoreOp_Discard;
			color_attachments.push_back(att);
			continue;
		}

		// Attachment view from framebuffer.
		if (ref.attachment < fb->attachment_views.size()) {
			att.view = fb->attachment_views[ref.attachment];
		}

		// Resolve target (MSAA).
		if (i < subpass.resolve_references.size()) {
			const RDD::AttachmentReference &res_ref = subpass.resolve_references[i];
			if (res_ref.attachment != RDD::AttachmentReference::UNUSED &&
					res_ref.attachment < fb->attachment_views.size()) {
				att.resolveTarget = fb->attachment_views[res_ref.attachment];
			}
		}

		// Load/store ops and clear value from attachment description.
		if (ref.attachment < rp->attachments.size()) {
			const RDD::Attachment &attach_desc = rp->attachments[ref.attachment];
			att.loadOp = map_load_op(attach_desc.load_op);
			// WebGPU emulates Vulkan subpasses as separate render passes.
			// For the first subpass in a multi-subpass pass, force Store to
			// preserve MSAA data for subsequent subpasses (e.g. transparent pass).
			if (rp->subpasses.size() > 1) {
				att.storeOp = WGPUStoreOp_Store;
			} else {
				att.storeOp = map_store_op(attach_desc.store_op);
			}

			if (att.loadOp == WGPULoadOp_Clear && ref.attachment < p_clear_values.size()) {
				const Color &c = p_clear_values[ref.attachment].color;
				att.clearValue = { c.r, c.g, c.b, c.a };
			}

			// WebGPU swap chain textures have undefined content each frame.
			// Force LOAD→CLEAR so the alpha channel starts at 1.0 (opaque).
			if (rp->is_swap_chain_pass && att.loadOp == WGPULoadOp_Load) {
				att.loadOp = WGPULoadOp_Clear;
				att.clearValue = { 0.0, 0.0, 0.0, 1.0 };
			}
		} else {
			att.loadOp = WGPULoadOp_Load;
			att.storeOp = WGPUStoreOp_Store;
		}

		color_attachments.push_back(att);
	}

	// --- Build depth/stencil attachment ---
	WGPURenderPassDepthStencilAttachment ds_att = {};
	WGPURenderPassDepthStencilAttachment *ds_att_ptr = nullptr;

	const RDD::AttachmentReference &ds_ref = subpass.depth_stencil_reference;
	if (ds_ref.attachment != RDD::AttachmentReference::UNUSED &&
			ds_ref.attachment < fb->attachment_views.size()) {
		ds_att.view = fb->attachment_views[ds_ref.attachment];

		if (ds_ref.attachment < rp->attachments.size()) {
			const RDD::Attachment &attach_desc = rp->attachments[ds_ref.attachment];
			WGPUTextureFormat wgpu_fmt = _data_format_to_wgpu(attach_desc.format);
			bool has_depth = is_depth_format_wgpu(wgpu_fmt);
			bool has_stencil = has_stencil_wgpu(wgpu_fmt);

			if (has_depth) {
				ds_att.depthLoadOp = map_load_op(attach_desc.load_op);
				// Force Store for multi-subpass passes (see color attachment comment).
				if (rp->subpasses.size() > 1) {
					ds_att.depthStoreOp = WGPUStoreOp_Store;
				} else {
					ds_att.depthStoreOp = map_store_op(attach_desc.store_op);
				}
				cmd->render_state.depth_written = ds_att.depthLoadOp == WGPULoadOp_Clear;
				if (ds_att.depthLoadOp == WGPULoadOp_Clear && ds_ref.attachment < p_clear_values.size()) {
					ds_att.depthClearValue = p_clear_values[ds_ref.attachment].depth;
				} else {
					ds_att.depthClearValue = 1.0f;
				}
			} else {
				ds_att.depthLoadOp = WGPULoadOp_Undefined;
				ds_att.depthStoreOp = WGPUStoreOp_Undefined;
				ds_att.depthReadOnly = true;
			}

			if (has_stencil) {
				ds_att.stencilLoadOp = map_load_op(attach_desc.stencil_load_op);
				// Force Store for multi-subpass passes (see color attachment comment).
				if (rp->subpasses.size() > 1) {
					ds_att.stencilStoreOp = WGPUStoreOp_Store;
				} else {
					ds_att.stencilStoreOp = map_store_op(attach_desc.stencil_store_op);
				}
				if (ds_att.stencilLoadOp == WGPULoadOp_Clear && ds_ref.attachment < p_clear_values.size()) {
					ds_att.stencilClearValue = p_clear_values[ds_ref.attachment].stencil;
				}
			} else {
				ds_att.stencilLoadOp = WGPULoadOp_Undefined;
				ds_att.stencilStoreOp = WGPUStoreOp_Undefined;
				ds_att.stencilReadOnly = true;
			}
		} else {
			// Fallback: load and store everything.
			ds_att.depthLoadOp = WGPULoadOp_Load;
			ds_att.depthStoreOp = WGPUStoreOp_Store;
			ds_att.depthClearValue = 1.0f;
			ds_att.stencilLoadOp = WGPULoadOp_Load;
			ds_att.stencilStoreOp = WGPUStoreOp_Store;
		}
		ds_att_ptr = &ds_att;
	}

	// --- Begin render pass ---
	// --- Diagnostic: verify swap chain view maps to correct JS object ---
#ifdef WEBGPU_VERBOSE
	if (rp->is_swap_chain_pass && color_attachments.size() > 0) {
		static int _sc_view_log = 0;
		if (_sc_view_log < 5) {
			WGPUTextureView view = color_attachments[0].view;
			int load_op_int = (int)color_attachments[0].loadOp;
			int store_op_int = (int)color_attachments[0].storeOp;
			EM_ASM({
				var viewPtr = $0;
				var jsView = WebGPU.getJsObject(viewPtr);
				var viewType = jsView ? jsView.constructor.name : 'null';
				var viewLabel = jsView ? jsView.label : 'N/A';
				console.log('[SC-VIEW#' + $3 + '] viewPtr=' + viewPtr +
					' jsType=' + viewType +
					' label=' + viewLabel +
					' loadOp=' + $1 + ' storeOp=' + $2);
				// Check if the view's texture matches the canvas surface texture.
				var canvas = document.querySelector('#canvas');
				if (canvas) {
					var ctx = canvas.getContext('webgpu');
					if (ctx) {
						try {
							var surfTex = ctx.getCurrentTexture();
							var surfView = surfTex.createView();
							console.log('[SC-VIEW#' + $3 + '] surfaceTex=' + surfTex.width + 'x' + surfTex.height +
								' fmt=' + surfTex.format + ' usage=' + surfTex.usage);
						} catch (e) {
							console.log('[SC-VIEW#' + $3 + '] getCurrentTexture error: ' + e.message);
						}
					}
				}
			}, (int)(uintptr_t)view, load_op_int, store_op_int, _sc_view_log);
			_sc_view_log++;
		}
	}
#endif // WEBGPU_VERBOSE

	// Vulkan and D3D12 clear only the render area; a WebGPU clear covers the
	// whole attachment and would wipe what earlier passes drew beside it (the
	// rows of other 2D lights in the shadow texture, shadow atlas tiles).
	// Load instead and clear the area with a draw.
	AreaClear area_clear;
	LocalVector<WGPUTextureFormat> area_color_formats;
	WGPUTextureFormat area_ds_format = WGPUTextureFormat_Undefined;
	uint32_t area_samples = 1;
	const WGTexture *area_tex = fb->attachments.is_empty() ? nullptr : fb->attachments[0];
	if (area_tex && !rp->is_swap_chain_pass &&
			(p_rect.position.x > 0 || p_rect.position.y > 0 ||
					(p_rect.size.x > 0 && (uint32_t)p_rect.size.x < area_tex->width) ||
					(p_rect.size.y > 0 && (uint32_t)p_rect.size.y < area_tex->height))) {
		bool supported = color_attachments.size() <= 8;
		for (uint32_t i = 0; i < color_attachments.size() && supported; i++) {
			const RDD::AttachmentReference &ref = subpass.color_references[i];
			WGTexture *tex = ref.attachment < fb->attachments.size() ? fb->attachments[ref.attachment] : nullptr;
			supported = color_attachments[i].view != nullptr && tex != nullptr && !_is_integer_format(tex->format);
			if (supported) {
				area_color_formats.push_back(tex->format);
				area_samples = tex->sample_count;
			}
		}
		if (ds_att_ptr && supported) {
			WGTexture *tex = fb->attachments[ds_ref.attachment];
			supported = tex != nullptr;
			if (supported) {
				area_ds_format = tex->format;
				area_samples = tex->sample_count;
			}
		}
		if (supported) {
			for (uint32_t i = 0; i < color_attachments.size(); i++) {
				if (color_attachments[i].loadOp == WGPULoadOp_Clear) {
					area_clear.color_mask |= 1u << i;
					area_clear.colors[i] = color_attachments[i].clearValue;
					color_attachments[i].loadOp = WGPULoadOp_Load;
				}
			}
			if (ds_att_ptr && ds_att.depthLoadOp == WGPULoadOp_Clear) {
				area_clear.depth = true;
				area_clear.depth_value = ds_att.depthClearValue;
				ds_att.depthLoadOp = WGPULoadOp_Load;
			}
			if (ds_att_ptr && ds_att.stencilLoadOp == WGPULoadOp_Clear) {
				area_clear.stencil = true;
				area_clear.stencil_value = ds_att.stencilClearValue;
				ds_att.stencilLoadOp = WGPULoadOp_Load;
			}
		}
	}

	_add_empty_pass_target(color_attachments, ds_att_ptr != nullptr, fb);
	WGPURenderPassDescriptor pass_desc = {};
	pass_desc.colorAttachmentCount = color_attachments.size();
	pass_desc.colorAttachments = color_attachments.ptr();
	pass_desc.depthStencilAttachment = ds_att_ptr;

	cmd->render_encoder = wgpuCommandEncoderBeginRenderPass(cmd->encoder, &pass_desc);
	cmd->active_encoder = WGCommandBuffer::RENDER;
	if (area_clear.color_mask || area_clear.depth || area_clear.stencil) {
		_clear_render_area(cmd, area_color_formats, area_ds_format, area_samples,
				Rect2i(cmd->render_state.render_area_x, cmd->render_state.render_area_y, cmd->render_state.render_area_width, cmd->render_state.render_area_height), area_clear);
	}

	// Reset cached state — new render pass requires binding everything fresh.
	cmd->render_state.current_pipeline = nullptr;
	cmd->render_state.current_index_buffer = nullptr;
	cmd->render_state.current_index_offset = 0;
	memset(cmd->render_state.current_vertex_buffers, 0, sizeof(cmd->render_state.current_vertex_buffers));
	memset(cmd->render_state.current_vertex_offsets, 0, sizeof(cmd->render_state.current_vertex_offsets));
}

void RenderingDeviceDriverWebGPU::_clear_render_area(WGCommandBuffer *p_cmd, const LocalVector<WGPUTextureFormat> &p_color_formats, WGPUTextureFormat p_ds_format, uint32_t p_samples, const Rect2i &p_rect, const AreaClear &p_clear) {
	if (!area_clear_buffer) {
		WGPUBindGroupLayoutEntry e = {};
		e.binding = 0;
		e.visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
		e.buffer.type = WGPUBufferBindingType_Uniform;
		e.buffer.hasDynamicOffset = true;
		e.buffer.minBindingSize = AREA_CLEAR_DATA_SIZE;
		WGPUBindGroupLayoutDescriptor bgl_desc = {};
		bgl_desc.entryCount = 1;
		bgl_desc.entries = &e;
		area_clear_bgl = wgpuDeviceCreateBindGroupLayout(device, &bgl_desc);
		WGPUPipelineLayoutDescriptor pl_desc = {};
		pl_desc.bindGroupLayoutCount = 1;
		pl_desc.bindGroupLayouts = &area_clear_bgl;
		area_clear_layout = wgpuDeviceCreatePipelineLayout(device, &pl_desc);
		WGPUBufferDescriptor buf_desc = {};
		buf_desc.size = AREA_CLEAR_SLOT_SIZE * AREA_CLEAR_SLOTS;
		buf_desc.usage = WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst;
		area_clear_buffer = wgpuDeviceCreateBuffer(device, &buf_desc);
		WGPUBindGroupEntry be = {};
		be.binding = 0;
		be.buffer = area_clear_buffer;
		be.size = AREA_CLEAR_DATA_SIZE;
		WGPUBindGroupDescriptor bg_desc = {};
		bg_desc.layout = area_clear_bgl;
		bg_desc.entryCount = 1;
		bg_desc.entries = &be;
		area_clear_bind_group = wgpuDeviceCreateBindGroup(device, &bg_desc);
	}

	String key = vformat("%d/%d/%d/%d/%d", (int)p_samples, (int)p_ds_format, (int)p_clear.color_mask, (int)p_clear.depth, (int)p_clear.stencil);
	for (WGPUTextureFormat f : p_color_formats) {
		key += vformat("/%d", (int)f);
	}
	WGPURenderPipeline *found = area_clear_pipelines.getptr(key);
	WGPURenderPipeline pipeline = found ? *found : nullptr;
	if (!found) {
		String outputs;
		String writes;
		for (uint32_t i = 0; i < p_color_formats.size(); i++) {
			if (p_clear.color_mask & (1u << i)) {
				outputs += vformat("@location(%d) c%d: vec4f, ", i, i);
				writes += vformat("o.c%d = u.c[%d]; ", i, i);
			}
		}
		String code = "struct U { c: array<vec4f, 8>, z: vec4f }\n"
					  "@group(0) @binding(0) var<uniform> u: U;\n"
					  "@vertex fn vs(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f {\n"
					  "  let p = vec2f(f32((i << 1u) & 2u), f32(i & 2u)) * 2.0 - 1.0;\n"
					  "  return vec4f(p, u.z.x, 1.0);\n"
					  "}\n";
		if (outputs.is_empty()) {
			code += "@fragment fn fs() {}\n";
		} else {
			code += "struct O { " + outputs + "}\n@fragment fn fs() -> O { var o: O; " + writes + "return o; }\n";
		}
		CharString code_cs = code.utf8();
		WGPUShaderSourceWGSL wgsl = {};
		wgsl.chain.sType = WGPUSType_ShaderSourceWGSL;
		wgsl.code = { code_cs.get_data(), WGPU_STRLEN };
		WGPUShaderModuleDescriptor mod_desc = {};
		mod_desc.nextInChain = &wgsl.chain;
		WGPUShaderModule module = wgpuDeviceCreateShaderModule(device, &mod_desc);

		WGPUColorTargetState targets[8] = {};
		for (uint32_t i = 0; i < p_color_formats.size(); i++) {
			targets[i].format = p_color_formats[i];
			targets[i].writeMask = (p_clear.color_mask & (1u << i)) ? WGPUColorWriteMask_All : WGPUColorWriteMask_None;
		}
		WGPUFragmentState frag = {};
		frag.module = module;
		frag.entryPoint = { "fs", WGPU_STRLEN };
		frag.targetCount = p_color_formats.size();
		frag.targets = targets;
		WGPUDepthStencilState ds = {};
		WGPURenderPipelineDescriptor desc = {};
		if (p_ds_format != WGPUTextureFormat_Undefined) {
			ds.format = p_ds_format;
			ds.depthWriteEnabled = p_clear.depth ? WGPUOptionalBool_True : WGPUOptionalBool_False;
			ds.depthCompare = WGPUCompareFunction_Always;
			const WGPUStencilOperation op = p_clear.stencil ? WGPUStencilOperation_Replace : WGPUStencilOperation_Keep;
			ds.stencilFront = { WGPUCompareFunction_Always, WGPUStencilOperation_Keep, WGPUStencilOperation_Keep, op };
			ds.stencilBack = ds.stencilFront;
			ds.stencilReadMask = 0xFF;
			ds.stencilWriteMask = p_clear.stencil ? 0xFF : 0;
			desc.depthStencil = &ds;
		}
		desc.layout = area_clear_layout;
		desc.vertex.module = module;
		desc.vertex.entryPoint = { "vs", WGPU_STRLEN };
		desc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
		desc.multisample.count = p_samples;
		desc.multisample.mask = 0xFFFFFFFF;
		desc.fragment = &frag;
		pipeline = wgpuDeviceCreateRenderPipeline(device, &desc);
		wgpuShaderModuleRelease(module);
		area_clear_pipelines.insert(key, pipeline);
	}
	ERR_FAIL_NULL(pipeline);

	float data[AREA_CLEAR_DATA_SIZE / sizeof(float)] = {};
	for (uint32_t i = 0; i < 8; i++) {
		data[i * 4 + 0] = (float)p_clear.colors[i].r;
		data[i * 4 + 1] = (float)p_clear.colors[i].g;
		data[i * 4 + 2] = (float)p_clear.colors[i].b;
		data[i * 4 + 3] = (float)p_clear.colors[i].a;
	}
	data[32] = p_clear.depth_value;
	const uint32_t offset = (area_clear_slot++ % AREA_CLEAR_SLOTS) * AREA_CLEAR_SLOT_SIZE;
	wgpuQueueWriteBuffer(queue, area_clear_buffer, offset, data, sizeof(data));

	WGPURenderPassEncoder enc = p_cmd->render_encoder;
	wgpuRenderPassEncoderSetPipeline(enc, pipeline);
	wgpuRenderPassEncoderSetBindGroup(enc, 0, area_clear_bind_group, 1, &offset);
	wgpuRenderPassEncoderSetStencilReference(enc, p_clear.stencil_value);
	wgpuRenderPassEncoderSetViewport(enc, p_rect.position.x, p_rect.position.y, p_rect.size.x, p_rect.size.y, 0.0f, 1.0f);
	wgpuRenderPassEncoderSetScissorRect(enc, p_rect.position.x, p_rect.position.y, p_rect.size.x, p_rect.size.y);
	wgpuRenderPassEncoderDraw(enc, 3, 1, 0, 0);
	p_cmd->invalidate_bind_groups();
}

void RenderingDeviceDriverWebGPU::command_end_render_pass(CommandBufferID p_cmd_buffer) {
	WGCommandBuffer *cmd = (WGCommandBuffer *)(p_cmd_buffer.id);
	ERR_FAIL_NULL(cmd);

	// Temporary: log render pass ends to track pass boundaries.
	static int _rp_end_log = 0;
	if (_rp_end_log < 30) {
		WEBGPU_DIAG({ console.log('[RP-END#' + $0 + '] ' + $1 + 'x' + $2); },
				_rp_end_log,
				cmd->render_state.render_area_width,
				cmd->render_state.render_area_height);
		_rp_end_log++;
	}

	if (cmd->render_encoder) {
		wgpuRenderPassEncoderEnd(cmd->render_encoder);
		wgpuRenderPassEncoderRelease(cmd->render_encoder);
		cmd->render_encoder = nullptr;
	}
	_mark_depth_float_copies_dirty(cmd);
	cmd->active_encoder = WGCommandBuffer::NONE;
	cmd->render_state = {};
}

void RenderingDeviceDriverWebGPU::command_next_render_subpass(CommandBufferID p_cmd_buffer, CommandBufferType p_cmd_buffer_type) {
	WGCommandBuffer *cmd = (WGCommandBuffer *)(p_cmd_buffer.id);
	ERR_FAIL_NULL(cmd);

	// End current render pass encoder.
	if (cmd->render_encoder) {
		wgpuRenderPassEncoderEnd(cmd->render_encoder);
		wgpuRenderPassEncoderRelease(cmd->render_encoder);
		cmd->render_encoder = nullptr;
	}

	_mark_depth_float_copies_dirty(cmd);
	_refresh_depth_float_copies(cmd, _subpass_depth_texture(cmd->render_state.render_pass, cmd->render_state.framebuffer, cmd->render_state.current_subpass + 1));

	// Advance to next subpass.
	cmd->render_state.current_subpass++;

	WGRenderPass *rp = cmd->render_state.render_pass;
	WGFramebuffer *fb = cmd->render_state.framebuffer;
	ERR_FAIL_NULL(rp);
	ERR_FAIL_NULL(fb);
	ERR_FAIL_COND(cmd->render_state.current_subpass >= rp->subpasses.size());

	const WGRenderPass::SubpassInfo &subpass = rp->subpasses[cmd->render_state.current_subpass];

	// --- Build color attachments for the new subpass ---
	// For subsequent subpasses, we LOAD (not clear) color/depth since we want to preserve
	// what was drawn in previous subpasses on shared attachments.
	LocalVector<WGPURenderPassColorAttachment> color_attachments;
	for (uint32_t i = 0; i < subpass.color_references.size(); i++) {
		const RDD::AttachmentReference &ref = subpass.color_references[i];

		WGPURenderPassColorAttachment att = {};
		att.depthSlice = WGPU_DEPTH_SLICE_UNDEFINED;

		if (ref.attachment == RDD::AttachmentReference::UNUSED) {
			att.view = nullptr;
			att.loadOp = WGPULoadOp_Load;
			att.storeOp = WGPUStoreOp_Discard;
			color_attachments.push_back(att);
			continue;
		}

		if (ref.attachment < fb->attachment_views.size()) {
			att.view = fb->attachment_views[ref.attachment];
		}

		// Resolve target (MSAA).
		if (i < subpass.resolve_references.size()) {
			const RDD::AttachmentReference &res_ref = subpass.resolve_references[i];
			if (res_ref.attachment != RDD::AttachmentReference::UNUSED &&
					res_ref.attachment < fb->attachment_views.size()) {
				att.resolveTarget = fb->attachment_views[res_ref.attachment];
			}
		}

		// Load from previous subpass output, store for next use.
		att.loadOp = WGPULoadOp_Load;
		att.storeOp = WGPUStoreOp_Store;

		color_attachments.push_back(att);
	}

	// --- Build depth/stencil attachment ---
	WGPURenderPassDepthStencilAttachment ds_att = {};
	WGPURenderPassDepthStencilAttachment *ds_att_ptr = nullptr;

	const RDD::AttachmentReference &ds_ref = subpass.depth_stencil_reference;
	if (ds_ref.attachment != RDD::AttachmentReference::UNUSED &&
			ds_ref.attachment < fb->attachment_views.size()) {
		ds_att.view = fb->attachment_views[ds_ref.attachment];

		if (ds_ref.attachment < rp->attachments.size()) {
			const RDD::Attachment &attach_desc = rp->attachments[ds_ref.attachment];
			WGPUTextureFormat wgpu_fmt = _data_format_to_wgpu(attach_desc.format);
			bool has_depth = is_depth_format_wgpu(wgpu_fmt);
			bool has_stencil = has_stencil_wgpu(wgpu_fmt);

			if (has_depth) {
				ds_att.depthLoadOp = WGPULoadOp_Load;
				ds_att.depthStoreOp = WGPUStoreOp_Store;
				ds_att.depthClearValue = 0.0f;
			} else {
				ds_att.depthLoadOp = WGPULoadOp_Undefined;
				ds_att.depthStoreOp = WGPUStoreOp_Undefined;
				ds_att.depthReadOnly = true;
			}

			if (has_stencil) {
				ds_att.stencilLoadOp = WGPULoadOp_Load;
				ds_att.stencilStoreOp = WGPUStoreOp_Store;
			} else {
				ds_att.stencilLoadOp = WGPULoadOp_Undefined;
				ds_att.stencilStoreOp = WGPUStoreOp_Undefined;
				ds_att.stencilReadOnly = true;
			}
		} else {
			ds_att.depthLoadOp = WGPULoadOp_Load;
			ds_att.depthStoreOp = WGPUStoreOp_Store;
			ds_att.depthClearValue = 1.0f;
			ds_att.stencilLoadOp = WGPULoadOp_Load;
			ds_att.stencilStoreOp = WGPUStoreOp_Store;
		}
		ds_att_ptr = &ds_att;
	}

	// --- Begin new render pass for this subpass ---
	_add_empty_pass_target(color_attachments, ds_att_ptr != nullptr, fb);
	WGPURenderPassDescriptor pass_desc = {};
	pass_desc.colorAttachmentCount = color_attachments.size();
	pass_desc.colorAttachments = color_attachments.ptr();
	pass_desc.depthStencilAttachment = ds_att_ptr;

	cmd->render_encoder = wgpuCommandEncoderBeginRenderPass(cmd->encoder, &pass_desc);
	cmd->active_encoder = WGCommandBuffer::RENDER;

	// Reset pipeline state — new render pass requires re-binding everything.
	cmd->render_state.current_pipeline = nullptr;
	cmd->render_state.current_index_buffer = nullptr;
	cmd->render_state.current_index_offset = 0;
	memset(cmd->render_state.current_vertex_buffers, 0, sizeof(cmd->render_state.current_vertex_buffers));
	memset(cmd->render_state.current_vertex_offsets, 0, sizeof(cmd->render_state.current_vertex_offsets));
}

void RenderingDeviceDriverWebGPU::command_render_set_viewport(CommandBufferID p_cmd_buffer, VectorView<Rect2i> p_viewports) {
	WGCommandBuffer *cmd = (WGCommandBuffer *)(p_cmd_buffer.id);
	ERR_FAIL_NULL(cmd);
	ERR_FAIL_COND(!cmd->render_encoder);

	if (p_viewports.size() > 0) {
		const Rect2i &vp = p_viewports[0]; // WebGPU supports only one viewport.
		wgpuRenderPassEncoderSetViewport(cmd->render_encoder, (float)vp.position.x, (float)vp.position.y, (float)vp.size.x, (float)vp.size.y, 0.0f, 1.0f);
	}
}

void RenderingDeviceDriverWebGPU::command_render_set_scissor(CommandBufferID p_cmd_buffer, VectorView<Rect2i> p_scissors) {
	WGCommandBuffer *cmd = (WGCommandBuffer *)(p_cmd_buffer.id);
	ERR_FAIL_NULL(cmd);
	ERR_FAIL_COND(!cmd->render_encoder);

	if (p_scissors.size() > 0) {
		const Rect2i &sr = p_scissors[0];
		uint32_t x = MAX(sr.position.x, 0);
		uint32_t y = MAX(sr.position.y, 0);
		uint32_t w = MAX(sr.size.x, 0);
		uint32_t h = MAX(sr.size.y, 0);
		// Clamp scissor to the SMALLER of (render area) and (actual framebuffer size).
		// WebGPU requires scissor to fit within attachment dimensions.
		// The render area need not start at the origin (a row of the 2D shadow
		// texture, a shadow atlas tile), so it ends at origin + size.
		uint32_t clamp_w = 0;
		uint32_t clamp_h = 0;
		if (cmd->render_state.render_area_width > 0) {
			clamp_w = cmd->render_state.render_area_x + cmd->render_state.render_area_width;
			clamp_h = cmd->render_state.render_area_y + cmd->render_state.render_area_height;
		}
		if (cmd->render_state.framebuffer) {
			uint32_t fb_w = cmd->render_state.framebuffer->width;
			uint32_t fb_h = cmd->render_state.framebuffer->height;
			// Use actual attachment texture dimensions when available — fb->width/height
			// may reflect the Godot-level render-area (window size) rather than the GPU
			// texture size, which is what WebGPU validates the scissor rect against.
			const WGFramebuffer *wgfb = cmd->render_state.framebuffer;
			if (!wgfb->attachments.is_empty() && wgfb->attachments[0] != nullptr) {
				fb_w = wgfb->attachments[0]->width;
				fb_h = wgfb->attachments[0]->height;
			}
			clamp_w = clamp_w > 0 ? MIN(clamp_w, fb_w) : fb_w;
			clamp_h = clamp_h > 0 ? MIN(clamp_h, fb_h) : fb_h;
		}
		if (clamp_w > 0 && clamp_h > 0) {
			if (x >= clamp_w || y >= clamp_h) {
				w = 0;
				h = 0;
				x = 0;
				y = 0;
			} else {
				w = MIN(w, clamp_w - x);
				h = MIN(h, clamp_h - y);
			}
		}
		wgpuRenderPassEncoderSetScissorRect(cmd->render_encoder, x, y, w, h);
	}
}

void RenderingDeviceDriverWebGPU::command_render_clear_attachments(CommandBufferID p_cmd_buffer, VectorView<AttachmentClear> p_attachment_clears, VectorView<Rect2i> p_rects) {
	// WebGPU has no mid-pass clear. Options:
	// (a) End pass, do a clear pass, restart — simplest.
	// (b) Draw full-screen quad with clear color.
	// TODO: Implement option (a).
	WARN_PRINT_ONCE("WebGPU: command_render_clear_attachments not yet implemented.");
}

void RenderingDeviceDriverWebGPU::command_bind_render_pipeline(CommandBufferID p_cmd_buffer, PipelineID p_pipeline) {
	WGCommandBuffer *cmd = (WGCommandBuffer *)(p_cmd_buffer.id);
	WGPipelineWrapper *pw = (WGPipelineWrapper *)(p_pipeline.id);
	ERR_FAIL_NULL(cmd);
	ERR_FAIL_NULL(pw);
	ERR_FAIL_COND(!cmd->render_encoder);
	if (!_pipeline_ensure_built(pw)) {
		// WebGPU cannot unbind the encoder's previous pipeline. Suppress
		// subsequent draws until a successful bind, even of that same pipeline.
		cmd->render_state.current_pipeline = nullptr;
		return;
	}

	cmd->render_state.depth_written |= pw->depth_write;
	if (cmd->render_state.current_pipeline == pw) {
		return; // Pipeline already bound, skip redundant call.
	}

	wgpuRenderPassEncoderSetPipeline(cmd->render_encoder, pw->render_handle);
	wgpuRenderPassEncoderSetStencilReference(cmd->render_encoder, pw->stencil_reference);
	cmd->render_state.current_pipeline = pw;
	perf.set_pipeline_calls++;

	// Pre-bind empty bind groups at pipeline layout gap slots.
	// Firefox/wgpu requires all bind group indices to be set before draw calls.
	if (pw->shader) {
		for (uint32_t gap_idx : pw->shader->gap_bind_group_indices) {
			wgpuRenderPassEncoderSetBindGroup(cmd->render_encoder, gap_idx, empty_bind_group, 0, nullptr);
			perf.gap_bind_group_calls++;
		}
	}
}

void RenderingDeviceDriverWebGPU::command_bind_render_uniform_sets(CommandBufferID p_cmd_buffer, VectorView<UniformSetID> p_uniform_sets, ShaderID p_shader, uint32_t p_first_set_index, uint32_t p_set_count, uint32_t p_dynamic_offsets) {
	WGCommandBuffer *cmd = (WGCommandBuffer *)(p_cmd_buffer.id);
	ERR_FAIL_NULL(cmd);
	ERR_FAIL_COND(!cmd->render_encoder);

	// RD may reuse these sets on the next bind even if this pipeline failed.
	WGShader *pipeline_shader = cmd->render_state.current_pipeline ? cmd->render_state.current_pipeline->shader : (WGShader *)p_shader.id;

	// Invalidate bind group tracking if the pipeline shader changed.
	if (pipeline_shader != cmd->bound_shader) {
		cmd->invalidate_bind_groups();
		cmd->bound_shader = pipeline_shader;
	}

	// Task 7.5: Unpack 4-bit frame indices from p_dynamic_offsets as we walk the sets.
	// Every set with `us->dynamic_buffers.size()` entries consumes that many 4-bit
	// slots in the mask (in binding order, matching uniform_sets_get_dynamic_offsets).
	static constexpr uint32_t MAX_DYNAMIC_BUFFERS = 8;
	uint32_t dyn_shift = 0;

	for (uint32_t i = 0; i < p_set_count; i++) {
		WGUniformSet *us = (WGUniformSet *)(p_uniform_sets[i].id);
		if (us && us->handle) {
			uint32_t set_idx = p_first_set_index + i;

			// Get a bind group compatible with the current pipeline's BGL.
			WGPUBindGroup bg_to_bind = _get_compatible_bind_group(us, pipeline_shader, set_idx);

			// Unpack dynamic offsets for this set's material dynamic buffers, in binding order.
			uint32_t set_dyn_offsets[MAX_DYNAMIC_BUFFERS] = {};
			uint32_t num_dyn = us->dynamic_buffers.size();
			if (num_dyn > MAX_DYNAMIC_BUFFERS) {
				num_dyn = MAX_DYNAMIC_BUFFERS;
			}
			for (uint32_t j = 0; j < num_dyn; j++) {
				uint32_t frame_idx = (p_dynamic_offsets >> dyn_shift) & 0xFu;
				dyn_shift += 4u;
				const WGBuffer *dbuf = us->dynamic_buffers[j];
				set_dyn_offsets[j] = (uint32_t)(frame_idx * (dbuf ? dbuf->per_frame_size : 0));
			}

			const bool is_pc_merged = (pipeline_shader && pipeline_shader->push_constant_size > 0 &&
					set_idx == pipeline_shader->push_constant_bind_group &&
					pipeline_shader->merged_pc_group_layout != nullptr);

			if (is_pc_merged) {
				// PC ring buffer is at PUSH_CONSTANT_RING_BINDING (120) — the highest
				// binding in the merged group, so its dynamic offset is appended last.
				// Save the material offsets so _flush_push_constants can preserve them
				// while patching in the real PC ring offset before each draw.
				cmd->pc_group_material_dyn_count = num_dyn;
				for (uint32_t j = 0; j < num_dyn && j < WGCommandBuffer::MAX_PC_GROUP_MATERIAL_DYN; j++) {
					cmd->pc_group_material_dyn_offsets[j] = set_dyn_offsets[j];
				}
				// Append last-flushed PC ring offset so the draw is correct even if
				// _flush_push_constants doesn't fire (e.g. firstInstance optimization).
				if (num_dyn < MAX_DYNAMIC_BUFFERS) {
					set_dyn_offsets[num_dyn] = cmd->last_flushed_pc_offset;
					num_dyn++;
				}
				cmd->current_pc_bind_group = bg_to_bind;
				wgpuRenderPassEncoderSetBindGroup(cmd->render_encoder, set_idx, bg_to_bind, num_dyn, set_dyn_offsets);
				perf.set_bind_group_calls++;
				// Save full state for mid-pass restart.
				if (set_idx < WGCommandBuffer::MAX_BIND_GROUPS) {
					auto &bs = cmd->last_bound_state[set_idx];
					bs.group = bg_to_bind;
					bs.dynamic_offset_count = num_dyn;
					for (uint32_t j = 0; j < num_dyn && j < WGCommandBuffer::MAX_BIND_GROUP_DYN_OFFSETS; j++) {
						bs.dynamic_offsets[j] = set_dyn_offsets[j];
					}
				}
				// PC group always rebinds per draw (via _flush_push_constants); don't cache.
				if (set_idx < WGCommandBuffer::MAX_BIND_GROUPS) {
					cmd->bound_bind_groups[set_idx] = nullptr;
				}
			} else if (pipeline_shader && pipeline_shader->push_constant_size > 0 &&
					set_idx == pipeline_shader->push_constant_bind_group) {
				// PC group, but shader has no merged layout → just clear the PC pointer.
				cmd->current_pc_bind_group = nullptr;
				cmd->pc_group_material_dyn_count = 0;
				wgpuRenderPassEncoderSetBindGroup(cmd->render_encoder, set_idx, bg_to_bind, num_dyn, num_dyn ? set_dyn_offsets : nullptr);
				perf.set_bind_group_calls++;
				// Save full state for mid-pass restart.
				if (set_idx < WGCommandBuffer::MAX_BIND_GROUPS) {
					auto &bs = cmd->last_bound_state[set_idx];
					bs.group = bg_to_bind;
					bs.dynamic_offset_count = num_dyn;
					for (uint32_t j = 0; j < num_dyn && j < WGCommandBuffer::MAX_BIND_GROUP_DYN_OFFSETS; j++) {
						bs.dynamic_offsets[j] = set_dyn_offsets[j];
					}
					cmd->bound_bind_groups[set_idx] = num_dyn > 0 ? nullptr : bg_to_bind;
				}
			} else if (num_dyn > 0) {
				// Non-PC set with material dynamic buffers: must always rebind because
				// the frame_idx rotates — bypass the redundant-bind cache.
				wgpuRenderPassEncoderSetBindGroup(cmd->render_encoder, set_idx, bg_to_bind, num_dyn, set_dyn_offsets);
				perf.set_bind_group_calls++;
				// Save full state for mid-pass restart.
				if (set_idx < WGCommandBuffer::MAX_BIND_GROUPS) {
					auto &bs = cmd->last_bound_state[set_idx];
					bs.group = bg_to_bind;
					bs.dynamic_offset_count = num_dyn;
					for (uint32_t j = 0; j < num_dyn && j < WGCommandBuffer::MAX_BIND_GROUP_DYN_OFFSETS; j++) {
						bs.dynamic_offsets[j] = set_dyn_offsets[j];
					}
					cmd->bound_bind_groups[set_idx] = nullptr;
				}
			} else {
				// Static non-PC set — skip if already bound.
				if (set_idx < WGCommandBuffer::MAX_BIND_GROUPS && cmd->bound_bind_groups[set_idx] == bg_to_bind) {
					continue;
				}
				wgpuRenderPassEncoderSetBindGroup(cmd->render_encoder, set_idx, bg_to_bind, 0, nullptr);
				perf.set_bind_group_calls++;
				// Save full state for mid-pass restart.
				if (set_idx < WGCommandBuffer::MAX_BIND_GROUPS) {
					auto &bs = cmd->last_bound_state[set_idx];
					bs.group = bg_to_bind;
					bs.dynamic_offset_count = 0;
					cmd->bound_bind_groups[set_idx] = bg_to_bind;
				}
			}
		}
	}
}

bool RenderingDeviceDriverWebGPU::_prepare_render_draw(WGCommandBuffer *p_cmd, bool p_indexed) {
	WGPipelineWrapper *pw = p_cmd->render_state.current_pipeline;
	if (!pw) {
		return false;
	}
	// Strip pipelines bake the index format. Never substitute a Uint32
	// pipeline for a missing Uint16 variant (or vice versa).
	WGPURenderPipeline variant = nullptr;
	if (p_indexed && pw->is_strip) {
		variant = p_cmd->render_state.current_index_format == WGPUIndexFormat_Uint16 ? pw->render_handle_u16 : pw->render_handle;
		if (!variant) {
			return false;
		}
	}
	_flush_push_constants(p_cmd, pw->shader);
	if (variant) {
		wgpuRenderPassEncoderSetPipeline(p_cmd->render_encoder, variant);
	}
	return true;
}

void RenderingDeviceDriverWebGPU::command_render_draw(CommandBufferID p_cmd_buffer, uint32_t p_vertex_count, uint32_t p_instance_count, uint32_t p_base_vertex, uint32_t p_first_instance) {
	WGCommandBuffer *cmd = (WGCommandBuffer *)(p_cmd_buffer.id);
	ERR_FAIL_NULL(cmd);
	ERR_FAIL_COND(!cmd->render_encoder);
	if (!_prepare_render_draw(cmd, false)) {
		return;
	}

	perf.draw_calls++;
	if (p_first_instance > 0) {
		perf.first_instance_draws++;
	}
	wgpuRenderPassEncoderDraw(cmd->render_encoder, p_vertex_count, p_instance_count, p_base_vertex, p_first_instance);
}

void RenderingDeviceDriverWebGPU::command_render_draw_indexed(CommandBufferID p_cmd_buffer, uint32_t p_index_count, uint32_t p_instance_count, uint32_t p_first_index, int32_t p_vertex_offset, uint32_t p_first_instance) {
	WGCommandBuffer *cmd = (WGCommandBuffer *)(p_cmd_buffer.id);
	ERR_FAIL_NULL(cmd);
	ERR_FAIL_COND(!cmd->render_encoder);
	if (!_prepare_render_draw(cmd, true)) {
		return;
	}

	perf.draw_calls++;
	if (p_first_instance > 0) {
		perf.first_instance_draws++;
	}
	wgpuRenderPassEncoderDrawIndexed(cmd->render_encoder, p_index_count, p_instance_count, p_first_index, p_vertex_offset, p_first_instance);
}

void RenderingDeviceDriverWebGPU::command_render_draw_indexed_indirect(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset, uint32_t p_draw_count, uint32_t p_stride) {
	WGCommandBuffer *cmd = (WGCommandBuffer *)(p_cmd_buffer.id);
	WGBuffer *indirect = (WGBuffer *)(p_indirect_buffer.id);
	ERR_FAIL_NULL(cmd);
	ERR_FAIL_NULL(indirect);
	ERR_FAIL_COND(!cmd->render_encoder);
	if (!_prepare_render_draw(cmd, true)) {
		return;
	}

	// WebGPU has no multi-draw-indirect — must loop.
	for (uint32_t i = 0; i < p_draw_count; i++) {
		wgpuRenderPassEncoderDrawIndexedIndirect(cmd->render_encoder, indirect->handle, p_offset + i * p_stride);
	}
}

void RenderingDeviceDriverWebGPU::command_render_draw_indexed_indirect_count(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset, BufferID p_count_buffer, uint64_t p_count_buffer_offset, uint32_t p_max_draw_count, uint32_t p_stride) {
	// TODO: Read count from buffer (requires async readback). For now, use max count.
	command_render_draw_indexed_indirect(p_cmd_buffer, p_indirect_buffer, p_offset, p_max_draw_count, p_stride);
}

void RenderingDeviceDriverWebGPU::command_render_draw_indirect(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset, uint32_t p_draw_count, uint32_t p_stride) {
	WGCommandBuffer *cmd = (WGCommandBuffer *)(p_cmd_buffer.id);
	WGBuffer *indirect = (WGBuffer *)(p_indirect_buffer.id);
	ERR_FAIL_NULL(cmd);
	ERR_FAIL_NULL(indirect);
	ERR_FAIL_COND(!cmd->render_encoder);
	if (!_prepare_render_draw(cmd, false)) {
		return;
	}

	for (uint32_t i = 0; i < p_draw_count; i++) {
		wgpuRenderPassEncoderDrawIndirect(cmd->render_encoder, indirect->handle, p_offset + i * p_stride);
	}
}

void RenderingDeviceDriverWebGPU::command_render_draw_indirect_count(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset, BufferID p_count_buffer, uint64_t p_count_buffer_offset, uint32_t p_max_draw_count, uint32_t p_stride) {
	command_render_draw_indirect(p_cmd_buffer, p_indirect_buffer, p_offset, p_max_draw_count, p_stride);
}

void RenderingDeviceDriverWebGPU::command_render_bind_vertex_buffers(CommandBufferID p_cmd_buffer, uint32_t p_binding_count, const BufferID *p_buffers, const uint64_t *p_offsets, uint64_t p_dynamic_offsets) {
	WGCommandBuffer *cmd = (WGCommandBuffer *)(p_cmd_buffer.id);
	ERR_FAIL_NULL(cmd);
	ERR_FAIL_COND(!cmd->render_encoder);

	for (uint32_t i = 0; i < p_binding_count; i++) {
		WGBuffer *buf = (WGBuffer *)(p_buffers[i].id);
		if (buf) {
			uint64_t offset = p_offsets[i];
			if (buf->is_dynamic()) {
				uint64_t frame_idx = p_dynamic_offsets & 0x3;
				p_dynamic_offsets >>= 2;
				offset += frame_idx * buf->per_frame_size;
			}
			// Skip redundant SetVertexBuffer calls.
			if (i < WGCommandBuffer::RenderState::MAX_VERTEX_BINDINGS &&
					cmd->render_state.current_vertex_buffers[i] == buf->handle &&
					cmd->render_state.current_vertex_offsets[i] == offset) {
				continue;
			}
			wgpuRenderPassEncoderSetVertexBuffer(cmd->render_encoder, i, buf->handle, offset, WGPU_WHOLE_SIZE);
			perf.set_vertex_buffer_calls++;
			if (i < WGCommandBuffer::RenderState::MAX_VERTEX_BINDINGS) {
				cmd->render_state.current_vertex_buffers[i] = buf->handle;
				cmd->render_state.current_vertex_offsets[i] = offset;
			}
		}
	}
}

void RenderingDeviceDriverWebGPU::command_render_bind_index_buffer(CommandBufferID p_cmd_buffer, BufferID p_buffer, IndexBufferFormat p_format, uint64_t p_offset) {
	WGCommandBuffer *cmd = (WGCommandBuffer *)(p_cmd_buffer.id);
	WGBuffer *buf = (WGBuffer *)(p_buffer.id);
	ERR_FAIL_NULL(cmd);
	ERR_FAIL_NULL(buf);
	ERR_FAIL_COND(!cmd->render_encoder);

	WGPUIndexFormat format = (p_format == INDEX_BUFFER_FORMAT_UINT16) ? WGPUIndexFormat_Uint16 : WGPUIndexFormat_Uint32;

	if (cmd->render_state.current_index_buffer == buf->handle &&
			cmd->render_state.current_index_offset == p_offset &&
			cmd->render_state.current_index_format == format) {
		return; // Index buffer already bound, skip redundant call.
	}

	wgpuRenderPassEncoderSetIndexBuffer(cmd->render_encoder, buf->handle, format, p_offset, WGPU_WHOLE_SIZE);
	cmd->render_state.current_index_buffer = buf->handle;
	cmd->render_state.current_index_offset = p_offset;
	cmd->render_state.current_index_format = format;
}

void RenderingDeviceDriverWebGPU::command_render_set_blend_constants(CommandBufferID p_cmd_buffer, const Color &p_constants) {
	WGCommandBuffer *cmd = (WGCommandBuffer *)(p_cmd_buffer.id);
	ERR_FAIL_NULL(cmd);
	ERR_FAIL_COND(!cmd->render_encoder);

	WGPUColor color = { p_constants.r, p_constants.g, p_constants.b, p_constants.a };
	wgpuRenderPassEncoderSetBlendConstant(cmd->render_encoder, &color);
}

void RenderingDeviceDriverWebGPU::command_render_set_line_width(CommandBufferID p_cmd_buffer, float p_width) {
	// No-op: WebGPU doesn't support line width > 1.0.
}

// =============================================================================
// Specialization Constant Support
// =============================================================================

// SPIR-V opcodes for specialization constant handling.
static constexpr uint16_t SPV_OP_DECORATE = 71;
static constexpr uint16_t SPV_OP_SPEC_CONSTANT_TRUE = 48;
static constexpr uint16_t SPV_OP_SPEC_CONSTANT_FALSE = 49;
static constexpr uint16_t SPV_OP_SPEC_CONSTANT = 50;
static constexpr uint16_t SPV_DECORATION_SPEC_ID = 1;

static inline uint32_t _spv_read_word(const uint8_t *p_data, uint32_t p_word_index) {
	const uint8_t *p = p_data + p_word_index * 4;
	return p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24);
}

static inline void _spv_write_word(uint8_t *p_data, uint32_t p_word_index, uint32_t p_value) {
	uint8_t *p = p_data + p_word_index * 4;
	p[0] = p_value & 0xFF;
	p[1] = (p_value >> 8) & 0xFF;
	p[2] = (p_value >> 16) & 0xFF;
	p[3] = (p_value >> 24) & 0xFF;
}

// Patches SPIR-V bytecode to apply specialization constant values.
// Returns a modified copy with OpSpecConstant* values updated.
static PackedByteArray _patch_spirv_spec_constants(const PackedByteArray &p_spirv, VectorView<RDD::PipelineSpecializationConstant> p_constants) {
	if (p_constants.size() == 0 || p_spirv.size() < 20) {
		return p_spirv;
	}

	// Build a map: SpecId → value (as uint32_t).
	HashMap<uint32_t, uint32_t> spec_values;
	for (uint32_t i = 0; i < p_constants.size(); i++) {
		const RDD::PipelineSpecializationConstant &c = p_constants[i];
		uint32_t val = 0;
		switch (c.type) {
			case RDD::PIPELINE_SPECIALIZATION_CONSTANT_TYPE_BOOL:
				val = c.bool_value ? 1 : 0;
				break;
			case RDD::PIPELINE_SPECIALIZATION_CONSTANT_TYPE_INT:
				val = (uint32_t)c.int_value;
				break;
			case RDD::PIPELINE_SPECIALIZATION_CONSTANT_TYPE_FLOAT:
				memcpy(&val, &c.float_value, sizeof(float));
				break;
		}
		spec_values[c.constant_id] = val;
	}

	// First pass: scan OpDecorate for SpecId → result_id mapping.
	HashMap<uint32_t, uint32_t> spec_id_to_result_id; // SpecId → result_id
	uint32_t total_words = p_spirv.size() / 4;
	uint32_t pos = 5; // Skip SPIR-V header (5 words).
	while (pos < total_words) {
		uint32_t w0 = _spv_read_word(p_spirv.ptr(), pos);
		uint32_t wc = w0 >> 16;
		uint32_t op = w0 & 0xFFFF;
		if (wc == 0 || pos + wc > total_words) {
			break;
		}
		// OpDecorate target decoration [literal...]
		// For SpecId: OpDecorate result_id SpecId(1) literal_spec_id
		if (op == SPV_OP_DECORATE && wc >= 4) {
			uint32_t target = _spv_read_word(p_spirv.ptr(), pos + 1);
			uint32_t decoration = _spv_read_word(p_spirv.ptr(), pos + 2);
			if (decoration == SPV_DECORATION_SPEC_ID) {
				uint32_t spec_id = _spv_read_word(p_spirv.ptr(), pos + 3);
				spec_id_to_result_id[spec_id] = target;
			}
		}
		pos += wc;
	}

	// Build result_id → value map.
	HashMap<uint32_t, uint32_t> result_to_value;
	for (const KeyValue<uint32_t, uint32_t> &kv : spec_id_to_result_id) {
		if (spec_values.has(kv.key)) {
			result_to_value[kv.value] = spec_values[kv.key];
		}
	}

	if (result_to_value.is_empty()) {
		return p_spirv; // No matching spec constants to patch.
	}

	// Second pass: patch the SPIR-V.
	PackedByteArray out = p_spirv;
	pos = 5;
	while (pos < total_words) {
		uint32_t w0 = _spv_read_word(out.ptr(), pos);
		uint32_t wc = w0 >> 16;
		uint32_t op = w0 & 0xFFFF;
		if (wc == 0 || pos + wc > total_words) {
			break;
		}

		if (op == SPV_OP_SPEC_CONSTANT_TRUE || op == SPV_OP_SPEC_CONSTANT_FALSE) {
			// OpSpecConstantTrue/False: wc=3, [type_id, result_id]
			if (wc >= 3) {
				uint32_t result_id = _spv_read_word(out.ptr(), pos + 2);
				if (result_to_value.has(result_id)) {
					uint32_t val = result_to_value[result_id];
					uint16_t new_op = val ? SPV_OP_SPEC_CONSTANT_TRUE : SPV_OP_SPEC_CONSTANT_FALSE;
					_spv_write_word(out.ptrw(), pos, (wc << 16) | new_op);
				}
			}
		} else if (op == SPV_OP_SPEC_CONSTANT) {
			// OpSpecConstant: wc>=4, [type_id, result_id, value...]
			if (wc >= 4) {
				uint32_t result_id = _spv_read_word(out.ptr(), pos + 2);
				if (result_to_value.has(result_id)) {
					_spv_write_word(out.ptrw(), pos + 3, result_to_value[result_id]);
				}
			}
		}

		pos += wc;
	}

	return out;
}

// Creates a WGPUShaderModule from SPIR-V with specialization constants applied.
// Returns nullptr on failure.
WGPUShaderModule RenderingDeviceDriverWebGPU::_create_module_with_spec_constants(
		const PackedByteArray &p_spirv,
		VectorView<PipelineSpecializationConstant> p_constants,
		ShaderStage p_stage,
		const WGShader *p_shader) {
	_creation_stats.spec_modules++;
	WGScopedMs timer(_creation_stats.spec_ms);
	PackedByteArray patched = _patch_spirv_spec_constants(p_spirv, p_constants);

	// Cached SPIR-V → WGSL via Tint (see _spv_to_wgsl_cached above).
	char *wgsl_str = _spv_to_wgsl_cached(patched.ptr(), (int)patched.size());

	if (!wgsl_str) {
		ERR_PRINT("WebGPU: SPIR-V→WGSL conversion failed for specialized shader module.");
		return nullptr;
	}

	// Format remapping passes (must match shader_create_from_container).

	// Remap unsupported tier1 storage texture format names in WGSL.
	if (!has_texture_formats_tier1 &&
			(strstr(wgsl_str, "r8unorm") || strstr(wgsl_str, "r8snorm") ||
			strstr(wgsl_str, "r8uint") || strstr(wgsl_str, "r8sint") ||
			strstr(wgsl_str, "rg8unorm") || strstr(wgsl_str, "rg8snorm") ||
			strstr(wgsl_str, "rg8uint") || strstr(wgsl_str, "rg8sint") ||
			strstr(wgsl_str, "rg11b10ufloat"))) {
		String ws(wgsl_str);
		ws = ws.replace("rg11b10ufloat", "rgba16float");
		ws = ws.replace("rg8unorm", "rg32float");
		ws = ws.replace("rg8snorm", "rg32float");
		ws = ws.replace("rg8uint", "rg32uint");
		ws = ws.replace("rg8sint", "rg32sint");
		ws = ws.replace("r8unorm", "r32float");
		ws = ws.replace("r8snorm", "r32float");
		ws = ws.replace("r8uint", "r32uint");
		ws = ws.replace("r8sint", "r32sint");
		free(wgsl_str);
		CharString cs = ws.utf8();
		wgsl_str = (char *)malloc(cs.length() + 1);
		memcpy(wgsl_str, cs.get_data(), cs.length() + 1);
	}

	// Remap 16-bit SNORM/UNORM storage texture formats to float equivalents.
	if (!has_texture_formats_tier1) {
		char *q = wgsl_str;
		while (*q) {
			if (strncmp(q, "rgba16snorm", 11) == 0) { memcpy(q, "rgba16float", 11); q += 11; }
			else if (strncmp(q, "rgba16unorm", 11) == 0) { memcpy(q, "rgba16float", 11); q += 11; }
			else if (strncmp(q, "rg16snorm", 9) == 0) { memcpy(q, "rg16float", 9); q += 9; }
			else if (strncmp(q, "rg16unorm", 9) == 0) { memcpy(q, "rg16float", 9); q += 9; }
			else if (strncmp(q, "r16snorm", 8) == 0) { memcpy(q, "r16float", 8); q += 8; }
			else if (strncmp(q, "r16unorm", 8) == 0) { memcpy(q, "r16float", 8); q += 8; }
			else { q++; }
		}
	}

	// Remap 16-bit storage formats to 32-bit equivalents (WebGPU spec §26.1.1).
	{
		char *q = wgsl_str;
		while (*q) {
			if (strncmp(q, "rgba16snorm", 11) == 0) { memcpy(q, "rgba16float", 11); q += 11; }
			else if (strncmp(q, "rgba16unorm", 11) == 0) { memcpy(q, "rgba16float", 11); q += 11; }
			else if (strncmp(q, "rg16float", 9) == 0) { memcpy(q, "rg32float", 9); q += 9; }
			else if (strncmp(q, "rg16snorm", 9) == 0) { memcpy(q, "rg32float", 9); q += 9; }
			else if (strncmp(q, "rg16unorm", 9) == 0) { memcpy(q, "rg32float", 9); q += 9; }
			else if (strncmp(q, "rg16uint", 8) == 0) { memcpy(q, "rg32uint", 8); q += 8; }
			else if (strncmp(q, "rg16sint", 8) == 0) { memcpy(q, "rg32sint", 8); q += 8; }
			else if (strncmp(q, "r16float", 8) == 0) { memcpy(q, "r32float", 8); q += 8; }
			else if (strncmp(q, "r16snorm", 8) == 0) { memcpy(q, "r32float", 8); q += 8; }
			else if (strncmp(q, "r16unorm", 8) == 0) { memcpy(q, "r32float", 8); q += 8; }
			else if (strncmp(q, "r16uint", 7) == 0) { memcpy(q, "r32uint", 7); q += 7; }
			else if (strncmp(q, "r16sint", 7) == 0) { memcpy(q, "r32sint", 7); q += 7; }
			else { q++; }
		}
	}

	_move_push_constant_group(wgsl_str, p_shader->push_constant_bind_group);
	{
		HashSet<uint32_t> depth_nearest_group;
		for (uint32_t g : p_shader->depth_nearest_groups) {
			depth_nearest_group.insert(g);
		}
		wgsl_str = _split_depth_samplers(wgsl_str, DEPTH_NEAREST_SAMPLER_BINDING, depth_nearest_group);
	}
	if (p_stage == SHADER_STAGE_VERTEX || p_stage == SHADER_STAGE_FRAGMENT) {
		_demote_render_storage(wgsl_str, p_stage == SHADER_STAGE_FRAGMENT, p_shader->fragment_only_storage);
	}

	// FLATTEN-BA: Remove binding_array<T, N> → T (same pass as in shader_create_from_container).
	// Chrome doesn't support 'sized_binding_array'; Tint emits it for GLSL texture arrays.
	if (strstr(wgsl_str, "binding_array<")) {
		String ws(wgsl_str);
		Vector<String> binding_array_vars;
		int64_t search_from = 0;
		while (true) {
			int64_t ba_pos = ws.find(": binding_array<", search_from);
			if (ba_pos == -1) break;
			int64_t inner_start = ba_pos + (int64_t)strlen(": binding_array<");
			int depth = 1;
			int64_t p = inner_start;
			int64_t ws_len = (int64_t)ws.length();
			while (p < ws_len && depth > 0) {
				char32_t c = ws[p];
				if (c == '<') depth++;
				else if (c == '>') depth--;
				p++;
			}
			String inner = ws.substr(inner_start, p - 1 - inner_start);
			int64_t last_comma = inner.rfind(",");
			if (last_comma == -1) { search_from = p; continue; }
			String type_part = inner.substr(0, last_comma).strip_edges();
			{
				int64_t name_end = ba_pos;
				while (name_end > 0 && ws[name_end - 1] == ' ') name_end--;
				int64_t name_start = name_end;
				while (name_start > 0) {
					char32_t c = ws[name_start - 1];
					if (c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))
						name_start--;
					else break;
				}
				String var_name = ws.substr(name_start, name_end - name_start);
				if (!var_name.is_empty()) {
					binding_array_vars.push_back(var_name);
				}
				String new_type = ": " + type_part;
				ws = ws.substr(0, ba_pos) + new_type + ws.substr(p);
				search_from = ba_pos + (int64_t)new_type.length();
			}
		}
		for (const String &var : binding_array_vars) {
			int64_t vlen = (int64_t)var.length();
			int64_t search_pos = 0;
			while (true) {
				String needle = var + "[";
				int64_t idx_pos = ws.find(needle, search_pos);
				if (idx_pos == -1) break;
				if (idx_pos > 0) {
					char32_t before = ws[idx_pos - 1];
					if (before == '_' || (before >= 'a' && before <= 'z') || (before >= 'A' && before <= 'Z') || (before >= '0' && before <= '9')) {
						search_pos = idx_pos + 1;
						continue;
					}
				}
				int64_t pp = idx_pos + vlen + 1;
				int depth2 = 1;
				int64_t ws_len2 = (int64_t)ws.length();
				while (pp < ws_len2 && depth2 > 0) {
					if (ws[pp] == '[') depth2++;
					else if (ws[pp] == ']') depth2--;
					pp++;
				}
				ws = ws.substr(0, idx_pos) + var + ws.substr(pp);
				search_pos = idx_pos + vlen;
			}
		}
		free(wgsl_str);
		CharString cs = ws.utf8();
		wgsl_str = (char *)malloc(cs.length() + 1);
		memcpy(wgsl_str, cs.get_data(), cs.length() + 1);
	}

	WGPUShaderSourceWGSL wgsl_source = {};
	wgsl_source.chain.sType = WGPUSType_ShaderSourceWGSL;
	wgsl_source.code = { wgsl_str, WGPU_STRLEN };

	WGPUShaderModuleDescriptor desc = {};
	desc.nextInChain = &wgsl_source.chain;

	// Label the specialized module so the JS-side createShaderModule patch identifies it.
	static int _spec_mod_id = 0;
	int _specid = _spec_mod_id++;
	String _spec_label = "specmod#" + itos(_specid) + ":stg" + itos((int)p_stage);
	CharString _spec_label_cs = _spec_label.utf8();
	desc.label = { _spec_label_cs.get_data(), WGPU_STRLEN };

	WGPUShaderModule mod = wgpuDeviceCreateShaderModule(device, &desc);
	free(wgsl_str);

	return mod;
}

RDD::PipelineID RenderingDeviceDriverWebGPU::render_pipeline_create(
		ShaderID p_shader,
		VertexFormatID p_vertex_format,
		RenderPrimitive p_render_primitive,
		PipelineRasterizationState p_rasterization_state,
		PipelineMultisampleState p_multisample_state,
		PipelineDepthStencilState p_depth_stencil_state,
		PipelineColorBlendState p_blend_state,
		VectorView<int32_t> p_color_attachments,
		BitField<PipelineDynamicStateFlags> p_dynamic_state,
		RenderPassID p_render_pass,
		uint32_t p_render_subpass,
		VectorView<PipelineSpecializationConstant> p_specialization_constants) {
	WGShader *shader = (WGShader *)(p_shader.id);
	ERR_FAIL_COND_V(!shader, PipelineID());
	WGRenderPass *rp = (WGRenderPass *)(p_render_pass.id);
	ERR_FAIL_COND_V(!rp, PipelineID());
	ERR_FAIL_COND_V(p_render_subpass >= (uint32_t)rp->subpasses.size(), PipelineID());

	WGPipelineWrapper *pw = new WGPipelineWrapper();
	pw->type = WGPipelineWrapper::RENDER;
	pw->shader = shader;
	pw->deferred = new WGPipelineWrapper::Deferred();
	WGPipelineWrapper::Deferred &d = *pw->deferred;
	d.vertex_format = p_vertex_format;
	d.render_primitive = p_render_primitive;
	d.rasterization_state = p_rasterization_state;
	d.multisample_state = p_multisample_state;
	d.depth_stencil_state = p_depth_stencil_state;
	d.blend_state = p_blend_state;
	for (uint32_t i = 0; i < p_color_attachments.size(); i++) {
		d.color_attachments.push_back(p_color_attachments[i]);
	}
	d.render_pass = p_render_pass;
	d.render_subpass = p_render_subpass;
	for (uint32_t i = 0; i < p_specialization_constants.size(); i++) {
		d.specialization_constants.push_back(p_specialization_constants[i]);
	}
	_pipeline_request_async(pw);
	return PipelineID(pw);
}

// Starts the asynchronous creation of a deferred pipeline if a slot is free, or
// queues it (counted as pending) until one frees. Both pipeline types share the
// browser's compilation threads, so they share the slots.
void RenderingDeviceDriverWebGPU::_pipeline_request_async(WGPipelineWrapper *p_pipeline) {
	if (_async_pipelines.in_flight >= _async_pipelines.max) {
		p_pipeline->queued = true;
		p_pipeline->async_pending++; // Not ready yet, and kept alive until it leaves the queue.
		_async_pipelines.queue.push_back({ this, p_pipeline });
		return;
	}
	WGPipelineWrapper::Deferred *d = p_pipeline->deferred;
	const bool ok = p_pipeline->type == WGPipelineWrapper::RENDER
			? _render_pipeline_build(p_pipeline, d->vertex_format, d->render_primitive, d->rasterization_state, d->multisample_state, d->depth_stencil_state, d->blend_state, d->color_attachments, d->render_pass, d->render_subpass, d->specialization_constants, true)
			: _compute_pipeline_build(p_pipeline, d->specialization_constants, true);
	if (!ok) {
		// Preparation (e.g. specialization) failed before submitting a job.
		p_pipeline->build_failed = true;
		p_pipeline->deferred = nullptr;
		delete d;
	}
}

// Compiles it next: a bind needs it now, as native compiles a pipeline whose
// draw is waiting at high priority.
void RenderingDeviceDriverWebGPU::_pipeline_bump_async_priority(WGPipelineWrapper *p_pipeline) {
	if (!p_pipeline->queued) {
		return;
	}
	for (uint32_t i = 1; i < _async_pipelines.queue.size(); i++) {
		const WGQueuedPipeline job = _async_pipelines.queue[i];
		if (job.pipeline == p_pipeline) {
			_async_pipelines.queue.remove_at(i);
			_async_pipelines.queue.insert(0, job);
			break;
		}
	}
}

void RenderingDeviceDriverWebGPU::_pipeline_pump_async() {
	while (_async_pipelines.in_flight < _async_pipelines.max && !_async_pipelines.queue.is_empty()) {
		const WGQueuedPipeline job = _async_pipelines.queue[0];
		WGPipelineWrapper *pw = job.pipeline;
		_async_pipelines.queue.remove_at(0);
		pw->queued = false;
		pw->async_pending--;
		if (pw->freed) {
			if (pw->async_pending == 0) {
				delete pw;
			}
		} else if (pw->deferred) { // Not built synchronously by a bind meanwhile.
			job.owner->_pipeline_request_async(pw);
		}
	}
}

bool RenderingDeviceDriverWebGPU::render_pipeline_is_ready(PipelineID p_pipeline) {
	WGPipelineWrapper *pw = (WGPipelineWrapper *)(p_pipeline.id);
	_pipeline_bump_async_priority(pw);
	// Readiness reports whether compilation is still pending. A terminal
	// failure is settled; bind will skip it without requesting another frame.
	return pw->build_failed || !pw->deferred || pw->async_pending == 0;
}

void RenderingDeviceDriverWebGPU::_render_pipeline_create_async(WGPipelineWrapper *p_pipeline, const WGPURenderPipelineDescriptor &p_desc, WGPURenderPipeline *r_handle) {
	WGPUCreateRenderPipelineAsyncCallbackInfo cb = {};
	cb.mode = WGPUCallbackMode_AllowSpontaneous;
	cb.callback = _render_pipeline_created;
	cb.userdata1 = p_pipeline;
	cb.userdata2 = r_handle;
	p_pipeline->async_pending++;
	_async_pipelines.in_flight++;
	wgpuDeviceCreateRenderPipelineAsync(device, &p_desc, cb);
}

static bool _pipeline_accept_async_result(WGPipelineWrapper *p_pipeline, WGPUCreatePipelineAsyncStatus p_status, WGPUStringView p_message) {
	if (p_pipeline->freed || !p_pipeline->deferred || p_pipeline->build_failed) {
		return false; // Discard a late result after free, synchronous build or sibling failure.
	}
	if (p_status == WGPUCreatePipelineAsyncStatus_ValidationError) {
		// A synchronous retry would just return an invalid pipeline. The
		// descriptor may still be in use by a spontaneous callback's caller;
		// let the next bind or pipeline_free() dispose of it.
		p_pipeline->build_failed = true;
		const int length = p_message.length == WGPU_STRLEN ? -1 : int(p_message.length);
		ERR_PRINT(vformat("WebGPU: pipeline validation failed: %s", p_message.data ? String::utf8(p_message.data, length) : String()));
	}
	// Preserve the existing synchronous fallback for a transient failure.
	return p_status == WGPUCreatePipelineAsyncStatus_Success;
}

void RenderingDeviceDriverWebGPU::_render_pipeline_created(WGPUCreatePipelineAsyncStatus p_status, WGPURenderPipeline p_handle, WGPUStringView p_message, void *p_userdata1, void *p_userdata2) {
	WGPipelineWrapper *pw = (WGPipelineWrapper *)p_userdata1;
	WGPURenderPipeline *slot = (WGPURenderPipeline *)p_userdata2;
	pw->async_pending--;
	_async_pipelines.in_flight--;
	if (_pipeline_accept_async_result(pw, p_status, p_message) && p_handle && !*slot) {
		*slot = p_handle;
	} else if (p_handle) {
		wgpuRenderPipelineRelease(p_handle);
	}
	if (pw->freed && pw->async_pending == 0) {
		delete pw;
	}
	_pipeline_pump_async();
	web_jspi_wake(); // A bind may be waiting for it.
}

bool RenderingDeviceDriverWebGPU::_pipeline_build(WGPipelineWrapper *p_pipeline) {
	// Where the browser can run the main loop through a promise (JSPI), wait for
	// the asynchronous creation instead of compiling it again synchronously --
	// but not while the frame holds a swap chain texture: the browser may drop it
	// when it composites a frame meanwhile, and the commands recorded against it
	// would then reference a destroyed texture. Nor while a canvas was resized
	// and not presented since: resizing clears the canvas, so the browser would
	// composite it blank (black, or on Safari the old frame stretched) meanwhile.
	const int pipeline_type = p_pipeline->type == WGPipelineWrapper::RENDER ? 0 : 1;
	while (p_pipeline->deferred && !p_pipeline->build_failed && p_pipeline->async_pending > 0 && !_swapchain_texture_held &&
			!_swapchain_unpresented && !context_driver->any_surface_needs_resize() && web_jspi_can_wait()) {
		_pipeline_bump_async_priority(p_pipeline); // A bind needs it now: compile it next.
		web_boot_trace_note(WEB_BOOT_TRACE_PIPELINE_WAIT, pipeline_type);
		web_jspi_wait();
	}
	WGPipelineWrapper::Deferred *d = p_pipeline->deferred;
	if (!d || p_pipeline->build_failed) {
		p_pipeline->deferred = nullptr;
		delete d;
		return !p_pipeline->build_failed;
	}
	const bool built = p_pipeline->type == WGPipelineWrapper::RENDER
			? (p_pipeline->render_handle && (!p_pipeline->is_strip || p_pipeline->render_handle_u16))
			: p_pipeline->compute_handle != nullptr;
	if (built) { // The asynchronous creation already finished.
		p_pipeline->deferred = nullptr;
		delete d;
		return true;
	}
	if (p_pipeline->async_pending > 0) {
		int flags = pipeline_type;
		if (_swapchain_texture_held) {
			flags |= 4;
		}
		if (_swapchain_unpresented) {
			flags |= 8;
		}
		if (context_driver->any_surface_needs_resize()) {
			flags |= 16;
		}
		web_boot_trace_note(WEB_BOOT_TRACE_PIPELINE_SYNC_BUILD, flags);
	}
	p_pipeline->deferred = nullptr;
	const bool ok = p_pipeline->type == WGPipelineWrapper::RENDER
			? _render_pipeline_build(p_pipeline, d->vertex_format, d->render_primitive, d->rasterization_state, d->multisample_state, d->depth_stencil_state, d->blend_state, d->color_attachments, d->render_pass, d->render_subpass, d->specialization_constants)
			: _compute_pipeline_build(p_pipeline, d->specialization_constants);
	p_pipeline->build_failed = !ok;
	delete d;
	return ok;
}

bool RenderingDeviceDriverWebGPU::_render_pipeline_build(WGPipelineWrapper *p_pipeline, VertexFormatID p_vertex_format, RenderPrimitive p_render_primitive, const PipelineRasterizationState &p_rasterization_state, const PipelineMultisampleState &p_multisample_state, const PipelineDepthStencilState &p_depth_stencil_state, const PipelineColorBlendState &p_blend_state, VectorView<int32_t> p_color_attachments, RenderPassID p_render_pass, uint32_t p_render_subpass, VectorView<PipelineSpecializationConstant> p_specialization_constants, bool p_async) {
	WGShader *shader = p_pipeline->shader;
	ERR_FAIL_COND_V(!_shader_ensure_built(shader), false);
	if (!p_async) {
		_creation_stats.render_pipelines++;
	}
	WGScopedMs timer(_creation_stats.render_pipeline_ms);
	WGVertexFormat *vf = p_vertex_format.id ? (WGVertexFormat *)(p_vertex_format.id) : nullptr;
	WGRenderPass *rp = (WGRenderPass *)(p_render_pass.id);
	const WGRenderPass::SubpassInfo &subpass = rp->subpasses[p_render_subpass];

	// --- Specialization constants ---
	// Each stage independently retains SPIR-V if its constants were frozen.
	// A WGSL override in the other stage must not suppress retranslation.
	WGPUShaderModule vertex_module = shader->stage_modules[SHADER_STAGE_VERTEX];
	WGPUShaderModule fragment_module = shader->stage_modules[SHADER_STAGE_FRAGMENT];
	WGPUShaderModule specialized_vertex = nullptr;
	WGPUShaderModule specialized_fragment = nullptr;

	// Build per-stage WGPUConstantEntry arrays from specialization constants.
	// WebGPU requires that every constant key passed to a stage actually exists
	// as an @id(N) override in that stage's module — unlike Vulkan which silently
	// ignores unknown spec constant IDs. So we filter by stage_override_ids.
	LocalVector<WGPUConstantEntry> vertex_constants;
	LocalVector<WGPUConstantEntry> frag_constants;
	LocalVector<CharString> constant_key_storage; // keep key strings alive
	if (p_specialization_constants.size() > 0) {
		const bool frozen_vertex = !shader->stage_spirv[SHADER_STAGE_VERTEX].is_empty();
		const bool frozen_fragment = !shader->stage_spirv[SHADER_STAGE_FRAGMENT].is_empty();
		const HashSet<uint32_t> &vtx_ids = shader->stage_override_ids[SHADER_STAGE_VERTEX];
		const HashSet<uint32_t> &frg_ids = shader->stage_override_ids[SHADER_STAGE_FRAGMENT];
		for (uint32_t i = 0; i < p_specialization_constants.size(); i++) {
			const PipelineSpecializationConstant &sc = p_specialization_constants[i];
			const bool in_vtx = !frozen_vertex && vtx_ids.has(sc.constant_id);
			const bool in_frg = !frozen_fragment && frg_ids.has(sc.constant_id);
			if (!in_vtx && !in_frg) {
				continue; // This constant ID doesn't exist in any stage's WGSL.
			}
			WGPUConstantEntry entry = {};
			String key_str = itos(sc.constant_id);
			CharString key_cs = key_str.utf8();
			constant_key_storage.push_back(key_cs);
			entry.key = { constant_key_storage[constant_key_storage.size() - 1].get_data(), WGPU_STRLEN };
			switch (sc.type) {
				case PIPELINE_SPECIALIZATION_CONSTANT_TYPE_BOOL:
					entry.value = sc.bool_value ? 1.0 : 0.0;
					break;
				case PIPELINE_SPECIALIZATION_CONSTANT_TYPE_INT:
					entry.value = (double)sc.int_value;
					break;
				case PIPELINE_SPECIALIZATION_CONSTANT_TYPE_FLOAT:
					entry.value = (double)sc.float_value;
					break;
			}
			if (in_vtx) {
				vertex_constants.push_back(entry);
			}
			if (in_frg) {
				frag_constants.push_back(entry);
			}
		}

		if (frozen_vertex) {
			specialized_vertex = _create_module_with_spec_constants(
					shader->stage_spirv[SHADER_STAGE_VERTEX], p_specialization_constants, SHADER_STAGE_VERTEX, shader);
			ERR_FAIL_NULL_V_MSG(specialized_vertex, false, "WebGPU: vertex specialization failed.");
			vertex_module = specialized_vertex;
		}
		if (frozen_fragment) {
			specialized_fragment = _create_module_with_spec_constants(
					shader->stage_spirv[SHADER_STAGE_FRAGMENT], p_specialization_constants, SHADER_STAGE_FRAGMENT, shader);
			if (!specialized_fragment) {
				if (specialized_vertex) {
					wgpuShaderModuleRelease(specialized_vertex);
				}
				ERR_FAIL_V_MSG(false, "WebGPU: fragment specialization failed.");
			}
			fragment_module = specialized_fragment;
		}
	}

	// --- Vertex state ---
	LocalVector<WGPUVertexBufferLayout> vb_layouts;
	LocalVector<WGPUVertexAttribute> vb_attrs;
	if (vf && !vf->attributes.is_empty()) {
		// Group attributes by binding, counting totals first.
		HashMap<uint32_t, uint32_t> binding_attr_count;
		for (const WGVertexFormat::Attribute &a : vf->attributes) {
			binding_attr_count[a.binding]++;
		}
		uint32_t total_attrs = vf->attributes.size();
		vb_attrs.resize(total_attrs); // Pre-allocate — no reallocation after this.

		// Determine start index per binding.
		HashMap<uint32_t, uint32_t> binding_start;
		uint32_t pos = 0;
		for (uint32_t b = 0; b < vf->bindings.size(); b++) {
			if (binding_attr_count.has(b)) {
				binding_start[b] = pos;
				pos += binding_attr_count[b];
			}
		}

		// Fill attrs per binding.
		HashMap<uint32_t, uint32_t> fill_pos;
		for (const WGVertexFormat::Attribute &a : vf->attributes) {
			uint32_t idx = binding_start[a.binding] + (fill_pos.has(a.binding) ? fill_pos[a.binding]++ : (fill_pos[a.binding] = 1, 0));
			vb_attrs[idx].format = a.format;
			vb_attrs[idx].offset = a.offset;
			vb_attrs[idx].shaderLocation = a.location;
		}

		// (debug removed)

		// Build layouts (one per binding that has attributes).
		for (uint32_t b = 0; b < vf->bindings.size(); b++) {
			if (!binding_attr_count.has(b)) {
				continue;
			}
			WGPUVertexBufferLayout layout = {};
			layout.arrayStride = vf->bindings[b].stride;
			layout.stepMode = vf->bindings[b].step_mode;
			layout.attributeCount = binding_attr_count[b];
			layout.attributes = vb_attrs.ptr() + binding_start[b];
			vb_layouts.push_back(layout);
		}
	}

	WGPUVertexState vertex_state = {};
	vertex_state.module = vertex_module;
	vertex_state.entryPoint = { "main", WGPU_STRLEN };
	vertex_state.bufferCount = vb_layouts.size();
	vertex_state.buffers = vb_layouts.ptr();
	if (!vertex_constants.is_empty()) {
		vertex_state.constantCount = vertex_constants.size();
		vertex_state.constants = vertex_constants.ptr();
	}

	// --- Primitive state ---
	WGPUPrimitiveState primitive = {};
	bool is_strip = false;
	switch (p_render_primitive) {
		case RENDER_PRIMITIVE_POINTS:
			primitive.topology = WGPUPrimitiveTopology_PointList;
			break;
		case RENDER_PRIMITIVE_LINES:
		case RENDER_PRIMITIVE_LINES_WITH_ADJACENCY:
			primitive.topology = WGPUPrimitiveTopology_LineList;
			break;
		case RENDER_PRIMITIVE_LINESTRIPS:
		case RENDER_PRIMITIVE_LINESTRIPS_WITH_ADJACENCY:
			primitive.topology = WGPUPrimitiveTopology_LineStrip;
			is_strip = true;
			break;
		case RENDER_PRIMITIVE_TRIANGLES:
		case RENDER_PRIMITIVE_TRIANGLES_WITH_ADJACENCY:
			primitive.topology = WGPUPrimitiveTopology_TriangleList;
			break;
		case RENDER_PRIMITIVE_TRIANGLE_STRIPS:
		case RENDER_PRIMITIVE_TRIANGLE_STRIPS_WITH_AJACENCY:
		case RENDER_PRIMITIVE_TRIANGLE_STRIPS_WITH_RESTART_INDEX:
			primitive.topology = WGPUPrimitiveTopology_TriangleStrip;
			is_strip = true;
			break;
		default:
			primitive.topology = WGPUPrimitiveTopology_TriangleList;
			break;
	}
	if (is_strip) {
		primitive.stripIndexFormat = WGPUIndexFormat_Uint32;
	}
	switch (p_rasterization_state.cull_mode) {
		case POLYGON_CULL_FRONT:
			primitive.cullMode = WGPUCullMode_Front;
			break;
		case POLYGON_CULL_BACK:
			primitive.cullMode = WGPUCullMode_Back;
			break;
		default:
			primitive.cullMode = WGPUCullMode_None;
			break;
	}
	primitive.frontFace = (p_rasterization_state.front_face == POLYGON_FRONT_FACE_CLOCKWISE)
			? WGPUFrontFace_CW
			: WGPUFrontFace_CCW;

	// --- Multisample state ---
	WGPUMultisampleState multisample = {};
	multisample.count = _supported_sample_count(p_multisample_state.sample_count);
	multisample.mask = 0xFFFFFFFFu;
	// WebGPU rejects alpha to coverage without MSAA, where Vulkan accepts it and
	// derives the single sample's coverage from alpha. Without it the pixel is
	// kept; the material's alpha scissor still discards below its threshold.
	multisample.alphaToCoverageEnabled = p_multisample_state.enable_alpha_to_coverage && multisample.count > 1;

	// --- Depth/stencil helpers ---
	auto map_compare = [](CompareOperator op) -> WGPUCompareFunction {
		switch (op) {
			case COMPARE_OP_NEVER: return WGPUCompareFunction_Never;
			case COMPARE_OP_LESS: return WGPUCompareFunction_Less;
			case COMPARE_OP_EQUAL: return WGPUCompareFunction_Equal;
			case COMPARE_OP_LESS_OR_EQUAL: return WGPUCompareFunction_LessEqual;
			case COMPARE_OP_GREATER: return WGPUCompareFunction_Greater;
			case COMPARE_OP_NOT_EQUAL: return WGPUCompareFunction_NotEqual;
			case COMPARE_OP_GREATER_OR_EQUAL: return WGPUCompareFunction_GreaterEqual;
			default: return WGPUCompareFunction_Always;
		}
	};
	auto map_stencil_op = [](StencilOperation op) -> WGPUStencilOperation {
		switch (op) {
			case STENCIL_OP_KEEP: return WGPUStencilOperation_Keep;
			case STENCIL_OP_ZERO: return WGPUStencilOperation_Zero;
			case STENCIL_OP_REPLACE: return WGPUStencilOperation_Replace;
			case STENCIL_OP_INCREMENT_AND_CLAMP: return WGPUStencilOperation_IncrementClamp;
			case STENCIL_OP_DECREMENT_AND_CLAMP: return WGPUStencilOperation_DecrementClamp;
			case STENCIL_OP_INVERT: return WGPUStencilOperation_Invert;
			case STENCIL_OP_INCREMENT_AND_WRAP: return WGPUStencilOperation_IncrementWrap;
			case STENCIL_OP_DECREMENT_AND_WRAP: return WGPUStencilOperation_DecrementWrap;
			default: return WGPUStencilOperation_Keep;
		}
	};

	// --- Depth/stencil state ---
	WGPUDepthStencilState ds = {};
	WGPUDepthStencilState *ds_ptr = nullptr;
	if ((int32_t)subpass.depth_stencil_reference.attachment != ATTACHMENT_UNUSED) {
		uint32_t ds_att = (uint32_t)subpass.depth_stencil_reference.attachment;
		ds.format = (ds_att < (uint32_t)rp->attachments.size())
				? _data_format_to_wgpu(rp->attachments[ds_att].format)
				: WGPUTextureFormat_Depth24Plus;

		ds.depthWriteEnabled = p_depth_stencil_state.enable_depth_write
				? WGPUOptionalBool_True
				: WGPUOptionalBool_False;
		ds.depthCompare = p_depth_stencil_state.enable_depth_test
				? map_compare(p_depth_stencil_state.depth_compare_operator)
				: WGPUCompareFunction_Always;

		// Vulkan ignores stencil state when the attachment has no stencil aspect,
		// while WebGPU rejects the pipeline, so leave it disabled there.
		const bool has_stencil = ds.format == WGPUTextureFormat_Depth24PlusStencil8 ||
				ds.format == WGPUTextureFormat_Depth32FloatStencil8 ||
				ds.format == WGPUTextureFormat_Stencil8;
		if (p_depth_stencil_state.enable_stencil && has_stencil) {
			ds.stencilFront.compare = map_compare(p_depth_stencil_state.front_op.compare);
			ds.stencilFront.failOp = map_stencil_op(p_depth_stencil_state.front_op.fail);
			ds.stencilFront.depthFailOp = map_stencil_op(p_depth_stencil_state.front_op.depth_fail);
			ds.stencilFront.passOp = map_stencil_op(p_depth_stencil_state.front_op.pass);
			ds.stencilBack.compare = map_compare(p_depth_stencil_state.back_op.compare);
			ds.stencilBack.failOp = map_stencil_op(p_depth_stencil_state.back_op.fail);
			ds.stencilBack.depthFailOp = map_stencil_op(p_depth_stencil_state.back_op.depth_fail);
			ds.stencilBack.passOp = map_stencil_op(p_depth_stencil_state.back_op.pass);
			ds.stencilReadMask = p_depth_stencil_state.front_op.compare_mask;
			ds.stencilWriteMask = p_depth_stencil_state.front_op.write_mask;
			if (p_depth_stencil_state.front_op.compare_mask != p_depth_stencil_state.back_op.compare_mask ||
					p_depth_stencil_state.front_op.write_mask != p_depth_stencil_state.back_op.write_mask) {
				WARN_PRINT_ONCE("WebGPU: Front and back stencil masks differ, but WebGPU only supports a single mask pair. Back-face masks will be ignored (front-face masks used for both).");
			}
		} else {
			ds.stencilFront = { WGPUCompareFunction_Always, WGPUStencilOperation_Keep, WGPUStencilOperation_Keep, WGPUStencilOperation_Keep };
			ds.stencilBack = { WGPUCompareFunction_Always, WGPUStencilOperation_Keep, WGPUStencilOperation_Keep, WGPUStencilOperation_Keep };
			ds.stencilReadMask = 0xFF;
			ds.stencilWriteMask = 0xFF;
		}
		if (p_rasterization_state.depth_bias_enabled) {
			ds.depthBias = (int32_t)p_rasterization_state.depth_bias_constant_factor;
			ds.depthBiasSlopeScale = p_rasterization_state.depth_bias_slope_factor;
			ds.depthBiasClamp = p_rasterization_state.depth_bias_clamp;
		}
		ds_ptr = &ds;
	}

	// --- Blend factor/op helpers ---
	auto blend_factor = [](BlendFactor f) -> WGPUBlendFactor {
		switch (f) {
			case BLEND_FACTOR_ZERO: return WGPUBlendFactor_Zero;
			case BLEND_FACTOR_ONE: return WGPUBlendFactor_One;
			case BLEND_FACTOR_SRC_COLOR: return WGPUBlendFactor_Src;
			case BLEND_FACTOR_ONE_MINUS_SRC_COLOR: return WGPUBlendFactor_OneMinusSrc;
			case BLEND_FACTOR_DST_COLOR: return WGPUBlendFactor_Dst;
			case BLEND_FACTOR_ONE_MINUS_DST_COLOR: return WGPUBlendFactor_OneMinusDst;
			case BLEND_FACTOR_SRC_ALPHA: return WGPUBlendFactor_SrcAlpha;
			case BLEND_FACTOR_ONE_MINUS_SRC_ALPHA: return WGPUBlendFactor_OneMinusSrcAlpha;
			case BLEND_FACTOR_DST_ALPHA: return WGPUBlendFactor_DstAlpha;
			case BLEND_FACTOR_ONE_MINUS_DST_ALPHA: return WGPUBlendFactor_OneMinusDstAlpha;
			case BLEND_FACTOR_CONSTANT_COLOR: return WGPUBlendFactor_Constant;
			case BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR: return WGPUBlendFactor_OneMinusConstant;
			case BLEND_FACTOR_CONSTANT_ALPHA: return WGPUBlendFactor_Constant;
			case BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA: return WGPUBlendFactor_OneMinusConstant;
			case BLEND_FACTOR_SRC_ALPHA_SATURATE: return WGPUBlendFactor_SrcAlphaSaturated;
			default: return WGPUBlendFactor_Zero;
		}
	};
	auto blend_op = [](BlendOperation op) -> WGPUBlendOperation {
		switch (op) {
			case BLEND_OP_ADD: return WGPUBlendOperation_Add;
			case BLEND_OP_SUBTRACT: return WGPUBlendOperation_Subtract;
			case BLEND_OP_REVERSE_SUBTRACT: return WGPUBlendOperation_ReverseSubtract;
			case BLEND_OP_MINIMUM: return WGPUBlendOperation_Min;
			case BLEND_OP_MAXIMUM: return WGPUBlendOperation_Max;
			default: return WGPUBlendOperation_Add;
		}
	};

	// --- Color targets (one per fragment shader @location()) ---
	uint32_t color_target_count = p_color_attachments.size();
	LocalVector<WGPUColorTargetState> color_targets;
	LocalVector<WGPUBlendState> blend_states;
	color_targets.resize(color_target_count);
	blend_states.resize(color_target_count);
	memset(color_targets.ptr(), 0, sizeof(WGPUColorTargetState) * color_target_count);
	memset(blend_states.ptr(), 0, sizeof(WGPUBlendState) * color_target_count);

	for (uint32_t i = 0; i < color_target_count; i++) {
		// Get texture format from subpass color reference i. A slot without an
		// attachment stays Undefined, a null target: RD (as Vulkan) uses such a
		// pipeline in passes with fewer color attachments (Forward+'s MSAA color
		// pass), and WebGPU only matches them when the extra slots are null.
		WGPUTextureFormat fmt = WGPUTextureFormat_Undefined;
		if (i < (uint32_t)subpass.color_references.size()) {
			int32_t att_idx = subpass.color_references[i].attachment;
			if (att_idx != ATTACHMENT_UNUSED && (uint32_t)att_idx < (uint32_t)rp->attachments.size()) {
				const RDD::Attachment &att_desc = rp->attachments[att_idx];
				fmt = _data_format_to_wgpu(att_desc.format);
				// Mirror the R8/RG8/R16/RG16 → 32-bit promotion in texture_create() for
				// attachments that will also be used as storage textures. Canvas SDF
				// (renderer_canvas_render_rd.cpp) declares R8_UNORM + STORAGE_BIT +
				// COLOR_ATTACHMENT_BIT; the texture gets upgraded to R32Float but the
				// pipeline would otherwise still target R8Unorm → validation mismatch.
				if (att_desc.usage_flags & TEXTURE_USAGE_STORAGE_BIT) {
					fmt = _promote_storage_format(fmt);
				}
				if (fmt == WGPUTextureFormat_Undefined) {
					fmt = WGPUTextureFormat_RGBA8Unorm;
				}
			}
		}
		color_targets[i].format = fmt;
		if (fmt == WGPUTextureFormat_Undefined) {
			continue;
		}

		if (p_color_attachments[i] == ATTACHMENT_UNUSED) {
			color_targets[i].writeMask = WGPUColorWriteMask_None;
			continue;
		}

		// Blend state from p_blend_state.attachments[i].
		if (i < (uint32_t)p_blend_state.attachments.size()) {
			const PipelineColorBlendState::Attachment &ba = p_blend_state.attachments[i];
			WGPUColorWriteMask mask = WGPUColorWriteMask_None;
			if (ba.write_r) { mask |= WGPUColorWriteMask_Red; }
			if (ba.write_g) { mask |= WGPUColorWriteMask_Green; }
			if (ba.write_b) { mask |= WGPUColorWriteMask_Blue; }
			if (ba.write_a) { mask |= WGPUColorWriteMask_Alpha; }
			// Strip alpha writes for ALL pipelines targeting the swap chain format.
			// Chrome ignores CompositeAlphaMode_Opaque and composites alpha=0
			// against a gray/white background. The swap chain (BGRA8Unorm) is the
			// only BGRA render target — internal targets use RGBA formats.
			// Stripping alpha for blended pipelines too ensures the clear value's
			// alpha=1 is never overwritten by shader output.
			if (fmt == WGPUTextureFormat_BGRA8Unorm) {
				mask &= ~WGPUColorWriteMask_Alpha;
				static int _alpha_strip_log = 0;
				if (_alpha_strip_log < 10) {
					[[maybe_unused]] const char *sname = shader->name.utf8().get_data();
					WEBGPU_DIAG({ console.log('[ALPHA-STRIP] Pipeline #' + $0 + ' fmt=BGRA8Unorm mask=' + $1 + ' blend=' + $2 + ' shader=' + UTF8ToString($3)); },
							_alpha_strip_log, (int)mask, ba.enable_blend ? 1 : 0, sname);
					_alpha_strip_log++;
				}
			}
			color_targets[i].writeMask = mask;
			if (ba.enable_blend) {
				// float32-blendable: if the device lacks this feature, blending on
				// float32 render targets causes GPU validation errors. Skip the
				// blend state for these targets — writes still happen (writeMask),
				// but the GPU composites without blending.
				if (!float32_blendable_supported && _is_float32_format(fmt)) {
					static int _f32_blend_skip_log = 0;
					if (_f32_blend_skip_log < 10) {
						[[maybe_unused]] const char *sname = shader->name.utf8().get_data();
						WEBGPU_DIAG({ console.log('[FLOAT32-BLEND-SKIP] Pipeline fmt=' + $0 + ' shader=' + UTF8ToString($1) + ' — device lacks float32-blendable, disabling blend'); },
								(int)fmt, sname);
						_f32_blend_skip_log++;
					}
					// Don't set blend — leave color_targets[i].blend = nullptr.
				} else {
					blend_states[i].color = { blend_op(ba.color_blend_op), blend_factor(ba.src_color_blend_factor), blend_factor(ba.dst_color_blend_factor) };
					blend_states[i].alpha = { blend_op(ba.alpha_blend_op), blend_factor(ba.src_alpha_blend_factor), blend_factor(ba.dst_alpha_blend_factor) };
					color_targets[i].blend = &blend_states[i];
				}
			}
		} else {
			color_targets[i].writeMask = WGPUColorWriteMask_All;
		}
	}

	// A pass without attachments gets an R8 target (_add_empty_pass_target);
	// the pipeline lists it and doesn't write it.
	if (color_target_count == 0 && ds_ptr == nullptr) {
		WGPUColorTargetState empty_target = {};
		empty_target.format = WGPUTextureFormat_R8Unorm;
		empty_target.writeMask = WGPUColorWriteMask_None;
		color_targets.push_back(empty_target);
		color_target_count = 1;
		// The target has one sample; the pass rasterizes without attachments,
		// so the sample count only affects coverage.
		multisample.count = 1;
		multisample.alphaToCoverageEnabled = false;
	}

	// --- Fragment state ---
	WGPUFragmentState frag = {};
	frag.module = fragment_module;
	frag.entryPoint = { "main", WGPU_STRLEN };
	frag.targetCount = color_target_count;
	frag.targets = color_targets.ptr();
	if (!frag_constants.is_empty()) {
		frag.constantCount = frag_constants.size();
		frag.constants = frag_constants.ptr();
	}

	// --- Build and create render pipeline ---
	WGPURenderPipelineDescriptor desc = {};
	desc.layout = shader->pipeline_layout;
	desc.vertex = vertex_state;
	desc.primitive = primitive;
	desc.depthStencil = ds_ptr;
	desc.multisample = multisample;
	if (frag.module) {
		desc.fragment = &frag;
	}

	// Label the pipeline with the shader name + a monotonic id so Dawn's
	// validation error messages (and the JS-side create patch) identify it.
	static int _pcreate_id = 0;
	int _pid = _pcreate_id++;
	String _pipeline_label_str = "pipe#" + itos(_pid) + ":" + shader->name;
	CharString _pipeline_label_cs = _pipeline_label_str.utf8();
	desc.label = { _pipeline_label_cs.get_data(), WGPU_STRLEN };

	WGPipelineWrapper *pw = p_pipeline;
	if (p_async) {
		_render_pipeline_create_async(pw, desc, &pw->render_handle);
	} else {
		WGPURenderPipeline pipeline = wgpuDeviceCreateRenderPipeline(device, &desc);
		if (!pipeline) {
			if (specialized_vertex) wgpuShaderModuleRelease(specialized_vertex);
			if (specialized_fragment) wgpuShaderModuleRelease(specialized_fragment);
			ERR_FAIL_V_MSG(false, "WebGPU: Failed to create render pipeline.");
		}
		if (pw->render_handle) {
			wgpuRenderPipelineRelease(pw->render_handle); // Only the Uint16 variant was missing.
		}
		pw->render_handle = pipeline;
	}
	// A synchronous build after an asynchronous one replaces its modules.
	for (WGPUShaderModule m : { pw->specialized_modules[SHADER_STAGE_VERTEX], pw->specialized_modules[SHADER_STAGE_FRAGMENT] }) {
		if (m) {
			wgpuShaderModuleRelease(m);
		}
	}
	pw->specialized_modules[SHADER_STAGE_VERTEX] = specialized_vertex;
	pw->specialized_modules[SHADER_STAGE_FRAGMENT] = specialized_fragment;
	pw->stencil_reference = p_depth_stencil_state.front_op.reference;
	pw->depth_write = ds_ptr != nullptr && p_depth_stencil_state.enable_depth_write;
	pw->is_strip = is_strip;
	if (is_strip) {
		// Create a Uint16 variant — WebGPU bakes stripIndexFormat into the pipeline,
		// but Godot only knows the index format at bind time.
		desc.primitive.stripIndexFormat = WGPUIndexFormat_Uint16;
		if (p_async) {
			_render_pipeline_create_async(pw, desc, &pw->render_handle_u16);
			return true;
		}
		if (pw->render_handle_u16) {
			wgpuRenderPipelineRelease(pw->render_handle_u16);
		}
		pw->render_handle_u16 = wgpuDeviceCreateRenderPipeline(device, &desc);
		// Non-fatal if this fails — Uint32 variant still works for the common case.
		if (!pw->render_handle_u16) {
			WARN_PRINT_ONCE("WebGPU: failed to create Uint16 strip pipeline variant.");
		}
	}
	return true;
}

// =============================================================================
// COMPUTE
// =============================================================================

void RenderingDeviceDriverWebGPU::command_bind_compute_pipeline(CommandBufferID p_cmd_buffer, PipelineID p_pipeline) {
	WGCommandBuffer *cmd = (WGCommandBuffer *)(p_cmd_buffer.id);
	WGPipelineWrapper *pw = (WGPipelineWrapper *)(p_pipeline.id);
	ERR_FAIL_NULL(cmd);
	ERR_FAIL_NULL(pw);
	const bool built = _pipeline_ensure_built(pw);

	// Ensure we're in a compute pass (end any active render pass).
	if (cmd->active_encoder == WGCommandBuffer::RENDER) {
		cmd->end_active_encoder();
	}
	if (cmd->active_encoder != WGCommandBuffer::COMPUTE) {
		_refresh_depth_float_copies(cmd);
		WGPUComputePassDescriptor pass_desc = {};
		cmd->compute_encoder = wgpuCommandEncoderBeginComputePass(cmd->encoder, &pass_desc);
		cmd->active_encoder = WGCommandBuffer::COMPUTE;
	}

	// Keep the pass available for uniform sets shared with the next pipeline.
	if (!built) {
		cmd->render_state.current_pipeline = nullptr;
		return;
	}
	wgpuComputePassEncoderSetPipeline(cmd->compute_encoder, pw->compute_handle);
	cmd->render_state.current_pipeline = pw;

	// Pre-bind empty bind groups at pipeline layout gap slots.
	if (pw->shader) {
		for (uint32_t gap_idx : pw->shader->gap_bind_group_indices) {
			wgpuComputePassEncoderSetBindGroup(cmd->compute_encoder, gap_idx, empty_bind_group, 0, nullptr);
		}
	}
}

void RenderingDeviceDriverWebGPU::command_bind_compute_uniform_sets(CommandBufferID p_cmd_buffer, VectorView<UniformSetID> p_uniform_sets, ShaderID p_shader, uint32_t p_first_set_index, uint32_t p_set_count, uint32_t p_dynamic_offsets) {
	WGCommandBuffer *cmd = (WGCommandBuffer *)(p_cmd_buffer.id);
	ERR_FAIL_NULL(cmd);
	ERR_FAIL_COND(!cmd->compute_encoder);

	// RD may reuse these sets on the next bind even if this pipeline failed.
	WGShader *pipeline_shader = cmd->render_state.current_pipeline ? cmd->render_state.current_pipeline->shader : (WGShader *)p_shader.id;

	// Task 7.5: mirror the render path's dynamic offset unpacking.
	static constexpr uint32_t MAX_DYNAMIC_BUFFERS = 8;
	uint32_t dyn_shift = 0;

	for (uint32_t i = 0; i < p_set_count; i++) {
		WGUniformSet *us = (WGUniformSet *)(p_uniform_sets[i].id);
		if (us && us->handle) {
			uint32_t set_idx = p_first_set_index + i;
			WGPUBindGroup bg_to_bind = _get_compatible_bind_group(us, pipeline_shader, set_idx);

			uint32_t set_dyn_offsets[MAX_DYNAMIC_BUFFERS] = {};
			uint32_t num_dyn = us->dynamic_buffers.size();
			if (num_dyn > MAX_DYNAMIC_BUFFERS) {
				num_dyn = MAX_DYNAMIC_BUFFERS;
			}
			for (uint32_t j = 0; j < num_dyn; j++) {
				uint32_t frame_idx = (p_dynamic_offsets >> dyn_shift) & 0xFu;
				dyn_shift += 4u;
				const WGBuffer *dbuf = us->dynamic_buffers[j];
				set_dyn_offsets[j] = (uint32_t)(frame_idx * (dbuf ? dbuf->per_frame_size : 0));
			}

			const bool is_pc_merged = (pipeline_shader && pipeline_shader->push_constant_size > 0 &&
					set_idx == pipeline_shader->push_constant_bind_group &&
					pipeline_shader->merged_pc_group_layout != nullptr);

			if (is_pc_merged) {
				// Save material offsets; _flush_push_constants preserves them each dispatch.
				cmd->pc_group_material_dyn_count = num_dyn;
				for (uint32_t j = 0; j < num_dyn && j < WGCommandBuffer::MAX_PC_GROUP_MATERIAL_DYN; j++) {
					cmd->pc_group_material_dyn_offsets[j] = set_dyn_offsets[j];
				}
				if (num_dyn < MAX_DYNAMIC_BUFFERS) {
					set_dyn_offsets[num_dyn] = cmd->last_flushed_pc_offset;
					num_dyn++;
				}
				cmd->current_pc_bind_group = bg_to_bind;
				wgpuComputePassEncoderSetBindGroup(cmd->compute_encoder, set_idx, bg_to_bind, num_dyn, set_dyn_offsets);
			} else if (pipeline_shader && pipeline_shader->push_constant_size > 0 &&
					set_idx == pipeline_shader->push_constant_bind_group) {
				cmd->current_pc_bind_group = nullptr;
				cmd->pc_group_material_dyn_count = 0;
				wgpuComputePassEncoderSetBindGroup(cmd->compute_encoder, set_idx, bg_to_bind, num_dyn, num_dyn ? set_dyn_offsets : nullptr);
			} else {
				wgpuComputePassEncoderSetBindGroup(cmd->compute_encoder, set_idx, bg_to_bind, num_dyn, num_dyn ? set_dyn_offsets : nullptr);
			}
			// Save full state for mid-pass restart on ring overflow.
			if (set_idx < WGCommandBuffer::MAX_BIND_GROUPS) {
				auto &bs = cmd->last_bound_state[set_idx];
				bs.group = bg_to_bind;
				bs.uniform_set = us;
				bs.dynamic_offset_count = num_dyn;
				for (uint32_t j = 0; j < num_dyn && j < WGCommandBuffer::MAX_BIND_GROUP_DYN_OFFSETS; j++) {
					bs.dynamic_offsets[j] = set_dyn_offsets[j];
				}
			}
		}
	}
}

void RenderingDeviceDriverWebGPU::command_compute_dispatch(CommandBufferID p_cmd_buffer, uint32_t p_x_groups, uint32_t p_y_groups, uint32_t p_z_groups) {
	WGCommandBuffer *cmd = (WGCommandBuffer *)(p_cmd_buffer.id);
	ERR_FAIL_NULL(cmd);
	ERR_FAIL_COND(!cmd->compute_encoder);

	WGPipelineWrapper *pw = cmd->render_state.current_pipeline;
	if (!pw) {
		return;
	}
	_sync_atomic_image_buffers_for_compute_dispatch(cmd, false);

	_flush_push_constants(cmd, pw->shader);

	wgpuComputePassEncoderDispatchWorkgroups(cmd->compute_encoder, p_x_groups, p_y_groups, p_z_groups);
	_sync_atomic_image_buffers_for_compute_dispatch(cmd, true);
	_sync_rw_storage_texture_shadows_after_compute_dispatch(cmd);
}

void RenderingDeviceDriverWebGPU::command_compute_dispatch_indirect(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset) {
	WGCommandBuffer *cmd = (WGCommandBuffer *)(p_cmd_buffer.id);
	WGBuffer *indirect = (WGBuffer *)(p_indirect_buffer.id);
	ERR_FAIL_NULL(cmd);
	ERR_FAIL_NULL(indirect);
	ERR_FAIL_COND(!cmd->compute_encoder);

	WGPipelineWrapper *pw = cmd->render_state.current_pipeline;
	if (!pw) {
		return;
	}
	_sync_atomic_image_buffers_for_compute_dispatch(cmd, false);

	_flush_push_constants(cmd, pw->shader);

	wgpuComputePassEncoderDispatchWorkgroupsIndirect(cmd->compute_encoder, indirect->handle, p_offset);
	_sync_atomic_image_buffers_for_compute_dispatch(cmd, true);
	_sync_rw_storage_texture_shadows_after_compute_dispatch(cmd);
}

RDD::PipelineID RenderingDeviceDriverWebGPU::compute_pipeline_create(ShaderID p_shader, VectorView<PipelineSpecializationConstant> p_specialization_constants) {
	WGShader *shader = (WGShader *)(p_shader.id);
	ERR_FAIL_COND_V(!shader, PipelineID());
	WGPipelineWrapper *pw = new WGPipelineWrapper();
	pw->type = WGPipelineWrapper::COMPUTE;
	pw->shader = shader;
	pw->deferred = new WGPipelineWrapper::Deferred();
	for (uint32_t i = 0; i < p_specialization_constants.size(); i++) {
		pw->deferred->specialization_constants.push_back(p_specialization_constants[i]);
	}
	_pipeline_request_async(pw);
	return PipelineID(pw);
}

void RenderingDeviceDriverWebGPU::_compute_pipeline_create_async(WGPipelineWrapper *p_pipeline, const WGPUComputePipelineDescriptor &p_desc) {
	WGPUCreateComputePipelineAsyncCallbackInfo cb = {};
	cb.mode = WGPUCallbackMode_AllowSpontaneous;
	cb.callback = _compute_pipeline_created;
	cb.userdata1 = p_pipeline;
	p_pipeline->async_pending++;
	_async_pipelines.in_flight++;
	wgpuDeviceCreateComputePipelineAsync(device, &p_desc, cb);
}

void RenderingDeviceDriverWebGPU::_compute_pipeline_created(WGPUCreatePipelineAsyncStatus p_status, WGPUComputePipeline p_handle, WGPUStringView p_message, void *p_userdata1, void *p_userdata2) {
	WGPipelineWrapper *pw = (WGPipelineWrapper *)p_userdata1;
	pw->async_pending--;
	_async_pipelines.in_flight--;
	if (_pipeline_accept_async_result(pw, p_status, p_message) && p_handle && !pw->compute_handle) {
		pw->compute_handle = p_handle;
	} else if (p_handle) {
		wgpuComputePipelineRelease(p_handle);
	}
	if (pw->freed && pw->async_pending == 0) {
		delete pw;
	}
	_pipeline_pump_async();
	web_jspi_wake(); // A bind may be waiting for it.
}

bool RenderingDeviceDriverWebGPU::_compute_pipeline_build(WGPipelineWrapper *p_pipeline, VectorView<PipelineSpecializationConstant> p_specialization_constants, bool p_async) {
	WGShader *shader = p_pipeline->shader;
	ERR_FAIL_COND_V(!_shader_ensure_built(shader), false);
	if (!p_async) {
		_creation_stats.compute_pipelines++;
	}
	WGScopedMs timer(_creation_stats.compute_pipeline_ms);
	ERR_FAIL_COND_V_MSG(!shader->stage_modules[SHADER_STAGE_COMPUTE], false,
			"WebGPU: compute_pipeline_create called with a shader that has no compute stage.");

	// Specialization constants: override path or legacy module-patching path.
	WGPUShaderModule compute_module = shader->stage_modules[SHADER_STAGE_COMPUTE];
	WGPUShaderModule specialized_compute = nullptr;
	LocalVector<WGPUConstantEntry> compute_constants;
	LocalVector<CharString> compute_key_storage;
	bool use_override_path = shader->has_override_declarations;
	if (p_specialization_constants.size() > 0) {
		if (use_override_path) {
			const HashSet<uint32_t> &cmp_ids = shader->stage_override_ids[SHADER_STAGE_COMPUTE];
			for (uint32_t i = 0; i < p_specialization_constants.size(); i++) {
				const PipelineSpecializationConstant &sc = p_specialization_constants[i];
				if (!cmp_ids.has(sc.constant_id)) {
					continue; // This constant ID doesn't exist in the compute stage's WGSL.
				}
				WGPUConstantEntry entry = {};
				String key_str = itos(sc.constant_id);
				CharString key_cs = key_str.utf8();
				compute_key_storage.push_back(key_cs);
				entry.key = { compute_key_storage[compute_key_storage.size() - 1].get_data(), WGPU_STRLEN };
				switch (sc.type) {
					case PIPELINE_SPECIALIZATION_CONSTANT_TYPE_BOOL:
						entry.value = sc.bool_value ? 1.0 : 0.0;
						break;
					case PIPELINE_SPECIALIZATION_CONSTANT_TYPE_INT:
						entry.value = (double)sc.int_value;
						break;
					case PIPELINE_SPECIALIZATION_CONSTANT_TYPE_FLOAT:
						entry.value = (double)sc.float_value;
						break;
				}
				compute_constants.push_back(entry);
			}
		} else if (!shader->stage_spirv[SHADER_STAGE_COMPUTE].is_empty()) {
			specialized_compute = _create_module_with_spec_constants(
					shader->stage_spirv[SHADER_STAGE_COMPUTE], p_specialization_constants, SHADER_STAGE_COMPUTE, shader);
			ERR_FAIL_NULL_V_MSG(specialized_compute, false, "WebGPU: compute specialization failed.");
			compute_module = specialized_compute;
		}
	}

	WGPUComputePipelineDescriptor desc = {};
	desc.layout = shader->pipeline_layout;
	desc.compute.module = compute_module;
	desc.compute.entryPoint = { "main", WGPU_STRLEN };
	if (use_override_path && !compute_constants.is_empty()) {
		desc.compute.constantCount = compute_constants.size();
		desc.compute.constants = compute_constants.ptr();
	}

	// Label the pipeline with the shader name + a monotonic id, like render ones.
	static int _cpcreate_id = 0;
	int _cp_id = _cpcreate_id++;
	String _pipeline_label_str = "computepipe#" + itos(_cp_id) + ":" + shader->name;
	CharString _pipeline_label_cs = _pipeline_label_str.utf8();
	desc.label = { _pipeline_label_cs.get_data(), WGPU_STRLEN };

	// A synchronous build after an asynchronous one replaces its module.
	if (p_pipeline->specialized_modules[SHADER_STAGE_COMPUTE]) {
		wgpuShaderModuleRelease(p_pipeline->specialized_modules[SHADER_STAGE_COMPUTE]);
	}
	p_pipeline->specialized_modules[SHADER_STAGE_COMPUTE] = specialized_compute;

	if (p_async) {
		_compute_pipeline_create_async(p_pipeline, desc);
		return true;
	}

	WGPUComputePipeline pipeline = wgpuDeviceCreateComputePipeline(device, &desc);
	if (!pipeline) {
		ERR_FAIL_V_MSG(false, "WebGPU: Failed to create compute pipeline.");
	}

	p_pipeline->compute_handle = pipeline;
	return true;
}

// =============================================================================
// QUERIES
// =============================================================================

RDD::QueryPoolID RenderingDeviceDriverWebGPU::timestamp_query_pool_create(uint32_t p_query_count) {
	WGQueryPool *pool = new WGQueryPool();
	pool->count = p_query_count;
	pool->cpu_results = (uint64_t *)memalloc(sizeof(uint64_t) * p_query_count);
	memset(pool->cpu_results, 0, sizeof(uint64_t) * p_query_count);

	if (!timestamp_supported) {
		// No hardware timestamp support — return a dummy pool that returns zeros.
		pool->is_real = false;
		return QueryPoolID(pool);
	}

	// Create query set.
	WGPUQuerySetDescriptor qs_desc = {};
	qs_desc.type = WGPUQueryType_Timestamp;
	// One spare slot past count takes the end-of-pass write of command_timestamp_write.
	qs_desc.count = p_query_count + 1;
	pool->handle = wgpuDeviceCreateQuerySet(device, &qs_desc);
	if (!pool->handle) {
		WARN_PRINT("WebGPU: Failed to create timestamp query set, falling back to dummy timestamps.");
		pool->is_real = false;
		return QueryPoolID(pool);
	}

	// Create resolve buffer (GPU-side, receives resolved query results).
	uint64_t buf_size = sizeof(uint64_t) * p_query_count;
	{
		WGPUBufferDescriptor bd = {};
		bd.size = buf_size;
		bd.usage = WGPUBufferUsage_QueryResolve | WGPUBufferUsage_CopySrc;
		pool->resolve_buffer = wgpuDeviceCreateBuffer(device, &bd);
	}

	// Create readback buffer (CPU-readable staging buffer).
	{
		WGPUBufferDescriptor bd = {};
		bd.size = buf_size;
		bd.usage = WGPUBufferUsage_CopyDst | WGPUBufferUsage_MapRead;
		pool->readback_buffer = wgpuDeviceCreateBuffer(device, &bd);
	}

	if (!pool->resolve_buffer || !pool->readback_buffer) {
		WARN_PRINT("WebGPU: Failed to create timestamp resolve/readback buffers.");
		if (pool->handle) { _wgpu_query_set_free(pool->handle); pool->handle = nullptr; }
		if (pool->resolve_buffer) { _wgpu_buffer_free(pool->resolve_buffer); pool->resolve_buffer = nullptr; }
		if (pool->readback_buffer) { _wgpu_buffer_free(pool->readback_buffer); pool->readback_buffer = nullptr; }
		pool->is_real = false;
		return QueryPoolID(pool);
	}

	pool->is_real = true;
	return QueryPoolID(pool);
}

void RenderingDeviceDriverWebGPU::timestamp_query_pool_free(QueryPoolID p_pool_id) {
	WGQueryPool *pool = (WGQueryPool *)(p_pool_id.id);
	if (!pool) {
		return;
	}

	// If an async readback callback is in flight, mark freed and let
	// the callback handle cleanup (use-after-free prevention).
	if (pool->readback_pending) {
		pool->freed = true;
		return;
	}

	if (pool->handle) {
		_wgpu_query_set_free(pool->handle);
	}
	if (pool->resolve_buffer) {
		_wgpu_buffer_free(pool->resolve_buffer);
	}
	if (pool->readback_buffer) {
		_wgpu_buffer_free(pool->readback_buffer);
	}
	if (pool->cpu_results) {
		memfree(pool->cpu_results);
	}
	delete pool;
}

void RenderingDeviceDriverWebGPU::timestamp_query_pool_get_results(QueryPoolID p_pool_id, uint32_t p_query_count, uint64_t *r_results) {
	WGQueryPool *pool = (WGQueryPool *)(p_pool_id.id);
	if (!pool || !pool->is_real) {
		memset(r_results, 0, sizeof(uint64_t) * p_query_count);
		return;
	}

	// Copy from the CPU shadow buffer (populated by the async readback callback).
	uint32_t copy_count = MIN(p_query_count, pool->count);
	memcpy(r_results, pool->cpu_results, sizeof(uint64_t) * copy_count);
	if (p_query_count > copy_count) {
		memset(r_results + copy_count, 0, sizeof(uint64_t) * (p_query_count - copy_count));
	}
}

uint64_t RenderingDeviceDriverWebGPU::timestamp_query_result_to_time(uint64_t p_result) {
	return p_result; // WebGPU timestamps are already in nanoseconds.
}

void RenderingDeviceDriverWebGPU::command_timestamp_query_pool_reset(CommandBufferID p_cmd_buffer, QueryPoolID p_pool_id, uint32_t p_query_count) {
	// No-op: WebGPU query sets don't need reset. Resolve happens in command_buffer_end().
}

// Forward declared at the top of the file; defined here.
static void _timestamp_readback_callback(WGPUMapAsyncStatus p_status, WGPUStringView p_message, void *p_userdata1, void *p_userdata2) {
	WGQueryPool *pool = (WGQueryPool *)p_userdata1;
	if (!pool) {
		return;
	}

	// Pool was freed while this async readback was in flight — clean up.
	if (pool->freed) {
		if (pool->readback_buffer) {
			if (p_status == WGPUMapAsyncStatus_Success) {
				wgpuBufferUnmap(pool->readback_buffer);
			}
			_wgpu_buffer_free(pool->readback_buffer);
		}
		if (pool->resolve_buffer) {
			_wgpu_buffer_free(pool->resolve_buffer);
		}
		if (pool->handle) {
			_wgpu_query_set_free(pool->handle);
		}
		if (pool->cpu_results) {
			memfree(pool->cpu_results);
		}
		delete pool;
		return;
	}

	// Stale callback from a cancelled/superseded mapAsync — ignore.
	uint32_t cb_generation = (uint32_t)(uintptr_t)p_userdata2;
	if (cb_generation != pool->map_generation) {
		if (p_status == WGPUMapAsyncStatus_Success) {
			wgpuBufferUnmap(pool->readback_buffer);
		}
		return;
	}

	if (p_status == WGPUMapAsyncStatus_Success) {
		const void *data = wgpuBufferGetConstMappedRange(pool->readback_buffer, 0, sizeof(uint64_t) * pool->count);
		if (data) {
			memcpy(pool->cpu_results, data, sizeof(uint64_t) * pool->count);
		}
		wgpuBufferUnmap(pool->readback_buffer);
		pool->readback_pending = false;
	}
	// On failure/abort: do NOT clear readback_pending.
	// command_buffer_end() handles cleanup and re-issue.
}

void RenderingDeviceDriverWebGPU::command_timestamp_write(CommandBufferID p_cmd_buffer, QueryPoolID p_pool_id, uint32_t p_index) {
	WGQueryPool *pool = (WGQueryPool *)(p_pool_id.id);
	if (!pool || !pool->is_real || p_index >= pool->count) {
		return;
	}

	WGCommandBuffer *cmd = (WGCommandBuffer *)(p_cmd_buffer.id);
	ERR_FAIL_NULL(cmd);

	// Browsers have no GPUCommandEncoder.writeTimestamp; timestamps are only
	// written at pass boundaries. Record this one with an empty compute pass.
	cmd->end_active_encoder();

	WGPUPassTimestampWrites ts_writes = {};
	ts_writes.querySet = pool->handle;
	ts_writes.beginningOfPassWriteIndex = p_index;
	// emdawnwebgpu passes WGPU_QUERY_SET_INDEX_UNDEFINED through as 0xFFFFFFFF, which
	// browsers reject, so the end write goes to the spare slot that is never resolved.
	ts_writes.endOfPassWriteIndex = pool->count;
	WGPUComputePassDescriptor pass_desc = {};
	pass_desc.timestampWrites = &ts_writes;
	WGPUComputePassEncoder pass = wgpuCommandEncoderBeginComputePass(cmd->encoder, &pass_desc);
	wgpuComputePassEncoderEnd(pass);
	wgpuComputePassEncoderRelease(pass);

	// Track this pool so we resolve it in command_buffer_end.
	bool already_tracked = false;
	for (uint32_t i = 0; i < cmd->written_query_pools.size(); i++) {
		if (cmd->written_query_pools[i] == pool) {
			already_tracked = true;
			break;
		}
	}
	if (!already_tracked) {
		cmd->written_query_pools.push_back(pool);
	}
}

// =============================================================================
// LABELS & DEBUG
// =============================================================================

void RenderingDeviceDriverWebGPU::command_begin_label(CommandBufferID p_cmd_buffer, const char *p_label_name, const Color &p_color) {
	WGCommandBuffer *cmd = (WGCommandBuffer *)(p_cmd_buffer.id);
	ERR_FAIL_NULL(cmd);

	if (cmd->render_encoder) {
		wgpuRenderPassEncoderPushDebugGroup(cmd->render_encoder, WGPUStringView{ p_label_name, WGPU_STRLEN });
	} else if (cmd->compute_encoder) {
		wgpuComputePassEncoderPushDebugGroup(cmd->compute_encoder, WGPUStringView{ p_label_name, WGPU_STRLEN });
	} else if (cmd->encoder) {
		wgpuCommandEncoderPushDebugGroup(cmd->encoder, WGPUStringView{ p_label_name, WGPU_STRLEN });
	}
}

void RenderingDeviceDriverWebGPU::command_end_label(CommandBufferID p_cmd_buffer) {
	WGCommandBuffer *cmd = (WGCommandBuffer *)(p_cmd_buffer.id);
	ERR_FAIL_NULL(cmd);

	if (cmd->render_encoder) {
		wgpuRenderPassEncoderPopDebugGroup(cmd->render_encoder);
	} else if (cmd->compute_encoder) {
		wgpuComputePassEncoderPopDebugGroup(cmd->compute_encoder);
	} else if (cmd->encoder) {
		wgpuCommandEncoderPopDebugGroup(cmd->encoder);
	}
}

void RenderingDeviceDriverWebGPU::command_insert_breadcrumb(CommandBufferID p_cmd_buffer, uint32_t p_data) {
	WGCommandBuffer *cmd = (WGCommandBuffer *)(p_cmd_buffer.id);
	ERR_FAIL_NULL(cmd);

	char marker[32];
	snprintf(marker, sizeof(marker), "breadcrumb_%u", p_data);

	if (cmd->render_encoder) {
		wgpuRenderPassEncoderInsertDebugMarker(cmd->render_encoder, WGPUStringView{ marker, WGPU_STRLEN });
	} else if (cmd->compute_encoder) {
		wgpuComputePassEncoderInsertDebugMarker(cmd->compute_encoder, WGPUStringView{ marker, WGPU_STRLEN });
	} else if (cmd->encoder) {
		wgpuCommandEncoderInsertDebugMarker(cmd->encoder, WGPUStringView{ marker, WGPU_STRLEN });
	}
}

// =============================================================================
// SUBMISSION
// =============================================================================

void RenderingDeviceDriverWebGPU::begin_segment(uint32_t p_frame_index, uint32_t p_frames_drawn) {
	frame_index = p_frame_index;
	frames_drawn = p_frames_drawn;

	// Performance counter tracking (always-on, 1 log/sec is negligible overhead).
	perf.frames_since_log++;
	double now = EM_ASM_DOUBLE({ return performance.now(); });
	if (perf.last_log_time == 0) {
		perf.last_log_time = now;
	} else if (now - perf.last_log_time >= 1000.0) {
		double elapsed = (now - perf.last_log_time) / 1000.0;
		uint32_t fps = (uint32_t)(perf.frames_since_log / elapsed);
		uint32_t f = perf.frames_since_log > 0 ? perf.frames_since_log : 1;
		EM_ASM({
			console.log('[PERF] fps=' + $0 +
				' draws/f=' + $1 +
				' SetBG/f=' + $2 +
				' PC/f=' + $3 +
				' RP/f=' + $4 +
				' SetVB/f=' + $5 +
				' FI/f=' + $6 +
				' RingOF/f=' + $7 +
				' DepthCopy/f=' + ($8 / $9).toFixed(2) +
				' Pipe/f=' + ($10 / $9).toFixed(1) +
				' GapBG/f=' + ($11 / $9).toFixed(1) +
				' NewBG/f=' + ($12 / $9).toFixed(1) +
				' RebindBG/f=' + ($13 / $9).toFixed(1));
		}, fps, perf.draw_calls / f, perf.set_bind_group_calls / f,
				perf.push_constant_writes / f, perf.render_passes / f,
				perf.set_vertex_buffer_calls / f, perf.first_instance_draws / f,
				perf.ring_overflows / f, perf.depth_copies, f, perf.set_pipeline_calls,
				perf.gap_bind_group_calls, perf.bind_groups_created, perf.bind_group_cache_misses);
		const WGCreationStats &cs = _creation_stats;
		double tint_ms = 0;
		uint32_t cache_misses = 0, memory_hits = 0, precompiled_hits = 0, disk_hits = 0;
		WGSLDiagnostics wgsl;
		{
			MutexLock lock(_spv_to_wgsl_cache_mutex);
			tint_ms = cs.tint_ms;
			cache_misses = _spv_to_wgsl_cache_misses;
			memory_hits = _spv_to_wgsl_cache_hits;
			precompiled_hits = _spv_to_wgsl_precompiled_hits;
			disk_hits = _spv_to_wgsl_disk_hits;
			wgsl = _wgsl_stats;
		}
		EM_ASM({
			console.log('[PERF] create: shaders=' + $0 + '/' + $12 + '/' + $1.toFixed(0) + 'ms tint=' + $2 + '/' + $3.toFixed(0) + 'ms baked=' + $13 + ' precompiled=' + $4 + ' disk=' + $11 +
				' spec_modules=' + $5 + '/' + $6.toFixed(0) + 'ms render_pipelines=' + $7 + '/' + $8.toFixed(0) + 'ms compute_pipelines=' + $9 + '/' + $10.toFixed(0) + 'ms at=' + performance.now().toFixed(0) +
				' memory=' + $14 + ' tint_failed=' + $15);
		}, cs.shaders, cs.shader_ms, cache_misses, tint_ms, precompiled_hits,
				cs.spec_modules, cs.spec_ms, cs.render_pipelines, cs.render_pipeline_ms, cs.compute_pipelines, cs.compute_pipeline_ms, disk_hits, cs.shaders_requested, _wgsl_container_stages.get(), memory_hits, wgsl.failed_translations);
		if (_wgsl_profile_enabled.is_set()) {
			const CharString renderer = OS::get_singleton()->get_current_rendering_method().utf8();
			EM_ASM({
				var device = Module['preinitializedWebGPUDevice'];
				var info = device && device['adapterInfo'];
				var adapter = info && (info['description'] || info['architecture'] || info['vendor']);
				var state = globalThis['godotWebGPUCacheState'];
				if (state !== 'cold' && state !== 'warm') {
					state = 'unknown';
				}
				console.log('[PERF] create.wgsl: res=' + $0 + ' user=' + $1 + ' runtime=' + $2 + ' unspecified=' + $3 + ' fallback_requests=' + $4 +
					' lookup_span_ms=' + $5.toFixed(2) + ' worker_lookups=' + $6 + ' worker_sum_ms=' + $7.toFixed(2) +
					' other_lookups=' + $8 + ' other_sum_ms=' + $9.toFixed(2) + ' renderer=' + UTF8ToString($10) +
					' cache_run=' + state + ' adapter=' + JSON.stringify(adapter || 'unknown'));
			}, wgsl.resource_stages, wgsl.user_stages, wgsl.runtime_stages, wgsl.unspecified_stages, wgsl.fallback_requests,
					wgsl.lookup_span_ms(), wgsl.worker_lookups, wgsl.worker_sum_ms, wgsl.other_lookups, wgsl.other_sum_ms, renderer.get_data());
		}
		perf.reset();
		perf.frames_since_log = 0;
		perf.last_log_time = now;
	}

	// Reset push constant ring buffer offset and shadow buffer tracking at the start of each segment.
	push_constant_ring_offset = 0;
	push_constant_shadow_dirty_start = UINT32_MAX;
	push_constant_shadow_dirty_end = 0;
}

void RenderingDeviceDriverWebGPU::end_segment() {
	// Nothing to do.
}

// =============================================================================
// MISC
// =============================================================================

void RenderingDeviceDriverWebGPU::set_object_name(ObjectType p_type, ID p_driver_id, const String &p_name) {
	// Propagate names to Dawn so validation errors reference the Godot resource
	// (otherwise Dawn reports "[Texture (unlabeled ...)]"). CharString must live
	// until wgpuXxxSetLabel returns — Dawn copies the string internally.
	if (p_driver_id.id == 0) {
		return;
	}
	const CharString name_utf8 = p_name.utf8();
	const WGPUStringView label = { name_utf8.get_data(), WGPU_STRLEN };
	switch (p_type) {
		case OBJECT_TYPE_TEXTURE: {
			WGTexture *tex = (WGTexture *)(p_driver_id.id);
			if (tex && tex->handle) {
				wgpuTextureSetLabel(tex->handle, label);
			}
		} break;
		case OBJECT_TYPE_SAMPLER: {
			// SamplerID stores the raw WGPUSampler handle directly.
			WGPUSampler sampler = (WGPUSampler)(p_driver_id.id);
			wgpuSamplerSetLabel(sampler, label);
		} break;
		case OBJECT_TYPE_BUFFER: {
			WGBuffer *buf = (WGBuffer *)(p_driver_id.id);
			if (buf && buf->handle) {
				wgpuBufferSetLabel(buf->handle, label);
			}
		} break;
		case OBJECT_TYPE_SHADER: {
			WGShader *shader = (WGShader *)(p_driver_id.id);
			if (shader) {
				shader->name = p_name;
				for (uint32_t i = 0; i < 6; i++) {
					if (shader->stage_modules[i]) {
						wgpuShaderModuleSetLabel(shader->stage_modules[i], label);
					}
				}
			}
		} break;
		case OBJECT_TYPE_UNIFORM_SET: {
			WGUniformSet *us = (WGUniformSet *)(p_driver_id.id);
			if (us && us->handle) {
				wgpuBindGroupSetLabel(us->handle, label);
			}
		} break;
		case OBJECT_TYPE_PIPELINE: {
			WGPipelineWrapper *pw = (WGPipelineWrapper *)(p_driver_id.id);
			if (!pw) {
				break;
			}
			if (pw->type == WGPipelineWrapper::RENDER && pw->render_handle) {
				wgpuRenderPipelineSetLabel(pw->render_handle, label);
			} else if (pw->type == WGPipelineWrapper::COMPUTE && pw->compute_handle) {
				wgpuComputePipelineSetLabel(pw->compute_handle, label);
			}
		} break;
		case OBJECT_TYPE_ACCELERATION_STRUCTURE:
		case OBJECT_TYPE_RAYTRACING_PIPELINE: {
			// WebGPU has no ray tracing.
		} break;
	}
}

uint64_t RenderingDeviceDriverWebGPU::get_resource_native_handle(DriverResource p_type, ID p_driver_id) {
	return p_driver_id.id;
}

// The browser does not report GPU memory, so this counts what Godot asked for:
// buffers and owning textures, without the driver's own helper resources.
uint64_t RenderingDeviceDriverWebGPU::get_total_memory_used() {
	return memory_used;
}

uint64_t RenderingDeviceDriverWebGPU::get_lazily_memory_used() {
	return 0;
}

uint64_t RenderingDeviceDriverWebGPU::limit_get(Limit p_limit) {
	switch (p_limit) {
		case LIMIT_MAX_BOUND_UNIFORM_SETS: return device_limits.maxBindGroups;
		case LIMIT_MAX_FRAMEBUFFER_COLOR_ATTACHMENTS: return device_limits.maxColorAttachments;
		case LIMIT_MAX_TEXTURES_PER_UNIFORM_SET: return device_limits.maxSampledTexturesPerShaderStage;
		case LIMIT_MAX_SAMPLERS_PER_UNIFORM_SET: return device_limits.maxSamplersPerShaderStage;
		case LIMIT_MAX_STORAGE_BUFFERS_PER_UNIFORM_SET: return device_limits.maxStorageBuffersPerShaderStage;
		case LIMIT_MAX_STORAGE_IMAGES_PER_UNIFORM_SET: return device_limits.maxStorageTexturesPerShaderStage;
		case LIMIT_MAX_UNIFORM_BUFFERS_PER_UNIFORM_SET: return device_limits.maxUniformBuffersPerShaderStage;
		case LIMIT_MAX_PUSH_CONSTANT_SIZE: return 128; // Emulated via ring buffer.
		case LIMIT_MAX_UNIFORM_BUFFER_SIZE: return device_limits.maxUniformBufferBindingSize;
		case LIMIT_MAX_TEXTURES_PER_SHADER_STAGE: return device_limits.maxSampledTexturesPerShaderStage;
		case LIMIT_MAX_TEXTURE_ARRAY_LAYERS: return device_limits.maxTextureArrayLayers;
		case LIMIT_MAX_TEXTURE_SIZE_1D: return device_limits.maxTextureDimension1D;
		case LIMIT_MAX_TEXTURE_SIZE_2D: return device_limits.maxTextureDimension2D;
		case LIMIT_MAX_TEXTURE_SIZE_3D: return device_limits.maxTextureDimension3D;
		case LIMIT_MAX_TEXTURE_SIZE_CUBE: return device_limits.maxTextureDimension2D; // Cube faces are 2D.
		case LIMIT_MAX_VERTEX_INPUT_ATTRIBUTE_OFFSET: return device_limits.maxVertexBufferArrayStride;
		case LIMIT_MAX_VERTEX_INPUT_ATTRIBUTES: return device_limits.maxVertexAttributes;
		case LIMIT_MAX_VERTEX_INPUT_BINDINGS: return device_limits.maxVertexBuffers;
		case LIMIT_MAX_COMPUTE_SHARED_MEMORY_SIZE: return device_limits.maxComputeWorkgroupStorageSize;
		case LIMIT_MAX_COMPUTE_WORKGROUP_COUNT_X: return device_limits.maxComputeWorkgroupsPerDimension;
		case LIMIT_MAX_COMPUTE_WORKGROUP_COUNT_Y: return device_limits.maxComputeWorkgroupsPerDimension;
		case LIMIT_MAX_COMPUTE_WORKGROUP_COUNT_Z: return device_limits.maxComputeWorkgroupsPerDimension;
		case LIMIT_MAX_COMPUTE_WORKGROUP_INVOCATIONS: return device_limits.maxComputeInvocationsPerWorkgroup;
		case LIMIT_MAX_COMPUTE_WORKGROUP_SIZE_X: return device_limits.maxComputeWorkgroupSizeX;
		case LIMIT_MAX_COMPUTE_WORKGROUP_SIZE_Y: return device_limits.maxComputeWorkgroupSizeY;
		case LIMIT_MAX_COMPUTE_WORKGROUP_SIZE_Z: return device_limits.maxComputeWorkgroupSizeZ;
		case LIMIT_MAX_SHADER_VARYINGS: return device_limits.maxInterStageShaderVariables;
		case LIMIT_SUBGROUP_SIZE: return 0; // Subgroups not available in WebGPU.
		case LIMIT_SUBGROUP_MIN_SIZE: return 0;
		case LIMIT_SUBGROUP_MAX_SIZE: return 0;
		case LIMIT_SUBGROUP_IN_SHADERS: return 0;
		case LIMIT_SUBGROUP_OPERATIONS: return 0;
		default: return 0;
	}
}

RenderingDeviceDriver::DriverWorkarounds RenderingDeviceDriverWebGPU::get_driver_workarounds() const {
	DriverWorkarounds workarounds;
	// Pipelines are created on the calling thread here (see PipelineHashMapRD),
	// so a draw never waits on a background compile and has no use for an
	// ubershader; the browser takes 1-2 s to compile each of them.
	workarounds.disable_ubershaders = true;
	// The GPUDevice belongs to the main JS thread; pthread workers can't use it.
	workarounds.create_on_calling_thread = true;
	return workarounds;
}

uint64_t RenderingDeviceDriverWebGPU::api_trait_get(ApiTrait p_trait) {
	switch (p_trait) {
		case API_TRAIT_HONORS_PIPELINE_BARRIERS: return 0; // No barriers in WebGPU.
		case API_TRAIT_SHADER_CHANGE_INVALIDATION: return SHADER_CHANGE_INVALIDATION_ALL_BOUND_UNIFORM_SETS;
		case API_TRAIT_TEXTURE_TRANSFER_ALIGNMENT: return 256;
		case API_TRAIT_TEXTURE_DATA_ROW_PITCH_STEP: return 256;
		case API_TRAIT_SECONDARY_VIEWPORT_SCISSOR: return 0;
		case API_TRAIT_CLEARS_WITH_COPY_ENGINE: return 0;
		case API_TRAIT_USE_GENERAL_IN_COPY_QUEUES: return 0;
		case API_TRAIT_BUFFERS_REQUIRE_TRANSITIONS: return 0;
		case API_TRAIT_TEXTURE_OUTPUTS_REQUIRE_CLEARS: return 0;
		// Force RD::texture_get_data() to route through driver->texture_get_data()
		// because the synchronous draw-graph + buffer_map path can't wait for
		// wgpuBufferMapAsync (no Asyncify, can't yield to JS during a sync C call).
		// driver->texture_get_data() handles this with a persistent staging buffer
		// + frame-deferred async map (see ASYNC BUFFER READBACK section).
		case API_TRAIT_TEXTURE_GET_DATA_VIA_DRIVER: return 1;
		// Skip transfer-worker path for layered Texture2DArray uploads; we
		// implement texture_initialize_direct_layered using wgpuQueueWriteTexture
		// directly (no GPU staging buffer, no command encoder, no barriers).
		// Eliminates a same-size wasted VRAM allocation per Texture2DArray
		// upload and the queue serialization that came with it.
		case API_TRAIT_TEXTURE_INITIALIZE_DIRECT_WRITE: return 1;
		// Use mappedAtCreation for buffer creation with initial data —
		// bypasses staging buffer + wgpuQueueWriteBuffer overhead entirely.
		case API_TRAIT_BUFFER_CREATE_MAPPED_AT_CREATION: return 1;
		// Cap the staging buffer pool to 16 MB. WebGPU staging blocks use
		// CPU shadow memory (memalloc), so idle blocks waste heap after
		// the loading spike. 16 MB is generous for per-frame dynamic
		// updates; overflow stalls briefly and reuses blocks.
		case API_TRAIT_STAGING_BUFFER_MAX_SIZE_MB: return 16;
		case API_TRAIT_SKELETON_BUFFER_DIRECT_WRITE: return 1;
		// Force dual-paraboloid shadows for omni lights. Cubemap shadows
		// require 6 render pass encoder cycles + 2 copy-to-atlas ops per
		// light; dual-paraboloid uses 2 passes directly into the atlas,
		// saving ~80% of shadow encoder overhead for typical scenes.
		case API_TRAIT_FORCE_OMNI_DUAL_PARABOLOID: return 1;
		// Batch consecutive same-mesh shadow draws into instanced draws.
		// Reduces per-draw IPC from 2 crossings/draw to 2 crossings/batch.
		case API_TRAIT_BATCH_INSTANCE_DRAWS: return 1;
		// Pass instance index via firstInstance instead of push constants.
		// Eliminates per-draw SetBindGroup for push constant ring buffer.
		case API_TRAIT_FIRST_INSTANCE_INDEX: return 1;
		// buffer_map() returns a CPU shadow copy; RenderingDevice::_end_frame() must
		// unmap every upload staging block every frame to flush it via wgpuQueueWriteBuffer.
		case API_TRAIT_BUFFER_MAP_RETURNS_SHADOW_COPY: return 1;
		default: return RenderingDeviceDriver::api_trait_get(p_trait);
	}
}

bool RenderingDeviceDriverWebGPU::has_feature(Features p_feature) {
	switch (p_feature) {
		case SUPPORTS_HALF_FLOAT:
			return false; // WebGPU shader-f16 extension not reliably available; avoid f16 in generated SPIR-V.
		case SUPPORTS_FRAGMENT_SHADER_WITH_ONLY_SIDE_EFFECTS:
			return true; // WebGPU render passes work with no color attachments.
		case SUPPORTS_IMAGE_ATOMIC_32_BIT:
			return false; // WebGPU has no image atomics support.
		case SUPPORTS_MULTIVIEW:
			return false; // Not available in WebGPU.
		case SUPPORTS_ATTACHMENT_VRS:
			return false; // Not available in WebGPU.
		case SUPPORTS_METALFX_SPATIAL:
		case SUPPORTS_METALFX_TEMPORAL:
			return false; // Metal-only features.
		case SUPPORTS_BUFFER_DEVICE_ADDRESS:
			return false; // Not available in WebGPU.
		case SUPPORTS_VULKAN_MEMORY_MODEL:
			return false; // Not available in WebGPU.
		case SUPPORTS_FRAMEBUFFER_DEPTH_RESOLVE:
			return false; // Not available in WebGPU.
		case SUPPORTS_POINT_SIZE:
			return false; // Point size not controllable in WebGPU.
		default:
			return false;
	}
}

const RDD::MultiviewCapabilities &RenderingDeviceDriverWebGPU::get_multiview_capabilities() {
	return multiview_capabilities;
}

const RDD::FragmentShadingRateCapabilities &RenderingDeviceDriverWebGPU::get_fragment_shading_rate_capabilities() {
	return fsr_capabilities;
}

const RDD::FragmentDensityMapCapabilities &RenderingDeviceDriverWebGPU::get_fragment_density_map_capabilities() {
	return fdm_capabilities;
}

String RenderingDeviceDriverWebGPU::get_api_name() const {
	return "WebGPU";
}

String RenderingDeviceDriverWebGPU::get_api_version() const {
	return "1.0";
}

String RenderingDeviceDriverWebGPU::get_pipeline_cache_uuid() const {
	return "";
}

const RDD::Capabilities &RenderingDeviceDriverWebGPU::get_capabilities() const {
	return capabilities;
}

const RenderingShaderContainerFormat &RenderingDeviceDriverWebGPU::get_shader_container_format() const {
	return *shader_container_format;
}

#endif // WEBGPU_ENABLED
