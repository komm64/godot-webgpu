#[compute]
#version 450

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

struct Vec3Uint {
	vec3 p;
	uint id;
};

struct Inner {
	vec2 a;
	float b;
};

struct Outer {
	float x;
	Inner sub;
	uint y;
};

layout(set = 0, binding = 0, std430) readonly buffer InBuf {
	float f0;
	vec2 v2;
	vec3 v3;
	float f_after_v3;
	mat3 m3;
	mat4 m4;
	layout(row_major) mat4 rm4;
	mat3x4 m3x4;
	float farr[5];
	Vec3Uint items[2];
	Outer nested;
	uint tail[];
} inp;

layout(set = 0, binding = 1, std430) writeonly buffer OutBuf {
	uint data[84];
} out_buf;

void main() {
	int o = 0;
	out_buf.data[o++] = floatBitsToUint(inp.f0);
	out_buf.data[o++] = floatBitsToUint(inp.v2.x);
	out_buf.data[o++] = floatBitsToUint(inp.v2.y);
	out_buf.data[o++] = floatBitsToUint(inp.v3.x);
	out_buf.data[o++] = floatBitsToUint(inp.v3.y);
	out_buf.data[o++] = floatBitsToUint(inp.v3.z);
	out_buf.data[o++] = floatBitsToUint(inp.f_after_v3);

	for (int c = 0; c < 3; c++) {
		for (int r = 0; r < 3; r++) {
			out_buf.data[o++] = floatBitsToUint(inp.m3[c][r]);
		}
	}
	for (int c = 0; c < 4; c++) {
		for (int r = 0; r < 4; r++) {
			out_buf.data[o++] = floatBitsToUint(inp.m4[c][r]);
		}
	}
	for (int c = 0; c < 4; c++) {
		for (int r = 0; r < 4; r++) {
			out_buf.data[o++] = floatBitsToUint(inp.rm4[c][r]);
		}
	}
	for (int c = 0; c < 3; c++) {
		for (int r = 0; r < 4; r++) {
			out_buf.data[o++] = floatBitsToUint(inp.m3x4[c][r]);
		}
	}
	for (int i = 0; i < 5; i++) {
		out_buf.data[o++] = floatBitsToUint(inp.farr[i]);
	}
	for (int i = 0; i < 2; i++) {
		out_buf.data[o++] = floatBitsToUint(inp.items[i].p.x);
		out_buf.data[o++] = floatBitsToUint(inp.items[i].p.y);
		out_buf.data[o++] = floatBitsToUint(inp.items[i].p.z);
		out_buf.data[o++] = inp.items[i].id;
	}
	out_buf.data[o++] = floatBitsToUint(inp.nested.x);
	out_buf.data[o++] = floatBitsToUint(inp.nested.sub.a.x);
	out_buf.data[o++] = floatBitsToUint(inp.nested.sub.a.y);
	out_buf.data[o++] = floatBitsToUint(inp.nested.sub.b);
	out_buf.data[o++] = inp.nested.y;

	int tlen = inp.tail.length();
	out_buf.data[o++] = uint(tlen);
	out_buf.data[o++] = inp.tail[0];
	out_buf.data[o++] = inp.tail[1];
	out_buf.data[o++] = inp.tail[2];
	out_buf.data[o++] = inp.tail[3];
	out_buf.data[o++] = inp.tail[tlen - 1];
}
