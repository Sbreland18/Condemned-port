# Open items from Phases 4 to 6, worked on after Phase 7

Each section names the item and where it was left open, what changed, and how it was checked.
Every commit was built with clang-cl (RelWithDebInfo), with no new warnings and ctest green.

## True 16:10 (Steam Deck)

Left open in docs/phase6-wrapup.md: the Deck preset kept the 16:9 picture with bars.

`AspectRatio = 16:10` (or `auto` on a 16:10 display) now gives a **1280x800** picture.
It keeps the same width of view as 16:9 and shows more above and below (Vert+). Narrower than
16:10 is kept at 16:10. 16:9 and wider are unchanged.

* **Size** (`runtime/kernel/port_config.cpp`).
  * Below 16:9, `ResolveRenderSize` keeps 1280 wide and makes the height `1280 / aspect`,
    rounded to 16 lines (800 at most).
  * The video-mode and display-information shims report that height
    (`kernel_video_info.cpp`).
  * The device-mode hook writes it with the width (`patches/widescreen.cpp`). Log: "device
    mode 1280 x 720 -> 1280 x 800".
* **Field of view** (`patches/widescreen.cpp`, hook on `sub_828F8DE0`).
  * The title stores the vertical FOV and derives the horizontal one from the viewport
    rectangle: `fov_x = 2 atan(tan(fov_y / 2) * w / h)`. The instructions are quoted at the
    hook.
  * At 1280x800 that would narrow the view (Hor-). For rectangles taller than 16:9 the hook
    widens `fov_y` so that `fov_x` stays the 16:9 value. Log: "Vert+: rect 1280 x 800, fov_y
    1.3090 -> 1.4120 rad".
* **Bloom.** The bloom passes' hard-coded `(1280, 720)` screen size (vertex constant c255)
  becomes the back buffer's size in both axes. Before, only the width was replaced, for Hor+.
* **Menus** (`patches/xui_center.cpp`). XUI scenes authored at 1280x720 are moved down by
  `(height - 720) / 2`, as wide frames move them right. The HUD lays itself out on the canvas:
  the health bar is in the same place.
* **Settings.** PC Settings > Aspect ratio gains "16:10", and the graphics.ini comment explains
  it. The Steam Deck preset's `AspectRatio = auto` gives 1280x800 on the Deck.

**Verified** (same save and settings, New Game into the level 1 alley):

* 16:9 and 16:10 frames: the left wall and the right bin are at the same places, so the
  horizontal view is the same. 16:10 shows more sky above the far building and more of the
  ground below, with no stretching. The health bar is in the same place.
* The main menu is centred, with 40 lines above and below. The pause menu and the title
  cards are drawn correctly.
* Checked on this PC's window (D3D12). The Vulkan backend uses the same sizes, but the Deck
  itself was not available.

## Photo Mode pauses sound

Left open in docs/phase5-wrapup.md: Photo Mode froze the world (its clocks stop,
`Kernel::SetClocksStopped`), but its sound kept playing.

`kernel_audio.cpp`'s render-driver thread now makes no callbacks into the title while the
clocks are stopped, so the title's voices hold where they are. The output plays silence, the
same way Pause on Focus Loss already stops sound. Only the audio thread waits: the game keeps
drawing the frozen world for the free camera. When Photo Mode closes, the callbacks resume
from the same point. It is logged both ways.

**Verified** in level 1: F9 at 90 s, then again at 100 s. The log shows "Game clocks
stopped (Photo Mode on)", then "render-driver client 0 holds at callback #23294", then
"resumes at callback #23294 after 10.0 s". No title audio frame was made during Photo
Mode. ctest passes 14 of 14.

## Vulkan VSync latency

Left open in docs/phase6-vulkan.md: with VSync on, Reflex measured 27.7 ms from simulation
start to GPU end on Vulkan, against 16.6 ms on D3D12.

