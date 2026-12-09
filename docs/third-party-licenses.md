# Third-party code

Code from other projects that the port builds and links. Submodules under `runtime/thirdparty/`
and `tools/` are pinned to a commit; none of them is modified unless stated.

## FFmpeg (XMA audio decoding)

- Source: <https://github.com/FFmpeg/FFmpeg>, submodule `runtime/thirdparty/FFmpeg`, shallow,
  pinned to release tag `n9.1` (commit 74e4393595cf2b5857f0da925c4e0dd74ea306e5).
- License: GNU Lesser General Public License, version 2.1 or later (`COPYING.LGPLv2.1` and
  `LICENSE.md` in the submodule). Configured without any `--enable-gpl` or
  `--enable-nonfree` component, so the LGPL alone applies.
- What is built: only libavutil and libavcodec with the WMA Pro, XMA1 and XMA2 decoders
  (`runtime/thirdparty/ffmpeg_build/`, the configuration in `config/config.h`
  `FFMPEG_CONFIGURATION`). The sources are compiled unmodified into the static library
  `CondemnedFFmpeg` and linked into the runtime.
- LGPL obligations for anyone distributing a build: ship this notice and the LGPL text, offer
  the FFmpeg source of the pinned tag, and let users relink the program against a modified
  FFmpeg. The port's own source and build files (this repository) provide that: replace the
  submodule, re-run `runtime/thirdparty/ffmpeg_build/configure.cmd`, rebuild.
- Used by `runtime/audio/xma_codec.cpp` (see `docs/phase3-playable.md`, XMA decoding).

## Dear ImGui (performance overlay)

- Source: <https://github.com/ocornut/imgui>, submodule `runtime/thirdparty/imgui`, shallow,
  pinned to release tag `v1.93.1` (commit 1ddd7ee13d12cf2663ca175141e38398fab39711).
- License: MIT (`LICENSE.txt` in the submodule). Ship its copyright and permission notice with
  binary builds.
- What is built: the core (`imgui.cpp`, `imgui_draw.cpp`, `imgui_tables.cpp`,
  `imgui_widgets.cpp`) as `CondemnedImGui`, and the D3D12 backend
  (`backends/imgui_impl_dx12.cpp`) as `CondemnedImGuiD3D12`, unmodified, with warnings off.
- Used by `runtime/gpu/perf_overlay.cpp` and the D3D12 device's overlay pass (see
  `docs/phase4-modern.md`, performance overlay).

## AMD FSR SDK (FidelityFX SDK): FSR upscaling

- Source: <https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK>, release `v2.4.0`
  (commit 7539ae8b6568ad29ed78a753404351daf3b5cca7), files under `Kits/FidelityFX/` fetched
  from that commit by `tools/fetch_sdks.py` into the git-ignored
  `runtime/thirdparty/fidelityfx/`, each checked against a pinned SHA-256. No sign-in or
  licence click-through is involved.
- Files: the FFX API headers (`api/include/ffx_api*.h(pp)`, `api/include/dx12/`), the
  upscaler headers (`upscalers/include/ffx_upscale.h(pp)`), and the AMD-signed binaries
  `signedbin/amd_fidelityfx_loader_dx12.dll` and `signedbin/amd_fidelityfx_upscaler_dx12.dll`
  (Authenticode: Advanced Micro Devices), copied next to the executable by the build.
- License: MIT. `Kits/FidelityFX/docs/license.md` (fetched with them) lists these files
  under its MIT section. The rest of the SDK, which is not used, is under AMD's binary-only
  licence in the same file. Ship the MIT notice with binary builds.
- Not in git: the binaries are fetched, as are the headers, so the repository holds only
  the script and its pinned hashes.
- Used by `runtime/gpu/d3d12/d3d12_upscaler_fsr.cpp` (see `docs/phase4-modern.md`, AMD FSR).

## Intel XeSS SDK: XeSS Super Resolution

- Source: <https://github.com/intel/xess>, release `v3.0.2` (commit
  8fe81bdbbaf00b3c1b733fd0d830c333dc84e6f0), files fetched from that commit by
  `tools/fetch_sdks.py` into the git-ignored `runtime/thirdparty/xess/`, each checked against
  a pinned SHA-256. No sign-in or licence click-through is involved.
- Files: `inc/xess/xess.h`, `xess_d3d12.h`, `xess_debug.h` and `xess_d3d12_debug.h`, and the
  Intel-signed `bin/libxess.dll`, which the build copies next to the executable. Also
  `LICENSE.txt` and `third-party-programs.txt`.
- License: Intel Simplified Software License (Version October 2022), `LICENSE.txt`. Use and
  redistribution in binary form are allowed, without modification. Redistributions must
  reproduce the copyright notice and these terms. No reverse engineering is allowed, and
  Intel's name may not be used for endorsement. Third-party components inside it are listed
  in `third-party-programs.txt`.
- Used by `runtime/gpu/d3d12/d3d12_upscaler_xess.cpp` (see `docs/phase4-modern.md`, Intel
  XeSS).

## Other submodules

SDL3 (`runtime/thirdparty/SDL`, zlib license), XenonRecomp and XenosRecomp (`tools/`, MIT,
forks on branch `condemned`) and their own third-party code keep the licenses in their
repositories.
