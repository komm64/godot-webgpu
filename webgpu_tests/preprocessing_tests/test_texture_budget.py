"""After building the native WGSL CLI, run this file with glslangValidator on PATH."""

from pathlib import Path
import re
import subprocess
import tempfile
import unittest

CLI = Path(__file__).resolve().parents[2] / "bin/spirv_cross_convert_cli"


def shader(texture_count):
    # Force the individual samplers and the dynamically indexed array to stay live.
    source = """#version 450
layout(location=0) in vec2 uv;
layout(location=0) out vec4 color;
layout(set=0, binding=10) uniform texture2D textures[8];
layout(set=0, binding=11) uniform sampler s;
"""
    for i in range(texture_count):
        source += f"layout(set=0, binding={i}) uniform texture2D t{i};\n"
    source += "void main() {\n    color = texture(sampler2D(textures[int(uv.x * 7.0)], s), uv);\n"
    for i in range(texture_count):
        source += f"    color += texture(sampler2D(t{i}, s), uv);\n"
    return source + "}\n"


def translate(texture_count):
    with tempfile.TemporaryDirectory() as tmp:
        source = Path(tmp) / "budget.frag"
        spv = source.with_suffix(".spv")
        source.write_text(shader(texture_count), encoding="utf-8")
        # Both conversions consume the exact same SPIR-V, not two sets of defines.
        subprocess.run(["glslangValidator", "-V", "--target-env", "vulkan1.1", source, "-o", spv], check=True)
        return {
            n: subprocess.check_output([CLI, "--texture-budget", str(n), spv], text=True)
            for n in (16, 48)
        }


class BudgetTests(unittest.TestCase):
    def test_array_does_not_fit_all_adapters(self):
        stages = translate(10)
        for budget, count in [(16, 16), (48, 18)]:
            self.assertTrue(stages[budget].startswith(f"// WebGPU texture budget: {budget}\n"))
            self.assertEqual(len(re.findall(r"\btexture_2d\s*<", stages[budget])), count)

    def test_array_fits_all_adapters(self):
        stages = translate(8)
        self.assertNotIn("WebGPU texture budget:", stages[16])
        self.assertEqual(stages[16], stages[48])
        self.assertEqual(len(re.findall(r"\btexture_2d\s*<", stages[16])), 16)


if __name__ == "__main__":
    unittest.main()
