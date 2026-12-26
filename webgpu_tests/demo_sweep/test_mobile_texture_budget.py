"""Check active textures in the Mobile WGSL color passes (glslang and C++17 required)."""

import itertools
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
RENDERER = ROOT / "servers/rendering/renderer_rd"
SCENE = RENDERER / "shaders/forward_mobile/scene_forward_mobile.glsl"
MOBILE = RENDERER / "forward_mobile/render_forward_mobile"
VENDOR = ROOT / "thirdparty/spirv-cross-wgsl"
GLSLANG = shutil.which("glslangValidator")
CXX = shutil.which("c++")


def expand_includes(source, directory):
    def expand(match):
        path = directory / match[1]
        return expand_includes(path.read_text(), path.parent)

    return re.sub(r'^\s*#include\s+"([^\"]+)"', expand, source, flags=re.MULTILINE)


@unittest.skipUnless(GLSLANG and CXX, "glslangValidator and a C++17 compiler are required")
class MobileTextureBudget(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(temp.cleanup)
        cls.probe = Path(temp.name, "mobile_texture_budget_probe")
        sources = ["spirv_cfg", "spirv_cross", "spirv_cross_parsed_ir", "spirv_glsl", "spirv_parser", "spirv_wgsl"]
        subprocess.run([CXX, "-std=c++17", "-O0", "-DSPIRV_CROSS_NAMESPACE_OVERRIDE=spirv_cross_wgsl", f"-I{VENDOR}",
                        str(Path(__file__).with_name("mobile_texture_budget_probe.cpp")),
                        *(str(VENDOR / f"{name}.cpp") for name in sources), "-o", str(cls.probe)], check=True)

    def test_lit_material(self):
        # Use the actual renderer's array length and capability defines; the
        # strict browser sweep separately tests its C++ setup and final pipeline.
        constructor = MOBILE.with_suffix(".cpp").read_text()
        default_count = re.search(r"\bMAX_LIGHTMAPS = (\d+)", MOBILE.with_suffix(".h").read_text())
        assigned_count = re.search(r"scene_state\.max_lightmaps = (?:low_texture_budget \? (\d+) : )?MAX_LIGHTMAPS;", constructor)
        low_tier_block = re.search(r"if \(low_texture_budget\) \{([^{}]*)\}", constructor)
        self.assertIsNotNone(default_count)
        self.assertIsNotNone(assigned_count)
        self.assertIsNotNone(low_tier_block)
        default_count = int(default_count[1])
        low_count = int(assigned_count[1]) if assigned_count[1] else default_count
        low_defines = re.findall(r'defines \+= "\\n#define (\w+)\\n";', low_tier_block[1])
        area = {"ltc_lut1", "ltc_lut2", "area_light_atlas"}
        source = expand_includes(SCENE.read_text().split("#[fragment]", 1)[1], SCENE.parent)
        for refraction in (False, True):
            # Eight material textures, or six plus color/depth buffer reads
            # (the Material Testers ice material enables refraction).
            textures = {f"test_tex{i}" for i in range(6 if refraction else 8)}
            material_uniforms = [f"layout(set=3, binding={i + 1}) uniform texture2D {name};" for i, name in enumerate(sorted(textures))]
            reads = [f"albedo_highp += texture(sampler2D({name}, SAMPLER_LINEAR_CLAMP), uv_interp).rgb;" for name in sorted(textures)]
            if refraction:
                reads += ["albedo_highp += texture(sampler2D(color_buffer, SAMPLER_LINEAR_CLAMP), uv_interp).rgb;",
                          "albedo_highp += vec3(texture(sampler2D(depth_buffer, SAMPLER_NEAREST_CLAMP), uv_interp).r);"]
            material = source.replace("#GLOBALS", "\n".join(material_uniforms)).replace("#CODE : FRAGMENT", "\n".join(reads))
            material = material.replace("#CODE : LIGHT", "").replace("#MATERIAL_UNIFORMS", "")
            with tempfile.TemporaryDirectory() as temp:
                frag = Path(temp, "scene.frag")
                spirv = Path(temp, "scene.spv")
                wgsl = Path(temp, "scene.wgsl")
                # Variants 1/10 are the lightmap versions of regular/uber color passes.
                for low_tier, use_lightmap, ubershader in itertools.product((False, True), repeat=3):
                    with self.subTest(low_tier=low_tier, use_lightmap=use_lightmap, ubershader=ubershader, refraction=refraction):
                        count = low_count if low_tier else default_count
                        flags = ["MAX_ROUGHNESS_LOD 7.0", "MAX_DIRECTIONAL_LIGHT_DATA_STRUCTS 8", f"MAX_LIGHTMAP_TEXTURES {count}",
                                 f"MAX_LIGHTMAPS {count}", "MATERIAL_UNIFORM_SET 3", "UV_USED"]
                        if low_tier:
                            flags += low_defines
                        if use_lightmap:
                            flags.append("USE_LIGHTMAP")
                        if ubershader:
                            flags.append("UBERSHADER")
                        frag.write_text(material.replace("#VERSION_DEFINES", "\n".join(f"#define {flag}" for flag in flags)))
                        result = subprocess.run([GLSLANG, "-V", "--target-env", "vulkan1.2", "-o", str(spirv), str(frag)],
                                                cwd=temp, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
                        self.assertEqual(result.returncode, 0, result.stdout)
                        result = subprocess.run([str(self.probe), str(spirv), str(wgsl)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
                        self.assertEqual(result.returncode, 0, result.stdout)
                        # Each active WebGPU depth alias is an additional sampled
                        # texture slot; GLSL reflection alone does not count it.
                        bindings = {name: (int(active), int(alias)) for name, active, alias in (line.split() for line in result.stdout.splitlines())}
                        actual_count = sum(active + alias for active, alias in bindings.values())
                        self.assertTrue(all(bindings[name] == (1, 0) for name in textures))
                        self.assertEqual(bindings["lightmap_textures"], (2 * count if use_lightmap else 0, 0))
                        if refraction:
                            self.assertEqual(bindings["color_buffer"], (1, 0))
                            self.assertEqual(bindings["depth_buffer"], (1, 0))
                        self.assertEqual(bindings["directional_shadow_atlas"], (1, 0))
                        if low_tier:
                            self.assertLessEqual(actual_count, 16, bindings)
                            self.assertEqual(bindings["shadow_atlas"], (1, 0))
                            self.assertTrue(all(bindings[name] == (0, 0) for name in area))
                            code = wgsl.read_text()
                            self.assertRegex(code, r"var shadow_atlas\s*:\s*texture_depth_2d;")
                            self.assertNotIn("textureLoad(shadow_atlas,", code)
                            self.assertIn("textureSampleCompare", code)
                            self.assertIn("sample_omni_pcf_shadow(shadow_atlas", code)
                            self.assertIn("sample_pcf_shadow(shadow_atlas", code)
                        else:
                            self.assertEqual(bindings["shadow_atlas"], (1, 1))
                            self.assertTrue(all(bindings[name] == (1, 0) for name in area))


if __name__ == "__main__":
    unittest.main()
