#!/usr/bin/env python3
"""Exercise the WebGPU 1D descriptor gate with deliberately reordered WebGPU enums."""

import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class TextureShapes(unittest.TestCase):
    def test_1d_format_and_shape_validation(self):
        driver = (ROOT / "drivers/webgpu/rendering_device_driver_webgpu.cpp").read_text()
        commons = (ROOT / "servers/rendering/rendering_device_commons.cpp").read_text()
        # Exercise the actual 1D creation case and the engine's format helper,
        # with the WebGPU allocation boundary omitted.
        create = driver.split("RenderingDeviceDriverWebGPU::texture_create(const TextureFormat", 1)[1]
        start = create.index("case TEXTURE_TYPE_1D:")
        stop = create.index("case TEXTURE_TYPE_2D:", start)
        case = create[start:stop]
        begin = commons.index("void RenderingDeviceCommons::get_compressed_image_format_block_dimensions(")
        end = commons.index("\nuint32_t ", begin)
        dims = commons[begin:end].replace("RenderingDeviceCommons::", "")
        cases = sorted(set(re.findall(r"\bDATA_FORMAT_[A-Za-z0-9_]+", dims)))
        cases.append("DATA_FORMAT_R8G8B8A8_UNORM")
        cases.append("DATA_FORMAT_D32_SFLOAT")
        begin = driver.index("const RenderingDeviceDriverWebGPU::UnpackedFormat *RenderingDeviceDriverWebGPU::_get_unpacked_format(")
        unpacked = driver[begin : driver.index("\n}\n", begin) + 3].replace("RenderingDeviceDriverWebGPU::", "")
        converted = sorted(set(re.findall(r"\bDATA_FORMAT_[A-Za-z0-9_]+", unpacked)))
        self.assertIn("DATA_FORMAT_R4G4B4A4_UNORM_PACK16", converted)
        self.assertIn("DATA_FORMAT_R16_UNORM", converted)
        cases.extend(converted)
        source = r"""
#include <cstdint>
#include <cstdio>
using TextureID = bool;
using WGPUTextureFormat = int;
enum { WGPUTextureFormat_BC1RGBAUnorm = 40, WGPUTextureFormat_ASTC12x12UnormSrgb = 90,
       WGPUTextureFormat_ETC2RGB8Unorm = 3, WGPUTextureFormat_ASTC4x4Unorm = 20,
       WGPUTextureFormat_RGBA8Unorm = 50, WGPUTextureFormat_Depth32Float = 7 };
enum DataFormat { ENUM_CASES };
enum { TEXTURE_TYPE_1D, WGPUTextureDimension_1D, WGPUTextureViewDimension_1D };
enum { TEXTURE_USAGE_COLOR_ATTACHMENT_BIT = 1, TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT = 2 };
#define ERR_FAIL_COND_V_MSG(cond, ret, msg) if (cond) return ret
struct TextureFormat {
    DataFormat format;
    int texture_type = TEXTURE_TYPE_1D;
    int mipmaps = 1;
    int usage_bits = 0;
};
bool _wgpu_format_has_depth(WGPUTextureFormat f) { return f == WGPUTextureFormat_Depth32Float; }
bool _wgpu_format_has_stencil(WGPUTextureFormat) { return false; }

BLOCK_DIMENSIONS

struct UnpackedFormat { DataFormat format; uint32_t bits[4]; uint32_t shift[4]; bool is_signed; };
UNPACKED_FORMATS

bool create_1d(const TextureFormat &p_format, WGPUTextureFormat wgpu_format) {
    int dim = 0, view_dim = 0, height = 0, depth_or_layers = 0, view_layer_count = 0;
    switch (p_format.texture_type) {
        DRIVER_CASE
        default: return false;
    }
    return true;
}

int main() {
    int failures = 0;
    // Ordinary RGBA deliberately lands inside the mistaken compressed interval;
    // ETC and ASTC are outside it. BC still supplies an in-range control.
    if (!create_1d({ DATA_FORMAT_R8G8B8A8_UNORM }, WGPUTextureFormat_RGBA8Unorm)) { std::fprintf(stderr, "texture shape case 1 failed\n"); ++failures; }
    if (create_1d({ DATA_FORMAT_ETC2_R8G8B8_UNORM_BLOCK }, WGPUTextureFormat_ETC2RGB8Unorm)) { std::fprintf(stderr, "texture shape case 2 failed\n"); ++failures; }
    if (create_1d({ DATA_FORMAT_ASTC_4x4_UNORM_BLOCK }, WGPUTextureFormat_ASTC4x4Unorm)) { std::fprintf(stderr, "texture shape case 3 failed\n"); ++failures; }
    if (create_1d({ DATA_FORMAT_BC1_RGB_UNORM_BLOCK }, WGPUTextureFormat_BC1RGBAUnorm)) { std::fprintf(stderr, "texture shape case 4 failed\n"); ++failures; }
    if (create_1d({ DATA_FORMAT_D32_SFLOAT }, WGPUTextureFormat_Depth32Float)) { std::fprintf(stderr, "texture shape case 5 failed\n"); ++failures; }
    if (create_1d({ DATA_FORMAT_R8G8B8A8_UNORM, TEXTURE_TYPE_1D, 1, TEXTURE_USAGE_COLOR_ATTACHMENT_BIT }, WGPUTextureFormat_RGBA8Unorm)) { std::fprintf(stderr, "texture shape case 6 failed\n"); ++failures; }
    if (create_1d({ DATA_FORMAT_R8G8B8A8_UNORM, TEXTURE_TYPE_1D, 2 }, WGPUTextureFormat_RGBA8Unorm)) { std::fprintf(stderr, "texture shape case 7 failed\n"); ++failures; }
    const DataFormat converted[] = { CONVERTED_CASES };
    for (DataFormat format : converted) {
        if (create_1d({ format }, WGPUTextureFormat_RGBA8Unorm)) {
            std::fprintf(stderr, "accepted 1D format requiring conversion: %d\n", int(format));
            ++failures;
        }
    }
    return failures ? 1 : 0;
}
""".replace("ENUM_CASES", ", ".join(cases)).replace("BLOCK_DIMENSIONS", dims).replace("DRIVER_CASE", case)
        source = source.replace("UNPACKED_FORMATS", unpacked).replace("CONVERTED_CASES", ", ".join(converted))
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "texture_shapes"
            subprocess.run(
                [os.environ.get("CXX", "c++"), "-std=c++17", "-x", "c++", "-", "-o", str(exe)],
                input=source, text=True, check=True,
            )
            subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    unittest.main()
