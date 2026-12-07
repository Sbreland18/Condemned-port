# Project notes (kept from the original CLAUDE.md stub)

CLAUDE.md is the master spec. This file keeps the local decisions that the spec doesn't spell out.

## Game data never goes in git
The retail files live in `source/`, which is git-ignored. Also ignored: `*.xex`, `*.iso`,
`Data####`, `*.Arch00`, `*.wmv`, and the generated `recomp/generated/` (translated game code).
Check `git status` and `git ls-files` before every push.

## Renderer
D3D12 comes first, behind a thin RHI in `runtime/gpu/`. Vulkan is an optional later backend
behind the same RHI. Ray/path tracing stays in `runtime/rt/`, decoupled from the rasterizer
(spec §2).

## Generated code location
XenonRecomp writes to `recomp/generated/` (`out_directory_path` in `tools/config.toml`).
Per spec §2, nothing under `recomp/` is edited by hand.

## XenonRecomp fork
`tools/XenonRecomp` tracks the private mirror `Sbreland18/XenonRecomp`, branch `condemned`.
Upstream is `hedge-dev/XenonRecomp` (the `upstream` remote inside the submodule).
`tools/recomp.ps1` rebuilds the fork and regenerates `recomp/generated/`, then prints the
count of unsupported instructions.

## Toolchain on the dev PC
clang 23.1.5 (`C:\Program Files\LLVM\bin`, not on PATH), CMake 4.4.4, Ninja 1.13.2,
MSVC 14.44 headers/libs + Windows SDK 10.0.26100 from VS 2022 Build Tools (`vcvars64.bat`).
