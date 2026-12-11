# Phase 5 wrap-up: ray tracing and path tracing

This page checks Phase 5 against CLAUDE.md §5.4 and §10. The details, measurements and
verification logs for each item are in `docs/phase5-rt.md` (or `docs/phase5-notes.md`, marked
"notes"), under the section named in the table. Every commit was built with clang-cl
(RelWithDebInfo) with no new warnings, and ctest passed (9 tests at the first wrap-up, 14 now).

The first version of this page covered the first CLAUDE.md. The updated CLAUDE.md (f652f18)
added DXR 1.2, SM 6.10 neural rendering, a DLSS 5 scaffold and the capability tiers. Those are
the second table, "Additions from the updated CLAUDE.md".

## Checklist against CLAUDE.md

| CLAUDE.md Phase 5 item | State | Where (phase5-rt.md section) |
|---|---|---|
| BLAS/TLAS from the D3D12 renderer's draws | Done: one BLAS of the frame's draws, rebuilt each frame (skinned and moving meshes included), plus a cache of still geometry | Milestone 1; Static geometry cache |
| Instance masks | Done for opaque (1), alpha-tested (2) and cached (4) geometry. No separate viewmodel or emissive masks | Milestone 3: AO; Shadows follow-up; Static geometry cache |
| The engine's light list as ray-traceable lights | Done: point and spot lights, the projectors as round cones | Milestone 2 |
| Hybrid RT: shadows, reflections, AO, GI | Done: `RtShadows` (hard or soft), `RtReflections`, `RtAo`, `RtGi` | Milestone 3 sections |
| ReSTIR GI | Done (`RtRestir`, on by default) | ReSTIR GI |
| Full path tracing (multi-bounce diffuse and specular) | Done (`RtPathTracing`, `RtBounces`) | Path tracing |
| ReSTIR DI | **Not done**: nothing to resample with a handful of engine lights a scene | ReSTIR GI, Limits |
| NRD (ReBLUR) | Done: diffuse, diffuse and specular, and SIGMA for soft shadows | Denoising; Denoising reflections and shadows |
| DLSS Ray Reconstruction | Done, with the specular guides (albedo, roughness, hit distance) | Denoising; Denoising reflections and shadows |
| FSR Ray Regeneration | Added after this page was first written (`RtRayRegeneration`): with `Upscaler = fsr` on Radeon RX 9000 series and later, NRD elsewhere. Not yet seen running (no such card here) | FSR Ray Regeneration |
| FSR Radiance Caching | **Not done** (see below) | — |
| PBR material overrides from `/mods/` | Done (`MaterialOverrides`): roughness, metallic, emissive by texture hash | Material overrides |
| DirectStorage streaming of `/mods/` texture packs (carried over from Phase 4) | Done (`DirectStorage`), without GPU decompression | DirectStorage for /mods/ texture packs |
| Photo Mode | Done: free camera, frozen world, FOV, depth of field, HUD toggle | Photo Mode |
| PIX markers on every pass | Done: BLAS/TLAS builds, each trace pass, each NRD dispatch, composites, upscaler | each section |
| Raster fallback (CLAUDE.md §2) | Done: every RT feature is off by default and behind its own flag; checked below | — |

## Additions from the updated CLAUDE.md

