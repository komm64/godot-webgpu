#[compute]
#version 450

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

struct Pair {
	int a;
	float b;
	ivec2 c;
};

layout(set = 0, binding = 0, std430) readonly buffer InBuf {
	int outer_n;
	int skip_i;
	int stop_i;
	int inner_n;
	int skip_j;
	int stop_j;
	int do_a_start;
	int do_a_limit;
	int do_b_start;
	int do_b_limit;
	int sw_in[4];
	int ret_in[3];
	int arr_in[4];
	int acc_init;
	int pair_x;
	float pair_y;
	int cond_a;
	int cond_b;
	vec4 t_va;
	vec4 t_vb;
	ivec3 t_iva;
	ivec3 t_ivb;
	int sc_false;
	int sc_true;
} inp;

layout(set = 0, binding = 1, std430) writeonly buffer OutBuf {
	uint data[40];
} out_buf;

int run_switch(int k) {
	int acc = 0;
	switch (k) {
		case 1:
			acc += 10;
		case 2:
			acc += 20;
			break;
		case 3:
			acc += 100;
		default:
			acc += 7;
			break;
	}
	return acc;
}

int classify_early(int x) {
	if (x < 0) {
		return -100;
	}
	for (int i = 1; i < 10; i++) {
		if (i * i > x) {
			return i;
		}
	}
	return 999;
}

int process_arr(int arr[4], inout int acc, out int max_v) {
	int sum = 0;
	max_v = arr[0];
	for (int i = 0; i < 4; i++) {
		sum += arr[i];
		if (arr[i] > max_v) {
			max_v = arr[i];
		}
	}
	arr[0] += 100;
	acc += sum;
	return sum + arr[0];
}

Pair make_pair(int x, float y) {
	Pair p;
	p.a = x * 3 + 1;
	p.b = y * 2.0 - 0.5;
	p.c = ivec2(x - 2, x + 5);
	return p;
}

bool bump(inout int counter, bool ret_val) {
	counter += 1;
	return ret_val;
}

void main() {
	int o = 0;

	// 1. Nested loops with break and continue (2 values: 0..1).
	int loop_sum = 0;
	int loop_cnt = 0;
	for (int i = 0; i < inp.outer_n; i++) {
		if (i == inp.skip_i) {
			continue;
		}
		if (i == inp.stop_i) {
			break;
		}
		for (int j = 0; j < inp.inner_n; j++) {
			if (j == inp.skip_j) {
				continue;
			}
			if (j == inp.stop_j) {
				break;
			}
			loop_sum += i * 100 + j;
			loop_cnt += 1;
		}
	}
	out_buf.data[o++] = uint(loop_sum);
	out_buf.data[o++] = uint(loop_cnt);

	// 2. do-while (4 values: 2..5).
	int da_val = inp.do_a_start;
	int da_iters = 0;
	do {
		da_val += 3;
		da_iters += 1;
	} while (da_val < inp.do_a_limit);
	out_buf.data[o++] = uint(da_val);
	out_buf.data[o++] = uint(da_iters);

	int db_val = inp.do_b_start;
	int db_iters = 0;
	do {
		db_val *= 2;
		db_iters += 1;
	} while (db_val < inp.do_b_limit);
	out_buf.data[o++] = uint(db_val);
	out_buf.data[o++] = uint(db_iters);

	// 3. switch with fall-through and default (4 values: 6..9).
	for (int i = 0; i < 4; i++) {
		out_buf.data[o++] = uint(run_switch(inp.sw_in[i]));
	}

	// 4. Early return in a function (3 values: 10..12).
	for (int i = 0; i < 3; i++) {
		out_buf.data[o++] = uint(classify_early(inp.ret_in[i]));
	}

	// 5. Function with inout, out, and array parameters (4 values: 13..16).
	int local_arr[4];
	for (int i = 0; i < 4; i++) {
		local_arr[i] = inp.arr_in[i];
	}
	int acc = inp.acc_init;
	int max_v = 0;
	int arr_ret = process_arr(local_arr, acc, max_v);
	out_buf.data[o++] = uint(arr_ret);
	out_buf.data[o++] = uint(acc);
	out_buf.data[o++] = uint(max_v);
	out_buf.data[o++] = uint(local_arr[0]);

	// 6. Struct returned from a function (4 values: 17..20).
	Pair p = make_pair(inp.pair_x, inp.pair_y);
	out_buf.data[o++] = uint(p.a);
	out_buf.data[o++] = floatBitsToUint(p.b);
	out_buf.data[o++] = uint(p.c.x);
	out_buf.data[o++] = uint(p.c.y);

	// 7. Ternary with vectors (10 values: 21..30).
	vec4 tv_true = (inp.cond_a > inp.cond_b) ? inp.t_va : inp.t_vb;
	vec4 tv_false = (inp.cond_a < inp.cond_b) ? inp.t_va : inp.t_vb;
	ivec3 itv = (inp.cond_a == inp.cond_b) ? inp.t_iva : inp.t_ivb;
	out_buf.data[o++] = floatBitsToUint(tv_true.x);
	out_buf.data[o++] = floatBitsToUint(tv_true.y);
	out_buf.data[o++] = floatBitsToUint(tv_true.z);
	out_buf.data[o++] = floatBitsToUint(tv_true.w);
	out_buf.data[o++] = floatBitsToUint(tv_false.x);
	out_buf.data[o++] = floatBitsToUint(tv_false.y);
	out_buf.data[o++] = floatBitsToUint(tv_false.z);
	out_buf.data[o++] = floatBitsToUint(tv_false.w);
	out_buf.data[o++] = uint(itv.x);
	out_buf.data[o++] = uint(itv.y);
	out_buf.data[o++] = uint(itv.z);

	// 8. Short-circuit && / || with side effect on right side (8 values: 31..38 -> wait: o was 32!).
	int sc_cnt = 0;
	bool r0 = (inp.sc_false != 0) && bump(sc_cnt, true);
	int c0 = sc_cnt;
	bool r1 = (inp.sc_true != 0) && bump(sc_cnt, true);
	int c1 = sc_cnt;
	bool r2 = (inp.sc_true != 0) || bump(sc_cnt, false);
	int c2 = sc_cnt;
	bool r3 = (inp.sc_false != 0) || bump(sc_cnt, true);
	int c3 = sc_cnt;
	out_buf.data[o++] = r0 ? 1u : 0u;
	out_buf.data[o++] = uint(c0);
	out_buf.data[o++] = r1 ? 1u : 0u;
	out_buf.data[o++] = uint(c1);
	out_buf.data[o++] = r2 ? 1u : 0u;
	out_buf.data[o++] = uint(c2);
	out_buf.data[o++] = r3 ? 1u : 0u;
	out_buf.data[o++] = uint(c3);
}
