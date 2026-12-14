"""Exercise the production counters and log JS without a GPU, Tint or Emscripten."""
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
DRIVER = (ROOT / "drivers/webgpu/rendering_device_driver_webgpu.cpp").read_text(encoding="utf-8")
CONTAINER = (ROOT / "servers/rendering/rendering_shader_container.h").read_text(encoding="utf-8")


class ProvenanceTest(unittest.TestCase):
    def test_stages_and_overlapping_work(self):
        enum = re.search(r"enum class BytecodeSource[^}]*};", CONTAINER).group()
        stats = re.search(r"struct WGSLDiagnostics \{.*?\n};", DRIVER, re.S).group()
        program = """
#include <cassert>
#include <cstdint>
struct RenderingShaderContainer { """ + enum + """ };
""" + stats + """
int main() {
    using Source = RenderingShaderContainer::BytecodeSource;
    WGSLDiagnostics stats;
    stats.record_stage(Source::RUNTIME, true);
    stats.record_stage(Source::USER_CACHE, true);
    stats.record_stage(Source::UNSPECIFIED, true);
    stats.record_stage(Source::RESOURCE_CACHE, false);
    assert(stats.resource_stages == 0 && stats.fallback_requests == 1);
    stats.record_stage(Source::RESOURCE_CACHE, true);
    assert(stats.resource_stages == 1 && stats.runtime_stages == 1);
    assert(stats.user_stages == 1 && stats.unspecified_stages == 1);
    assert(stats.lookup_span_ms() == 0);
    stats.record_lookup(4, 9, true);
    stats.record_lookup(1, 10, true); // Earlier start, later completion.
    stats.record_lookup(10, 11, false);
    assert(stats.worker_lookups == 2 && stats.worker_sum_ms == 14);
    assert(stats.other_lookups == 1 && stats.other_sum_ms == 1);
    assert(stats.lookup_span_ms() == 10);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "test_provenance"
            subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-Wall", "-Werror",
                            "-x", "c++", "-", "-o", str(binary)], input=program, text=True, check=True)
            subprocess.run([str(binary)], check=True)

    def test_log_metadata_and_unknowns(self):
        begin = DRIVER.index("var device = Module[", DRIVER.index("const CharString renderer ="))
        end = DRIVER.index("}, wgsl.resource_stages", begin)
        script = """
const assert = require('node:assert/strict');
const Module = {};
const messages = [];
const console = { log: message => messages.push(message) };
const UTF8ToString = s => s;
function emit($0,$1,$2,$3,$4,$5,$6,$7,$8,$9,$10) {
""" + DRIVER[begin:end] + """
}
emit(0,1,2,3,4,10,2,14,1,1,'mobile');
assert.match(messages[0], /res=0 user=1 runtime=2 unspecified=3 fallback_requests=4/);
assert.match(messages[0], /lookup_span_ms=10.00 worker_lookups=2 worker_sum_ms=14.00/);
assert.match(messages[0], /renderer=mobile cache_run=unknown adapter="unknown"/);
Module.preinitializedWebGPUDevice = {adapterInfo:{vendor:'Example GPU'}};
for (const state of ['cold', 'warm']) {
    globalThis.godotWebGPUCacheState = state;
    emit(1,0,0,0,0,0,0,0,0,0,'forward_plus');
    assert.ok(messages.at(-1).includes('renderer=forward_plus cache_run=' + state + ' adapter="Example GPU"'));
}
"""
        subprocess.run(["node", "-e", script], check=True)


if __name__ == "__main__":
    unittest.main()
