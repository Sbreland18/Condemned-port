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
| 0. RHI audit, `Backend` switch, backend skeleton, this plan | Done |
| 1. Device, swap chain, a cleared window | Done (see "Verification of milestone 1") |
| 2. Raster: textures, buffers, pipelines, the title's shaders as SPIR-V | Done (see "Verification of milestone 2") |
| 3. Present pass, HDR10, ImGui overlay, PIX-style markers | Done (see "Verification of milestone 3") |
| 4. Compute, ray queries, acceleration structures, stream output (Phase 5 on Vulkan) | Done (see "Verification of milestone 4"); Ray Reconstruction and Ray Regeneration come with the upscalers in milestone 5 |
| 5. Pipeline cache, upscalers and low latency where their SDKs have Vulkan | Done (see "Verification of milestone 5"); FSR Ray Regeneration stays D3D12-only (no Vulkan denoiser in FSR SDK v2.4.0) |
| 6. Linux / Steam Deck build | Done (see "Verification of milestone 6"): Linux host-only build and tests pass (cloud build); the game itself not yet run on Linux |

## The `Backend` setting

`graphics.ini`: `Backend = d3d12` (default) or `Backend = vulkan`. It is read at startup
(`Port::Config::backend`).

With `vulkan`, `presenter.cpp` asks for a Vulkan device first. If that fails, it logs why and
creates the D3D12 device. A build without the Vulkan headers (`tools/fetch_sdks.py` not run)
has only the entry point, which logs that, and the game runs on D3D12.

Since milestone 2 the Vulkan backend draws the menus and the levels as D3D12 does; since
milestone 3 it presents them as D3D12 does too (SDR or HDR10, the colour filters, the
performance overlay, `--capture-output`). What it does not have yet (logged where it applies):
the ray-traced effects and the upscalers (they stay off, as on a GPU without them), low latency,
and a shader disk cache.

**PC Settings row:** "Vulkan API (restart)", a checkbox on the PC Settings page
(`patches/xui_pc_settings.cpp`, `tools/xui_mod.py`). Ticked writes `Backend = vulkan`, unticked
`Backend = d3d12`; it applies at the next start. It is on the PC Settings page rather than
Graphics because a choice list takes two lines and every page was full. For it, pages with more
than 13 lines now have their lines slightly closer together (`make_pc_scene`). Before, the 14th
line of the Graphics and Ray tracing pages (Photo Mode, and the "Applied at the next start"
note) overlapped the select / back hints.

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
  HLSL reads unbounded arrays (`xenos_shader_common.h`: 2D, 3D and cube textures in t0
  space0-2, samplers in s0 space3). On Vulkan: descriptor indexing (core in 1.2); DXC maps
  register(xN, spaceM) to set M, binding N.
- **Constants in the title's shaders.** XenosRecomp's output has a SPIR-V branch
  (`#ifdef __spirv__`) that reads the vertex, pixel and shared constants through a push-constant
  block of buffer addresses (`g_PushConstants`, `vk::RawBufferLoad`), and `g_SwappedTexcoords`
  from it, as UnleashedRecomp's Vulkan backend does. Since milestone 2 `xenos_shader_common.h`
  has the SPIR-V side too (the push-constant block, and the c16-c19 shared values read from
  their D3D offsets), and the Vulkan backend pushes the blocks' buffer addresses with each draw
  (buffer device address, core in 1.2).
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

**Fetched** (`tools/fetch_sdks.py`, each pinned by commit and SHA-256, into git-ignored folders
under `runtime/thirdparty/`; none needs a sign-in or a licence click-through). Spencer approved
them; the pins and licences are in `tools/fetch_sdks.py` and `docs/third-party-licenses.md`.

| Piece | Version | Source | Licence | For |
|---|---|---|---|---|
| Vulkan-Headers | v1.4.363 (tag `vulkan-sdk-1.4.363.0`) | github.com/KhronosGroup/Vulkan-Headers | Apache-2.0 OR MIT | The API headers |
| volk | 1.4.350 | github.com/zeux/volk | MIT | Loading the API's functions at run time (the game starts without Vulkan) |
| VulkanMemoryAllocator | v3.5.0 | github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator | MIT | GPU memory |

**Validation layers** (`--gpu-validation` on Vulkan). There is no pinned Windows binary on
GitHub: the releases carry Android builds, and the Windows zip is a daily "nightly".

Chosen (Spencer approved this over the installer): Vulkan-ValidationLayers `vulkan-sdk-1.4.363.1`
(Apache-2.0), built from source with the dependencies its `scripts/known_good.json` pins:

| Dependency | Pinned at | Licence |
|---|---|---|
| Vulkan-Utility-Libraries | d498a40c | Apache-2.0 |
| SPIRV-Headers | 49654312 | MIT-style Khronos licence |
| SPIRV-Tools | ef96ed76 | Apache-2.0 |
| mimalloc | v3.5.3 | MIT |

The test-only dependencies (googletest, glslang, Vulkan-Loader, Vulkan-Profiles, slang) are not
needed. The layer is used only with `--gpu-validation`, found through `VK_ADD_LAYER_PATH` set
for the game's own process. Nothing is installed or registered on Windows.

Build it once, from a developer prompt (`vcvars64.bat`), after `tools/fetch_sdks.py`:

    py tools/build_vulkan_layers.py

