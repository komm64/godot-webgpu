#!/usr/bin/env bash
# Build spirv_cross_convert_cli — native host tool for build-time SPIR-V → WGSL conversion.
#
# Usage:
#   ./drivers/webgpu/wgsl_cli/build.sh          # Build with auto-detected parallelism
#   ./drivers/webgpu/wgsl_cli/build.sh --clean   # Remove build artifacts and rebuild
#
# Output: bin/spirv_cross_convert_cli
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../../.." && pwd)"
cd "$REPO_ROOT"

# Directories.
SPIRV_TOOLS_DIR="thirdparty/spirv-tools"
SPIRV_HEADERS_DIR="thirdparty/spirv-headers"
SPIRV_CROSS_WGSL_DIR="thirdparty/spirv-cross-wgsl"
BUILD_DIR="drivers/webgpu/wgsl_cli/.build"
SHIM_DIR="drivers/webgpu/wgsl_cli"
CLI_DIR="$BUILD_DIR/cli"
CLI_NAME="spirv_cross_convert_cli"

JOBS=$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)
CXX="${CXX:-c++}"

# Parse args.
CLEAN=false
for arg in "$@"; do
    [[ "$arg" == "--clean" ]] && CLEAN=true
done

if [[ "$CLEAN" == true ]]; then
    echo "Cleaning build artifacts..."
    rm -rf "$BUILD_DIR"
fi

mkdir -p "$BUILD_DIR/spirv_tools" "$BUILD_DIR/spirv_cross_wgsl" "$CLI_DIR"

# Common flags.
WARNINGS="-w"  # Suppress warnings from thirdparty code.
COMMON_FLAGS="-O2 $WARNINGS"

# Include paths for SPIRV-Tools.
SPIRV_TOOLS_INCLUDES=(
    -I"$SPIRV_TOOLS_DIR"
    -I"$SPIRV_TOOLS_DIR/source/"
    -I"$SPIRV_TOOLS_DIR/include/"
    -I"$SPIRV_TOOLS_DIR/generated/"
    -I"$SPIRV_HEADERS_DIR/include/"
    -I"$SPIRV_HEADERS_DIR/include/spirv/unified1/"
)

# ─────────────────────────────────────────────────────────────────────────────
# Compile function: skip if .o is newer than source.
# ─────────────────────────────────────────────────────────────────────────────
compile_one() {
    local src="$1"
    local obj="$2"
    local std="$3"
    shift 3
    local flags=("$@")

    if [[ -f "$obj" && "$obj" -nt "$src" ]]; then
        return 0
    fi

    mkdir -p "$(dirname "$obj")"
    $CXX -c "$src" -o "$obj" -std="$std" $COMMON_FLAGS "${flags[@]}"
}

# ─────────────────────────────────────────────────────────────────────────────
# 1. Compile SPIRV-Tools
# ─────────────────────────────────────────────────────────────────────────────
echo "[1/4] Compiling SPIRV-Tools..."

SPIRV_TOOLS_OBJS=()
# Collect all .cpp files from the SCsub list (everything under source/).
while IFS= read -r src; do
    objname="${src#$SPIRV_TOOLS_DIR/}"
    objname="${objname%.cpp}.o"
    obj="$BUILD_DIR/spirv_tools/$objname"
    SPIRV_TOOLS_OBJS+=("$obj")
    # Run in parallel via background jobs.
    compile_one "$src" "$obj" "c++17" "${SPIRV_TOOLS_INCLUDES[@]}" &
    # Limit parallelism.
    if (( $(jobs -r | wc -l) >= JOBS )); then
        wait -n 2>/dev/null || true
    fi
done < <(find "$SPIRV_TOOLS_DIR/source" -name '*.cpp' -not -name '*test*' -not -name '*_test.cpp' -not -path '*/test/*' | sort)
wait

echo "  ${#SPIRV_TOOLS_OBJS[@]} objects"

# ─────────────────────────────────────────────────────────────────────────────
# 2. Compile spirv-cross-wgsl
# ─────────────────────────────────────────────────────────────────────────────
echo "[2/4] Compiling spirv-cross-wgsl..."

SPIRV_CROSS_OBJS=()
for src in "$SPIRV_CROSS_WGSL_DIR"/*.cpp; do
    obj="$BUILD_DIR/spirv_cross_wgsl/$(basename "${src%.cpp}").o"
    SPIRV_CROSS_OBJS+=("$obj")
    compile_one "$src" "$obj" "c++17" -fexceptions -DSPIRV_CROSS_NAMESPACE_OVERRIDE=spirv_cross_wgsl &
    if (( $(jobs -r | wc -l) >= JOBS )); then
        wait -n 2>/dev/null || true
    fi
done
wait

echo "  ${#SPIRV_CROSS_OBJS[@]} objects"

# ─────────────────────────────────────────────────────────────────────────────
# 3. Compile CLI sources (spirv_preprocess.cpp + spirv_cross_wgsl_wrapper.cpp + main.cpp)
# ─────────────────────────────────────────────────────────────────────────────
echo "[3/4] Compiling CLI sources..."

# spirv_preprocess.cpp — compiled with shim include path (before repo root so
# the shim core/templates/ is found instead of Godot's).
compile_one "drivers/webgpu/spirv_preprocess.cpp" \
    "$CLI_DIR/spirv_preprocess.o" \
    "c++17" \
    -I"$SHIM_DIR" \
    "${SPIRV_TOOLS_INCLUDES[@]}" &

# spirv_cross_wgsl_wrapper.cpp — C++17 with exceptions and the namespace override.
compile_one "drivers/webgpu/spirv_cross_wgsl_wrapper.cpp" \
    "$CLI_DIR/spirv_cross_wgsl_wrapper.o" \
    "c++17" \
    -fexceptions -DSPIRV_CROSS_NAMESPACE_OVERRIDE=spirv_cross_wgsl \
    -I"." -I"drivers/webgpu/" &

compile_one "drivers/webgpu/wgsl_cli/main.cpp" \
    "$CLI_DIR/main.o" \
    "c++17" \
    -I"$SHIM_DIR" \
    -I"drivers/webgpu/" \
    "${SPIRV_TOOLS_INCLUDES[@]}" &

wait

# ─────────────────────────────────────────────────────────────────────────────
# 4. Link
# ─────────────────────────────────────────────────────────────────────────────
echo "[4/4] Linking $CLI_NAME..."

# Filter to only .o files that were successfully compiled.
LINK_OBJS=("$CLI_DIR/main.o" "$CLI_DIR/spirv_preprocess.o" "$CLI_DIR/spirv_cross_wgsl_wrapper.o")
for obj in "${SPIRV_TOOLS_OBJS[@]}" "${SPIRV_CROSS_OBJS[@]}"; do
    [[ -f "$obj" ]] && LINK_OBJS+=("$obj")
done

echo "  Linking ${#LINK_OBJS[@]} objects..."

mkdir -p bin
$CXX -o "bin/$CLI_NAME" "${LINK_OBJS[@]}" -O2

echo ""
echo "Built: bin/$CLI_NAME ($(du -h "bin/$CLI_NAME" | cut -f1))"
