#[versions]

rgba32f = "#define IMG_FMT rgba32f\n#define IMG_TYPE image2D\n#define VAL_TYPE vec4";
rgba16f = "#define IMG_FMT rgba16f\n#define IMG_TYPE image2D\n#define VAL_TYPE vec4";
rg32f = "#define IMG_FMT rg32f\n#define IMG_TYPE image2D\n#define VAL_TYPE vec4";
rg16f = "#define IMG_FMT rg16f\n#define IMG_TYPE image2D\n#define VAL_TYPE vec4";
r11f_g11f_b10f = "#define IMG_FMT r11f_g11f_b10f\n#define IMG_TYPE image2D\n#define VAL_TYPE vec4";
r32f = "#define IMG_FMT r32f\n#define IMG_TYPE image2D\n#define VAL_TYPE vec4";
r16f = "#define IMG_FMT r16f\n#define IMG_TYPE image2D\n#define VAL_TYPE vec4";
rgba16 = "#define IMG_FMT rgba16\n#define IMG_TYPE image2D\n#define VAL_TYPE vec4";
rgb10_a2 = "#define IMG_FMT rgb10_a2\n#define IMG_TYPE image2D\n#define VAL_TYPE vec4";
rgba8 = "#define IMG_FMT rgba8\n#define IMG_TYPE image2D\n#define VAL_TYPE vec4";
rg16 = "#define IMG_FMT rg16\n#define IMG_TYPE image2D\n#define VAL_TYPE vec4";
rg8 = "#define IMG_FMT rg8\n#define IMG_TYPE image2D\n#define VAL_TYPE vec4";
r16 = "#define IMG_FMT r16\n#define IMG_TYPE image2D\n#define VAL_TYPE vec4";
r8 = "#define IMG_FMT r8\n#define IMG_TYPE image2D\n#define VAL_TYPE vec4";
rgba16_snorm = "#define IMG_FMT rgba16_snorm\n#define IMG_TYPE image2D\n#define VAL_TYPE vec4";
rgba8_snorm = "#define IMG_FMT rgba8_snorm\n#define IMG_TYPE image2D\n#define VAL_TYPE vec4";
rg16_snorm = "#define IMG_FMT rg16_snorm\n#define IMG_TYPE image2D\n#define VAL_TYPE vec4";
rg8_snorm = "#define IMG_FMT rg8_snorm\n#define IMG_TYPE image2D\n#define VAL_TYPE vec4";
r16_snorm = "#define IMG_FMT r16_snorm\n#define IMG_TYPE image2D\n#define VAL_TYPE vec4";
r8_snorm = "#define IMG_FMT r8_snorm\n#define IMG_TYPE image2D\n#define VAL_TYPE vec4";
rgba32i = "#define IMG_FMT rgba32i\n#define IMG_TYPE iimage2D\n#define VAL_TYPE ivec4";
rgba16i = "#define IMG_FMT rgba16i\n#define IMG_TYPE iimage2D\n#define VAL_TYPE ivec4";
rgba8i = "#define IMG_FMT rgba8i\n#define IMG_TYPE iimage2D\n#define VAL_TYPE ivec4";
rg32i = "#define IMG_FMT rg32i\n#define IMG_TYPE iimage2D\n#define VAL_TYPE ivec4";
rg16i = "#define IMG_FMT rg16i\n#define IMG_TYPE iimage2D\n#define VAL_TYPE ivec4";
rg8i = "#define IMG_FMT rg8i\n#define IMG_TYPE iimage2D\n#define VAL_TYPE ivec4";
r32i = "#define IMG_FMT r32i\n#define IMG_TYPE iimage2D\n#define VAL_TYPE ivec4";
r16i = "#define IMG_FMT r16i\n#define IMG_TYPE iimage2D\n#define VAL_TYPE ivec4";
r8i = "#define IMG_FMT r8i\n#define IMG_TYPE iimage2D\n#define VAL_TYPE ivec4";
rgba32ui = "#define IMG_FMT rgba32ui\n#define IMG_TYPE uimage2D\n#define VAL_TYPE uvec4";
rgba16ui = "#define IMG_FMT rgba16ui\n#define IMG_TYPE uimage2D\n#define VAL_TYPE uvec4";
rgb10_a2ui = "#define IMG_FMT rgb10_a2ui\n#define IMG_TYPE uimage2D\n#define VAL_TYPE uvec4";
rgba8ui = "#define IMG_FMT rgba8ui\n#define IMG_TYPE uimage2D\n#define VAL_TYPE uvec4";
rg32ui = "#define IMG_FMT rg32ui\n#define IMG_TYPE uimage2D\n#define VAL_TYPE uvec4";
rg16ui = "#define IMG_FMT rg16ui\n#define IMG_TYPE uimage2D\n#define VAL_TYPE uvec4";
rg8ui = "#define IMG_FMT rg8ui\n#define IMG_TYPE uimage2D\n#define VAL_TYPE uvec4";
r32ui = "#define IMG_FMT r32ui\n#define IMG_TYPE uimage2D\n#define VAL_TYPE uvec4";
r16ui = "#define IMG_FMT r16ui\n#define IMG_TYPE uimage2D\n#define VAL_TYPE uvec4";
r8ui = "#define IMG_FMT r8ui\n#define IMG_TYPE uimage2D\n#define VAL_TYPE uvec4";

#[compute]
#version 450

VERSION_DEFINES

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0, IMG_FMT) writeonly uniform IMG_TYPE dst_img;
layout(set = 0, binding = 1, std430) readonly buffer InBuf {
	VAL_TYPE values[16];
} in_buf;

void main() {
	for (int y = 0; y < 4; y++) {
		for (int x = 0; x < 4; x++) {
			imageStore(dst_img, ivec2(x, y), in_buf.values[y * 4 + x]);
		}
	}
}