| CLAUDE.md item | State | Where |
|---|---|---|
| Agility SDK 1.621+, capability check at start (SM 6.10, LinAlg, DXR 1.2, Streamline) | Done: Agility SDK 1.621 runtime beside the exe; every capability logged once at start and shown on the Advanced page | notes: Capability tiers and the Agility SDK |
| Graceful fallback tiers (RTX 50 / other RT / older) | Done: tier chosen from the checks; Auto preset picks settings from it | notes: Capability tiers; Graphics presets |
| DXR 1.2 Shader Execution Reordering | Done (`RtSer`): ReSTIR GI sample pass as a ray generation shader with reorder calls. The 3080 Ti accepts them but does not reorder; the speed-up needs RTX 40/50 | DXR 1.2 |
| DXR 1.2 Opacity Micromaps | Done (`OpacityMicromaps`): whole-triangle states for alpha-tested geometry. Subdivided micromaps not done | DXR 1.2 |
| SM 6.10 LinAlg | Done: compiled with DXC 1.10 on every GPU, run and self-tested where the GPU has a LinAlg tier. The 3080 Ti has none (SM 6.9) | SM 6.10 LinAlg |
| Neural Radiance Caching | Done (`RtNrc`) with NVIDIA's NRC 0.16 SDK. It runs on CUDA, not LinAlg, so it works on the 3080 Ti; NVIDIA GPUs only | Neural Radiance Cache |
| Neural Texture Compression | Done (`NeuralTextures`): `.ntc` material overrides, decoded on the GPU at first use with LibNTC 0.10.1's Int8 (DP4a) shader, on any D3D12 GPU. `ntc_pack` makes them on CUDA from the no-install CUDA 13.3.1 zips. Saves disk, not VRAM yet (decoded to RGBA8) | Neural Texture Compression |
| DLSS 5 scaffold, gated on RTX 50 and your own files | Done (`Dlss5`): the `dlss5\` slot is checked and logged. Streamline 2.14.16 has no DLSS 5 interface, so nothing more is called; no leaked files, no guessed API | notes: DLSS 5 |
| Element / exclusion masks (HUD, viewmodel) | Done (`MaskBuffers`): HUD-less colour, HUD and arms masks; `--scene-view masks` | notes: Element masks |
| Developer controls for DLSS 5 intensity and grading | **Not done**: no interface to pass them to | — |

Every RT feature has a `graphics.ini` key and, apart from `RtLightRadius` and `RtBounces`, a
PC Settings row on the Ray tracing page.

## Final checks (this page's commit)

Level 1 alley, RTX 3080 Ti, scratch save and config folders, at 160 s into the scripted run.

**Debug layer, every RT feature on** (`--gpu-validation`; RtShadows (soft), RtAo,
RtReflections, RtGi, RtPathTracing, Upscaler = dlss with Ray Reconstruction, a glossy-metal
material pack, DirectStorage):
- No D3D12 errors, corruption messages or warnings apart from the known ID 820 (×5, clears).
- No new runtime warnings: the log's warnings are the known kernel and null-GPU ones.
- NRD's ReBLUR and SIGMA instances were created and the frames were upscaled.

**Raster with RT off** (`--gpu-validation`, every Rt key off):
- No D3D12 messages apart from ID 820 (×5).
- No NRD, BLAS or TLAS work in the log.
- The picture is the game's own: hard stencil shadows, the lamp-lit doorway, the red light on
  the far wall.

**ctest:** 9/9 passed.

## Final checks for the additions

Level 1 alley, RTX 3080 Ti, scratch config folders, 160 s into the scripted run.

**Everything on** (`--gpu-validation`; soft shadows, AO, reflections, GI, path tracing,
Neural Radiance Cache, SER, opacity micromaps, element masks, DLSS Ray Reconstruction):
- No D3D12 errors or corruption messages. Warnings: ID 820 and ID 989 (both known), and ID
  1328, which comes from the NRC SDK creating buffers with an initial state D3D12 ignores.
- The log shows each feature at work: SER's ray generation pass, the micromap array (1515
  alpha-tested triangles, 88 opaque), the cache training, the masks copied, Ray
  Reconstruction upscaling.
- 36.9 fps with the debug layer on; the picture is the path-traced alley.

**Raster only** (`--gpu-validation`, every Rt key off): only ID 820 and ID 989. No BLAS,
TLAS, NRD or cache work in the log.

**ctest:** 14/14 passed.

**Neural Texture Compression** (its own runs): 18 alley textures as `.ntc` decoded in game
(about 3 ms each), with the same picture as the same textures as `.dds`. With
`--gpu-validation`, only ID 820 and ID 989. `ntc_pack --verify`: the game's decoder is within
7 of 255 of LibNTC's CUDA decode, at 48.9 dB against the original.

## Not done in Phase 5

- **FSR Radiance Caching.** Left out on the coordinator's plan. (FSR Ray Regeneration, listed
  here at first, has since been added from the FSR SDK release already pinned.)
- **Neural textures in VRAM.** `.ntc` files are now decoded and then encoded to BC7 on the GPU
  at load (`NeuralTexturesBc7`, docs/phase5-rt.md). That is a quarter of RGBA8's memory. Keeping
  them compressed in memory needs inference on sample, inside the game's pixel shaders.
- **DLSS 5 itself.** Waits for NVIDIA to publish a DLSS 5 interface in Streamline. The
  slot and masks are ready.
- **LinAlg on this GPU.** The 3080 Ti reports no LinAlg tier, so the self-test has only
  compiled here, not run. It needs an RTX 50, RX 9000 or Battlemage card with a driver that
  reports SM 6.10.
- **ReSTIR DI.** Direct light comes from the engine's own raster lighting (or the traced
  shadows). With a handful of lights a scene there is nothing to resample yet.
- **The engine's culling is not widened.** Geometry the camera has never seen is not in the
  BVH. The static geometry cache keeps still geometry once seen, but moving geometry and
  instances of shared meshes off screen cast no traced shadow.
- **Path tracing replaces the GI only.** The game's raster direct lighting stays; bounces after
  the first hit are diffuse.
- **RT pipelines in the startup pipeline cache** (CLAUDE.md §8): done after this page was
  first written. See phase5-rt.md, "Ray tracing pipelines in the pipeline cache". A first run
  still compiles the RT compute shaders when first used.
- **Smaller loose ends** (each listed under its section's Limits):
  - The first-person arms' own camera is not checked against the BVH.
  - A box of two draws around the camera in the intro cutscene is not identified.
  - Materials and reflections use the texture at fetch constant 0.
  - Soft shadows use one light size for every light. Their shimmer was cut by a history per
    light, added after this page was first written (phase5-rt.md, "Soft shadows: a history
    per light").
  - (Fixed since) Blocky fireflies around emissive surfaces with path tracing and Ray
    Reconstruction: see phase5-rt.md, "Ray Reconstruction: no blur before it".
  - DirectStorage reads to memory, with no GPU decompression (GDeflate).
  - (Fixed since) Photo Mode does not pause sound: see docs/open-items.md.

## Open questions for you

1. **Push:** main is ahead of origin by the Phase 5 additions (d32812e to this page). They are
   ready for you to push.
2. **Hardware checks I can't do here:** SER's speed-up (RTX 40/50), the LinAlg self-test
   running (RTX 50 / RX 9000 / Battlemage), FSR Ray Regeneration (RX 9000). Your 5090 can
   cover the first two.

## Next

Phase 7 (the launcher).
