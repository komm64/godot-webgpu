#!/usr/bin/env python3
"""Check the driver's compression families without assuming Dawn's numeric enum order.

Run with python3 webgpu_tests/format_families/test_families.py (C++17 compiler required).
"""

import os
import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
COMPONENTS = {
    "BC": ["BC1RGBAUnorm", "BC2RGBAUnorm", "BC3RGBAUnorm", "BC4RUnorm", "BC4RSnorm", "BC5RGUnorm",
           "BC5RGSnorm", "BC6HRGBUfloat", "BC6HRGBFloat", "BC7RGBAUnorm"],
    "ETC2": ["ETC2RGB8Unorm", "ETC2RGB8A1Unorm", "ETC2RGBA8Unorm", "EACR11Unorm",
             "EACR11Snorm", "EACRG11Unorm", "EACRG11Snorm"],
    "ASTC": ["ASTC" + block + "Unorm" for block in
             "4x4 5x4 5x5 6x5 6x6 8x5 8x6 8x8 10x5 10x6 10x8 10x10 12x10 12x12".split()],
    "NONE": ["Undefined", "RGBA8Unorm", "Depth32Float"],
}
SRGB = {"BC1RGBAUnorm", "BC2RGBAUnorm", "BC3RGBAUnorm", "BC7RGBAUnorm",
        "ETC2RGB8Unorm", "ETC2RGB8A1Unorm", "ETC2RGBA8Unorm"}


class CompressionFamilies(unittest.TestCase):
    def test_enum_values_need_not_be_contiguous_or_ordered(self):
        cases = []
        for family, formats in COMPONENTS.items():
            for fmt in formats:
                cases.append((fmt, family))
                if fmt in SRGB or family == "ASTC":
                    cases.append((fmt + "Srgb", family))
        # Assign distinct values by permutation, so no family occupies one range.
        enums = [f"WGPUTextureFormat_{fmt} = {(i * 37 + 11) % 127 + 1}" for i, (fmt, _) in enumerate(cases)]
        checks = [f"static_assert(webgpu_texture_compression(WGPUTextureFormat_{fmt}) == WebGPUTextureCompression::{family});"
                  for fmt, family in cases]
        with tempfile.TemporaryDirectory() as tmp:
            sdk = pathlib.Path(tmp, "webgpu")
            sdk.mkdir()
            (sdk / "webgpu.h").write_text("#pragma once\nenum WGPUTextureFormat { " + ", ".join(enums) + " };\n")
            subprocess.run(
                [os.environ.get("CXX", "c++"), "-std=c++17", "-fsyntax-only", "-x", "c++", "-I", tmp,
                 "-I", str(ROOT), "-"],
                input='#include "drivers/webgpu/webgpu_texture_compression.h"\n' + "\n".join(checks),
                text=True,
                check=True,
            )


if __name__ == "__main__":
    unittest.main()

