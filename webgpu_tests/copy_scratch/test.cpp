// c++ -std=c++17 -Iwebgpu_tests/copy_scratch/mock -I. webgpu_tests/copy_scratch/test.cpp -o /tmp/test-copy-scratch
#include "drivers/webgpu/webgpu_copy_scratch.h"

#include <algorithm>
#include <cassert>
#include <cstring>
#include <numeric>
#include <utility>
#include <vector>

static std::vector<uint64_t> allocations;
static bool fail_next = false;

WGPUBuffer wgpuDeviceCreateBuffer(WGPUDevice, const WGPUBufferDescriptor *p_desc) {
	assert(p_desc->usage == (WGPUBufferUsage_CopySrc | WGPUBufferUsage_CopyDst));
	allocations.push_back(p_desc->size);
	if (fail_next) {
		fail_next = false;
		return nullptr;
	}
	return new WGPUBufferImpl{ std::vector<unsigned char>(p_desc->size) };
}

void wgpuCommandEncoderCopyBufferToBuffer(WGPUCommandEncoder, WGPUBuffer p_src, uint64_t p_src_offset, WGPUBuffer p_dst, uint64_t p_dst_offset, uint64_t p_size) {
	assert(p_src != p_dst);
	assert(p_src_offset + p_size <= p_src->bytes.size());
	assert(p_dst_offset + p_size <= p_dst->bytes.size());
	std::copy_n(p_src->bytes.data() + p_src_offset, p_size, p_dst->bytes.data() + p_dst_offset);
}

int main() {
	WebGPUCopyScratch scratch;
	std::vector<std::pair<WGPUBuffer, uint64_t>> retired;
	auto retire = [&](WGPUBuffer buffer, uint64_t generation) {
		retired.emplace_back(buffer, generation);
	};
	WGPUBufferImpl source{ std::vector<unsigned char>(64) };
	std::iota(source.bytes.begin(), source.bytes.end(), 0);
	auto expected = source.bytes;
	auto copy = [&](uint64_t from, uint64_t to, uint64_t size, uint64_t gen) {
		const bool ok = scratch.copy(nullptr, nullptr, &source, from, to, size, gen, retire);
		if (ok) {
			std::memmove(expected.data() + to, expected.data() + from, size);
		}
		assert(source.bytes == expected);
		return ok;
	};

	assert(copy(0, 0, 0, 1));
	assert(allocations.empty());
	assert(copy(0, 4, 16, 2)); // Overlapping and disjoint ranges both need a distinct intermediate.
	assert(copy(12, 28, 8, 3));
	assert(copy(20, 4, 16, 3));
	assert(allocations.size() == 1 && retired.empty());

	fail_next = true;
	assert(!copy(0, 20, 28, 4)); // Keep the old buffer if replacement allocation fails.
	assert(retired.empty());
	assert(copy(20, 0, 12, 5));

	assert(copy(0, 24, 32, 6)); // Retire at the last submission that actually used the old buffer.
	assert(retired.size() == 1 && retired[0].second == 5);
	assert(copy(24, 0, 32, 7));
	assert(allocations == std::vector<uint64_t>({ 16, 28, 32 }));
	scratch.release(retire);
	assert(retired.size() == 2 && retired[1].second == 7 && retired[0].first != retired[1].first);
	scratch.release(retire);
	assert(retired.size() == 2);
	for (auto &entry : retired) {
		delete entry.first;
	}
}

