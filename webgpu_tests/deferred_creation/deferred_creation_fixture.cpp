// Mock only the backend/other driver paths for the focused test. The selected
// methods are pasted verbatim by test_deferred_creation.py before compiling.
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

enum Error { OK, FAILED };
#define ERR_PRINT_ONCE(m) std::cerr << (m) << '\n'
#define ERR_FAIL_NULL_V_MSG(p, r, m) if (!(p)) return r
#define ERR_FAIL_V_MSG(r, m) return r
#define ERR_FAIL_NULL_V(p, r) if (!(p)) return r
#define ERR_FAIL_COND(p) if (p) return
#define ERR_CONTINUE_MSG(c, m) if (c) { std::cerr << (m) << '\n'; continue; }
#define MIN(a, b) std::min(a, decltype(a)(b))
#define STEPIFY(n, a) (((n) + ((a) - 1)) & ~((a) - 1))
#define memdelete(p) delete p

template <typename T>
struct LocalVector : std::vector<T> {
	using std::vector<T>::vector;
	const T *ptr() const { return this->data(); }
};
template <typename T>
using VectorView = LocalVector<T>;

struct FakeBuffer {
	uint32_t word = 0;
};
using WGPUQueue = void *;
using WGPUCommandBuffer = void *;
using WGPUBuffer = FakeBuffer *;
using WGPUTexture = void *;
using WGPUTextureView = void *;
using WGPUCommandEncoder = void *;
static int object;
static FakeBuffer *create_buffer(bool out_of_memory) {
	return out_of_memory ? nullptr : new FakeBuffer;
}
static uint32_t queue_writes = 0;
static void wgpuQueueWriteBuffer(WGPUQueue, WGPUBuffer gpu, uint64_t offset, const uint8_t *data, size_t size) {
	assert(gpu && offset == 0 && size == sizeof(gpu->word));
	std::memcpy(&gpu->word, data, size);
	queue_writes++;
}
static WGPUCommandEncoder wgpuDeviceCreateCommandEncoder(void *, void *) { return &object; }
static WGPUCommandBuffer wgpuCommandEncoderFinish(WGPUCommandEncoder, void *) { return &object; }
static void wgpuCommandEncoderRelease(WGPUCommandEncoder) {}

struct CommandBufferID { uintptr_t id; };
struct TextureID {
	uintptr_t id;
	explicit operator bool() const { return id != 0; }
};
struct Fence {};
struct PushConstantRing {
	LocalVector<int> staging;
	uint32_t cursor = 0;
	uint32_t submit_start = 0;
};
struct WebGPUCommandList {
	FakeBuffer *source;
	FakeBuffer *dest;
};
struct FakeContext {
	WGPUQueue wgpu_queue() { return &object; }
};
struct RetiredResource {
	enum Kind { KIND_TEXTURE_VIEW, KIND_TEXTURE, KIND_EXTERNAL_TEXTURE };
};

struct RenderingDeviceDriverWebGPU {
	struct Buffer {
		WGPUBuffer gpu = nullptr;
		uint8_t *cpu = nullptr;
		uint64_t alloc_size = sizeof(uint32_t);
		bool is_dynamic() const { return false; }
	};
	struct UploadedRange {
		Buffer *buffer = nullptr;
		uint64_t start = 0;
		uint64_t end = 0;
	};
	struct StagingWrite {
		Buffer *buffer;
		uint64_t offset;
		LocalVector<uint8_t> bytes;
	};
	struct Texture {
		Texture *owner = nullptr;
		WGPUTexture tex = nullptr;
		WGPUTextureView view = nullptr;
		WGPUTextureView depth_view = nullptr;
		WGPUTextureView flat_view = nullptr;
		LocalVector<WGPUTextureView> layer_views;
		uint64_t alloc_size = 32;
		uint64_t last_use_generation = 0;
		bool is_external = false;
	};
	struct ReplayState {
		const LocalVector<StagingWrite> *writes = nullptr;
		WGPUQueue queue = nullptr;
		WGPUCommandEncoder encoder = nullptr;
		void *pass_encoder = nullptr;
		void *compute_encoder = nullptr;
	};
	uint64_t total_memory_used = 128;
	bool device_lost = false;
	bool has_jspi = true;
	FakeContext ctx;
	FakeContext *context_driver = &ctx;
	void *device = &object;
	LocalVector<int> replay_uploaded_ranges;
	LocalVector<int> prewritten_ranges;
	LocalVector<int> replay_acquired_swap_chains;
	uint32_t replay_batch = 0;
	LocalVector<int> pending_readbacks;
	size_t encoder_readback_start = 0;
	LocalVector<PushConstantRing> push_rings;
	uint32_t submissions = 0;

