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
  value (black; depth 1, stencil 0). Five clears per run still used another colour; fixed later
  (docs/open-items.md, "D3D12 debug-layer warnings").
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
- **Pipeline cache.** (Fixed since: see "Ray tracing pipelines in the pipeline cache".) The
  capture pipelines were created on first use, outside the pipeline cache.
- **One-time cache rebuild.** The root signature now allows stream output (version 3), so
  pipelines cached by earlier builds are rebuilt once, on the first run after this change.

## Milestone 3: ray-traced shadows (`RtShadows`)

### How the game shadows its lights (traced on the GPU)

Condemned uses stencil shadow volumes. I confirmed this by skipping the volume draws: the
lamp's shadow on the wall beside the door disappeared. With predicated tiling, each shadowed
light is drawn as a group in each of the three tiles, all within the light's screen rectangle
(the scissor):

1. **Stencil quad.** A quad with colour writes off and no depth test sets the rectangle's
   stencil to the reference value: stencil ALWAYS / REPLACE, `RB_DEPTHCONTROL` 0x00008701.
2. **Shadow volumes.** Colour writes off, two-sided stencil (`backface_enable`), 0xE07C0793 or
   0x1871C793. They change the stencil where a pixel is in shadow.
3. **The light's draws.** Additive blend 0x01060106, drawn where the stencil equals the
   reference: stencil EQUAL, z EQUAL, 0x00700223.

**Finding which light a group belongs to.** I logged, draw by draw, which light's world
position (Milestone 2) appears bit for bit in the draw's constants:

- the world-geometry volumes hold it in vertex constant c4;
- the world-geometry light draws hold it in c0.

So at a group's first volume, c4 names the light.

### What `RtShadows = on` does

The code is in `runtime/gpu/command_processor_draw.cpp` (`RtShadowDraw`,
`TraceShadowStencil`) and `runtime/rt/rt_scene.cpp` (`TraceShadows`).

1. **Find the group's light.** At the first volume of a group, the light whose position equals
   c4 is looked up in this frame's light list (directional lights excepted).
2. **If found:**
   - The depth drawn so far is copied in the rectangle (PIX: "Ray-traced shadows: depth
     copy").
   - A compute pass traces one inline ray (DXR 1.1 `RayQuery`) per pixel toward the light,
     through the last built BVH (PIX: "Ray-traced shadows").
   - A full-screen pass writes reference + 1 to the stencil where a ray was blocked (PIX:
     "Ray-traced shadows: stencil").
   - That group's volumes are then skipped.
3. **If not found:** the group keeps the game's volumes. This covers volumes of objects whose
   c4 is not a world position, and lights not in the list.

The ray starts 1 unit plus 0.2% of the view distance off the surface, and stops 12 units short
of the light, so the light's own fixture does not shadow it.

**Settings.** `graphics.ini RtShadows = on|off` (default off), or PC Settings > Ray tracing >
Shadows (the page notes that its changes apply at the next start). The Ray tracing page is new, and its button shares a line with Graphics because the
PC Settings page has no free line. The setting is read at start-up and needs DXR 1.1; without
it a warning is logged and the game's volumes are kept. With RT shadows off, the rasterizer
behaves as before.

### Verification

Level 1 alley (the lamp over the door and the flashing police light), scripted runs at 170,
172, 174, 176 and 178 s, RT on vs off on the same build:

- **Image.** The shadows match: the lamp's wall shadow, the dark left wall and floor, and the
  police light's blue at the far end. One small difference remains: a little more blue on the
  far left wall with RT on.
- **Bug found on the way.** At first I only traced pixels within 1 / `inv_radius` of the light.
  That let the police light through the left wall and onto the floor, because the game's light
  draws reach past that radius. I found it by temporarily tinting blocked pixels red. Every
  pixel in the rectangle is now traced.
- **Coverage.** About 1/3 of the light groups were traced at first (log: `Ray-traced shadows:
  N light groups traced, M kept the game's shadow volumes`); all of them since object volumes
  are resolved too (below, "Object volumes and alpha-tested occluders").
- **Cost.** RTX 3080 Ti, VSync off, the same spot: 81 fps / 12.39 ms with RT shadows, against
  83 fps / 12.05 ms without (1% lows 69 against 72). VRAM rises from 249 to 399 MB, mostly the
  geometry capture buffer and the BVH.
- **Debug layer.** `--d3d12-debug --gpu-validation` with RT shadows on shows no errors. The
  only warnings are the five known ID 820 clear-value warnings.
- **Menu.** The page opens; the row reads and saves `RtShadows`
  (`PC Settings: RT_Shadows -> on`). Tested with scripted keys: Down from Performance overlay
  reaches Graphics, Right moves to Ray tracing, Enter opens the page, Back returns, and Down
  then reaches Controls & Audio, which opens.

### Limits

- **One frame late.** The BVH is the previous frame's, built at its swap, so shadows of moving
  objects trail by one frame.
- **Only on-screen occluders.** The BVH only holds geometry the camera drew. An occluder
  outside the view casts no traced shadow, while its game volume would. In the alley this did
  not show. The static geometry cache (below) keeps still geometry once seen; moving geometry
  and instances of shared meshes are still on-screen only.
- **Hard shadows.** Shadows are hard-edged, like the volumes. Soft shadows (several rays, light
  size) and denoising come with the denoiser milestone.
- **Object volumes.** (Fixed: see "Object volumes and alpha-tested occluders" below.) Groups
  whose first volume was an object's kept the game's volumes.
- **Pipeline cache.** (Fixed since: see "Ray tracing pipelines in the pipeline cache".) The
  new pipelines were created on first use, outside the pipeline cache.

## Milestone 3: ray-traced ambient occlusion (`RtAo`)

### Where the game's ambient light is

Each tile starts with a base pass: depth written, no blending, colour written (pixel shader
ADA0 and others; `RB_DEPTHCONTROL` 0x00700236). The light groups then add each light on top
with additive blending. With `--show-draw 252` (the last base-pass draw of tile 1 in a traced
alley frame), the tile shows the scene with its ambient light only: dim walls and none of the
lamp's light. So multiplying the colour target once its base pass is drawn darkens only the
ambient light, and the lights added afterwards are untouched.

### What `RtAo = on` does

The code is in `runtime/gpu/command_processor_draw.cpp` (`RtAoDraw`) and
`runtime/rt/rt_scene.cpp` (`TraceAmbientOcclusion`, `kAoShader`).

- **Trigger.** A base-pass draw is a scene-camera draw (full-height scissor) that writes depth
  and colour without blending. At the first blended draw that follows base-pass draws, before
  the scene is resolved, the tile is processed once.
- **Trace (PIX: "Ray-traced ambient occlusion").** The depth drawn so far is copied, as for the
  shadows. A compute pass rebuilds each pixel's position and normal from depth and its
  neighbours. It traces 12 cosine-weighted rays of 48 units over the hemisphere, on a spiral
  rotated by a fixed per-pixel hash, so the pattern does not change between frames. A hit
  counts 1 - distance / 48, and the pixel's openness is 1 minus the average.
- **Apply (PIX: "Ray-traced ambient occlusion: apply").** A full-screen pass over the tile
  multiplies the colour target by the openness, averaged over the 3x3 neighbours of similar
  depth.

### Opaque and alpha-tested geometry

The first version darkened the alley floor near the camera, and the car and fence at the far
end. A view of the raw occlusion showed why. The litter layer on the floor and the chain-link
fence are alpha-tested, and the BVH treated them as solid. The floor under the litter layer
was therefore fully closed in.

The scene is now two bottom-level structures:
- opaque draws: instance mask 1;
- alpha-tested draws: instance mask 2. A draw counts as alpha-tested when it has the hardware
  alpha test on, GREATER or GREATER_EQUAL in `RB_COLORCONTROL` (`CapturedDraw::alpha_test`).

Shadow and occlusion rays see only mask 1, while the debug views see both. The debug views
find a hit triangle's place in the captured positions through a table of each geometry's
first triangle, indexed by the instance ID plus the geometry index.

### Verification

Level 1 alley, AO on against off, on the same build:

- **Image.** Both artefacts are gone.
- **Where it darkens.** A difference image (how much darker each pixel is, times 4) shows it in
  the corners and creases:
  - the wall–floor seams;
  - the window frame on the left;
  - behind the board leaning on the wall;
  - along the kerb;
  - around the bin and the door frame;
  - at the dumpster and the fence.

  Open walls and the middle of the floor are unchanged.
- **Debug layer.** `--gpu-validation` with AO and shadows on shows no errors, only the known
  ID 820 warnings. ctest 8/8.
- **Cost.** RTX 3080 Ti, VSync off, the same spot, 1728x720:
  - all off: 82 fps / 12.21 ms, 250 MB VRAM;
  - AO on: 79 fps / 12.73 ms, about 0.5 ms more;
  - AO and shadows: 76 fps / 13.15 ms, 405 MB VRAM.

### Limits

- **Emissive surfaces.** The base pass also holds emissive surfaces, which are darkened too.
  The lamp's glass is dimmed a little by its own fixture.
- **No denoiser yet.** 12 rays and a 3x3 average leave a fine still grain on closed-in
  surfaces. Temporal accumulation comes with the denoiser milestone.
- **Shared limits.** It shares the shadows' limits: one-frame-old BVH, only on-screen geometry.
  The alpha-tested fence and litter do not occlude for AO (shadow rays test their alpha since
  the follow-up below).

## Milestone 3: ray-traced reflections (`RtReflections`)

### How the game reflects

With every cube-map fetch tinted magenta (a temporary change to `tfetchCube`), the alley
shows its reflective surfaces: the police car's body, the wet gutters along both kerbs, the wet
patch under the lamp, a drainpipe and a roof edge.

The translated pixel shaders show how they use the sample (E294 base pass, F0E9 / 0938 / 88EB
lit passes, 4793, D752):
- The reflection vector is built as `d = 2 (n.v) (-n) + v`, from the normal-mapped normal and
  the eye vector.
- The cube sample is blended into the material's colour by a mask texture:
  `lerp(diffuse, cube * mask.rgb, mask.a)`.
- The pass's lights then shade that colour. The glass shader (4555) multiplies the sample by
  vertex colour and texture instead.

So the game treats the reflection as a texture that its lights shade, not as light added on top.

Two checks fix the vector's space:
- A temporary view of the vector as a colour.
- `--rt-view normals`, which shows +Y up and the camera looking along +Z.

On the floor the vector is mostly +Z with a little +Y, which is a grazing reflection in that
frame. So the vector is in the world rotation of the BVH.

### What `RtReflections = on` does

- **Where the trace happens.** It runs inside the game's own pixel shaders. The pixel shader
  has the exact per-pixel, normal-mapped reflection vector, and the base pass that uses it runs
  before that pixel's depth exists, so a separate pass after the fact could not do it.
- **Capture.** The capture streams out TEXCOORD0 after each position (32 bytes a vertex,
  `Rhi::kCapturedVertexBytes`). It also records each draw's first texture: fetch constant 0 if
  it is a 2D texture, with its sampler. There are two capture buffers, one per frame in turn, so
  this frame's pixel shaders can read the vertices that the last frame's BVH was built from.
- **Hit table.** At the swap the RT module uploads a hit table: each geometry's first triangle,
  then per draw its first triangle, texture and sampler.
- **Shader side.**
  - Translated pixel shaders that sample a cube map record their position and the draw's
    constants at the top (`xenosRayBegin`, inserted by `xenos_shader.cpp`).
  - On devices that trace from pixel shaders (`RasterRayQueries`: DXR 1.1 and shader model 6.5),
    they are compiled for shader model 6.5. Their cached DXIL is named `_ps65`.
  - `xenos_shader_common.h` declares the bindings (t0-t2 space5, b5 space4) for those shaders
    only.
- **Per draw.** For a scene-camera draw whose pixel shader samples a cube map, the renderer sets
  `SPEC_CONSTANT_RT_REFLECTIONS` and binds `Rhi::RasterRayBindings`. Those are the TLAS, the
  vertices, the hit table and the constants: clip to the BVH's world, ray start 2, length 4096,
  the pixel footprint. The renderer asks the observer for them once a frame.
- **`tfetchCube`.**
  - It traces the vector from the pixel's world position (from its depth) against opaque
    geometry (instance mask 1).
  - On a hit, it finds the draw (binary search on the first triangles) and interpolates the
    triangle's texture coordinates.
  - It samples the draw's texture at a mip level from the ray's footprint: the eye to surface to
    hit distance, against the triangle's texels per unit of area.
  - On a miss it samples the cube map.
- **Brightness.** The hit is not lit (the traced-lighting milestones come next). So the texture
  is scaled, per channel, so that its average (its last mip level) has the colour of the cube
  map in that direction. That keeps the game's brightness and tint. Its night cube maps are dark
  blue-grey: a red light shading a blue reflection gives almost nothing, as the game intended.
- **Cache.** The root signature has the new parameters, so the pipeline cache's root-signature
  version is now 4. Older caches are rebuilt; before the bump the debug layer reported cached
  pipelines that no longer matched (IDs 970 / 972).

### Verification

Level 1 alley, the same build with reflections off and on:

- **The flashing light.** The police car's light flashes red and blue on the far walls. That
  light's pass is one of the reflective shaders (0938), so the frames have to be compared at the
  same phase of the flash. Ten frames of each run, one second apart, over the far wall:

  | | raster | traced |
  |---|---|---|
  | red frames, mean R | 57-68 | 59-66 |
  | blue frames, mean B | 54-88 | 58-88 |
  | dark frames, mean RGB | 20 / 19.7 / 19 | 20 / 19.7 / 19 |

  Single frames had first looked like the traced version lit the walls red. They were frames
  where the light happened to be off in the raster run.
- **Surfaces.** A temporary view of the raw traced colour shows:
  - the left gutter taking the light grey of the kerb beside it;
  - the wet patch under the lamp taking the door and wall textures.

  In the final image the wet patch has the structure of what it reflects instead of the cube
  map's smooth blur.
- **Debug layer and tests.** GPU-based validation with shadows, AO and reflections on, twice
  (rebuilding the pipeline cache, then loading it): no messages apart from the known ID 820
  warnings. ctest 8/8.
- **Cost.** Within run-to-run noise: 78 against 91 fps, 1% lows 68 against 69, with the camera
  in different places at the measured second. VRAM +160 MB (the BVH and the two capture
  buffers).
- **Menu.** PC Settings > Ray tracing > Reflections toggles and saves.

### Limits

- **No lighting at the hit.** The reflection shows what is there, at the cube map's brightness.
  A lit doorway reflected in a dark puddle is no brighter than an unlit wall. Traced lighting at
  hits comes with global illumination.
- **Texture slot 0.** The hit's colour is the draw's texture at fetch constant 0. That is the
  diffuse texture for the alley's materials, but other materials may use another slot.
- **Alpha-tested geometry.** It is not reflected (opaque instances only): fences and litter.
- **Shared limits.** As with shadows and AO, the BVH is one frame old, and geometry off screen
  is missing. Reflections of things behind the camera fall back to the cube map: the static
  geometry cache (below) has no textures, so reflection rays do not see it.

## Milestone 3: ray-traced global illumination (`RtGi`)

### Where it goes

The base pass gives each surface its texture times the level's ambient colour (pixel shader
ADA0: `oC0.rgb = tex0.rgb * C0.rgb + tex1.rgb`). The light groups then add each light's direct
light. Light bounced off other surfaces is not drawn at all; the flat ambient term stands in for
it. RtGi traces one bounce of the engine's own lights and adds it to the base pass, at the point
where AO is applied (`RtAoDraw`). The light groups add on top of that, so the order changes
nothing.

