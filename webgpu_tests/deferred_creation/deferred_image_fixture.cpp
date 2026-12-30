#include <algorithm>
#include <cstdint>
#include <vector>

#define ERR_FAIL_COND_V_MSG(c, v, m) if (c) return v
#define ERR_FAIL_V_MSG(v, m) return v
#define ERR_FAIL_NULL_V(p, v) if (!(p)) return v
#define MAX std::max
#define STEPIFY(x, step) (((x) + (step) - 1) / (step) * (step))
#define memnew(T) new T
#define memdelete delete
constexpr int WGPUTextureViewDimension_3D = 3;
constexpr int WEBGPU_BUFFER_IMAGE_TEXEL_OFFSET = 16;
constexpr int WGPUBufferUsage_Storage = 1, WGPUBufferUsage_CopySrc = 2, WGPUBufferUsage_CopyDst = 4;
struct WGPUBufferDescriptor {
	int usage;
	uint64_t size;
};
#define WGPU_BUFFER_DESCRIPTOR_INIT {}
static int invalid_queries = 0;
unsigned wgpuTextureGetWidth(int tex) {
	if (!tex) {
		invalid_queries++;
	}
	return 1;
}
unsigned wgpuTextureGetHeight(int) { return 1; }
unsigned wgpuTextureGetDepthOrArrayLayers(int) { return 1; }
int wgpuDeviceCreateBuffer(int, WGPUBufferDescriptor *) { return 1; }
void wgpuQueueWriteBuffer(int, int, int, const void *, uint64_t) {}
unsigned _storage_texel_size(int) { return 4; }

struct RenderingDeviceDriverWebGPU {
	struct Texture {
		int tex, wgpu_format = 1, view_dim = 2, base_mip = 0, layer_count = 1;
	};
	struct BufferImage {
		Texture *source;
		struct {
			uint32_t width, height, depthOrArrayLayers;
		} extent;
		uint32_t bytes_per_row;
		uint64_t size;
		int buffer;
	};
	int device = 1;
	RenderingDeviceDriverWebGPU *context_driver = this;
	int wgpu_queue() { return 1; }
	std::vector<BufferImage *> buffer_images;
	BufferImage *_buffer_image_get(Texture *);
};

// DRIVER_METHODS

int main() {
	RenderingDeviceDriverWebGPU driver;
	RenderingDeviceDriverWebGPU::Texture failed{ 0 }, valid{ 1 };
	auto *bad = driver._buffer_image_get(&failed);
	auto *good = driver._buffer_image_get(&valid);
	bool ok = !bad && !invalid_queries && good && driver.buffer_images.size() == 1 &&
			driver._buffer_image_get(&valid) == good;
	for (auto *image : driver.buffer_images) {
		delete image;
	}
	return ok ? 0 : 1;
}
