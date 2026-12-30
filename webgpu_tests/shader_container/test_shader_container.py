"""Load damaged shader containers with the real loader; no engine build needed.

Compiles the container classes and their serialization methods, taken from the
source tree, with small stubs (needs a C++17 compiler; set CXX to choose one):

    python3 webgpu_tests/shader_container/test_shader_container.py [--root TREE]

--root tests another checkout, for example one from before a fix. The exit code
is 0 if everything passes, 1 if a check fails and 2 if the test can't be built.
"""

import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent


def cannot_build(reason):
    print(reason, file=sys.stderr)
    sys.exit(2)


def find(pattern, source):
    match = re.search(pattern, source, re.MULTILINE | re.DOTALL)
    if match is None:
        cannot_build(f"Not found in the source: {pattern}")
    return match[0]


def class_declaration(source, name):
    code = find(rf"^class {name} : public \w+ \{{.*?^\}};", source)
    # Leave out what is only used to make containers from SPIR-V.
    code = re.sub(r"^\ttemplate <class T>\n\tstruct ReflectSymbol .*?(?=^public:\n\tenum CompressionFlags)", "", code,
                  flags=re.MULTILINE | re.DOTALL)
    code = re.sub(r"^.*\b(ReflectShader|ShaderReflection|ShaderStageSPIRVData)\b.*\n", "", code, flags=re.MULTILINE)
    # The fixture fills in the private fields.
    return re.sub(r"^(private|protected):", "public:", code, flags=re.MULTILINE)


def methods(source, class_name, name_pattern):
    pattern = rf"^\w+ {class_name}::(?:{name_pattern})\([^\n]*\{{\n.*?^\}}\n"
    found = re.findall(pattern, source, re.MULTILINE | re.DOTALL)
    if not found:
        cannot_build(f"No methods of {class_name} found")
    return found


def production_code(root):
    def read(path):
        return (root / path).read_text(encoding="utf-8")

    commons = read("servers/rendering/rendering_device_commons.h")
    base_h = read("servers/rendering/rendering_shader_container.h")
    base_cpp = read("servers/rendering/rendering_shader_container.cpp")
    webgpu_h = read("drivers/webgpu/rendering_shader_container_webgpu.h")
    webgpu_cpp = read("drivers/webgpu/rendering_shader_container_webgpu.cpp")
    wgsl_h = read("drivers/webgpu/spirv_to_wgsl.h")

    enums = [find(rf"^\tenum {name}\b[^\n]*\{{.*?^\t\}};", commons)
             for name in ("DataFormat", "TextureType", "ShaderStage", "UniformType", "PipelineType")]
    return "\n".join([
        "struct RenderingDeviceCommons {", *enums, "};",
        find(r"^enum WebGPUConditionSource\b.*?^\};", wgsl_h),
        find(r"^struct WebGPUCondition \{.*?^\};", wgsl_h),
        class_declaration(base_h, "RenderingShaderContainer"),
        class_declaration(webgpu_h, "RenderingShaderContainerWebGPU"),
        find(r"^static inline \w+ aligned_to\(.*?^\}", base_cpp),
        *methods(base_cpp, "RenderingShaderContainer", r"\w*(?:from|to)_bytes\w*"),
        *re.findall(r"^RenderingShaderContainer::~?RenderingShaderContainer\(\) \{\}$", base_cpp, re.MULTILINE),
        *methods(webgpu_cpp, "RenderingShaderContainerWebGPU", r"(?!_set_code_from_spirv\b)\w+"),
    ])


def main():
    parser = argparse.ArgumentParser(description="Test the shader container loader with damaged data.")
    parser.add_argument("--root", type=Path, default=HERE.parents[1], help="source tree to test (default: this one)")
    root = parser.parse_args().root

    fixture = (HERE / "shader_container_fixture.cpp").read_text(encoding="utf-8")
    with tempfile.TemporaryDirectory() as tmp:
        source = Path(tmp, "test.cpp")
        program = Path(tmp, "test")
        source.write_text(fixture.replace("// PRODUCTION_CODE", production_code(root)), encoding="utf-8")
        try:
            subprocess.run([os.environ.get("CXX", "g++"), "-std=c++17", "-O1", str(source), "-o", str(program)], check=True)
        except (OSError, subprocess.CalledProcessError) as error:
            cannot_build(error)
        return 0 if subprocess.run([str(program)], check=False, timeout=60).returncode == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
