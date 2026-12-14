"""Run with python3 webgpu_tests/readback_pool/test_staging.py (C++17, no GPU).

Compile the actual allocator and async buffer/texture request paths against a tiny
fixed-capacity ring. Stall hooks model the frame rotation and delayed maps;
nothing here runs a real fence, browser event loop or WebGPU callback.
"""
import os
from pathlib import Path
import subprocess
import tempfile


SOURCE = Path(__file__).resolve().parents[2] / "servers/rendering/rendering_device.cpp"
STUBS = r"""
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <functional>
#include <vector>
using std::vector;
enum Error { OK, ERR_BUSY, ERR_BUG, ERR_OUT_OF_MEMORY, ERR_INVALID_PARAMETER, ERR_UNAVAILABLE };
#define DEV_ASSERT assert
#define ERR_RENDER_THREAD_GUARD_V(error)
#define ERR_FAIL_V_MSG(error, msg) return error
#define ERR_FAIL_COND_V_MSG(test, error, msg) if (test) return error
#define MIN std::min
#define MAX std::max
#define STEPIFY(n,a) ((((n) + ((a) - 1)) / (a)) * (a))
#define ERR_FAIL_COND_V(test, error) if (test) return error
#define ERR_FAIL_NULL_V(ptr, error) if (!(ptr)) return error

using RID = int;
struct Callable { int seq; bool is_valid() const { return true; } };
struct Vector3i { Vector3i(int = 0, int = 0, int = 0) {} };
struct RDD {
    enum { TEXTURE_ASPECT_DEPTH_BIT, TEXTURE_ASPECT_DEPTH, TEXTURE_ASPECT_COLOR,
        API_TRAIT_TEXTURE_TRANSFER_ALIGNMENT, API_TRAIT_TEXTURE_DATA_ROW_PITCH_STEP };
    struct BufferCopyRegion { uint32_t src_offset, dst_offset, size; };
    struct BufferTextureCopyRegion {
        uint32_t buffer_offset, row_pitch;
        struct { uint32_t aspect, mipmap, layer; } texture_subresource;
        Vector3i texture_offset, texture_region_size;
    };
};
struct RenderingDevice {
    static constexpr uint64_t STAGING_BLOCK_HELD = UINT64_MAX;
    enum StagingRequiredAction {
        STAGING_REQUIRED_ACTION_NONE, STAGING_REQUIRED_ACTION_FLUSH_AND_STALL_ALL,
        STAGING_REQUIRED_ACTION_STALL_PREVIOUS
    };
    struct Block { uint64_t frame_used; uint32_t fill_amount; int driver_id; };
    struct Blocks {
        vector<Block> write;
        const Block &operator[](int i) const { return write.at(i); }
        int size() const { return int(write.size()); }
    };
    struct StagingBuffers {
        Blocks blocks{{{1, 0, 0}, {1, 0, 1}, {1, 0, 2}, {1, 0, 3}}};
        int current = 0;
        uint32_t block_size = 64;
        uint64_t max_size = 256;
        bool used = false;
    } download_staging_buffers;
    struct BufferGetDataRequest {
        Callable callback;
        uint32_t frame_local_index = 0, frame_local_count = 0, size = 0;
    };
    struct TextureGetDataRequest : BufferGetDataRequest {
        uint32_t width, height, depth, format, mipmaps, gpu_pixel_size, driver_texture_id;
    };
    struct DownloadBatch {
        vector<int> download_texture_staging_buffers;
        vector<RDD::BufferTextureCopyRegion> download_buffer_texture_copy_regions;
        vector<uint32_t> download_texture_mipmap_offsets;
        vector<TextureGetDataRequest> download_texture_get_data_requests;
        vector<int> download_buffer_staging_buffers;
        vector<RDD::BufferCopyRegion> download_buffer_copy_regions;
        vector<BufferGetDataRequest> download_buffer_get_data_requests;
    };
    vector<DownloadBatch> frames{2};
    int frame = 0;
    uint64_t frames_drawn = 10;
    bool flushing_deferred_download = false;
    struct Driver {
        bool async = true;
        bool buffer_map_is_async() { return async; }
        uint32_t texture_get_gpu_pixel_size(int) { return 0; }
        uint32_t api_trait_get(int) { return 4; }
    } gpu, *driver = &gpu;
    enum { TEXTURE_USAGE_CAN_COPY_FROM_BIT };
    struct Texture {
        bool bound = false;
        uint32_t width = 8, height = 4, depth = 1, layers = 1, format = 0, mipmaps = 1, driver_id = 0, draw_tracker = 0;
        struct Flags { bool operator&(int) const { return true; } bool has_flag(int) const { return true; } } usage_flags, read_aspect_flags;
    };
    struct Textures { Texture tex; Texture *get_or_null(int) { return &tex; } } texture_owner;
    uint32_t texture_download_region_size_px = 4;
    void _texture_check_pending_clear(RID, Texture *) {}
    void _check_transfer_worker_texture(Texture *) {}
    bool _texture_make_mutable(Texture *, RID) { return false; }
    void get_compressed_image_format_block_dimensions(int, uint32_t &w, uint32_t &h) { w = h = 1; }
    uint32_t get_image_format_pixel_size(int) { return 4; }
    uint32_t get_compressed_image_format_pixel_rshift(int) { return 0; }
    uint32_t get_image_format_required_size(int, uint32_t w, uint32_t h, uint32_t d, int,
            uint32_t *ow, uint32_t *oh, uint32_t *od) {
        *ow = w; *oh = h; *od = d;
        return w * h * d * 4;
    }
    Error texture_get_data_async(RID, uint32_t, const Callable &);
    struct Buffer { int driver_id = 0, draw_tracker = 0; uint32_t size = 512; } source;
    struct Graph {
        vector<int> copies;
        void add_synchronization() {}
        void add_texture_get_data(int, int, int block, RDD::BufferTextureCopyRegion) { copies.push_back(block); }
        void add_buffer_get_data(int, int, int block, RDD::BufferCopyRegion) { copies.push_back(block); }
    } draw_graph;
    Buffer *_get_buffer_from_owner(int) { return &source; }
    void _check_transfer_worker_buffer(Buffer *) {}
    bool _buffer_make_mutable(Buffer *, int) { return false; }
    Error _insert_staging_block(StagingBuffers &) { assert(false); return ERR_BUG; }
    std::function<void()> stall = [] {};
    void _stall_for_previous_frames() { stall(); }
    void _flush_and_stall_for_all_frames() { ++frames_drawn; stall(); }
    Error _staging_buffer_allocate(StagingBuffers &, uint32_t, uint32_t, uint32_t &, uint32_t &, StagingRequiredAction &, bool = true);
    Error _staging_buffer_execute_required_action(StagingBuffers &, StagingRequiredAction);
    Error buffer_get_data_async(RID, const Callable &, uint32_t, uint32_t);
};
"""
CASES = r"""
int main() {
    using RD = RenderingDevice;
    constexpr auto held = RD::STAGING_BLOCK_HELD;
    for (auto action : { RD::STAGING_REQUIRED_ACTION_STALL_PREVIOUS, RD::STAGING_REQUIRED_ACTION_FLUSH_AND_STALL_ALL }) {
        RD rd;
        auto &pool = rd.download_staging_buffers;
        auto &b = pool.blocks.write;
        rd.stall = [&] {
            pool.current = 3; // The cursor moved. Block 3 just became held.
            b[3] = {held, 31, 3};
            b[0] = {rd.frames_drawn, 17, 0};
            b[1] = {held, 12, 1};
            b[2] = {rd.frames_drawn - 1, 64, 2};
        };
        assert(rd._staging_buffer_execute_required_action(pool, action) == OK);
        assert(pool.current == 2 && b[2].frame_used == rd.frames_drawn && b[2].fill_amount == 0);
        assert(b[3].frame_used == held && b[3].fill_amount == 31);
        assert(b[0].frame_used == rd.frames_drawn && b[0].fill_amount == 17);
        assert(b[1].frame_used == held && b[1].fill_amount == 12);
        rd.stall = [&] { for (auto &block : b) block.frame_used = held; };
        assert(rd._staging_buffer_execute_required_action(pool, action) == ERR_BUSY);
        for (auto &block : b) assert(block.frame_used == held);
    }
    RD rd;
    auto &b = rd.download_staging_buffers.blocks.write;
    auto &batch = rd.frames[0];
    assert(rd.buffer_get_data_async(0, {1}, 0, 64) == OK);
    b[1].frame_used = b[2].frame_used = held;
    // One block remains, but a two-block request cannot be split across submissions.
    assert(rd.buffer_get_data_async(0, {2}, 0, 128) == ERR_BUSY);
    assert(rd.draw_graph.copies == vector<int>({0}));
    assert(batch.download_buffer_copy_regions.size() == 1);
    assert(batch.download_buffer_get_data_requests.size() == 1);
    assert(batch.download_buffer_get_data_requests[0].callback.seq == 1);
    // A delayed map completes. Retry as a new request on a later frame.
    rd.frames_drawn++;
    b[1].frame_used = 0;
    b[0].frame_used = held;
    assert(rd.buffer_get_data_async(0, {3}, 0, 128) == OK);
    assert(rd.draw_graph.copies == vector<int>({0, 1, 3}));
    assert(batch.download_buffer_get_data_requests.size() == 2);
    const auto &last = batch.download_buffer_get_data_requests[1];
    assert(last.callback.seq == 3 && last.frame_local_index == 1 && last.frame_local_count == 2);
    assert(batch.download_buffer_copy_regions[2].src_offset == 64);
    assert(rd.buffer_get_data_async(0, {4}, 0, 320) == ERR_OUT_OF_MEMORY);
    RD tex;
    auto &t = tex.download_staging_buffers.blocks.write;
    t[1].frame_used = t[2].frame_used = t[3].frame_used = held;
    assert(tex.texture_get_data_async(0, 0, {6}) == ERR_BUSY);
    auto &tb = tex.frames[0];
    assert(tex.draw_graph.copies.empty() && tb.download_texture_get_data_requests.empty());
    assert(tb.download_buffer_texture_copy_regions.empty() && tb.download_texture_mipmap_offsets.empty());
    assert(tb.download_texture_staging_buffers.empty());
    tex.frames_drawn++;
    t[2].frame_used = 0;
    assert(tex.texture_get_data_async(0, 0, {7}) == OK);
    assert(tex.draw_graph.copies == vector<int>({2, 0}));
    assert(tb.download_texture_get_data_requests.size() == 1 && tb.download_texture_get_data_requests[0].callback.seq == 7);
    assert(tb.download_texture_mipmap_offsets.size() == 2);
    tex.texture_owner.tex.width = 20;
    tex.frames_drawn += 2;
    for (auto &block : t) block.frame_used = 0;
    assert(tex.texture_get_data_async(0, 0, {8}) == ERR_OUT_OF_MEMORY);
    RD sync;
    sync.gpu.async = false;
    assert(sync.buffer_get_data_async(0, {5}, 0, 64) == OK);
    assert(sync.draw_graph.copies == vector<int>({0}));
}
"""


def main():
    source = SOURCE.read_text(encoding="utf-8")
    parts = [STUBS]
    for method in ("_staging_buffer_allocate", "_staging_buffer_execute_required_action", "buffer_get_data_async", "texture_get_data_async"):
        start = source.index(f"Error RenderingDevice::{method}(")
        parts.append(source[start : source.index("\n}", start) + 2])
    with tempfile.TemporaryDirectory() as temp:
        path = Path(temp) / "probe.cpp"
        path.write_text("\n".join([*parts, CASES]), encoding="utf-8")
        exe = path.with_suffix(".out")
        subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", str(path), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True, timeout=10)


if __name__ == "__main__":
    main()
