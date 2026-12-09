# Phase 5: ray tracing and path tracing

CLAUDE.md §5.4 and §10, Phase 5. Ray tracing lives in `runtime/rt/`. It reaches the renderer
only through the RHI (`runtime/gpu/rhi.h`) and one observer interface
(`runtime/gpu/scene_capture.h`). With ray tracing off, nothing in the raster path changes.

## Milestone 1: scene geometry and acceleration structures

### What is captured

The title gives the GPU no world-space geometry. Each draw's vertex shader places its vertices
in clip space with constants the engine sets per object (skinning included). The world
positions are recovered from what the scene draws produce:

- **Which draws.** A draw is captured when all of these hold:
  - it is a 3D-scene draw with the frame's scene camera (the same test as camera jitter,
    `SceneCameraDraw`: full-height scissor, before the scene colour is resolved);
  - it is a triangle list or strip from the guest's vertex and index buffers;
  - it writes depth and does not blend (opaque surfaces).
- **How** (`CommandProcessor::CaptureDraw`):
  - Right after the raster draw, the same geometry is drawn again with the *capture variant* of
    its vertex shader (`ObjectMotionShader::MakeCaptureVariant`) and stream output.
  - The variant runs the translated shader unchanged. The capture draw sets the viewport
    epilogue to the identity, so the shader's position is the guest's clip position.
  - The variant then multiplies that position by the inverse of the scene camera's
    world-to-clip matrix (in double on the CPU, relative to the eye) and divides by w.
  - Stream output writes each triangle's three eye-relative world positions into the frame's
    64 MB capture buffer. Strips come out as separate triangles.
- **Once per frame.** The scene is drawn in three tiles, and objects are drawn again for other
  passes. A draw is captured once per frame, keyed by its vertex shader, vertex and index
  buffers, count, base vertex and a hash of its vertex constants.

### Acceleration structures (`runtime/rt/rt_scene.cpp`)

- **BLAS:** at each swap, every captured triangle goes into one bottom-level structure. It is
  rebuilt every frame with PREFER_FAST_BUILD. Positions are captured again each frame, and they
  are relative to the eye, which moves.
- **TLAS:** one instance with the identity transform.
- **D3D12 side** (`d3d12_device.cpp`, "Ray tracing"):
  - DXR 1.1 is checked at start; the log line is
    `D3D12: DXR ray tracing tier 1.2 available` on the RTX 3080 Ti.
  - Stream-output pipelines; builds with PIX markers "BLAS build" and "TLAS build".
  - Compute pipelines (shader model 6.5, inline ray queries) on their own root signature.
- **Without DXR 1.1:** nothing is created, and `--rt-view` logs that it is ignored.

### Debug views (`--rt-view normals|depth|draws`, CLAUDE.md §8)

A compute pass traces one ray per pixel from the eye and presents what it hit instead of the
frame:

| View | What it shows |
|---|---|
| `normals` | The hit triangle's normal, facing the eye, in the same colours as `--scene-view normals` |
| `depth` | View distance on the same log scale as `--scene-view depth` |
| `draws` | A colour per captured draw |

### Verification

All checks were made in the first level, 175 s after the load screen, with scratch saves and
settings.

- **Geometry matches the raster frame.** The `draws` view shows the alley as rasterised: the
  walls, fire escapes, the door with police tape, the bin and the dumpster, each in its own
  colour. They are in the right place on screen, so camera and capture agree.
- **Normals match.** Compared with `--scene-view normals` (normals rebuilt from raster depth),
  `--rt-view normals` has the same colour on every wall, the floor, the bin and the boards.
  The differences:
  - The chain-link fence at the end of the alley and the litter on the floor are missing from
    the traced view. Neither passes the capture test: the litter writes no depth, and the
    fence draw is not captured either.
  - The traced view's edges are clean where the depth-derived normals are noisy.
- **Size.** The log shows
  `Scene capture: frame 15600, 100 draws, 20894 triangles` and
  `Ray tracing: frame 15600, BLAS of 20894 triangles from 100 draws, TLAS of 1 instance`.
  The count is steady while standing still.
