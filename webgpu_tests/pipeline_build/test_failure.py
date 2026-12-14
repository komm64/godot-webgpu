"""Compile the driver's pipeline transitions and command entry points without a GPU.

Run with python3 webgpu_tests/pipeline_build/test_failure.py (C++17). The
builders, JSPI and WebGPU calls are doubles; callbacks run in a chosen order.
"""
import os
from pathlib import Path
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[2] / "drivers/webgpu"
SOURCE = (ROOT / "rendering_device_driver_webgpu.cpp").read_text()
HEADER = (ROOT / "rendering_device_driver_webgpu.h").read_text()
OBJECTS = (ROOT / "webgpu_objects.h").read_text()


def method(name):
    start = SOURCE.index(f"RenderingDeviceDriverWebGPU::{name}(")
    start = SOURCE.rindex("\n", 0, start) + 1
    end = SOURCE.index("\n}", start) + 2
    modifier = "static " if name in {"_pipeline_pump_async", "_render_pipeline_created", "_compute_pipeline_created"} else ""
    return modifier + SOURCE[start:end].replace("RenderingDeviceDriverWebGPU::", "", 1)


PREAMBLE = r"""
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <vector>
struct RenderingDeviceDriverWebGPU;
struct RenderingDeviceDriver {
    using VertexFormatID = int; enum RenderPrimitive { RENDER_PRIMITIVE_TRIANGLES };
    using PipelineRasterizationState = int; using PipelineMultisampleState = int;
    using PipelineDepthStencilState = int; using PipelineColorBlendState = int;
    using RenderPassID = int; using PipelineSpecializationConstant = int;
};
template<class T> struct LocalVector : std::vector<T> {
    void insert(int i, T t) { std::vector<T>::insert(this->begin()+i, t); }
    void remove_at(int i) { this->erase(this->begin()+i); }
    bool is_empty() { return this->empty(); }
};
using WGPURenderPipeline = void *; using WGPUComputePipeline = void *; using WGPUShaderModule = void *;
struct WGShader { LocalVector<int> gap_bind_group_indices; };
struct WGBuffer { void *handle = nullptr; };
struct WGPUStringView { size_t length = 0; };
enum WGPUCreatePipelineAsyncStatus {
    WGPUCreatePipelineAsyncStatus_Success, WGPUCreatePipelineAsyncStatus_ValidationError, TRANSIENT
};
constexpr int WGPUIndexFormat_Uint16 = 16;
constexpr size_t WGPU_STRLEN = ~size_t(0);
#define ERR_FAIL_NULL(v) assert(v)
#define ERR_FAIL_COND(c) assert(!(c))
#define ERR_PRINT(m) (++errors)
#define web_boot_trace_note(...)
int errors, builds, releases, binds, draws, dispatches, syncs, flushes;
void wgpuRenderPipelineRelease(void *) { ++releases; }
void wgpuComputePipelineRelease(void *) { ++releases; }
void wgpuShaderModuleRelease(void *) {}
void wgpuRenderPassEncoderSetPipeline(void *, void *p) { assert(p); ++binds; }
void wgpuComputePassEncoderSetPipeline(void *, void *p) { assert(p); ++binds; }
void wgpuRenderPassEncoderSetStencilReference(...) {}
void wgpuRenderPassEncoderSetBindGroup(...) {}
void wgpuComputePassEncoderSetBindGroup(...) {}
void wgpuRenderPassEncoderDraw(...) { ++draws; }
void wgpuRenderPassEncoderDrawIndexed(...) { ++draws; }
void wgpuRenderPassEncoderDrawIndirect(...) { ++draws; }
void wgpuRenderPassEncoderDrawIndexedIndirect(...) { ++draws; }
void wgpuComputePassEncoderDispatchWorkgroups(...) { ++dispatches; }
void wgpuComputePassEncoderDispatchWorkgroupsIndirect(...) { ++dispatches; }
struct WGPUComputePassDescriptor {};
void *wgpuCommandEncoderBeginComputePass(void *p, ...) { return p; }
void _flush_push_constants(...) { ++flushes; }
void _sync_atomic_image_buffers_for_compute_dispatch(...) { ++syncs; }
void _sync_rw_storage_texture_shadows_after_compute_dispatch(...) {}
void _sync_rw_storage_texture_shadows_for_compute_dispatch(...) {}
void _refresh_depth_float_copies(...) {}
bool web_jspi_can_wait() { return false; }
void web_jspi_wait() { assert(false); }
void web_jspi_wake() {}
"""