### What `RtGi = on` does

The code is in `runtime/rt/rt_scene.cpp` (`TraceIndirect`, `kGiShader`) and
`runtime/gpu/command_processor_draw.cpp` (`RtAoDraw`).

- **The pixel's own texture.** A short ray from the eye to the position the pixel's depth gives
  finds the surface there. Its draw's texture (the hit table of the reflections milestone) is
  sampled at the interpolated coordinates, at the pixel's mip level.
  - Alpha-tested draws are tested in the ray query (alpha >= 0.5), so the litter layer counts
    only where it is drawn. The hit table's per-draw word is now flags: 1 textured,
    2 alpha-tested.
  - A pixel whose surface is not found gets no bounce light.
- **Gather.** These are the AO shader's 12 cosine-weighted rays (the same fixed per-pixel
  spiral), now up to 400 units long and taking the nearest hit. At each hit:
  - The light there is evaluated as the game lights a surface, using the lights debug view's
    model: NdotL, (1 - d / radius)^2, and spot cones.
  - One light is picked in proportion to its unshadowed light at that point, and gets one
    shadow ray. That is one shadow ray per gather ray, however many lights the frame has.
  - The result is shaded by the hit's own texture at a coarse mip level (the ray's cone).
- **Units.** rgb = pixel texture × the average light coming back. The game draws a lit surface
  as its texture times its light, so with cosine-weighted rays this sum needs no extra factor.
  The light list is the last frame's (in the hit table), matching the one-frame-old BVH.
- **Occlusion.** When AO is on too, the same rays give it. The output (RGBA16F) is rgb bounce
  and a = openness.
- **Apply.** The apply pass is now colour × a + rgb (blend One / SrcAlpha) for both AO and GI.
  The AO shader writes its openness to alpha with rgb 0. Openness is averaged over 3x3
  neighbours of similar depth, and the bounce light, which changes slowly, over 5x5.
- **PIX markers.** "Ray-traced global illumination" and "Ray-traced global illumination:
  apply".

### Verification

- **Difference image.** Level 1 alley, GI against raster (how much brighter, ×4). The added
  light is around the doorway lamp: the doorway's inside and frame, the floor beside the lit
  patch, the bin and the brick wall facing it. Surfaces far from any light are unchanged (the
  left wall, the far end). No noise or tile seams are visible at 1:1.
- **Debug layer and tests.** GPU-based validation with shadows, AO, reflections and GI on shows
  no messages apart from the known ID 820 warnings. ctest 8/8.
- **Cost.** RTX 3080 Ti, VSync off, the same spot, 1728x720:
  - all off: 82 fps / 12.12 ms, 255 MB VRAM;
  - GI on: 77 fps / 13.03 ms (about 0.9 ms), 407 MB VRAM;
  - all four features: 78 fps / 12.86 ms (within run-to-run noise of GI alone), 412 MB VRAM.
- **Menu.** PC Settings > Ray tracing > Global illumination toggles and saves.

### Limits

- **One bounce.** Light bounces once, from the engine's lights only. Emissive surfaces (the
  lamp's glass), the directional light and the spot projectors' textures do not light the
  bounce yet: the lights view's model, a round cone.
- **The ambient term stays.** The game's flat ambient term is kept, darkened by AO when that is
  on. GI adds to it instead of replacing it; replacing it needs light from the sky, which the
  engine does not give as a light.
- **Texture slot 0.** As with the reflections, the hit's and the pixel's colour is the draw's
  texture at fetch constant 0. Alpha-tested surfaces are tested at alpha 0.5, not at the draw's
  own threshold.
- **Fixed pattern.** 12 rays, one picked light per ray, and a 5x5 average leave a faint still
  pattern on surfaces lit only by bounce. ReSTIR GI (below, `RtRestir`, on by default) replaces
  these rays.
- **Shared limits.** The light list and the BVH are one frame old. Off-screen geometry from the
  static geometry cache (below) blocks GI's shadow rays, but the gather rays do not see it,
  because they need a texture.

## Shadows follow-up: object volumes and alpha-tested occluders

### Object volumes

At first only about a third of the light groups were traced. A temporary log of each group's
c4 against the light list showed why:
- The volumes of the doorway lamp's scene, and many others, are objects' volumes. Their c4 is
  the light in the object's own space, for example (-550.2, 311.9, 168.6).
- c0-c3 hold the volume's object-to-clip matrix. For the world volumes, c0-c3 are the camera's
  world-to-clip, bit for bit.

So the light's clip position (c0-c3 × c4) taken back through the frame's clip-to-world names
the light. The example above gives (-2795.9, -2406.0, 1602.0): the level's dim blue point light
at (-2796, -2406, 1602).

`RtShadowDraw` now does this when c4 matches no light directly. It takes the nearest light
within 1 unit plus 0.05% of its distance from the origin. All light groups are now traced (log:
`117001 light groups traced (64907 of them objects' volumes), 0 kept`).

### Alpha-tested occluders

Shadow rays used to ignore alpha-tested geometry (instance mask 2: the chain-link fence, the
litter), because treated as solid it closed the fence's holes. Now, when the opaque ray reaches
the light, a second query traces the alpha-tested instance:
- it runs without the opaque flag, and commits a candidate where its draw's texture alpha at the
  hit is >= 0.5 (level 0, through the hit table);
- so the fence shadows with its holes open.

The shadow pass now binds the hit table when there is one. Its HLSL helpers (`kHitHelpers`)
are shared with the GI shader. The trace log names the table, for example
`hit table of 131 draws and 6 lights`.

### Verification

- **Object volumes.** Level 1 alley, shadows on against off, at 165 and 176 s. Doorway (the
  lamp): within 1%. Near-left wall: identical. The far walls under the flashing police light
  are brighter with RT in one frame and darker in the other, which is the flash phase.
- **Alpha-tested occluders.** This view shows no change. Even with every alpha-tested triangle
  treated as solid there is none, because no traced light here shines through the fence or the
  litter. Only the code path is verified: the table is bound in the shadow pass, and validation
  is clean.
- **Debug layer and tests.** GPU-based validation with all four RT features shows no messages
  apart from ID 820. ctest 8/8.
- **Cost.** The scripted run wandered to another view, so there is no same-spot figure. The
  whole-run 1% low is 69 fps with RT shadows against 67 without.

## Static geometry cache (`RtStaticCache`)

The engine culls what the camera does not see, so each frame's BVH only holds what was drawn: a
wall behind the player cast no traced shadow. The cache keeps still geometry once the camera has
seen it, so it goes on blocking light when off screen. It is on by default
(`RtStaticCache = on`, PC Settings > Ray tracing > Off-screen geometry) and only works when a
ray-traced effect is on.

### Which draws are kept

- **Identity.** A draw's identity across frames is its vertex shader, vertex and index buffers,
  first vertex, count and primitive (`CapturedDraw::identity`). The vertex constants are left out
  because they hold the camera matrices; the first version keyed on them, so every draw looked
  new whenever the view moved. An identity drawn more than once in a frame is an instance of a
  shared mesh and is not kept, because the cache cannot tell the instances apart.
- **Bounds.** Every frame, a compute pass ("Static geometry cache: bounds") finds each captured
  draw's bounding box. It is read back a few frames later without stalling: the new RHI calls
  `RequestRead` / `FetchRead` copy into a pooled readback buffer and wait for the frame's fence.