**Cause.** On D3D12 the game thread waits on the swap chain's frame latency object. That object
releases the thread only when a present has left the display queue. On Vulkan the game thread
waited for the GPU to *finish* frame n-2. With VSync the GPU finishes quickly, so the game
thread was not held back by the display. Frames then queued between the game thread and the
FIFO presents, each costing a refresh.

**Fix** (`runtime/gpu/vulkan/vulkan_device.cpp`):
* **Present ids.** With `VK_KHR_present_id` and `VK_KHR_present_wait` enabled where the GPU has
  them, every present carries an id.
* **The render thread waits.** After presenting frame `id`, the render thread waits
  (`vkWaitForPresentKHR`, at most 100 ms) until frame `id - 1` is on screen. It then publishes
  that frame as shown. The wait is made under `m_swapchain_use`: the render thread is then the
  swap chain's only user, as the call requires. That was the earlier objection to present-wait
  pacing, which assumed the wait had to come from the game thread.
* **The game thread waits.** With VSync, `LatencySleep` waits until frame n-2 is *shown*, as on
  D3D12. Without VSync, or without the extensions, it waits on the GPU timeline as before.
  Frames that are not presented count as shown, so a minimized window never holds the game.
* **The image wait.** Only the present pass now waits for the swap chain image (the acquire
  semaphore waits at colour-attachment output, not all commands). The frame's own rendering
  no longer waits for the display. That alone did not change the figures, but it is the
  correct dependency.
* **Log.** The swap chain log line now ends "paced by present wait".

**Verified.** RTX 3080 Ti, 144 Hz, VSync on, Reflex on, level 1. Each value is the driver's
mean over 64 frames:

| | Menus (frames 3000, 6000) | Gameplay (frames 9000 to 18000) |
| --- | --- | --- |
| D3D12 | 15.6 / 15.0 ms | 48.2 / 48.3 / 42.6 / 42.3 ms |
| Vulkan before | 26.8 / 26.8 ms | 57.9 / 44.3 / 43.8 / 45.3 ms |
| Vulkan after | 14.8 / 15.0 ms | 34.8 / 33.1 / 30.2 / 30.6 ms |

* The frame rate is unchanged: frame 18000 was reached at the same time.
* `--gpu-validation` gives 0 validation messages, and the run exits normally.
* ctest passes 14 of 14.

## Exit crash with Vulkan, DLSS and validation

Left open in docs/phase6-vulkan.md: with `--gpu-validation`, `Backend = vulkan` and DLSS, the
program ended with 0xC0000409 instead of its exit code.

**Cause.** Read from the crash dump (`%LOCALAPPDATA%\CrashDumps`, with lldb):
`ExitProcess` -> `LdrShutdownProcess` -> `nvngx_dlssd.dll`, whose DLL detach destroys its
samplers -> `VkLayer_khronos_validation.dll` `vulkan_layer_chassis::DestroySampler` ->
`vvl::GetDeviceFromKey` -> `abort`. The validation layer's own detach had already dropped the
device, and Windows chooses the detach order.

**Fix.** The runtime never tears its devices down at exit, because guest threads are still
running. So nothing needs the DLLs' detach code. Every exit now goes through
`Kernel::EndProcess` (`runtime/kernel/process_exit.h`): it flushes stdio, then calls
`TerminateProcess`, which runs no DLL detach. That is the same as the existing `_Exit` outside
Windows. The 11 `ExitProcess` calls changed are in `condemned_main.cpp`, `runner.cpp`,
`kernel_core.cpp` and `kernel_objects.cpp`. The log is flushed after every line, so nothing is
lost.

**Verified.**
* The same run (Vulkan, DLSS Quality with Ray Reconstruction available, Reflex,
  `--gpu-validation`, level 1, 110 s) went from exit 0xC0000409 to exit 4, the watchdog's code,
  twice. There were 0 validation messages and no new crash dump.
