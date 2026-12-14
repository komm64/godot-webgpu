#!/usr/bin/env bash
# Build the opt-in sidecar from a pinned local Ludicon checkout. No source-tree mutation.
set -eu -o pipefail
here=$(cd "$(dirname "$0")" && pwd)
src=$(cd "${1:?provide the path to a spirv-cross-wgsl checkout}" && pwd)
out=${2:?provide the output .js path}
rev=1eefa795159ab2f4a46eeb31f02ca50dae614d9f
build=$(mktemp -d)
trap 'rm -rf -- "$build"' EXIT
git -C "$src" archive "$rev" | tar -x -C "$build"
em++ -std=c++17 -O2 -DNDEBUG -fwasm-exceptions -I"$build" "$here/translate.cpp" \
	"$build"/spirv_{cross,cross_parsed_ir,parser,cfg,glsl,wgsl}.cpp \
	-sSINGLE_FILE -sMODULARIZE -sEXPORT_NAME=createMiniCross -sENVIRONMENT=web \
	-sALLOW_MEMORY_GROWTH -sSTACK_SIZE=1MB -sFILESYSTEM=0 \
	-sEXPORTED_FUNCTIONS=_malloc,_free,_translate,_translate_mobile,_translation_error,_translation_manifest \
	-sEXPORTED_RUNTIME_METHODS=HEAPU8,UTF8ToString -o "$build/cross.js"
# Licensing: SPIRV-Cross, WGSL backend and headers used here under the MIT option.
{
	echo '/*! SPIRV-Cross WGSL (Ludicon/spirv-cross-wgsl ' "$rev" ')'
	grep -hiE '^( \* |// )Copyright' "$build"/{spirv_{cfg,cross,cross_parsed_ir,cross_containers,cross_error_handling,common,glsl,parser,wgsl}.hpp,spirv_{cross,cross_parsed_ir,parser,cfg,glsl,wgsl}.cpp,spirv.hpp,GLSL.std.450.h,NonSemanticShaderDebugInfo100.h} | sort -u
	tail -n+2 "$build/LICENSES/MIT.txt"
	echo '*/'
	cat "$build/cross.js" "$here/sidecar.js" "$here/spatial.js"
} > "$out"