- **Cost.** The Reflex report's GPU frame time (mean of 64 frames, frame 18000, same spot) was
  12.3 ms with `--scene-view normals` and 12.6 ms with `--rt-view normals`. Capture, BLAS
  build, TLAS build and the traced view together add about 0.3 ms.
- **Debug layer.** See "D3D12 debug layer pass" below.
- **Build.** No warnings; `ctest` passes 8 of 8.

## Milestone 2: the engine's lights

### How the engine lights a frame (from the disassembly)

Condemned is a forward renderer: each lit object is drawn again once per light that reaches
it.
- **The pass:** for each light type, a pass function hands the object drawer two things: a
  callback, and that light's parameter block (`sub_822ABD50`, `sub_822BBE00`).
- **The callback:** the drawer calls it once per object, as `(r3 mode, r4 object,
  r5, r6 object transform, r7 block)`. It sets the light's shader parameters, which are global
  records named by their constructors (`patches/scene_lights.cpp` lists their addresses).
- **Finding them:** the parameter names are strings in the executable
  (`vObjectSpaceLightPos`, `fInvLightRadius`, `vObjectLightColor`,
  `mSpotProjector_LightTransform`, ...). Each record's constructor loads its string; the code
  that writes each record is the callbacks; the address of each callback is loaded only by
  its pass function.

| Callback | Pass | Sets | Type recorded |
|---|---|---|---|
| `sub_822C18D0` | `sub_822C1B60` | light pos, inv radius, spot projector | spot projector |
| `sub_822C3BB0` | `sub_822C3E78` | light pos, inv radius, cube projector | cube projector |
| `sub_822C4308` | `sub_822C4598` | light pos, inv radius, spot projector | spot projector 2 |
| `sub_822C4C10` | `sub_822C4DC8` | light pos, inv radius | point |
| `sub_822C2ED0` | `sub_822C3248` | directional direction, far plane | directional |

Block layout, read from the callbacks:
- **+16 position:** world space. Mode 1 (world geometry, as in `scene_camera.cpp`) copies it
  unchanged; the other modes move it into the object's space.
- **+28 inverse radius.**
- **+4 colour (r, g, b).** It goes to `vObjectLightColor` through `sub_822BDC90`.
- **+32 projector transform:** the 4 x 4 world-to-projector matrix, copied before it is
  combined with the object's.
- **Directional blocks** differ: +4 direction, +16 far plane, +68 colour.

### Capture

`patches/scene_lights.cpp` overrides the five callbacks. Before calling the original, each one
records its block once per frame (`Video::AddSceneLight`, deduplicated by contents). The
renderer passes the frame's lights to the ray-tracing observer with the captured geometry
(`CapturedScene::lights`).

The log lists them every 600 frames. In the first level's alley:

| Light | Position, radius | Colour | What it is |
|---|---|---|---|
| spot projector 2 | (-2405, -2415, 570), 502 | (3.98, 3.92, 3.09) | the lamp over the taped door; its axis (transform row 3) is (0, -1, 0): it points down |
| spot projector 2 | (-3010, -2275, -465), 880 | (1.7, 1.7, 1.7) | a lamp further down the alley, pointing down |
| spot projector 2 | near the eye, 1000 | (1, 1, 1) | moves and turns with the camera every frame; probably the flashlight (not yet checked with it switched off) |
| point | (-2796, -2406, 1602), 1000 | alternates red and blue | probably the light bar of the police car beyond the fence |
| directional | direction (-0.59, -0.24, 0.77) | (0.78, 0.58, 0.40) | not yet identified |

The projector transform maps a point to (u·w, v·w, w), where (u, v) is in [0, 1] inside the
projected texture and w is the distance along the light's axis. For the camera-following light,
row 0 and row 1 dotted with the axis give 0.5, so the axis meets the texture's centre.

### Check: `--rt-view lights`

The traced view lights the captured geometry with these lights:
- traced shadow rays;
- NdotL and a (1 - d / radius)^2 falloff;
- spot projectors limited to a round cone through their transform (the textures are not
  sampled);
- a dot drawn at each light's position.