It builds the five with CMake, Ninja and MSVC into the git-ignored `build/vulkan-layers/` (about
10 minutes; the layer is `build/vulkan-layers/install/bin/VkLayer_khronos_validation.dll`).
With `--gpu-validation` and `Backend = vulkan` the game finds that folder from its own and sets
`VK_ADD_LAYER_PATH` for its process. Messages are logged as `Vulkan validation:` (warnings and
errors). Without the layer the game logs that and runs unvalidated.

The alternative was the LunarG Vulkan SDK installer, which has a licence click-through and
installs system-wide (environment variables, layer registration).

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

## Milestone 1: what the backend does

Files: `runtime/gpu/vulkan/` (`vulkan_device.cpp`, `vulkan_shader_compiler.cpp`,
`vulkan_libs.cpp` for volk and VMA, `vulkan_common.h`; `vulkan_missing.cpp` for builds without
the headers).

- **Instance:** Vulkan 1.3 or newer through volk (the game still starts without Vulkan);
  `VK_EXT_debug_utils` when the driver has it (object names and labels); the validation layer
  and its messenger with `--gpu-validation`, plus GPU-assisted validation with
  `--gpu-based-validation`.
- **Adapter:** Vulkan 1.3, a graphics and compute queue that can present to a Win32 window,
  `VK_KHR_swapchain`; discrete before integrated, then the most device-local memory.
- **Device:** dynamic rendering and synchronization2 (core 1.3); Vulkan Memory Allocator.
- **Swap chain:** B8G8R8A8 (or R8G8B8A8) UNORM, sRGB colour space, 3 images; FIFO with VSync,
  IMMEDIATE (else MAILBOX) without. Remade on resize, on a VSync change, and when out of date;
  a minimized window has none until restored. HDR10 is milestone 3 (logged).
- **Frames:** 3 in flight, each with a command pool, fence, acquire semaphore and upload memory
  (16 MB chunks, more as needed); one "presented" semaphore per swap-chain image. Resources
  freed while in use wait until the GPU is past the last frame that could use them.
- **Resources:** textures (2D, 3D, cube; render target, depth-stencil and storage usage as
  asked; the format checked against the GPU) and buffers, through VMA; their uploads go through
  the frame's upload memory, ordered with the frame's commands. Layouts and barriers are
  tracked per texture.
- **Operations:** clears (whole images, or rectangles inside a rendering scope), copies (colour,
  and depth plus stencil), `ReadTexture`, debug labels (`PushMarker` / `PopMarker`, "Frame" and
  "Present" as on D3D12), `CompileShader` (SPIR-V, see the register mapping above).
- **Present:** the presented texture is scaled into the window with its aspect kept (a linear
  blit, letterboxed in black), as the D3D12 present pass does for SDR.
- **Logged, for milestone 2:** `CreatePipeline` (returns nullptr, so the renderer skips its
  draws), `TextureIndex` / `SamplerIndex` (return 0, the black texture), a draw without a
  pipeline. Each is logged once. `CaptureNextPresent` is logged as milestone 3.

## Milestone 2: what the backend does

- **Device features** (all required, logged by name when missing): descriptor indexing with
  update-after-bind and partially bound arrays, buffer device address, scalar block layout,
  64-bit integers in shaders, independent blending, demote-to-helper (HLSL `discard`);
  `VK_KHR_maintenance5` when present (point size).
- **Bindings:** one pipeline layout for every raster pipeline. Sets 0-2 are the bindless 2D, 3D
  and cube views (one index space for the three, as D3D12's one heap; up to 65,536); set 3 the
  samplers (256); set 4 the four constant blocks as dynamic uniform buffers, one set per upload
  chunk. Push constants: the vertex, pixel and shared blocks' buffer addresses. Index 0 holds
  opaque black 2D, 3D and cube textures and a point-clamp sampler.
- **Shaders:** XenosRecomp's DXC to SPIR-V 1.6 for Vulkan 1.3 (`-fvk-use-dx-layout`,
  `-fvk-use-dx-position-w`), shader model 6.0 (no ray queries in raster shaders until
  milestone 4). Stage inputs and outputs are linked by semantic, as D3D12 links them:
  `vulkan_shader_compiler.cpp` gives TEXCOORDn location n and COLORn location 24 + n, after
  dropping XenosRecomp's `[[vk::location]]` attributes (UnleashedRecomp's table, which covers
  only some inputs and made one shader fail).
- **Pipelines** from `PipelineDesc`: vertex input (TEXCOORDn at location n, strides set with the
  buffers), blending, depth-stencil, cull and winding, dynamic rendering formats. The viewport
  is flipped (negative height), so the image and the winding are D3D's.
