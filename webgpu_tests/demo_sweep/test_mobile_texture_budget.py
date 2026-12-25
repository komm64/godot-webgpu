"""Reflect active textures in a lit Mobile fragment shader (requires glslangValidator)."""

import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

SCENE = Path(__file__).resolve().parents[2] / "servers/rendering/renderer_rd/shaders/forward_mobile/scene_forward_mobile.glsl"
COMPILER = shutil.which("glslangValidator")


def expand_includes(source, directory):
    def expand(match):
        path = directory / match[1]
        return expand_includes(path.read_text(), path.parent)

    return re.sub(r'^\s*#include\s+"([^"]+)"', expand, source, flags=re.MULTILINE)


@unittest.skipUnless(COMPILER, "glslangValidator is required")
class MobileTextureBudget(unittest.TestCase):
    def test_lit_material(self):
        source = expand_includes(SCENE.read_text().split("#[fragment]", 1)[1], SCENE.parent)
        # An ubershader keeps the light count dynamic. Read every material texture
        # so that dead-code elimination cannot make an over-budget shader pass.
        textures = {f"test_tex{i}" for i in range(8)}
        uniforms = [f"layout(set=3, binding={i + 1}) uniform texture2D {name};" for i, name in enumerate(sorted(textures))]
        reads = [f"albedo_highp += texture(sampler2D({name}, SAMPLER_LINEAR_CLAMP), uv_interp).rgb;" for name in sorted(textures)]
        source = source.replace("#GLOBALS", "\n".join(uniforms)).replace("#CODE : FRAGMENT", "\n".join(reads))
        source = source.replace("#CODE : LIGHT", "").replace("#MATERIAL_UNIFORMS", "")
        definitions = ["MAX_ROUGHNESS_LOD 7.0", "MAX_DIRECTIONAL_LIGHT_DATA_STRUCTS 8", "MAX_LIGHTMAP_TEXTURES 2",
                       "MAX_LIGHTMAPS 2", "MATERIAL_UNIFORM_SET 3", "UV_USED", "UBERSHADER"]
        declared = set(re.findall(r"\buniform\s+[iu]?(?:texture|sampler)(?:1D|2D|3D|Cube)\w*\s+(\w+)", source))
        area = {"ltc_lut1", "ltc_lut2", "area_light_atlas"}
        with tempfile.TemporaryDirectory() as temp:
            frag = Path(temp, "scene.frag")
            for low_tier in (True, False):
                with self.subTest(low_tier=low_tier):
                    flags = definitions + (["AREA_LIGHTS_DISABLED"] if low_tier else [])
                    frag.write_text(source.replace("#VERSION_DEFINES", "\n".join(f"#define {flag}" for flag in flags)))
                    result = subprocess.run([COMPILER, "-V", "--target-env", "vulkan1.2", "-l", "-q", str(frag)],
                                            cwd=temp, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
                    self.assertEqual(result.returncode, 0, result.stdout)
                    uniforms = result.stdout.split("Uniform block reflection:", 1)[0]
                    active = {name: int(size) for name, size in re.findall(r"^(\w+): .*?\bsize (\d+),", uniforms, re.M)
                              if name in declared}
                    self.assertTrue(textures <= active.keys())
                    if low_tier:
                        self.assertLessEqual(sum(active.values()), 16, active)
                        self.assertFalse(area & active.keys())
                    else:
                        self.assertTrue(area <= active.keys())


if __name__ == "__main__":
    unittest.main()
