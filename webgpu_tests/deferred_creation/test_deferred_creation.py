"""Compile focused driver paths with a fake queue; no GPU or web build needed.

The backend returns a null handle for one ordinary resource allocation. The
worker has already obtained its wrapper and queued CPU upload data behind the
allocation. Model that state at replay, then check that independent commands
still reach submission. Also exercise the CPU upload range and accounting
paths with the same kind of failed wrapper.
"""

import os
from pathlib import Path
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
DRIVER = ROOT / "drivers/webgpu/rendering_device_driver_webgpu.cpp"


def method(source, signature):
    start = source.index(signature)
    stop = source.index("\n}", start) + len("\n}")
    return source[start:stop]


class DeferredCreationTests(unittest.TestCase):
    def test_failed_buffer_does_not_abort_independent_transfer(self):
        driver = DRIVER.read_text(encoding="utf-8")
        # Compile the complete selected methods, not copies of their logic.
        methods = "\n".join(
            method(driver, signature)
            for signature in (
                "Error RenderingDeviceDriverWebGPU::_execute(",
                "bool RenderingDeviceDriverWebGPU::_get_upload_range(",
                "void RenderingDeviceDriverWebGPU::_texture_free(",
            )
        )
        fixture = Path(__file__).with_name("deferred_creation_fixture.cpp").read_text(encoding="utf-8")
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "test.cpp"
            exe = Path(tmp) / "test"
            src.write_text(fixture.replace("// DRIVER_METHODS", methods))
            subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", str(src), "-o", str(exe)], check=True)
            for case in ("queued_write", "upload_range", "texture_free"):
                with self.subTest(case=case):
                    result = subprocess.run([str(exe), case], check=False)
                    self.assertEqual(result.returncode, 0, case)


    def test_failed_storage_image_is_not_queried_or_cached(self):
        shader = DRIVER.with_name("rendering_device_driver_webgpu_shader.cpp").read_text(encoding="utf-8")
        getter = method(shader, "RenderingDeviceDriverWebGPU::BufferImage *RenderingDeviceDriverWebGPU::_buffer_image_get(")
        fixture = Path(__file__).with_name("deferred_image_fixture.cpp").read_text(encoding="utf-8")
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "test.cpp"
            exe = Path(tmp) / "test"
            src.write_text(fixture.replace("// DRIVER_METHODS", getter))
            subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", str(src), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    unittest.main()
