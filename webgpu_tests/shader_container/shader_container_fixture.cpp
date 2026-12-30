// Stubs for the few engine types the shader container loader uses. The real enums, class
// declarations and methods are pasted in by test_shader_container.py before compiling.
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

enum Error { OK, FAILED };

#define GDSOFTCLASS(m_class, m_inherits)
#define ERR_FAIL_COND_V(m_cond, m_retval) \
	do { \
		if (m_cond) { \
			return m_retval; \
		} \
	} while (0)
#define ERR_FAIL_COND_V_MSG(m_cond, m_retval, m_msg) ERR_FAIL_COND_V(m_cond, m_retval)

// Thrown instead of doing the bad read or the huge allocation, so that the old loader is safe to test.
struct Violation {
	const char *what;
};

// No fixture needs more than this for one array.
static constexpr uint64_t MAX_ALLOCATION = 64 * 1024;

// The container being read. Bytes from `size` to `backing` exist, but are not part of it.
static struct {
	const uint8_t *begin = nullptr;
	uint64_t size = 0;
	uint64_t backing = 0;
} input;

static void check_read(const void *p_src, uint64_t p_size) {
	const uint8_t *src = static_cast<const uint8_t *>(p_src);
	const std::less<const uint8_t *> before;
	if (p_size == 0 || input.begin == nullptr || before(src, input.begin) || !before(src, input.begin + input.backing)) {
		return;
	}
	if (uint64_t(src - input.begin) + p_size > input.size) {
		throw Violation{ "read past the end of the container" };
	}
}

static void *checked_memcpy(void *p_dst, const void *p_src, size_t p_size) {
	check_read(p_src, p_size);
	return p_size > 0 ? std::memcpy(p_dst, p_src, p_size) : p_dst;
}

template <class T>
class Vector {
	std::vector<T> data;
	int64_t count = 0;

public:
	Error resize(int64_t p_size) {
		if (uint64_t(p_size) > MAX_ALLOCATION / sizeof(T)) {
			throw Violation{ "allocation for a count that was not checked" };
		}
		data.resize(p_size);
		count = p_size;
		return OK;
	}
	Error resize_initialized(int64_t p_size) { return resize(p_size); }
	void clear() { resize(0); }
	void push_back(const T &p_value) {
		resize(count + 1);
		data[count - 1] = p_value;
	}
	// Shorten the array, but keep readable memory behind it.
	void truncate_keeping_memory(int64_t p_size) {
		data.resize(data.size() + 4096);
		count = p_size;
	}
	uint64_t backing_size() const { return data.size(); }
	int64_t size() const { return count; }
	bool is_empty() const { return count == 0; }
	const T *ptr() const { return data.data(); }
	T *ptrw() { return data.data(); }
	const T &operator[](int64_t p_index) const { return data.at(p_index); }
	const T *begin() const { return data.data(); }
	const T *end() const { return data.data() + count; }
};

typedef Vector<uint8_t> PackedByteArray;

class CharString {
	std::string text;

public:
	CharString() {}
	CharString(const std::string &p_text) :
			text(p_text) {}
	int64_t length() const { return text.size(); }
	int64_t size() const { return text.empty() ? 0 : text.size() + 1; }
	const char *ptr() const { return text.c_str(); }
};

class String {
	std::string text;

public:
	void append_utf8(const char *p_text, int64_t p_length) {
		check_read(p_text, p_length);
		text.append(p_text, p_length);
	}
	CharString utf8() const { return CharString(text); }
};

struct RefCounted {
	virtual ~RefCounted() {}
};

#define memcpy checked_memcpy

// PRODUCTION_CODE

#undef memcpy

typedef RenderingDeviceCommons RDC;
typedef RenderingShaderContainer Base;
typedef RenderingShaderContainerWebGPU WebGPU;