* D3D12 with DLSS and validation also exits with 4.
* ctest passes 14 of 14.

### What is written before the program ends

The question was whether ending with `TerminateProcess` loses anything written at exit. Each
writer was checked:

* **Pipeline caches.** The comments said they were "saved every 300 frames and at exit". The
  exit save sat in the device destructors, which had never run, under `ExitProcess` either:
  the logs of earlier runs have no "pipelines this run" line. A quit within 300 frames of new
  pipelines lost them. `EndProcess` now runs an exit hook, set by `condemned_main.cpp` before
  the guest starts. It calls `Rhi::Device::SaveCaches()`:
  * D3D12: `SavePipelineLibrary()`, under its library mutex, writes the library and both
    manifests;
  * Vulkan: `SaveDiskCache()`, under a new save mutex, writes the cache and manifest.

  A second thread ending at the same time waits, so the hook runs once.
* **Settings** (graphics.ini, bindings.ini, audio.ini) are written whole, with a scoped
  `std::ofstream`, when a setting changes.
* **achievements.json** is written (temporary file, then rename) at each unlock.
* **Game saves** go straight to `WriteFile` (`HostFile::WriteAt`), which survives the end of
  the process.
* **The log** is flushed after every line. Streamline's messages reach it through its
  callback. NGX writes no log file here.
* **NRC** keeps no state on disk.