DRIVER = r"""
struct WGCommandBuffer {
    enum { RENDER, COMPUTE } active_encoder = RENDER;
    void *encoder = this, *render_encoder = this, *compute_encoder = nullptr;
    void end_active_encoder() { render_encoder = nullptr; }
    struct { WGPipelineWrapper *current_pipeline = nullptr; int current_index_format = 32; bool depth_written = false; } render_state;
};
struct ID { void *id; };
using CommandBufferID = ID; using BufferID = ID; using PipelineID = ID;
struct RenderingDeviceDriverWebGPU {
    struct { int draw_calls, first_instance_draws, set_pipeline_calls, gap_bind_group_calls; } perf{};
    struct Context { bool any_surface_needs_resize() { return false; } } ctx, *context_driver = &ctx;
    bool _swapchain_texture_held = false, _swapchain_unpresented = false;
    void *empty_bind_group = nullptr;
    bool fail = true;
    bool _render_pipeline_build(WGPipelineWrapper *pw, ...) {
        ++builds;
        if (fail) { ++errors; return false; }
        pw->render_handle = pw;
        return true;
    }
    bool _compute_pipeline_build(WGPipelineWrapper *pw, ...) { return _render_pipeline_build(pw); }
"""

CASES = r"""
using PW = WGPipelineWrapper;
PW *pending(PW::Type type, int count = 0) {
    auto p = new PW();
    p->type = type;
    p->deferred = new PW::Deferred();
    p->async_pending = count;
    _async_pipelines.in_flight += count;
    return p;
}
int main() {
    RenderingDeviceDriverWebGPU d;
    WGCommandBuffer cmd;
    WGBuffer b;
    PW good;
    good.render_handle = &good;
    auto draw = [&] {
        d.command_render_draw({&cmd}, 1, 1, 0, 0);
        d.command_render_draw_indexed({&cmd}, 1, 1, 0, 0, 0);
        d.command_render_draw_indirect_count({&cmd}, {&b}, 0, {&b}, 0, 1, 0);
        d.command_render_draw_indexed_indirect_count({&cmd}, {&b}, 0, {&b}, 0, 1, 0);
    };
    d.command_bind_render_pipeline({&cmd}, {&good});
    // Immediate preparation failure must not rebuild, log, or draw with 'good'.
    auto bad = pending(PW::RENDER);
    d._pipeline_request_async(bad);
    for (int i = 0; i < 50; ++i) {
        d.command_bind_render_pipeline({&cmd}, {bad});
        draw();
    }
    assert(builds == 1 && errors == 1 && !bad->deferred && !draws && !flushes);
    d.pipeline_free({bad});
    d.command_bind_render_pipeline({&cmd}, {&good});
    draw();
    assert(binds == 2 && draws == 4 && flushes == 4);
    good.is_strip = true;
    cmd.render_state.current_index_format = WGPUIndexFormat_Uint16;
    draw();
    assert(draws == 6); // Both indexed commands skipped without a Uint16 handle.

    // One strip validation error is terminal; a later result cannot revive it.
    auto strip = pending(PW::RENDER, 2);
    strip->is_strip = true;
    d._render_pipeline_created(WGPUCreatePipelineAsyncStatus_ValidationError, nullptr, {}, strip, &strip->render_handle);
    assert(d.render_pipeline_is_ready({strip}));
    d.command_bind_render_pipeline({&cmd}, {strip});
    draw();
    assert(errors == 2 && builds == 1 && draws == 6 && !strip->deferred);
    d.pipeline_free({strip});
    d._render_pipeline_created(WGPUCreatePipelineAsyncStatus_Success, &good, {}, strip, &strip->render_handle_u16);
    assert(releases == 1 && !_async_pipelines.in_flight);

    PW compute;
    compute.type = PW::COMPUTE;
    compute.compute_handle = &compute;
    d.command_bind_compute_pipeline({&cmd}, {&compute});
    // No JSPI: a synchronous bind fails with the async reference still held.
    auto p = pending(PW::COMPUTE, 1);
    auto queued = pending(PW::RENDER);
    d._pipeline_request_async(queued);
    assert(queued->queued && !d.render_pipeline_is_ready({queued}));
    for (int i = 0; i < 50; ++i) {
        d.command_bind_compute_pipeline({&cmd}, {p});
        d.command_compute_dispatch({&cmd}, 1, 1, 1);
        d.command_compute_dispatch_indirect({&cmd}, {&b}, 0);
    }
    assert(!dispatches && !syncs && builds == 2 && errors == 3 && !p->deferred);
    assert(!d._pipeline_ensure_built(queued));
    d._compute_pipeline_created(WGPUCreatePipelineAsyncStatus_Success, &good, {}, p, nullptr);
    assert(!p->compute_handle && releases == 2 && !queued->async_pending && !_async_pipelines.in_flight);
    assert(!d._pipeline_ensure_built(queued) && builds == 3 && errors == 4);
    d.pipeline_free({p});
    d.pipeline_free({queued});

    // A completed async handle is used as-is; transient failure permits one fallback.
    d.fail = false;
    for (auto status : { WGPUCreatePipelineAsyncStatus_Success, TRANSIENT }) {
        p = pending(PW::COMPUTE, 1);
        d._compute_pipeline_created(status, status == TRANSIENT ? nullptr : p, {}, p, nullptr);
        d.command_bind_compute_pipeline({&cmd}, {p});
        d.command_compute_dispatch({&cmd}, 1, 1, 1);
        d.command_compute_dispatch_indirect({&cmd}, {&b}, 0);
        d.pipeline_free({p});
    }
    assert(dispatches == 4 && builds == 4 && errors == 4 && releases == 4);
    assert(!_async_pipelines.in_flight && _async_pipelines.queue.is_empty());
}
"""