static bool load(RenderingShaderContainer &r_container, const PackedByteArray &p_bytes) {
	input = { p_bytes.ptr(), uint64_t(p_bytes.size()), p_bytes.backing_size() };
	try {
		const bool loaded = r_container.from_bytes(p_bytes);
		input = {};
		return loaded;
	} catch (...) {
		input = {};
		throw;
	}
}

static bool same_bytes(const PackedByteArray &p_a, const PackedByteArray &p_b) {
	return p_a.size() == p_b.size() && std::memcmp(p_a.ptr(), p_b.ptr(), p_a.size()) == 0;
}

static void add_shader(RenderingShaderContainer &r_container, RDC::ShaderStage p_stage, const std::string &p_code) {
	RenderingShaderContainer::Shader shader;
	shader.shader_stage = p_stage;
	shader.code_decompressed_size = p_code.size();
	for (char c : p_code) {
		shader.code_compressed_bytes.push_back(uint8_t(c));
	}
	r_container.shaders.push_back(shader);
	r_container.reflection_shader_stages.push_back(p_stage);
	r_container.reflection_data.stage_count++;
}

static void fill_common(RenderingShaderContainer &r_container) {
	r_container.shader_name = CharString("probe"); // Needs padding, like the first shader's code.
	r_container.reflection_data.shader_name_len = 5;
	r_container.reflection_data.set_count = 2;
	r_container.reflection_binding_set_uniforms_count.push_back(2);
	r_container.reflection_binding_set_uniforms_count.push_back(1);
	r_container.reflection_binding_set_uniforms_data.resize(3);
	r_container.reflection_specialization_data.resize(1);
	r_container.reflection_data.specialization_constants_count = 1;
	add_shader(r_container, RDC::SHADER_STAGE_VERTEX, "vertex code");
	add_shader(r_container, RDC::SHADER_STAGE_FRAGMENT, "fragment code...");
}

// The same layout as _set_code_from_spirv() makes: each uniform owns the next binding_count stages.
static void add_uniform(WebGPU &r_container, RDC::UniformType p_type, uint32_t p_binding, uint32_t p_count) {
	WebGPU::UniformData ud;
	ud.rd_type = p_type;
	ud.wgpu_binding = p_binding;
	ud.binding_count = p_count;
	ud.binding_stages_offset = r_container.wgpu_binding_stages.size();
	r_container.wgpu_uniforms_data.push_back(ud);
	for (uint32_t i = 0; i < p_count; i++) {
		r_container.wgpu_binding_stages.push_back(RDC::SHADER_STAGE_FRAGMENT_BIT);
	}
	r_container.wgpu_header.total_binding_stages_count = r_container.wgpu_binding_stages.size();
}

static void fill_webgpu(WebGPU &r_container) {
	fill_common(r_container);
	add_uniform(r_container, RDC::UNIFORM_TYPE_UNIFORM_BUFFER, 0, 1);
	add_uniform(r_container, RDC::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 1, 4);
	add_uniform(r_container, RDC::UNIFORM_TYPE_STORAGE_BUFFER, 0, 1);
	r_container.wgpu_header.push_constant_group = 3;
	r_container.wgpu_header.push_constant_size = 16;
}

// A format that has extra data, but none of the optional checks.
class OtherFormat : public RenderingShaderContainer {
public:
	uint32_t uniform_values[3] = { 11, 12, 13 };
	uint32_t footer = 14;

	uint32_t _format() const override { return 1; }
	uint32_t _format_version() const override { return 1; }
	uint32_t _from_bytes_reflection_binding_uniform_extra_data(const uint8_t *p_bytes, uint32_t p_index) override {
		std::memcpy(&uniform_values[p_index], p_bytes, 4);
		return 4;
	}
	uint32_t _from_bytes_footer_extra_data(const uint8_t *p_bytes) override {
		std::memcpy(&footer, p_bytes, 4);
		return 4;
	}
	uint32_t _to_bytes_reflection_binding_uniform_extra_data(uint8_t *p_bytes, uint32_t p_index) const override {
		if (p_bytes != nullptr) {
			std::memcpy(p_bytes, &uniform_values[p_index], 4);
		}
		return 4;
	}
	uint32_t _to_bytes_footer_extra_data(uint8_t *p_bytes) const override {
		if (p_bytes != nullptr) {
			std::memcpy(p_bytes, &footer, 4);
		}
		return 4;
	}
};

