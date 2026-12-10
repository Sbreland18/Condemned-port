# Phase 5: notes carried forward

Work decided in earlier phases that belongs to Phase 5 (CLAUDE.md §10).

## DirectStorage for `/mods/` texture-pack streaming

Deferred from Phase 4 by Spencer's decision (9 December 2026, "Defer to Phase 5 mods").
The measurement is in `docs/phase4-modern.md`, "DirectStorage: measured, deferred to Phase 5".

- **Why not now.** The game's own loads are not disk-bound. Level 1 reads 48 MB in about
  10 ms of `ReadFile` time; the rest of its 1.6 s load is the game's own work. Its data is not
  GPU-compressed, so GPU decompression has nothing to do.
- **When.** With the hash-based PBR material overrides (CLAUDE.md §5.4) and large replacement
  texture packs loaded from `/mods/`. There the port, not the game, decides how textures are
  read and decompressed.
- **What.** Stream the pack textures with DirectStorage async I/O, preferably GPU-compressed
  (GDeflate), straight into D3D12 resources, without stalling the game thread. This goes
  through the RHI, with the D3D12 parts in `/runtime/gpu/d3d12/` (CLAUDE.md §2).
- **Done** (Spencer approved fetching 1.4.0 on 10 December 2026): see
  `docs/phase5-rt.md` "DirectStorage for /mods/ texture packs". GPU decompression is not used
  yet (its "Limits").
- **Package.** `Microsoft.Direct3D.DirectStorage` on NuGet, pinned to 1.4.0 (November 2026),
  which needs no licence acceptance. It is fetched by `tools/fetch_sdks.py` into a
  git-ignored folder and recorded in
  `docs/third-party-licenses.md`, as the other SDKs are.

## Capability tiers and the Agility SDK (Phase 5 additions, CLAUDE.md §5.4)

`runtime/gpu/render_caps.h` gathers what the GPU can do when the device is created and picks
the rendering tier:
- **Full** (tier 1): GeForce RTX 50 with DXR and DLSS.
- **Ray traced** (tier 2): any other GPU with DXR 1.1 (or Vulkan ray queries).
- **Raster** (tier 3): everything else.

graphics.ini `RenderTier` (auto, full, ray_traced, raster; PC Settings > Advanced) caps the
choice. A tier the GPU cannot run falls back to the next one down. Raster turns every
ray-traced effect off (`RtScene::Available`). The choice logic is tested by `render_caps` in
ctest, with RTX 50 names, an RTX 3080 Ti, an RX 9070, a GTX 1060 and each cap.

The D3D12 backend queries these, numbered as in the Agility SDK 1.621 `d3d12.h`:
- the highest shader model, up to 6.10;
- `D3D12_FEATURE_LINEAR_ALGEBRA_SUPPORT` (77), for SM 6.10 LinAlg;
- the ray-tracing tier: 1.2 means Shader Execution Reordering and Opacity Micromaps;
- `D3D12_FEATURE_D3D12_OPTIONS22` (65), whether SER actually reorders.

The Vulkan backend reports ray queries only; DXR 1.2 and LinAlg are D3D12 features.

**Agility SDK 1.621.0** (`AgilitySdk = on`, Advanced page) is loaded from the `D3D12` folder
next to the executable. `d3d12.dll` is delay-loaded, so the setting, read first, can lower the
exported version to 1, and then Windows's own runtime is used.

Startup log on the RTX 3080 Ti (driver with DXR 1.2), Agility on:

    D3D12: runtime ...\build\runtime\D3D12\D3D12Core.dll
    Capabilities (D3D12, NVIDIA GeForce RTX 3080 Ti, NVIDIA; Agility SDK 621):
      ray tracing: yes (DXR tier 1.2); shader model 6.9
      DXR 1.2: Shader Execution Reordering yes (API only, no reordering on this GPU), Opacity Micromaps yes
      SM 6.10 LinAlg (neural rendering): no (needs SM 6.10: the Agility SDK runtime and a driver with it)
      DLSS: yes, Ray Reconstruction yes, DLSS 5 files not supplied
      tier 2 (ray traced + neural where supported) (RenderTier = auto)

With `AgilitySdk = off`: `C:\WINDOWS\SYSTEM32\D3D12Core.dll`, shader model 6.8, the rest the
same. The public driver stops at SM 6.9, and SM 6.10 / LinAlg on NVIDIA need its developer
driver. The same opening scene with ray tracing on looked the same either way.

On the Advanced page, Right on "Rendering tier" wrote `RenderTier = full` and the checkbox
wrote `AgilitySdk = off` to the scratch graphics.ini ("2 of 2 rows").

## Graphics presets: Auto, Ultra, High, Medium, Low

graphics.ini `Preset`, also on PC Settings > Graphics > "Preset" (`runtime/gpu/graphics_preset.h`).
The row below it, "Detected GPU", shows the card that was found.

- **auto** (what a new graphics.ini starts with): at every start, while it stays selected, the
  GPU is read and a level is picked. The menu shows it as "Auto (High)" and so on.
- **ultra / high / medium / low**: that level's settings, for this GPU (the upscaler follows the
  vendor).
- **steam_deck**: the Steam Deck preset from Phase 6. Auto picks it on a Deck.
- **custom**: changes nothing. Changing any setting a preset writes (upscaler, its mode, dynamic
  resolution, a ray-traced effect...) makes the preset custom, so a hand-made choice is never
  overwritten at the next start. A graphics.ini written before this change has no auto line and
  stays as it was.

