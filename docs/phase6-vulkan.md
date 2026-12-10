# Phase 6: the Vulkan backend

CLAUDE.md §1 and §10, Phase 6 is a Vulkan backend in `runtime/gpu/vulkan/`, behind the same
`Rhi::Device` interface (`runtime/gpu/rhi.h`) as the D3D12 backend. Game-side rendering
(`command_processor*.cpp`, `presenter.cpp`, `runtime/rt/`, `patches/`) does not change for it.
It is built for Windows first, because this PC runs Windows. Linux and Steam Deck builds come
after, then macOS through MoltenVK.

D3D12 stays the default and must keep working. `ctest` stays green.

## Status

| Milestone | State |
|---|---|
| 0. RHI audit, `Backend` switch, backend skeleton, this plan | Done (this commit) |
| 1. Device, swap chain, a cleared window | Waiting for the third-party pieces below |
| 2. Raster: textures, buffers, pipelines, the title's shaders as SPIR-V | — |
| 3. Present pass, HDR10, ImGui overlay, PIX-style markers | — |
| 4. Compute, ray queries, acceleration structures, stream output (Phase 5 on Vulkan) | — |
| 5. Pipeline cache, upscalers and low latency where their SDKs have Vulkan | — |
| 6. Linux / Steam Deck build | — |

## The `Backend` setting

`graphics.ini`: `Backend = d3d12` (default) or `Backend = vulkan`. It is read at startup
(`Port::Config::backend`).

With `vulkan`, `presenter.cpp` asks for a Vulkan device first. If that fails, it logs why and
creates the D3D12 device. Until milestone 1, a run with `Backend = vulkan` logs:

    [GPU] ERROR Vulkan: a Vulkan driver is present, but the Vulkan backend is not built yet (Phase 6, milestone 0; docs/phase6-vulkan.md)
    [GPU] WARN  Presenter: the Vulkan backend did not start (graphics.ini Backend = vulkan); using D3D12

It then runs on D3D12 as before. That was checked on this PC (NVIDIA GeForce RTX 3080 Ti).

**No PC Settings row yet.** Until the backend draws, choosing Vulkan in the menu would only fall
back to D3D12. The row comes with milestone 1, as "Graphics API (restart)" on the Graphics page.

## RHI audit: D3D12 assumptions outside `runtime/gpu/d3d12/`

I checked every file outside the backend that names D3D12, DXGI, DXIL or COM types.

**Fixed in this commit:**
- `presenter.cpp` created `Rhi::Backend::D3D12` unconditionally. It now follows `Backend`, with
  D3D12 as the fallback.
- `Rhi::Backend` had only `D3D12`. It now has `Vulkan`, which `rhi.cpp` maps to
  `CreateVulkanDevice`. `rhi.cpp` stays the only file outside the backends that names one.
- `Rhi::FixedComputeDesc` (NRD's own shaders) took DXIL only. It now also takes SPIR-V
  (`spirv`, `spirv_size`), and `rt_denoiser.cpp` fills both from NRD's pipeline descriptions.
  NRD is built with `NRD_EMBEDS_SPIRV_SHADERS` off (the Windows SDK's DXC has no SPIR-V
  output). Turning it on with XenosRecomp's DXC is part of milestone 4.

**Not leaks, left as they are:**
- `CompileShader` / `PrecompileShader` take HLSL and return the backend's own bytecode (DXIL or
  SPIR-V). The callers never look inside it.
- The `--gpu-validation` comments and log text that name the D3D12 debug layer. The flag
  turns on whichever backend's validation is in use.
- The "Shader stall" log line says "DXIL" for its compile time. Only the wording names D3D12;
  it can become "bytecode" when the Vulkan backend reports into it.
- The screenshot dump format (`CaptureNextPresent`: "BBUF") stores a DXGI format number. It
  is a file format, read by the test scripts. The Vulkan backend writes the same numbers.
- `spatial_output.cpp` uses COM (`ComPtr`) for Windows spatial audio. That is audio, not
  graphics.
- `material_overrides.cpp` reads DDS files, whose headers carry DXGI format numbers. That is
  the file format.

**Assumptions in the interface that the Vulkan backend must honour** (nothing to change in the
callers):
- **Bindless textures and samplers.** Indices come from `TextureIndex` / `SamplerIndex`, and the
  HLSL reads `g_Textures[] : register(t0, space10)`. On Vulkan: descriptor indexing (core in
  1.2), mapped with DXC's `-fvk-bind-register` / `-fvk-*-shift`.
- **Swizzles per texture view** (`Swizzle`): `VkComponentMapping` on the image view.
- **`D32_FLOAT_S8` depth-stencil, BC1/2/3/5/7:** all core Vulkan formats.
- **Stream output** (`CreateStreamOutputBuffer` / `SetStreamOutput`, the ray-tracing scene
  capture): `VK_EXT_transform_feedback`. NVIDIA, AMD and Intel on Windows and Linux have it;
  MoltenVK does not, so on macOS the capture falls back as on a GPU without ray tracing.
- **Ray tracing** (inline ray queries from compute and pixel shaders): `VK_KHR_acceleration_structure`
  and `VK_KHR_ray_query`. DXC compiles `RayQuery` to SPIR-V.
- **Markers** (`PushMarker` / `PopMarker`, `ScopedMarker`): `VK_EXT_debug_utils` labels, which
  RenderDoc and Nsight Graphics show (CLAUDE.md §8).
