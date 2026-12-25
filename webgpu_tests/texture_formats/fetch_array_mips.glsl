#[compute]
#version 450

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0) uniform sampler2DArray src_tex;
layout(set = 0, binding = 1, std430) writeonly buffer OutBuf {
	vec4 values[54];
} out_buf;

void main() {
	const ivec2 mip_sizes[3] = ivec2[](
		ivec2(5, 3),
		ivec2(2, 1),
		ivec2(1, 1)
	);
	int idx = 0;
	for (int layer = 0; layer < 3; layer++) {
		for (int mip = 0; mip < 3; mip++) {
			ivec2 sz = mip_sizes[mip];
			for (int y = 0; y < sz.y; y++) {
				for (int x = 0; x < sz.x; x++) {
					out_buf.values[idx++] = texelFetch(src_tex, ivec3(x, y, layer), mip);
				}
			}
		}
	}
}
