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
        self.compile_and_run(program)

    @staticmethod
    def compile_and_run(program):
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "test_provenance"
            subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-Wall", "-Werror",
                            "-x", "c++", "-", "-o", str(binary)], input=program, text=True, check=True)
            subprocess.run([str(binary)], check=True)

    def test_lookup_skips_instrumentation_by_default(self):
        begin = DRIVER.index("static char *_spv_to_wgsl_cached(")
        end = DRIVER.index("\n}", begin) + 2
        program = """
#include <cassert>
#include <cstdint>
int lookups, clocks, locks, queries, records, _spv_to_wgsl_cache_mutex;
char result;
struct { bool enabled; bool is_set() const { return enabled; } } _wgsl_profile_enabled;
struct WorkerThreadPool {
    static WorkerThreadPool *get_singleton() { ++queries; return nullptr; }
    int get_thread_index() { return -1; }
};
struct MutexLock { explicit MutexLock(int) { ++locks; } };
struct {
    void record_lookup(double start, double end, bool worker) {
        ++records;
        assert(start == 1 && end == 2 && !worker);
    }
} _wgsl_stats;
#define EM_ASM_DOUBLE(...) (++clocks)
char *_spv_to_wgsl_lookup(const uint8_t *, int, bool report) {
    ++lookups;
    return report ? &result : nullptr;
}
""" + DRIVER[begin:end] + """
int main() {
    assert(_spv_to_wgsl_cached(nullptr, 0) == &result);
    assert(lookups == 1 && !clocks && !locks && !queries && !records);
    _wgsl_profile_enabled.enabled = true;
    assert(!_spv_to_wgsl_cached(nullptr, 0, false));
    assert(lookups == 2 && clocks == 2 && locks == 1 && queries == 1 && records == 1);
}
"""
        self.compile_and_run(program)

    def test_profile_selection_and_legacy_fields(self):
        begin = DRIVER.index("return globalThis['godotWebGPUProfileWGSL']")
        end = DRIVER.index(";", begin) + 1
        log = DRIVER.index("console.log('[PERF] create: shaders=")
        script = r"""
const assert = require('node:assert/strict');
function enabled() {
""" + DRIVER[begin:end] + r"""
}
assert.equal(enabled(), 0);
globalThis.location = {search: '?webgpu_diag_extra'};
assert.equal(enabled(), 0);
location.search = '?x=1&webgpu_diag';
assert.equal(enabled(), 1);
location.search = '';
globalThis.godotWebGPUProfileWGSL = true;
assert.equal(enabled(), 1);

const messages = [];
const console = {log: msg => messages.push(msg)};
const performance = {now: () => 17};
function emit($0,$1,$2,$3,$4,$5,$6,$7,$8,$9,$10,$11,$12,$13,$14,$15) {
""" + DRIVER[log:DRIVER.index("}, cs.shaders,", log)] + r"""
}
emit(1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16);
assert.ok(messages[0].includes('tint=3/4ms baked=14 precompiled=5 disk=12 spec_modules=6/7ms'));
assert.ok(messages[0].endsWith('at=17 memory=15 tint_failed=16'));
"""
        subprocess.run(["node", "-e", script], check=True)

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
