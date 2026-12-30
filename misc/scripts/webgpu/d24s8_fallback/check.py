#!/usr/bin/env python3
"""Check the D24S8 fallback of the WebGPU driver without a GPU or a web build.

Compiles the driver methods of the given source tree, unchanged, against a small mock
(fixture.cpp). See README.md.
"""

import argparse
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
CLASS = "RenderingDeviceDriverWebGPU::"
METHODS = (
    f"WGPUTextureFormat {CLASS}_format_to_wgpu(",
    f"bool {CLASS}_wgpu_format_has_depth(",
    f"bool {CLASS}_wgpu_format_has_stencil(",
    f"bool {CLASS}_are_formats_view_compatible(",
    f"RDD::TextureID {CLASS}texture_create(",
    f"RDD::TextureID {CLASS}texture_create_from_extension(",
    f"BitField<RDD::TextureUsageBits> {CLASS}texture_get_usages_supported_by_format(",
    f"bool {CLASS}texture_can_make_shared_with_format(",
    f"void {CLASS}command_copy_texture(",
    f"void {CLASS}command_resolve_texture(",
    f"void {CLASS}command_copy_buffer_to_texture(",
    f"void {CLASS}command_copy_texture_to_buffer(",
)
RD_ENUMS = ("DataFormat", "TextureType", "TextureSamples", "TextureUsageBits", "TextureSwizzle")
WGPU_ENUMS = (
    "WGPUTextureFormat",
    "WGPUTextureDimension",
    "WGPUTextureViewDimension",
    "WGPUTextureAspect",
    "WGPUStorageTextureAccess",
)


def block(source, start, end):
    """The text from the only occurrence of `start` to the next `end`."""
    if source.count(start) != 1:
        sys.exit(f"Expected exactly one {start!r} in the source tree.")
    begin = source.index(start)
    return source[begin : source.index(end, begin) + len(end)]


def generate(tree):
    """Returns the mock webgpu.h and the test program for a source tree."""
    driver = (tree / "drivers/webgpu/rendering_device_driver_webgpu.cpp").read_text(encoding="utf-8")
    compression = (tree / "drivers/webgpu/webgpu_texture_compression.h").read_text(encoding="utf-8")
    commons = (tree / "servers/rendering/rendering_device_commons.h").read_text(encoding="utf-8")

    methods = [block(driver, "static const WGPUTextureFormat RD_TO_WGPU_TEXTURE_FORMAT[", "\n};")]
    methods += [block(driver, signature, "\n}\n") for signature in METHODS]
    enums = [block(commons, f"\tenum {name} {{", "\n\t};") for name in RD_ENUMS]

    program = (HERE / "fixture.cpp").read_text(encoding="utf-8")
    program = program.replace("// RD_ENUMS", "\n".join(enums)).replace("// DRIVER_METHODS", "\n\n".join(methods))

    # Declare the enumerators that the code uses. Only their identity matters.
    header = "#pragma once\n"
    for name in WGPU_ENUMS:
        used = set(re.findall(rf"\b{name}_\w+", program + compression)) - {f"{name}_Undefined"}
        header += f"enum {name} {{ {', '.join([f'{name}_Undefined', *sorted(used)])} }};\n"
    return header, program


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--tree", type=Path, default=HERE.parents[3], help="source tree to check (default: this one)")
    tree = parser.parse_args().tree.resolve()
    header, program = generate(tree)

    with tempfile.TemporaryDirectory() as tmp:
        mock = Path(tmp) / "webgpu"
        mock.mkdir()
        (mock / "webgpu.h").write_text(header, encoding="utf-8")
        source = Path(tmp) / "test.cpp"
        source.write_text(program, encoding="utf-8")
        exe = Path(tmp) / "test.exe"
        compiler = os.environ.get("CXX", "c++")
        command = [compiler, "-std=c++17", "-w", f"-I{tmp}", f"-I{tree}", str(source), "-o", str(exe)]
        subprocess.run(command, check=True, timeout=300)
        return subprocess.run([str(exe)], timeout=60).returncode


if __name__ == "__main__":
    sys.exit(main())
