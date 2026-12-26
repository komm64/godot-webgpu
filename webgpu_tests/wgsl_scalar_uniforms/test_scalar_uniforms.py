"""Compile and run the actual vendored WGSL translator on scalar-layout SPIR-V fixtures."""

import argparse
import os
from pathlib import Path
import shlex
import subprocess
import tempfile


HERE = Path(__file__).resolve().parent
VENDOR = HERE.parents[1] / "thirdparty/spirv-cross-wgsl"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--dump-wgsl", type=Path, help="Save both compiled passes for external WGSL validation")
    args = parser.parse_args()
    if args.dump_wgsl:
        args.dump_wgsl.mkdir(parents=True, exist_ok=True)

    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "scalar_uniforms"
        compiler = shlex.split(os.environ.get("CXX", "c++"))
        sources = sorted(str(p) for p in VENDOR.glob("spirv_*.cpp"))
        subprocess.run(
            [*compiler, "-std=c++17", "-O0", "-I", str(VENDOR), str(HERE / "test_scalar_uniforms.cpp"), *sources, "-o", str(exe)],
            check=True,
        )
        cmd = [str(exe)]
        if args.dump_wgsl:
            cmd.append(str(args.dump_wgsl.resolve()))
        return subprocess.run(cmd, check=False).returncode


if __name__ == "__main__":
    raise SystemExit(main())
