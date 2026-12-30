# D24S8 without `depth32float-stencil8`


The script `check.py` compiles the driver methods of a source tree against a mock
(`fixture.cpp`) and runs them. It needs Python 3 and GCC or Clang (`CXX`), but
no GPU, browser or Emscripten.

```sh
python misc/scripts/webgpu/d24s8_fallback/check.py --tree path/to/godot
```

The first group of checks should pass with and without the patch, the second one
only with it. The exit code is 0 when everything passes.

The mock covers the driver only. It says nothing about what a browser accepts,
what the depth looks like, or how RenderingDevice reacts to a refusal.
