# Vertex stream check

Draws meshes that use every vertex attribute, and compares each attribute with
the value the mesh was made with. A GPU with few vertex buffers (browsers allow
eight) makes `MeshStorage` share buffers between attributes, so a mistake there
shows up here and not in other renderers.

Run the project with a native RenderingDevice renderer, or export it with the
WebGPU template and run it in the browser. After four seconds the console shows
`Vertex stream check: passed`, or one line per attribute that is wrong or was
not drawn. Run it with both Forward+ and Mobile, because Forward+ reads more
attributes.

Each cell is one mesh with twelve bands, one per attribute. Green is correct,
red is a wrong value. The two "raw" cells in the lower row have normals but no
tangents, which only `RenderingServer.mesh_add_surface()` can make. WebGPU cannot
read them as they are stored, so `MeshStorage` adds tangents there.

- On the desktop the project quits by itself, with exit code 1 on a failure.
  `-- --save` also writes `user://vertex_streams.png`.
- `-- --motion`, or `index.html?motion` in the browser, shows the motion vectors
  instead and checks nothing. Compare the picture with a native renderer: only
  the skinned mesh moves.

The host-side regression probe for deferred vertex-buffer allocation failure runs with
`python3 webgpu_tests/vertex_streams/test_replay_binding.py` and a C++17 compiler.
It checks that an ignored bind leaves the same slot bound after a subpass restart,
while an explicit unbind still clears it.
