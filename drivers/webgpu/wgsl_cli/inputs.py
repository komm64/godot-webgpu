"""Content keys for the native translator. Invoked from the repository root."""

import hashlib
from pathlib import Path
import shlex
import shutil
import subprocess
import sys


def tool_identity(command):
    argv = shlex.split(command)
    path = shutil.which(argv[0])
    if not path:
        return (command, "missing")
    return (command, path, subprocess.check_output([*argv, "--version"]), hashlib.sha256(Path(path).read_bytes()).hexdigest())


def key(tool, *inputs):
    digest = hashlib.sha256(repr(tool).encode())
    for name in ("drivers/webgpu/wgsl_cli/build.sh", __file__, *inputs):
        root = Path(name)
        for path in sorted(root.rglob("*")) if root.is_dir() else (root,):
            if path.is_file() and path.suffix in {".cpp", ".h", ".hpp", ".inc", ".inl", ".py", ".sh"}:
                digest.update(str(path).encode())
                digest.update(hashlib.sha256(path.read_bytes()).digest())
    return digest.hexdigest()


if __name__ == "__main__":
    compiler = tool_identity(sys.argv[1])
    tools = key(compiler, "thirdparty/spirv-tools", "thirdparty/spirv-headers")
    cross = key(compiler, "thirdparty/spirv-cross-wgsl")
    cli = key(
        (tools, cross),
        "drivers/webgpu/wgsl_cli/core",
        "drivers/webgpu/wgsl_cli/main.cpp",
        "drivers/webgpu/spirv_preprocess.cpp",
        "drivers/webgpu/spirv_preprocess.h",
        "drivers/webgpu/spirv_cross_wgsl_wrapper.cpp",
        "drivers/webgpu/spirv_cross_wgsl_wrapper.h",
    )
    if len(sys.argv) > 2:
        # The SCons target depends on glslang too, but the host tool does not.
        print(cli, hashlib.sha256(repr(tool_identity(shlex.quote(sys.argv[2]))).encode()).hexdigest())
    else:
        print(tools, cross, cli)
