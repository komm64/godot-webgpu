#[compute]
#version 450

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0) uniform sampler2D src_tex;
layout(set = 0, binding = 1, std430) writeonly buffer OutBuf {
	ivec4 values[];
} out_buf;

void main() {
	int levels = textureQueryLevels(src_tex);
	out_buf.values[0] = ivec4(levels, 0, 0, 0);
	for (int m = 0; m < 5; m++) {
		ivec2 sz = textureSize(src_tex, m);
		out_buf.values[1 + m] = ivec4(sz.x, sz.y, 0, 0);
	}
}
