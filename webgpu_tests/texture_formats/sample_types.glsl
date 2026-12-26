#[versions]

t1d = "#define MODE_1D";
t2d_arr = "#define MODE_2D_ARR";
tcube = "#define MODE_CUBE";
tcube_arr = "#define MODE_CUBE_ARR";
t3d = "#define MODE_3D";

#[compute]
#version 450

VERSION_DEFINES

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

#if defined(MODE_1D)
layout(set = 0, binding = 0) uniform sampler1D src_tex;
#elif defined(MODE_2D_ARR)
layout(set = 0, binding = 0) uniform sampler2DArray src_tex;
#elif defined(MODE_CUBE)
layout(set = 0, binding = 0) uniform samplerCube src_tex;
#elif defined(MODE_CUBE_ARR)
layout(set = 0, binding = 0) uniform samplerCubeArray src_tex;
#elif defined(MODE_3D)
layout(set = 0, binding = 0) uniform sampler3D src_tex;
#endif

layout(set = 0, binding = 1, std430) writeonly buffer OutBuf {
	vec4 values[];
} out_buf;

void main() {
#if defined(MODE_1D)
	for (int x = 0; x < 4; x++) {
		out_buf.values[x] = texelFetch(src_tex, x, 0);
	}
#elif defined(MODE_2D_ARR)
	for (int layer = 0; layer < 3; layer++) {
		out_buf.values[layer] = texelFetch(src_tex, ivec3(2, 2, layer), 0);
	}
#elif defined(MODE_CUBE)
	const vec3 dirs[6] = vec3[](
		vec3(1.0, 0.0, 0.0),
		vec3(-1.0, 0.0, 0.0),
		vec3(0.0, 1.0, 0.0),
		vec3(0.0, -1.0, 0.0),
		vec3(0.0, 0.0, 1.0),
		vec3(0.0, 0.0, -1.0)
	);
	for (int f = 0; f < 6; f++) {
		out_buf.values[f] = textureLod(src_tex, dirs[f], 0.0);
	}
#elif defined(MODE_CUBE_ARR)
	const vec3 dirs[6] = vec3[](
		vec3(1.0, 0.0, 0.0),
		vec3(-1.0, 0.0, 0.0),
		vec3(0.0, 1.0, 0.0),
		vec3(0.0, -1.0, 0.0),
		vec3(0.0, 0.0, 1.0),
		vec3(0.0, 0.0, -1.0)
	);
	int idx = 0;
	for (int c = 0; c < 2; c++) {
		for (int f = 0; f < 6; f++) {
			out_buf.values[idx++] = textureLod(src_tex, vec4(dirs[f], float(c)), 0.0);
		}
	}
#elif defined(MODE_3D)
	for (int z = 0; z < 4; z++) {
		out_buf.values[z] = texelFetch(src_tex, ivec3(2, 2, z), 0);
	}
#endif
}
