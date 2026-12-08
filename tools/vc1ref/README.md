# vc1ref: reference WMV3 decoder (debug only)

A known-good decoder for the intro movies (WMV9 / WMV3), to compare against the title's own
recompiled video decoder. It is FFmpeg's wmv3 decoder, built from the FFmpeg submodule
(`runtime/thirdparty/FFmpeg`, unmodified) with probe calls added to a copy of
`libavcodec/vc1_block.c`. It is a standalone CMake project: the game build never includes
or links it.

## Build

```
tools\vc1ref\build.cmd
```

This runs FFmpeg's configure (wmv3 decoder only) into `build\vc1ref\cfg`, lists its sources
with `runtime\thirdparty\ffmpeg_build\gen_sources.py`, writes the probed copy of
`vc1_block.c` with `patch_probe.py`, and builds `build\vc1ref\bin\vc1ref.exe`.

## Use

```
py -I tools\vc1ref\extract_frames.py source\extracted\StartupAssets\segalogo.wmv build\segalogo_frames.bin
build\vc1ref\bin\vc1ref.exe build\segalogo_frames.bin 4ff10a01 1280 720 31 31
```

`extract_frames.py` prints the video size and codec extradata (`4ff10a01` for segalogo)
and writes the frames. vc1ref prints, for the frames asked for (0-based), a `MB frame x y
bit` line at every P-frame macroblock (bit position from the start of the frame) and
`  tag value bit` lines for its steps: `S` skip/4MV flags, `M` MV data (has-coefficients,
intra), `C` CBP / MQUANT / TTMB, `B` the start of each coded inter block.

The title's decoder keeps its bit reader at decoder+80 (+0 bit cache, +4 bit count - 16,
+8 next byte, +12 last byte of the chunk, +16 overrun flag); bits left in a chunk are
`(last + 1 - next) * 8 + count + 16`. Logging that around the decoder's calls and lining
it up with vc1ref's positions shows the first macroblock where they part.
