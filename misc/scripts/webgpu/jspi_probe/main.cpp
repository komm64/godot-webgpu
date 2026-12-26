#include <cstdint>
#include <cstdio>
#include <dlfcn.h>
#include <emscripten.h>

namespace {

bool g_in_wait = false;
bool g_reentered_during_wait = false;
int g_frame_count = 0;
bool g_done = false;
bool g_reported = false;
int g_reported_value = -1;
int g_reported_expected = 0;

EM_ASYNC_JS(int, jspi_readback_u32, (uint32_t value), {
  const LOST = Symbol('device-lost');
  try {
    if (!navigator.gpu) {
      Module.probeError = 'navigator.gpu unavailable';
      console.error('JSPI_PROBE: ' + Module.probeError);
      return -1;
    }
    if (!Module.probeDevice) {
      const adapter = await navigator.gpu.requestAdapter();
      if (!adapter) {
        Module.probeError = 'requestAdapter returned null';
      console.error('JSPI_PROBE: ' + Module.probeError);
        return -1;
      }
      const device = await adapter.requestDevice();
      if (!device) {
        Module.probeError = 'requestDevice returned null';
      console.error('JSPI_PROBE: ' + Module.probeError);
        return -1;
      }
      Module.probeDeviceLost = false;
      Module.probeDeviceLostPromise = device.lost.then((info) => {
        Module.probeDeviceLost = true;
        Module.probeDevice = null;
        Module.probeError = 'GPUDevice lost: ' + String(info && info.message);
      console.error('JSPI_PROBE: ' + Module.probeError);
        return LOST;
      });
      Module.probeDevice = device;
    }
    if (Module.probeDeviceLost || !Module.probeDevice) {
      return -1;
    }

    const device = Module.probeDevice;
    const lostPromise = Module.probeDeviceLostPromise;

    const src = device.createBuffer({
      size: 4,
      usage: GPUBufferUsage.COPY_SRC | GPUBufferUsage.COPY_DST,
    });
    const dst = device.createBuffer({
      size: 4,
      usage: GPUBufferUsage.COPY_DST | GPUBufferUsage.MAP_READ,
    });

    let mapped = false;
    try {
      const input = new Uint32Array([value >>> 0]);
      device.queue.writeBuffer(src, 0, input);

      const encoder = device.createCommandEncoder();
      encoder.copyBufferToBuffer(src, 0, dst, 0, 4);
      device.queue.submit([encoder.finish()]);

      const doneRes = await Promise.race([
        device.queue.onSubmittedWorkDone(),
        lostPromise,
      ]);
      if (doneRes === LOST || Module.probeDeviceLost) {
        return -1;
      }

      const mapRes = await Promise.race([
        dst.mapAsync(GPUMapMode.READ),
        lostPromise,
      ]);
      if (mapRes === LOST || Module.probeDeviceLost) {
        return -1;
      }
      mapped = true;

      const view = new Uint32Array(dst.getMappedRange(0, 4));
      const out = view[0] | 0;
      dst.unmap();
      mapped = false;
      return out;
    } finally {
      if (mapped) {
        try {
          dst.unmap();
        } catch (_) {}
      }
      src.destroy();
      dst.destroy();
    }
  } catch (err) {
    Module.probeError = 'readback failed: ' + String(err);
      console.error('JSPI_PROBE: ' + Module.probeError);
    return -1;
  }
});

EM_JS(void, stop_probe_loop, (), { Module.probeStop = true; });

EM_JS(void, publish_probe_result, (int ok, int value, int expected, int reentered, double ms), {
  const jspi = typeof WebAssembly === 'object' &&
    typeof WebAssembly.Suspending === 'function' &&
    typeof WebAssembly.promising === 'function';
  const result = {
    ok: Boolean(ok),
    value: value,
    expected: expected,
    reentered: Boolean(reentered),
    ms: Math.round(ms * 1000) / 1000,
    jspi: jspi,
    error: Module.probeError || null,
  };
  globalThis.JSPI_PROBE_RESULT = result;
  console.log('JSPI_PROBE ' + JSON.stringify(result));
  // For browsers Playwright cannot drive (stock Firefox, Safari): run_probe.mjs
  // with PROBE_EXE, or any server that accepts the POST.
  fetch('result', { method: 'POST', body: JSON.stringify(result) }).catch(() => {});
});

void finish_probe(int ok, int value, int expected, double elapsed_ms) {
  g_done = true;
  publish_probe_result(ok, value, expected, g_reentered_during_wait ? 1 : 0, elapsed_ms);
  stop_probe_loop();
}

// Like .17's web main loop: each frame runs through WebAssembly.promising(),
// and the next frame is requested only after this one (waits included) ends.
// A timer calls probe_tick() meanwhile, standing in for input callbacks that
// enter the module while a frame is suspended.
EM_JS(void, start_probe_loop, (), {
  const frame = () => {
    if (Module.probeStop) return;
    Module['_probe_frame']().then(() => requestAnimationFrame(frame), (e) => {
      Module.probeError = 'frame failed: ' + String(e);
      console.error('JSPI_PROBE: ' + Module.probeError);
    });
  };
  const tick = () => {
    if (Module.probeStop) return;
    Module['_probe_tick']();
    setTimeout(tick, 1);
  };
  requestAnimationFrame(frame);
  tick();
});

void main_loop_cb() {
  if (g_done) {
    return;
  }

  g_frame_count++;
  if (g_frame_count != 1) {
    return;
  }

  const double start_ms = emscripten_get_now();
  void *handle = dlopen("side.so", RTLD_NOW);
  if (!handle) {
    std::fprintf(stderr, "JSPI_PROBE: dlopen failed: %s\n", dlerror());
    finish_probe(0, -1, 0, emscripten_get_now() - start_ms);
    return;
  }

  using SideEntryFn = void (*)();
  SideEntryFn side_entry = reinterpret_cast<SideEntryFn>(dlsym(handle, "side_entry"));
  if (!side_entry) {
    std::fprintf(stderr, "JSPI_PROBE: dlsym(side_entry) failed: %s\n", dlerror());
    dlclose(handle);
    finish_probe(0, -1, 0, emscripten_get_now() - start_ms);
    return;
  }

  side_entry();

  const double elapsed_ms = emscripten_get_now() - start_ms;
  const int ok = (g_reported && g_reported_value == g_reported_expected && g_reported_value >= 0) ? 1 : 0;
  finish_probe(ok, g_reported_value, g_reported_expected, elapsed_ms);
}

} // namespace

extern "C" {

EMSCRIPTEN_KEEPALIVE void probe_frame() {
  main_loop_cb();
}

EMSCRIPTEN_KEEPALIVE void probe_tick() {
  if (g_in_wait) {
    g_reentered_during_wait = true;
  }
}

EMSCRIPTEN_KEEPALIVE int probe_wait_readback(uint32_t value) {
  g_in_wait = true;
  int result = jspi_readback_u32(value);
  g_in_wait = false;
  return result;
}

EMSCRIPTEN_KEEPALIVE void probe_report(int value, int expected) {
  g_reported = true;
  g_reported_value = value;
  g_reported_expected = expected;
}

} // extern "C"

int main() {
  start_probe_loop();
  return 0;
}
