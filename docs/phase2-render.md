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

Each swap presents one frame. The frame is cleared to a hue that moves 2° per swap, so a
stalled title shows a frozen colour. The window title shows the frames presented and the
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

## Next: milestone 2 (movie / front-end frames)

1. Command processor: replace the null GPU's skip of draw and state packets.
   - Keep a register file.
   - Decode SET_CONSTANT, LOAD_ALU_CONSTANT, IM_LOAD / IM_LOAD_IMMEDIATE (shader microcode) and DRAW_INDX / DRAW_INDX_2.
   - Keep the null GPU selectable for the headless tests.
2. Shaders: read the 0x102A0E container header.
   - Map the microcode that the title loads (IM_LOAD) to its container, by microcode hash.
   - Translate it with XenosRecomp to HLSL, then to DXIL.
3. Render targets and resolves (eDRAM model), the textures the movie player uploads (YUV
   planes), and the front buffer that VdSwap presents.
