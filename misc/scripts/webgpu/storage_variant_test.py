#!/usr/bin/env python3
"""Offline test of how a compute pipeline picks the formats of its storage images.

Compiles the driver's own functions against small stubs, without a GPU or an engine build:

    python misc/scripts/webgpu/storage_variant_test.py [--ref COMMIT] [--cxx g++]

--ref takes the functions from a commit instead of the working tree. Commits without the fix
fail the "omitted" cases.
"""

from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
DRIVER = "drivers/webgpu/rendering_device_driver_webgpu"

STUBS = r"""
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#define ALLOCA_ARRAY(m_type, m_count) static_cast<m_type *>(__builtin_alloca(sizeof(m_type) * (m_count)))
#define ERR_FAIL_COND_V_MSG(m_cond, m_ret, m_msg) \
	if (m_cond) { \
		error_count++; \
		return m_ret; \
	} else \
		((void)0)

static int error_count = 0;

template <typename T>
struct LocalVector {
	std::vector<T> data;
	uint32_t size() const { return uint32_t(data.size()); }
	void resize(uint32_t p_size) { data.resize(p_size); }
	void push_back(const T &p_value) { data.push_back(p_value); }
	T *ptr() { return data.data(); }
	const T *ptr() const { return data.data(); }
	T &operator[](uint32_t p_index) { return data[p_index]; }
	const T &operator[](uint32_t p_index) const { return data[p_index]; }
	auto begin() const { return data.begin(); }
	auto end() const { return data.end(); }
};

template <typename T>
struct VectorView {
	const T *data;
	uint32_t count;
	VectorView(const T *p_data, uint32_t p_count) :
			data(p_data), count(p_count) {}
	VectorView(const LocalVector<T> &p_vector) :
			data(p_vector.ptr()), count(p_vector.size()) {}
};

struct ID {
	uint64_t id = 0;
	explicit ID(const void *p_ptr) :
			id(uint64_t(uintptr_t(p_ptr))) {}
};
using ShaderID = ID;
using PipelineID = ID;

struct RenderingDeviceDriverWebGPU {
	enum DataFormat { FORMAT_A, FORMAT_B, FORMAT_C };
	struct PipelineSpecializationConstant {};
	struct Texture {
		DataFormat view_format;
	};
	struct Source {
		bool is_null() const { return false; }
	};
	struct Shader {
		struct StorageTexture {
			uint32_t group, uniform, binding, count;
			DataFormat format;
			bool read_write;
		};
		std::string name;
		Source source;
		LocalVector<LocalVector<uint64_t>> omitted_bindings;
		LocalVector<StorageTexture> storage_textures;
	};
	struct UniformSet {
		struct Binding {
			uint32_t wgpu_binding, texture_offset, texture_count;
		};
		LocalVector<Binding> bindings;
		LocalVector<Texture *> textures;
	};
	struct ReplayState {
		struct BoundUniformSetSlot {
			UniformSet *set = nullptr;
		};
	};
	struct Pipeline {
		struct StorageVariant {
			LocalVector<DataFormat> formats;
			Pipeline *pipeline = nullptr;
		};
		Shader *shader = nullptr;
		LocalVector<StorageVariant> storage_variants;
		LocalVector<PipelineSpecializationConstant> specialization_constants;
	};

	Shader variant_shader;
	Pipeline variant_pipeline;
	int variants_created = 0;
	DataFormat variant_format = FORMAT_A;

	bool _storage_access_native(int p_format, bool p_read_write) const { return p_format != FORMAT_C || !p_read_write; }
	int _format_to_wgpu(DataFormat p_format) const { return int(p_format); }
	Shader *_shader_create_storage_variant(const Shader *, VectorView<DataFormat> p_formats) {
		variants_created++;
		variant_format = p_formats.data[0];
		return &variant_shader;
	}
	PipelineID compute_pipeline_create(ShaderID, VectorView<PipelineSpecializationConstant>) { return PipelineID(&variant_pipeline); }
	void shader_free(ShaderID) {}
	Pipeline *_compute_pipeline_for_sets(Pipeline *p_pipeline, const ReplayState::BoundUniformSetSlot *p_sets);
};
"""

