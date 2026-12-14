# SPDX-License-Identifier: MIT
"""Compile small offline GLSL controls; check manifest, rejection and GPU pixels."""
import argparse
import json
import subprocess
import sys
import tempfile
from pathlib import Path


ROOT = Path(__file__).resolve().parent
VERT = """#version 450
layout(location=0) in vec3 position;
layout(location=4) in vec2 uv;
void main() { gl_Position = vec4(position, 1.0); }
"""


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--glslang", default="glslangValidator")
    p.add_argument("--chrome", required=True)
    p.add_argument("--sidecar", type=Path, required=True)
    args = p.parse_args()
    args.sidecar = args.sidecar.resolve()
    src = (ROOT / "raw.frag").read_text()
    # Generate closely paired shaders to test which opcode shapes are accepted.
    cases = {
        "raw.frag": src,
        "mixed.frag": src.replace(
            "layout(location=0) out", "layout(set=3,binding=1) uniform texture2D color_image;\nlayout(location=0) out"
        ).replace(
            "vec4(raw,comparison,0.0,1.0)",
            "vec4(raw,comparison,texture(sampler2D(color_image,smp),uv).r,1.0)"
        ),
        "lod1.frag": src.replace("smp),uv,0.0)", "smp),uv,1.0)"),
        "offset.frag": src.replace(
            "textureLod(sampler2D(atlas,smp),uv,0.0)",
            "textureLodOffset(sampler2D(atlas,smp),uv,0.0,ivec2(1))"
        ),
        "implicit.frag": src.replace(
            "textureLod(sampler2D(atlas,smp),uv,0.0)", "texture(sampler2D(atlas,smp),uv)"
        ),
        "wrong-sampler.frag": src.replace("binding=14", "binding=16"),
        "wrong-image.frag": src.replace("binding=4", "binding=5"),
        "aliased.frag": src.replace(
            "void main() {",
            "float read_depth(texture2D t, sampler s, vec2 p) { return textureLod(sampler2D(t,s),p,0.0).r; }\n"
            "void main() {"
        ).replace("pixel = vec4(raw,", "pixel = vec4(raw + read_depth(atlas,smp,uv),"),
        "legacy.vert": VERT,
        "unused-uv.vert": VERT,
        "used-uv.vert": VERT.replace("vec4(position, 1.0)", "vec4(position.xy + uv, position.z, 1.0)"),
        "matrix.vert": VERT.replace("vec2 uv", "mat2 uv").replace(
            "vec4(position, 1.0)", "vec4(position.xy + uv[0], position.z, 1.0)"
        ),
    }
    with tempfile.TemporaryDirectory(prefix="mini-depth-cases-") as td:
        work = Path(td)
        modules = []
        for name, text in cases.items():
            path = work / name
            path.write_text(text)
            output = work / (name + ".spv")
            target = ["--target-env", "vulkan1.1"] if name == "legacy.vert" else [
                "--target-env", "vulkan1.2", "--target-env", "spirv1.4"]
            subprocess.run([args.glslang, "-V", *target, path, "-o", output], check=True)
            modules.append(output)
        common = ["--chrome", args.chrome, "--sidecar", str(args.sidecar)]
        subprocess.run([sys.executable, ROOT / "capabilities.py", *common, "--mobile",
                        "--out", work / "validation", "--require-manifest", *modules], check=True)
        report = json.loads((work / "validation" / "result.json").read_text())
        rows = {Path(row["file"]).name.removesuffix(".spv"): row for row in report["stages"]}
        positives = {"raw.frag", "mixed.frag", "used-uv.vert", "unused-uv.vert"}
        if {key for key, row in rows.items() if row["validated"]} != positives:
            raise RuntimeError("Wrong capability outcomes: " + str(rows))
        for key in cases.keys() - positives:
            if rows[key]["compiled"] or not rows[key].get("diagnostic", "").startswith("Mobile"):
                raise RuntimeError("Unintended failure for " + key)
        raw = rows["raw.frag"]["manifest"]
        mixed = rows["mixed.frag"]["manifest"]
        if (raw["depth_linear_clamp"] != [[1,4,1,14]] or mixed["depth_linear_clamp"] != [[1,4,1,14]] or
            [1,14,"sampler"] in raw["bindings"] or [1,14,"sampler"] not in mixed["bindings"]):
            raise RuntimeError("Incorrect removal/retention of regular sampler")
        if rows["unused-uv.vert"]["manifest"]["vertex_locations"] != [0]:
            raise RuntimeError("Unused UV input not removed")
        if rows["used-uv.vert"]["manifest"]["vertex_locations"] != [0,4]:
            raise RuntimeError("Required UV input missing")
        subprocess.run([sys.executable, ROOT / "verify_depth.py", *common, work / "raw.frag.spv"], check=True)
        print("PASS", json.dumps({"module_positive":len(positives),
                                  "module_negative":len(cases) - len(positives)}))


if __name__ == "__main__":
    main()
