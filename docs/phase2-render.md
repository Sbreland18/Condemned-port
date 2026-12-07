# Phase 2: first frame (raster)

## Architecture

- **Windowed runner** `Condemned.exe` (`runtime/condemned_main.cpp`).
  - It uses the same loading code and options as the headless runner (`runtime/kernel/runner.cpp`).
  - It adds an SDL3 window (submodule `runtime/thirdparty/SDL`, release-3.4.22, static).
  - The host main thread pumps window events while the guest runs on its own threads.
- **RHI** (`runtime/gpu/rhi.h`) with a **D3D12 backend** (`runtime/gpu/d3d12/`). Vulkan is off
  (`CONDEMNED_RHI_VULKAN`).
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

- depth/stencil, eDRAM modes other than colour and copy, and render target formats other than
  8_8_8_8;
- MSAA;
- clear-on-resolve, because the RB_COLOR_CLEAR layout is unverified (the title's own clear
  draws cover the front end);
- blend constants;
- alpha test functions other than >, >= and always;
- vertex formats other than 32-bit float and 8_8_8_8;
- texture formats other than k_8, k_8_8, k_8_8_8_8 and DXT1/3/5;
- non-2D textures, mips and signed texture components;
- fetch constants 16-31;
- immediate indices.

Every draw re-reads its whole vertex buffer, and every texture is re-uploaded once per frame
in which it is used. This is fine for the front end; a cache with write tracking comes with
the first level.

## Next

1. Depth buffer and the first level's render passes. They will show which of the gaps above
   matter first.
2. A PSO and shader cache on disk built ahead of time (CLAUDE.md §5.3): today pipelines are
   created at first use.
3. Input (Phase 3) to get past "Press START".