- **Draws:** a rendering scope stays open while the targets stay the same and no texture needs
  a barrier. Sampled textures move to a read-only layout before the draw, except the current
  targets (as D3D12's pending views). The constant blocks are bound with dynamic offsets.
- **As the D3D12 backend:** a copy within one texture is skipped and copies are clipped to both
  textures; clears of textures that are not render targets (or depth-stencil) do nothing; a
  draw with an empty scissor rectangle or no target is skipped.
- **Logged, for later milestones:** stream-output pipelines (the ray-tracing scene capture,
  milestone 4), HDR10 and `--capture-output` (both done in milestone 3). The startup shader prebuild counts
  every shader as "already cached" on Vulkan: it has no disk cache yet (milestone 5), so
  nothing is compiled ahead and shaders compile when first drawn.

## Verification of milestone 2

All runs used a scratch config and save folder (`mousetest2.ps1`), never the player's own.

- **Build:** clean, with no new warnings (`build\b404.log`).
- **Level 1 on Vulkan** (`Backend = vulkan --gpu-validation`, New Game into the alley, 215 s):
  87 shaders compiled, **0 failed**; **0 validation messages** (`build\vkg2.log`).
- **GPU-assisted validation** (`--gpu-based-validation`, which checks the bindless indices and
  image layouts at draw time): 0 messages apart from the layer's own notices that it adjusts
  settings (`build\vkgav.log`).
- **Same picture as D3D12.** The first comparison looked darker on Vulkan everywhere, HUD
  included. The cause: the scratch config has `HDR = on`, so D3D12 presented HDR10 at 240-nit
  paper white while Vulkan presented SDR. With `HDR = off` on D3D12 (`build\dxg5.log`; the D3D12
  debug layer reported no errors, only its performance warning ID 820, see "Verification of
  milestone 3"), screenshots of the same moment 120 s into the level: mean brightness of the whole
  frame 29.73 (Vulkan) and 29.85 (D3D12), health bar 40.4 and 40.4, the left wall 18.07 and
  18.09. At 175 s they differ only where the police light flashes, which is not in step.
- **Menus on Vulkan:** title, main menu, Options, PC Settings, Graphics and Ray tracing pages
  drawn as on D3D12 (screenshots).
- **The row:** with `Backend = vulkan` the box shows ticked; Enter on it logged
  "PC Settings: PC_Vulkan -> off" and the scratch `graphics.ini` then said `Backend = d3d12`.
- **ctest:** 9 of 9.
- **Not checked yet:** resizing and minimizing on Vulkan, `ReadTexture`, AMD and Intel GPUs
  (the first two were checked in milestone 3).

## Milestone 3: what the backend does

- **Shared with D3D12:** the present pass's HLSL moved from `d3d12_device.cpp` to
  `runtime/gpu/present_shaders.h`, and each backend compiles it (DXIL, SPIR-V), so both put the
  same picture on the screen. The Windows display query (is the window's display in HDR mode, its
  peak, Windows' SDR content brightness) moved from `d3d12/display_info.cpp` to
  `runtime/gpu/display_info_win32.cpp` (`display_info.h`, library `CondemnedDisplayInfo`): it
  asks the OS (DXGI outputs, DisplayConfig), not a graphics API. The D3D12 backend's own code
  is otherwise unchanged.
- **Present pass:** the swap-chain image is cleared black and the presented texture drawn into
  it with its aspect kept (a full-screen triangle with the linear-clamp sampler, as on D3D12;
  it replaced milestone 1's transfer blit). The colour matrix (`SetColorMatrix`, the colour-blind
  filters) is applied there in linear light. Marker "Present", with "Overlay" inside it.
- **HDR10:** chosen as on D3D12 (`ChooseOutputFormat`): when `HDR = on` and the window's display
  is in HDR mode, with the same automatic paper white and peak. The swap chain is then
  A2B10G10R10 in `VK_COLOR_SPACE_HDR10_ST2084_EXT` (instance extension
  `VK_EXT_swapchain_colorspace`), and the mastering metadata D3D12 sets is set through
  `VK_EXT_hdr_metadata` when the driver has it. Without the extension or the surface format it
  logs why and presents SDR. SDR is R8G8B8A8 as on D3D12 (B8G8R8A8 if the surface lacks it).
- **Overlay:** Dear ImGui's Vulkan backend (`imgui_impl_vulkan.cpp`, built as
  `CondemnedImGuiVulkan` with its functions from volk) draws into an R8G8B8A8 target with
  dynamic rendering; the present pass blends it over the picture with the D3D12 backend's
  shaders (HDR10: at paper white).
- **`--capture-output`:** the back buffer is copied to host memory after the present pass and
  written in the same "BBUF" format, with the DXGI number of the swap chain's format (24 for
  HDR10, 28 for R8G8B8A8, 87 for B8G8R8A8), so `tools/bbuf.py` reads it unchanged.
- **GPU frame time** (`GpuFrameMs`, used by dynamic resolution): timestamps at the start and end
  of each frame's command buffer, read when the frame slot is reused, as on D3D12.
- **Video memory** (`QueryVideoMemory`, the overlay's VRAM line): `VK_EXT_memory_budget` through
  VMA, summed over the device-local heaps; the driver's count for the process. It reads higher
  than D3D12's: about 480 MB in level 1 on Vulkan (with the validation layer on) against about
  250 MB on D3D12. Likely, not measured: with resizable BAR (this GPU's two heaps) VMA puts the
  host-written upload memory in device-local memory, which D3D12 keeps in system memory. Without
  the extension it reports nothing, and the overlay leaves the line out.
- **`present_shaders` test:** now also compiles the five present shaders to SPIR-V.

## Milestone 5: what the backend does

- **Pipeline cache** (`<shader cache>/vulkan/`, the same `cache_dir` as D3D12's):
  - `shaders/<xxh3>.spv`: compiled SPIR-V, keyed by the cache version, profile, extra
    arguments and HLSL, so DXC runs once per shader;
  - `pipelines.vkcache`: the `VkPipelineCache`, loaded only when its header's vendor, device and
    UUID match this GPU and driver;
  - `pipelines.manifest` and `blobs/`: one recipe per pipeline made (graphics, bindless compute
    or fixed compute), with what is needed to make it again.

  At start a background thread makes every listed pipeline (§8's startup builder); the frame's
  `CreatePipelineFor` and the compute creators take the ready ones by key. The files are written
  every 300 frames and at shutdown (temporary file, then rename).
- **Upscalers** (`vulkan_upscalers.h`). `CreateUpscaler` wraps an SDK backend, as D3D12's does.
  Each dispatch:
  - ends the rendering scope;
  - moves the inputs to `SHADER_READ_ONLY_OPTIMAL` and the output to `GENERAL`;
  - records the SDK's work into the frame's command buffer, under a marker with the SDK's name;
  - puts a full barrier after it and binds the draws' bindless sets again.

  The SDKs are:
  - **FSR** (`vulkan_upscaler_fsr.cpp`) through `amd_fidelityfx_loader_vk.dll`;
  - **XeSS** (`vulkan_upscaler_xess.cpp`) through `libxess.dll`'s Vulkan entry points;
  - **DLSS Super Resolution and Ray Reconstruction** (`vulkan_streamline.cpp`) through
    Streamline.
- **XeSS's requirements.** XeSS names instance extensions, device extensions and device
  features. They are added only when the instance and device have every one (XeSS patches the
  feature chain). If the device cannot be made with them, it is made again with the backend's own
  structures, and XeSS is left out (logged).
- **Streamline** (manual hooking, as on D3D12, from the same v2.14.16 release).
  - **Start.** A throwaway instance made with vulkan-1.dll's own functions looks for an NVIDIA
    GPU. If there is one, `sl.interposer.dll` is checked for NVIDIA's signature, loaded and
    initialised for Vulkan before the instance.
  - **Loading.** volk then loads every function through the interposer's
    `vkGetInstanceProcAddr`. It gives vulkan-1.dll's functions except the ones Streamline
    intercepts: instance and device creation (which add its extensions, features and queues and
    tell it the device), and the swap chain and present (which drive its per-frame work).
  - **Signature check.** `sl_security.h` defines its functions in the header, so both backends
    now share one copy (`runtime/gpu/streamline_signature.cpp`).
  - **Extra device features.** Where the GPU has them: `VK_KHR_present_id` (which Streamline's
    `VK_NV_low_latency2` needs but does not add) and `privateData` (used by Streamline and DLSS).
    FSR's shaders also need `shaderInt16` and linear compute derivatives, enabled where present.
- **Low latency.**
  - **AMD Anti-Lag 2** through `VK_AMD_anti_lag`:
    - the input stage in `LatencySleep`;
    - the present stage just before `vkQueuePresentKHR`, for the frame of the last
      `RenderSubmitEnd`.
  - **NVIDIA Reflex and PC Latency markers** through Streamline, as on D3D12.
  - **Locking.** Reflex's calls name the swap chain from the game thread, while acquire,
    present and remaking the swap chain need it externally synchronised. A shared mutex
    separates them (validation's thread-safety check found this).
- **Frame pacing**, as D3D12's `kMaxFrameLatency = 2`. Before each frame's simulation, the game
  thread waits on a timeline semaphore that every frame's submission counts up. It waits until at
  most one earlier frame is unfinished on the GPU. D3D12 waits on the swap chain's frame latency
  object instead.

## Milestone 6: Linux and Steam Deck

This PC has no Linux toolchain (WSL is off, and stays off). The code is made Linux-ready here
and checked on Windows; the Linux configure, build and `ctest` run in a cloud build of the
pushed commit. No game data leaves this PC: the cloud build has none, so it uses the host-only
configuration below.

**Host layer** (`runtime/kernel/`). The Win32 calls with real OS behaviour behind them go through
two small interfaces, each with a Win32 and a POSIX half:

- `host_os.h`: host threads that another thread can suspend (`NtSuspendThread`; POSIX uses
  SIGUSR1 / SIGUSR2 with a handshake), the executable's folder (`/proc/self/exe`), a lower
  thread priority (per-thread nice value) and the crash handler (vectored exception handler, or
  `sigaction` on SIGSEGV / SIGBUS / SIGILL / SIGFPE with an alternate stack). `kernel_objects.cpp`
  and `runner.cpp` use them.
- `host_file.h`: files for the `Nt*File` calls (`CreateFileW` / `ReadFile` with an offset, or
  `open` / `pread` / `pwrite` / `fstat` / `readdir`), with attributes and times as NT has them
  (100 ns since 1601) so the guest's structures are filled the same way. `kernel_io.cpp` uses it.
- `guest_memory.cpp`: the same 4 GB layout. On POSIX one `PROT_NONE` reservation, anonymous
  memory for [0, A0000000) and [E0000000, 4 GB), and one 512 MB `memfd` mapped at both
  0xA0000000 and 0xC0000000 so the physical views share their pages, as the Windows section does.
- `host_compat.h`: forced into the port's own sources outside Windows (CMake, `-include`). It
  gives the few Win32 / MSVC CRT names used for plain host services POSIX equivalents
  (`_stricmp`, `Sleep`, `ExitProcess`, `QueryPerformanceCounter`, `GetSystemTimeAsFileTime`,
  `_byteswap_*`, `localtime_s` ...), so those call sites are unchanged. Empty on Windows.

**Window and Vulkan surface.** `Rhi::NativeWindow` gains a window handle and two functions the
presenter fills from SDL3 (`SDL_Vulkan_GetInstanceExtensions`, `SDL_Vulkan_CreateSurface`; the
window is made with `SDL_WINDOW_VULKAN`). The Vulkan backend stays free of SDL and of window
systems: on Windows it keeps its Win32 surface (Streamline hooks `vkCreateWin32SurfaceKHR`), and
elsewhere it takes the instance extensions and the surface from those functions, and checks
presentation support once the surface exists. Outside Windows Vulkan is the only backend
(`Backend = d3d12` is logged and ignored).

**Shader compiler.** `libdxcompiler.so` and `libdxil.so` come from the XenosRecomp submodule
(`tools/XenosRecomp/thirdparty/dxc-bin/lib/x64`; nothing is downloaded) and are copied next to
the executable and `PresentShaderTest`; the backend loads them with `dlopen`. DXC's own
`WinAdapter.h` gives the COM types there.

**Audio.** Outside Windows the audio output is SDL3's (`runtime/audio/sdl_output.cpp`): one
5.1 float stream at 48 kHz, in SDL's 5.1 channel order, which is the render driver's.
XAudio2 and Windows spatial audio stay the Windows outputs; the `Output` setting is logged and
ignored elsewhere.

**Display.** `display_info_posix.cpp` reports the window's display as not found (logged once),
so HDR requests present SDR there, as on Windows when the display cannot be read. HDR on Linux
(through the surface's colour spaces) is not done yet.

**CMake.**

- `CONDEMNED_RHI_D3D12` is on by default on Windows only (`FATAL_ERROR` if turned on
  elsewhere). The Vulkan backend is always built when its headers are fetched; the old
  `CONDEMNED_RHI_VULKAN` option, unused before, is gone, so build folders that cached it OFF
  keep the backend.
- The windowed targets (SDL3, the shader translator, Dear ImGui, the renderer, input, audio)
  no longer depend on the D3D12 option.
- The upscaler SDKs, DirectStorage, Anti-Lag 2 and Streamline are found only in D3D12 builds,
  so only on Windows; NRD is Windows-only for now (its build runs `dxc.exe` and uses
  `/arch:AVX`). Without NRD the RT denoiser option says it is unavailable.
- **Host-only:** `-DCONDEMNED_HOST_ONLY=ON`, or no recompiled code in `recomp/generated`.
  `CondemnedRecomp` is replaced by an interface target with XenonRecomp's `ppc_context.h` and a
  placeholder `ppc_config.h` (a made-up image range; no guest code exists in such a build). The
  runtime libraries, the renderer, both backends and the unit tests are built; `runner.cpp`,
  the patches, `Condemned` and `CondemnedHeadless` and the boot / windowed tests are not.
- On Linux the Vulkan backend's headers (Vulkan-Headers, volk, VMA) still come from
  `tools/fetch_sdks.py`, as on Windows; without them only the backend's entry point is built.
- **Linux packages.** SDL3 is built from source and needs its video and audio back ends' dev
  packages, or it builds without them. On Ubuntu 24.04 the cloud build installed the X11,
  Wayland, ALSA and PulseAudio ones; something like `libx11-dev libxext-dev libxrandr-dev
  libxcursor-dev libxi-dev libxss-dev libxkbcommon-dev libwayland-dev wayland-protocols
  libegl-dev libasound2-dev libpulse-dev` (names differ by distribution). Also clang 18+,
  CMake 3.20+, Ninja and Python 3 for `tools/fetch_sdks.py`.
- **Linux-only build fixes** (found by the first Linux compile, commit 3efce6a):
  - FFmpeg uses `config-linux/config.h`, written by FFmpeg n9.1's `configure
    --target-os=linux` with the same options as the Windows one (only `config.h` differs);
    `/utf-8` is passed only to MSVC-style compilers; `libavcodec/file_open.c` is left out (it
    is for Windows DLL builds); it links Threads and libm.
  - DXC's `dxcapi.h` (`WinAdapter.h`) needs `-fms-extensions` outside Windows
    (`CondemnedXenosRecomp`, public, and `CondemnedGpuVulkan`).
  - `host_compat.h` takes `LARGE_INTEGER` and `FILETIME` from `WinAdapter.h` when that header
    is on the include path, rather than defining clashing ones.
  - Saves on Linux go to `$XDG_DATA_HOME/CondemnedPort/save` (or
    `~/.local/share/CondemnedPort/save`), where Windows uses `%LOCALAPPDATA%`.
  - `VK_ADD_LAYER_PATH` (for `--gpu-validation`) is set with `setenv` outside Windows.

**Steam Deck preset** (`graphics.ini Preset = steam_deck`; PC Settings > Graphics > "Preset",
the first row; `Port::Config::preset`). Choosing it writes, once: `Backend = vulkan`,
`Borderless = on`, `AspectRatio = auto`, `VSync = on`, `FrameRateLimit = 60`, `Upscaler = fsr`,
`UpscalerMode = quality`, `DynamicResolution = 60`, the ray-traced effects off and
`PerformanceOverlay = off`. The rows of the Graphics page and the PC Settings page under it
show the new values at once; borderless switches at once; the backend applies at the next start.
Every setting can still be changed afterwards; `Custom` changes nothing.

On the Deck's 1280x800 (16:10) screen the picture stays the game's 1280x720 (16:9), with bars
above and below: `AspectRatio` keeps 16:9 for anything narrower (Hor+ only widens). A real
16:10 picture would need a taller back buffer and the game's vertical field of view and HUD
layout checked in game; that is not done. FSR's Vulkan DLLs are Windows builds, so on Linux the
`Upscaler = fsr` line has no effect (logged); it applies on Windows on the Deck.

## Verification of milestone 6

On Windows (RTX 3080 Ti), as the earlier milestones:

- **Build:** clean, no new warnings (`b434.log`). **ctest:** 9 of 9 (91.4 s).
- **Host-only build** (`cmake -B build/hostonly ... -DCONDEMNED_HOST_ONLY=ON`, clang-cl): clean,
  "Host-only build" in the configure log, the Vulkan backend found; `ctest` 5 of 5
  (present_shaders, material_overrides, xui_roundtrip, audio_dynamic_range, game_pause_clocks).
- **Preset from the menu** (scratch config and save folder; keys sent to the window): Options >
  PC Settings > Graphics opened with 11 of 11 rows; Right on "Preset" logged "Settings preset:
  Steam Deck (16:10) applied", and the scratch `graphics.ini` had every line of the preset. The
  Graphics page showed AMD FSR, Quality, 60 fps at once.
- **Vulkan with the preset**, New Game into the alley: the level renders at 60 fps (the cap),
  FSR 3.1.6 Quality on Vulkan with dynamic resolution, exit code 4 (the watchdog, as in every
  test run). The guest's files (33 opened), threads and guest memory now go through the new host
  layer. With `--gpu-validation`: only AMD's known SPD storage-format warnings (milestone 5).
- **D3D12 with the same settings:** the intro film and the title render as before, at 60 fps.

**Linux (cloud build of 6bfceda plus 3efce6a):** Ubuntu 24.04, clang 18.1.3, CMake 3.28,
Ninja, host-only (the cloud has no game data), with Vulkan-Headers, volk and VMA at their pinned
versions. No errors and no warnings in the port's own code; `ctest` 4 of 4 (`present_shaders`
compiles the present shaders to SPIR-V through the submodule's `libdxcompiler.so`).

**After merging 3efce6a, on Windows:** clean build with no warnings (`b435.log`), `ctest` 9 of 9
(91.6 s), and New Game into the alley on Vulkan and on D3D12 with the preset's settings: the
same picture on both at 160 s, at the 60 fps cap, exit code 4 on both.

**Not checked:** the game on Linux. The POSIX halves of the host layer, guest memory, SDL audio
and the SDL Vulkan surface compile and link there, but none has run with the game: that needs
the game data and a Linux machine or a Steam Deck.

## Verification of milestone 5

As for milestone 4: scratch config and save folder, New Game into the alley, 1728x720,
RTX 3080 Ti. The captures are at 160 s, compared as 8-bit SDR (`HDR = off`) with D3D12
under the same settings. The police light at the end of the alley flashes and is not in step
between runs, so the centre third is reported apart.

- **Build:** clean, with no new warnings (`b423.log`). **ctest:** 9 of 9.
- **Pipeline cache:**
  - first launch with an empty cache: "0 bytes loaded, 0 pipelines listed";
  - second launch: "pipeline cache 2259383 bytes loaded, 110 pipelines listed", "pre-built 110
    pipelines (28 of them compute) in 150.0 ms (0 not made)";
  - NRD's denoiser creation went from about 100 ms to about 12 ms;
  - 0 validation messages on both launches.
- **FSR 3.1.6, Quality** (1152x480 to 1728x720):
  - 0 validation errors. AMD's own shaders give one kind of warning: they declare 32-bit
    storage formats for 16-bit float images, in FSR's SPD mip chain;
  - against D3D12: mean difference 0.04/255 left and right of the light, 0.63/255 overall, no
    pixel off by more than 16 outside the light.
- **XeSS 2.0.2:** runs, with 0 validation messages.
- **DLSS 310.9.16 Super Resolution, Quality**, with Reflex on:
  - 0 validation errors after the fixes above;
  - against D3D12: mean difference 0.21/255, 0.00% of pixels off by more than 16.
- **DLSS Ray Reconstruction 310.9.16** (shadows, AO, GI and reflections on):
  - 0 validation messages;
  - against D3D12: the same picture; the difference is the light's colour (blue against red in
    the two frames). Left of it the mean difference is 0.15/255, with 0.00% of pixels off by
    more than 16.
- **Reflex**, measured as simulation start to GPU end (NVIDIA's report):
  - VSync off: 20-21 ms on Vulkan and 21-22 ms on D3D12;
  - VSync on: 27.7 ms on Vulkan (36 ms before the frame pacing) and 16.6 ms on D3D12. With
    FIFO, frames wait for a swap chain image on the GPU. Present-wait cannot pace from the game
    thread: `vkWaitForPresentKHR` needs the swap chain externally synchronised.
- **Known:**
  - Streamline logs that three of its Vulkan hooks (`CmdBindPipeline`,
    `CmdBindDescriptorSets`, `BeginCommandBuffer`) are not supported with manual hooking. They
    are for its command-list state tracking, which is off: the backend binds its own state again
    after each evaluation.
  - With `--gpu-validation` and Streamline loaded, `ExitProcess` ends with 0xC0000409 while
    the validation layer unloads. Without validation the exit is clean (exit code 4 in the test
    runs).
  - Anti-Lag 2 is untested: there is no AMD GPU here. The log says "not available (no
    VK_AMD_anti_lag ...)" on NVIDIA.
  - FSR Ray Regeneration stays D3D12-only: FSR SDK v2.4.0 has no Vulkan denoiser.

## Milestone 4: what the backend does

Phase 5's ray tracing runs on Vulkan through the same `Rhi::Device` calls as on D3D12;
`runtime/rt/` did not change apart from passing NRD's SPIR-V binding offsets through.

- **All or nothing.** `RayTracingSupported()` is true only with `VK_KHR_acceleration_structure`,
  `VK_KHR_ray_query`, `VK_KHR_deferred_host_operations` and `VK_EXT_transform_feedback`, their
  features, storage images read and written without a format, and at least 6 descriptor sets.
  Otherwise the log says which is missing ("Vulkan: no ray tracing: ...") and the game draws
  as with every `Rt*` setting off, as D3D12 does on a GPU without DXR.
- **Compute derivatives.** NRD's shaders use quad intrinsics in compute shaders, which need
  `VK_NV_compute_shader_derivatives` or `VK_KHR_compute_shader_derivatives`. The SPIR-V names
  one; the backend renames it to the one the device has (`RenameExtension`).
- **Bindless compute pipelines** (`CreateComputePipeline`, the RT passes' own shaders). Sets 0-3
  are the bindless textures and samplers, shared with the graphics layout (their stage flags now
  include compute). Set 4 is the pass's own: constants (b0) at binding 0, the scene (t0) at 1,
  two structured buffers (t1, t2) at 2-3, six storage images (u0-u5) at 4-9. DXC's
  `-fvk-bind-register` puts each register there (`ComputeBindArgs`). Each dispatch writes a set
  from a per-frame descriptor pool, reset when the frame's slot comes round again. Absent
  bindings get dummies: a buffer, a 1x1 storage image, and a scene with no instances.
- **Storage image formats.** XenosRecomp's DXC (1.8.2407) types every `RWTexture2D<float4>` as
  `Rgba32f` and ignores `[[vk::image_format("unknown")]]`, while the textures are RGBA16F,
  R16G16F, R8, A2B10G10R10 and others. Validation reports that loads and stores would then be
  undefined. `UnknownStorageFormats` rewrites every storage image type in the SPIR-V to the
  Unknown format (as a D3D typed UAV), merging types that become alike, and adds the
  read and write without-format capabilities.
- **Fixed pipelines** (`CreateFixedComputePipeline`, NRD). NRD's library has SPIR-V built in
  (`NRD_EMBEDS_SPIRV_SHADERS`, compiled by ShaderMake with XenosRecomp's DXC). Each register
  space is one set; each register its own binding, at NRD's `spirvBindingOffsets` (sampler,
  texture, constant, storage shifts in `FixedComputeDesc`). The two samplers are immutable.
  A pipeline whose bindings would overlap fails with a message rather than binding wrongly.
- **Acceleration structures.** `BuildBottomLevel` and `BuildTopLevel` record
  `vkCmdBuildAccelerationStructuresKHR` with "BLAS build" and "TLAS build" debug labels, scratch
  from a buffer aligned to the device's scratch alignment, and a barrier to the readers. The
  top level's instances are written to upload memory, which is created with the build-input
  usage when ray tracing is on.
- **Ray queries in pixel shaders.** Set 5 of the graphics layout (with ray tracing) is the scene
  and two buffers for the raster passes that trace (`SetRasterRayBindings`); with nothing bound
  it holds the empty scene. Pixel shaders that trace are compiled as `ps_6_5`.
- **Stream output** (the capture of the game's skinned geometry). The capture vertex shader's
  SPIR-V gets `Xfb` and the offsets added (`AddTransformFeedback`: position at 0, the first
  output at 16, a 32-byte stride). The pipeline discards rasterization; each capture draw is in
  its own rendering scope with no attachments, between `vkCmdBeginTransformFeedbackEXT` and
  `vkCmdEndTransformFeedbackEXT`, with the counter buffer continuing an earlier capture or
  starting fresh after a reset, and a barrier after it.
- **Reads without waiting** (`RequestRead` / `FetchRead`, ReSTIR's and the static cache's
  feedback): copies into host memory fetched once the frame's fence has passed.

## Verification of milestone 4

All runs used a scratch config and save folder (`mousetest2.ps1`), never the player's own:
New Game into the alley, 1728x720 on the HDR display, RTX 3080 Ti.

- **Build:** clean, with no new warnings (`build413.log`); NRD's 159 shaders built as DXIL and
  SPIR-V. **ctest:** 9 of 9.
- **Device:** "Vulkan: ray tracing (acceleration structures, ray queries, transform feedback);
  NRD's shaders with compute shader derivatives".
- **Validation** (`--gpu-validation`), 0 validation messages in each of:
  - `RtShadows`, `RtAo`, `RtGi`, `RtReflections`, `RtStaticCache` on, walking (`buildkrt3.log`):
    BLAS of up to 13,457 triangles from 43 draws, ReSTIR GI with history, NRD ReBLUR,
    reflections with 43 draws in the hit table;
  - `RtPathTracing = on`, `RtBounces = 3` (`buildkpt1.log`): ReBLUR diffuse and specular;
  - `RtSoftShadows = off`, `RtRestir = off`, `RtNrd = off`, `RtLightRadius = 8` with the four
    hybrid effects (`buildkrt4.log`).

  The first runs found what is fixed above: NRD's registers sharing one binding, the storage
  image formats, and the instance buffer's missing build-input usage.
- **Against D3D12**, back-buffer captures 160 s in, the same view of the alley (`tools/bbuf.py`):
  - hybrid (shadows, AO, GI, reflections, static cache): mean 3.7 nits (Vulkan) and 3.6
    (D3D12), 99th percentile 78.1 and 78.0, maximum 416.4 on both; 0.6% of pixels differ by
    more than 32 of 1023 PQ steps in any channel;
  - path tracing (3 bounces): mean 4.3 and 3.9 nits, 99th percentile 80.2 and 80.0. The
    difference is the police light, which flashes and is not in step (path-traced bounce light
    spreads its red over the back wall): left of it 0.03% of pixels differ by more than 32
    steps, right of it 0.00%.
- **Not checked yet:** AMD and Intel GPUs. `RtRayReconstruction` was checked in milestone 5;
  `RtRayRegeneration` stays D3D12-only.

## Verification of milestone 3

All runs used a scratch config and save folder (`mousetest2.ps1`), never the player's own. The
display: a 1728x720 window on an HDR display (Windows HDR on, 418 nits peak, SDR content
brightness 240 nits).

- **Build:** clean, with no new warnings (`build\b409.log`).
- **HDR10 on Vulkan** (`Backend = vulkan`, `HDR = on`, `PerformanceOverlay = on`,
  `--gpu-validation`, New Game into the alley, 215 s, `build\vkm3b.log`): "Vulkan: display
  \\.\DISPLAY1: HDR mode, 418 nits peak", "paper white auto: 240 nits", "peak brightness auto:
  418 nits", "HDR10 output: ... A2B10G10R10_UNORM ... metadata set"; 87 shaders, 0 failed; **0
  validation messages**. (The first run found two validation errors of mine, fixed: the timestamp
  pool was made after the first frame opened, and the present pipelines declared a dynamic
  vertex stride that Dear ImGui's pipeline resets.)
- **Against D3D12** (the same run on D3D12, `build\dxm3.log`), back-buffer captures read with
  `tools/bbuf.py`, 160 s in, the same view of the alley: mean 4.2 nits (Vulkan) and 3.9 (D3D12),
  99th percentile 81.9 and 81.6, 99.9th 240 and 240, maximum 416.4 and 416.4, 0.004% of pixels
  above 80% of peak on both, none outside Rec.709. The difference is the police light, which
  flashes red or blue and is not in step. (At 100 s the two runs were at different shots of the
  opening scene, so those captures are not comparable.)
- **Colour filter** (`ColorFilter = deuteranopia`, `HDR = off`, the main menu): mean RGB of the
  frame 62.91 / 52.63 / 45.53 on both backends.
- **Overlay:** drawn on Vulkan in SDR and HDR10 (screenshots), with frame times, lows and VRAM.
- **GPU frame time:** a temporary log (removed before the commit) showed 0.14-0.37 ms per frame
  in the main menu, updated every frame.
- **Resize, minimize, restore** (`build\vkresize.log`; a helper resized the window to
  1200x900, minimized and restored it): swap chain remade at 1184x861, the picture fitted with its
  aspect kept, the overlay at the new size, 0 validation messages.
- **`ReadTexture`** (`--check-frame 300`): the same result as D3D12, 18,634 distinct colours and
  18.2% lit. The check wants 20%, so both exit 6 on that dark frame: a property of the frame,
  not of the backend.
- **D3D12 debug layer:** no errors. It does report performance warning ID 820 ("clear values do
  not match those passed to resource creation") a few times per run. It predates this
  milestone (5 times in milestone 2's `build\dxg5.log` too) and comes from the D3D12 backend's
  clears: a slower clear, not a wrong picture.
- **ctest:** 9 of 9.
- **Not checked yet:** AMD and Intel GPUs; Vulkan on a display in SDR mode (this one stays in HDR
  mode; the SDR path ran with `HDR = off`).

## Verification of milestone 1

- **Build:** clean, with no new warnings (`build\b397.log`). The validation layer built with
  `tools/build_vulkan_layers.py` (`build\vklayers.log`).
- **`Backend = vulkan --gpu-validation`** (scratch config, 75 s, through the title screen):
  "Vulkan: validation layer on", "Vulkan: NVIDIA GeForce RTX 3080 Ti (Vulkan 1.4.351 ...)",
  "Vulkan swap chain: 1728x720, 3 images, format 44, FIFO (VSync)"; the frame loop ran (5,286
  frames presented); **0 validation messages**; exit code 4 (the test script's normal end).
- **Present path:** a one-off build that cleared the window dark red instead of black showed a
  red window (screenshot), so acquire, clear, submit and present reach the screen. The colour
  was put back before the commit.
- **D3D12 unchanged:** a default run with `--gpu-validation` reached the menu with no D3D12
  debug-layer messages.
- **ctest:** 9 of 9.
- **Not checked yet:** resizing and minimizing the window on Vulkan, and `ReadTexture` (no
  caller runs on Vulkan until milestone 2).

## Verification of milestone 0

- **Build:** clean, with no new warnings (`build\b391.log`).
- **`Backend = vulkan`** (scratch config): the two log lines above, then D3D12 started ("D3D12:
  display ...") and the run ended normally (exit code 4, the test script's normal end).
- **ctest:** 9 of 9.