Compared with the raster frame at the same moment (175 s after the load screen):
- The dot for the lamp sits on the lamp fixture above the taped door, to the pixel.
- Its pool of light falls on the floor in front of the door and on the door's recess, where
  the raster frame has it.

The view is not meant to match the game's shading. The game's walls also get ambient light,
which is not in this light list, and its falloff curve and projector textures are not used
yet.

**Not yet:**
- **Fill lights:** `sub_822C25B8`, several per object, set through `sub_822C24B8`.
- **The directional light's meaning.**
- **The game's attenuation curve,** to be read from the translated lighting shaders before RT
  shadows use these lights.

### D3D12 debug layer pass

Run after Graphics Tools was installed. `--gpu-validation` turns on the debug layer, and
`--gpu-based-validation` adds GPU-based validation. Until this pass the layer's messages were
only read when a creation failed; now they are logged after every present. The first 5 of each
message ID are logged, then every 1000th; information messages are not stored.

| Run (scratch settings, boot → menus → New Game → level 1, 150 s) | Before the fixes | After |
|---|---|---|
| raster only | warnings 820/821 (clears), 972 (pipeline cache) | 820 ×5 |
| `--rt-view lights` | + 1328 (scratch buffer state) | 820 ×5 |
| DLSS Quality + `--rt-view lights` | + 695 (empty scissor) | 820 ×5 |
| FSR Quality | + 695 | 820 ×5 |
| XeSS Quality | **error 1003 on every draw** | 820 ×5 |
| DLSS + RT, GPU-based validation, 300 s | — | 820 ×5 (+ 1016, the notice that it is on) |

Fixes (`d3d12_device.cpp`):

- **1003 (error, XeSS):** after the XeSS dispatch, its compute root bindings stayed set. The
  debug layer checked their static descriptors on our later draws, after XeSS had written
  those resources. Restoring our root state after an upscaler now also sets the compute root
  signature, which drops those bindings.
- **972 (cache):** pipelines stored with the previous root signature were pre-built from the
  manifest with the new one, and none could load. The root-signature version is now the
  manifest's version, and a manifest of another version also discards the pipeline library.
- **971 (cache):** a library lookup for a name the library does not hold warns. Only names
  listed in the manifest are looked up now.
- **820/821 (clears):** render targets and depth buffers are now created with an optimized clear
  value (black; depth 1, stencil 0). Five clears per run still use another colour (the game's
  own clear colours), so they still warn. This is a performance hint only, and it is left.
- **1328 (ray tracing):** the acceleration-structure scratch buffer was created in the
  unordered-access state, which D3D12 ignores for buffers. It is now created in the common
  state.
- **695 (upscalers):** draws whose scissor rectangle is empty (they write nothing) are now
  skipped.

### Limits (next steps)

- **Only what the game draws.** The engine culls what the camera does not see, so geometry
  behind the camera or outside the view is absent. Shadows and reflections need it, so the
  engine's culling must be found and widened for ray tracing (a later milestone, checked
  against disassembly).
- **Missing surfaces.**
  - Alpha-tested and blended surfaces (the chain-link fence, foliage, glass): alpha-tested
    draws are treated as opaque, and blended ones are left out.
  - Draws rebuilt on the CPU (fans, quads, rectangle lists).
- **No caching yet.** There is one BLAS per frame and no instance masks. Splitting static world
  geometry (cached) from dynamic and skinned meshes, and masks for the viewmodel and
  alpha-tested geometry, come with the first lighting pass that needs them.
- **Other cameras.** The first-person hands and weapon are drawn with another projection. They
  are captured with the scene camera's inverse, so they may be misplaced; not yet checked.
- **In the intro cutscene**, two draws (14 triangles) were captured for a long stretch. They
  form a box around the camera, which the traced views show instead of the scene. I have not
  found out what they are yet.
- **Pipeline cache.** The capture pipelines are not in the pipeline cache. Each is created on
  first use, and only while ray tracing is on.
- **One-time cache rebuild.** The root signature now allows stream output (version 3), so
  pipelines cached by earlier builds are rebuilt once, on the first run after this change.
