#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build the optional browser particle SPIR-V normalizer from the pinned .17 sources."""
import argparse
import ast
import concurrent.futures
import os
from pathlib import Path
import re
import subprocess
import tempfile

PIN = "254ee83f69dcc26d5614478a10261a34c16d09bb"
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("reference", type=Path, help="local public godot-webgpu checkout fixed at release .17")
parser.add_argument("output", type=Path, help="output optional browser script")
parser.add_argument("--jobs", type=int, default=3)
args = parser.parse_args()
if not 1 <= args.jobs <= 16:
    parser.error("jobs must be 1–16")
source = args.reference.resolve()
here = Path(__file__).resolve().parent
checkout = ["git", "-C", str(source)]
paths = ["drivers/webgpu/SCsub", "thirdparty/spirv-tools", "thirdparty/spirv-headers"]
if subprocess.check_output([*checkout, "rev-parse", "HEAD"], text=True).strip() != PIN:
    parser.error(f"reference must be the checked-out .17 commit {PIN}")
subprocess.run([*checkout, "diff", "--exit-code", "HEAD", "--", *paths], check=True)

compiler = os.environ.get("CXX", "em++")
tools = source / "thirdparty/spirv-tools"
headers = source / "thirdparty/spirv-headers"
flags = [
    "-std=c++17", "-Os", "-DNDEBUG",
    *["-I" + str(p) for p in (tools, tools / "include", tools / "generated", headers / "include", headers / "include/spirv/unified1")],
]
data = (source / paths[0]).read_text()
# Parse the pinned file's literal source list without running its build code.
match = re.search(r"spirv_tools_sources\s*=\s*(\[.*?\n\])", data, re.S)
if match is None:
    parser.error("cannot find the pinned SPIRV-Tools source list")
files = [tools / n for n in ast.literal_eval(match.group(1))]
files.append(here / "lower_particles.cpp")

with tempfile.TemporaryDirectory() as work:
    build = Path(work)

    def compile_file(item):
        i, path = item
        out = build / f"{i}.o"
        subprocess.run([compiler, *flags, "-c", str(path), "-o", str(out)], check=True)
        return str(out)

    with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:
        objects = list(pool.map(compile_file, enumerate(files)))
    module = build / "optimizer.js"
    subprocess.run([
        compiler, "-Os", *objects, "-sSINGLE_FILE", "-sMODULARIZE",
        "-sEXPORT_NAME=createMiniParticleLowerer", "-sENVIRONMENT=web", "-sALLOW_MEMORY_GROWTH", "-sSTACK_SIZE=1MB",
        "-sFILESYSTEM=0", "-sEXPORTED_FUNCTIONS=_malloc,_free,_lower_particle_descriptors,_lowering_result,_lowering_error",
        "-sEXPORTED_RUNTIME_METHODS=HEAPU8,UTF8ToString", "-o", str(module),
    ], check=True)
    # Preserve the two vendored upstream notices in the emitted JS bundle.
    notices = ["/*! Khronos SPIRV-Tools and SPIRV-Headers, vendored reference " + PIN]
    notices += [(tree / "LICENSE").read_text() for tree in (tools, headers)]
    args.output.write_text("\n".join(notices).replace("*/", "* /") + "\n*/\n" + module.read_text())
