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

enum class Kind { SCALAR_VEC3, SCALAR_VEC4, NATIVE, RAW, LOOPS, UNSUPPORTED };

static size_t count(const std::string &text, const std::string &needle) {
	size_t found = 0;
	for (size_t pos = text.find(needle); pos != std::string::npos; pos = text.find(needle, pos + needle.size())) {
		found++;
	}
	return found;
}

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

		std::string first_wgsl;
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
			} else if (kind == Kind::LOOPS) {
				check(count(wgsl, "var i ") == 1, label + ": outer loop variable declared once");
				check(count(wgsl, "var j ") == 1, label + ": inner loop variable declared once");
				if (pass == 1) {
					first_wgsl = wgsl;
				}
				check(wgsl == first_wgsl, label + ": repeated compile gives the same WGSL");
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

int main(int argc, char **argv) {
	const std::string out = argc > 1 ? argv[1] : "";
	run("vec3_ubo", vec3_ubo_spirv, Kind::SCALAR_VEC3, out);
	run("vec4_push", vec4_push_spirv, Kind::SCALAR_VEC4, out);
	run("vec4_ubo", vec4_ubo_spirv, Kind::SCALAR_VEC4, out);
	run("native", native_spirv, Kind::NATIVE, out);
	run("nested_loops", nested_loops_spirv, Kind::LOOPS, out);
	run("raw_std430", raw_std430_spirv, Kind::RAW, out);
	run("unsupported_storage", unsupported_storage_spirv, Kind::UNSUPPORTED, out);
	run("unsupported_nested", unsupported_nested_spirv, Kind::UNSUPPORTED, out);
	run("unsupported_shared", unsupported_shared_spirv, Kind::UNSUPPORTED, out);
	std::cout << "WGSL scalar uniform regression: " << (failures ? "FAILED" : "passed") << " (" << failures << " failures)\n";
	return failures ? 1 : 0;
}
