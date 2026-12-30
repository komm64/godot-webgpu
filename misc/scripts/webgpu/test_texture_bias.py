#!/usr/bin/env python3
"""Offline check of the texture mipmap bias in spatial shaders. No GPU or engine build.

It compiles the call generator of ShaderCompiler and each renderer's settings, cut out of the
sources, with small stand-ins for the engine types. The generated calls go through the C preprocessor
together with the real scene template of each stage. The result then runs against a model of
the samplers: Vulkan samplers have the bias, WebGPU samplers do not.

Needs a C++20 compiler: $CXX, g++, clang++ or Visual Studio. `--root` checks another tree.
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
RENDERERS = {
    "forward_clustered": "RenderForwardClustered",
    "forward_mobile": "RenderForwardMobile",
}
BIAS = -1.5

# name: (first call argument, function, more arguments, LOD bias of the call itself)
# The first argument names a texture in GENERATOR_MAIN.
MIPPED = {
    "default_filter": ("tex_default", "texture", ["uv"], 0),
    "nearest_mipmap": ("tex_nearest_mipmap", "texture", ["uv"], 0),
    "linear_mipmap": ("tex_linear_mipmap", "texture", ["uv"], 0),
    "nearest_aniso": ("tex_nearest_aniso", "texture", ["uv"], 0),
    "linear_aniso": ("tex_linear_aniso", "texture", ["uv"], 0),
    "array_2d": ("tex_2d_array", "texture", ["uv"], 0),
    "volume": ("tex_3d", "texture", ["uv"], 0),
    "cube": ("tex_cube", "texture", ["uv"], 0),
    "cube_array": ("tex_cube_array", "texture", ["uv"], 0),
    "uniform_array": ("tex_list[]", "texture", ["uv"], 0),
    "argument": ("arg_mipmap", "texture", ["uv"], 0),
    "own_bias": ("tex_default", "texture", ["uv", "0.5"], 0.5),
    "own_bias_low_precedence": ("tex_default", "texture", ["uv", "yes ? 0.25 : 4.0"], 0.25),
}
UNCHANGED = {
    "nearest": ("tex_nearest", "texture", ["uv"]),
    "linear": ("tex_linear", "texture", ["uv"]),
    "linear_own_bias": ("tex_linear", "texture", ["uv", "0.5"]),
    "argument_linear": ("arg_linear", "texture", ["uv"]),
    "argument_screen": ("arg_screen", "texture", ["uv"]),
    "integer": ("tex_int", "texture", ["uv"]),
    "external": ("tex_external", "texture", ["uv"]),
    "screen": ("tex_screen", "texture", ["uv"]),
    "depth": ("tex_depth", "texture", ["uv"]),
    "normal_roughness": ("tex_normal_roughness", "texture", ["uv"]),
    "custom_sampler": ("CUSTOM", "texture", ["uv"]),
    "lod": ("tex_default", "textureLod", ["uv", "2.0"]),
    "grad": ("tex_default", "textureGrad", ["uv", "uv", "uv"]),
    "proj": ("tex_default", "textureProj", ["uv"]),
}

GENERATOR_TYPES = r"""
#include <cstdio>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>
struct String : std::string {
	using std::string::string;
	String() {}
	String(const std::string &s) : std::string(s) {}
	String replace(const String &a, const String &b) const {
		std::string s = *this;
		for (size_t p = 0; (p = s.find(a, p)) != npos; p += b.size()) { s.std::string::replace(p, a.size(), b); }
		return s;
	}
	bool begins_with(const String &p) const { return rfind(p, 0) == 0; }
};
typedef String StringName;
template <class K, class V> struct HashMap {
	std::map<K, V> m;
	bool has(const K &k) const { return m.count(k); }
	V &operator[](const K &k) { return m[k]; }
	const V &operator[](const K &k) const { return m.at(k); }
};
template <class T> struct HashSet {
	std::set<T> s;
	bool has(const T &k) const { return s.count(k); }
	void insert(const T &k) { s.insert(k); }
};
template <class T> struct Vector : std::vector<T> {
	int size() const { return int(std::vector<T>::size()); }
};
#define SNAME(m) StringName(m)
#define ERR_FAIL_COND_V(c, v) if (c) { return v; }
#define ERR_CONTINUE(c) if (c) { continue; }
struct RS {
	static RS *get_singleton() { static RS rs; return &rs; }
	bool is_low_end() { return false; }
};
struct ShaderLanguage {
@ENUMS@
	enum Operator { OP_CALL, OP_STRUCT, OP_CONSTRUCT, OP_INDEX };
	enum ArgumentQualifier { ARGUMENT_QUALIFIER_IN, ARGUMENT_QUALIFIER_OUT, ARGUMENT_QUALIFIER_INOUT };
	struct Node {
		enum Type { NODE_TYPE_VARIABLE, NODE_TYPE_ARRAY, NODE_TYPE_MEMBER, NODE_TYPE_OPERATOR, NODE_TYPE_CONSTANT };
		Type type;
		DataType datatype = TYPE_VOID;
		StringName name;
		DataType get_datatype() const { return datatype; }
		Node(Type t, const String &n = "", DataType d = TYPE_VOID) : type(t), datatype(d), name(n) {}
	};
	struct VariableNode : Node { StringName rname; using Node::Node; };
	struct ArrayNode : Node { using Node::Node; };
	struct MemberNode : Node { Node *owner = nullptr; using Node::Node; };
	struct OperatorNode : Node { Operator op = OP_CALL; Vector<Node *> arguments; using Node::Node; };
	struct FunctionNode;
	struct ShaderNode {
		struct Uniform {
			enum Hint { HINT_NONE, HINT_SCREEN_TEXTURE, HINT_DEPTH_TEXTURE, HINT_NORMAL_ROUGHNESS_TEXTURE };
			Hint hint = HINT_NONE;
			TextureFilter filter = FILTER_DEFAULT;
			TextureRepeat repeat = REPEAT_DEFAULT;
		};
		struct Function { StringName name; FunctionNode *function; };
		HashMap<StringName, Uniform> uniforms;
		Vector<Function> vfunctions;
	};
	struct FunctionNode {
		struct Argument {
			ArgumentQualifier qualifier = ARGUMENT_QUALIFIER_IN;
			StringName name;
			bool tex_argument_check = false;
			TextureFilter tex_argument_filter = FILTER_DEFAULT;
			TextureRepeat tex_argument_repeat = REPEAT_DEFAULT;
			bool tex_builtin_check = false;
			StringName tex_builtin;
			ShaderNode::Uniform::Hint tex_hint = ShaderNode::Uniform::HINT_NONE;
		};
		Vector<Argument> arguments;
	};
	static bool is_builtin_func_out_parameter(const String &, int) { return false; }
	static String get_datatype_name(DataType t) {
		switch (t) {
			case TYPE_SAMPLER2D: return "sampler2D";
			case TYPE_ISAMPLER2D: return "isampler2D";
			case TYPE_SAMPLER2DARRAY: return "sampler2DArray";
			case TYPE_SAMPLER3D: return "sampler3D";
			case TYPE_SAMPLERCUBE: return "samplerCube";
			case TYPE_SAMPLERCUBEARRAY: return "samplerCubeArray";
			case TYPE_SAMPLEREXT: return "samplerExternalOES";
			default: return "unknown";
		}
	}
};
typedef ShaderLanguage SL;
struct RenderForwardClustered { enum { MATERIAL_UNIFORM_SET = 3 }; };
struct RenderForwardMobile { enum { MATERIAL_UNIFORM_SET = 3 }; };
struct ShaderCompiler {
	struct GeneratedCode {};
	struct IdentifierActions { HashMap<StringName, bool *> usage_flag_pointers, write_flag_pointers; };
@ACTIONS@
	DefaultIdentifierActions actions;
	SL::ShaderNode *shader = nullptr;
	SL::FunctionNode *function = nullptr;
	HashSet<StringName> internal_functions, texture_functions, used_flag_pointers;
	void initialize(const DefaultIdentifierActions &a) { actions = a; }
	static String _mkid(const String &s) { return "m_" + s; }
	String _get_sampler_name(SL::TextureFilter p_filter, SL::TextureRepeat p_repeat);
	String _dump_node_code(const SL::Node *p_node, int p_level, GeneratedCode &r_gen_code, IdentifierActions &p_actions, const DefaultIdentifierActions &p_default_actions, bool p_assigning) {
		if (p_node->type == SL::Node::NODE_TYPE_CONSTANT) { return p_node->name; }
		if (p_node->type == SL::Node::NODE_TYPE_ARRAY) { return _mkid(p_node->name) + "[1]"; }
		if (p_node->type != SL::Node::NODE_TYPE_OPERATOR) { return _mkid(p_node->name); }
		const SL::OperatorNode *onode = static_cast<const SL::OperatorNode *>(p_node);
		String code;
		switch (onode->op) {
@CALL@
			default: break;
		}
		return code;
	}
};
@SAMPLER_NAME@
"""

GENERATOR_MAIN = r"""
static ShaderCompiler compiler;
static SL::ShaderNode shader;
static SL::FunctionNode function;
static std::map<std::string, SL::DataType> types;

