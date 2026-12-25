#[compute]
#version 450

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0, std430) readonly buffer InBuf {
	mat4 m4;
	vec4 v4;
	mat3 m3a;
	mat3 m3b;
	mat2x3 m2x3;
	vec2 v2;
	vec3 v3a;
	int col_idx;
	int row_idx;
	int w_col;
	int w_row;
	float w_val;
} inp;

layout(set = 0, binding = 1, std430) writeonly buffer OutBuf {
	uint data[94];
} out_buf;

void main() {
	int o = 0;

	// mat4 * vec4 (4 floats: 0..3).
	vec4 mv = inp.m4 * inp.v4;
	out_buf.data[o++] = floatBitsToUint(mv.x);
	out_buf.data[o++] = floatBitsToUint(mv.y);
	out_buf.data[o++] = floatBitsToUint(mv.z);
	out_buf.data[o++] = floatBitsToUint(mv.w);

	// vec4 * mat4 (4 floats: 4..7).
	vec4 vm = inp.v4 * inp.m4;
	out_buf.data[o++] = floatBitsToUint(vm.x);
	out_buf.data[o++] = floatBitsToUint(vm.y);
	out_buf.data[o++] = floatBitsToUint(vm.z);
	out_buf.data[o++] = floatBitsToUint(vm.w);

	// mat3 * mat3 (9 floats: 8..16).
	mat3 mm3 = inp.m3a * inp.m3b;
	for (int c = 0; c < 3; c++) {
		for (int r = 0; r < 3; r++) {
			out_buf.data[o++] = floatBitsToUint(mm3[c][r]);
		}
	}

	// mat2x3 * vec2 (3 floats: 17..19).
	vec3 ns = inp.m2x3 * inp.v2;
	out_buf.data[o++] = floatBitsToUint(ns.x);
	out_buf.data[o++] = floatBitsToUint(ns.y);
	out_buf.data[o++] = floatBitsToUint(ns.z);

	// transpose(mat2x3) -> mat3x2 (6 floats: 20..25).
	mat3x2 tm = transpose(inp.m2x3);
	for (int c = 0; c < 3; c++) {
		for (int r = 0; r < 2; r++) {
			out_buf.data[o++] = floatBitsToUint(tm[c][r]);
		}
	}

	// determinant of mat3 and mat4 (2 floats: 26..27).
	out_buf.data[o++] = floatBitsToUint(determinant(inp.m3a));
	out_buf.data[o++] = floatBitsToUint(determinant(inp.m4));

	// inverse of exactly invertible mat3 (9 floats: 28..36) and mat4 (16 floats: 37..52).
	mat3 inv3 = inverse(inp.m3a);
	for (int c = 0; c < 3; c++) {
		for (int r = 0; r < 3; r++) {
			out_buf.data[o++] = floatBitsToUint(inv3[c][r]);
		}
	}
	mat4 inv4 = inverse(inp.m4);
	for (int c = 0; c < 4; c++) {
		for (int r = 0; r < 4; r++) {
			out_buf.data[o++] = floatBitsToUint(inv4[c][r]);
		}
	}

	// outerProduct(vec3, vec2) -> mat2x3 (6 floats: 53..58).
	mat2x3 op = outerProduct(inp.v3a, inp.v2);
	for (int c = 0; c < 2; c++) {
		for (int r = 0; r < 3; r++) {
			out_buf.data[o++] = floatBitsToUint(op[c][r]);
		}
	}

	// matrixCompMult(mat3, mat3) (9 floats: 59..67).
	mat3 cm = matrixCompMult(inp.m3a, inp.m3b);
	for (int c = 0; c < 3; c++) {
		for (int r = 0; r < 3; r++) {
			out_buf.data[o++] = floatBitsToUint(cm[c][r]);
		}
	}

	// Dynamic column and element read from m4 (5 floats: 68..72).
	vec4 dcol = inp.m4[inp.col_idx];
	float delem = inp.m4[inp.col_idx][inp.row_idx];
	out_buf.data[o++] = floatBitsToUint(dcol.x);
	out_buf.data[o++] = floatBitsToUint(dcol.y);
	out_buf.data[o++] = floatBitsToUint(dcol.z);
	out_buf.data[o++] = floatBitsToUint(dcol.w);
	out_buf.data[o++] = floatBitsToUint(delem);

	// Dynamic write to m[i][j] (16 floats: 73..88) + also read back dynamically (1 float: 89).
	mat4 mw = inp.m4;
	mw[inp.w_col][inp.w_row] = inp.w_val;
	for (int c = 0; c < 4; c++) {
		for (int r = 0; r < 4; r++) {
			out_buf.data[o++] = floatBitsToUint(mw[c][r]);
		}
	}
	out_buf.data[o++] = floatBitsToUint(mw[inp.w_col][inp.w_row]);

	// Dynamic column read on mat3 (4 floats: 90..93).
	vec3 dcol3 = inp.m3b[inp.col_idx];
	float delem3 = inp.m3b[inp.col_idx][inp.row_idx];
	out_buf.data[o++] = floatBitsToUint(dcol3.x);
	out_buf.data[o++] = floatBitsToUint(dcol3.y);
	out_buf.data[o++] = floatBitsToUint(dcol3.z);
	out_buf.data[o++] = floatBitsToUint(delem3);
}
