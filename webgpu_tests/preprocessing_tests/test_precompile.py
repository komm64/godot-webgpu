"""Run from the repository root. The negative cases do not need a compiler."""

from contextlib import ExitStack
from pathlib import Path
import os
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "drivers/webgpu"))
import wgsl_precompile as precompile


class PrecompileTests(unittest.TestCase):
    def test_registered_stages(self):
        self.assertEqual(Path.cwd(), ROOT)
        keys = {precompile.COMP: "compute", precompile.VERT: "vertex", precompile.FRAG: "fragment"}
        for file, _, variants in precompile.SHADER_REGISTRY:
            stages = precompile.parse_glsl_file(file)
            for name, _, types in variants:
                for stage in types:
                    with self.subTest(shader=file, variant=name, stage=stage):
                        self.assertIsNotNone(stages[keys[stage]])

    def test_nested_dependencies_from_scsub_directory(self):
        shader = ROOT / "servers/rendering/renderer_rd/shaders/effects/fsr_upscale.glsl"
        cwd = os.getcwd()
        try:
            os.chdir(ROOT / "drivers/webgpu")
            includes = set()
            precompile._parse_glsl_recursive(shader, {}, includes, "", ROOT)
            dependencies = {Path(name.split(":", 1)[1]) for name in includes}
            self.assertIn(ROOT / "thirdparty/amd-fsr/ffx_a.h", dependencies)
            self.assertTrue(all(path.is_file() for path in dependencies))
        finally:
            os.chdir(cwd)

    def test_batch_failure(self):
        for code, output in [(1, "{}"), (0, "{}"), (0, '{"input.spv":""}')]:
            result = subprocess.CompletedProcess([], code, stdout=output, stderr="")
            with patch.object(subprocess, "run", return_value=result), self.assertRaises(RuntimeError):
                precompile.convert_spirv_batch([("variant", "input.spv")], "converter")

    @unittest.skipIf(os.name == "nt", "Windows runs the standalone path via WSL")
    def test_scons_empty_table(self):
        class Env(dict):
            def Dir(self, name):
                return ROOT

        with tempfile.TemporaryDirectory() as tmp:
            output = Path(tmp) / "table.h"
            with ExitStack() as stack:
                stack.enter_context(patch.object(subprocess, "run", return_value=subprocess.CompletedProcess([], 0)))
                stack.enter_context(patch.object(precompile, "SHADER_REGISTRY", []))
                stack.enter_context(patch.object(os.path, "isfile", return_value=True))
                with self.assertRaisesRegex(RuntimeError, "empty WGSL table"):
                    precompile.build_wgsl_precompiled([output], [], Env(GLSLANG=sys.executable))
            self.assertFalse(output.exists())


if __name__ == "__main__":
    unittest.main()
