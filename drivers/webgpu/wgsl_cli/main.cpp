// spirv_cross_convert_cli — Standalone SPIR-V → WGSL converter for build-time precompilation.
//
// Runs the same 14 preprocessing passes as the Godot WebGPU runtime driver,
// then converts to WGSL via spirv-cross-wgsl. Produces output identical to what the engine
// generates at runtime, enabling precompilation of ubershader and specialized
// shader variants at build time.
//
// Usage:
//   spirv_cross_convert_cli [--texture-budget N] <file.spv>                       # single file → WGSL to stdout
//   spirv_cross_convert_cli --batch <file1.spv> <file2.spv>  # batch → JSON to stdout

#include "../spirv_preprocess.h"
#include "../spirv_cross_wgsl_wrapper.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

// Read a binary file into a byte vector.
static std::vector<uint8_t> read_file(const char *p_path) {
	std::ifstream f(p_path, std::ios::binary | std::ios::ate);
	if (!f.is_open()) {
		return {};
	}
	auto size = f.tellg();
	if (size <= 0) {
		return {};
	}
	std::vector<uint8_t> buf((size_t)size);
	f.seekg(0);
	f.read(reinterpret_cast<char *>(buf.data()), size);
	return buf;
}

static std::string convert_prepared(Vector<uint8_t> spv, std::string &r_error);

// Run the full SPIR-V preprocessing pipeline + spirv-cross-wgsl conversion.
// Returns WGSL string on success, empty string on failure (error written to r_error).
static std::string convert_spirv_to_wgsl(const std::vector<uint8_t> &p_spv_bytes, std::string &r_error) {
	if (p_spv_bytes.size() < 20 || (p_spv_bytes.size() % 4) != 0) {
		r_error = "Invalid SPIR-V: too small or not aligned to 4 bytes";
		return {};
	}

	// Wrap in Godot-compatible Vector for the preprocessing API.
	Vector<uint8_t> spv;
	spv.resize((int64_t)p_spv_bytes.size());
	memcpy(spv.ptrw(), p_spv_bytes.data(), p_spv_bytes.size());

	// Same as the driver (spirv_to_wgsl.cpp): keep specialization constants as
	// overrides when the translator accepts them, otherwise freeze and mark the WGSL.
	const bool has_spec_constants = spirv_preprocess::has_spec_constants(spv);
	bool freeze = has_spec_constants && !spirv_preprocess::spec_constants_fit_overrides(spv);
	bool budget_dependent = false;
	std::string wgsl = convert_prepared(spirv_preprocess::prepare_for_tint(spv, freeze, &budget_dependent), r_error);
	if (wgsl.empty() && !freeze && has_spec_constants) {
		freeze = true;
		wgsl = convert_prepared(spirv_preprocess::prepare_for_tint(spv, true, &budget_dependent), r_error);
	}
	if (!wgsl.empty() && (freeze || budget_dependent)) {
		wgsl = spirv_preprocess::wgsl_markers(freeze, budget_dependent) + wgsl;
	}
	return wgsl;
}

// spirv-cross-wgsl conversion of preprocessed SPIR-V.
static std::string convert_prepared(Vector<uint8_t> spv, std::string &r_error) {
	// Ensure SPIR-V version is at least 1.3 (0x00010300). The preprocessing
	// passes produce constructs (StorageBuffer storage class) that require 1.3,
	// but input SPIR-V may declare an older version in its header.
	if (spv.size() >= 20) {
		uint32_t version;
		memcpy(&version, spv.ptr() + 4, 4);
		if (version < 0x00010300) {
			version = 0x00010300;
			memcpy(spv.ptrw() + 4, &version, 4);
		}
	}

	// Convert to uint32_t words for spirv-cross-wgsl.
	size_t word_count = (size_t)spv.size() / 4;
	const uint32_t *words = reinterpret_cast<const uint32_t *>(spv.ptr());

	char *error_msg = nullptr;
	char *wgsl = spirv_cross_wgsl_spirv_to_wgsl(words, word_count, &error_msg);
	if (!wgsl) {
		r_error = error_msg ? error_msg : "WGSL conversion failed (unknown error)";
		free(error_msg);
		return {};
	}

	std::string result(wgsl);
	free(wgsl);
	return result;
}

// Escape a string for JSON output (handles \, ", newlines, tabs).
static std::string json_escape(const std::string &p_str) {
	std::string out;
	out.reserve(p_str.size() + p_str.size() / 8);
	for (char c : p_str) {
		switch (c) {
			case '"': out += "\\\""; break;
			case '\\': out += "\\\\"; break;
			case '\n': out += "\\n"; break;
			case '\r': out += "\\r"; break;
			case '\t': out += "\\t"; break;
			default: out += c; break;
		}
	}
	return out;
}

