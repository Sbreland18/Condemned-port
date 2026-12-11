# Phase 4 wrap-up: PC modernization and quality of life

This page checks Phase 4 against the list in CLAUDE.md §10. The details, measurements and
verification logs for each item are in `docs/phase4-modern.md`, under the section named in the
table. Every commit was built with clang-cl (RelWithDebInfo) with no new warnings, and all 8
ctest tests passed.

## Checklist against CLAUDE.md

| CLAUDE.md Phase 4 item | State | Where (phase4-modern.md section) |
|---|---|---|
| Unlocked frame rate | Done | Milestone 1 |
| Ultrawide (Hor+, menus centred) | Done | Milestone 2 |
| HDR10 (peak brightness and paper white, automatic or set) | Done | Milestone 3 |
| Borderless, VRR, background FPS cap, pause on focus loss | Done | Milestone 4 |
| DirectStorage | **Deferred to Phase 5** (your decision): loads are not disk-bound | DirectStorage: measured, deferred |
| PSO pre-compilation | Done: pipelines and shaders are cached; first-run stall at level 1 cut from 799 to 104 ms | Shader and pipeline pre-compilation; First-run shader stutter |
| Motion vectors (camera and per object), linear depth, normals | Done | Scene buffers; Per-object motion vectors |
| DLSS / FSR / XeSS upscaling, upscaler modes | Done (super resolution and anti-aliasing) | AMD FSR; Intel XeSS; NVIDIA DLSS; Upscaler modes |
| Dynamic resolution with a target frame rate | Done | Dynamic resolution |
| Reflex / Anti-Lag 2 | Done | NVIDIA Reflex; AMD Anti-Lag 2 |
| Post-processing toggles | Done for the effects the game has: head bob, camera shake, damage blur, bloom, letterbox | Effect toggles |
| Accessibility | Partly done: colour filter, subtitle size | Accessibility page |
| Telemetry overlay (FPS, frame times, 1% / 0.1% lows, VRAM) | Done | Performance overlay |
| Native PC Settings menu (graphics, controls, audio, accessibility) | Done | Native PC Settings menu; Controls & Audio page |

Performance work outside the list:

- **Draw translation CPU cost:** level 1 went from 52-56 to 81 fps.
- **Frame pacing:** 128 frame-time spikes in the menus went to 0.

## Not done in Phase 4

- **Frame generation** (DLSS, FSR, XeSS), the **Intel XeSS Low Latency** mode, and **DLSS Ray
  Reconstruction**:
  - Frame generation (with XeLL for XeSS's) was added afterwards, on 2026-12-11. See
    docs/phase4-modern.md "Frame generation"; the notes below are from before it.
  - Frame generation and XeSS Low Latency were not added in Phase 4.
  - Ray Reconstruction belongs with the Phase 5 denoising work.
  - Why not: the upscalers, Reflex and Anti-Lag 2 came first. The pinned SDK files
    (`tools/fetch_sdks.py`) cover upscaling only, and frame generation changes the present
    path itself. Every Phase 4 timing was measured without it.
  - What frame generation would take: for each vendor, its frame-generation library, pinned
    and fetched like the others:
    - DLSS: Streamline's DLSS-G plugin, GeForce RTX 40 series and newer only.
    - FSR: the FidelityFX SDK's frame generation, with its replacement swap chain.
    - XeSS: XeSS-FG.
    - Inputs, mostly there already: the 3D scene before the HUD is drawn (kept apart for the
      upscaler modes), depth, motion vectors, and the HUD and menus as a separate image.
    - Frame pacing and the overlay would then be measured again with generated frames.
  - What XeSS Low Latency would take: the XeLL library from the XeSS SDK, pinned at the same
    release. Its sleep and markers go where Reflex's and Anti-Lag 2's already sit, in VdSwap
    (`Presenter::OnSwapIssued`). The LowLatency setting would select it on Intel GPUs.
    XeSS-FG requires XeLL, so XeLL comes first.
- **Accessibility options the game gives nothing to build on:**
  - Motion blur, film grain, chromatic aberration, vignette and depth of field: the game has
    none of these effects to switch off.
  - Aim and crouch hold-vs-toggle: the game has no such actions.
  - Speaker labels and directional captions: the subtitle line carries only its text.
  - Subtitle background: the HUD has no element for one.
- **Hold-vs-toggle for sprint and block:**
  - The actions exist, but scripted runs could not show whether they are held or pressed.
  - Not added, so the controls are not broken by a guess.
  - It needs a short manual check with a controller.
- **Smaller loose ends** (each listed under its section):
  - Reflex's ping message and flash indicator.
  - Microcode-to-HLSL translation is not cached.
  - Three shaders that DXC rejects in the first-run prebuild. None has been drawn in any run.

## Open questions for you

1. **Rolling backups:** add a total cap on backups? The current limit is per save (see my
   earlier report).
2. **Test backup folders:** answered: you chose to keep the 165 folders. They stay, and the backup
   limit stays per save.
3. **Push:** main is ahead of origin by the Phase 4 commits from 4746273 on, this page included.
   They are ready for you to push.

## Next

Phase 5 (ray tracing and path tracing) starts only on your go-ahead. The notes carried
forward are in `docs/phase5-notes.md` (DirectStorage for `/mods/` texture packs).