static int failures = 0;

static void check(const std::string &p_name, const std::function<bool()> &p_test) {
	std::string problem;
	try {
		if (!p_test()) {
			problem = "wrong result";
		}
	} catch (const Violation &violation) {
		problem = violation.what;
	} catch (const std::exception &exception) {
		problem = exception.what();
	}
	std::cout << (problem.empty() ? "PASS " : "FAIL ") << p_name << (problem.empty() ? "" : ": " + problem) << "\n";
	failures += !problem.empty();
}

static void check_damaged(const std::string &p_name, const std::function<void(WebGPU &)> &p_damage) {
	check("inconsistent: " + p_name, [&]() {
		WebGPU source;
		fill_webgpu(source);
		p_damage(source);
		WebGPU loaded;
		return !load(loaded, source.to_bytes());
	});
}

int main() {
	WebGPU valid;
	fill_webgpu(valid);
	const PackedByteArray valid_bytes = valid.to_bytes();

	check("control: WebGPU round trip", [&]() {
		WebGPU loaded;
		WebGPU::WebGPUShaderManifest manifest;
		return load(loaded, valid_bytes) && same_bytes(loaded.to_bytes(), valid_bytes) && loaded.get_webgpu_manifest(manifest) &&
				manifest.uniform_sets.size() == 2 && manifest.uniform_sets[0].size() == 2 && manifest.uniform_sets[1].size() == 1 &&
				manifest.uniform_sets[0][1].binding_count == 4 && manifest.uniform_sets[1][0].binding_stages_offset == 5 &&
				manifest.binding_stages.size() == 6 && manifest.header.push_constant_size == 16;
	});
	check("control: WebGPU shader without uniforms", [&]() {
		WebGPU source;
		add_shader(source, RDC::SHADER_STAGE_COMPUTE, "code");
		const PackedByteArray bytes = source.to_bytes();
		WebGPU loaded;
		WebGPU::WebGPUShaderManifest manifest;
		return load(loaded, bytes) && same_bytes(loaded.to_bytes(), bytes) && loaded.get_webgpu_manifest(manifest);
	});
	check("control: other format round trip", [&]() {
		OtherFormat source;
		fill_common(source);
		source.uniform_values[2] = 23;
		source.footer = 24;
		const PackedByteArray bytes = source.to_bytes();
		OtherFormat loaded;
		return load(loaded, bytes) && loaded.uniform_values[2] == 23 && loaded.footer == 24 && same_bytes(loaded.to_bytes(), bytes);
	});

	const uint64_t reflection = sizeof(Base::ContainerHeader);
	const uint64_t header = reflection + sizeof(Base::ReflectionData);
	const uint64_t stages = header + sizeof(WebGPU::HeaderData);
	const uint64_t name = stages + 6 * sizeof(uint32_t);
	const uint64_t uniforms = name + 8;
	const uint64_t specialization = uniforms + 2 * sizeof(uint32_t) + 3 * (sizeof(Base::ReflectionBindingData) + sizeof(WebGPU::UniformData));
	const uint64_t shader_stages = specialization + sizeof(Base::ReflectionSpecializationData);
	const uint64_t shaders = shader_stages + 2 * sizeof(RDC::ShaderStage);
	const uint64_t end = valid_bytes.size();

	const struct {
		const char *name;
		uint64_t from;
		uint64_t to;
	} sections[] = {
		{ "container header", 0, reflection },
		{ "reflection data", reflection, header },
		{ "WebGPU header", header, stages },
		{ "binding stages", stages, name },
		{ "shader name", name, uniforms },
		{ "uniforms", uniforms, specialization },
		{ "specialization constants", specialization, shader_stages },
		{ "shader stages", shader_stages, shaders },
		{ "shaders", shaders, end },
	};
	for (const auto &section : sections) {
		check(std::string("truncated: ") + section.name, [&]() {
			for (uint64_t size = section.from; size < section.to; size++) {
				PackedByteArray bytes = valid_bytes;
				bytes.truncate_keeping_memory(size);
				WebGPU loaded;
				if (load(loaded, bytes)) {
					return false;
				}
			}
			return section.from < section.to;
		});
	}

	const struct {
		const char *name;
		uint64_t offset;
		uint32_t expected;
	} counts[] = {
		{ "shader_count", offsetof(Base::ContainerHeader, shader_count), 2 },
		{ "specialization_constants_count", reflection + offsetof(Base::ReflectionData, specialization_constants_count), 1 },
		{ "set_count", reflection + offsetof(Base::ReflectionData, set_count), 2 },
		{ "stage_count", reflection + offsetof(Base::ReflectionData, stage_count), 2 },
		{ "shader_name_len", reflection + offsetof(Base::ReflectionData, shader_name_len), 5 },
		{ "total_binding_stages_count", header + offsetof(WebGPU::HeaderData, total_binding_stages_count), 6 },
		{ "uniform count of a set", uniforms, 2 },
		{ "code_compressed_size", shaders + offsetof(Base::ShaderHeader, code_compressed_size), 11 },
	};
	for (const auto &count : counts) {
		check(std::string("oversized: ") + count.name, [&]() {
			uint32_t current = 0;
			std::memcpy(&current, valid_bytes.ptr() + count.offset, sizeof(current));
			if (current != count.expected) {
				return false; // The offset above is wrong.
			}
			// 65536 is the driver's own limit for binding stages. 0x40000000 * 4 is 0 in 32 bits.
			for (uint32_t value : { 65536U, 0x40000000U, 0x80000000U, UINT32_MAX }) {
				PackedByteArray bytes = valid_bytes;
				std::memcpy(bytes.ptrw() + count.offset, &value, sizeof(value));
				bytes.truncate_keeping_memory(end);
				WebGPU loaded;
				if (load(loaded, bytes)) {
					return false;
				}
			}
			return true;
		});
	}

	check_damaged("more stages than bindings", [](WebGPU &r_container) {
		r_container.wgpu_binding_stages.push_back(0);
		r_container.wgpu_header.total_binding_stages_count++;
	});
	check_damaged("fewer stages than bindings", [](WebGPU &r_container) {
		r_container.wgpu_binding_stages.resize(5);
		r_container.wgpu_header.total_binding_stages_count = 5;
	});
	check_damaged("overlapping stage ranges", [](WebGPU &r_container) { r_container.wgpu_uniforms_data.ptrw()[2].binding_stages_offset = 0; });
	check_damaged("stage offset out of range", [](WebGPU &r_container) { r_container.wgpu_uniforms_data.ptrw()[2].binding_stages_offset = UINT32_MAX; });
	check_damaged("binding out of range", [](WebGPU &r_container) { r_container.wgpu_uniforms_data.ptrw()[0].wgpu_binding = 1000; });
	check_damaged("binding count out of range", [](WebGPU &r_container) { r_container.wgpu_uniforms_data.ptrw()[0].binding_count = UINT32_MAX; });
	check_damaged("no bindings", [](WebGPU &r_container) {
		r_container.wgpu_uniforms_data.ptrw()[2].binding_count = 0;
		r_container.wgpu_binding_stages.resize(5);
		r_container.wgpu_header.total_binding_stages_count = 5;
	});
	check_damaged("push constant group", [](WebGPU &r_container) { r_container.wgpu_header.push_constant_group = 4; });

	std::cout << failures << " failed\n";
	return failures == 0 ? 0 : 1;
}
