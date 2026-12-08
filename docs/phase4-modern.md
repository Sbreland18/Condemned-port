# Phase 4: PC modernisation

## Milestone 1: unlocked frame rate

Options are in `graphics.ini` next to `Condemned.exe` (written with defaults on first run):

| Key | Default | Meaning |
| --- | --- | --- |
| `UnlockFrameRate` | `on` | `off` keeps the Xbox 360 pacing: a flip every second vblank and the engine's 45 fps cap (`MaxFPS` in the disc's `autoexec.cfg`). |
| `FrameRateLimit` | `0` | Cap in fps while unlocked; `0` = none. Waited on the host's high-resolution clock. |
| `VSync` | `on` | `off` presents at once; tearing is used when DXGI reports `DXGI_FEATURE_PRESENT_ALLOW_TEARING` (VRR displays then run at the game's rate). |

How it works (details and the original instructions in `patches/frame_rate.cpp`):

- The frame limiter `sub_8217B530` (called by the main loop `sub_8217D420`) waits with
  `Sleep(1)` until `1 / MaxFPS` has passed. Unlocked, it waits for `FrameRateLimit` instead, or
  not at all.
- The D3D swap `sub_826CA3E8` queues a GPU interrupt whose handler `sub_826CA318` holds the
  flip until `interval` vblanks have passed (interval 1, threshold 0 here). Unlocked, the hook
  passes interval 0 and threshold 100, so the flip is released at once.

Fixed-tick audit: the engine runs on frame time. The physics step `sub_821D26E0` receives the
frame's elapsed seconds and a target step of 1/45 s (int 45 at `0x831239F8`) and splits the
frame into at most 2 equal substeps (`sub_821D2330`, cap at `0x83123A00`), so shorter frames
only mean smaller steps. Script timing is wall-clock.

Verification (no input but Enter at 36 s and Space at 42 s, New Game, then screenshots):

- Locked: about 31 fps in level 1. Unlocked: 144 fps in the menus (144 Hz display, VSync on),
  50 to 100 fps in level 1. Rendering is unchanged.
- Dialogue lines and the opening cutscene fall at the same seconds locked, unlocked at 30 fps
  and unlocked uncapped (runs walkL, walkU3, walkU4).
- Holding W for 2.5 s from 125 s moves the player to the same spot at 30 fps and uncapped
  (runs mv30, mv0).
- Two earlier uncapped runs showed the player walking on through the taped door. That was
  keyboard input from a person at the PC during those runs (confirmed), not a frame-rate or
  stuck-input effect; it did not occur in the later runs at either rate.
- The scripted runs send keys to the game window, and someone at the PC can add input during
  a run, so a result that depends on scripted input alone is checked by repeating it.

## Milestone 2: Hor+ widescreen

`graphics.ini`:

| Key | Default | Meaning |
| --- | --- | --- |
| `AspectRatio` | `auto` | `auto` (the desktop display's shape), `16:9`, `21:9`, `32:9`, `W:H` or a number. Wider than 16:9 keeps the height and shows more at the sides (Hor+); 16:9 and narrower keep 1280x720. |

The back buffer stays 720 lines high and grows to `720 x aspect`, rounded to 32 pixels and
clamped to 1280..2560 (21:9 gives 1696x720, a 3440x1440 display 1728x720, 32:9 2560x720).
The window opens at that size; the presenter scales it to the window with its aspect kept.

What changes (`patches/widescreen.cpp`, `runtime/kernel/port_config.cpp`):

- **Device size.** The renderer creates its D3D device in `sub_8227D2A8` from a mode of
  1280x720 (presentation parameters at renderer+352: width, height, format 0x18280186). The
  hook writes the wider width into that mode. The XDK's device then sizes its back and front
  buffers and its predicated tiling from it: 1696 wide draws three eDRAM tiles (scissors
  0-584, 576-1160, 1152-1696) instead of two.
- **Display mode.** `VdQueryVideoMode` / `XGetVideoMode` / `VdGetCurrentDisplayInformation`
  report the same width. The title's post-processing passes take their screen size from the
  display mode (device+20420): with a 1280 mode and a 1696 back buffer the bloom downsample and
  the final composite (vertex constant c255 = (1280, 720, 0.5, -0.5): texel coordinates of the
  scene) sampled only the left 1280 columns, stretched.
- **Host target.** The command processor's logical render target follows the back buffer
  (`RenderWidth()` in `command_processor_draw.cpp`).
- **Field of view.** No patch: `sub_828F8DE0` already derives the horizontal FOV from the
  vertical one and the screen rectangle. Logged at 21:9: rect 1696x720, FovY 1.1234 rad, FovX
  1.9547 rad (the same formula gives 1.68 rad at 16:9).

Results at 21:9 (1696x720):

- Gameplay and the in-engine cutscenes are Hor+: the same vertical framing as 16:9 with more
  of the alley at both sides; no stretching.
- The HUD (health bar, objective note, subtitles) uses the title's own XUI layout, which
  places it across the wide frame (health bar near the left edge, subtitles centred).

Known issues (left for a follow-up):

- The front-end menus and the pause menu are XUI scenes authored at 1280x720 and are drawn at
  the left of the wide frame instead of centred.
- The opening title cards (the 3D "Sega ... and Warner Bros. present" sequence) are framed off
  centre.

## Milestone 3: HDR10 output

`graphics.ini`:

| Key | Default | Meaning |
| --- | --- | --- |
| `HDR` | `on` | HDR10 output when Windows HDR is on for the display that holds the window; `off` always presents SDR. |
| `PaperWhite` | `200` | Nits for the game's SDR white (80 to 10000). |
| `PeakBrightness` | `auto` | Nits that the brightest highlights are expanded to; `auto` uses the display's reported peak (DXGI `MaxLuminance`). |

How it works (`runtime/gpu/d3d12/d3d12_device.cpp`):

- At device creation the backend finds the DXGI output whose monitor holds the window and
  reads `IDXGIOutput6::GetDesc1`. If its colour space is `RGB_FULL_G2084_NONE_P2020` (Windows
  HDR on), the swap chain is `R10G10B10A2_UNORM` with colour space G2084/P2020 (checked with
  `CheckColorSpaceSupport`) and HDR10 metadata (Rec.2020 primaries, D65, max luminance = peak,
  MaxCLL = peak, MaxFALL = paper white). Otherwise it stays `R8G8B8A8_UNORM` SDR, as before,
  and the log says why.
- The game's frame is SDR (8-bit, BT.709, gamma 2.2; the title's own `VdGetCurrentDisplayGamma`
  is 2.22). The HDR present shader decodes it to linear light and puts SDR white at
  `PaperWhite`. Luminance above 0.75 (linear) is expanded smoothly (quadratic in the part above
  the knee) so that full white reaches `PeakBrightness`. Colour ratios are kept. It then
  converts Rec.709 to Rec.2020 and encodes ST.2084 (PQ).
- Reference code values (10-bit PQ): 40 nits 429, 200 nits 592, 418 nits 672, 1000 nits 769.

The game's lighting buffers are 8-bit (the eDRAM targets it renders are 8_8_8_8), so this is
SDR-to-HDR presentation, not a wider rendering range; 16-bit lighting would need the title's
render targets changed, which is not part of this milestone.

Verification:

- `present_shaders` (ctest) compiles the SDR and HDR present shaders with dxcompiler.dll.
- On the development PC (3440x1440 display, Windows HDR off) the log reads: display
  `\.\DISPLAY1: SDR mode (Windows HDR off), 418 nits peak`, then "presenting SDR"; the SDR
  path is unchanged (title_screen_renders passes).
- Not yet seen on screen with Windows HDR on.

Moving the window to a display in another mode, or switching Windows HDR while the game runs,
keeps the mode chosen at start-up (restart the game).