**Verified** (scratch config and save folders, the harness's):

| Run | Result |
| --- | --- |
| Empty shader cache, Vulkan, 30 fps limit, unlock of achievement 33 at 3 s, quit at 8 s (about 200 frames) | `vulkan/pipelines.vkcache` (121 KB) and `pipelines.manifest` were written at exit; achievements.json lists achievement 33 |
| Same with D3D12 | "D3D12: pipeline cache saved (8274 bytes ... 5 created)" at exit; the library and manifest are there |
| PC Settings > VSync turned off, quit about 150 frames later | the scratch graphics.ini says `VSync = off` |

ctest passes 14 of 14.

## D3D12 debug-layer warnings (ID 820, ID 989)

Left open in docs/phase5-rt.md: with `--gpu-validation`, five ID 820 warnings per run ("clear
values do not match those passed to resource creation"). Five ID 989 warnings also appeared
("CheckFeatureSupport is superseded by ID3D12Device16::CheckFeatureSupport1").

**ID 820.** Every render target was created with transparent black as its optimized clear
value. Two kinds of target were first cleared to *opaque* black:
* each resolve target, at creation;
* the eDRAM colour target, at creation.

A temporary log of every mismatched clear showed that the title's own clears after each
resolve (`RB_COLOR_CLEAR`) are transparent black on the eDRAM target. So:
* `Rhi::TextureDesc` gains `clear_color`, which D3D12 uses as the optimized value. The resolve
  targets ask for opaque black, as they are cleared.
* The eDRAM target keeps transparent black, and its first clear is now transparent black too.
  Its contents before the title's first draw are undefined on the console as well.

**ID 989.** The device's feature checks go through `CheckFeatureSupport1` with the Agility SDK
version (`D3D12_SDK_VERSION`, 621) where the runtime has `ID3D12Device16`. They fall back to
the old call otherwise. The log says which: "D3D12: feature checks through
CheckFeatureSupport1".
* `d3d12_device.cpp` alone now compiles against the Agility SDK's `d3d12.h` (the runtime it
  ships with). The Windows SDK's header has no `ID3D12Device16`.
* Three 989 warnings remain. None comes from our code: all of its calls go through the new
  path, and a temporary log showed no fallback. They come from a library loaded at startup
  (Streamline and NVIDIA's DLLs load even without an upscaler, for Reflex).

**Verified** (`--gpu-validation`, D3D12, DLSS Quality, level 1, 130 s):

| | Before | After |
| --- | --- | --- |
| ID 820 | 5 | 0 |
| ID 989, with DLSS | 5 | 3 (NVIDIA's) |
| ID 989, no upscaler | 5 | 3 |

* The reported capabilities are unchanged: DXR 1.2, shader model 6.9, SER and OMM yes, LinAlg
  no.
* ctest passes 14 of 14.

## Pixel shaders that failed to compile

Left open in docs/phase4-modern.md: 12 of the shader library's 424 pixel-shader variants failed
in DXC at the start-up prebuild. Two causes in the translator, both fixed in XenosRecomp
(`tools/XenosRecomp`, this port's fork):

* **9 variants, `undeclared identifier 'i31'`.** These are two shaders of 174 and 198 dwords,
  each with 3 interpolator counts and other variants. They loop on a loop constant the title
  sets at run time with `SetPixelShaderConstantI`; pixel shaders use i16 to i31. The
  translator only declares `int4 iN` for loop constants the shader defines itself.
  * Now a loop on any other constant reads `xenosLoopCount(N)`.
  * The shader header (`runtime/gpu/xenos_shader_common.h`) gives it from
    `g_LoopConstants`, at c20 to c27 of the shared constant block. Under SPIR-V it is a raw
    load at byte 320 onward.
  * Each draw copies the 32 loop-constant registers (`SHADER_CONSTANT_LOOP_00`, 0x4908 onward)
    there. The count is bits 0 to 7, the field the translator's own loops already use.
* **3 variants, `undeclared identifier 'oDepth'`.** A 33-dword shader exports depth. The
  microcode container described every pixel shader as writing colour 0 only, so `oDepth` was
  never declared.
  * The container now sets the outputs from the shader's ALU exports: colours 0 to 3 and
    depth.
  * A temporary dump of its exports showed the depth export is the *scalar* half of an
    instruction whose vector destination is register 61 (PSDepth), with an empty vector
    mask. So an export's scalar half counts towards `vectorDest`.

**Verified.**
* D3D12 prebuild: "424 variants: 3 compiled now, 421 already cached, 0 failed". It was 12
  failed. The other 421 shaders' HLSL is unchanged: they were still in the cache.
* Vulkan with `--gpu-validation`: "424 compiled now ... 0 failed", with 0 validation messages.
* Level 1 looks as before.
* ctest passes 14 of 14.
* No run has yet drawn these shaders, so their picture is not checked.

## Neural textures as BC7

Left open in docs/phase5-wrapup.md: `.ntc` replacements were decoded to RGBA8. They are now
encoded to BC7 on the GPU right after the decode, which takes a quarter of the video memory.

* It is `graphics.ini NeuralTexturesBc7 = on`, with a row on the Advanced page.
* The log reports each texture's BC7 quality against its decode: 46.5 to 46.7 dB on the 18
  test textures.
* The encoder's pipelines are made at start, in the background.

Details and verification are in docs/phase5-rt.md, "Neural textures kept as BC7".

## Neural Radiance Cache tuning

The cache's two scene-dependent settings are now `RtNrcRadiance` and `RtNrcFeatureSize` (ini
only). A sweep in level 1 found no measurable difference in picture or speed, so the defaults
stay. See docs/phase5-rt.md, "Neural Radiance Cache: tuning".

## RTX 5090 results

Run on a second PC: GeForce RTX 5090, driver 621.24, Streamline 2.14.16 (DLSS 310.9.16).
Level 1, the path-traced alley, Ultra preset (DLSS Quality, every RT option on), fresh
scratch save and config each run, 10-second statistics windows. The output was the 4K LG
screen on the 5090 (3840x2160 borderless, 60 Hz, SDR: Windows HDR is off on it), unless the
table says 2560x720 (the PC's other screen, driven by its Intel iGPU, with the 5090
rendering). The game renders 2560x720 at most (the 32:9 logical size), so 4K output is
letterboxed. "GPU" is the frame command list's own time (the new "GPU ... ms a frame" in the
statistics line). Commits: e5309f6, 486d451, 7e74de1, dfca99d, a38e6de on `rtx50-tests`.

**The alley is CPU-bound** at about 72 rendered fps whatever the GPU work: the GPU is busy
about 5-9 ms of each ~14 ms frame.

**SER and OMM** (DXR 1.2, both `in use` in the log), 3840x2160, 114-174 s:

| Render (mean of 7 windows) | SER + OMM off | SER + OMM on |
|---|---|---|
| DLSS Quality (1707x480) | 70.3 fps | 66.7 fps |
| DLAA (2560x720) | 70.7 fps, GPU 8.74 ms | 69.9 fps, GPU 8.74 ms |

No gain: with DLAA the GPU's time a frame is the same to 0.01 ms. The DLSS Quality pair's
3.6 fps difference is within run-to-run noise here: that pair had no GPU timing, and fps
follows the CPU. At 2560x720 the result was the same: 63.9 fps off, 64.8 on.

**Frame generation**, gameplay windows 114-174 s with the camera turning (`--press
RSRIGHT@148:20`), rendered / displayed fps:

| Mode | 2560x720 (iGPU screen) | 3840x2160, VSync off | 3840x2160, VSync on (60 Hz) |
|---|---|---|---|
| Off | 66-68 | 62-73 | — |
| DLSS 2x | 136 | 63-77 / 126-154 | 29.5 / 59.0 |
| DLSS 3x | 191-210 | — | — |
| DLSS 4x | 250-272 | 73-84 / 292-335 | 14.8 / 59.0 |
| DLSS 6x | 384-412 | 63-76 / 377-456 | — |
| FSR 2x | 132-145 | 61-74 / 121-149 | 30.0 / 60.0 |
| XeSS 2x | 118-134 | 57-66 / 114-133 | 29.5 / 59.0 |

* The multiples hold: displayed is the factor times rendered. During the intro (rendering
  about 150 fps), DLSS 4x showed 601 fps.
* With VSync on, every SDK holds the displayed rate at the refresh rate, steady to 0.1 fps in
  every window. The game then renders refresh / factor. The cost is latency (simulation start
  to present): DLSS 2x 35 ms, 4x 69 ms; XeSS 2x 68 ms; FSR 2x 99 ms. FSR's and XeSS's Present
  blocks for 16-20 ms. With VSync off: DLSS 40-41 ms, FSR 40-42 ms, XeSS 30-32 ms.
* Changing the multiple from the menu (2x, 3x, 4x, 6x, back to 2x) works without a restart,
  as do DLSS to XeSS, FSR and off. Resizing after a change holds the new rate (5d1cf69).
* Once, in a DLSS 2x run, displayed fell to the rendered rate for the last 10 s, after
  Streamline's "flipMetering ... FC feedback: 1". A screen capture (GDI) had just been taken.
  A rerun without captures held 142-154 fps for 230 s.
* **UI colour and alpha** (dfca99d): DLSS now gets `kBufferTypeUIColorAndAlpha` (RGBA16F,
  the HUD from the element masks plus the port's overlay) and lays it over generated frames.
  At 4x and 6x with the camera turning, the health bar, subtitles and overlay text are sharp
  in every capture. Desktop captures cannot pick out generated frames, so this is "no
  smearing seen", not frame-by-frame proof. With `--gpu-validation` the debug layer reports no
  errors: ID 989 (from NVIDIA's DLLs) and ID 820. ID 820 here is the letterbox clear of the
  back buffer: swap-chain buffers cannot have an optimized clear colour, so it appears whenever
  bars are drawn, with or without frame generation.

**HDR10, 175 Hz and G-Sync**, on the PC's Samsung Odyssey (3440x1440, Windows HDR on, 175 Hz,
G-Sync on, as set by Spencer; nothing changed here). Borderless 3440x1440, HDR10 (paper
white auto 240 nits from Windows, peak auto 400 nits = the display's), 114-174 s, camera
turning. VRR runs: VSync off with `FrameRateLimit` at 170 / factor, so the displayed rate
stays under the refresh rate. "Lows" are the overlay's rendered-frame 1% / 0.1% lows at 158 s.

| Mode | VSync on: rendered / displayed | Latency | G-Sync, cap: rendered / displayed | Latency |
|---|---|---|---|---|
| Off | — | — | 71-88 / same (cap 170) | 34-42 ms |
| DLSS 2x | 71-85 / 141-171 | 27-42 ms | 70-85 / 141-170 (cap 85) | 27-42 ms |
| DLSS 4x | 43.7 / 175.0, lows 41 / 40 | 24 ms | 42.0 / 168.0 (cap 42) | 37-39 ms |
| DLSS 6x | 29.2 / 175.0, lows 28 / 27 | 36 ms | 28.0 / 168.0 (cap 28) | 49-51 ms |
| FSR 2x | 69-86 / 139-171, lows 67 / 63 | 35-42 ms | 70-85 / 139-170 (cap 85) | 27-42 ms |
| XeSS 2x | 64-77 / 129-154, lows 61 / 56 | 26-31 ms | 65-77 / 130-155 (cap 85) | 26-31 ms |

* Where the generated rate reaches the refresh rate (DLSS 4x and 6x with VSync on), it holds
  175.0 in every window. DLSS then paces the rendered frames itself (43.7 and 29.2) at lower
  latency than a fixed cap. Below the refresh rate (2x everywhere), VSync on and G-Sync give
  the same numbers: the display follows the frames.
* HDR in generated frames: captures with the HUD and overlay (DLSS 4x/6x, FSR, XeSS) show them
  sharp and the picture as the plain HDR10 frames show it. The presented HDR10 frames (the
  `--capture-output` back buffer, every run) peak at 240-384 nits, at most the 400-nit peak.
* Calibration values: paper white 250 / peak 800 set in graphics.ini went into the HDR10
  metadata (MaxMasteringLuminance 800) and stayed through every display switch below.

**HDR calibration page, through the menus** (scripted pad input: Main menu > Options > PC
Settings > HDR, on the Odyssey, D3D12). Read from the presented HDR10 back buffer
(`--capture-output`) across the two test squares:

| Setting | Left square: disc / field | Right square: disc |
|---|---|---|
| Paper white 240, peak 300, black 0 | 299.5 / 10000 nits | 0.109 nits |
| Peak 1000 | 998.9 / 10000 nits | 0.109 nits |
| Black +4 | | 0.010 nits (crushed) |
| Black -4 | | 0.314 nits (lifted) |
| Paper white 100 (set on the SDR screen), black -4 | 998.9 / 10000 nits | 0.129 nits |

* Each change was logged (`HDR levels: ...`) and applied at once, and saved to the scratch
  graphics.ini (`PaperWhite = 100`, `PeakBrightness = 1000`, `BlackLevel = -4` at the end).
  The squares were shown while the page had the focus and hidden on Back.
* With the page open, the window was moved to the SDR screen: SDR output, no squares. Paper
  white was changed there (80, then 100). On the move back, the HDR10 output started with
  paper white 100 and the peak and black point set before.
* Left as is: the page's rows are built when it opens. Moved to an SDR screen while open, they
  still offer values, which apply on the next HDR display (above). Opened on an SDR screen
  ("Not in HDR"), they stay so until the page is opened again on an HDR one.

**Memory over 31 minutes** (`Condemned`, level 1 alley, camera turning both ways, DLSS
upscaling, VSync off, no frame cap, HDR10, 1728x720 window on the Odyssey). Sampled every minute:
private bytes, and the process's GPU memory from Windows' "GPU Process Memory" counters (local =
video memory), read from outside the game rather than through DXGI's QueryVideoMemoryInfo.

| Frame generation | Private MB at 5 / 15 / 25 / 31 min | GPU local MB at 5 / 15 / 25 / 31 min | Displayed fps (174 windows) |
|---|---|---|---|
| FSR 2x | 4942 / 4984 / 5006 / 5003 | 947 / 963 / 985 / 982 | 144-177, mean 169 |
| XeSS 2x | 5050 / 5083 / 5100 / 5101 | 965 / 980 / 993 / 997 | 143-159, mean 157 |
| DLSS 4x (control) | 4992 / 5036 / 5053 / 5047 | 1066 / 1083 / 1096 / 1099 | 310-358, mean 351 |

* No leak from the presentCommon error: the FSR and XeSS pairings grow no faster than the
  DLSS control. In all three, private memory rises about 60 MB over the first 25 minutes and
  then stops (the last 5 minutes: -3, +1 and -6 MB). GPU memory rises about 35 MB in 25
  minutes in all three, slowing at the end (+3 to +4 MB in the last 6 minutes). Shared GPU
  memory stayed flat (280, 303 MB). The frame rates held through all 31 minutes.

**HDR follows the window's display** (7d23f60). It is now checked between frames: a move to
another display, or a display mode change (Windows HDR on or off), switches the output
between SDR and HDR10. It remakes the present pipelines and the swap chain's format and
colour space, or a frame generation SDK's swap chain. `HDR = off` stays SDR. The window was
moved between the 2560x720 SDR screen and the Odyssey four times a run with frame generation
off, DLSS 4x, FSR 2x and XeSS 2x. Every switch was logged, and frame generation returned to its
rate after each one. With `--gpu-validation` there were no errors.

The Vulkan backend does the same (5f9d06c): the swap chain is made again with the HDR10
(A2B10G10R10, HDR10_ST2084) or SDR (R8G8B8A8, SRGB_NONLINEAR) surface format. Moved four
times a run, with no upscaler and with DLSS Ray Reconstruction, under the Khronos validation
layer: every switch logged, 0 validation messages, the captured back buffer SDR on the SDR
screen and HDR10 on the Odyssey. (The layer from `tools/build_vulkan_layers.py` is found
beside the executable's folders; for `out\rtx50` its `install\bin` was copied to
`out\rtx50\vulkan-layers\install\bin`.) On Linux there is no display query yet, so nothing
is re-checked there.

The frame statistics' displayed count was wrong for 20 seconds after each switch or resize:
the next 10-second window showed few or none (0.0 with frame generation off, 32 with FSR
2x), the one after it about twice the real number. DXGI's frame statistics report DISJOINT
once after a display change; they are now read again then (ed02645), and every window
counts its own frames.

With the window on the 60 Hz SDR screen and the game well above 60 fps, FSR and DLSS frame
generation showed about as many displayed frames as rendered ones (FSR 2x: 241 rendered,
248 displayed), which is what the SDKs do there: frame generation pays off when the
rendered rate is below the refresh rate. On the Odyssey both returned to 2x and 4x.

**Others on the RTX 5090**: NRC (v0.16, CUDA) trains and runs, 63.1 fps. The DLSS 5 slot
logs that its files are absent. The automatic preset picks Ultra, tier 1. The DLSS Frame
Generation 2x-6x paths are no longer untested.

## Streamline "presentCommon() was not observed" with FSR or XeSS frame generation

With DLSS (or DLAA, or Ray Reconstruction) as the upscaler and FSR or XeSS as frame
generation, Streamline logs this error once per run. It appears both when the game starts
that way and on a switch from DLSS frame generation. FSR and XeSS make and present their own
swap chain from a native DXGI factory and queue. They must: DXGI cannot present from
Streamline's proxy queue. So Streamline's Present hook, which runs `presentCommon()`, never
sees a present, while its DLSS upscaler is still evaluated every frame. Streamline says its
"bookkeeping and garbage collection will not run" then.

The shipped headers (`runtime/thirdparty/streamline/include`) offer no call to run
`presentCommon()` without a proxied Present. So it is left as is and documented. Over 31
minutes with each pairing the frame rates held and memory grew no faster than with DLSS
frame generation ("Memory over 31 minutes" above), so the skipped bookkeeping leaks nothing
measurable. To avoid the error, pair DLSS frame generation with DLSS upscaling, or FSR or
XeSS frame generation with their own upscalers.

## What needs hardware or downloads this PC does not have

These are left undone or unchecked because they need something absent here. That means a GPU
other than the RTX 3080 Ti, another operating system, or a download that is not already
pinned. Nothing below was attempted.

**Other GPUs**

| Item | Needs | State |
|---|---|---|
| AMD Anti-Lag 2 (D3D12 and `VK_AMD_anti_lag`) | An AMD GPU | Written, never run |
| FSR 4 upscaling and FSR Ray Regeneration | An AMD GPU with FSR 4 (RX 9000) | The FSR SDK picks FSR 4 on those GPUs and FSR 3.1 elsewhere: only 3.1 has run here. Ray Regeneration has not run. |
| SM 6.10 LinAlg self-test (the cross-vendor neural path) | RTX 50, RX 9000 or Battlemage, with a driver that reports SM 6.10 | Compiles; never run. The RTX 5090's driver 621.24 reports SM 6.9 and LinAlg tier 0 too: it needs NVIDIA's SM 6.10 (developer) driver |
| SER speed-up (DXR 1.2) | RTX 40 or 50 | Measured on the RTX 5090: no gain in level 1 (see "RTX 5090 results") |
| XeSS on XMX | An Intel Arc GPU | Only XeSS's DP4a path has run |
| DLSS 5 | NVIDIA's DLSS 5 interface in Streamline, and an RTX 50 | Slot and masks ready. No public interface, so nothing is guessed. |
| Neural textures, NRC on non-NVIDIA GPUs | An AMD or Intel GPU | NTC decoding (and the BC7 encode) should run on any D3D12 GPU; unchecked. NRC is NVIDIA-only (CUDA). |
| Neural textures with a cold driver cache | Clearing the driver's shader cache (outside the repository) | The BC7 warm-up's 3 s first compile is moved to start-up, but that was not re-measured cold |
| Anti-Lag 2 frame types with FSR frame generation | An AMD GPU | Not added: `SetFrameGenFrameType` / `MarkEndOfFrameRendering` are not called |
| XeSS Low Latency without frame generation | An Intel GPU to check it | Not added: XeLL runs only with XeSS frame generation |

**Downloads that are not pinned**

| Item | Needs | State |
|---|---|---|
| Frame generation on Vulkan | Vulkan frame generation SDK files (none pinned) | Not added |

**Other systems**

| Item | Needs | State |
|---|---|---|
| The game on Linux and on a Steam Deck | A Linux PC or a Deck, with the game data and recompiled code built there | Linux build of the host layer compiles and links; never run |
| Launcher on Linux | A Linux machine | Cross-checked with `cargo check` for Linux; never run |
| AppImage | — | Built and tested, as reported by the cloud session that did it: `appimagetool` and its runtime built from source there, the AppImage mounted through FUSE, and Install and Run Portable worked (fix in 7874c6a). Not re-checked on a Linux PC here |
| Upscalers and NRD on Linux | Linux builds of the FSR, XeSS and Streamline SDKs; NRD built without `dxc.exe` | Not available; Linux runs without them, and logs it |
| HDR on Linux | A Linux HDR display path | The display query is a stub; SDR is presented |
| macOS | A Mac, MoltenVK, and a macOS guest-memory mapping | Not started |

**Left for you (outside this PC)**

* Pushing: both repositories are ahead of GitHub.
* A first `v*` release tag and its uploads, hosting the download page, and code signing.
* Real Steam: Add to Steam was only tested on a copy of `shortcuts.vdf`.
