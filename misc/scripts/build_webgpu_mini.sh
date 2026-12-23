#!/usr/bin/env bash
# Run from a checkout of the experimental branch with Emscripten activated.
# Keep both 3D physics engines and use SCons size optimization for the runnable template.
# Link with thin LTO like the release templates (production=yes). LTO=none links faster while iterating.
set -euo pipefail
cd "$(dirname "$0")/../.."
export EMCC_CORES="${EMCC_CORES:-3}"
scons platform=web webgpu_mini=yes target=template_release arch=wasm32 \
    threads=no dlink_enabled=no opengl3=no modules_enabled_by_default=no \
    module_glslang_enabled=yes module_gdscript_enabled=yes \
    module_text_server_fb_enabled=yes module_regex_enabled=yes \
    module_gridmap_enabled=yes module_noise_enabled=yes \
    module_ogg_enabled=yes module_vorbis_enabled=yes \
    module_freetype_enabled=yes module_godot_physics_3d_enabled=yes \
    module_godot_physics_2d_enabled=yes module_jolt_physics_enabled=yes module_svg_enabled=yes module_webp_enabled=yes \
    disable_navigation_2d=yes disable_navigation_3d=yes disable_xr=yes \
    lto="${LTO:-thin}" scu_build=yes scu_limit=10 optimize=size debug_symbols=no initial_memory=128 \
    -j"${JOBS:-5}"