// Convert a single file in a forked child process. Fork isolation prevents
// one bad shader from killing the entire batch.
//
// Returns WGSL on success, or sets r_error on failure.
static std::string convert_isolated(const std::vector<uint8_t> &p_spv_bytes, std::string &r_error) {
	// Create a pipe for the child to send results back.
	int pipefd[2];
	if (pipe(pipefd) != 0) {
		// Fallback: convert in-process if pipe fails.
		return convert_spirv_to_wgsl(p_spv_bytes, r_error);
	}

	// Flush parent's stdout before forking so the child doesn't
	// inherit any buffered data.
	fflush(stdout);
	std::cout.flush();

	pid_t pid = fork();
	if (pid < 0) {
		close(pipefd[0]);
		close(pipefd[1]);
		return convert_spirv_to_wgsl(p_spv_bytes, r_error);
	}

	if (pid == 0) {
		// Child process.
		close(pipefd[0]); // Close read end.

		// Redirect stdout/stderr to /dev/null so translator crash messages and
		// C++ runtime flush on abort() don't corrupt the parent's JSON
		// output stream. Don't use fclose() — it flushes the parent's
		// buffered cout data (copied on fork), duplicating output.
		int devnull = open("/dev/null", O_WRONLY);
		if (devnull >= 0) {
			dup2(devnull, STDOUT_FILENO);
			dup2(devnull, STDERR_FILENO);
			close(devnull);
		}

		std::string err;
		std::string wgsl = convert_spirv_to_wgsl(p_spv_bytes, err);

		// Protocol: first byte is status ('W' = wgsl, 'E' = error).
		if (!wgsl.empty()) {
			char status = 'W';
			write(pipefd[1], &status, 1);
			write(pipefd[1], wgsl.data(), wgsl.size());
		} else {
			char status = 'E';
			write(pipefd[1], &status, 1);
			write(pipefd[1], err.data(), err.size());
		}
		close(pipefd[1]);
		_exit(0);
	}

	// Parent process.
	close(pipefd[1]); // Close write end.

	// Read all data from child.
	std::string data;
	char buf[4096];
	ssize_t n;
	while ((n = read(pipefd[0], buf, sizeof(buf))) > 0) {
		data.append(buf, (size_t)n);
	}
	close(pipefd[0]);

	int status;
	waitpid(pid, &status, 0);

	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0 || data.empty()) {
		r_error = "WGSL translator crashed on unsupported SPIR-V feature";
		return {};
	}

	if (data[0] == 'W') {
		return data.substr(1);
	} else {
		r_error = data.substr(1);
		return {};
	}
}

static void print_usage() {
	fprintf(stderr, "Usage:\n");
	fprintf(stderr, "  spirv_cross_convert_cli [--texture-budget N] <file.spv>                       Single file → WGSL to stdout\n");
	fprintf(stderr, "  spirv_cross_convert_cli --batch <file1.spv> [file2.spv]  Batch → JSON to stdout\n");
}

int main(int argc, char *argv[]) {
	if (argc >= 4 && strcmp(argv[1], "--texture-budget") == 0) {
		char *end = nullptr;
		const long budget = strtol(argv[2], &end, 10);
		if (*end != 0 || budget < spirv_preprocess::MIN_TEXTURE_BUDGET || budget > spirv_preprocess::DEFAULT_TEXTURE_BUDGET) {
			fprintf(stderr, "Expected a texture budget between 16 and 48.\n");
			return 1;
		}
		spirv_preprocess::set_texture_budget(uint32_t(budget));
		argc -= 2;
		argv += 2;
	}

	if (argc < 2) {
		print_usage();
		return 1;
	}

	bool batch_mode = (strcmp(argv[1], "--batch") == 0);

	if (batch_mode) {
		if (argc < 3) {
			fprintf(stderr, "Error: --batch requires at least one file argument.\n");
			return 1;
		}

		// Batch mode: output JSON { "path": "wgsl" | {"error": "msg"}, ... }
		std::cout << "{" << std::endl;
		for (int i = 2; i < argc; i++) {
			const char *path = argv[i];
			auto spv_bytes = read_file(path);

			std::cout << "  \"" << json_escape(path) << "\": ";

			if (spv_bytes.empty()) {
				std::cout << "{\"error\": \"Failed to read file\"}";
			} else {
				std::string error;
				std::string wgsl = convert_isolated(spv_bytes, error);
				if (wgsl.empty()) {
					std::cout << "{\"error\": \"" << json_escape(error) << "\"}";
				} else {
					std::cout << "\"" << json_escape(wgsl) << "\"";
				}
			}

			if (i + 1 < argc) {
				std::cout << ",";
			}
			std::cout << std::endl;
		}
		std::cout << "}" << std::endl;
		return 0;

	} else {
		// Single file mode: output WGSL to stdout.
		const char *path = argv[1];
		auto spv_bytes = read_file(path);
		if (spv_bytes.empty()) {
			fprintf(stderr, "Error: Failed to read '%s'\n", path);
			return 1;
		}

		std::string error;
		std::string wgsl = convert_spirv_to_wgsl(spv_bytes, error);
		if (wgsl.empty()) {
			fprintf(stderr, "Error: %s\n", error.c_str());
			return 1;
		}

		std::cout << wgsl;
		return 0;
	}
}
