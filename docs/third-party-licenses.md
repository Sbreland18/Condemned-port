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

## Other submodules

SDL3 (`runtime/thirdparty/SDL`, zlib license), XenonRecomp and XenosRecomp (`tools/`, MIT,
forks on branch `condemned`) and their own third-party code keep the licenses in their
repositories.