- **HDR10 output:** `VK_EXT_swapchain_colorspace` with `VK_COLOR_SPACE_HDR10_ST2084_EXT`.
- **Vendor SDKs.** Each Vulkan device returns nullptr until its SDK's Vulkan path is added, so
  the callers carry on without it, as on a GPU without that SDK:
  - FSR (the pinned FSR SDK also ships `amd_fidelityfx_upscaler_vk.dll` / `loader_vk.dll`)
  - XeSS and DLSS through Streamline (both have Vulkan paths)
  - Anti-Lag 2 (`VK_AMD_anti_lag`)
  - Reflex
  - DirectStorage, which is D3D12-only: the Vulkan backend has no file streamer, so mods load
    with ordinary reads, as with `DirectStorage = off`.
  - FSR Ray Regeneration, which is D3D12-only in this SDK: NRD denoises on Vulkan.

## Third-party pieces

**Already on the machine** (no download):
- The Vulkan loader (`vulkan-1.dll`), which comes with the GPU driver (System32). It is loaded
  at run time; nothing is shipped.
- DXC with SPIR-V output: DXC 1.8.2407 in the XenosRecomp submodule
  (`tools/XenosRecomp/thirdparty/dxc-bin/bin/x64`). `dxc -spirv` was checked to work. The
  Windows SDK's DXC fails with "SPIR-V CodeGen not available".

**To fetch** (`tools/fetch_sdks.py`, each pinned by commit and SHA-256, into git-ignored folders
under `runtime/thirdparty/`; none needs a sign-in or a licence click-through). This waits for
Spencer's approval.

| Piece | Version | Source | Licence | For |
|---|---|---|---|---|
| Vulkan-Headers | v1.4.363 (tag `vulkan-sdk-1.4.363.0`) | github.com/KhronosGroup/Vulkan-Headers | Apache-2.0 OR MIT | The API headers |
| volk | 1.4.350 | github.com/zeux/volk | MIT | Loading the API's functions at run time (the game starts without Vulkan) |
| VulkanMemoryAllocator | v3.5.0 | github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator | MIT | GPU memory |

**Validation layers** (`--gpu-validation` on Vulkan). There is no pinned Windows binary on
GitHub: the releases carry Android builds, and the Windows zip is a daily "nightly".

Proposed: build Vulkan-ValidationLayers `vulkan-sdk-1.4.363.1` (Apache-2.0) from source, with
the dependencies its `scripts/known_good.json` pins:

| Dependency | Pinned at | Licence |
|---|---|---|
| Vulkan-Utility-Libraries | d498a40c | Apache-2.0 |
| SPIRV-Headers | 49654312 | MIT-style Khronos licence |
| SPIRV-Tools | ef96ed76 | Apache-2.0 |
| mimalloc | v3.5.3 | MIT |

The test-only dependencies (googletest, glslang, Vulkan-Loader, Vulkan-Profiles, slang) are not
needed. The layer is used only with `--gpu-validation`, found through `VK_ADD_LAYER_PATH` set
for the game's own process. Nothing is installed or registered on Windows.

The alternative is the LunarG Vulkan SDK installer. It has a licence click-through and installs
system-wide (environment variables, layer registration), so Spencer would run it himself.

## Milestones in more detail

1. **Device and window.** Instance (validation layer and `VK_EXT_debug_utils` with
   `--gpu-validation`), physical device choice (discrete first, as D3D12's adapter choice), queue,
   Win32 surface, swap chain (FIFO for VSync, IMMEDIATE / MAILBOX otherwise), frame fences,
   `ClearTexture` and `EndFrame`. Done when `Backend = vulkan` shows the cleared window and
   runs the title's frame loop with nothing drawn, with no validation messages.
2. **Raster.**
   - `CreateTexture` / `Upload*` / `CreateBuffer` (VMA);
   - pipelines from `PipelineDesc` (dynamic rendering, `VK_KHR_dynamic_rendering`, core 1.3);
   - the title's translated shaders compiled with XenosRecomp's DXC to SPIR-V, with the
     register-space mapping above;
   - draws, scissor, stencil ref, constants (push constants or a ring buffer, as the D3D12
     backend's root constants).

   Done when the menu and level 1 look the same as on D3D12 (side-by-side screenshots).
3. **Present and tools.** The present pass (SDR and HDR10), `CaptureNextPresent`, `ReadTexture`,
   the ImGui overlay (`imgui_impl_vulkan`, already in the ImGui checkout), markers, GPU frame time
   (timestamp queries), video memory (`VK_EXT_memory_budget`).
4. **Phase 5 on Vulkan.** Compute pipelines (bindless and fixed), acceleration structures, ray
   queries, stream output, NRD's SPIR-V shaders. Done when every `Rt*` setting matches D3D12.
5. **Caches and SDKs.**
   - `VkPipelineCache`, with the shader cache keyed as D3D12's (§8: every pipeline registered
     with the startup builder);
   - FSR through `amd_fidelityfx_*_vk.dll`;
   - XeSS and DLSS where their SDKs have Vulkan;
   - Anti-Lag 2 through `VK_AMD_anti_lag`.
6. **Linux / Steam Deck.** SDL3's Vulkan surface (`NativeWindow` gains its fields), the
   Linux build (`clang++`), the kernel layer's Windows-only parts, and the Steam Deck's 16:10
   preset.

## Verification of milestone 0

- **Build:** clean, with no new warnings (`build\b391.log`).
- **`Backend = vulkan`** (scratch config): the two log lines above, then D3D12 started ("D3D12:
  display ...") and the run ended normally (exit code 4, the test script's normal end).
- **ctest:** 9 of 9.
