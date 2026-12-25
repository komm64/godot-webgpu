#[versions]

float_tex = "#define SAMPLER_TYPE sampler2D\n#define VEC_TYPE vec4";
uint_tex = "#define SAMPLER_TYPE usampler2D\n#define VEC_TYPE uvec4";
sint_tex = "#define SAMPLER_TYPE isampler2D\n#define VEC_TYPE ivec4";

#[compute]
#version 450

VERSION_DEFINES

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0) uniform SAMPLER_TYPE src_tex;
layout(set = 0, binding = 1, std430) writeonly buffer OutBuf {
	VEC_TYPE values[];
} out_buf;

layout(push_constant, std430) uniform Params {
	int width;
	int height;
	int mip;
	int pad;
} pc;

void main() {
	int idx = 0;
	for (int y = 0; y < pc.height; y++) {
		for (int x = 0; x < pc.width; x++) {
			out_buf.values[idx++] = texelFetch(src_tex, ivec2(x, y), pc.mip);
		}
	}
}
