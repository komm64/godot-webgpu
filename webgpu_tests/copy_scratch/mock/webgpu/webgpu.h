#pragma once

#include <cstdint>
#include <vector>

// The small WebGPU C surface used by the scratch allocator. No GPU or WASM toolchain needed.
struct WGPUBufferImpl { std::vector<unsigned char> bytes; };
using WGPUBuffer = WGPUBufferImpl *;
using WGPUDevice = void *;
using WGPUCommandEncoder = void *;
struct WGPUBufferDescriptor { uint64_t usage; uint64_t size; };
#define WGPU_BUFFER_DESCRIPTOR_INIT {}
enum { WGPUBufferUsage_CopySrc = 4, WGPUBufferUsage_CopyDst = 8 };
WGPUBuffer wgpuDeviceCreateBuffer(WGPUDevice device, const WGPUBufferDescriptor *desc);
void wgpuCommandEncoderCopyBufferToBuffer(WGPUCommandEncoder encoder, WGPUBuffer src, uint64_t src_offset, WGPUBuffer dst, uint64_t dst_offset, uint64_t size);

