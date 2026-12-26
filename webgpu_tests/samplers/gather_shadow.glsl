#[compute]
#version 450

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0) uniform sampler2DShadow src_tex;
layout(set = 0, binding = 1, std430) writeonly buffer OutBuf {
	vec4 values[];
} out_buf;

void main() {
	// 4x4 depth texture; uv = (0.5, 0.5) -> midpoint of {(1,1), (2,1), (1,2), (2,2)}.
	vec2 uv = vec2(0.5, 0.5);
	out_buf.values[0] = textureGather(src_tex, uv, 0.25);
	out_buf.values[1] = textureGather(src_tex, uv, 0.50);
	out_buf.values[2] = textureGather(src_tex, uv, 0.75);
}