static void uniform(const char *name, SL::DataType type, SL::TextureFilter filter = SL::FILTER_DEFAULT, SL::ShaderNode::Uniform::Hint hint = SL::ShaderNode::Uniform::HINT_NONE) {
	types[name] = type;
	SL::ShaderNode::Uniform u;
	u.filter = filter;
	u.hint = hint;
	shader.uniforms[name] = u;
}
static void argument(const char *name, SL::TextureFilter filter, SL::ShaderNode::Uniform::Hint hint = SL::ShaderNode::Uniform::HINT_NONE) {
	types[name] = SL::TYPE_SAMPLER2D;
	SL::FunctionNode::Argument a;
	a.name = name;
	a.tex_argument_check = true;
	a.tex_argument_filter = filter;
	a.tex_hint = hint;
	function.arguments.push_back(a);
}
static void call(const char *id, const char *fn, std::string tex, std::vector<const char *> args) {
	const bool array = tex.back() == ']';
	if (array) { tex.resize(tex.size() - 2); }
	SL::VariableNode name(SL::Node::NODE_TYPE_VARIABLE, fn);
	SL::ArrayNode anode(SL::Node::NODE_TYPE_ARRAY, tex, types[tex]);
	SL::VariableNode vnode(SL::Node::NODE_TYPE_VARIABLE, tex, types[tex]);
	SL::OperatorNode op(SL::Node::NODE_TYPE_OPERATOR);
	op.arguments.push_back(&name);
	if (array) { op.arguments.push_back(&anode); } else { op.arguments.push_back(&vnode); }
	std::vector<SL::Node> nodes;
	for (const char *a : args) { nodes.emplace_back(SL::Node::NODE_TYPE_CONSTANT, a); }
	for (SL::Node &n : nodes) { op.arguments.push_back(&n); }
	ShaderCompiler::GeneratedCode gen;
	ShaderCompiler::IdentifierActions ia;
	printf("%s\t%s\n", id, compiler._dump_node_code(&op, 0, gen, ia, compiler.actions, false).c_str());
}
int main() {
	{
		ShaderCompiler::DefaultIdentifierActions actions;
@SETTINGS@
	}
	compiler.actions.custom_samplers["CUSTOM"] = "SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP";
	compiler.shader = &shader;
	compiler.function = &function;
	for (const char *f : { "texture", "textureLod", "textureGrad", "textureProj" }) {
		compiler.internal_functions.insert(f);
		compiler.texture_functions.insert(f);
	}
	types["CUSTOM"] = SL::TYPE_SAMPLER2D;
	uniform("tex_default", SL::TYPE_SAMPLER2D);
	uniform("tex_nearest", SL::TYPE_SAMPLER2D, SL::FILTER_NEAREST);
	uniform("tex_linear", SL::TYPE_SAMPLER2D, SL::FILTER_LINEAR);
	uniform("tex_nearest_mipmap", SL::TYPE_SAMPLER2D, SL::FILTER_NEAREST_MIPMAP);
	uniform("tex_linear_mipmap", SL::TYPE_SAMPLER2D, SL::FILTER_LINEAR_MIPMAP);
	uniform("tex_nearest_aniso", SL::TYPE_SAMPLER2D, SL::FILTER_NEAREST_MIPMAP_ANISOTROPIC);
	uniform("tex_linear_aniso", SL::TYPE_SAMPLER2D, SL::FILTER_LINEAR_MIPMAP_ANISOTROPIC);
	uniform("tex_2d_array", SL::TYPE_SAMPLER2DARRAY);
	uniform("tex_3d", SL::TYPE_SAMPLER3D);
	uniform("tex_cube", SL::TYPE_SAMPLERCUBE);
	uniform("tex_cube_array", SL::TYPE_SAMPLERCUBEARRAY);
	uniform("tex_list", SL::TYPE_SAMPLER2D);
	uniform("tex_int", SL::TYPE_ISAMPLER2D);
	uniform("tex_external", SL::TYPE_SAMPLEREXT);
	uniform("tex_screen", SL::TYPE_SAMPLER2D, SL::FILTER_LINEAR_MIPMAP, SL::ShaderNode::Uniform::HINT_SCREEN_TEXTURE);
	uniform("tex_depth", SL::TYPE_SAMPLER2D, SL::FILTER_LINEAR_MIPMAP, SL::ShaderNode::Uniform::HINT_DEPTH_TEXTURE);
	uniform("tex_normal_roughness", SL::TYPE_SAMPLER2D, SL::FILTER_LINEAR_MIPMAP, SL::ShaderNode::Uniform::HINT_NORMAL_ROUGHNESS_TEXTURE);
	argument("arg_mipmap", SL::FILTER_DEFAULT);
	argument("arg_linear", SL::FILTER_LINEAR);
	argument("arg_screen", SL::FILTER_LINEAR_MIPMAP, SL::ShaderNode::Uniform::HINT_SCREEN_TEXTURE);
@CALLS@
}
"""

# Runs the preprocessed calls. Implicit calls without a bias argument have passed_bias 0.
MODEL = r"""
#include <cstdio>
struct Vec { Vec(float = 0) {} };
typedef Vec vec3;
struct vec4 { vec4(Vec, float) {} };
struct Texture { Texture operator[](int) const { return *this; } };
struct Sampler { bool mipmaps; };
struct Combined { Sampler s; Combined(Texture, Sampler p) : s(p) {} };
typedef Combined sampler2D, isampler2D, sampler2DArray, sampler3D, samplerCube, samplerCubeArray, multiviewSampler;
#define samplerExternalOES sampler2D
struct Result { float sampler_bias; float passed_bias; int arguments; };
static float sampler_bias(const Combined &c) { return c.s.mipmaps ? SAMPLER_BIAS : 0.0f; }
static Result texture(Combined c, Vec) { return { sampler_bias(c), 0, 2 }; }
#ifdef FRAGMENT
static Result texture(Combined c, Vec, float b) { return { sampler_bias(c), b, 3 }; }
#endif
static Result textureLod(Combined c, Vec, float) { return { sampler_bias(c), 0, 3 }; }
static Result textureGrad(Combined c, Vec, Vec, Vec) { return { sampler_bias(c), 0, 4 }; }
static Result textureProj(Combined c, Vec) { return { sampler_bias(c), 0, 2 }; }
static Vec multiview_uv(Vec v) { return v; }
static Result normal_roughness_compatibility(Result r) { return r; }
static float sc_luminance_multiplier() { return 1; }
static Result operator*(Result r, vec4) { return r; }
struct UV : Vec { Vec xy; } uv;
bool yes = true;
struct { struct { float texture_mipmap_bias = UNIFORM_BIAS; } data; } scene_data_block;
@DECLARATIONS@
int main() {
	Result r;
@CALLS@
}
"""


def between(text: str, start: str, end: str) -> str:
    first = text.index(start)
    return text[first : text.index(end, first)]


class Compiler:
    def __init__(self) -> None:
        self.env = None
        self.cxx = os.environ.get("CXX") or shutil.which("g++") or shutil.which("clang++") or shutil.which("cl")
        if not self.cxx and os.name == "nt":
            self._find_visual_studio()
        if not self.cxx:
            raise SystemExit("No C++ compiler found. Set CXX.")
        self.msvc = Path(self.cxx).stem.lower() == "cl"

    def _find_visual_studio(self) -> None:
        installer = Path(os.environ.get("ProgramFiles(x86)", "")) / "Microsoft Visual Studio/Installer/vswhere.exe"
        if not installer.exists():
            return
        query = [str(installer), "-latest", "-products", "*", "-property", "installationPath"]
        path = subprocess.run(query, capture_output=True, text=True).stdout.strip()
        vcvars = Path(path) / "VC/Auxiliary/Build/vcvars64.bat"
        if not path or not vcvars.exists():
            return
        output = subprocess.run(f'"{vcvars}" >nul && set', shell=True, capture_output=True, text=True).stdout
        self.env = dict(line.split("=", 1) for line in output.splitlines() if "=" in line)
        search = next((v for k, v in self.env.items() if k.upper() == "PATH"), "")
        self.cxx = shutil.which("cl", path=search)

    def _run(self, command: list[str], cwd: Path) -> str:
        result = subprocess.run(command, cwd=cwd, env=self.env, capture_output=True, text=True, timeout=120)
        if result.returncode:
            raise AssertionError((result.stdout + result.stderr)[-4000:])
        return result.stdout

    def run(self, source: str, cwd: Path) -> str:
        (cwd / "test.cpp").write_text(source, encoding="utf-8")
        exe = cwd / "test.exe"
        if self.msvc:
            command = [self.cxx, "/nologo", "/std:c++20", "/EHsc", "/utf-8", "test.cpp", f"/Fe:{exe}"]
        else:
            command = [self.cxx, "-std=c++20", "test.cpp", "-o", str(exe)]
        self._run(command, cwd)
        return self._run([str(exe)], cwd)

    def preprocess(self, source: str, cwd: Path) -> str:
        (cwd / "stage.cpp").write_text(source, encoding="utf-8")
        flags = ["/nologo", "/EP", "/utf-8"] if self.msvc else ["-E", "-P"]
        return self._run([self.cxx, *flags, "stage.cpp"], cwd)


class Sources:
    def __init__(self, root: Path) -> None:
        self.rendering = root / "servers/rendering"
        self.shaders = self.rendering / "renderer_rd/shaders"

    def _read(self, path: str) -> str:
        return (self.rendering / path).read_text(encoding="utf-8")

    def generator(self, renderer: str) -> str:
        """ShaderCompiler's code for calls, set up like `renderer`, printing all test calls."""
        language = self._read("shader_language.h")
        compiler = self._read("shader_compiler.cpp")
        settings = self._read(f"renderer_rd/{renderer}/scene_shader_{renderer}.cpp")
        enums = "".join(
            between(language, f"\tenum {name} {{", "};") + "};\n"
            for name in ("DataType", "TextureFilter", "TextureRepeat")
        )
        calls = ""
        for name, case in {**MIPPED, **UNCHANGED}.items():
            arguments = ", ".join(f'"{a}"' for a in case[2])
            calls += f'\tcall("{name}", "{case[1]}", "{case[0]}", {{ {arguments} }});\n'
        parts = {
            "ENUMS": enums,
            "ACTIONS": between(self._read("shader_compiler.h"), "\tstruct DefaultIdentifierActions {", "\nprivate:"),
            "CALL": between(compiler, "\t\t\t\tcase SL::OP_CALL:", "\t\t\t\tcase SL::OP_INDEX:"),
            "SAMPLER_NAME": between(
                compiler, "String ShaderCompiler::_get_sampler_name(", "void ShaderCompiler::_dump_function_deps"
            ),
            "SETTINGS": between(settings, "\t\tactions.base_texture_binding_index", "\n\t}"),
            "CALLS": calls,
        }
        source = GENERATOR_TYPES + GENERATOR_MAIN
        for name, text in parts.items():
            source = source.replace(f"@{name}@", text)
        return source

    def stage(self, renderer: str, stage: str) -> str:
        """The scene template up to where the code of the material goes."""
        path = self.shaders / renderer / f"scene_{renderer}.glsl"
        text = path.read_text(encoding="utf-8").split(f"#[{stage}]\n")[1].split("#GLOBALS\n")[0]
        return self._flatten(text, path.parent)

    def _flatten(self, text: str, folder: Path) -> str:
        lines = []
        for line in text.splitlines():
            include = re.match(r'\s*#include "(.+)"', line)
            if include:
                path = folder / include[1]
                lines.append(self._flatten(path.read_text(encoding="utf-8"), path.parent))
            elif not re.match(r"\s*#\s*(version|extension|VERSION_DEFINES|MATERIAL_UNIFORMS|CODE)\b", line):
                lines.append(line)
        return "\n".join(lines)


