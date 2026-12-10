# Phase 6 wrap-up: the Vulkan backend, Linux and Steam Deck

This page checks Phase 6 against CLAUDE.md §1, §8, §5.5 and §10. The details, measurements and
verification logs are in `docs/phase6-vulkan.md`, under the section named in the table. Every
milestone commit was built with clang-cl (RelWithDebInfo) with no new warnings, and all 9 ctest
tests passed.

| Commit | Milestone |
|---|---|
| 17443e2 | 0. `Backend` switch, RHI audit, Vulkan skeleton, plan |
| b824d2c | 1. Device, swap chain, frame loop |
| 9f400d4 | 2. Raster: the game's draws and shaders as SPIR-V |
| 2253b0c | 3. Present pass, HDR10, overlay, capture |
| d9f1312 | 4. Ray tracing on Vulkan (Phase 5's features) |
| 183c8ce | 5. Pipeline cache, upscalers, low latency |
| 6bfceda | 6. Linux / Steam Deck readiness, host-only build, Steam Deck preset |
| 3efce6a | 6. Fixes from the first Linux compile |

## Checklist against CLAUDE.md

| CLAUDE.md Phase 6 item | State | Where (phase6-vulkan.md section) |
|---|---|---|
| `/runtime/gpu/vulkan/` behind the existing RHI, no game-side rendering changes | Done. `command_processor*.cpp`, `runtime/rt/` and `patches/` did not change for it; the RHI gained only what both backends implement | RHI audit; Milestones 1–3 |
| The menus and levels drawn as on D3D12 | Done: side-by-side captures match apart from the flashing police light | Verification of milestone 2 |
| Present pass, HDR10, colour filters, overlay, `--capture-output` | Done | Verification of milestone 3 |
| Phase 5 on Vulkan: BLAS/TLAS, ray queries, stream output, NRD, every `Rt*` setting | Done, except FSR Ray Regeneration (no Vulkan denoiser in FSR SDK v2.4.0; NRD denoises instead) | Verification of milestone 4 |
| Pipeline cache (CLAUDE.md §8: every pipeline pre-built) | Done: `VkPipelineCache` with the same startup builder as D3D12 | Verification of milestone 5 |
| FSR, XeSS, DLSS (Super Resolution and Ray Reconstruction), Reflex | Done on Windows | Verification of milestone 5 |
| Anti-Lag 2 | Added (`VK_AMD_anti_lag`), **untested**: no AMD GPU here | Verification of milestone 5 |
| Debug markers (CLAUDE.md §8) | Done: `VK_EXT_debug_utils` labels on the same passes as D3D12's PIX events | Milestone 3 |
| Native Linux build (`clang++`) | Done for the host-only build: compiles with no warnings in the port's code and its tests pass on Ubuntu 24.04 / clang 18 (cloud build). The full game build needs the recompiled code, which only exists on this PC | Milestone 6: Linux and Steam Deck; Verification of milestone 6 |
| Steam Deck 16:10 preset (CLAUDE.md §5.5) | Done: `Preset = steam_deck`, PC Settings > Graphics > Preset. The picture stays 16:9 with bars on a 16:10 screen | Milestone 6 |
| macOS through MoltenVK | **Not done** (see below) | RHI audit notes what MoltenVK lacks |

`Backend` has a `graphics.ini` key and a PC Settings row ("Vulkan API (restart)"); the preset
has both too. D3D12 stays the default on Windows; outside Windows Vulkan is the only backend.

## Final checks (this page's commit)

On Windows, RTX 3080 Ti, scratch save and config folders, New Game into the level 1 alley:

- **Build:** clean, no warnings (`b435.log`). **ctest:** 9/9 (91.6 s).
- **Host-only build** (`-DCONDEMNED_HOST_ONLY=ON`): clean, ctest 5/5.
- **Vulkan and D3D12**, both with the Steam Deck preset's settings (FSR 3.1.6 Quality, dynamic
  resolution at 60, VSync, 60 fps cap): the same alley picture at 160 s on both, at 60 fps,
  exit code 4 (the test watchdog) on both. With `--gpu-validation` on Vulkan, only AMD's
  known storage-format warnings in FSR's own shaders.
- **Linux** (cloud build, host-only): no errors or warnings in the port's code, ctest 4/4,
  including the present shaders compiled to SPIR-V through the Linux DXC.

## Not done in Phase 6

- **The game has not run on Linux or a Steam Deck.** The Linux halves of the host layer
  (threads, files, guest memory, crash handler), SDL audio and the SDL Vulkan surface compile
  and link, but running them needs the game data and recompiled code, which stay on this PC.
  This is the next thing to do on a Linux machine or a Deck.
- **macOS.** Not started. MoltenVK has no transform feedback (the ray-tracing scene capture
  would fall back as on a GPU without RT), its ray-query support is unchecked, and the host layer's
  POSIX half would need a macOS guest-memory mapping (no `memfd`).
- **On Linux, no upscalers and no NRD.** The FSR, XeSS and Streamline SDKs ship Windows DLLs;
  NRD's build runs `dxc.exe`. The preset's `Upscaler = fsr` is logged and has no effect there;
  the RT denoiser option says it is unavailable.
- **HDR on Linux.** The display query is a stub that reports no display, so HDR requests
  present SDR (logged once).
- **A real 16:10 picture.** The Deck preset keeps the game's 16:9 picture with bars; a taller
  picture needs the game's vertical field of view and HUD layout changed and checked in game.
- **D3D12-only features:** DirectStorage (mods load with ordinary reads on Vulkan) and FSR Ray
  Regeneration.
- **Reflex with VSync on** waits longer on Vulkan (27.7 ms against 16.6 ms on D3D12): FIFO
  frames wait for a swap chain image on the GPU, and present-wait cannot pace from the game
  thread.

## Building on Linux

```
python3 tools/fetch_sdks.py          # every pinned SDK; Linux uses Vulkan-Headers, volk and VMA
cmake -B build -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

Without `recomp/generated` the build is host-only by itself. SDL3 needs its X11 / Wayland /
ALSA / PulseAudio dev packages (listed in phase6-vulkan.md). The Linux DXC comes from the
XenosRecomp submodule. `fetch_sdks.py` also downloads the Windows-only SDKs, which a Linux
build ignores.
