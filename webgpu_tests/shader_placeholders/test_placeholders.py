"""Check who owns ShaderRD's placeholder RIDs; no GPU or engine build needed.

A disabled variant in an initially disabled group gets a placeholder. Enabling
the group later with a warm shader cache must not drop that RID without freeing
it (#101). The real ShaderRD methods run against a RenderingDevice that tracks
live RIDs.
"""

import os
from pathlib import Path
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
SHADER_RD = ROOT / "servers/rendering/renderer_rd/shader_rd.cpp"
MARKER = "// SHADER_RD_METHODS"
SIGNATURES = (
    "void ShaderRD::_initialize_version(",
    "void ShaderRD::_clear_version(",
    "void ShaderRD::_compile_variant(",
    "void ShaderRD::_load_variant_from_cache(",
    "void ShaderRD::_allocate_placeholders(",
    "void ShaderRD::_compile_version_start(",
    "void ShaderRD::_compile_version_end(",
    "void ShaderRD::_compile_ensure_finished(",
    "bool ShaderRD::version_is_valid(",
    "void ShaderRD::enable_group(",
)


def method(source, signature):
    start = source.index(signature)
    stop = source.index("\n}", start) + len("\n}")
    return source[start:stop]


class ShaderPlaceholderTests(unittest.TestCase):
    def test_every_placeholder_is_freed_once(self):
        source = SHADER_RD.read_text(encoding="utf-8")
        # Compile the complete methods, not copies of their logic.
        methods = "\n\n".join(method(source, signature) for signature in SIGNATURES)
        fixture = Path(__file__).with_name("fixture.cpp").read_text(encoding="utf-8")
        self.assertEqual(fixture.count(MARKER), 1)
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "test.cpp"
            exe = Path(tmp) / "test"
            src.write_text(fixture.replace(MARKER, methods), encoding="utf-8")
            subprocess.run([os.environ.get("CXX", "g++"), "-std=c++17", str(src), "-o", str(exe)], check=True, timeout=120)
            result = subprocess.run([str(exe)], check=False, timeout=30)
            self.assertEqual(result.returncode, 0, "see the FAIL lines above")


if __name__ == "__main__":
    unittest.main()
