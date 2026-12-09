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
- **Coverage.** About 1/3 of the light groups are traced (log: `Ray-traced shadows: N light
  groups traced, M kept the game's shadow volumes`).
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
  not show.
- **Hard shadows.** Shadows are hard-edged, like the volumes. Soft shadows (several rays, light
  size) and denoising come with the denoiser milestone.
- **Object volumes.** Groups whose first volume is an object's (not world geometry) keep the
  game's volumes. Finding their light through the object's transform is a later step.
- **Pipeline cache.** The three new pipelines are created on first use and are not in the
  pipeline cache yet.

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
  The alpha-tested fence and litter no longer occlude, either for AO or for shadows.
