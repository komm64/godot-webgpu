#[compute]
#version 450

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

struct PadInner {
	float a;
	vec2 b;
	float c;
};

struct PadOuter {
	float head;
	PadInner inner;
	float tail;
};

layout(set = 0, binding = 0, std140) uniform Ubo {
	float farr[3];
	vec2 v2arr[3];
	mat3 m3;
	mat2 m2;
	layout(row_major) mat3x4 rm3x4;
	PadOuter nested;
	float after_nested;
} ubo;

layout(set = 0, binding = 1, std430) writeonly buffer OutBuf {
	uint data[41];
} out_buf;

void main() {
	int o = 0;
	for (int i = 0; i < 3; i++) {
		out_buf.data[o++] = floatBitsToUint(ubo.farr[i]);
	}
	for (int i = 0; i < 3; i++) {
		out_buf.data[o++] = floatBitsToUint(ubo.v2arr[i].x);
		out_buf.data[o++] = floatBitsToUint(ubo.v2arr[i].y);
	}
	for (int c = 0; c < 3; c++) {
		for (int r = 0; r < 3; r++) {
			out_buf.data[o++] = floatBitsToUint(ubo.m3[c][r]);
		}
	}
	for (int c = 0; c < 2; c++) {
		for (int r = 0; r < 2; r++) {
			out_buf.data[o++] = floatBitsToUint(ubo.m2[c][r]);
		}
	}
	for (int c = 0; c < 3; c++) {
		for (int r = 0; r < 4; r++) {
			out_buf.data[o++] = floatBitsToUint(ubo.rm3x4[c][r]);
		}
	}
	out_buf.data[o++] = floatBitsToUint(ubo.nested.head);
	out_buf.data[o++] = floatBitsToUint(ubo.nested.inner.a);
	out_buf.data[o++] = floatBitsToUint(ubo.nested.inner.b.x);
	out_buf.data[o++] = floatBitsToUint(ubo.nested.inner.b.y);
	out_buf.data[o++] = floatBitsToUint(ubo.nested.inner.c);
	out_buf.data[o++] = floatBitsToUint(ubo.nested.tail);
	out_buf.data[o++] = floatBitsToUint(ubo.after_nested);
}