def main():
    wrapper = OBJECTS[OBJECTS.index("struct WGPipelineWrapper {") : OBJECTS.index("struct WGUniformSet {")]
    queue = SOURCE[SOURCE.index("struct WGQueuedPipeline {") : SOURCE.index("RenderingDeviceDriverWebGPU::RenderingDeviceDriverWebGPU(")]
    ensure = next(line.strip().replace("_FORCE_INLINE_ ", "") for line in HEADER.splitlines() if "_pipeline_ensure_built(" in line)
    accept = SOURCE[SOURCE.index("static bool _pipeline_accept_async_result(") : SOURCE.index("void RenderingDeviceDriverWebGPU::_render_pipeline_created(")]
    names = """
        _pipeline_build _pipeline_request_async _pipeline_bump_async_priority _pipeline_pump_async
        _render_pipeline_created _compute_pipeline_created pipeline_free render_pipeline_is_ready
        command_bind_render_pipeline _prepare_render_draw command_render_draw command_render_draw_indexed
        command_render_draw_indirect command_render_draw_indexed_indirect command_render_draw_indirect_count
        command_render_draw_indexed_indirect_count command_bind_compute_pipeline command_compute_dispatch
        command_compute_dispatch_indirect
    """.split()
    code = "\n".join([PREAMBLE, wrapper, queue, DRIVER, ensure, accept, *map(method, names), "};", CASES])
    with tempfile.TemporaryDirectory() as tmp:
        exe = str(Path(tmp) / "test")
        subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-x", "c++", "-", "-o", exe], input=code, text=True, check=True)
        subprocess.run([exe], check=True)


if __name__ == "__main__":
    main()
