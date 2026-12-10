# Phase 5 wrap-up: ray tracing and path tracing

This page checks Phase 5 against CLAUDE.md §5.4 and §10. The details, measurements and
verification logs for each item are in `docs/phase5-rt.md`, under the section named in the
table. Every commit was built with clang-cl (RelWithDebInfo) with no new warnings, and all 9
ctest tests passed.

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

## Not done in Phase 5

- **FSR Radiance Caching.** Left out on the coordinator's plan. (FSR Ray Regeneration, listed
  here at first, has since been added from the FSR SDK release already pinned.)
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
  - Photo Mode does not pause sound.

## Open questions for you

1. **Push:** main is ahead of origin by the Phase 5 commits, this page included. They are
   ready for you to push.
2. **FSR Ray Regeneration:** added since (you chose it). It still needs a look on a Radeon RX
   9000 series card, which this machine does not have.

## Next

Phase 6 (the Vulkan backend) starts only on your go-ahead.
