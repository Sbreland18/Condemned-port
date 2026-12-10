# Phase 2: first frame (raster)

## Architecture

- **Windowed runner** `Condemned.exe` (`runtime/condemned_main.cpp`).
  - It uses the same loading code and options as the headless runner (`runtime/kernel/runner.cpp`).
  - It adds an SDL3 window (submodule `runtime/thirdparty/SDL`, release-3.4.22, static).
  - The host main thread pumps window events while the guest runs on its own threads.
- **RHI** (`runtime/gpu/rhi.h`) with a **D3D12 backend** (`runtime/gpu/d3d12/`). Vulkan was off
  then; it came in Phase 6 (`docs/phase6-vulkan.md`).
  - Debug markers use `PIXBeginEvent`/`PIXEndEvent`/`PIXScopedEvent`, written on the command
    list in the WinPix unicode encoding.
  - `Rhi::ScopedMarker` wraps them at the RHI level.
- **Swap path.** VdSwap writes a runtime swap packet into the 64 dwords the title reserves for
  it:
  - The packet is type 3, opcode 0x64 (Xenia's `PM4_XE_SWAP`), with the magic `SWAP` and the
    swap number, followed by type-2 NOPs.
  - The command processor calls `Video::SetSwapHandler`'s handler when it reaches the packet.
    Frames are therefore presented in GPU order, after the frame's commands.
- **Headless runner** `CondemnedHeadless.exe` sets no swap handler and keeps the null GPU. The
  boot ctests use it.

## Milestone 1: clear/present loop driven by VdSwap (done)

Each swap presented one frame, cleared to a hue that moved 2° per swap (replaced in milestone 2 by the\ntitle's own frame). The window title shows the frames presented and the
rate.

Verification on an RTX 3080 Ti, with `Condemned.exe source\default_unpacked.xex --log build\win1.log --timeout 25`:

- The D3D12 device comes up at 0.65 s.
- Frame 1 is presented for VdSwap #1 at 1.0 s.
- Frame 600 is presented for VdSwap #600 at 19.7 s.
- The front end opens AttractVideo.wmv at 22.4 s, the same timing as headless.

`ctest --test-dir build`: 3/3 pass (`boot_reaches_main_loop`, `boot_reaches_front_end`,
`windowed_presents_swaps`).

The D3D12 debug layer (`--d3d12-debug`) needs the Windows "Graphics Tools" optional
feature. It is not installed on the dev machine, and the runner logs that.

## Shaders

The game's compiled shader containers do not match what XenosRecomp scans for. It looks for
headers whose flags are 0x102A11xx, with zero words at +0x1C/+0x20. There are none in the
xex or in the `Layer*.Arch00` archives.

The xex holds 15 containers with an older header (flags 0x102A0E00 / 0x102A0E01), at:

- 0x8204DFC8, 0x8204E0D0, 0x8204E2C8: next to the movie player's vtable at 0x8204E640, so most
  likely its YUV shaders;
- 0x820B8130 … 0x820B9540: 12 more, probably the D3D library's own shaders.

The header layout differs from XenosRecomp's `ShaderContainer`. The fork's `condemned` branch
reads it (`tools/XenosRecomp/XenosRecomp/legacy_container.cpp`, which documents the layout)
by rewriting each older container into the newer layout before recompiling. In short:

- the header has no fieldC, and the definition table comes before the constant table;
- literal constants sit inline in the definition table. Each register is encoded as
  ALU index + 0x30. This was checked at run time: the movie pixel shader's literals are in
  ALU constants 510-511;
- the shader description is shorter. The interpolator info is at +0x10. For pixel shaders,
  the output mask and interpolators follow at +0x1C. For vertex shaders, the entry counts
  are at +0x18..+0x20 and the entries start at +0x28.

All 15 containers convert and compile to DXIL and SPIR-V. The movie pixel shader
(0x8204E2C8) comes out as the BT.709 YUV to RGB conversion, sampling Y, U and V planes.

No containers appear as plain bytes in `Layer0/1.Arch00`. The game's own shaders are
therefore stored in the archives in some other form, probably compressed. Extracting them
needs the archive format.

## Milestone 2: the title's own frames (done)

The front end renders and presents through the RHI at the title's rate (about 32 fps on an
RTX 3080 Ti): the title screen with its background movie, logo and "Press START to Begin".

### Shader path at run time

The command processor only sees microcode (IM_LOAD / IM_LOAD_IMMEDIATE), and most draws use
shaders that have no container in the xex. The XenosRecomp fork therefore builds a container
around bare microcode (microcode_container.cpp) with a fixed interface:

- one float4 array of 256 constants per stage;
- samplers s0-s15, one per texture fetch constant;
- one TEXCOORDn vertex input per vertex fetch instruction;
- interpolators TEXCOORD0-15.


untime/gpu/xenos_shader.cpp translates the microcode to HLSL with xenos_shader_common.h
prepended. The RHI then compiles the HLSL with DXC (dxcompiler.dll, copied next to the
exe): about 8 ms per shader, cached per microcode hash, interpolator count and position
register. Literal constants are already in the constant file. The viewport transform is
applied in a vertex shader epilogue (XENOS_VS_EPILOGUE) from the shared constants.

### Frame structure (from --trace-draws)

- 1280x720, 2xMSAA, predicated tiling with two tiles. Tile 1 uses window offset x = -640 and
  tx_window_offset_enable.
- Per tile:
  - a clear draw (a rectangle list);
  - the frame's draws: the movie is 6 auto-indexed vertices whose pixel shader samples linear
    k_8 Y/U/V planes; the front end uses quad lists with DXT textures;
  - a resolve: eDRAM mode 6, a rectangle list, k_8_8_8_8 with the red/blue swap. Tile 1's
    destination base is moved by Tiled2D(640, 0) = 0x14000.

### Logical render target

- **One target.** The host keeps one 1280x720 RGBA8 colour target and ignores the window
  offset. Every tile's commands then draw the same logical pixels, and the scissor keeps each
  tile to its half.
- **Resolve.** A resolve copies the logical rectangle (the bounding box of its vertices) into
  the host texture at the frame's true base:
  RB_COPY_DEST_BASE + Tiled2D(eDRAM origin) - Tiled2D(logical origin).
  Both tiles therefore land in one texture.
- **Sampling.** When a texture fetch hits a resolved base, the shader samples the host copy.
  The red/blue swap is folded into the view's swizzle.
- **Present.** VdSwap presents the last resolved texture, scaled into the window with its
  aspect ratio kept.

### Not implemented yet (each is logged once when the title hits it)

- stencil (the level's clear draws request it), eDRAM render target formats other than
  8_8_8_8, MSAA (the level's surfaces are 2x);
- resolves from depth (copy source 4: the shadow map and the level's depth copies): the copy is
  skipped, the clear is applied;
- render targets narrower than 1280 (pitch 160/320/800) are drawn into the 1280x720 logical
  target, at its top-left;
- blend constants, alpha test functions other than >, >= and always;
- texture formats other than k_8, k_8_8, k_8_8_8_8 and DXT1/3/5; 3D and cube textures
  (dimension 2/3), mips, signed texture components;
- fetch constants 16-31, immediate indices.

## Milestone 3: the first level (in progress)

Getting there (debug only, before Phase 3 input): `--press START@6 --press A@11` opens the
main menu and starts New Game (kernel_input.cpp logs every scripted press as INPUT SCRIPT);
the level is drawn from about 55 s.

Done:
- depth buffer (D32_FLOAT_S8 for the guest's D24S8/D24FS8), depth-only draws (edram mode 5),
  clear-on-resolve (RB_COLOR_CLEAR / RB_DEPTH_CLEAR layouts verified against Xenia);
- guest vertex/index buffer cache: chunks hashed with XXH3 and re-uploaded when they change;
  vertex formats the input layout cannot read are converted to float4 streams. The level runs
  at about 20 fps (was 2);
- resolves clipped to the current tile's eDRAM surface;
- alpha-channel blend factors (*_COLOR -> *_ALPHA, as Xenia does).

Level frame (traced with `--trace-draws 1@1900`, about 2000 draws, 10 resolves): a 128x128
shadow map resolved from depth; a 320x240 pass; the scene twice (predicated tiling, surface
pitch 800, 2x MSAA, window offset 0 / -640) with depth copies and a colour resolve per tile to
0x00A40000; three 320x180 bloom passes (0x01CD1000 / 0x01D0D000); a full-screen post pass
(VS 098CE098D0C98C0A, PS D10BA3B8257FF001) resolved to 0x00310000; the HUD/subtitles; the
final resolve to 0x00DD8000.

Open:
- Depth resolves write the stencil byte as 0 (the shaders seen read only the depth bytes); 20e4
  float depth is not resolved yet (cleared only).

Fixed in this milestone, found with the debugging aids below:
- On-disk caches (D3D12 backend, folder `shader_cache` next to the executable, i.e. in the
  build output): DXIL per translated shader keyed by an XXH3 of its HLSL, and an
  ID3D12PipelineLibrary (`pipelines.d3d12lib`) of every pipeline, saved at most every 300
  frames and at shutdown, rebuilt when the driver or adapter changes. A second run to the
  level loads every pipeline from it (211 KB, 86 shaders) and creates none.
- ctest `title_screen_renders`: `--check-frame 300` reads back the frame presented at VdSwap 300
  (RHI ReadTexture) and exits 0 only if it has at least 5000 distinct colours and 20% lit pixels
  (the title screen: about 41000 and 53%; a blank frame: 2 and 0%, exit 6).
- Texture cache: guest textures are hashed (XXH3 over the guest bytes) at most once a frame and
  detiled and uploaded only when the hash changes; the frame summary counts buffer and texture
  uploads. The opening cutscene runs at about 32 fps (was about 20).
- Depth resolves (copy_src_select 4, raw copy to 8_8_8_8): the shadow map and the per-tile scene
  depth copies. A pass packs the logical depth target as the eDRAM D24S8 word (depth in bits
  8-31) into the resolved texture; the title rebuilds depth from its alpha, blue and green bytes
  (PS 5709F0B62A87117C), so no red/blue swap is applied. Checked with
  `--show-resolve 0x006A8000` (the scene's depth, both tiles).
- Stencil: RB_DEPTHCONTROL front/back stencil functions and ops (back only with
  backface_enable) and RB_STENCILREFMASK ref/read/write masks, as in Xenia's registers.h. D3D12
  has one reference and one mask pair for both faces, so the front's are used and a differing
  RB_STENCILREFMASK_BF is logged. The shadow volumes and stencil-tested lights now run with it.
- The 3D scene was black: PA_CL_VTE_CNTL.vtx_w0_fmt was read backwards. Set, it means the
  shader wrote W itself (Xenia's kSysFlag_WNotReciprocal); clear, it wrote 1/W. Flat 2D passes
  write W = 1, so only perspective geometry was affected. The level now renders (opening
  cutscene verified at 75 s and 82 s).
- DXN (format 49, BC5), 3D (volume) and cube textures are uploaded and bound through separate
  descriptor tables (dimension from fetch constant dword 5 bits 9-10; slice strides as Xenia's
  texture_util). Tiled 3D textures and 1D textures are logged and bound black.
- VGT_INDX_OFFSET (0x2102) is added to every vertex index (Xenia's vertex_index_offset). The
  post pass, the bloom passes, the sky and most of the level's meshes draw from shared vertex
  pools at an offset; without it they fetched the pool's first vertices, which is what the
  earlier "smeared surfaces" were (the sky drawn with wrong vertices across the screen).
- tex_coord_denorm fetches (texel coordinates, the post and bloom passes) are divided by the
  texture size (XenosRecomp fork). SQ_VS_CONST / SQ_PS_CONST are always 0x000FF000 /
  0x000FF100 in this title, as Xenia assumes; the earlier note about a moved constant window
  came from a logging bug.
Debugging aids: `--trace-draws N@FIRST` (draw state and resolve rectangles of N frames from
frame FIRST), `--show-resolve ADDR` (present one resolve target, e.g. 00A40000 for the scene),
`--shader-dump DIR`, `--show-draw N` (present the logical render target as it is after draw N of
each frame; with the trace's `tfN` lines and per-draw rendered/not rendered lines this finds the
draw that breaks an image).

## Next

1. DXN, 3D and cube textures, stencil, then depth resolves.
2. Texture cache (textures are re-uploaded once per frame in which they are used).
3. A PSO and shader cache on disk built ahead of time (CLAUDE.md §5.3): done for a warm cache
   in Phase 4 (pipelines.manifest and a background prebuild; see phase4-modern.md).
4. A title-screen render test in ctest (non-uniform frame hash).