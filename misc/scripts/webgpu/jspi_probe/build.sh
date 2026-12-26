#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
OUT="${OUT:-./out}"
mkdir -p "$OUT"

emcc "$SCRIPT_DIR/side.cpp" \
  -O2 \
  -fno-exceptions \
  -sSIDE_MODULE=1 \
  -sJSPI=1 \
  -o "$OUT/side.so"

emcc "$SCRIPT_DIR/main.cpp" \
  -O2 \
  -fno-exceptions \
  -sMAIN_MODULE=1 \
  -sJSPI=1 \
  -sJSPI_EXPORTS=probe_frame \
  --preload-file "$OUT/side.so@side.so" \
  -o "$OUT/probe.html"
