#[compute]
#version 450

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0) uniform sampler2D tex2d;
layout(set = 0, binding = 1) uniform sampler2DArray tex_arr;

layout(set = 0, binding = 2, std430) readonly buffer InBuf {
	ivec2 fetch_c0;
	ivec2 fetch_c1;
	ivec2 fetch_c2;
	ivec2 fetch_c3;
	ivec2 offset_c0;
	ivec2 offset_c1;
	int mips[4];
	vec2 lod_uv0;
	vec2 lod_uv1;
	vec2 lod_uv2;
	vec2 lod_uv3;
	float lods[4];
	vec2 gather_uv;
	vec2 lod_off_uv0;
	vec2 lod_off_uv1;
	ivec3 arr_c0;
	ivec3 arr_c1;
	ivec3 arr_c2;
	ivec3 arr_c3;
	int arr_mip0;
	int arr_mip1;
} inp;

layout(set = 0, binding = 3, std430) writeonly buffer OutBuf {
	uint data[36];
} out_buf;

void main() {
	int o = 0;

	// 1. texelFetch with mips 0..3 (4 floats: 0..3).
	out_buf.data[o++] = floatBitsToUint(texelFetch(tex2d, inp.fetch_c0, inp.mips[0]).r);
	out_buf.data[o++] = floatBitsToUint(texelFetch(tex2d, inp.fetch_c1, inp.mips[1]).r);
	out_buf.data[o++] = floatBitsToUint(texelFetch(tex2d, inp.fetch_c2, inp.mips[2]).r);
	out_buf.data[o++] = floatBitsToUint(texelFetch(tex2d, inp.fetch_c3, inp.mips[3]).r);

	// 2. texelFetchOffset (2 floats: 4..5).
	out_buf.data[o++] = floatBitsToUint(texelFetchOffset(tex2d, inp.offset_c0, inp.mips[0], ivec2(2, -1)).r);
	out_buf.data[o++] = floatBitsToUint(texelFetchOffset(tex2d, inp.offset_c1, inp.mips[1], ivec2(-1, 1)).r);

	// 3. textureSize for each mip 0..3 (8 ints: 6..13).
	for (int i = 0; i < 4; i++) {
		ivec2 sz = textureSize(tex2d, inp.mips[i]);
		out_buf.data[o++] = uint(sz.x);
		out_buf.data[o++] = uint(sz.y);
	}

	// 4. textureQueryLevels (1 int: 14).
	out_buf.data[o++] = uint(textureQueryLevels(tex2d));

	// 5. textureLod with nearest sampler (4 floats: 15..18).
	out_buf.data[o++] = floatBitsToUint(textureLod(tex2d, inp.lod_uv0, inp.lods[0]).r);
	out_buf.data[o++] = floatBitsToUint(textureLod(tex2d, inp.lod_uv1, inp.lods[1]).r);
	out_buf.data[o++] = floatBitsToUint(textureLod(tex2d, inp.lod_uv2, inp.lods[2]).r);
	out_buf.data[o++] = floatBitsToUint(textureLod(tex2d, inp.lod_uv3, inp.lods[3]).r);

	// 6. textureGather of component 0 (4 floats: 19..22).
	vec4 g = textureGather(tex2d, inp.gather_uv, 0);
	out_buf.data[o++] = floatBitsToUint(g.x);
	out_buf.data[o++] = floatBitsToUint(g.y);
	out_buf.data[o++] = floatBitsToUint(g.z);
	out_buf.data[o++] = floatBitsToUint(g.w);

	// 7. textureLodOffset (2 floats: 23..24).
	out_buf.data[o++] = floatBitsToUint(textureLodOffset(tex2d, inp.lod_off_uv0, inp.lods[0], ivec2(-1, 2)).r);
	out_buf.data[o++] = floatBitsToUint(textureLodOffset(tex2d, inp.lod_off_uv1, inp.lods[1], ivec2(1, -1)).r);

	// 8. Array texture: texelFetch in each layer + mip 1 (4 floats: 25..28).
	out_buf.data[o++] = floatBitsToUint(texelFetch(tex_arr, inp.arr_c0, inp.arr_mip0).r);
	out_buf.data[o++] = floatBitsToUint(texelFetch(tex_arr, inp.arr_c1, inp.arr_mip0).r);
	out_buf.data[o++] = floatBitsToUint(texelFetch(tex_arr, inp.arr_c2, inp.arr_mip0).r);
	out_buf.data[o++] = floatBitsToUint(texelFetch(tex_arr, inp.arr_c3, inp.arr_mip1).r);

	// 9. Array texture: textureSize with layer count for mip 0 and mip 1 (6 ints: 29..34).
	ivec3 asz0 = textureSize(tex_arr, inp.arr_mip0);
	out_buf.data[o++] = uint(asz0.x);
	out_buf.data[o++] = uint(asz0.y);
	out_buf.data[o++] = uint(asz0.z);
	ivec3 asz1 = textureSize(tex_arr, inp.arr_mip1);
	out_buf.data[o++] = uint(asz1.x);
	out_buf.data[o++] = uint(asz1.y);
	out_buf.data[o++] = uint(asz1.z);

	// 10. textureQueryLevels on array texture (1 int: 35).
	out_buf.data[o++] = uint(textureQueryLevels(tex_arr));
}
