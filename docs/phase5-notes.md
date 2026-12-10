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
