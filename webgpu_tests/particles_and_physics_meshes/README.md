# Particles and meshes check

Exercises GPU/CPU particles and per-frame dynamic meshes in the Forward+
renderer, verifying deterministic pixel positions and colours read back from
`ViewportTexture.get_image()` against expected values computed in GDScript:

- `particles_3d_process`: `start()` and `process()` writing `TRANSFORM`,
  `COLOR`, `CUSTOM`, and `VELOCITY`; `ACTIVE = false`; `RESTART_*` flags on
  normal emission and selective `emit_particle()`; `INDEX`, `NUMBER` across
  cycles, and `DELTA` with `fixed_fps`; a uniform updated at run time and a
  texture uniform read in the particles shader.
- `particle_amounts`: 1 particle, runtime `amount` change to 4, `amount_ratio`,
  `emitting = false`, `one_shot` with `restart()`, and 5000 particles in a
  100x50 grid.
- `draw_order_and_passes`: `DRAW_ORDER_INDEX` vs `DRAW_ORDER_VIEW_DEPTH` with
  alpha blending, two draw passes (`draw_pass_1` and `draw_pass_2`), and
  `TRANSFORM_ALIGN_Z_BILLBOARD`.
- `trails`: `RibbonTrailMesh` and `TubeTrailMesh` with `trail_enabled`,
  verifying pixels behind a moving particle are covered while ahead and gap
  areas stay empty.
- `sub_emitters`: `emit_subparticle()` from `process()` spawning child
  particles at the parent's positions, and `emit_particle()` from GDScript.
- `collision_and_attractors`: `GPUParticlesCollisionBox3D`,
  `GPUParticlesCollisionSphere3D`, and `GPUParticlesCollisionHeightField3D`
  stopping falling particles with none below (contrasted with an unblocked
  control), plus `GPUParticlesAttractorSphere3D` pulling a particle to its
  side.
- `process_material`: `ParticleProcessMaterial` with zero gravity, direction,
  zero spread, fixed velocity, linear `color_ramp`, and linear `scale_curve`
  checked at fixed simulation times.
- `particles_2d`: 2D `GPUParticles2D` with velocity, a 2x2 texture sheet
  (`CanvasItemMaterial` `particles_animation`), and `local_coords` on vs off
  when moving the node.
- `cpu_particles`: `CPUParticles2D` and `CPUParticles3D` with zero spread and
  fixed velocity at their expected positions.
- `meshes_every_frame`: `MultiMesh.buffer` rewritten each frame, `ArrayMesh`
  rebuilt each frame, `Skeleton3D` posed each frame, and a blend shape weight
  animated each frame over 30 frames, verifying chosen frames match the current
  state and not older ones.
- `many_skinned`: 40 skinned meshes with distinct 2-bone poses and unique
  instance colours in one viewport.
- `two_viewports`: the same `GPUParticles3D` and skinned `MeshInstance3D` in a
  shared `World3D`, rendered by two cameras in two `SubViewport`s in one frame.

Run the project with Vulkan (`--rendering-driver vulkan`), which is the
reference, or export it with the WebGPU template and run it in the browser.
Each check draws for several frames before reading back so async web readback
can settle, and prints `ok: <name>` or
`FAILED: <name>: <case>: got ... expected ...`, followed by
`Particles and meshes check: passed` or
`Particles and meshes check: FAILED (<names>)`.

Notes on coverage:
- `demo_sweep` runs this project with the Mobile renderer, on the web and in CI
  (it is not in `FORWARD_PLUS_CHECKS`). The first line of the output names the
  renderer that ran.
- `GPUParticlesCollisionSDF3D` is left out.
- Particle simulation uses `fixed_fps = 32`, `fract_delta = false`,
  `interpolate = false`, `speed_scale = 0.0` (0.001 for trails), and `request_particles_process()`
  so simulation steps are deterministic and independent of frame rate.
- `use_hdr_2d` viewports are used where exact linear values or NaN/negative
  pixel validation is needed.
- On the desktop the project quits by itself with exit code 0 on pass or 1 on
  failure.
- On the web it keeps running so the console output stays readable.
