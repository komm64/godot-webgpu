// Standalone test of the actual vendored SPIR-V to WGSL translator.
#include "fixtures.h"
#include "spirv_wgsl.hpp"

#include <fstream>
#include <iostream>
#include <string>

using namespace SPIRV_CROSS_NAMESPACE;

static int failures = 0;

static void check(bool condition, const std::string &message) {
	if (!condition) {
		std::cerr << "FAIL: " << message << '\n';
		failures++;
	}
}

enum class Kind { SCALAR_VEC3, SCALAR_VEC4, NATIVE, RAW, UNSUPPORTED };

template <size_t N>
static void run(const char *name, const uint32_t (&spirv)[N], Kind kind, const std::string &output_dir) {
	try {
		CompilerWGSL compiler(spirv, N);
		auto options = compiler.get_wgsl_options();
		options.resolve_binding_conflicts = false;
		options.omit_unused_resources = true;
		options.push_constant_group = 3;
		options.push_constant_binding = 0;
		compiler.set_wgsl_options(options);

		for (int pass = 1; pass <= 2; pass++) {
			const std::string wgsl = compiler.compile();
			const std::string label = std::string(name) + " compile #" + std::to_string(pass);
			if (kind == Kind::UNSUPPORTED) {
				check(false, label + ": unsupported physical layout must not be silently changed");
				return;
			}
			if (!output_dir.empty()) {
				std::ofstream file(output_dir + "/" + name + "-" + std::to_string(pass) + ".wgsl");
				file << wgsl;
			}
			if (kind == Kind::SCALAR_VEC3 || kind == Kind::SCALAR_VEC4) {
				check(wgsl.find("@size(") == std::string::npos, label + ": logical struct has no physical padding attributes");
			}
			if (kind == Kind::SCALAR_VEC3) {
				check(wgsl.find("var<uniform> u_raw : array<vec4<u32>, 2>") != std::string::npos, label + ": 28 host bytes occupy two vec4s");
				check(wgsl.find("vec3u(u_raw[0].w, u_raw[1].x, u_raw[1].y)") != std::string::npos, label + ": cross-group vec3 assembled from exact words");
			} else if (kind == Kind::SCALAR_VEC4) {
				const std::string raw = std::string(name) == "vec4_push" ? "pc_raw" : "u_raw";
				check(wgsl.find("var<uniform> " + raw + " : array<vec4<u32>, 2>") != std::string::npos, label + ": 24 host bytes occupy two vec4s");
				check(wgsl.find("vec4u(" + raw + "[0].y, " + raw + "[0].z, " + raw + "[0].w, " + raw + "[1].x)") != std::string::npos, label + ": cross-group vec4 assembled from exact words");
			} else if (kind == Kind::NATIVE) {
				check(wgsl.find("var<uniform> u : NativeLayout;") != std::string::npos, label + ": native std140 layout remains native");
			} else {
				check(wgsl.find("var<uniform> pc_raw : array<vec4<u32>, 2>") != std::string::npos, label + ": existing std430 packed array loader");
				check(wgsl.find("pc_raw[0].zw") != std::string::npos, label + ": aligned same-group swizzle retained");
			}
		}
	} catch (const std::exception &e) {
		if (kind == Kind::UNSUPPORTED) {
			check(std::string(e.what()).find("cannot be represented in WGSL") != std::string::npos,
					std::string(name) + ": explicit unsupported-layout error, got " + e.what());
		} else {
			check(false, std::string(name) + ": " + e.what());
		}
	}
}

// Minimal compute SPIR-V for "for (int i = start; i <= 3; i++) { last = i; }".
// The same loop with a zero start must retain its ordinary for header.
static void check_loop(int start, const std::string &out) {
	const uint32_t module[] = {
		0x07230203, 0x00010000, 0, 24, 0,
		0x20011, 1, 0x3000e, 0, 1, // Shader, Logical GLSL450
		0x5000f, 5, 10, 0x6e69616d, 0, 0x60010, 10, 17, 1, 1, 1,
		0x30005, 12, 0x69, // i
		0x20013, 1, 0x30021, 2, 1, 0x40015, 3, 32, 1, 0x20014, 4,
		0x40020, 5, 7, 3, 0x40020, 6, 6, 3,
		0x4002b, 3, 7, uint32_t(start), 0x4002b, 3, 8, 3, 0x4002b, 3, 9, 1,
		0x4003b, 6, 23, 6,
		0x50036, 1, 10, 0, 2, 0x200f8, 11,
		0x4003b, 5, 12, 7, 0x3003e, 12, 7, 0x200f9, 13,
		0x200f8, 13, 0x400f6, 18, 17, 0, 0x200f9, 14, // loop header
		0x200f8, 14, 0x4003d, 3, 19, 12, 0x500b3, 4, 20, 19, 8,
		0x400fa, 20, 15, 18, // i <= 3
		0x200f8, 15, 0x4003d, 3, 16, 12, 0x3003e, 23, 16, 0x200f9, 17,
		0x200f8, 17, 0x4003d, 3, 21, 12, 0x50080, 3, 22, 21, 9,
		0x3003e, 12, 22, 0x200f9, 13, // i++
		0x200f8, 18, 0x100fd, 0x10038,
	};
	CompilerWGSL compiler(module, sizeof(module) / sizeof(*module));
	const auto wgsl = compiler.compile();
	if (!out.empty()) {
		std::ofstream(out + (start < 0 ? "/negative.wgsl" : "/zero.wgsl")) << wgsl;
	}
	if (start < 0) {
		check(wgsl.find("for (") == std::string::npos && wgsl.find("loop") != std::string::npos, "negative start uses loop");
		const auto guard = wgsl.find("if (!(i <= 3)) { break; }");
		const auto continuing = wgsl.find("continuing");
		const auto step = wgsl.find("i++;");
		check(wgsl.find("var i = -3;") < guard && guard < continuing, "preserve negative start and inclusive bound");
		check(continuing < step && step != std::string::npos, "increment inside continuing");
	} else {
		check(wgsl.find("for (") != std::string::npos, "zero start retains for");
	}
}

int main(int argc, char **argv) {
	const std::string out = argc > 1 ? argv[1] : "";
	check_loop(-3, out);
	check_loop(0, out);
	run("vec3_ubo", vec3_ubo_spirv, Kind::SCALAR_VEC3, out);
	run("vec4_push", vec4_push_spirv, Kind::SCALAR_VEC4, out);
	run("vec4_ubo", vec4_ubo_spirv, Kind::SCALAR_VEC4, out);
	run("native", native_spirv, Kind::NATIVE, out);
	run("raw_std430", raw_std430_spirv, Kind::RAW, out);
	run("unsupported_storage", unsupported_storage_spirv, Kind::UNSUPPORTED, out);
	run("unsupported_nested", unsupported_nested_spirv, Kind::UNSUPPORTED, out);
	run("unsupported_shared", unsupported_shared_spirv, Kind::UNSUPPORTED, out);
	std::cout << "WGSL scalar uniform regression: " << (failures ? "FAILED" : "passed") << " (" << failures << " failures)\n";
	return failures ? 1 : 0;
}