What is read (`Rhi::RenderCaps`, from the backend at start): vendor, adapter name, dedicated
video memory (D3D12 `DedicatedVideoMemory`, Vulkan device-local heaps), and whether the GPU
traces rays (DXR 1.1 / Vulkan ray query). The DXR 1.2 and SM 6.10 tiers are logged with the
rendering tier but do not change the level yet: nothing they enable (SER, OMM, NRC, NTC) is on
by default.

| Level | Picked when | Ray tracing | Denoising | Upscaler mode | Dynamic res. |
|---|---|---|---|---|---|
| Ultra | ray tracing, and RTX 50, or RTX 40 with 15 GB+ | all hybrid effects + **path tracing** | NRD + DLSS RR (NVIDIA) / FSR Ray Regeneration (AMD) | Quality | off |
| High | ray tracing and 9.5 GB+ | shadows (soft), AO, reflections, GI, ReSTIR, static cache | as Ultra | Quality | off |
| Medium | 5.5 GB+ | shadows and AO (where the GPU traces rays) | NRD | Balanced | 60 fps |
| Low | anything else | none | none | Performance | 60 fps |
| Steam Deck | its APU (`Custom GPU 0405` / `0932`) or `SteamDeck=1` | none | none | FSR Quality | 60 fps |

Upscaler: DLSS on NVIDIA where Streamline offers it, XeSS on Intel, FSR on everything else.

Effects that the renderer sets up at start (the ray-traced effects, the upscaler) take effect
at the next start when a preset is picked in the menu, as they do when changed by hand.

Testing without the hardware: `--simulate-gpu NAME` (rtx5090, rtx3080ti, rx9070, arcb580,
gtx1060, steamdeck) makes detection use that GPU's capabilities. Everything else still runs on
the real GPU.

Verified (2026-12-10, scratch config):
- RTX 3080 Ti (real, 12 GB, D3D12): High, with DLSS Quality and all hybrid effects, no path
  tracing;
- simulated: RTX 5090 → Ultra (path tracing on), RX 9070 → High (FSR, Ray Regeneration),
  GTX 1060 → Medium (no ray tracing), Steam Deck → its own preset (Vulkan, FSR, DRS 60);
- the menu: "Auto (High)" / "RTX 3080 Ti" (and "Auto (Ultra)" / "RTX 5090" simulated);
  stepping the row to Ultra, High and Medium wrote each level; changing Upscaler mode by hand
  turned the row to Custom;
- `graphics_preset` (ctest): each simulated GPU's level and each level's settings.

## Element masks: HUD-less colour, HUD and arms (`MaskBuffers`)

PC Settings > Advanced > "HUD and arms masks" (graphics.ini `MaskBuffers`, read each frame, off by
default). Code: `runtime/gpu/element_masks.h/.cpp`. Per frame, at the display size, it builds:

* **HUD-less colour**: the frame after post-processing but before the HUD was drawn. It is tagged
  for Streamline as `kBufferTypeHUDLessColor` on viewport 0, valid until present.
* **Masks**: r = HUD, g = first-person arms and weapon, b = either.

**Where the HUD starts.** I traced level 1 (frame 15001, `--trace-draws`). After the scene colour is
resolved, every post-processing draw samples a texture the title resolved: the bloom chain, the
composite and the large post shader. The HUD's draws sample only ordinary textures: XUI's quads and
the health bar. So the first such draw in each predicated tile copies that tile's rectangle (three
rectangles a frame). The HUD mask is where the final picture differs from that copy. A
post-processing draw over a tile after its HUD began is logged as a warning; none occur in level 1.

**The arms.** They are drawn with their own camera (near plane 0.01, against the scene's 4.3;
`patches/scene_camera.cpp`). The per-object motion shader knows the scene camera's near plane, and
compares it with the draw's own (clip w − z), then writes the flag to the motion target's w. The
masks read the flag from the scene buffers' copy. With the masks on, the scene's draws use the motion
variants even without an upscaler.

**Checks** (`--scene-view masks`: the frame dimmed, the HUD red, the arms green):

* Level 1, DLSS on: only the health bar shows red. In that view the player holds nothing, so no
  green shows.
* Self-check with a wrong near plane (temporary, not committed): every scene pixel turned green.
  That confirms the flag reaches the mask from both the upscaler and no-upscaler paths.
* PIX markers: "Element masks: HUD-less copy", "Element masks".

## DLSS 5: your own files (`Dlss5`)

PC Settings > Advanced > "DLSS 5 (your own files)" (graphics.ini `Dlss5`, off, next start). The
port ships no DLSS 5 files and never downloads any. The slot is the folder `dlss5\` beside
`Condemned.exe` (`runtime/gpu/dlss5_slot.h`). It opens only when all of these hold:

* the setting is on;
* the folder holds files;
* the GPU is a GeForce RTX 50;
* DLSS is available through Streamline.

When it opens, the folder is added to Streamline's plugin paths, and the port asks Streamline whether
`kFeatureDLSS_NR` is supported, then logs the answer. Streamline 2.14.16 has no DLSS 5 interface, so
nothing is evaluated, and I have not guessed at an API. Streamline checks each plugin's signature, so
files that are not NVIDIA-signed do not load. The menu row and `--caps` show:

* "not supplied";
* "present, not loaded";
* "present, feature reported by Streamline".

The masks above are the inputs it would take. `RenderCapsTest` checks the gates.
