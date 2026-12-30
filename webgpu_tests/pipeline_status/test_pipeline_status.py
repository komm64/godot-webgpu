"""Check how a failed render pipeline is reported; no GPU, network or engine build needed.

Compiles the real functions of the driver, RenderingDevice and PipelineHashMapRD
against fake WebGPU callbacks. Sources without render_pipeline_get_status() compile
too: there the status comes from render_pipeline_is_ready(), so test_controls passes
and test_failures reports the missing behavior.
Set CXX if the compiler is not called c++.
"""

import os
from pathlib import Path
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
PIPELINE = ROOT / "drivers/webgpu/rendering_device_driver_webgpu_pipeline.cpp"
DRIVER_BASE = ROOT / "servers/rendering/rendering_device_driver.h"
DEVICE = ROOT / "servers/rendering/rendering_device.cpp"
HASH_MAP = ROOT / "servers/rendering/renderer_rd/pipeline_hash_map_rd.h"

STATUS_METHOD = "render_pipeline_get_status("

CONTROLS = (
    "async_success",
    "late_validation_success",
    "stale_callbacks",
    "views_ready",
    "strip_variants",
    "map_pending",
    "map_failed_no_wait",
    "map_null_rid",
    "map_fallback",
    "legacy_drivers",
)
FAILURES = (
    "async_rejection",
    "async_null",
    "missing_module",
    "sync_null",
    "late_validation_failure",
    "views_failed",
    "strip_default_failed",
    "map_failed_wait",
    "map_failed_after_wait",
    "map_fallback_failed",
)


def between(source, start_text, end_text, include_end=False, after=0):
    start = source.index(start_text, after)
    stop = source.index(end_text, start)
    return source[start : stop + len(end_text) if include_end else stop]


def method(source, signature):
    return between(source, signature, "\n}", include_end=True)


def build_source():
    pipeline = PIPELINE.read_text(encoding="utf-8")
    base = DRIVER_BASE.read_text(encoding="utf-8")
    device = DEVICE.read_text(encoding="utf-8")
    hash_map = HASH_MAP.read_text(encoding="utf-8")
    has_status = STATUS_METHOD in base

    # Complete functions, not copies of their logic.
    driver_class = "RenderingDeviceDriverWebGPU::"
    signatures = [
        f"void {driver_class}_pipeline_job_queue(",
        f"void {driver_class}_pipeline_requests_flush(",
        f"bool {driver_class}_pipeline_job_program_in_flight(",
        f"void {driver_class}_pipeline_jobs_pump(",
        f"void {driver_class}_pipeline_job_start(",
        f"void {driver_class}_pipeline_job_finish(",
        f"void {driver_class}_sync_pipeline_scope_done(",
        f"void {driver_class}_pipeline_await(",
        f"bool {driver_class}render_pipeline_is_ready(",
        f"void {driver_class}_render_pipeline_job_start(",
        f"WGPURenderPipeline {driver_class}_render_pipeline_get_variant(",
        f"void {driver_class}_render_desc_free(",
        f"void {driver_class}pipeline_free(",
        f"void {driver_class}_pipeline_free(",
    ]
    device_signatures = ["bool RenderingDevice::render_pipeline_is_ready("]
    if has_status:
        signatures.append(f"RDD::RenderPipelineStatus {driver_class}{STATUS_METHOD}")
        device_signatures.append(f"RDD::RenderPipelineStatus RenderingDevice::{STATUS_METHOD}")

    # The part of render_pipeline_create() that runs on the device thread.
    create = pipeline.index(f"RDD::PipelineID {driver_class}render_pipeline_create(")
    opening = "\t_on_device([=] {\n"
    create_body = between(pipeline, opening, "\n\t});", after=create)[len(opening) :]

    parts = {
        "// DRIVER_DEFAULTS": between(base, "\tvirtual bool render_pipeline_is_ready(", "\n\n\t/*****"),
        "// CREATE_ON_DEVICE": create_body,
        "// DRIVER_METHODS": "\n\n".join(method(pipeline, s) for s in signatures),
        "// DEVICE_METHODS": "\n\n".join(method(device, s) for s in device_signatures),
        "// HASH_MAP": between(hash_map, "template <typename Key, typename CreationClass", "\n};", include_end=True),
    }
    source = Path(__file__).with_name("pipeline_status_fixture.cpp").read_text(encoding="utf-8")
    for marker, code in parts.items():
        if source.count(marker) != 1:
            raise ValueError(f"The fixture needs exactly one '{marker}'.")
        source = source.replace(marker, code)
    return ("#define HAS_STATUS\n" if has_status else "") + source


class PipelineStatusTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        src = Path(tmp.name) / "test.cpp"
        cls.exe = Path(tmp.name) / "test.exe"
        src.write_text(build_source(), encoding="utf-8")
        subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", str(src), "-o", str(cls.exe)], check=True)

    def run_cases(self, cases):
        for case in cases:
            with self.subTest(case=case):
                result = subprocess.run([str(self.exe), case], check=False, timeout=30, stdout=subprocess.PIPE, text=True)
                print(result.stdout, end="", flush=True)
                self.assertEqual(result.returncode, 0, "\n" + result.stdout)

    def test_controls(self):
        self.run_cases(CONTROLS)

    def test_failures(self):
        self.run_cases(FAILURES)


if __name__ == "__main__":
    unittest.main()
