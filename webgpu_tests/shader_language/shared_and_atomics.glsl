#[compute]
#version 450

layout(local_size_x = 16, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0, std430) readonly buffer InBuf {
	uint add_vals[16];
	uint u_minmax[16];
	uint and_masks[16];
	uint or_masks[16];
	uint xor_masks[16];
	int s_minmax[16];
	int s_all_neg[16];
	uint exch_new;
	uint cas_miss_cmp;
	uint cas_miss_val;
	uint cas_hit_cmp;
	uint cas_hit_val;
	uint s_exch_init;
	uint s_exch_new;
	uint s_cas_init;
	uint s_cas_miss_cmp;
	uint s_cas_hit_cmp;
	uint s_cas_hit_val;
} inp;

layout(set = 0, binding = 1, std430) buffer OutBuf {
	uint shared_sum;
	// Storage buffer uint atomics (pre-initialized by CPU).
	uint b_uadd;
	uint b_umin;
	uint b_umax;
	uint b_uand;
	uint b_uor;
	uint b_uxor;
	uint b_uexch;
	uint b_uexch_old;
	uint b_ucas;
	uint b_ucas_miss_ret;
	uint b_ucas_hit_ret;
	// Storage buffer int atomics (pre-initialized by CPU).
	int b_imin;
	int b_imax;
	int b_imax_neg;
	// Shared memory uint atomic results.
	uint s_uadd_out;
	uint s_umin_out;
	uint s_umax_out;
	uint s_uand_out;
	uint s_uor_out;
	uint s_uxor_out;
	uint s_uexch_out;
	uint s_uexch_old;
	uint s_ucas_out;
	uint s_ucas_miss_ret;
	uint s_ucas_hit_ret;
	// Shared memory int atomic results.
	int s_imin_out;
	int s_imax_out;
	int s_imax_neg_out;
} out_buf;

shared uint s_arr[16];
shared uint s_uadd;
shared uint s_umin;
shared uint s_umax;
shared uint s_uand;
shared uint s_uor;
shared uint s_uxor;
shared uint s_uexch;
shared uint s_ucas;
shared int s_imin;
shared int s_imax;
shared int s_imax_neg;

void main() {
	uint lid = gl_LocalInvocationIndex;

	// 1. Shared array filled by all invocations, barrier, summed by invocation 0.
	s_arr[lid] = inp.add_vals[lid];
	if (lid == 0u) {
		s_uadd = 100u;
		s_umin = 0xFFFFFFFFu;
		s_umax = 0u;
		s_uand = 0xFFFFFFFFu;
		s_uor = 0u;
		s_uxor = 0x55AA00FFu;
		s_uexch = inp.s_exch_init;
		s_ucas = inp.s_cas_init;
		s_imin = 2147483647;
		s_imax = -2147483647;
		s_imax_neg = -2000000000;
	}
	memoryBarrierShared();
	barrier();

	// 2. Storage buffer atomics across all invocations.
	atomicAdd(out_buf.b_uadd, inp.add_vals[lid]);
	atomicMin(out_buf.b_umin, inp.u_minmax[lid]);
	atomicMax(out_buf.b_umax, inp.u_minmax[lid]);
	atomicAnd(out_buf.b_uand, inp.and_masks[lid]);
	atomicOr(out_buf.b_uor, inp.or_masks[lid]);
	atomicXor(out_buf.b_uxor, inp.xor_masks[lid]);
	atomicMin(out_buf.b_imin, inp.s_minmax[lid]);
	atomicMax(out_buf.b_imax, inp.s_minmax[lid]);
	atomicMax(out_buf.b_imax_neg, inp.s_all_neg[lid]);

	// 3. Shared memory atomics across all invocations.
	atomicAdd(s_uadd, inp.add_vals[lid]);
	atomicMin(s_umin, inp.u_minmax[lid]);
	atomicMax(s_umax, inp.u_minmax[lid]);
	atomicAnd(s_uand, inp.and_masks[lid]);
	atomicOr(s_uor, inp.or_masks[lid]);
	atomicXor(s_uxor, inp.xor_masks[lid]);
	atomicMin(s_imin, inp.s_minmax[lid]);
	atomicMax(s_imax, inp.s_minmax[lid]);
	atomicMax(s_imax_neg, inp.s_all_neg[lid]);

	memoryBarrierShared();
	barrier();

	if (lid == 0u) {
		uint sum = 0u;
		for (uint i = 0u; i < 16u; i++) {
			sum += s_arr[i];
		}
		out_buf.shared_sum = sum;

		// Deterministic single-invocation exchange and compSwap.
		out_buf.b_uexch_old = atomicExchange(out_buf.b_uexch, inp.exch_new);
		out_buf.b_ucas_miss_ret = atomicCompSwap(out_buf.b_ucas, inp.cas_miss_cmp, inp.cas_miss_val);
		out_buf.b_ucas_hit_ret = atomicCompSwap(out_buf.b_ucas, inp.cas_hit_cmp, inp.cas_hit_val);

		out_buf.s_uadd_out = s_uadd;
		out_buf.s_umin_out = s_umin;
		out_buf.s_umax_out = s_umax;
		out_buf.s_uand_out = s_uand;
		out_buf.s_uor_out = s_uor;
		out_buf.s_uxor_out = s_uxor;
		out_buf.s_uexch_old = atomicExchange(s_uexch, inp.s_exch_new);
		out_buf.s_uexch_out = s_uexch;
		out_buf.s_ucas_miss_ret = atomicCompSwap(s_ucas, inp.s_cas_miss_cmp, inp.cas_miss_val);
		out_buf.s_ucas_hit_ret = atomicCompSwap(s_ucas, inp.s_cas_hit_cmp, inp.s_cas_hit_val);
		out_buf.s_ucas_out = s_ucas;
		out_buf.s_imin_out = s_imin;
		out_buf.s_imax_out = s_imax;
		out_buf.s_imax_neg_out = s_imax_neg;
	}
}
