"""Build bind groups from a fake device; no GPU, network or engine build needed.

A sampler made on another thread keeps its wrapper when the backend returns a
null handle. Such a sampler must not reach wgpuDeviceCreateBindGroup() in a slot
that the shader uses, and must not matter in a slot that the layout leaves out.
Set CXX if the compiler is not called c++.
"""

import os
from pathlib import Path
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
DRIVER = ROOT / "drivers/webgpu/rendering_device_driver_webgpu_shader.cpp"


def method(source, signature):
    if signature == "static bool _bitset_test(" and signature not in source:
        source = DRIVER.with_name("rendering_device_driver_webgpu.h").read_text(encoding="utf-8")
    start = source.index(signature)
    indent = source[source.rfind("\n", 0, start) + 1 : start]
    end = "\n" + indent + "}"
    stop = source.index(end, start) + len(end)
    return source[start:stop]


class DeferredSamplerTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        driver = DRIVER.read_text(encoding="utf-8")
        # Compile the complete functions, not copies of their logic.
        methods = "\n".join(
            method(driver, signature)
            for signature in (
                "static bool _bitset_test(",
                "static bool _resource_keys_equal(",
                "WGPUBindGroup RenderingDeviceDriverWebGPU::_uniform_set_get_bind_group(",
            )
        )
        fixture = Path(__file__).with_name("deferred_sampler_fixture.cpp").read_text(encoding="utf-8")
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        src = Path(tmp.name) / "test.cpp"
        cls.exe = Path(tmp.name) / "test.exe"
        src.write_text(fixture.replace("// DRIVER_METHODS", methods), encoding="utf-8")
        subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", str(src), "-o", str(cls.exe)], check=True)

    def test_sampler_slots(self):
        for kind in ("sampler", "combined"):
            for case in ("active", "error_once", "omitted", "shared_layout", "valid_after_failure"):
                with self.subTest(kind=kind, case=case):
                    result = subprocess.run([str(self.exe), kind, case], check=False, timeout=30)
                    self.assertEqual(result.returncode, 0)


if __name__ == "__main__":
    unittest.main()
