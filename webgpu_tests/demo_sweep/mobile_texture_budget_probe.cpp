// Fragment-only resource accounting using the same vendored WGSL compiler and
// dense-binding/alias scheme as the driver. This tests texture counts, not the
// renderer's final cross-stage layout or browser pipeline validation.
#include "spirv_wgsl.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <exception>
#include <fstream>
#include <iostream>
#include <string>
#include <tuple>
#include <vector>

using namespace spirv_cross_wgsl;

struct Binding {
	Resource resource;
	uint32_t set;
	uint32_t binding;
	uint32_t length;
	bool combined;
	bool texture;
	bool depth_alias;
};

int main(int argc, char **argv) {
	if (argc != 3) {
		return 2;
	}
	std::ifstream input(argv[1], std::ios::binary | std::ios::ate);
	const auto bytes = input.tellg();
	if (bytes <= 0 || bytes % 4) {
		return 2;
	}
	std::vector<uint32_t> words(bytes / 4);
	input.seekg(0);
	if (!input.read(reinterpret_cast<char *>(words.data()), bytes)) {
		return 2;
	}

	try {
		CompilerWGSL compiler(words);
		auto options = compiler.get_wgsl_options();
		options.resolve_binding_conflicts = false;
		options.omit_unused_resources = true;
		options.emulate_subgroups = true;
		options.default_float_storage_image_format = spv::ImageFormatRgba16f;
		options.read_only_storage_images_as_sampled = true;
		options.unsupported_images_as_buffers = true;
		auto common = compiler.get_common_options();
		common.vertex.flip_vert_y = true;
		compiler.set_common_options(common);

		const auto resources = compiler.get_shader_resources();
		std::vector<Binding> bindings;
		auto add = [&](const auto &list, bool combined, bool texture, bool depth_alias) {
			for (const auto &resource : list) {
				const auto &type = compiler.get_type(resource.type_id);
				const uint32_t length = type.array.empty() ? 1U : type.array[0];
				bindings.push_back({ resource, compiler.get_decoration(resource.id, spv::DecorationDescriptorSet),
						compiler.get_decoration(resource.id, spv::DecorationBinding), length, combined, texture, depth_alias && length == 1 });
			}
		};
		add(resources.uniform_buffers, false, false, false);
		add(resources.storage_buffers, false, false, false);
		add(resources.sampled_images, true, true, false);
		add(resources.separate_images, false, true, true);
		add(resources.separate_samplers, false, false, false);
		add(resources.storage_images, false, false, false);
		add(resources.subpass_inputs, false, true, false);
		std::sort(bindings.begin(), bindings.end(), [](const Binding &a, const Binding &b) {
			return std::tie(a.set, a.binding) < std::tie(b.set, b.binding);
		});

		std::array<uint32_t, 8> next{};
		for (const Binding &binding : bindings) {
			uint32_t &slot = next.at(binding.set);
			compiler.set_decoration(binding.resource.id, spv::DecorationBinding, slot);
			if (binding.combined) {
				compiler.set_sampler_part_binding(binding.resource.id, slot + binding.length);
			}
			slot += binding.length * (binding.combined ? 2 : 1);
		}
		options.push_constant_group = 3;
		options.push_constant_binding = next[3]++;
		compiler.set_wgsl_options(options);
		for (const Binding &binding : bindings) {
			if (binding.depth_alias) {
				compiler.set_depth_alias_binding(binding.resource.id, next.at(binding.set)++);
			}
		}

		const std::string wgsl = compiler.compile();
		std::ofstream output(argv[2]);
		if (!(output << wgsl)) {
			return 2;
		}
		for (const Binding &binding : bindings) {
			if (!binding.texture) {
				continue;
			}
			uint32_t active = 0;
			if (binding.length == 1) {
				active = compiler.is_resource_active(binding.resource.id);
			} else {
				for (uint32_t i = 0; i < binding.length; i++) {
					active += compiler.is_resource_array_element_active(binding.resource.id, i);
				}
			}
			std::cout << binding.resource.name << ' ' << active << ' ' << compiler.is_depth_alias_used(binding.resource.id) << '\n';
		}
	} catch (const std::exception &error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
