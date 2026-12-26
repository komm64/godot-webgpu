#[compute]
#version 450

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0) uniform sampler2D src_tex;
layout(set = 0, binding = 1, std430) writeonly buffer OutBuf {
	vec4 value;
} out_buf;

void main() {
	out_buf.value = textureLod(src_tex, vec2(0.5, 0.5), 0.0);
}
