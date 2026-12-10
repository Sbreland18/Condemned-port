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
