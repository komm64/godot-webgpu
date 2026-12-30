#!/usr/bin/env python3
"""Check that octmap filtering stays within the device's storage image limit.

Compiles the renderer's selection and sky dispatch methods against fakes, without
a GPU or engine build. Requires a C++17 compiler (set CXX if it is not c++):
python webgpu_tests/octmap_raster_fallback/test_octmap_raster_fallback.py
"""

import os
from pathlib import Path
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
RENDERER = ROOT / "servers/rendering/renderer_rd"
METHODS = {
    "environment/sky.cpp": (
        "void SkyRD::ReflectionData::create_reflection_fast_filter(",
        "void SkyRD::ReflectionData::create_reflection_importance_sample(",
        "void SkyRD::ReflectionData::update_reflection_mipmaps(",
    ),
}


def method(source, signature):
    start = source.index(signature)
    return source[start:source.index("\n}", start) + len("\n}")]


class OctmapRasterFallback(unittest.TestCase):
    def test_storage_image_limit(self):
        scene = (RENDERER / "renderer_scene_render_rd.cpp").read_text(encoding="utf-8")
        start = scene.index("BitField<RendererRD::CopyEffects::RasterEffects> raster_effects =")
        selection = scene[start:scene.index("bokeh_dof = memnew", start)]
        methods = [
            "BitField<RendererRD::CopyEffects::RasterEffects> RendererSceneRenderRD::_get_raster_effects() {\n"
            "bool can_use_storage = _render_buffers_can_be_storage();\n" + selection + "return raster_effects;\n}"
        ]
        for name, signatures in METHODS.items():
            source = (RENDERER / name).read_text(encoding="utf-8")
            methods += [method(source, signature) for signature in signatures]
        fixture = Path(__file__).with_name("fixture.cpp").read_text(encoding="utf-8")
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "test.cpp"
            exe = Path(tmp) / "test.exe"
            src.write_text(fixture.replace("// PRODUCTION_METHODS", "\n\n".join(methods)), encoding="utf-8")
            subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", str(src), "-o", str(exe)], check=True)
            result = subprocess.run([str(exe)], stderr=subprocess.PIPE, text=True, check=False)
            self.assertEqual(result.returncode, 0, result.stderr)


if __name__ == "__main__":
    unittest.main()