	Error _execute(VectorView<CommandBufferID>, Fence *, bool, const LocalVector<StagingWrite> *);
	bool _get_upload_range(Buffer *, uint64_t, uint64_t, UploadedRange &);
	void _texture_free(TextureID);

	void _wait_for_used_pipelines(VectorView<CommandBufferID>) {}
	void _upload_dirty_persistent_buffers(WGPUQueue) {}
	void _prewrite_copy_sources(WGPUQueue, VectorView<CommandBufferID>) {}
	void _release_acquired_swap_chains() {}
	void _end_subpass(ReplayState &) {}
	void _end_compute_pass(ReplayState &) {}
	void _push_ring_flush(WGPUQueue) {}
	void _start_readbacks() {}
	void _free_sampled_copy(Texture *) {}
	void _free_buffer_image(Texture *) {}
	LocalVector<RetiredResource::Kind> retired_textures;
	void _retire_resource(RetiredResource::Kind kind, void *handle, uint64_t) {
		if (handle && kind != RetiredResource::KIND_TEXTURE_VIEW) {
			retired_textures.push_back(kind);
		}
	}

	// The real replay path already skips COPY_BUFFER when either GPU handle
	// is missing. This fake replay models that existing contract.
	Error _replay_command_buffer(ReplayState &, const WebGPUCommandList &list) {
		if (list.source && list.dest) {
			list.dest->word = list.source->word;
		}
		return OK;
	}
	Error _submit_and_signal(Fence *, WGPUCommandBuffer buffer) {
		if (buffer) {
			submissions++;
		}
		return OK;
	}
};

// DRIVER_METHODS

int main(int argc, char **argv) {
	if (argc != 2) return 2;
	RenderingDeviceDriverWebGPU driver;
	using Buffer = RenderingDeviceDriverWebGPU::Buffer;
	using StagingWrite = RenderingDeviceDriverWebGPU::StagingWrite;
	using Texture = RenderingDeviceDriverWebGPU::Texture;
	std::string test = argv[1];
	if (test == "queued_write") {
		Buffer failed { create_buffer(true) };
		Buffer valid { create_buffer(false) };
		FakeBuffer dest;
		const uint32_t value = 0x12345678;
		LocalVector<StagingWrite> writes {
			{ &failed, 0, { 1, 2, 3, 4 } },
			{ &valid, 0, { 0, 0, 0, 0 } },
		};
		std::memcpy(writes[1].bytes.data(), &value, sizeof(value));
		WebGPUCommandList dropped { failed.gpu, &dest };
		WebGPUCommandList surviving { valid.gpu, &dest };
		VectorView<CommandBufferID> ids {
			{ reinterpret_cast<uintptr_t>(&dropped) },
			{ reinterpret_cast<uintptr_t>(&surviving) },
		};
		Error status = driver._execute(ids, nullptr, false, &writes);
		const bool ok = status == OK && queue_writes == 1 && driver.submissions == 1 && dest.word == value;
		delete valid.gpu;
		if (!ok) {
			std::cerr << "Independent upload/copy lost: queue writes=" << queue_writes << ", submissions=" << driver.submissions << ", dest=" << dest.word << '\n';
			return 1;
		}
	} else if (test == "upload_range") {
		uint8_t cpu[4] = {};
		Buffer failed { create_buffer(true), cpu };
		Buffer valid { create_buffer(false), cpu };
		RenderingDeviceDriverWebGPU::UploadedRange range;
		bool ok = !driver._get_upload_range(&failed, 0, 4, range) &&
				driver._get_upload_range(&valid, 1, 2, range) && range.buffer == &valid && range.start == 0 && range.end == 4;
		delete valid.gpu;
		if (!ok) return 1;
	} else if (test == "texture_free") {
		Texture *failed = new Texture; // Not charged: the allocation returned null.
		driver._texture_free(TextureID { reinterpret_cast<uintptr_t>(failed) });
		if (driver.total_memory_used != 128 || !driver.retired_textures.empty()) return 1;
		// The driver destroys its own textures, but only releases the page's.
		for (bool is_external : { false, true }) {
			Texture *valid = new Texture;
			valid->tex = &object;
			valid->is_external = is_external;
			driver.total_memory_used += valid->alloc_size;
			driver.retired_textures.clear();
			driver._texture_free(TextureID { reinterpret_cast<uintptr_t>(valid) });
			if (driver.total_memory_used != 128) return 1;
			const RetiredResource::Kind expected = is_external ? RetiredResource::KIND_EXTERNAL_TEXTURE : RetiredResource::KIND_TEXTURE;
			if (driver.retired_textures.size() != 1 || driver.retired_textures[0] != expected) return 1;
		}
	} else {
		return 2;
	}
	return 0;
}