class TextureBiasTest(unittest.TestCase):
    root = ROOT
    maxDiff = None

    @classmethod
    def setUpClass(cls) -> None:
        cls.folder = tempfile.TemporaryDirectory()
        cls.cwd = Path(cls.folder.name)
        cls.compiler = Compiler()
        cls.sources = Sources(cls.root)
        cls.calls = {}
        for renderer in RENDERERS:
            output = cls.compiler.run(cls.sources.generator(renderer), cls.cwd)
            cls.calls[renderer] = dict(line.split("\t", 1) for line in output.splitlines())

    @classmethod
    def tearDownClass(cls) -> None:
        cls.folder.cleanup()

    def sample(self, renderer: str, stage: str, driver: str, names: list[str], uniform: float = BIAS) -> dict:
        """{name: (bias of the sampler, bias passed to the call, number of arguments)}"""
        source = f"#define RENDER_DRIVER_{driver}\n" + self.sources.stage(renderer, stage)
        source += "\n@@CALLS@@\n" + "".join(f"@@{n}@@ {self.calls[renderer][n]}\n" for n in names)
        expanded = self.compiler.preprocess(source, self.cwd).split("@@CALLS@@")[1]
        pieces = re.split(r"@@(\w+)@@", expanded)
        bodies = dict(zip(pieces[1::2], (p.strip() for p in pieces[2::2])))
        self.assertEqual(list(bodies), names)

        text = "\n".join(bodies.values())
        declarations = "".join(f"Texture {t};\n" for t in sorted(set(re.findall(r"\bm_\w+", text))))
        for sampler in sorted(set(re.findall(r"\bSAMPLER_\w+", text))):
            declarations += f"Sampler {sampler}{{ {str('WITH_MIPMAPS' in sampler).lower()} }};\n"
        prints = "".join(
            f'\tr = {body};\n\tprintf("{name} %g %g %d\\n", r.sampler_bias, r.passed_bias, r.arguments);\n'
            for name, body in bodies.items()
        )
        defines = f"#define UNIFORM_BIAS {uniform}f\n#define SAMPLER_BIAS {0.0 if driver == 'WEBGPU' else uniform}f\n"
        defines += "#define FRAGMENT\n" if stage == "fragment" else ""
        model = defines + MODEL.replace("@DECLARATIONS@", declarations).replace("@CALLS@", prints)
        rows = (line.split() for line in self.compiler.run(model, self.cwd).splitlines())
        return {name: (float(a), float(b), int(count)) for name, a, b, count in rows}

    def test_webgpu_material_calls_get_the_bias(self) -> None:
        for renderer in RENDERERS:
            for uniform in (BIAS, 0.0):
                with self.subTest(renderer=renderer, bias=uniform):
                    result = self.sample(renderer, "fragment", "WEBGPU", list(MIPPED), uniform)
                    total = {name: row[0] + row[1] for name, row in result.items()}
                    self.assertEqual(total, {name: uniform + case[3] for name, case in MIPPED.items()})

    def test_other_drivers_do_not_add_it_twice(self) -> None:
        for renderer in RENDERERS:
            with self.subTest(renderer=renderer):
                result = self.sample(renderer, "fragment", "VULKAN", list(MIPPED))
                expected = {name: (BIAS, case[3], 1 + len(case[2])) for name, case in MIPPED.items()}
                self.assertEqual(result, expected)

    def test_other_calls_stay_as_written(self) -> None:
        for renderer in RENDERERS:
            for driver in ("WEBGPU", "VULKAN"):
                with self.subTest(renderer=renderer, driver=driver):
                    result = self.sample(renderer, "fragment", driver, list(UNCHANGED))
                    passed = {name: row[1:] for name, row in result.items()}
                    expected = {name: (0.0, 1 + len(case[2])) for name, case in UNCHANGED.items()}
                    expected["linear_own_bias"] = (0.5, 3)
                    self.assertEqual(passed, expected)

    def test_vertex_stage_passes_no_bias(self) -> None:
        # Functions of a material are shared by both stages. A bias does not compile in this one.
        names = [name for name, case in MIPPED.items() if len(case[2]) == 1]
        for renderer in RENDERERS:
            for driver in ("WEBGPU", "VULKAN"):
                with self.subTest(renderer=renderer, driver=driver):
                    result = self.sample(renderer, "vertex", driver, names)
                    self.assertEqual({row[1:] for row in result.values()}, {(0.0, 2)})


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--root", type=Path, default=ROOT, help="source tree to check")
    options, rest = parser.parse_known_args()
    TextureBiasTest.root = options.root.resolve()
    unittest.main(argv=[parser.prog, *rest])
