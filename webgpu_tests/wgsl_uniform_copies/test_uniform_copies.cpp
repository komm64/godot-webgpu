// Standalone regression for the vendored WGSL translator. No Godot/Browsers needed.
#include "fixtures.h"
#include "spirv_wgsl.hpp"

#include <fstream>
#include <iostream>
#include <string>
#include <vector>

using namespace SPIRV_CROSS_NAMESPACE;

static int failures = 0;

static void check(bool condition, const std::string &description) {
	if (!condition) {
		std::cerr << "FAIL: " << description << '\n';
		failures++;
	}
}

static size_t occurrences(const std::string &s, const std::string &needle) {
	size_t count = 0;
	size_t pos = 0;
	while ((pos = s.find(needle, pos)) != std::string::npos) {
		count++;
		pos += needle.size();
	}
	return count;
}

static std::string function_body(const std::string &wgsl, const std::string &name) {
	const size_t signature = wgsl.find("fn " + name + "(");
	if (signature == std::string::npos) {
		return {};
	}
	const size_t start = wgsl.find('{', signature);
	if (start == std::string::npos) {
		return {};
	}
	uint32_t depth = 1;
	for (size_t i = start + 1; i < wgsl.size(); i++) {
		if (wgsl[i] == '{') {
			depth++;
		} else if (wgsl[i] == '}' && --depth == 0) {
			return wgsl.substr(start + 1, i - start - 1);
		}
	}
	return {};
}

static void check_literal_collision(const uint32_t *words, size_t size) {
	bool variable_29 = false;
	bool instruction_29 = false;
	for (size_t i = 5; i < size;) {
		const uint32_t count = words[i] >> 16;
		const uint32_t op = words[i] & 0xffffU;
		if (count == 0 || count > size - i) {
			check(false, "valid SPIR-V fixture instruction length");
			return;
		}
		if (op == spv::OpVariable && count >= 4 && words[i + 2] == 29 && words[i + 3] == spv::StorageClassPushConstant) {
			variable_29 = true;
		}
		if (op == spv::OpExtInst && count >= 5 && words[i + 4] == 29) {
			instruction_29 = true; // GLSL.std.450 Exp2.
		}
		i += count;
	}
	check(variable_29 && instruction_29, "fixed literal fixture still contains the genuine ID/opcode collision");
}

enum class TestKind { DYNAMIC, LITERAL, BARRIER, NATIVE };

template <size_t N>
static void run(const char *name, const uint32_t (&spirv)[N], TestKind kind, const std::string &output_dir) {
	try {
		CompilerWGSL compiler(spirv, N);
		auto options = compiler.get_wgsl_options();
		options.resolve_binding_conflicts = false;
		options.omit_unused_resources = true;
		options.push_constant_group = 3;
		options.push_constant_binding = 0;
		compiler.set_wgsl_options(options);

		for (int attempt = 1; attempt <= 2; attempt++) {
			const std::string wgsl = compiler.compile();
			const std::string label = std::string(name) + " compile #" + std::to_string(attempt);
			if (!output_dir.empty()) {
				std::ofstream file(output_dir + "/" + name + "-" + std::to_string(attempt) + ".wgsl");
				file << wgsl;
			}
			if (kind == TestKind::NATIVE) {
				check(wgsl.find("var<uniform> u : NormalLayout;") != std::string::npos, label + ": native std140 uniform");
				check(occurrences(wgsl, "u_load()") == 0, label + ": no raw loader for naturally representable uniform");
				continue;
			}

			const std::string reader = kind == TestKind::BARRIER ? "sync_group" : "read_pc";
			const std::string body = function_body(wgsl, reader);
			check(!body.empty(), label + ": reader function emitted");
			check(occurrences(body, "var pc = pc_load();") == 1, label + ": exactly one local copy in the reader");
			check(occurrences(wgsl, "var pc = pc_load();") == 1, label + ": no copies in unrelated functions");
			if (kind == TestKind::LITERAL) {
				const std::string pure = function_body(wgsl, "pure");
				check(pure.find("exp2(") != std::string::npos, label + ": actual literal-bearing function emitted");
				check(pure.find("pc_load(") == std::string::npos, label + ": opcode literal is not a uniform variable access");
			} else if (kind == TestKind::BARRIER) {
				check(body.find("workgroupBarrier()") != std::string::npos, label + ": barrier preserved");
				check(body.find("pc.flags[0") != std::string::npos, label + ": condition still uses the local uniform copy");
			} else {
				check(body.find("pc.values[i]") != std::string::npos, label + ": dynamic indexing preserved");
			}
		}
	} catch (const std::exception &e) {
		check(false, std::string(name) + ": " + e.what());
	}
}

int main(int argc, char **argv) {
	const std::string output_dir = argc > 1 ? argv[1] : "";
	check_literal_collision(literal_spirv, sizeof(literal_spirv) / sizeof(uint32_t));
	run("dynamic", dynamic_spirv, TestKind::DYNAMIC, output_dir);
	run("literal", literal_spirv, TestKind::LITERAL, output_dir);
	run("barrier", barrier_spirv, TestKind::BARRIER, output_dir);
	run("native", native_spirv, TestKind::NATIVE, output_dir);
	std::cout << "WGSL uniform-copy regressions: " << (failures ? "FAILED" : "passed") << " (" << failures << " failures)\n";
	return failures ? 1 : 0;
}
