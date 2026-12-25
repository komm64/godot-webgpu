#[compute]
#version 450

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0) uniform texture2D tex_a;
layout(set = 0, binding = 1) uniform texture2D tex_b;
layout(set = 0, binding = 2) uniform sampler samp_nearest;
layout(set = 0, binding = 3) uniform sampler samp_linear;
layout(set = 0, binding = 4) uniform sampler samp_arr[3];
layout(set = 0, binding = 5, std430) writeonly buffer OutBuf {
	vec4 values[];
} out_buf;

void main() {
	// 4x4 textures. uv_frac = (1.75 / 4.0, 2.25 / 4.0):
	// nearest selects texel (1, 2); linear blends (1,1),(2,1),(1,2),(2,2) with weights (0.25, 0.75).
	vec2 uv_frac = vec2(1.75 / 4.0, 2.25 / 4.0);
	out_buf.values[0] = textureLod(sampler2D(tex_a, samp_nearest), uv_frac, 0.0);
	out_buf.values[1] = textureLod(sampler2D(tex_a, samp_linear), uv_frac, 0.0);

	// Array of samplers with constant indices (0 = REPEAT nearest, 1 = MIRRORED_REPEAT nearest, 2 = CLAMP_TO_EDGE linear).
	vec2 uv_neg = vec2(-0.375, 0.375);
	out_buf.values[2] = textureLod(sampler2D(tex_a, samp_arr[0]), uv_neg, 0.0);
	out_buf.values[3] = textureLod(sampler2D(tex_a, samp_arr[1]), uv_neg, 0.0);
	out_buf.values[4] = textureLod(sampler2D(tex_a, samp_arr[2]), uv_frac, 0.0);

	// One sampler for several textures.
	out_buf.values[5] = textureLod(sampler2D(tex_b, samp_linear), uv_frac, 0.0);
	out_buf.values[6] = textureLod(sampler2D(tex_b, samp_nearest), uv_frac, 0.0);
	out_buf.values[7] = textureLod(sampler2D(tex_b, samp_arr[0]), uv_neg, 0.0);
}