CASES = r"""
using Driver = RenderingDeviceDriverWebGPU;

static int failures = 0;

static void check(const char *p_name, bool p_passed) {
	printf("%s: %s\n", p_passed ? "ok  " : "FAIL", p_name);
	failures += !p_passed;
}

// The shader declares format A. p_expected is the format of the pipeline, or '!' for an error.
static void check_formats(const char *p_name, const std::string &p_bound, const std::vector<uint32_t> &p_omitted, char p_expected, bool p_read_write = false) {
	const uint32_t binding = 62; // The array crosses a word of the bitset.
	Driver driver;
	Driver::Shader shader;
	shader.storage_textures.push_back({ 1, 0, binding, uint32_t(p_bound.size()), Driver::FORMAT_A, p_read_write });
	shader.omitted_bindings.resize(2);
	for (uint32_t i = 0; i < p_bound.size(); i++) {
		_bitset_set(shader.omitted_bindings[0], binding + i); // Another group doesn't matter.
	}
	for (uint32_t element : p_omitted) {
		_bitset_set(shader.omitted_bindings[1], binding + element);
	}

	Driver::Texture other = { Driver::FORMAT_C };
	std::vector<Driver::Texture> textures;
	for (char format : p_bound) {
		textures.push_back({ Driver::DataFormat(format - 'A') });
	}
	Driver::UniformSet set;
	set.textures.push_back(&other);
	for (Driver::Texture &texture : textures) {
		set.textures.push_back(&texture);
	}
	set.bindings.push_back({ 0, 0, 1 });
	set.bindings.push_back({ binding, 1, uint32_t(p_bound.size()) });

	Driver::Pipeline pipeline;
	pipeline.shader = &shader;
	Driver::ReplayState::BoundUniformSetSlot sets[2];
	sets[1].set = &set;

	error_count = 0;
	const Driver::Pipeline *first = driver._compute_pipeline_for_sets(&pipeline, sets);
	const Driver::Pipeline *second = driver._compute_pipeline_for_sets(&pipeline, sets);
	bool passed = first == second;
	if (p_expected == '!') {
		passed = passed && !first && error_count == 2 && driver.variants_created == 0;
	} else if (p_expected == 'A') {
		passed = passed && first == &pipeline && error_count == 0 && driver.variants_created == 0;
	} else {
		passed = passed && first == &driver.variant_pipeline && error_count == 0 && driver.variants_created == 1 && driver.variant_format == Driver::DataFormat(p_expected - 'A');
	}
	check(p_name, passed);
}

int main() {
	check_formats("write-only format", "C", {}, 'C');
	check_formats("unsupported read-write format", "C", {}, '!', true);
	check_formats("supported read-write format", "B", {}, 'B', true);
	check_formats("omitted unsupported format", "CB", { 0 }, 'B', true);
	check_formats("declared format", "AAA", {}, 'A');
	check_formats("one other format", "BBB", {}, 'B');
	check_formats("single image", "B", {}, 'B');
	check_formats("conflict", "ABA", {}, '!');
	check_formats("omitted first, declared format", "BAA", { 0 }, 'A');
	check_formats("omitted first, other format", "ABB", { 0 }, 'B');
	check_formats("omitted middle", "BAB", { 1 }, 'B');
	check_formats("omitted first and middle", "ABCB", { 0, 2 }, 'B');
	check_formats("omitted last", "BBA", { 2 }, 'B');
	check_formats("conflict around an omitted element", "BAC", { 1 }, '!');
	check_formats("conflict after an omitted first element", "ABC", { 0 }, '!');

	// The WGSL has no declaration for an omitted element (63).
	const std::string tail = "@group(1) @binding(65) var other : texture_storage_2d<rgba16float, write>;\n";
	std::string wgsl = "@group(1) @binding(62) var a : texture_storage_2d<rgba16float, write>;\n"
					   "@group(1) @binding(64) var c : texture_storage_2d<rgba16float, write>;\n" +
			tail;
	for (uint32_t binding = 62; binding < 65; binding++) {
		_wgsl_set_storage_format(wgsl, 1, binding, "rgba8unorm");
	}
	check("WGSL with an omitted element", wgsl == "@group(1) @binding(62) var a : texture_storage_2d<rgba8unorm, write>;\n"
												  "@group(1) @binding(64) var c : texture_storage_2d<rgba8unorm, write>;\n" +
					tail);
	return failures != 0;
}
"""


def read_source(ref: str | None, suffix: str) -> str:
    path = DRIVER + suffix
    if ref is None:
        return (ROOT / path).read_text(encoding="utf-8")
    return subprocess.run(
        ["git", "show", f"{ref}:{path}"], cwd=ROOT, check=True, capture_output=True, encoding="utf-8"
    ).stdout


def extract(source: str, signature: str) -> str:
    """Returns the function whose definition starts with the signature."""
    start = source.index(signature)
    end = source.index("{", start)
    depth = 0
    while True:
        depth += {"{": 1, "}": -1}.get(source[end], 0)
        end += 1
        if depth == 0:
            return source[start:end] + "\n"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--ref", help="commit to test instead of the working tree")
    parser.add_argument("--cxx", default="g++", help="C++ compiler, g++ or clang++")
    args = parser.parse_args()

    cxx = shutil.which(args.cxx)
    if cxx is None:
        parser.error(f"compiler not found: {args.cxx}")

    header = read_source(args.ref, ".h")
    pipeline = read_source(args.ref, "_pipeline.cpp")
    shader = read_source(args.ref, "_shader.cpp")
    bitset_test = "static bool _bitset_test("
    code = "\n".join(
        [
            STUBS,
            extract(shader, "static void _bitset_set("),
            extract(header if bitset_test in header else shader, bitset_test),
            extract(shader, "static void _wgsl_set_storage_format("),
            extract(
                pipeline,
                "RenderingDeviceDriverWebGPU::Pipeline *RenderingDeviceDriverWebGPU::_compute_pipeline_for_sets(",
            ),
            CASES,
        ]
    )

    # MinGW finds its runtime DLLs through PATH.
    env = dict(os.environ, PATH=os.path.dirname(cxx) + os.pathsep + os.environ.get("PATH", ""))
    with tempfile.TemporaryDirectory() as directory:
        source = Path(directory, "test.cpp")
        binary = Path(directory, "test.exe")
        source.write_text(code, encoding="utf-8")
        subprocess.run([cxx, "-std=c++17", str(source), "-o", str(binary)], check=True, env=env)
        return subprocess.run([str(binary)], env=env).returncode


if __name__ == "__main__":
    sys.exit(main())
