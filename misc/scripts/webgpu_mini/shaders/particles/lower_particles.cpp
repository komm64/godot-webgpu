// SPDX-License-Identifier: MIT
#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include "spirv-tools/optimizer.hpp"
#include "spirv/unified1/spirv.hpp"

namespace {
std::vector<uint32_t> result;
std::string error;
constexpr unsigned descriptor_set = 2;
constexpr unsigned first_slot = 8;
constexpr unsigned slot_count = 7;

struct Binding {
	uint32_t id;
	uint32_t set = UINT32_MAX;
	uint32_t slot = UINT32_MAX;
	uint32_t slot_word = 0;
};

uint32_t fail(const char *why) {
	error = why;
	result.clear();
	return 0;
}
} // namespace

extern "C" uint32_t lower_particle_descriptors(const uint32_t *words, uint32_t count) {
	result.clear();
	error.clear();
	if (!words || count < 5 || count > (1u << 20) || words[0] != spv::MagicNumber) {
		return fail("invalid particle SPIR-V module");
	}
	std::vector<Binding> bindings;
	// Godot emits ordinary OpDecorate descriptors on this shader variant.
	// Do not reinterpret decoration groups or overwrite existing slots.
	for (uint32_t i = 5; i < count;) {
		const uint32_t size = words[i] >> 16;
		const uint32_t op = words[i] & 0xffffu;
		if (!size || size > count - i) {
			return fail("malformed particle SPIR-V instruction");
		}
		if (op == spv::OpDecorationGroup || op == spv::OpGroupDecorate || op == spv::OpGroupMemberDecorate) {
			return fail("particle descriptor decoration groups are not supported");
		}
		if (op == spv::OpDecorate && size == 4 &&
				(words[i + 2] == spv::DecorationBinding || words[i + 2] == spv::DecorationDescriptorSet)) {
			const auto id = words[i + 1];
			auto entry = std::find_if(bindings.begin(), bindings.end(), [id](const Binding &b) { return b.id == id; });
			if (entry == bindings.end()) {
				if (bindings.size() >= 256) {
					return fail("particle shader descriptor limit exceeded");
				}
				bindings.push_back({ id });
				entry = bindings.end() - 1;
			}
			if (words[i + 2] == spv::DecorationBinding) {
				if (entry->slot_word) {
					return fail("duplicate particle binding");
				}
				entry->slot = words[i + 3];
				entry->slot_word = i + 3;
			} else {
				if (entry->set != UINT32_MAX) {
					return fail("duplicate particle descriptor set");
				}
				entry->set = words[i + 3];
			}
		}
		i += size;
	}

	uint32_t target = 0;
	for (const Binding &b : bindings) {
		if (b.set != descriptor_set) {
			continue;
		}
		if (b.slot >= first_slot && b.slot < first_slot + slot_count) {
			return fail("particle collision textures would overlap another descriptor");
		}
		if (b.slot == 0) {
			if (target) {
				return fail("ambiguous particle collision texture array");
			}
			target = b.slot_word;
		}
	}

	if (!target) {
		result.assign(words, words + count);
		return uint32_t(result.size());
	}
	std::vector<uint32_t> relocated(words, words + count);
	relocated[target] = first_slot;
	spvtools::Optimizer optimizer(SPV_ENV_VULKAN_1_2);
	optimizer.SetMessageConsumer([](spv_message_level_t level, const char *, const spv_position_t &, const char *message) {
		if (level <= SPV_MSG_ERROR && error.empty() && message) {
			error = message;
		}
	});
	// Expand varying opaque access before splitting bindings. Eliminate
	// the old array reads, which are dead after the switch expansion.
	optimizer.RegisterPass(spvtools::CreateReplaceDescArrayAccessUsingVarIndexPass());
	optimizer.RegisterPass(spvtools::CreateAggressiveDCEPass());
	optimizer.RegisterPass(spvtools::CreateDescriptorScalarReplacementPass());
	if (!optimizer.Run(relocated.data(), relocated.size(), &result)) {
		result.clear();
		if (error.empty()) {
			error = "particle descriptor lowering failed";
		}
		return 0;
	}
	return uint32_t(result.size());
}

extern "C" const uint32_t *lowering_result() {
	return result.data();
}

extern "C" const char *lowering_error() {
	return error.c_str();
}
