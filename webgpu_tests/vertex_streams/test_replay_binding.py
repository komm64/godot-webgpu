"""Exercise the C++ vertex-binding replay branch against a recording encoder."""

import os
from pathlib import Path
import subprocess
import tempfile
import unittest

DRIVER = Path(__file__).resolve().parents[2] / "drivers/webgpu/rendering_device_driver_webgpu.cpp"


class VertexBindingReplay(unittest.TestCase):
    def test_failed_bind_keeps_encoder_and_replay_cache_in_sync(self):
        source = DRIVER.read_text().split("Error RenderingDeviceDriverWebGPU::_replay_command_buffer(", 1)[1]
        block = source.split("case WebGPUCommandList::CmdType::BIND_VERTEX_BUFFERS: {", 1)[1].split("} break;", 1)[0]
        # Use the actual replay code. Returning a null handle from a deferred
        # allocation is hard to induce reliably through a real browser/driver.
        program = r"""
#include <cassert>
#include <cstdint>
#define MIN(a,b) ((a)<(b)?(a):(b))
#define MAX(a,b) ((a)>(b)?(a):(b))
#define ERR_PRINT_ONCE(...) ((void)0)
#define ERR_CONTINUE(cond) if (cond) { continue; }
using Error = int;
const int OK = 0;
constexpr uint64_t WGPU_WHOLE_SIZE = UINT64_MAX;
struct Buffer { int gpu; uint64_t alloc_size; };
struct Binding { int buffer; uint64_t offset, size; };
struct ReplayState { static constexpr unsigned MAX_VERTEX_BUFFERS = 1; unsigned vertex_count = 0; Binding vertices[1]{}; } r_state;
struct { unsigned maxVertexBuffers = 1; } limits;
struct { unsigned data_count = 1, data_offset = 0; } cmd;
struct WebGPUCommandList {
    struct VertexBufferBinding { struct { uintptr_t id; } buffer; uint64_t offset; } slot;
    template<class T> const T* get_array(unsigned) const { return &slot; }
} p_cmd_list;
Binding encoder{};
void _apply_vertex_buffer(const ReplayState &state, unsigned slot) { encoder = state.vertices[slot]; }
void _mark_used(Buffer*) {}
Error _upload_cpu_buffer_range(ReplayState&, Buffer*, uint64_t, uint64_t) { return OK; }
Error bind(Buffer *buffer, uint64_t offset) {
    p_cmd_list.slot = {{reinterpret_cast<uintptr_t>(buffer)}, offset};
    do {
""" + block + r"""
    } while (false);
    return OK;
}
int main() {
    Buffer valid{1, 64}, failed{0, 64};
    assert(bind(&valid, 12) == OK);
    assert(encoder.buffer == 1 && encoder.offset == 12);
    assert(bind(&failed, 24) == OK);  // A failed request is not an explicit unbind.
    assert(encoder.buffer == 1 && encoder.offset == 12);
    encoder = {};  // Next subpass rebinds from saved state.
    _apply_vertex_buffer(r_state, 0);
    assert(encoder.buffer == 1 && encoder.offset == 12);
    assert(bind(nullptr, 0) == OK);
    assert(!encoder.buffer && !r_state.vertices[0].buffer);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "probe"
            subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-x", "c++", "-", "-o", str(binary)],
                           input=program, text=True, check=True)
            subprocess.run([str(binary)], check=True, cwd=tmp)


if __name__ == "__main__":
    unittest.main()