- **Still.** A draw is kept once its box has stayed within 0.5 units for 30 frames in a row.
  Draws whose whole box lies within 120 units of the eye (the player's hands and weapon) follow
  the camera and are never kept.
- **Kept.** The frame's newly kept draws are copied out of the capture buffer (new RHI
  `CopyBuffer`) into a chunk, which gets its own BLAS, built once for tracing ("Static geometry
  cache: keep"). Its vertices stay relative to the eye of that frame, and the chunk's TLAS
  instance moves them to each later frame's eye.

### What sees it

Kept geometry is in the TLAS every frame with instance mask 4. Rays that only ask whether
something is in the way trace masks 1 and 4: shadows, AO, and GI's shadow rays. Rays that need
the hit's texture trace the frame's own geometry (masks 1 and 2), because the hit table only
covers this frame's draws: GI's gather, the eye-ray texture lookup and reflections. A kept draw
drawn this frame is in both, which changes no visibility answer.

### Dropping

- **Moved.** A kept draw whose read-back box changes is dropped.
- **Went away.** A kept draw whose box is well inside the view for 3 frames in which it is not
  drawn is dropped (opened, broken or picked up).
- **Limits.** A draw dropped twice is not kept again (flickering draws would otherwise rebuild a
  BLAS every few frames). The chunks seen least recently go when the cache is over 192 MB.
- **Reset.** Everything goes on a gap of more than 30 frames or a jump of the eye of more than
  1500 units (a level load).

A chunk that loses draws has its BLAS rebuilt without them (at most four a frame). Destroyed
buffers and acceleration structures now go through the device's retire list, which frees them
once the GPU has passed the frame being recorded, as textures already did.

### Verification

- **Debug views.** `--rt-view cache` traces only the cache, on the depth view's scale in orange.
  In the level 1 alley it matches `--rt-view depth` surface for surface, without the player's
  hand. `--rt-view behind` is the cache view mirrored: it shows the alley behind the player
  (walls, railing, posts), none of it on screen, so it is in the BVH.
- **Counts.** After four minutes: 229 draws kept in 72 chunks, 4.6 MB of vertices. Dropped: 59
  moved, 99 missing in view. Not kept: about 4 shared-mesh draws and 5 near-eye draws a frame.
- **Images.** All four RT effects with the cache on against off, at 150 and 176 s: the same
  lighting with no stray shadows. The far walls differ in the police light's flash phase.
- **Debug layer and tests.** GPU-based validation with all four RT effects shows no messages
  apart from ID 820. ctest 8/8.
- **Cost.** Reflex GPU frame time at frames 9000 / 12000 / 15000 / 18000: 13.6 / 14.5 / 13.9 /
  14.2 ms with the cache, against 13.9 / 14.8 / 13.9 / 14.5 ms without. That is within noise:
  the chunk instances are cheap to trace, and the bounds pass is one small dispatch.

### Limits

- **Shared meshes.** Instances of one mesh (repeated props) are only in the BVH when drawn. They
  need a per-instance identity, such as the world matrix among the vertex constants, which
  differs per shader.
- **Seen once.** Geometry the camera never saw is not there: the engine's culling is not
  widened.
- **No textures.** Kept geometry is untextured, so alpha-tested draws are not kept and
  reflections and GI's gather do not see it.
- **Late drops.** A kept object that moves while off screen keeps its old shadow until it is
  drawn (moved) or its old place is in view (missing).

## ReSTIR GI (`RtRestir`)

RtGi's bounce light came from 12 rays a pixel in a fixed spiral: a still pattern, and every
pixel paid for all 12. ReSTIR GI (Ouyang et al. 2021, after Bitterli et al.'s ReSTIR) traces
one bounce ray a pixel each frame. Each pixel keeps the best sample it has found in a
*reservoir* and shares it with the next frame and with its neighbours. It is on by default
with RtGi (`RtRestir = on`, PC Settings > Ray tracing > ReSTIR bounce light); with it off, RtGi
uses the 12 rays as before.

### The passes

Both are compute passes built from the GI shader's helpers (`RtScene::TraceRestir`). They run
once per GI query: once a frame, or once a tile under predicated tiling. A reservoir is three
float4 a pixel (two sets, swapped at each frame's first query):

- A: the sample's position (relative to its frame's camera eye) and its weight W
- B: the light it sends towards the pixel (albedo there times its direct light) and its count M
- C: the pixel's own position and its normal, packed (octahedral, 10 bits a component, as one
  exact float)

1. **"ReSTIR GI: samples and temporal reuse".** For each pixel with a textured surface:
   - **New sample.** One cosine-distributed ray, up to 400 units. Its textured hit is lit by
     one of the engine's lights, picked in proportion to its unshadowed light and checked with
     a shadow ray (the GI pass's `DirectLight`). It goes into an empty reservoir with weight
     target / pdf, where the target is the light's luminance times the cosine at the pixel
     and the pdf is cos / pi.
   - **Temporal reuse.** The pixel is reprojected into the last frame with its camera. The
     matrix takes this frame's eye-relative positions: the eye is folded into the
     translation in double precision. Where that frame's reservoir was on the same surface
     (positions within 1 unit + 2% of the distance, normals within about 25 degrees), it is
     streamed in with weight target(here) * W * M, its M capped at 20.
   - **Writes.** This frame's reservoirs (u1–u3), the pixel's texture and the AO term (u0).
     With RtAo on, the AO comes from the GI pass's 12 short rays.
2. **"ReSTIR GI: spatial reuse and resolve".** Each pixel's reservoir is merged with 5
   neighbours' picked at random within 24 pixels. A neighbour is skipped if it is outside the
   query's rectangle, off the pixel's plane, or turned away. The chosen sample gets one
   visibility ray from the pixel, since a neighbour's sample may be behind something. The
   light is texture * L * cos / pi * W, with W = sum of weights / (M * target).

The apply step is the GI's: a 5x5 depth-weighted average, added to the base pass. Next
frame's temporal reuse reads pass 1's reservoirs, not the spatially merged ones, so a sample
does not echo through its neighbours. Merges skip the Jacobian for the change of pixel, which
biases slightly towards bright samples; the geometric checks keep it small.

The RHI's compute bindings now have four outputs (u0–u3). The passes read the last frame's
reservoirs and pass 1's output through the bindless table, so nothing reads a UAV.

### Verification

Level 1 alley, the lamp at the taped doorway:

- **Images.** GI with ReSTIR against the 12 rays at 165 and 176 s: the same bounce light
  around the doorway, the same brightness, no fireflies.
- **GI term alone.** A temporary build had the apply step output only the GI term, ×4 (since
  reverted). The fixed rays' blotchy pattern on the brick wall right of the doorway is
  smoother with ReSTIR, and the shaded side of the left pillar gets more bounce light. Two
  ReSTIR frames a second apart (each with new random samples) show the same bounce light: no
  frame-to-frame noise at this scale. The only change is the police light's colour.
- **Log.** "history used" from the second frame of each run on, with 4–5 lights.
- **Debug layer and tests.** GPU-based validation with shadows, AO, GI and ReSTIR on shows no
  messages. ctest 8/8.
- **Cost.** Reflex GPU frame time at frames 9000 / 12000 / 15000 / 18000: 13.4 / 14.8 / 14.3 /
  14.7 ms with ReSTIR, against 13.5 / 14.4 / 14.8 / 14.8 ms with the 12 rays, which is within
  noise. One bounce ray, its light's shadow ray and one visibility ray cost about the same as
  the 12 gather rays did. VRAM: six RGBA32F reservoir textures (about 120 MB at 1728x720)
  and two RGBA16F ones (about 20 MB). Packing the reservoirs smaller is a later saving.

### Limits

- **Only directly lit hits.** One bounce of the engine's lights, as RtGi: no multi-bounce and
  no emissive surfaces.
- **Denoising.** Little noise is left at this sample count, but a moving camera's newly seen
  pixels start with one sample. The denoisers below now handle that.
- **ReSTIR DI.** Direct light still comes from the engine (or the traced shadows); with a
  handful of lights a scene, there is nothing for ReSTIR DI to resample yet.
- **Cached geometry.** The bounce rays need the hit's texture, so they see the frame's own
  geometry only, not the static geometry cache. The visibility rays see both.

## Denoising (`RtNrd`, `RtRayReconstruction`)

ReSTIR's bounce light goes through a denoiser. DLSS Ray Reconstruction is used on GeForce RTX
GPUs when DLSS is the upscaler. NVIDIA's NRD (ReBLUR, diffuse) is used everywhere else. Both
are on by default:

- `RtNrd = on`: PC Settings > Ray tracing > Denoiser (NRD).
- `RtRayReconstruction = on`: PC Settings > Ray tracing > DLSS Ray Reconstruction.

Both apply only with RtGi and RtRestir. With both off, the resolve's output is applied as
before.

### NRD ReBLUR

- **Build.** NRD v4.18.0 is built from source as a static library: clang-cl and Ninja, NRI off,
  DXIL shaders only. `tools/fetch_sdks.py` fetches it, pinned; see
  `docs/third-party-licenses.md`. A build without it logs why and skips the denoiser.
- **RHI.** NRD's shaders have their own fixed register layout, which the bindless compute
  path cannot run. The RHI gained `CreateFixedComputePipeline` and `DispatchFixed`, with a
  per-pipeline root signature: a CBV, an SRV/UAV table and clamp samplers. Their descriptors
  come from a per-frame block at the end of the shader-visible heap (8192 a frame), so the
  bindless table stops below it. It also gained the formats NRD's pools use (R8/R16 variants,
  RGBA16 UNORM/SNORM).
- **Per tile.** The GI query runs once per predicated tile (three on the 1728x720 ultrawide
  frame), and each tile's light is applied before the next tile is drawn. So each tile has its
  own NRD instance (`RtScene::NrdTileFor`, at most six; stale ones are dropped). Each tile
  gets its own inputs and an off-centre projection for its rectangle. A tile not seen in the
  previous frame restarts its history.
- **Inputs** (written by the resolve pass, built with `RESTIR_NRD`; marker "ReSTIR GI:
  spatial reuse and NRD inputs"):
  - motion: previous minus current position, in the tile's uv;
  - normal with roughness 1, packed by NRD's own front end (R10G10B10A2);
  - positive view depth, with 1e7 where there is no surface;
  - the irradiance (before the texture is applied) with the normalised hit distance.
  The matrices are column-major and eye-relative. Their row lengths are logged once as a
  rigidity check; the result was 1.0000.
- **After.** "NRD ReBLUR: diffuse" (one marker per NRD pass) runs the denoiser, then "NRD
  ReBLUR: composite" multiplies the denoised irradiance by the texture into the GI output. The
  rest of the GI's apply step is unchanged.

### DLSS Ray Reconstruction

Streamline's `sl.dlss_d` plugin and `nvngx_dlssd.dll` come from the same pinned Streamline
release as DLSS.

- **When.** With Upscaler = dlss, RtGi, RtRestir and RtRayReconstruction all on, the upscaler is
  made as Ray Reconstruction (`UpscalerDesc::ray_reconstruction`). It is used only if
  Streamline reports the feature; otherwise, or if it fails to start, Super Resolution is
  used instead (logged).
- **Instead of NRD.** The GI query then carries `guides`. The resolve skips NRD and also writes
  RR's guides for the whole frame: diffuse albedo, specular albedo (4%) and world normal with
  roughness 1, packed. The marker is "ReSTIR GI: spatial reuse, resolve and Ray Reconstruction
  guides".
- **At the upscale.** `UpscaleScene` fetches the guides (`SceneObserver::GetRayReconstructionGuides`)
  and tags them as albedo, specular albedo and normal-roughness. Streamline's DLSS-D options
  get the camera's world-to-view and view-to-world each frame. A frame without guides (no GI
  drawn yet) is not upscaled; this is logged once.

### Verification

Level 1 alley, the lamp at the taped doorway (RTX 3080 Ti, driver's DLSS 310.9.16):

- **NRD, GI term alone.** A temporary build output only the GI term (since reverted). NRD off
  against NRD on at 160–161 s:

  | Region | Mean brightness, off → on | Change between frames, off → on |
  |---|---|---|
  | Lit floor | 113.6 → 113.4 (same detail) | 0.345 → 0.095 |
  | Dim floor | — | 0.045 → 0.004 |

  - The brick wall's changes are the flashing police light.
  - No seams at the tile edges.
- **NRD cost.** Reflex GPU frame time 14.4–14.8 ms without NRD, 15.0 ms with it: about
  +0.3 ms.
- **Ray Reconstruction.** The log shows "DLSS Ray Reconstruction 310.9.16 available" and the
  upscaler made as Ray Reconstruction (DLAA, 1728x720). The first frame before any GI is not
  upscaled, as designed; every frame from the first GI query on is. The picture at 160 s
  shows the bounce light at the doorway with no artefacts. GPU frame time at frames 9000 /
  12000 was 22.1 / 18.5 ms with RR, against 22.4 / 18.1 ms with DLSS and NRD: the same,
  within noise.
- **Debug layer.** GPU-based validation shows no new messages with NRD, or with RR.
- **Tests.** ctest 8/8.

### Limits

- **Diffuse only** at first. Path tracing's specular light and soft shadows were added later:
  see "Denoising reflections and shadows".
- **Guides.** The specular albedo is a constant dielectric 4%, and roughness is 1, until PBR
  material overrides supply real values.
- **Ray Reconstruction denoises the whole frame**, including the rasterised lighting, so the
  picture is a little softer than with Super Resolution. Turn it off to compare.
- **FSR Ray Regeneration** needs an AMD SDK not yet fetched. On AMD and Intel GPUs, NRD is the
  denoiser.

## Photo Mode (`PhotoMode`)

F9 freezes the game world and gives the player a free camera, to take pictures of the ray-traced
lighting. A gamepad's Back + right stick click does the same. It is on by default
(`PhotoMode = on`, PC Settings > Graphics > Photo Mode (F9)); with it off, the keys do nothing.
It cannot be entered from a menu.

| Keyboard and mouse | Gamepad | |
|---|---|---|
| F9, Escape | B (Back + right stick click) | leave |
| mouse | right stick | look |
| W A S D | left stick | move |
| E / Q | right / left trigger | up / down |
| Shift / Ctrl | A held | faster / slower |
| Z / C | — | roll |
| mouse wheel, - / = | bumpers | zoom (field of view x0.1 to x2) |
| H | Y | HUD on / off (hidden at first) |
| B | X | depth of field on / off |
| [ / ] | d-pad down / up | depth of field strength |
| R | left stick click | back to the player's view |

### How it works

- **Freezing the world** (`runtime/kernel/game_pause.h`, `SetClocksStopped`). The title's
  clocks are stopped as for a focus pause: QueryPerformanceCounter and the millisecond tick.
  Unlike a focus pause, the main loop keeps running, so every frame takes no time. The physics
  step skips frames shorter than 1e-5 s, and animation, AI and timers all follow the frame
  time, so the world stands still while the renderer keeps drawing it. The title's frame
  limiter waits on the same clocks; while they are stopped, the limiter hook waits on the
  host clock instead, at the title's 45 fps (`patches/frame_rate.cpp`). Sound keeps playing.
- **Input** (`runtime/input/host_input.cpp`). While Photo Mode is on, the title sees idle pads
  and no mouse look. The keys and sticks drive the free camera. After leaving, the pads stay
  idle until every key and button is up, so the key that left does not reach the game.
- **The free camera** (`patches/photo_mode.cpp`, `runtime/kernel/photo_mode.cpp`). The title
  builds each view's matrices in `sub_8229E9A8` from a camera record and a projection record:
  - the eye at camera+76;
  - the camera-to-world rotation as a quaternion at +88 (standard, from its matrix code
    `sub_8219EE50`);
  - tan(half field of view) at projection+8 (x) and +12 (y).

  A probe run found the calls a frame makes:
  - the main view, 1728 x 720 (return address 0x8229EDE0);
  - a 320 x 240 pass from the same eye;
  - a light's 128 x 128 view;
  - the first-person arms' own camera.

  The first main view after F9 is the starting pose. Every view from the frozen player's eye
  is then built from the free camera's eye and rotation, with the field of view scaled; the
  records are put back after the call. World +Y is up, and the camera looks along its +Z.
  The free camera stays within 3000 units of the player, because the world is only streamed
  around them.
- **HUD.** The HUD is the XUI scene HUDScene.xur. Its element's Opacity (element+0x14, from
  the XUI property table) is set to 0 while hidden, between frames on the main thread, and put
  back after. The engine's `DrawInterface` and `DrawWeapon` console variables also read 0
  (`patches/post_fx.cpp`), for its own 2D interface and the first-person arms.
- **Depth of field** (`CommandProcessor::PhotoDepthOfField`; marker "Photo Mode: depth of
  field"). It runs right after the scene colour is resolved (and upscaled), so it comes before
  post-processing and the HUD. It is a 48-tap disc gather over the frame's linear depth:
  - the focus is the nearest depth around the screen centre;
  - the blur radius is strength x |1 - focus / depth|, at most twice the strength;
  - a tap counts only where its own blur reaches the pixel, so a sharp subject does not
    smear onto the background.

### Verification

Level 1 alley, by script (`F9`, `W`, mouse, `=`, `B`, `H`, `F9`), with screenshots:

- **Starting pose.** The log shows "rebuilt rotation matches to 1.000000". The first free
  view is the player's view: the picture does not move on F9.
- **Axes.** The title's own world-to-clip matrix (its view-depth row) agrees with the free
  camera's forward axis to 1.00000. This holds for the first view and again after a 20-degree
  turn (forward (0.344, 0, 0.939)), which confirms the quaternion convention.
- **Behaviour.**
  - Moving forward goes down the alley; turning right and zooming in work as expected.
  - The police light's colour stays fixed for the 18 s in Photo Mode: the world is frozen.
  - The HUD is hidden on entry, H shows it again and hides it again.
  - Depth of field keeps the centre sharp and blurs the near and far planes, with RT on
    and with RT off.
- **Leaving.** The view returns to the player's view, the clocks restart ("after 18.0 s
  stopped"), the HUD returns, and W walks the player again.
- **Debug layer.** GPU-based validation with RT off and depth of field on shows no messages.
- **Tests.** ctest 8/8, including a new game_pause test case: clocks stopped without the
  paused flag, still across a focus pause, and no jump after.

### Limits

- Sound is not paused.
- The first-person arms are hidden through `DrawWeapon`. No arms were drawn in the tested
  scene, so this is not seen yet.
- In scripted scenes with a camera of their own, the free camera takes over only the views
  drawn from the frozen camera's eye.

## Material overrides (`MaterialOverrides`)

A mod can replace any of the game's textures and give its surface a physically based material,
without repacking the archives. The files go in a `materials` folder of the mods folder
(`mods\materials` next to the executable, or `--mods-dir DIR`). It is on by default
(`MaterialOverrides = on`, PC Settings > Ray tracing > Material overrides (mods)) and applies at
once: switching it re-uploads every texture with or without its replacement.

Each texture is named by its **identity**: 16 hexadecimal digits, a hash of its texels as the
renderer uploads them (de-tiled, byte-swapped, top level) seeded with its format and size. The
identity is the same on every run and PC. `--dump-textures DIR` writes every 2D texture the game
uploads to `DIR\<identity>.dds`, once each, so a modder can find the one to change.

| File | What it does |
|---|---|
| `<identity>.dds` | Replaces the texture. Any size; BC1, BC2, BC3, BC5, BC7 (DX10 header) or 32-bit RGBA / BGRA; the top level is used. The game's channel swizzle still applies, so start from the dumped file. |
| `<identity>.ntc` | The same replacement as a Neural Texture Compression file, decoded on the GPU (see "Neural Texture Compression"). A `.dds` of the same identity wins. |
| `<identity>.ini` | The surface's material: `Roughness` (0 mirror .. 1 matte, default 1), `Metallic` (0 .. 1, default 0), `Emissive = r g b` (or one value; default 0) and `EmissiveStrength` (a multiplier, default 1). `#` and `;` start comments. |

A texture with no `.ini` keeps the defaults: fully rough, not metallic, not emissive. There is
no automatic guess from the game's own specular or normal maps.

### How it works

- **Replacement** (`runtime/gpu/material_overrides.h/.cpp`; `CommandProcessor::BindTexture`).
  When a 2D guest texture is uploaded, the identity of its first slice is computed and looked
  up once (the result, file or none, is kept). A replacement makes a texture of its own size and
  format in place of the guest's; the sampler and swizzle are the game's. Textures that keep
  changing (dynamic) are matched as well, but not dumped.
- **Materials to the ray tracer.** A texture whose `.ini` gave it a material records it against
  its bindless index; each captured draw (`CapturedDraw`) takes the material of its first
  texture. The hit table (`RtScene::BuildHitTable`) holds, after the draws, four values per
  draw: the emitted light (float3) and roughness and metallic as 16-bit fractions
  (`DrawEmissive`, `DrawRoughnessMetallic` in the trace shaders).
- **Emissive.** A global-illumination ray that hits an emissive surface (the ReSTIR sample
  pass and the plain GI pass) brings back texture x (engine light + Emissive), so the surface
  lights what is around it. The surface's own pixels are drawn by the game's shaders and do
  not get brighter; a replacement texture can do that.
- **Roughness and metallic** go to DLSS Ray Reconstruction's guides: the pixel's surface is
  found by a ray along the view (as for its texture), the normal guide carries its roughness,
  the diffuse albedo is texture x (1 - metallic) and the specular albedo is
  lerp(4%, texture, metallic).

### Verification

Level 1 alley, by script, with the scratch mods folders outside the repository:

- **Dump.** `--dump-textures` wrote 521 textures (BC1 233, DXN 103, BC3 98, RGBA 51, BC2 25,
  R8 11).
- **Replacement.** 64 x 64 checkerboards for 10, then 18 of the dumped identities: each file
  logs "texture ... replaced", and the alley's walls, the taped doorway's inside, the board on
  the left wall and the far building are drawn with the checkerboards at the game's UVs.
- **Emissive.** `RtGi = on`, `Emissive = 1 0.15 0.05`, `EmissiveStrength = 8` on the texture
  inside the doorway (also used by the debris by the left wall): a red glow around the debris,
  absent with `MaterialOverrides = off`. With `Emissive = 0.1 1 0.1` the glow is green, so it
  is not the police light. The same with NRD and with DLSS Ray Reconstruction.
- **Debug layer.** The Ray Reconstruction run with the D3D12 debug layer shows only the
  clear-value performance warning that earlier runs show too.
- **Tests.** ctest 9/9, with the new material_overrides test: DDS written and read back (BC1,
  RGBA, BGRA swapped, DX10 BC7), unsupported and truncated files refused, material keys,
  clamping and errors, identities.

### Limits

- Only 2D textures; cube maps and volume textures are not matched.
- A draw's material comes from its first texture (fetch constant 0), as its colour does.
- Roughness and metallic reach only DLSS Ray Reconstruction's guides. The game's own lighting
  and the raster reflections do not use them yet.
- The emissive light reaches other surfaces only through the ray-traced GI (`RtGi`); with it
  off, emissive does nothing.
- Switching the option in game was not tried in a run; the start-up path that applies it was.

## Path tracing (`RtPathTracing`, `RtBounces`)

The full path-tracing mode. It is off by default (`RtPathTracing = off`, PC Settings > Ray
tracing > Path tracing (multi-bounce), applied at the next start); the hybrid RT above stays
the default. Turning it on also turns on the ray-traced GI with ReSTIR. `RtBounces` (1-8,
default 3) is the number of diffuse bounces a path takes.

### How it works

It is the ReSTIR GI passes with two changes (`kRestirCommon`; the constants' `reuse[3]` is
0x100 | the bounces after the first hit, 0 in the hybrid mode).

- **Multi-bounce diffuse.** Where a sample ray hits a textured surface, the path goes on
  (`FurtherBounces`) for `RtBounces - 1` more cosine-distributed bounces. Each hit is lit by
  one engine light (shadowed, as the first hit) and its material's emission, weighed by the
  textures along the way; Russian roulette ends paths after the third hit.
- **Specular.** Each pixel's material (material overrides; the pixel's draw is found by a ray
  along the view, as for its texture) has a diffuse lobe and a GGX specular lobe:
  - F0 is lerp(4%, texture, metallic), with Schlick's Fresnel and Smith's masking;
  - the diffuse part is (1 - F)(1 - metallic) x texture / pi.

  The pixel's new sample is drawn from the cosine lobe or, with probability
  0.5 (1 - roughness) + 0.5 metallic, from GGX half-vectors. Its weight uses that mixture's
  probability density. The reservoirs' target is the luminance of BRDF x cosine x light, in
  the sample pass (new sample, the last frame's reservoir) and in the resolve pass
  (neighbours). The resolve sends BRDF x cosine x light x W, divided by the texture so that
  NRD (or Ray Reconstruction) and the composite treat it as the hybrid's light.

  A default material (fully rough, not metallic) never samples the specular lobe. Its BRDF is
  then the hybrid's texture / pi, so without material overrides path tracing differs from the
  hybrid only by the extra bounces.

### Verification

Level 1 alley, 160 s after the menu, with the scratch mods folders of "Material overrides"
(region averages of the screenshots, 0-255):

- **Bounces.** The green emissive debris (`EmissiveStrength = 8`): its glow measures 67.2
  green with path tracing against 59.1 with the hybrid GI. Around it, 15.7 against 15.5. With
  no emission, the alley's GI is too faint for the extra bounces to show (the engine's light
  list holds at most two lights here).
- **Specular.** Every texture given `Roughness = 0.2`, `Metallic = 1` (521 .ini files) with
  the same emissive debris. The glow then stays on the debris and the kerb as a sharp
  reflection, and the wall behind is no longer lit diffusely, as metals reflect without a
  diffuse part.
- **Speed.** At the 60 fps cap with path tracing on (RTX 3080 Ti, 1728 x 720).
- **Debug layer.** Clean, apart from the clear-value performance warning that every run shows.

### Limits

- The game's own raster lighting is still drawn. Path tracing replaces the GI, not the
  direct lighting or the game's shadows (RtShadows still applies).
- Bounces after the first hit are diffuse only, and see only what the frame drew.
- Specular needs material overrides: without them every surface is fully rough and the
  specular lobe is never sampled.
- (Fixed since: see "Denoising reflections and shadows".) The specular light first went
  through the diffuse denoiser, which smoothed sharp reflections.

## Denoising reflections and shadows (`RtSoftShadows`, `RtLightRadius`)

Three additions to the denoising:

- **Path tracing's specular light** goes through NRD ReBLUR's specular denoiser, apart from
  the diffuse light.
- **Soft shadows.** Ray-traced shadows can now be soft: each light is a disc, sampled with one
  ray a pixel and denoised by NRD SIGMA.
- **DLSS Ray Reconstruction** gets path tracing's specular hit distance as a guide.

What "reflections" means here:

- The hybrid mode's ray-traced reflections (`RtReflections`) are mirror rays traced inside the
  game's own pixel shaders, one a pixel, with no noise to remove. The game's shaders mix them
  into the material's colour, so there is no separate signal to denoise.
- The glossy reflections that are noisy are path tracing's specular lobe, so that is what the
  specular denoiser takes.

### Path tracing: ReBLUR diffuse and specular

- With `RtPathTracing` and `RtNrd`, each tile's NRD instance is `REBLUR_DIFFUSE_SPECULAR`
  instead of `REBLUR_DIFFUSE` (`NrdDenoiser::Kind::DiffuseSpecular`, `runtime/rt/rt_denoiser.h`).
- The resolve pass splits the light the BRDF sends to the eye into its two parts
  (`BrdfCosParts`):
  - the diffuse part, divided by the texture, goes to ReBLUR's diffuse input as before;
  - the specular part, divided by the specular albedo (a dielectric's 4%, a metal's colour),
    goes to its specular input (u4).
- The normal input carries the material's roughness, which the specular denoiser uses.
- The composite multiplies the denoised diffuse by the texture and the denoised specular by
  the specular albedo. It finds the pixel's material again from this frame's surface
  (reservoir C).
- PIX markers: "NRD ReBLUR: diffuse and specular" (one marker per NRD pass), then "NRD ReBLUR:
  composite".
- The compute bindings gained two more outputs, u4 and u5 (`Rhi::ComputeBindings::more_outputs`).

### Soft shadows: SIGMA

`graphics.ini RtSoftShadows = on` (default; PC Settings > Ray tracing > Soft shadows (SIGMA))
and `RtLightRadius = 2` (world units, 0.5–64, ini only). They apply with `RtShadows`, at the
next start.

**Tracing** (`RtScene::TraceSoftShadows`):
- For each light group the renderer traces (see "Milestone 3: ray-traced shadows"), the pass
  "Ray-traced soft shadows: penumbra" traces one ray a pixel, as the hard shadows do. Each ray
  goes toward a random point of a disc of that radius around the light, facing the pixel.
- It writes SIGMA's inputs for the light's rectangle, from the top-left of SIGMA's textures:
  - the penumbra (`SIGMA_FrontEnd_PackPenumbra` from the occluder's distance);
  - the normal, from the depth;
  - the view depth.

**Denoising:**
- One SIGMA instance at the frame's size denoises each rectangle in turn ("NRD SIGMA: shadow").
- Its stabilisation (history) is off: one history per light and tile would mean an instance
  each, and the game's lights change from frame to frame. Each light's shadow is denoised from
  that frame's rays alone.
- "Ray-traced soft shadows: apply" writes the fraction blocked into the mask.

**Applying** (`CommandProcessor::TraceShadowSoft`, `FlushShadowLight`):
- The stencil cannot hold a fraction, so the light's draws are weighed instead:
  1. Before the light's draws, the frame is copied ("Ray-traced soft shadows: frame before
     the light").
  2. The draws are drawn as usual. The volumes are still skipped, so the stencil lets the
     light everywhere.
  3. When the next draw that writes colour comes (or a resolve, or the frame's end), the frame
     after them is copied.
  4. A full-screen pass writes `lerp(before, after, 1 - blocked)` over the draws' scissor
     ("Ray-traced soft shadows: light composite").
- This holds whatever the draws' blending.
- Outside the traced rectangle nothing is blocked, as with the stencil.
- The ray-traced ambient light, which is applied at the first blended draw after the base pass
  (often a light's first draw), is applied before the copy. Otherwise shadowed pixels would
  lose it.
- If SIGMA cannot be made (a build without NRD, say), hard shadows are traced. The mask is then
  0 or 1, so the same composite gives the hard result.

### DLSS Ray Reconstruction's specular guide

- With path tracing, the resolve pass that writes RR's guides also writes the distance to
  where each pixel's resolved sample came from (R16F, u4).
- It is tagged as `kBufferTypeSpecularHitDistance` (`Rhi::UpscaleParams::specular_hit_distance`;
  optional, so it is left out without path tracing).
- The specular albedo and roughness guides already came from the material overrides.

### Verification

Level 1 alley, the lamp over the taped doorway (RTX 3080 Ti).

**Run-to-run variance.** The lamp flickers. Two frames a second apart of the same hard-shadow
run differ in the floor's brightness as much as hard against soft did, so the shadow shapes
are compared, not the brightness.

**Soft shadows:**
- With a radius of 0.5, the shadows match the hard ones: the tape's shadow lines on the door,
  the lit floor.
- With 2, the tape's shadows have soft edges.
- With 6, the tape's shadows wash out entirely: the penumbra is wider than the tape. That is
  why the default is 2.

**Bugs found on the way:**
- At first the light's draws went to a cleared scratch target and were added afterwards. That
  dimmed the floor where the ambient light is applied at a light's first draw. The
  before/after composite replaced it.
- A group that keeps the game's volumes could reuse the reference value of a traced group, and
  then be weighed by that group's mask. Each new group now ends the last one first.
- SIGMA's pools need R32_UINT, which the RHI now has.
- The 512 views a frame for NRD's dispatches were too few with a SIGMA pass per light. It is
  now 8192 a frame, in a 65536-view heap.

**Noise.** The mean change between frames a second apart on the lit floor was 0.06 with hard
shadows and 0.9 (of 255) with soft. It shows as a faint shimmer at penumbra edges, for
example the door frame's edge, since SIGMA has no history here. (Reduced since: see "Soft
shadows: a history per light" below.)

**Cost.** With VSync off, at the same spot: 67.8 / 69.9 fps hard, 66.7 fps soft. That is about
0.3 ms, mostly the two copies a light.

**Path tracing with every texture glossy metal** (scratch material pack, `--gpu-validation`):
- The log shows "ReBLUR diffuse and specular at 584x720" for each of the three tiles.
- The picture has no artefacts at the tile seams.
- No debug-layer messages apart from the known ID 820 warnings.

**Path tracing with DLSS Ray Reconstruction** (`--gpu-validation`):
- Every frame from the first GI query on is upscaled.
- There are no Streamline or debug-layer errors with the hit-distance guide tagged.
- With an emissive test material, RR shows blocky green fireflies around the emissive debris.
  They are the same with the guide left out (checked with a temporary switch, since removed),
  so they come from path tracing's emissive samples, not from the guide. (Fixed since: see
  "Ray Reconstruction: no blur before it" below.)

### Limits

- **No history for soft shadows.** (Reduced since: see "Soft shadows: a history per light"
  below.) One ray a pixel, denoised spatially, so penumbrae shimmered slightly.
- **One light size.** Every light gets the same radius; the game's lights carry no size.
- **Glossy hybrid reflections.** `RtReflections` stays a mirror (traced in the game's shaders).
  Glossy reflections come with path tracing.
- **Fireflies with RR.** (Fixed since: see "Ray Reconstruction: no blur before it" below.)

### Soft shadows: a history per light

SIGMA's own history stays off, so one instance can still serve every light. Instead the
apply pass ("Ray-traced soft shadows: apply") keeps a history of each light's result.

**How it works:**
- Each light (`RtScene::ShadowHistory`) has two full-size R8G8 textures. Red holds how lit the
  pixel is; green holds the frame it was written, modulo 255.
- A light is found again by its position, within a world unit.
- At a light's first query each frame, the two textures swap. That query, and the light's other
  queries that frame (one per GI tile), read last frame's texture and write this frame's.
- For each pixel:
  - The surface is reprojected into last frame's view, with the camera saved with the history.
  - If that pixel was written last frame, its value is clamped to the range of SIGMA's 3x3
    neighbourhood, then blended in: 0.1 of this frame's SIGMA output, 0.9 of the history
    (`kShadowHistoryWeight`).
  - The clamp keeps whatever moved, or was uncovered, from leaving a trail.
- A light not traced for 30 frames loses its history, and at most 8 lights keep one. Past 8,
  the least recently used is recycled.
- Memory: 5 MB a light at 1728x720, 40 MB at most. At 3840x2160 it is 33 MB a light, 265 MB
  at most.

**Measured** (level 1, the lamp over the doorway; the mean change between two frames a second
apart, of 255, with the camera still):

| | lit floor | wall | doorway area |
|---|---|---|---|
| hard shadows | 0.065 | 0.005 | 0.062 |
| soft, no history (before) | 0.90 | 0.045 | 0.30 |
| soft, history weight 0.2 | 0.46 | 0.022 | 0.15 |
| soft, history weight 0.1 (kept) | 0.21 | 0.014 | 0.13 |

- Without the clamp, weight 0.1 was no better (0.33 on the floor).
- Lights traced per tile first missed the history: their later tiles counted as a second
  query. With the textures swapped once a frame, the history is used for about 91% of the
  queries once in the level. The rest are lights seen for the first time or recycled.

**Turning the camera** (mouse, mid-turn):
- The tape's shadows on the door look the same with and without the history (checked with a
  temporary switch, since removed). There are no trails.

**`--gpu-validation`:** no debug-layer messages apart from ID 820.

**Limits:**
- Lights that move more than a world unit a frame (the flashlight with the camera) get no
  history while they move.
- Moving objects' shadows rely on the clamp, not on their own motion.

### Ray Reconstruction: no blur before it

**What was wrong:**
- The blocky green fireflies around the emissive debris (path tracing, Ray Reconstruction, an
  emissive test material) were squares of about 5 pixels.
- The pass that applies the ray-traced light to the frame ("Ray-traced global illumination:
  apply") averages the light over 5x5 neighbours of a similar depth. With NRD the light is
  already denoised, and without a denoiser the average is the denoiser. With Ray
  Reconstruction the light is raw, so a rare bright sample became a 5x5 square. Ray
  Reconstruction kept it as detail.

**The fix:** with Ray Reconstruction (`TraceQuery::guides`) the apply pass takes each pixel's
own value. Ray Reconstruction then gets per-pixel noise, which is what it denoises.

**Verified** (level 1, the same scratch material pack):
- Path tracing with Ray Reconstruction: no blocks around the debris. The glow is smooth, with a
  fine grain.
- Hybrid GI and AO with Ray Reconstruction (`--gpu-validation`): no visible change in noise
  against the earlier run, and no debug-layer messages apart from ID 820.

## FSR Ray Regeneration (`RtRayRegeneration`)

AMD FSR Ray Regeneration is the FSR SDK's denoiser for ray-traced light. With `Upscaler = fsr`
it denoises ReSTIR GI's light in NRD's place, before FSR upscales the frame. Where the GPU
lacks it, NRD stays the denoiser.

**Settings:**
- `RtRayRegeneration = on` (graphics.ini, default on). PC Settings > Ray tracing has the row
  "FSR Ray Regeneration". Like the other ray-tracing rows, it applies at the next start.
- Used only with `RtGi` and `RtRestir` (or `RtPathTracing`), and only while FSR is the active
  upscaler.

**Requirements** (AMD's guide, `Kits/FidelityFX/docs/techniques/denoising.md`,
"Requirements"): an AMD Radeon RX 9000 series GPU or later, DirectX 12 and Shader Model 6.6.

**The SDK.** The pinned FSR SDK v2.4.0 (the release FSR upscaling already uses) ships it.
`tools/fetch_sdks.py` now also fetches `denoisers/include/ffx_denoiser.h(pp)` and
`signedbin/amd_fidelityfx_denoiser_dx12.dll` (AMD-signed), each against a pinned SHA-256. They
are MIT-licensed, as the other files used (docs/third-party-licenses.md). No sign-in or
click-through. CMake defines `CONDEMNED_HAS_FSR_DENOISER` when the files are present and copies
the DLL next to the executable. The API loader finds the denoiser there.

### How it works

**The RHI boundary.**
- `Rhi::RayDenoiser` (`runtime/gpu/rhi.h`), from `Device::CreateRayDenoiser`, is the
  interface.
- The D3D12 backend (`runtime/gpu/d3d12/d3d12_ray_regeneration.cpp`) records the SDK's
  dispatch into its command list.
- `D3D12Device::DispatchRayDenoiser` sets the resource states and restores the root state
  afterwards. It puts a PIX marker named after the denoiser (for example "AMD FSR Ray
  Regeneration 1.2.1") around the dispatch.
- Nothing in `runtime/rt/` calls D3D12.

**Per tile.** As with NRD, there is one denoiser instance per GI tile (`RtScene::FsrTile`), each
with its own history and input textures. Signals:
- Indirect diffuse.
- With path tracing, indirect specular as well (two signals, as ReBLUR's).

**The passes, for each tile** (each with a PIX marker):
1. "ReSTIR GI: spatial reuse and FSR Ray Regeneration inputs": the resolve (`RESTIR_FSR`)
   writes the denoiser's inputs at tile-local pixels:
   - motion: the previous uv less this one, and the view depth then less now;
   - the light without the texture (as NRD's), with its hit distance in alpha;
   - the octahedral world normal, roughness and material type 0;
   - the signed view depth.
   A pixel with no surface gets a depth outside the bounds, so the denoiser passes it through.
2. "FSR Ray Regeneration: albedo": the diffuse albedo guide (the pixel's texture), and with path
   tracing the specular albedo guide (the material's). Both are sqrt-encoded, the SDK's default.
   These are the albedos the composite multiplies the denoised light by.
3. The denoiser.
4. "FSR Ray Regeneration: composite": NRD's composite (`kNrdCompositeMain`) reading the light
   as it is, not REBLUR-packed.

**Matrices.** The view and projection are NRD's for the tile (`NrdMatrices`): column vectors
stored column by column, which the SDK's header takes as a direct copy. The camera position
delta, jitter and frame index (reset on a gap in the history) come with them.

**Falling back.** If creating the context fails (the GPU or driver lacks it), a shader does not
build, or a dispatch fails, the log says why and NRD takes over for the rest of the run.

### Verification

On this machine (NVIDIA GeForce RTX 3080 Ti), with `--gpu-validation`, `Upscaler = fsr`
(Quality):
- **Hybrid GI** (`RtGi`, `RtRestir`, soft shadows): the log reads "FSR Ray Regeneration: not
  available (creating the context failed (4) ...); NRD denoises the bounce light instead". 4 is
  `FFX_API_RETURN_NO_PROVIDER`. NRD then made its three tile denoisers as before. No
  debug-layer messages apart from ID 820.
- **Path tracing** (`RtPathTracing`): the same fallback; no debug-layer messages apart from ID
  820.
- ctest: 9 of 9.

**Not verified:** the denoiser itself has not run here, since this card has no FSR Ray
Regeneration. Its inputs follow AMD's guide and the header, but how it looks has to be checked
on an RX 9000 series card. Things to look at there:
- the motion vectors and depth (the SDK's debug view, `FFX_DENOISER_ENABLE_DEBUGGING`, has a
  "View Centered Pos" view for checking the camera inputs);
- whether ReSTIR's spatial reuse leaves correlated noise, which AMD's guide warns about.

### Limits

- Soft shadows stay on NRD SIGMA. FSR Ray Regeneration's shadow signal is for one dominant
  light, and the game's shadows are per light.
- Material type 0 everywhere. AMD's guide recommends starting there.
- The guide's tunables (`FfxApiConfigureDenoiserKey`) are left at their defaults.

## DXR 1.2: opacity micromaps and Shader Execution Reordering (`OpacityMicromaps`, `RtSer`)

Both are on PC Settings > Advanced, off by default, and apply at the next start. Both need DXR
tier 1.2; without it each logs why it stays off. The start-up capability log says
"Opacity Micromaps yes, in use" and "Shader Execution Reordering ..., in use".

### Opacity micromaps

**What it does.** The alpha-tested geometry is the chain-link fence and the litter. Without
micromaps, every ray that meets one of its triangles asks the shader to test the texture's alpha
(`Occluder`, kAlphaTestedMask). With micromaps:

* each frame, `RtScene::BakeOpacity` classifies every alpha-tested triangle (one thread each):
  * **opaque**: every point of a grid at most half a texel apart (top mip level, the draw's
    sampler) passes alpha >= 0.5, the trace shaders' threshold;
  * **transparent**: every point fails;
  * **unknown**: otherwise, or when the triangle would need more than 48 points a side.
* The alpha-tested structure is built as `D3D12_RAYTRACING_GEOMETRY_TYPE_OMM_TRIANGLES` linked to
  those states.
* The hardware then commits opaque triangles and skips transparent ones on its own. Only unknown
  ones reach the shader as candidates, which test them as before.

**Whole-triangle states only.** The micromaps are subdivision level 0: four 4-state micromaps,
one per state, built once. A triangle's index is its state. Finer subdivision would need the
micro-triangle order (the "bird curve"), and I did not guess it:

* the D3D spec gives the order only as a figure;
* the only code for it I found is in NVIDIA's OMM SDK, under the NVIDIA RTX SDKs licence.

A level-0 micromap has one 2-bit state, and its byte repeats that state four times, so the bit
order within the byte does not matter.

**Pipelines.** A ray query in a pre-SM 6.9 shader that meets a micromap triangle is undefined
unless its pipeline allows it. So while the setting is on, every compute and draw pipeline
carries `D3D12_PIPELINE_STATE_FLAG_RAYQUERY_ALLOW_OPACITY_MICROMAPS_ON_PRE_SM69_SHADERS` (0x80;
from the Agility SDK 1.621 header, missing from the Windows SDK's). The SM 6.9 SER shader below
states it in its `RayQuery` type instead. Pipelines with the flag are cached in an `omm`
subfolder, because a library entry loads only with the description it was stored with.

New RHI pieces: `RayGeometry::opacity`, and `ComputeBindings::output_buffer` (u6, a root UAV;
the bake writes the states with it).

**Verification on the RTX 3080 Ti, level 1, path tracing on:**

* `--gpu-validation`: no D3D12 errors. The only warnings are the existing ones about clear
  values, DSV format and CheckFeatureSupport1.
* The log: "opacity micromap array built (4 whole-triangle states, 65536 bytes)". In the
  alley, of 1875 alpha-tested triangles, 97 were opaque, 0 transparent and 1778 unknown.
* The picture with micromaps on matches the picture with them off. The only difference is the
  police light's blink phase.

**Limits:**

* Most triangles stay unknown. The fence's quads mix holes and wire, and many triangles are
  larger than the grid allows. With whole-triangle states the gain is small; the full benefit
  needs subdivided micromaps (see above).
* The grid samples the top mip level, while the trace shaders choose a level from the hit
  distance. A far triangle judged opaque could, at a coarse level, have read alpha below 0.5 at
  its edge.
* Vulkan: not implemented (`VK_EXT_opacity_micromap`). The backend never reports it.

### Shader Execution Reordering

**What it does.** The path tracer's rays are traced in ReSTIR GI's sample pass. With `RtSer` on,
that pass runs as a DXR ray generation shader (shader model 6.9 library) instead of a compute
shader:

* After each bounce's ray query, `dx::MaybeReorderThread(dx::HitObject::FromRayQuery(q), hint, 8)`
  lets the GPU regroup threads by what they hit before shading. The hint is hit or miss, plus the
  hit geometry's index (a run of draws).
* `MaybeReorderThread` exists only in ray generation shaders. So the backend got
  `CreateRayGenPipeline` / `DispatchRays`: a state object with the compute root signature as its
  global root signature, and a one-record shader table. It traces inline only, so it needs no
  hit groups or miss shaders. A hit object made from a ray query is a NOP hit object.
* The shader is the same source with its 8x8 entry turned into the ray generation entry, so
  each pixel gets the same thread and the same random numbers.
* If it fails to build, the compute pass is used and the log says why.

**DXC 1.10.** Shader model 6.9 needs a newer compiler than the submodule's 1.8. When
`tools/fetch_sdks.py` has fetched the pinned DXC 1.10 (`runtime/thirdparty/dxc-1.10`), CMake now
copies it next to the game; otherwise it keeps 1.8 and SER stays off.

**State objects are not cached.** A pipeline library holds pipeline state objects only. The
ray generation shader's DXIL is cached in `shaders/` (`*_lib69.dxil`), so later runs only
create the state object.

**Verification on the RTX 3080 Ti, level 1, path tracing and micromaps on:**

* The log: "the ReSTIR GI sample pass runs as a ray generation shader (this GPU accepts the
  reorder calls but does not reorder)".
* `--gpu-validation`: no D3D12 errors.
* The picture matches the compute pass's, apart from the police light's blink phase.
* About 58 fps, the same as without SER (this GPU does not reorder).
* Run with an empty shader cache, DXC 1.10 compiled every translated shader. The same three
  prebuild shaders fail as with 1.8 ("undeclared identifier 'i31'"), which is a known translator
  gap, not new.

**Limits:**

* The RTX 3080 Ti reports SER as API only: it accepts the calls but does not reorder. The speed
  gain shows only on GPUs that report reordering (RTX 40 / 50).
* Only the sample pass is reordered. The resolve pass traces one visibility ray per pixel, and
  there is little to regroup.

## SM 6.10 LinAlg: the neural features' check

CLAUDE.md plans the neural features (Neural Radiance Caching, Neural Texture Compression) on
the Shader Model 6.10 LinAlg matrix API. NVIDIA's NRC SDK turned out to run its network on CUDA
instead (see "Neural Radiance Cache"). NTC's D3D12 inference uses LinAlg. Before any LinAlg
network may run, `runtime/rt/rt_linalg.h` checks once, at the first ray-traced frame:

1. **Compile, on every GPU.** It compiles one network layer for `cs_6_10` with the pinned DXC
   1.10. The layer multiplies a vector by a 16x16 half-precision matrix (`dx::linalg::Matrix`,
   thread scope, row-major from a `ByteAddressBuffer`), adds a bias (`MultiplyAdd`) and applies
   ReLU. The runtime compiler adds `-enable-16bit-types` for SM 6.10 profiles; without it
   `dx/linalg.h` fails in `MultiplyAdd`'s bias conversion.
2. **Run and compare, where possible.** Only where the GPU reports SM 6.10 and LinAlg tier 1.0
   (`D3D12_FEATURE_LINEAR_ALGEBRA_SUPPORT` = 77, from the Agility SDK 1.621 header;
   `RenderCaps::Neural`) is the layer run, on weights chosen to be exact in half precision. Its
   16 outputs are read back and compared with the same layer computed in C++ (within 2%).
   `RtScene::NeuralReady()` is true only after that comparison passes.

The RHI gained `CreateLinAlgComputePipeline`: it compiles whatever the GPU, then makes a pipeline
only where `Neural()` holds. Its DXIL is cached as `*_cs610.dxil`. The PIX marker is
"SM 6.10 LinAlg: self-test".

**Verification:**

* `ctest`: `rt_linalg` checks the weights' half encodings and the reference layer. 8 of the 16
  outputs are positive, so ReLU both keeps and clears values.
* RTX 3080 Ti, level 1, path tracing on, current driver. The log says that the test layer
  compiled for cs_6_10 (2872 bytes of DXIL), but the GPU or driver reports no SM 6.10 LinAlg
  tier (shader model 6.9, LinAlg tier 0x0). The Neural Radiance Cache does not depend on this
  check: NVIDIA's SDK runs its network on CUDA (see "Neural Radiance Cache").
* Before it was wired in, I compiled the same layer by hand with `dxc -T cs_6_10`. The DXIL uses
  `linAlgMatrixLoadFromDescriptor`.
* The GPU half of the check has not run yet: this GPU and driver report no LinAlg. It runs
  unchanged on a GPU and driver that report SM 6.10 with LinAlg, for example the RTX 5090 once
  its driver does.

## Neural Radiance Cache (RtNrc)

`graphics.ini RtNrc = on` works with `RtPathTracing`. It also has a PC Settings row on the
Advanced page ("Neural radiance cache"), applied at the next start. The path tracer's samples
stop at NVIDIA's Neural Radiance Cache instead of tracing further bounces. The cache is a small
network that the game trains as it runs. It predicts the light that leaves a point in a given
direction.

**How it runs.** The SDK is NRC 0.16 (`runtime/thirdparty/nrc`; see
docs/third-party-licenses.md):

* `Rhi::RadianceCache` wraps it in the D3D12 backend (`d3d12_radiance_cache.cpp`).
* The SDK owns its buffers and runs its network on CUDA through D3D12 interop. It ships the
  CUDA DLLs it needs, so no CUDA install is required.
* It does **not** use SM 6.10 LinAlg. It runs on the RTX 3080 Ti, which has no LinAlg. It
  needs an NVIDIA GPU; elsewhere it reports itself unavailable and the path tracer runs as
  before.

The shaders' side lives in `runtime/rt/rt_nrc.h/.cpp`. The SDK's `Nrc.hlsli` comes in as a
generated header; its buffers bind as root UAVs u7-u12 (`ComputeBindings::cache_buffers`).
The GI is traced in tiles, and the cache needs whole frames, so a frame runs like this:

| When | Pass (PIX marker) | What |
|---|---|---|
| First tile | `NRC: begin frame`, `NRC: clear paths` | The SDK's frame starts. Every query path and training path starts empty, so pixels no tile traces hold nothing stale. |
| Each tile | `NRC: training paths` | The training grid's points that land in the tile, jittered each frame. Each is traced from its pixel's surface for up to 4 vertices, cosine-sampled. Each vertex is lit as the GI lights its hits: one engine light plus the material's emission. |
| Each tile | `ReSTIR GI: samples and temporal reuse (NRC queries)` | The ReSTIR sample's hit becomes the pixel's query. The query asks for the light leaving that point toward the pixel, without its direct light, which ReSTIR already has. It replaces the further bounces. The path's throughput is the pixel's BRDF over the sample's pdf, before the texture, so the answer is weighed as the resolve weighs the sample. |
| Swap | `NRC: query and train`, `NRC: resolve` | The SDK answers the queries and trains. Each pixel's answer times its throughput goes into the cache light texture, with the surface's distance. |
| Next frame | ReSTIR resolve | The cache light is added to the pixel's light before the texture, and so before the denoiser. It is taken from where the surface was in the last frame, if the distances agree, like the reservoir history. |

The cache's box is ±16384 units around the eye. When the eye leaves its middle half, the box
moves and the cache starts over. Before the SDK reallocates its buffers, the GPU is idled and
the open frame closed. Without that, the game crashed when the camera jumped to the next area
(the first test run).

**Debug view:** `--rt-view nrc` shows the cache light, tone-mapped at 4x.

**Verification** (RTX 3080 Ti, level 1, `RtPathTracing = on`, `RtNrc = on`, 225 s):

* The SDK starts ("Network is successfully initialized").
* The cache is 1728x720 with a 229x95 training grid. About 12,600 frames were queried and
  trained.
* At the camera jump (about 82 s), the cache moved and started over, and the game ran on.
* 57.7 fps, against 58.9 fps with further bounces.
* In the final frame, the picture matches the path tracer without the cache. The mean
  brightness of the frame is 37.3 against 37.6.
* `--rt-view nrc` shows the cache's light around the lamp-lit doorway and the floor below it,
  and next to nothing in the unlit parts of the alley.

* With `--gpu-validation` (150 s, through the camera jump), the D3D12 debug layer reported no
  errors. It gave one new warning, ID 1328: the SDK creates its buffers with an initial state
  that D3D12 ignores for buffers.

**Not yet:**

* The cache's light is one frame late; it follows the reservoirs' reprojection.
* Tuning: see below. Level 1 shows no measurable effect of either setting.

### Neural Radiance Cache: tuning

The SDK takes two settings that depend on the scene. Both are now ini settings, read when the
cache is made, and the cache's log line names them:

| Setting | SDK field | Default | Range |
|---|---|---|---|
| `RtNrcRadiance` | `maxExpectedAverageRadianceValue`: the average radiance of a bright scene, used to scale what the network sees | 1 | 0.01 to 100 |
| `RtNrcFeatureSize` | `smallestResolvableFeatureSize`: the cache's spatial resolution, in world units | 2 | 0.25 to 64 |

**The sweep** (RTX 3080 Ti, level 1, `RtPathTracing = on`, 175 s, frames at 60 s and 110 s
after the load screen):

* Two reference runs had the cache off. The cache runs used radiance 0.25, 1 and 4 at feature
  size 2, and feature sizes 0.5 and 8 at radiance 1. One more run used `--rt-view nrc`.
* **Whole frames tell nothing.** Two references differ by RMS 9.9 (of 255) at 110 s. Most of
  that is the police light's red / blue / off phase. A tutorial hint also shows in two runs.
  At 60 s every run differs by about 68, as the scene is still moving.
* **The lamp-lit doorway and floor** (the right 40% of the frame, below the top 30%), which
  neither reaches:

  | Run | Mean (of 255) | RMS against reference 1 | Bias |
  |---|---|---|---|
  | Reference 2 (cache off) | 60.05 | 1.27 | -0.17 |
  | Radiance 1, feature 2 (the defaults) | 61.53 | 2.07 | +1.31 |
  | Radiance 0.25, feature 2 | 61.52 | 2.04 | +1.30 |
  | Radiance 4, feature 2 | 61.46 | 1.96 | +1.24 |
  | Radiance 1, feature 0.5 | 61.53 | 2.04 | +1.31 |
  | Radiance 1, feature 8 | 61.40 | 1.95 | +1.18 |

  Every setting gives the same picture, within 0.13. The cache adds about 1.3 of 255 (2%)
  over further traced bounces there.
* **GPU frame time** (Reflex's mean of 64 frames, 4 samples a run):
  * cache runs: 12.2 to 12.7 ms;
  * the two references: 10.7 and 12.0 ms.
  No setting stands out.
* **The scale the cache sees.** The `--rt-view nrc` frame at 110 s, with its tone map inverted,
  gives:
  * the cache's light (its answer times the path's throughput) has a mean of 0.012 and a
    99th percentile of 0.20;
  * a third of the pixels have an answer.

  Level 1 is dark, so with radiance 1 the network sees values well below 1. A brighter level
  may want a lower `RtNrcRadiance`, closer to its own average light. Level 1 cannot show it.

**Result.** The defaults stay at 1 and 2. Nothing measured here favours another value, and a
default changed without evidence would be a guess. The two settings let a brighter level be
tuned without a rebuild.

## Neural Texture Compression (`NeuralTextures`)

Material overrides can take a replacement texture as an NVIDIA Neural Texture Compression file,
`mods\materials\<identity>.ntc`, in place of `<identity>.dds`. Such a file stores the texture
as a small network and its latent grids instead of texels. The game decodes it on the GPU the
first time the texture is used ("inference on load"), and the texels then take the path a
DDS replacement takes.

The feature is `graphics.ini NeuralTextures = on` (the default), with a PC Settings row on the
Advanced page, "Neural textures (mods)". It applies at the next start. A `.dds` of the same
identity wins over an `.ntc`.

**Decoding** (`runtime/gpu/d3d12/d3d12_ntc.cpp`, `Rhi::Device::DecodeNeuralTexture`):

* LibNTC 0.10.1 (`libntc.dll`, delay-loaded; see docs/third-party-licenses.md) describes the
  work. The backend does the rest:
  * it makes the B4G4R4A4 latent array, the weight buffer and an RGBA8 output;
  * it records LibNTC's decompression shader on its own command list (PIX marker `NTC: decode
    texture set (Int8)`);
  * it runs the list on the device's queue, waits, and reads the texels back.
* The shader is the **Int8 (DP4a)** one, which runs on any D3D12 GPU. LibNTC's Cooperative
  Vector (LinAlg) path is off: its README marks it testing only, do not ship.
* Decoding does not need CUDA or an NVIDIA GPU. With the Vulkan backend there is no decoder:
  the log says so once and `.ntc` files are skipped.

**Making the files** (`ntc_pack`, built into `build\runtime` when the CUDA zips are present):

```
ntc_pack [--bpp B] [--steps N] [--verify] IN.dds [OUT.ntc]   (or a folder of .dds files)
```

* The input is a 32-bit RGBA/BGRA DDS, as material overrides read it. Block-compressed files
  must be saved uncompressed first.
* The texels are packed as stored (linear), so the game decodes the same bytes it would have
  uploaded.
* Compression trains on CUDA, so it needs an NVIDIA GPU. The CUDA pieces are the
  redistributable zips: nothing is installed.
* `--verify` decodes each file back twice, with LibNTC on CUDA and with the game's own D3D12
  decoder, and reports both against the original.

**Verification** (RTX 3080 Ti):

* `ntc_pack --verify` on a 256x256 test texture (colour gradients, rings, a dark grid) at
  3.75 bits per texel took 7.9 s:
  * LibNTC's CUDA decode: 48.8 dB PSNR against the original.
  * The game's D3D12 decoder: 48.9 dB. The two decodes differ by at most 7 of 255 in any
    channel.
  * The file is 51 KB against 256 KB of texels. On a texture this small the network and
    header weigh more than the 3.75 bits per texel; larger textures come closer to it.
* Level 1, with the 18 alley textures of the earlier checkerboard test replaced:
  * 18 `.ntc` files, 944 KB, against the same 18 textures as `.dds` (4.6 MB).
  * All 18 were "replaced by ... .ntc (neural, 256x256 ...)". The first decode took 181 ms,
    which includes making the pipeline. The others took about 3 ms each.
  * The picture matches the `.dds` run (the walls, the board on the left, the taped doorway's
    inside), apart from the police light's blink phase.
* `--gpu-validation`: no D3D12 errors. The warnings are only the known ID 820 and ID 989.
* ctest: material_overrides covers the lookup: an `.ntc` decoded, a `.dds` winning, a refused
  file, no decoder.

**Limits:**

* **VRAM.** With `NeuralTexturesBc7` (below) a decoded texture takes BC7's video memory, a
  quarter of RGBA8. Neural textures that stay compressed in memory need inference on sample,
  inside the game's own pixel shaders. That is not done.
* One texture per file, top level only, as with `.dds` replacements.
* Decoding waits for the GPU, a few milliseconds per texture, the first time the texture is
  used. `.ntc` files are not read through DirectStorage.

### Neural textures kept as BC7 (`NeuralTexturesBc7`)

`graphics.ini NeuralTexturesBc7 = on` (the default) keeps each decoded `.ntc` texture as BC7,
encoded on the GPU at load, instead of RGBA8. That is 1 byte per texel instead of 4. There is
a PC Settings row on the Advanced page, "Neural textures as BC7", applied at the next start.
Textures whose sizes are not a multiple of 4 stay RGBA8, and the log says so.

**How** (`d3d12_ntc.cpp`). The decode's command list goes on with two more passes, then reads
back the blocks instead of the texels:

* LibNTC's BC7 encoder (`MakeBlockCompressionComputePass`, PIX marker `NTC: encode BC7`)
  reads the decoded RGBA8 texture and writes one `R32G32B32A32_UINT` texel per 4x4 block. The
  BC7 mode buffer is not used: a null view.
* The blocks are copied into a `BC7_UNORM` texture. D3D12 allows that copy, as the two formats
  have the same 128 bits per element.
* LibNTC's image difference pass (`NTC: BC7 against the decode`) compares that texture with
  the decode. The log line reports the result, in dB over the colour channels, for every
  texture.

The blocks then take the path a BC7 `.dds` replacement takes.

The BC7 encoder is a large shader, and the driver's first compile of it took 3.2 s on this
PC; later runs take it from the driver's cache. So the decoder and the encoder's pipelines are
made at start on a background thread (`Rhi::Device::PrepareNeuralTextures`), when the materials
folder has any `.ntc` file. The decode pipeline still waits for the first file, as it comes
from the file's network. Decodes take the decoder's lock, so they wait for the warm-up.

**Verification** (RTX 3080 Ti, the 18 alley textures of the earlier test, level 1):

* `ntc_pack --verify` on one of them gives three results, now with a BC7 line:
  * LibNTC's CUDA decode: 48.22 dB against the original.
  * The game's decode: 48.14 dB against the original.
  * The game's BC7: 46.45 dB against its decode, and 64 KB in video memory against 256 KB.
* In game with `--gpu-validation`, BC7 on:
  * all 18 replaced, each "encoded to BC7 on the GPU", at 46.5 to 46.7 dB;
  * no D3D12 errors or warnings other than the known ID 989.
* In game with BC7 off: the same 18, as RGBA8.
* The two screenshots at the same moment match: the walls, the board, the doorway. The
  police light's blink phase differs.
* Time per texture, decode plus encode, with the validation layer on:
  * about 11 ms with BC7, against 2.6 ms without it;
  * without the validation layer, about 5 ms with BC7.
* The first texture, in the first run, took 3159 ms. In later runs it took 152 ms.
* With the warm-up: "decoder and BC7 encoder ready in 94 ms" at 2.3 s into start-up. The
  first texture then took 99 ms, against 81 ms before BC7, as its decode pipeline is still
  made on use.
* Not checked: a cold driver cache with the warm-up. The cache was not cleared, as it is
  outside the repository.

## Ray tracing pipelines in the pipeline cache

CLAUDE.md §8 asks for every new pipeline to be in the startup pipeline cache. The draw
pipelines were (`docs/phase4-modern.md`, "Shader and pipeline pre-compilation"); the ray
tracing ones were not. That covers the compute pipelines (every trace pass, ReSTIR, the NRD
inputs and composites, NRD's own ReBLUR and SIGMA passes, Photo Mode's depth of field) and the
geometry-capture pipelines. Each was made on first use, in every run, and the HLSL compute
shaders were compiled with DXC each time.

**Measured** (level 1, every RT feature on and path tracing, warm caches otherwise; the
shader-stall log line now also counts compute pipelines):
- 58 compute pipelines took 435 ms a run. The first ray-traced frame stalled for 351 ms
  (46 pipelines), the first gameplay frame for 79 ms (11).
- The capture pipelines were about 1 ms in all.

**What is new** (`runtime/gpu/d3d12/d3d12_device.cpp`):
- **Compute DXIL on disk.** `CreateComputePipeline` keeps its DXIL in `shader_cache/shaders`
  as `<XXH3 of the HLSL>_cs65.dxil`, read ahead at launch with the other cached shaders.
- **Compute pipelines in the library.** Both kinds of compute pipeline (the bindless ones and
  NRD's fixed-binding ones) are loaded from, or stored in, `pipelines.d3d12lib`.
  - The library name hashes the DXIL and the root signature, so a changed root signature makes
    new names.
  - Fixed-binding root signatures are made once per distinct blob and shared, so that the
    prebuild and `CreateFixedComputePipeline` use the same object. NRD's tiles share their
    pipelines' state that way too.
- **`compute.manifest`** lists each compute pipeline with its DXIL and root signature blob
  (deduplicated). It is written with the library. At launch the prebuild thread loads each
  listed pipeline from the library, after the draw pipelines.
  - Entries made with the bindless compute root of another version are skipped.
  - The file is used only when the library itself was loaded (same driver and version).
- **Capture pipelines** (stream output) are in the library and `pipelines.manifest` like the
  draw pipelines. An entry with no pixel shader is a capture pipeline, rebuilt with the
  capture stream-output layout.
- `Rhi::Device::TakeComputeWork` reports the time spent making compute pipelines, for the
  shader-stall log line.

**Result** (the same run, second launch):
- Compute pipelines: 58 in 1 ms, down from 435 ms. "pre-built 143 pipelines (29 of them
  compute) in 486 ms" on the background thread, done before the first menu.
- The first ray-traced frame logs no stall. The first gameplay frame stalls 3.0 ms, as with ray
  tracing off.
- `--gpu-validation`, every RT feature, DLSS Ray Reconstruction: no debug-layer messages apart
  from the known ID 820 (no 970 / 972 pipeline-library mismatches).

**Limits:**
- **First run.** A first run on a machine still compiles each RT compute shader with DXC when
  it is first used, as the vertex shaders are. The RT shaders are not compiled at launch the
  way the pixel shaders are.
- **New combinations.** A combination of settings not used before makes its pipelines once:
  for example the Ray Reconstruction resolve, 102 ms the first time.

## DirectStorage for /mods/ texture packs (`DirectStorage`)

graphics.ini `DirectStorage = on` (default; PC Settings, Ray Tracing page, "Mods via
DirectStorage"; applied at the next start). The replacement textures of material overrides
(`mods\materials\<identity>.dds`) are read with Microsoft DirectStorage 1.4.0, in the
background, instead of with a blocking read while the frame is being recorded.

### How it works

- `Rhi::FileStreamer` (rhi.h): queue a file read into memory, submit, poll. The D3D12 backend
  makes one with DirectStorage (`gpu/d3d12/d3d12_direct_storage.cpp`): one file-source queue
  with memory destinations and a 512-entry status array. `dstorage.dll` is loaded at run time;
  without it, or in a build without the SDK, the streamer is null and files are read directly
  as before (logged).
- `MaterialOverrides::Find` queues the `.dds` read and returns the entry as pending. The
  texture keeps the title's own texels meanwhile. Each frame the texture is used,
  `Poll` checks the read; once it is done the DDS is parsed and the texture is uploaded again
  with the replacement. The material `.ini` files are small and still read directly.
- The log names each replacement with the time from request to ready, and a running
  average every 50.

### Verification

- `material_overrides` ctest: a fake streamer; the entry is pending, stays pending while the
  read is in flight, then carries the file's texels.
- In game (scratch pack of 18 checkerboard DDS files, `--gpu-validation`): "DirectStorage:
  file reads for /mods/ through a DirectStorage queue"; all 18 replaced "read by DirectStorage"
  in 40-380 ms from request to ready (the first batch includes DirectStorage's start-up and
  the level load); the checkerboards show on the walls, doorway and board as with direct
  reads; no debug-layer errors.

### Limits

- Reads go to memory and the upload goes through the renderer's normal texture upload; there
  is no GPU decompression (GDeflate) and no read straight into the D3D12 resource. Packs are
  plain DDS files; a GDeflate pack format would be needed for that.
- A texture whose replacement is still being read shows the title's texture for those frames.
- The time logged runs until the texture is next used, so it overstates the read itself.
