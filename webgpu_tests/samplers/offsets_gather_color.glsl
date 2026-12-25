#[compute]
#version 450

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0) uniform sampler2D src_tex;
layout(set = 0, binding = 1, std430) writeonly buffer OutBuf {
	vec4 values[];
} out_buf;

void main() {
	// Texture is 8x8 with 2 mip levels (8x8 and 4x4).
	vec2 uv_center = vec2(3.5 / 8.0, 3.5 / 8.0);
	out_buf.values[0] = textureLodOffset(src_tex, uv_center, 0.0, ivec2(2, -1));
	out_buf.values[1] = textureLodOffset(src_tex, uv_center, 0.0, ivec2(-3, 2));
	out_buf.values[2] = textureLodOffset(src_tex, uv_center, 0.0, ivec2(4, 4));

	// Mip 1 (4x4), base texel (1, 1) centre = 1.5 / 4.0.
	vec2 uv_mip1 = vec2(1.5 / 4.0, 1.5 / 4.0);
	out_buf.values[3] = textureLodOffset(src_tex, uv_mip1, 1.0, ivec2(1, -1));
	out_buf.values[4] = textureLodOffset(src_tex, uv_mip1, 1.0, ivec2(-1, 2));

	// Midpoint of {(2,3), (3,3), (2,4), (3,4)} -> u = 3.0/8.0, v = 4.0/8.0.
	vec2 uv_gather = vec2(3.0 / 8.0, 4.0 / 8.0);
	out_buf.values[5] = textureGather(src_tex, uv_gather, 0);
	out_buf.values[6] = textureGather(src_tex, uv_gather, 1);
	out_buf.values[7] = textureGather(src_tex, uv_gather, 2);
	out_buf.values[8] = textureGather(src_tex, uv_gather, 3);

	out_buf.values[9] = textureGatherOffset(src_tex, uv_gather, ivec2(2, -2), 0);
	out_buf.values[10] = textureGatherOffset(src_tex, uv_gather, ivec2(2, -2), 1);
	out_buf.values[11] = textureGatherOffset(src_tex, uv_gather, ivec2(-2, 3), 2);
	out_buf.values[12] = textureGatherOffset(src_tex, uv_gather, ivec2(-2, 3), 3);
}
