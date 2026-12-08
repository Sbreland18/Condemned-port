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

## Other submodules

SDL3 (`runtime/thirdparty/SDL`, zlib license), XenonRecomp and XenosRecomp (`tools/`, MIT,
forks on branch `condemned`) and their own third-party code keep the licenses in their
repositories.
