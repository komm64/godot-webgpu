#[compute]
#version 450

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

layout(constant_id = 0) const bool SC_BOOL = true;
layout(constant_id = 1) const int SC_INT = -7;
layout(constant_id = 2) const uint SC_UINT = 0x80000005u;
layout(constant_id = 3) const float SC_FLOAT = 2.5;
layout(constant_id = 4) const int SC_ARR_LEN = 3;
layout(constant_id = 5) const int SC_LOOP_COUNT = 4;

layout(set = 0, binding = 0, std430) readonly buffer InBuf {
	int in_a;
	int in_b;
	int in_i;
	uint in_u;
	float in_f;
	float arr_vals[8];
	int loop_vals[8];
} inp;

layout(set = 0, binding = 1, std430) writeonly buffer OutBuf {
	uint data[8];
} out_buf;

// WGSL allows override-sized arrays only in workgroup memory; single invocation needs no barrier.
shared float shared_arr[SC_ARR_LEN];

void main() {
	int bool_sel = SC_BOOL ? inp.in_a : inp.in_b;
	int int_res = SC_INT + inp.in_i;
	uint uint_res = SC_UINT ^ inp.in_u;
	float float_res = SC_FLOAT * inp.in_f;

	for (int i = 0; i < SC_ARR_LEN; i++) {
		shared_arr[i] = inp.arr_vals[i] * float(i + 1);
	}
	float arr_sum = 0.0;
	for (int i = 0; i < SC_ARR_LEN; i++) {
		arr_sum += shared_arr[i];
	}

	int loop_sum = 0;
	for (int i = 0; i < SC_LOOP_COUNT; i++) {
		loop_sum += inp.loop_vals[i];
	}

	out_buf.data[0] = uint(bool_sel);
	out_buf.data[1] = uint(int_res);
	out_buf.data[2] = uint_res;
	out_buf.data[3] = floatBitsToUint(float_res);
	out_buf.data[4] = floatBitsToUint(arr_sum);
	out_buf.data[5] = uint(loop_sum);
	out_buf.data[6] = uint(SC_ARR_LEN);
	out_buf.data[7] = uint(SC_LOOP_COUNT);
}
