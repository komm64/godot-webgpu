"""Reflect active textures in a lit Mobile fragment shader (requires glslangValidator)."""

import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

RENDERER = Path(__file__).resolve().parents[2] / "servers/rendering/renderer_rd"
SCENE = RENDERER / "shaders/forward_mobile/scene_forward_mobile.glsl"
MOBILE = RENDERER / "forward_mobile/render_forward_mobile"
COMPILER = shutil.which("glslangValidator")


def expand_includes(source, directory):
    def expand(match):
        path = directory / match[1]
        return expand_includes(path.read_text(), path.parent)

    return re.sub(r'^\s*#include\s+"([^"]+)"', expand, source, flags=re.MULTILINE)


@unittest.skipUnless(COMPILER, "glslangValidator is required")
class MobileTextureBudget(unittest.TestCase):
    def test_lit_material(self):
        # Match the actual renderer's array length, not a small synthetic array.
        # The strict browser sweep also exercises the C++ policy on a real device.
        default_count = re.search(r"\bMAX_LIGHTMAPS = (\d+)", MOBILE.with_suffix(".h").read_text())
        assigned_count = re.search(r"scene_state\.max_lightmaps = (?:low_texture_budget \? (\d+) : )?MAX_LIGHTMAPS;",
                                   MOBILE.with_suffix(".cpp").read_text())
        self.assertIsNotNone(default_count)
        self.assertIsNotNone(assigned_count)
        default_count = int(default_count[1])
        low_count = int(assigned_count[1]) if assigned_count[1] else default_count
        area = {"ltc_lut1", "ltc_lut2", "area_light_atlas"}
        for use_lightmap in (False, True):
            source = expand_includes(SCENE.read_text().split("#[fragment]", 1)[1], SCENE.parent)
            # Lightmap color pass needs a texture and shadowmask per lightmap.
            # Allow for an extra runtime texture slot used by a shadow depth alias.
            textures = {f"test_tex{i}" for i in range(7 if use_lightmap else 8)}
            uniforms = [f"layout(set=3, binding={i + 1}) uniform texture2D {name};" for i, name in enumerate(sorted(textures))]
            reads = [f"albedo_highp += texture(sampler2D({name}, SAMPLER_LINEAR_CLAMP), uv_interp).rgb;" for name in sorted(textures)]
            source = source.replace("#GLOBALS", "\n".join(uniforms)).replace("#CODE : FRAGMENT", "\n".join(reads))
            source = source.replace("#CODE : LIGHT", "").replace("#MATERIAL_UNIFORMS", "")
            declared = set(re.findall(r"\buniform\s+[iu]?(?:texture|sampler)(?:1D|2D|3D|Cube)\w*\s+(\w+)", source))
            with tempfile.TemporaryDirectory() as temp:
                frag = Path(temp, "scene.frag")
                # Variants 1 and 10 are the lightmap versions of both regular
                # and ubershader color passes, not only shaders with actual lightmaps.
                for low_tier in (True, False):
                    count = low_count if low_tier else default_count
                    definitions = ["MAX_ROUGHNESS_LOD 7.0", "MAX_DIRECTIONAL_LIGHT_DATA_STRUCTS 8",
                                   f"MAX_LIGHTMAP_TEXTURES {count}", f"MAX_LIGHTMAPS {count}", "MATERIAL_UNIFORM_SET 3", "UV_USED"]
                    if use_lightmap:
                        definitions.append("USE_LIGHTMAP")
                    if low_tier:
                        definitions.append("AREA_LIGHTS_DISABLED")
                    for ubershader in (False, True):
                        with self.subTest(low_tier=low_tier, use_lightmap=use_lightmap, ubershader=ubershader):
                            flags = definitions + (["UBERSHADER"] if ubershader else [])
                            frag.write_text(source.replace("#VERSION_DEFINES", "\n".join(f"#define {flag}" for flag in flags)))
                            result = subprocess.run([COMPILER, "-V", "--target-env", "vulkan1.2", "-l", "-q", str(frag)],
                                                    cwd=temp, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
                            self.assertEqual(result.returncode, 0, result.stdout)
                            uniforms = result.stdout.split("Uniform block reflection:", 1)[0]
                            active = {name: int(size) for name, size in re.findall(r"^(\w+): .*?\bsize (\d+),", uniforms, re.M)
                                      if name in declared}
                            self.assertTrue(textures <= active.keys())
                            if use_lightmap:
                                self.assertEqual(active.get("lightmap_textures"), 2 * count)
                            else:
                                self.assertNotIn("lightmap_textures", active)
                            if low_tier:
                                self.assertLessEqual(sum(active.values()), 15, active)
                                self.assertFalse(area & active.keys())
                            else:
                                self.assertTrue(area <= active.keys())


if __name__ == "__main__":
    unittest.main()
