# Condemned (Xbox 360) native PC port

> The full project spec ("Claude MD" project outline) is kept in the Claude
> project for this work, not in this repo yet. Paste it here when it is
> available. This file is a stub with the ground rules agreed so far.

## Ground rules

- **No game data in git, ever.** The retail files live in `source/` (ignored).
  So do `*.xex`, `*.iso`, `Data####`, `*.Arch00`, `*.wmv` and the code that
  XenonRecomp generates (`recomp/generated/`). Check `git status` before any commit.
- Static recompilation with XenonRecomp (`tools/XenonRecomp`, submodule).
- Renderer: **D3D12 first**, behind a thin RHI in `runtime/gpu/`. Vulkan is an
  optional later backend behind the same RHI.

## Layout

| Path | Purpose |
|---|---|
| `tools/` | XenonRecomp submodule, our helper scripts, `config.toml`, `switch_tables.toml` |
| `recomp/` | Build glue for the generated PPC→C++ code (`recomp/generated/` is ignored) |
| `runtime/kernel/` | xboxkrnl.exe / xam.xex HLE exports |
| `runtime/gpu/` | Xenos GPU emulation → RHI (D3D12 first, Vulkan later) |
| `runtime/rt/` | Guest memory, threads, PPC context, startup |
| `runtime/audio/` | XAudio2 / XMA decoding |
| `runtime/input/` | XInput controller + keyboard/mouse |
| `patches/` | Game-specific code patches / mid-asm hooks |
| `docs/` | Notes: Phase 0 findings, XEX facts |
| `source/` | Local only: GOD, ISO, extracted files, `default_unpacked.xex` |

## Key facts (from Phase 0)

- Title ID 534507D2, XDK 2.0.2099, image base 0x82000000, entry point 0x821740A8,
  image size 0x1440000. Imports: xboxkrnl.exe, xam.xex (v2.0.2099.0).
- See `docs/phase0.md`.

## Toolchain

clang (LLVM, `C:\Program Files\LLVM\bin`) + CMake + Ninja on Windows, using the
MSVC 14.44 headers/libs and Windows SDK 10.0.26100 from VS 2022 Build Tools.
