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
  of the alley at both sides; no stretching. (Corrected below, "Menus and title cards": this
  held only after the bloom composite fix; before it the final pass cropped and stretched.)
- The HUD (health bar, objective note, subtitles) uses the title's own XUI layout, which
  places it across the wide frame (health bar near the left edge, subtitles centred).

### Menus and title cards

The two issues left above (menus at the left of the wide frame, opening title cards off
centre) are fixed:

- **Menu scenes** (`patches/xui_center.cpp`). The menus are XUI scenes (`global\ui\XUI\assets.xzp`)
  authored 1280x720 on a canvas the size of the back buffer. Every scene is made by
  XuiSceneCreate (`sub_82C92B40`); after it, a scene exactly 1280 wide is moved right by
  (width - 1280) / 2 with XuiElementSetPosition (`sub_82C8DDF8`), so its children follow.
  HUDScene.xur, which lays itself out across the canvas, and scenes of any other width are
  left in place and logged.
- **HUD crosshair** (`patches/xui_center.cpp`). One HUD element does not follow the canvas: the
  crosshair, XuiProgressBar 'HUDCrosshair' under the group 'HUD', authored 64x64 at (640, 360).
  At 1728 wide it stayed 224 px left of the centre and looked frozen while the view turned (shots
  go to the centre). When HUDScene is created it is found with XuiElementGetChildById
  (`sub_82C8E128`, 'HUD' then 'HUDCrosshair') and moved by ((width - 1280) / 2,
  (height - 720) / 2). Checked at 3440x1440 (1728x720 logical) from a copy of the level 1
  checkpoint, pistol drawn: the red plus was centred at (863, 359) in every capture, including
  while turning; with the move skipped it was at (639, 359). Log: `XUI HUDScene.xur:
  HUDCrosshair (handle 00010024, element 40E73900) moved from (640.0, 360.0) to (864.0, 360.0)`.
  The engine's own crosshair (CHUDCrosshair, already drawn at the centre) did not draw in level 1.
- **Menu text** (`runtime/gpu/command_processor_draw.cpp`). XUI text is the only thing drawn by
  vertex shader `2590AC1DDF317525`, which projects with its own c0 = (1/640, 1/368), a fixed
  1280-wide space (the constant 1/640 is at 0x8206E5D8), while the rest of XUI is drawn in
  back-buffer pixels. At 1728 the text was stretched 1.35x and ran off its paper. For that
  shader, c0.x = 1/640 becomes 2 / width.
- **Bloom composite: title cards and gameplay** (same file). The in-engine "Sega of America
  ... present" sequence was drawn correctly, then the bloom passes addressed the scene with
  c255.xy = (1280, 720) (downsample `5260FB3AEDA898C7`, composite `098CE098D0C98C0A`, the last
  full-screen pass of the frame), so the composite showed the left 1280 columns stretched:
  every card sat at (x + 224) x 1.35. Gameplay goes through the same two passes with the same
  constants (traced in level 1), so **the Milestone 2 result below was wrong**: gameplay
  showed the left 1280 columns stretched 1.35x, not the Hor+ view (the wider FOV was rendered
  and then cropped; in a dark alley it was not noticed by eye). For those two shaders an
  exact (1280, 720) becomes (width, 720); at 16:9 nothing changes, and the 320x180 bloom
  target then holds the whole scene, slightly squeezed, which the blur hides. Where the
  title takes 1280 is not found yet; `vScene_ScreenRes` (0x831AA938) is set from a render
  target's own size and is not it.

Checked at 1728x720 (window on the 3440x1440 display) with `--capture-output`, against a
16:9 run of the same frames:

| Screen | 16:9 | 1728 before | 1728 now |
| --- | --- | --- | --- |
| Main menu, "Continue Game" | x 187-385 | 252-518 (left, stretched) | 411-609 (16:9 + 224) |
| Game Options | | left, text past the paper | centred, text on the paper |
| Pause menu (inGameMenu.xur, gameplay) | | left | centred, text on the paper |
| SEGA / WB / Monolith logos, "Press START" | | left | centred |
| "Warner Brothers Interactive Entertainment" card | x 188-968 | 557-1610 | 412-1192 (16:9 + 224) |
| Level 1 gameplay with HUD (200 s, same moment) | | left 1280 columns stretched | full width: a second doorway and a bin at the right that were cut off; HUD unchanged |

## Milestone 3: HDR10 output

`graphics.ini`:

| Key | Default | Meaning |
| --- | --- | --- |
| `HDR` | `on` | HDR10 output when Windows HDR is on for the display that holds the window; `off` always presents SDR. |
| `PaperWhite` | `auto` | Nits for the game's SDR white (80 to 10000). `auto` uses the "SDR content brightness" set in Windows (Settings > Display > HDR) for that display, so the game's white matches the desktop's; 200 if it cannot be read. |
| `PeakBrightness` | `auto` | Nits that the brightest highlights are expanded to. `auto` uses the display's reported peak (DXGI `MaxLuminance`), at most 4x paper white. |

How it works (`runtime/gpu/d3d12/d3d12_device.cpp`):

- At device creation the backend finds the DXGI output whose monitor holds the window and
  reads `IDXGIOutput6::GetDesc1`. If its colour space is `RGB_FULL_G2084_NONE_P2020` (Windows
  HDR on), the swap chain is `R10G10B10A2_UNORM` with colour space G2084/P2020 (checked with
  `CheckColorSpaceSupport`) and HDR10 metadata (Rec.2020 primaries, D65, max luminance = peak,
  MaxCLL = peak, MaxFALL = paper white). Paper white `auto` is read with
  `DisplayConfigGetDeviceInfo(DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL)` for the same
  display (`runtime/gpu/d3d12/display_info.cpp`; 1000 = 80 nits). Otherwise it stays `R8G8B8A8_UNORM` SDR, as before,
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
- With Windows HDR on (2026-12-08, same display): see "HDR10 verification" below.

Moving the window to a display in another mode, or switching Windows HDR while the game runs,
keeps the mode chosen at start-up (restart the game).

### HDR10 verification

`--capture-output PREFIX@S1,S2,...` writes the swap chain's back buffer, exactly as sent to the
display, to `PREFIX-S.bbuf` at S seconds after the window opens. `py -I tools/bbuf.py FILE
[OUT]` decodes PQ / Rec.2020 to nits, prints luminance statistics, and writes a preview PNG
(the display's peak as PNG white) and a false-colour zone PNG (grey below paper white, green
up to 80% of peak, yellow to 98%, red at the peak, magenta above it). Screenshots taken with
GDI in HDR mode show Windows' SDR rendition, not the signal, so the captures are the evidence.

Run on the development PC (RTX 3080 Ti, 3440x1440 display reporting 418 nits peak and full
frame, Windows HDR on, SDR content brightness 240 nits):

```
Condemned.exe source\default_unpacked.xex --mute --capture-output build\hdrcap\d@34,60,170,190,205
```

with scripted Enter/Space presses through the intros, menu and the opening of level 1.
The log reads:

```
D3D12: display \\.\DISPLAY1: HDR mode, 418 nits peak, 418 nits full-frame
D3D12: paper white auto: 240 nits (Windows SDR content brightness)
D3D12: peak brightness auto: 418 nits (display 418, at most 4x paper white)
D3D12: HDR10 output: colour space G2084/P2020 (ST.2084, Rec.2020), format R10G10B10A2_UNORM,
       paper white 240 nits, peak 418 nits; metadata MaxMasteringLuminance 417, MaxCLL 417, MaxFALL 240
```

| Capture | Scene | Mean | 99th pct | Max | Above paper white | At peak | Above peak |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 34 s | title screen ("Press START") | 3.4 | 28.5 | 416 | 0.15% | 0.03% | 0 |
| 60 s | main menu | 18.2 | 119 | 416 | 0.37% | 0.15% | 0 |
| 170 s | level 1 cutscene, alley | 4.2 | 25.2 | 116 | 0 | 0 | 0 |
| 190 s | level 1 cutscene, car | 7.2 | 42.3 | 412 | 0.01% | 0 | 0 |
| 205 s | level 1 gameplay, HUD and subtitle | 8.1 | 105 | 416 | 0.02% | 0.003% | 0 |

(Luminance in nits, Rec.2020 weights.) Findings:

- No pixel is encoded above the display's peak, so nothing is clipped by the display, and no
  colour falls outside Rec.709 after the conversion (no gamut excursions).
- The HUD (objective note, health bar), subtitles and menu text sit below paper white (grey
  zone): they are not pushed to the peak and are not washed out. Only near-white
  content reaches the expansion: lamps, the title logo's white, intro title-card text and
  light bars. On this 418-nit display that is at most 1.7x paper white.
- Blacks stay at 0 nits (the present shader uses gamma 2.2, not the sRGB curve Windows applies
  to SDR desktop content, so shadows are not lifted).

Defaults tuned from this run: paper white is now `auto` (Windows' SDR content brightness, here
240 nits, instead of a fixed 200, so the game matches the desktop), and the automatic peak is
capped at 4x paper white. That cap does not change anything on this display, but it keeps
SDR-mastered white text and title cards from going to 1000+ nits on brighter displays. An
earlier run with paper white 200 had the intro's white title card (2.3% of the screen) at the
418-nit peak, which looks right here but would be glaring at four times that.

The keys were scripted, but Spencer was at the PC during the session and could have pressed
keys too; the two runs reached the menu at different times (the 60 s capture shows credits in
one run and the main menu in the other). The luminance results do not depend on the input.

### HDR calibration (PC Settings > HDR)

PC Settings has an **HDR** button next to Advanced, which opens `frontEnd_PCHdr.xur`. It is
built by `tools/xui_mod.py` from the Options page, like the other pages. Its three rows apply at
once: the presenter reads them between frames (`Presenter::ApplyHdrLevels` →
`Rhi::Device::SetHdrLevels`) and the HDR10 metadata follows.

| Row | graphics.ini | Choices |
|---|---|---|
| Paper white (nits) | `PaperWhite` | Auto (Windows' SDR content brightness, shown), 80 to 480 |
| Peak brightness (nits) | `PeakBrightness` | Auto (the display's peak, at most 4x paper white, shown), 300 to 10000 |
| Black level | `BlackLevel` | -10 to +10, 0 = original. Steps of half a percent of the SDR code range: + crushes the darkest shades, - lifts them; white stays put |

While the page has the focus (`patches/xui_menu_input.cpp` → `Port::HdrCalibrating`), the HDR
present shader draws two test squares where the menu's photograph is, each in a pale print
border:
- **Left:** a disc at the peak setting on a field at 10000 nits, which the display clips to
  its maximum. Raise Peak until the disc just disappears.
- **Right:** a disc at a near-black shade (SDR code 0.03 through the black point) on black.
  Set Black level so it is barely visible.

Without HDR10 output, each row has a single item, "HDR is off" (setting off) or "Not in HDR"
(the display isn't in HDR mode), so nothing can be changed. The squares are not drawn, and the
SDR present shader doesn't use any of these settings.

Verified (2026-12-10, RTX 3080 Ti, D3D12, HDR display at 418 nits, scratch config):
- the page opens with "3 of 3 rows", showing Auto (240) and Auto (418);
- Paper white → 80, then 100: the log shows `HDR levels: paper white 100 nits, peak 400 nits`,
  and the menu visibly dimmed;
- Peak → 300 … 600: logged and saved;
- Black level → +8: the right disc vanished and the shadows darkened. → -8: the disc and
  shadows were clearly lifted;
- the squares were hidden again on Back;
- SDR (`HDR = off`) with `BlackLevel = 8`, `PaperWhite = 100`, `PeakBrightness = 1000` against
  the defaults: the picture area of two screenshots was identical (maximum difference 0).

## Milestone 4: borderless fullscreen, VRR, background frame rate, pause on focus loss

`graphics.ini`:

| Key | Default | Meaning |
| --- | --- | --- |
| `Borderless` | `off` | Start in borderless fullscreen. Alt+Enter or F11 switches at any time. |
| `PauseOnFocusLoss` | `on` | Pause the game while its window is unfocused or minimised. |
| `BackgroundFrameRate` | `30` | With pausing off: the frame-rate cap while unfocused (0 = none). |

Command line: `--no-pause-unfocused` keeps the game running at full rate without focus (the
windowed ctest tests pass it, since a test's window may not get focus).

How it works:

- **Borderless** (`runtime/gpu/presenter.cpp`): `SDL_SetWindowFullscreen` with no exclusive
  mode is a borderless window covering the display at the desktop's mode. The swap chain
  follows through the existing resize path. Alt+Enter and F11 are taken by the presenter
  and not passed to the game; Enter held with Alt does not count as a press of its binding
  (Start), so Alt+Enter does not also select a menu item.
- **VRR**: presentation is flip-model (`FLIP_DISCARD`) with `ALLOW_TEARING` when the system
  supports it. With `VSync = off`, G-Sync / FreeSync displays follow the game's frame rate in
  borderless or windowed mode, and others tear. No exclusive fullscreen is needed. With
  `VSync = on` and a frame rate below the refresh rate, VRR also applies where the driver
  enables it for windowed flip-model applications (NVIDIA: "G-SYNC for windowed and full
  screen mode").
- **Focus** (`runtime/condemned_main.cpp`): window focus lost/gained and minimised events set
  `Port::SetWindowFocused` (`port_config.h`), next to the existing audio mute.
- **Pause** (`runtime/kernel/game_pause.h`, `patches/frame_rate.cpp`, `patches/focus_pause.cpp`):
  the frame-limiter hook (sub_8217B530, once per main-loop iteration on the main thread)
  holds the main thread while unfocused. While paused:
  - the audio render-driver thread makes no callbacks, so the title's voices, including
    dialogue, stop where they are;
  - the title's two clocks stand still: QueryPerformanceCounter (sub_826BBCB0, hooked to
    return the TSC minus the paused time) and the millisecond tick and interrupt time in
    KeTimeStampBundle.

  On resume the clocks continue from where they stopped, so the game sees no elapsed time:
  no physics jump, and no timers or subtitles skipped. Other guest threads keep running
  (streaming, for example) with the clocks frozen.
- **Background cap**: with pausing off, the same hook stretches each unfocused frame to at
  least 1 / `BackgroundFrameRate`, whether or not the frame rate is unlocked.

Verification (2026-12-08, development PC):

- `game_pause_clocks` (ctest, new): both clocks run normally, stand still while paused,
  continue without a jump on resume, and `WaitWhileGamePaused` blocks until resume.
- Pause, game run with the window minimised and restored by script:
  `Game paused (window not focused)` ... `Game resumed after 51.9 s paused`, then
  `First frame after the pause: the game measured 25.6 ms`, a normal frame.
- Background cap (`PauseOnFocusLoss = off`): `Unfocused for 39.1 s: 1156 frames (29.6 fps,
  cap 30)` and `Unfocused for 12.8 s: 383 frames (30.0 fps, cap 30)`. Uncapped, the same
  machine runs about 144 fps with VSync.
- Borderless (`Borderless = on`): `Borderless fullscreen on`, then `D3D12 back buffers
  resized to 3440x1440`. The screenshot shows the intro filling the 3440x1440 display.
- The Alt+Enter / F11 toggle was not exercised by script: the script sends keys only when
  the game window is in front, and Windows did not let it bring the window forward. It
  calls the same function as the start-up setting.
- Focus also changed during the runs without the script doing it (Spencer was at the PC, or
  another window took the foreground). Every such change was logged and handled the same way.

## Native PC Settings menu

The PC settings (graphics.ini, input.ini, audio) get a page of their own inside the game's
Options, on the main and pause menus, drawn by the game's own UI in its own style. The menus
are XUI scenes (XUIB version 5, `.xur`) in `global\ui\XUI\assets.xzp` inside `Layer0.Arch00`,
so the page is added by editing the player's own copy of that package at build time; the
edited package goes to a git-ignored folder. No scene, edited or not, is ever committed.

### Step 1: reading and rewriting the scenes (`tools/xui_mod.py`)

The `.xur` format was read from the title's loader (the functions are listed in the tool's
docstring). A scene stores each element's properties as one block per class, base class first,
with a bitmask over that class's property definitions, so the tool needs the definition tables
of every class in the game's order. Those are in the executable, so the game is asked for them:

    py -I tools/xui_mod.py names source/extracted/Layer0.Arch00 > build/xui_names.txt
    build/runtime/Condemned.exe --dump-xui-schema build/xui_names.txt@build/xui_schema_dump.txt
    py -I tools/xui_mod.py schema build/xui_schema_dump.txt

`--dump-xui-schema` (patches/xui_schema_dump.cpp) looks each candidate name up in the class
registry when the title menu is up and writes the definitions of the classes found. The result
is `tools/xui_schema.json`: 104 class names with their property names, types and flags, nothing
else.

The check before any edit is that the tool rebuilds the game's data byte for byte:

    py -I tools/xui_mod.py roundtrip source/extracted/Layer0.Arch00

    assets.xzp: 464 files, package rebuild identical
    34 scenes: 34 identical, 0 not

Every scene (element trees, property blocks, nested properties, animation timelines and
keyframes, string tables) and the package itself (directory and per-file trailers) come back
identical. A second run of the dump option gave a dump identical to the first.

### Step 2: the edited package, built from the player's own game files

`tools/xui_mod.py build ARCHIVE OUT` reads `assets.xzp` from `Layer0.Arch00`, edits it and
writes it to `OUT\global\ui\XUI\assets.xzp`. The build runs it (target `CondemnedMenuPackage`,
when Python 3 and `source/extracted/Layer0.Arch00` are present) into `build/runtime/mods`, the
mods folder next to the executable, which `patches/mods_archive.cpp` already serves in place of
the archive's copy (`Archive file global\ui\XUI\assets.xzp: replaced by the mod file`). Both
folders are git-ignored, as are `*.xzp` and `*.xur`.

The edits:

- `frontEnd_Options.xur` (Options, used by both the main menu and the pause menu): a
  "PC Settings" button cloned from "Audio Options", in the row below it, opening
  `frontEnd_PC.xur`; "Select Storage" moves down one row (35 units, as the rows are spaced) and
  the up/down links are rejoined.
- `frontEnd_PC.xur`, new, made from the Options scene so it has its notepad, title label,
  row styles and Select / Back buttons: checkbox rows cloned from "Hints", choice rows from the
  Difficulty label and chooser (label on one line, chooser under it: the notepad is too narrow
  for both), and a note that two settings apply after a restart. No class override on the scene
  or the rows: the game's OptionsScene would write its profile options on every press.

`show ARCHIVE [SCENE]` prints a scene's element tree with its property values; that is how the
layout above was read.

### Step 3: the rows (`patches/xui_pc_settings.cpp`)

| Row | graphics.ini | Applies |
|---|---|---|
| Vertical sync | `VSync` | at once |
| Frame rate limit: Original 30, Unlimited, 30, 60, 75, 120, 144, 165, 240 | `UnlockFrameRate`, `FrameRateLimit` | at once |
| Borderless fullscreen | `Borderless` | at once (the same switch as Alt+Enter / F11) |
| Pause in background | `PauseOnFocusLoss` | at once |
| Background frame rate: Unlimited, 15, 30, 60 | `BackgroundFrameRate` | at once |
| HDR output | `HDR` | next start |
| Aspect ratio: Display, 16:9, 21:9, 32:9 | `AspectRatio` | next start |

A value typed into `graphics.ini` that is not one of the presets (for example
`FrameRateLimit = 100`) appears as its own choice. A change goes through
`Port::SetConfigValue`, which checks it as a line of the file would be checked, applies it and
rewrites that one line of `graphics.ini` (comments kept; a missing line is appended).

How the rows work, all from the title's own option code (addresses in the patch's comment):
the patch finds the rows by Id when XuiSceneCreate returns, inserts the list items and sets
each row; it answers the lists' item-count and item-text messages, as the game's list classes
do; it reads a row back when the row reports a change (notification: checkbox pressed, list
selection changed; the notification names the row, so the page's own buttons change nothing).
A plain XuiList moves its selection only for left / right coming from its items, and with the
focus on the list itself the navigation went up to the page and took the focus off the row,
so left / right on these lists is handled in the patch: the item is scrolled into view first
(selecting one that is scrolled out also left the focus nowhere), as the game's options do.

Verification (Condemned.exe at 3440x1440 desktop, scripted keys; `graphics.ini` restored after
each run):

- Main menu > Options shows "PC Settings" under "Audio Options"; it opens the page
  (`XUI scene frontEnd_PC.xur centred`, `PC Settings page open: 7 of 7 rows`).
- VSync pressed: `PC Settings: PC_VSync -> off`, `VSync = off saved to ...graphics.ini`.
- Frame rate limit right, right, left, right: `-> 30`, `-> 60`, `-> 30`, `-> 60`; the capture
  shows "60" between both arrows, the row still focused.
- Borderless on and off: `Borderless fullscreen on`, `D3D12 back buffers resized to
  3440x1440`, then off and back to the window.
- Back (B) returns to Options; opening the page again shows VSync off and 60.
- Only the changed lines of `graphics.ini` differ afterwards (`fc`).
- Pause menu (in a level, Esc, then A on Options): the same Options page with the button, the
  page opens (`PC Settings page open: 7 of 7 rows`), frame rate limit right: `-> 30`; the
  capture shows the page over the paused level.

### Escape goes back a screen

`bindings.ini` has a new control, `MenuBack = Escape` (the default; a file without the line
gets it). While a menu has the focus, its inputs act as B (back) and nothing else; otherwise
they do what else they are bound to, so in the game Escape is still Start and opens the pause
menu. A is Space, as before.

Which screen is in front (`patches/xui_menu_input.cpp`): XUI gives the focus to a scene before
one of its elements (message 12 to the scene's handle), seen for every change: the main menu,
the loading screen, HUDScene when the level starts, inGameMenu on pause, HUDScene on resume.
Each scene's kind comes from its file name when XuiSceneCreate returns: HUDScene, the logos,
attract mode, the video player, the loading screen and the credits are not menus; all other
scenes are. The log says `Menu input on: Escape goes back (frontEndMenu.xur has the focus)` /
`Menu input off (HUDScene.xur has the focus)`.

Verified with scripted keys:

- Main menu > Options > PC Settings, then Escape, Escape: back to Options (PC Settings still
  highlighted), then the main menu; Escape on the main menu does nothing (it has no Back).
- In a level: Escape opens the pause menu (`Menu input on ... inGameMenu.xur`); Options,
  then Escape: back to the pause menu; Escape again resumes (`Menu input off (HUDScene.xur
  has the focus)`); Escape again pauses.

## Shader and pipeline pre-compilation

Phase 2 already kept two caches in `shader_cache` next to the executable: DXIL per translated
shader (`shaders/<hash>_vs|ps.dxil`, keyed by an XXH3 of the HLSL) and an
ID3D12PipelineLibrary of every pipeline (`pipelines.d3d12lib`). With both warm, a frame that
met new shaders still stalled: the first gameplay frame of the first level made 47 shaders and
39 pipelines in 26.2 ms (translation 3.4 ms, reading DXIL 9.4 ms, loading pipelines from the
library 13.4 ms). With no cache it was 799 ms (775.7 ms of DXC), plus 72 to 128 ms hitches in
the menus.

What is new (`runtime/gpu/d3d12/d3d12_device.cpp`):

- `pipelines.manifest`, written with the library (every 300 frames when something changed,
  and at exit): for each pipeline in the library, its library name, its input layout, its
  fixed state (blend, rasterizer, depth-stencil, topology type, formats, sample) and the DXIL
  of its two shaders, deduplicated by XXH3. A library made before the manifest existed fills
  it in as its pipelines are loaded. A manifest from another version is ignored and rebuilt;
  a damaged one keeps the entries read before the damage; when the library is rebuilt (new
  driver or adapter) the manifest is not used.
- At launch a background thread reads the DXIL cache into memory (104 files, about 8 ms), then
  loads every manifest pipeline from the library (70 pipelines, about 18 ms), all within the
  first half second, long before the first menu. CompileShader and CreatePipeline take from
  these first and fall back to disk and the library as before. The library calls of both
  threads share a mutex. The thread stops early, and is joined, at shutdown.
- `CommandProcessor::EndFrame` logs every frame in which making shaders or pipelines took more
  than 1 ms (the first 200): `Shader stall in frame N: X ms (S shaders: translate T, DXIL D;
  P pipelines Q); so far ...`. The pipeline log line at save counts the pre-built ones.

Measured (two runs to the first level with scripted keys, warm cache):

| | before | after |
|---|---|---|
| worst frame | 26.2 ms (frame 7746) | 6.0 ms (frame 7655) |
| its pipelines | 39 in 13.4 ms | 39 in 0.2 ms |
| its DXIL | 9.4 ms | 2.6 ms |
| its translation | 3.4 ms | 3.2 ms |

With the DXIL preload alone (manifest not yet written) the menus still had six frames over
1 ms (up to 3.6 ms); with the prebuild there are none: the first-level frame is the only one
logged. Log: `D3D12: pre-built 70 pipelines in 18.3 ms (0 not loadable) after reading 104 cached
shaders in 8.1 ms`.

Not done yet:

- The first run on a machine still compiles each shader with DXC when it is first drawn (the
  799 ms at the first level). Since reduced to 104 ms: see "First-run shader stutter" below.
- Translation from microcode to HLSL (3.2 ms in the worst frame) is not cached.

## Effect toggles (PC Settings > Graphics)

Five of the game's own effects can be turned off, in `graphics.ini` or on a second page (the
last row of PC Settings opens it; it was called Effects until the upscaler joined it and is
now Graphics, see AMD FSR below). Changes apply at once, in menus and in the game:

| Setting | Off does | Engine console variable(s), off value |
|---|---|---|
| `HeadBob` | no head bob of camera and weapon while moving | `HeadBob` 0 (disc autoexec.cfg: 1) |
| `CameraShake` | no camera kick when the player is hit | `CamDamage` 0 |
| `DamageBlur` | no overlay, blur and distortion when hit by a melee attack | `CameraMeleeDamageOverlay`, `CameraMeleeDamageOverlayBlur`, `CameraMeleeDamageDistortion` 0 |
| `Bloom` | no bloom around bright lights | `ScreenBloom` 0 |
| `Letterbox` | no black bars in scripted scenes | `LetterBoxDisabled` 1 |

How (`patches/post_fx.cpp`): these are engine console variables that the game reads through
its client interfaces, by handle (`GetConsoleVariable`, then `GetConsoleVariableFloat`, on
the game's and on the engine's interface) or, for the server console, by name
(`GetSConValueFloat`). The lookup by name (sub_821ADFE8) is hooked to note each variable's
handles (ScreenBloom is in two consoles), and the three float getters answer the off value
for them while the setting is off. Setting the variables in a file does not work: a
`d:\settings.cfg` (which the engine opens after autoexec.cfg) or an edited autoexec.cfg is
read at boot, yet HeadBob still read 1 in the level.

What each variable does, from the code that reads it:

- `HeadBob`: read each frame by sub_82A1F550 (with `sub_828FA628`, read-with-default).
- `CamDamage`: the hit reaction sub_82957F70 applies the camera kick only when it is above 0.
- `CameraMeleeDamage*`: read by the same hit reaction and the slow-motion code (sub_8295D5D0).
- `ScreenBloom`: the bloom manager (sub_8299E798, once its blend material exists) reads it
  each frame from the server console and passes it to its blend material as
  `fBloomIntensity`, so 0 removes the bloom from the picture. (Its client-side copy, a
  VarTrack read in sub_82427400, only feeds a bloom object's fade.)
- `LetterBoxDisabled`: sub_82978478 shows the bars only when it is 0 (and the level or
  `LetterBox` asks for them).

Not found in this game: the executable has no strings or console variables for motion blur,
film grain, chromatic aberration, vignette or depth of field (searched for blur, grain,
vignet, chromatic, depthoffield, dof); the blur it has is the melee-hit effect above.

Verified:

- Main menu > Options > PC Settings: the page shows Effects as its last row; Effects opens the
  page with five checkboxes, all on (`PC Settings page frontEnd_PCFx.xur open: 5 of 5 rows`).
  Bloom pressed: `Graphics settings: Bloom = off saved to ...graphics.ini`; Escape: back to PC
  Settings with Effects highlighted.
- In the first level, through the pause menu (Options > PC Settings > Effects > Bloom, Escape
  back to the game), screenshots of the same view before and after: the glow around the lamp
  over the taped door is gone, the mean brightness of that part of the picture drops from 76
  to 50 (of 255), and the next screenshot 3 s later is the same.
- The log names each variable when the game first looks it up
  (`Effect toggles: console variable HeadBob (handle 40111E60)`), and with `HeadBob = off`
  the game's per-frame read returns 0.
- Head bob, camera kick, blur when hit and letterbox were not seen on screen yet (they need
  walking, being hit, or a scripted scene).

## Scene buffers: linear depth, normals and motion vectors

The upscalers (DLSS, FSR, XeSS) and the later denoisers (Phase 5) take per-pixel depth,
normals and motion vectors with the frame. The title has none of these as buffers, so the
renderer makes them each frame from two things it can get: the scene's depth and the main
camera. `runtime/gpu/scene_buffers.{h,cpp}`, `patches/scene_camera.cpp`.

### The camera (`patches/scene_camera.cpp`)

Before drawing an object the engine sets its shader parameters in sub_822AB060(r4 mode,
r5 object transform, r7 render context). The parameters are global records that the
engine's constructors name (sub_830EEF60..: `fScene_FarZ`, `fScene_NearZ`, `mObjectToClip`,
`mObjectToWorld`, `vObjectSpaceEyePos`). Mode 1 (world geometry) sets `mObjectToClip` from
context+236, mode 0 sets it to the product of context+236 and the object's transform, and
mode 2 (view space) sets it from context+108. So context+236 is the camera's world-to-clip
matrix, context+108 its projection and context+640 the eye.

The render context lives on the render thread's stack, and several cameras draw in one frame.
An instrumented run logged each context every 3 s:

- the player's view: most objects;
- a second pass with the same eye;
- one with another eye;
- one with a 0.01 near plane.

The hook counts, per frame, the objects drawn with each world-to-clip matrix. It hands the
matrix with the most objects to the renderer (`Video::SetSceneCamera`), keyed by the frame
being built (`Video::SwapsIssued() + 1`, the number of the VdSwap that ends it). The command
processor reads it at that frame's swap.

The logged matrices are row-major and act on column vectors (translation in the fourth
column). The projection is `0.662 0 0 0 | 0 1.589 0 0 | 0 0 1 -4.3 | 0 0 1 0`. That is a 2.4:1
aspect at 1728x720, near plane 4.3 and no far plane: depth = 1 - 4.3 / view z. Walking moves
the eye along the view axis, and head bob shows as a small roll in the matrix.

### The export (`runtime/gpu/scene_buffers.cpp`)

- **Scene depth.** At each depth resolve of the full render size, the resolved rectangle of
  the logical depth target is copied into an R32F texture. With predicated tiling that is one
  resolve per tile. The shadow map (128x128) and the small post-processing targets are left
  out. The copy holds the scene's depth before the HUD and post-processing.
- **At the swap.** When the frame has scene depth and a camera, three full-screen passes
  write the following:

| Buffer | Format | Contents |
| --- | --- | --- |
| Linear depth | R32_FLOAT | View z (clip w) in world units, from the inverse of the world-to-clip matrix; FLT_MAX where nothing was drawn |
| Normals | R16G16B16A16_FLOAT | World-space unit normal facing the camera, from the cross product of the position differences to the nearer neighbour on each axis (so edges take the pixel's own surface); 0 where nothing was drawn |
| Motion vectors | R16G16_FLOAT | Previous minus current position in pixels, +y down (the DLSS / FSR / XeSS convention), from `previous world_to_clip * inverse(world_to_clip)` applied to each pixel's clip position |

The matrices are combined in double precision on the CPU. Positions are taken relative to
the eye, so world coordinates in the thousands keep their precision in float. Points at depth
1 reproject as directions, so the sky gets the camera's rotation.

Limits:

- ~~The motion vectors are the camera's.~~ Done: moving objects carry their own motion, see
  Per-object motion vectors.
- Jitter is cancelled (see Camera jitter below): the vectors and the linear depth describe
  the unjittered picture.
- Menus and loading screens have no camera, and nothing is exported for them.
- The buffers are available through `CommandProcessor::GetSceneBuffers()`. No consumer
  exists until the upscaler SDKs.

All five pipelines (copy, three exports, debug view) are created through the RHI. The
pipeline manifest therefore records them, and the next start pre-builds them.

### Camera jitter (`--jitter`, `CommandProcessor::JitterDraw`)

Temporal upscalers (DLSS, FSR, XeSS) need the scene drawn with a different sub-pixel offset
every frame. The port adds this to the projection itself:

- **Sequence.** Halton(2, 3), indices 1-8, minus 0.5, so offsets lie in [-0.5, 0.5) pixels.
  The next frame's offset is chosen at each swap.
- **How.** The offset is added to the viewport offset (`g_NdcOffset`, c19) that folds the
  Xenos viewport into clip space. That is the same as adding it to the projection: every
  vertex moves by exactly the offset in pixels, whatever its depth.
- **Which draws.** The scene is drawn in tiles (predicated tiling): three 640-pixel eDRAM
  surfaces at (0-640), (576-1216) and (1152-1728). Each ends with a colour resolve to the
  full-size scene texture, and post-processing and the HUD follow. A draw is jittered when
  all of these hold:
  - the frame has a scene camera (menus and loading screens are never jittered);
  - its scissor covers the full render height (this leaves out the 128x128 shadow map and
    the 320x240 reflection target, drawn with other cameras);
  - it is not a rectangle list (screen-space passes and clears, which must stay on the pixel
    grid);
  - the frame's first full-size colour resolve (the scene texture) has not yet covered the
    whole width from x = 0.
  So post-processing and the HUD stay unjittered.
- **Cancellation.** The scene buffers get the frame's offset and the previous frame's
  offset. Clip positions are rebuilt from the pixel centre minus the offset, so linear
  depth, normals and motion vectors describe the unjittered picture: the motion vectors
  carry no jitter, as DLSS, FSR and XeSS expect. The reprojection view samples the previous
  picture at the pixel plus the vector plus the jitter difference (previous minus current).
- **Off by default.** Jitter without an upscaler only makes the picture shimmer, so for now
  only `--jitter` turns it on. The upscalers will turn it on with themselves. The log has
  `Camera jitter: first jittered frame (VdSwap #N), offset (x, y) pixels`.

The first attempt keyed on surface pitch equal to the render width and stopped at the first
full-size depth resolve. It never jittered anything: gameplay surfaces have a 640 pitch, and
each tile resolves depth three times, the first before the scene is drawn.

### Debug views (`--scene-view`, CLAUDE.md §8)

`Condemned.exe ... --scene-view depth|normals|motion|reprojection` presents a buffer instead
of the frame:

- `depth`: log scale, white at the near plane, black at 4096 units and for the sky.
- `normals`: n * 0.5 + 0.5.
- `motion`: 0.5 + vector / 32 px in red (x) and green (y). Grey means still.
- `reprojection`: the per-channel difference x 4 between the frame and the previous frame,
  fetched bilinearly at each pixel's motion vector. Black means the vectors move the previous
  picture exactly onto this one.

### Verification

All checks were in the first level: Enter at 27 s and 33 s, then about 170 s after the load
screen. A temporary binding `LookRight = L` was used for turning; bindings.ini was restored
afterwards.

- **Startup.** The log has `Scene camera: first one in frame 1969, eye (-3861.41, -2582.99,
  -10225.27), near plane 4.300` and `Scene buffers: 1728x720 linear depth, normals and motion
  vectors`. It also has `Scene buffers: first export in frame 1969`, which is the menu's 3D
  background.
- **`motion`, walking forward.** The vectors spread out from the centre: red on the left,
  cyan on the right, green at the top, blue at the bottom. Standing still the view is
  uniform grey.
- **`motion`, turning right.** The picture is red across the screen, with the vertical
  component changing sign between the corners, as yaw under perspective should give.
- **`reprojection`, walking and turning.** Static scenery comes out black. What remains is
  thin outlines on high-contrast detail (the chain-link fence, the car's outline), which is
  what bilinear resampling of an unfiltered picture leaves. Bright areas appear only where
  new scenery comes into view: the right edge while turning right, and the railing next to
  the camera while walking.
- **Frame pairing.** A temporary build reprojected the right half of the screen with the
  camera pair one frame earlier, i.e. (frame - 1, frame - 2). That half showed every edge
  doubled, as with no motion vectors, while the left half (frame, frame - 1) stayed black.
  So the camera of frame N is paired with that frame's depth and picture.
- **Jitter cancellation (`--scene-view reprojection --jitter`).** A temporary build
  cancelled the jitter difference only in the left half of the screen. Screenshots were
  taken 172, 175 and 178 s after the load screen, standing still. The right half shows
  every edge, as a picture moved by the uncompensated sub-pixel offset should. The left half
  is near black. Mean brightness, left and right: 10.1 and 17.1, 3.0 and 14.1, 8.1 and 14.9.
  The HUD health bar shows up in the compensated half. That is correct: the HUD is drawn
  unjittered, so shifting it by the jitter difference shows its edges. The same jitter
  build, without the debug view, rendered the frame normally.
- **`depth` and `normals`.** Both match the picture:
  - depth shades from the car in front to the buildings behind;
  - the sky is black;
  - walls have flat normals that differ by facing, and the floor is light green (+y up);
  - the alpha-tested chain-link fence is noisy, as expected for a 1-pixel lattice.
- **Build.** `cmake --build build` reports no warnings, and `ctest --test-dir build` passes
  8 of 8.

## Performance overlay (Dear ImGui)

The first SDK is Dear ImGui. It draws the performance overlay that CLAUDE.md §5.5 lists:
frame-time graph, 1% / 0.1% lows and a VRAM meter. The settings themselves stay in the game's
own menus (PC Settings), as decided for the native menu.

- **Version.** `runtime/thirdparty/imgui`, a submodule pinned to `v1.93.1`. The licence is
  recorded in `docs/third-party-licenses.md`.
- **Switching it on.** `graphics.ini` `PerformanceOverlay = on`, or the "Performance overlay"
  row on the PC Settings page. F3 shows or hides it for the session. A change of the setting
  cancels an earlier F3.
- **Contents.** Shown in the top-left corner (`runtime/gpu/perf_overlay.cpp`):
  - frame rate and frame time, averaged over the last second;
  - 1% and 0.1% lows: 1000 divided by the 99th and 99.9th percentile frame time of the last
    10 s;
  - the last 240 frame times as a graph;
  - video memory in use by the game and its budget (`IDXGIAdapter3::QueryVideoMemoryInfo`,
    local segment);
  - the adapter name.

  A frame time is the time between two presents, so VSync and the frame-rate limit count.
  The values refresh twice a second. The text scales with the window height (1.0 up to
  780 px).
- **Drawing (RHI boundary).** The overlay module is API-neutral. It uses Dear ImGui's core
  and three new `Rhi::Device` calls: `InitOverlay`, `BeginOverlayFrame` and `SetOverlay`, plus
  `QueryVideoMemory`. The D3D12 device does the following:
  - initialises the Dear ImGui DX12 backend with descriptors from the last 16 slots of its
    bindless heap (reserved for it);
  - renders the draw data into a transparent R8G8B8A8 target of the window's size;
  - restores its own root signature;
  - blends the target over the back buffer.

  With HDR10 output the blend pass places the overlay's colours at paper white (PQ /
  Rec.2020), like the picture's SDR white. The overlay pipeline goes through `CreatePipeline`,
  so the pipeline manifest records it.

Verified (HDR10 display, 240 nits paper white):

- **Overlay on.** With `PerformanceOverlay = on` the main menu shows the overlay: `139 fps
  7.20 ms`, `1% low 58 0.1% low 56`, the graph, `VRAM 73 / 11316 MB` and the adapter. The log
  has `Performance overlay on (Dear ImGui 1.93.1)`. The colours are right in HDR.
- **F3.** Pressing F3 hides the overlay.
- **PC Settings.** Main menu > Options > PC Settings lists "Performance overlay" after Aspect
  ratio, and the page still fits. Selecting it logs `Graphics settings: PerformanceOverlay =
  on saved to ...graphics.ini` and `PC Settings: PC_PerfOverlay -> on`, and the overlay
  appears at once.
- **Menu frame pacing.** The graph showed a regular frame-time spike in the menus, which the
  1% low (58 against a 139 average) reflected. The overlay only made it visible; it did not
  cause it. The cause was found and fixed later (Frame pacing, below).

## AMD FSR (temporal anti-aliasing, FSR SDK v2.4.0)

The first upscaler SDK. It runs at the game's own resolution for now ("native AA"): FSR
rebuilds each frame from the jittered scene, the depth, the motion vectors and its history.
That replaces the original picture's jagged, shimmering edges with stable anti-aliased
ones. Rendering the scene at a lower resolution and upscaling it came later (Upscaler modes,
below).

- **SDK.** AMD FSR SDK (FidelityFX SDK) v2.4.0, commit 7539ae8b, from its GitHub repository.
  `tools/fetch_sdks.py` downloads the headers and AMD's signed DLLs into the git-ignored
  `runtime/thirdparty/fidelityfx/`, and checks each file's SHA-256 against the pinned list.
  The listed files are MIT-licensed (`docs/third-party-licenses.md`). Nothing needed a
  sign-in or a click-through.
- **Build.** CMake compiles `runtime/gpu/d3d12/d3d12_upscaler_fsr.cpp` against the SDK only
  when the files are there (`AMD FSR SDK: found` in the configure output), and copies
  `amd_fidelityfx_loader_dx12.dll` and `amd_fidelityfx_upscaler_dx12.dll` next to the
  executable. Without them the build still works, and choosing FSR logs that it is not
  available.
- **Run time.** The loader DLL is loaded from the executable's folder only
  (`LoadLibraryExW`, application directory and System32). It picks the newest FSR the GPU
  runs: FSR 4 on the AMD GPUs that have it, FSR 3.1 elsewhere. On the RTX 3080 Ti it is
  `AMD FSR 3.1.6`.
- **Interface.** `Rhi::Upscaler` (`rhi.h`) is the one interface over the vendor SDKs.
  - `Rhi::Device::CreateUpscaler` makes an upscaler of a kind.
  - `Dispatch` takes a frame's colour, depth, motion vectors, output, jitter, frame time,
    near plane and field of view.
  - The D3D12 backend wraps each SDK (`d3d12_upscalers.h`). It moves the textures into the
    states the SDK takes, records the SDK's work into its command list, then restores its
    own root state.
  - DLSS (Streamline) and XeSS will be further kinds behind the same interface.
- **Where in the frame.** The upscaler runs as soon as the scene colour has been resolved
  across the whole width, i.e. after the third tile and before any post-processing:
  - the scene buffers are exported early for that frame (`SceneBuffers::Export`);
  - FSR writes into an R8G8B8A8 texture with unordered access;
  - that texture is copied over the scene texture that the game's post-processing (bloom,
    blur when hit) and the HUD then sample.
  So the HUD and post-processing are drawn over the reconstructed scene, unjittered.
- **Inputs.**
  - Colour: the scene texture, gamma-encoded 8-bit (`FFX_UPSCALE_FLAG_NON_LINEAR_COLOR_SRGB`).
  - Depth: the scene buffers' copy of device depth (not inverted, infinite far plane:
    `FFX_UPSCALE_ENABLE_DEPTH_INFINITE`, `cameraFar = FLT_MAX`).
  - Motion vectors: in pixels, without jitter (scale 1).
  - Jitter: the frame's offset as drawn, which is FSR's convention (its sample shifts the
    projection by (-2 jx / w, +2 jy / h) and passes (-jx, -jy)).
  - Field of view: from the projection's `cot(fov_y / 2)`.
  - Reset: after any frame without the 3D scene (menus, loading) or without motion history.
- **Setting.** `graphics.ini` `Upscaler = off | fsr`, or the "Upscaler" list on the second
  PC Settings page:
  - The page is renamed from Effects to Graphics. PC Settings itself had no room for a
    two-line list row.
  - Switching takes effect at once: the GPU thread follows the setting at each swap.
  - Camera jitter turns on with the upscaler.

Limits, to come:

- ~~Native resolution only.~~ Done: see Upscaler modes.
- ~~Motion vectors are the camera's.~~ Done: see Per-object motion vectors.
- The depth copies the game's own post-processing samples stay jittered (sub-pixel), while
  the colour it samples is not. No visible effect was found.
- Some colour resolves are stored with red and blue swapped (`swap_rb`). FSR then weights
  them as if swapped; this only affects its luminance estimates.
- No sharpening (FSR's RCAS is off).

### Verification

- **Startup with `Upscaler = fsr`.** The log has `FSR: AMD FSR 3.1.6, render 1728x720,
  output 1728x720`, then `Upscaler: first upscaled frame (VdSwap #1931)` at the first frame with
  a scene camera. FSR logged no errors or warnings.
- **Standing still in the first level, 175 s after the load screen.** I compared the same
  view with the upscaler off and with FSR, enlarged 4x (the fire escape and the brick wall).
  Off, the railings and the wall's diagonal edges are stair-stepped and the bricks show pixel
  noise. With FSR the edges are smooth and the noise is gone. There was no shift, blur of the
  whole picture or seam between tiles.
- **Walking forward (W held for 4 s, screenshots during it).** The scene is stable. The
  chain-link fence and the gate in front of the camera show no ghost trails or doubled
  edges, and the HUD is sharp.
- **Menu.** Main menu > Options > PC Settings > Graphics shows "Upscaler: Off" first.
  Pressing right logs the following, and FSR is used from the next frame on:
  - `Graphics settings: Upscaler = fsr saved to ...graphics.ini`
  - `PC Settings: FX_Upscaler -> AMD FSR`
  - `FSR: AMD FSR 3.1.6 ...`
- **Build.** No warnings. `ctest --test-dir build` passes 8 of 8.

## Intel XeSS (XeSS SDK v3.0.2)

The second upscaler, behind the same `Rhi::Upscaler` interface and at the same point in the
frame as FSR. At native resolution it runs `XESS_QUALITY_SETTING_AA`; for the other modes see
Upscaler modes.

- **SDK.** Intel XeSS SDK v3.0.2, commit 8fe81bdb, from its GitHub repository.
  `tools/fetch_sdks.py` fetches the following into the git-ignored `runtime/thirdparty/xess/`,
  checked against pinned SHA-256s:
  - the headers (`inc/xess/`);
  - `bin/libxess.dll`, signed by Intel Corporation;
  - `LICENSE.txt` and `third-party-programs.txt`.

  The licence is the Intel Simplified Software License: binary redistribution without
  modification, notice kept (`docs/third-party-licenses.md`). Nothing needed a sign-in or a
  click-through.
- **Build and run time.** `d3d12_upscaler_xess.cpp` is compiled when the files are there
  (`Intel XeSS SDK: found`), and `libxess.dll` is copied next to the executable.
  - The DLL is loaded from there only, with its functions looked up by name.
  - The SDK reports XeSS Super Resolution `2.0.2`; it runs on any Shader Model 6.4 GPU (XMX
    on Intel Arc, DP4a elsewhere).
  - Its pipelines are built when the upscaler is created (`xessD3D12BuildPipelines`, then
    `xessD3D12Init`).
- **Inputs.** The same as FSR:
  - colour: `XESS_INIT_FLAG_LDR_INPUT_COLOR`;
  - depth: not inverted (the default);
  - motion vectors: at render resolution, in pixels, previous minus current, without jitter
    (the defaults);
  - jitter: as drawn. XeSS's guide shears the projection by (+2 Jx / w, -2 Jy / h), so its
    (Jx, Jy) is the picture's offset in pixels.
- **Setting.** `graphics.ini` `Upscaler = xess`, or "Intel XeSS" in the Upscaler list on PC
  Settings > Graphics.

### Verification

- **Startup with `Upscaler = xess`.** The log has `XeSS: Intel XeSS 2.0.2, render 1728x720,
  output 1728x720` and `Upscaler: first upscaled frame`. XeSS logged no warnings or errors.
- **Standing still, 175 s after the load screen.** The same 4x crop as for FSR: the
  stair-stepped edges and pixel noise of the original are gone. The picture is a little
  softer than FSR's.
- **Walking forward (W held for 4 s).** The chain-link fence, the gate and the bin bags are
  stable, with no trails. The HUD is sharp.
- **Build.** No warnings. `ctest --test-dir build` passes 8 of 8.

## NVIDIA DLSS (Streamline SDK v2.14.16)

The third upscaler, behind the same `Rhi::Upscaler` interface and at the same point in the
frame. At native resolution it runs DLAA; for the other modes see Upscaler modes.

- **SDK.** NVIDIA Streamline v2.14.16, fetched by `tools/fetch_sdks.py` from the GitHub
  release archive. The archive and every file kept from it are checked against pinned
  SHA-256s.
  - Files kept: the headers, the NVIDIA-signed `sl.interposer.dll`, `sl.common.dll` and
    `sl.dlss.dll`, `nvngx_dlss.dll` (DLSS 310.9.16), and the licence files.
  - The Reflex DLLs are used by NVIDIA Reflex, below.
  - They go into the git-ignored `runtime/thirdparty/streamline/`. Spencer accepted the
    NVIDIA RTX SDKs License before the download; see `docs/third-party-licenses.md`.
- **Loading (`d3d12_streamline.cpp`).** Streamline loads only on an NVIDIA adapter (vendor
  0x10DE), and only when the build has the SDK (`NVIDIA Streamline SDK: found`).
  - The interposer's signatures are checked by full path (`sl::security::verifyEmbeddedSignature`)
    before it is loaded from the executable's folder.
  - `slInit` uses manual hooking, frame-based tagging and no over-the-air updates. The
    plugins load from the executable's folder. DLSS, Reflex and PCL are requested.
  - `slSetD3DDevice` is given the native device.
  - On anything else, or with `--no-streamline`, the backend runs as before, and the log says
    why.
- **Manual hooking.** The backend keeps its native device for everything except creating
  the command queue, which goes through Streamline's proxy of the device.
  - The swap chain is created through Streamline's proxy of the factory. Presents, buffer
    fetches and resizes therefore pass through Streamline's swap-chain proxy, as its guide
    requires.
  - At shutdown the proxies are released, then `slShutdown` runs, then the native objects
    go.
- **Each frame.** DLSS gets:
  - `slSetConstants`:
    - the camera from the scene-buffer export (`SceneBuffers::Camera()`): view-to-clip,
      clip-to-view, and clip to and from the previous clip, transposed to Streamline's
      row-vector form; also the eye and view axes;
    - jitter as drawn;
    - pixel motion vectors scaled by 1 / render size, camera motion included, not jittered;
    - depth not inverted;
    - near plane, FOV, aspect, and reset.
  - `slSetTagForFrame`: colour, depth, motion vectors and output, with their current states,
    valid until the evaluation. Streamline therefore makes no copies.
  - `slEvaluateFeature` on the backend's command list. Its root state is restored afterwards.
  - The frame token is the device's present count. `DLSSOptions`: DLAA when render and
    display sizes match; LDR colour; no auto-exposure.
- **Setting.** `graphics.ini` `Upscaler = dlss`, or "NVIDIA DLSS" in the Upscaler list on
  PC Settings > Graphics. On a GPU without DLSS, the log says so and no upscaler runs.

### Verification

- **Startup with `Upscaler = dlss`** on the RTX 3080 Ti. The log has `Streamline 2.14.16:
  DLSS Super Resolution 310.9.16 available`, `DLSS: NVIDIA DLSS 310.9.16 (DLAA), render
  1728x720, output 1728x720` and `Upscaler: first upscaled frame`. There are no Streamline
  warnings or errors.
  - The first try used per-frame tags without `eUseFrameBasedResourceTagging`, and
    Streamline refused them; the flag fixed it.
  - Volatile (`eOnlyValidNow`) tags made Streamline copy the inputs; `eValidUntilEvaluate`
    removed the copies.
- **Standing still, 175 s after the load screen.** The 4x crop matches the FSR and XeSS
  ones: smooth edges, and sharper than XeSS.
- **Jitter sign, A/B.** I ran a temporary build with the jitter negated. The chain-link fence
  and graffiti went visibly blurry; with the sign as drawn they are crisp. The temporary
  code was removed.
- **Walking forward (W held for 4 s).** Stable, with no trails.
- **Menu.** In PC Settings > Graphics, the Upscaler list went from Off through AMD FSR and
  Intel XeSS to NVIDIA DLSS. Each change was saved and switched the upscaler live; the log
  shows each one created in turn.
- **Build.** No warnings. `ctest --test-dir build` passes 8 of 8.

## NVIDIA Reflex (Streamline SDK v2.14.16)

Reflex Low Latency and PC Latency (PCL) markers come from the same Streamline instance as
DLSS (`d3d12_streamline.cpp`). Their DLLs, `sl.reflex.dll` and `sl.pcl.dll`, are copied next
to the executable.

- **Markers** (`Rhi::LatencyMarker`). The frame is the VdSwap number, which is also DLSS's
  frame token.
  - Simulation start / end: the title's thread, inside VdSwap (`Video::SetSwapIssuedHandler`,
    `Presenter::OnSwapIssued`). Swap n ends frame n's simulation and starts frame n + 1's.
  - Render submit start: the command processor's first packet of a frame.
  - Render submit end: the presenter, before the device's `EndFrame`.
  - Present start / end: around `IDXGISwapChain::Present` in the device. They carry the frame
    of the last render submit end.
- **Sleep.** `slReflexSleep(n + 1)` runs on the title's thread inside VdSwap, before frame
  n + 1's simulation starts. That is where Reflex holds back the CPU so it does not run ahead
  of the GPU.
  - As Streamline's Reflex guide asks, the sleep and the markers run whatever the mode.
  - `slReflexSetOptions` is called once at start-up (Off) and again from the same thread
    whenever the setting changes.
- **Setting.** `graphics.ini` `LowLatency = off | on | boost`, default `on` (NVIDIA's
  checklist).
  - It was first called `Reflex`. That key is still read, and the menu replaces its line.
  - The menu row is "Low latency" on PC Settings > Graphics (first "NVIDIA Reflex"): Off, On,
    On + Boost. It is applied at the next swap.
  - On AMD GPUs the same setting drives Anti-Lag 2 (below).
  - On other GPUs, and with `--no-streamline`, the device's latency calls are documented
    no-ops.
- **Latency report.** Every 3000 frames the driver's report is logged: simulation start to
  GPU end, and GPU frame time, averaged over its 64 frames.
- **Not done yet:**
  - The PCL ping message (`statsWindowMessage`, for NVIDIA's Reflex Test Utility): SDL owns
    the message loop.
  - The Reflex Flash Indicator (`eTriggerFlash` on left clicks).
  - Hiding the menu row on GPUs without Low Latency (the RTX UI guidelines).

### Verification

- **Startup on the RTX 3080 Ti.** The log has `Streamline: Reflex loaded (Low Latency
  available), PC Latency markers on`, then `Reflex: On`. In gameplay there are no warnings:
  every marker and sleep was accepted.
- **Driver latency report, 175 s of standing in the first level.** The means are over 64
  frames at frames 3000 to 15000.

  | VSync | Reflex | Simulation start to GPU end | GPU frame |
  | --- | --- | --- | --- |
  | On (60 Hz) | On | 36.1 / 35.7 / 44.4 / 52.4 / 51.2 ms | 6.9 to 16.7 ms |
  | On (60 Hz) | Off | 35.2 / 35.7 / 45.6 / 53.0 / 51.7 ms | 7.0 to 16.8 ms |
  | Off | On | 24.9 ms at frame 9000 | 6.3 ms |
  | Off | Off | 23.7 ms at frame 9000 | 5.9 ms |

  The same within noise. The game is bound by its own (recompiled) game thread, with the GPU
  busy about 6 ms a frame, so the CPU never runs ahead of the GPU and there is no queue for
  Reflex to remove. Reflex's gain shows when the GPU is the limit, for example with heavier
  rendering later (path tracing). Frame rates were the same with it on and off.
- **Menu.** Right on the "NVIDIA Reflex" row went On to On + Boost; Left went back to On,
  then to Off. Each change was saved and applied at once.
- **Build.** No warnings. `ctest --test-dir build` passes 8 of 8.

## Upscaler modes (rendering below the display resolution)

With an upscaler on, `graphics.ini` `UpscalerMode` (or "Upscaler mode" on PC Settings >
Graphics) picks the render resolution of the 3D scene:

| Mode | FSR | DLSS | XeSS |
| --- | --- | --- | --- |
| Native (default) | 1x, anti-aliasing only | DLAA | AA (1x) |
| Quality | 1.5x | 1.5x | 1.7x |
| Balanced | 1.7x | 1.72x | 2x |
| Performance | 2x | 2x | 2.3x |
| Ultra Perf. | 3x | 3x | 3x |

The ratios are each SDK's own, divided per axis. `Rhi::UpscalerDesc::quality` carries the
mode.
- FSR takes the proposed size: display / `Rhi::UpscaleRatio`.
- DLSS and XeSS are asked for their own (`slDLSSGetOptimalSettings`,
  `xessGetOptimalInputResolution`).
- `Rhi::Upscaler::RenderSize` reports the chosen size.
- At 1728x720: FSR and DLSS Performance render 864x360, DLSS Quality 1152x480, DLSS Balanced
  1002x418, XeSS Quality 1017x424.

Only the 3D scene is drawn smaller. Post-processing, the HUD and the menus stay at full
resolution. Menus have no scene camera, so they are never scaled.

How (`CommandProcessor::ScaledDraw`, `Resolve`, `UpscaleScene`):

- **Draws.** The scene's draws are the ones camera jitter picks (`SceneDraw`, see Camera
  jitter), rectangle lists included. They keep their clip space, but the viewport and scissor
  shrink to the render size, so each tile lands in the top-left render-size part of the
  logical targets. Any other draw on the same eDRAM surface (`RB_SURFACE_INFO`) before the
  scene colour is resolved is scaled too. These are the scissored light passes the game draws
  in some scenes, e.g. scissor (0,210)-(331,720) in the first cut-scene; the first three are
  logged.
- **Jitter.** It is in render pixels. The Halton sequence has 8 x ratio² phases (FSR's and
  DLSS's advice): 18 at Quality, 32 at Performance.
- **Resolves.** Full-size resolves of that phase read and clear the scaled rectangle.
  - Colour is copied into a render-size texture (`ResolvedTexture::low`).
  - When the scene colour is complete (all three tiles), the upscaler writes the full-size
    scene texture from it. If it cannot run (no scene buffers that frame), a bilinear
    stretch (`Stretch`) fills the texture instead.
  - Other full-size colour resolves of the phase are stretched at once. None were seen in
    level 1.
  - Depth resolves for the game's post-processing are packed at full size, each pixel reading
    the scaled depth (`PackDepth` scale).
  - The scene-buffer depth copy, and so linear depth, normals and motion vectors, are at the
    render size: what the upscalers take.

### Verification

- **Startup.** DLSS Performance logs `DLSS: NVIDIA DLSS 310.9.16 (Performance), render
  864x360, output 1728x720`, then `Upscaler: ... Performance mode: the scene at 864x360,
  upscaled to 1728x720 (32 jitter phases)`, then the first upscaled frame. Scene buffers
  report 864x360. XeSS Quality and FSR Performance log the same way. No SDK warnings.
- **Pictures.** First level, standing (175 s) and walking forward (178 s): DLSS Performance,
  XeSS Quality and FSR Performance, against the upscaler off.
  - The picture is complete and in place: no offset, no seams between the three tiles, no
    missing post-processing (bloom, the depth-based haze).
  - The HUD and subtitles are sharp.
  - At 4x zoom the fire escapes and brick walls are a little softer than native in
    Performance mode, as expected, and stable while walking.
  - The first cut-scene (the scissored light passes) is correct as well.
- **Menu.** Right on "Upscaler mode" went Native to Quality to Balanced. Each change was
  saved and the upscaler was remade at once (`DLSS ... (Quality), render 1152x480`, then
  `(Balanced), render 1002x418`).
- **Speed.** On the RTX 3080 Ti there is no measurable gain. I compared the driver's Reflex
  report with DLSS DLAA and with DLSS Performance (VSync off, 175 s in level 1). Both give 6.4
  to 6.5 ms of GPU frame in the opening scenes and about 18 ms in level 1, where the frame
  rate limit's pacing is counted in. The game's GPU work is light and the game thread is the
  limit, so drawing fewer pixels does not show. The modes are for slower GPUs and for the
  heavier rendering to come (Phase 5).
- **Build.** No warnings. `ctest --test-dir build` passes 8 of 8.

Limits:

- The reprojection debug view (`--scene-view reprojection`) compares display-size frames
  using render-size motion vectors. In the modes below Native it is only right for Native.
- A full-size colour resolve of the scene phase other than the scene texture would be
  stretched, not upscaled. None was seen.

## AMD Anti-Lag 2 (Anti-Lag 2 SDK v2.0.0a)

AMD's counterpart to Reflex Low Latency. It is driven by the same "Low latency" setting and
the same calls (`Rhi::Device::SetLowLatency` and `LatencySleep`), implemented by
`Rhi::D3D12::AntiLag` (`d3d12_antilag.cpp`).

- **SDK.** Header-only and MIT, from AMD's GPUOpen repository, release v2.0.0a, commit
  390aa4a8.
  - `tools/fetch_sdks.py` fetches `ffx_antilag2_dx12.h` and `LICENSE.txt` into the git-ignored
    `runtime/thirdparty/antilag2/`, checked against pinned SHA-256s.
  - CMake compiles it in when the header is there (`AMD Anti-Lag 2 SDK: found`).
  - The work is done by AMD's driver (`amdxc64.dll`). Nothing is redistributed.
- **When.** Only on an AMD adapter (vendor 0x1002). `AntiLag2DX12::Initialize` must return
  S_OK (the driver has Anti-Lag 2), which logs `Anti-Lag 2: available (AMD driver)`. Otherwise
  it is not created, and the latency calls do nothing for it.
- **Per frame.** `AntiLag2DX12::Update(enabled, 0)` runs on the title's thread inside
  VdSwap, before the next frame's simulation reads input. That is the point where Reflex
  sleeps, and the SDK asks for "just before the input is polled".
  - The SDK sends the state to the driver only when it changes.
  - Its frame-rate limiter is not used (0); the port's own limiter stays in charge.
- **Modes.** Off, or On. Anti-Lag 2 has no Boost, so On + Boost is On.
- **Not used:** `MarkEndOfFrameRendering` and `SetFrameGenFrameType`, which are for frame
  generation only (the SDK's header). Frame generation came later ("Frame generation" below);
  these two calls are still not made (docs/open-items.md).

### Verification

- **Build.** It compiles with the SDK, and without it (the stub logs on AMD adapters that the
  build has none). No warnings. `ctest --test-dir build` passes 8 of 8.
- **On this machine (RTX 3080 Ti, no AMD GPU):**
  - Anti-Lag 2 is not created and nothing is logged for it.
  - Reflex works as before (`Reflex: On + Boost` from an old `Reflex = boost` line).
  - The renamed menu row "Low latency" saved `LowLatency = on` in place of that line, and
    Reflex switched to On.
- **Not tested on AMD hardware.** The machine has only the NVIDIA GPU. The calls follow the
  SDK's header and sample exactly. Checking that `Anti-Lag 2: available` and `Anti-Lag 2:
  on` appear needs a run on a Radeon with a current driver.

## DirectStorage: measured, deferred to Phase 5

**Deferred by Spencer's decision (9 December 2026, "Defer to Phase 5 mods").** No
DirectStorage code is in Phase 4. It is added in Phase 5, when large `/mods/` texture packs
need fast streaming. The carried-forward note is in `docs/phase5-notes.md`.

CLAUDE.md §5.2 plans DirectStorage (async I/O and GPU decompression) for faster level loads.
Before adding it, I measured what the game's loads spend on reading files.

- **Method.** I timed every `NtReadFile` (count, bytes, time inside the host `ReadFile`) in a
  temporary build that was not committed. The run went from boot through the main menu into
  the first level.
- **Result (warm file cache, NVMe SSD):**

  | Stretch | Reads | Data | Time in `ReadFile` |
  | --- | --- | --- | --- |
  | Boot and front end | 8,600 | 58.7 MB | 23 ms |
  | Level 1 load, from the load screen to its first frame (1.6 s) | 700 | 48 MB | about 10 ms |

  Even from a cold cache, 48 MB is about 25 ms at 2 GB/s. The 1.6 s load is the game's own
  work (decoding, building its world), not waiting for the disk.
- **Decision.** DirectStorage cannot shorten these loads noticeably.
  - The game asks for its data synchronously, in small reads, into its own memory.
  - Its data is not GPU-compressed, so GPU decompression has nothing to do.
  - It is left out for now. It becomes worth doing for large replacement texture packs
    loaded from `/mods/` (Phase 5 PBR materials), where the port, not the game, decides how
    to read and decompress.
- **Package.** `Microsoft.Direct3D.DirectStorage` on NuGet (1.4.0, November 2026) needs no
  licence acceptance (`requireLicenseAcceptance` is false in its metadata). Nothing was
  downloaded.

## Per-object motion vectors

Characters, the player's arms and weapon, and props that move by themselves now carry
their own motion vectors, not just the camera's. This is on whenever an upscaler runs (and
with `--jitter`); `--no-object-motion` turns it off for comparison. It was built in three
commits: draw matching, then the shaders and target, then on by default.

### What the game gives us (checked in the translated shaders, `--shader-dump`)

- **Every constant read goes through one macro.** Each translated vertex shader reads its
  constants through `C(INDEX)`, defined once at the top. That includes relative addressing
  (`C(0 + a0)`).
- **Skinned meshes.** In VS 3318C7A44DCB31EB (characters in level 1), bones are 3x4 matrices
  read with `C(0 + a0)`, `C(1 + a0)`, `C(2 + a0)`, indexed by the vertex's bone indices. The
  skinned position goes through c76-c79 into `oPos`. Rigid world geometry (VS
  7C42F3B22E132292) has no bones.
- **Per-object transforms.** The engine sets each object's transform, including the camera,
  in shader constants before every draw (`mObjectToClip`, see the camera section). So the
  previous frame's constants of the same draw describe where each vertex was.

### How it works

1. **Which draws.** Scene draws (`SceneDraw` / `ScaledDraw`) that write depth without
   blending, except rectangle lists.
   - Blended draws (glass, smoke, particles) and draws that write no depth (lighting passes,
     shadow volumes, decals) keep the motion of what is behind them, as the SDKs recommend.
   - In level 1 that is about 300 of the 900-1,100 scene draws a frame. They cover every
     scene pixel.
2. **Previous constants** (`CommandProcessor::NoteObjectDraw`). Each such draw's 256 vertex
   constants are kept for one frame.
   - The draw key is the VS and PS hashes, the cached vertex and index buffers, the count and
     base vertex, and the key's occurrence in the frame.
   - The same key next frame gets them. 97-100% of the draws match.
   - The constants are packed in one reused buffer per frame (no allocation per draw).
3. **Shader variants** (`runtime/gpu/object_motion_shader.cpp`). This is host-side processing
   of XenosRecomp's HLSL (CLAUDE.md §8); nothing in `/recomp/` or the translation changes.
   - The vertex shader's `main` is emitted twice: once as is, and once after `C(INDEX)` is
     redefined to read the previous constants. The previous constants are a new constant block
     (`Rhi::ConstantBlock::Previous`, b3 space4).
   - A new `main` runs both copies and outputs both clip positions, after the viewport/jitter
     epilogue, as TEXCOORD16/17. They carry the same jitter, so it cancels in the difference.
   - The pixel shader's `main` runs unchanged, alpha test included. The wrapper also writes
     `SV_Target1`: previous minus current position in render pixels (+y down), and z = 1.
   - A draw with no match writes z = 0, which means "use the camera's motion".
   - A shader whose text is not in the expected shape keeps its original (logged once).
4. **Motion target.** A logical-size R16G16B16A16_FLOAT target is bound beside the colour
   target (`Rhi::Device::SetRenderTargets`, `PipelineDesc::second_format`).
   - It is cleared with the colour/depth resolve clears.
   - It is copied with the scene depth at each scene resolve (`SceneBuffers::CaptureDepth`).
5. **Export.** The scene buffers' motion pass takes the object motion where z = 1 and the
   camera reprojection elsewhere (sky, unmatched draws).
6. **Pipeline cache.** The root signature gained b3. Cached pipelines are named with a root
   signature version (2) and the manifest version is 2, so old caches are rebuilt once.

### Verification

- **Debug view `--scene-view objects`.** Green where a draw gave its own motion; red by its
  distance from the camera's motion (2 pixels = full red).
  - Level 1 while turning: the whole picture is pure green. For static scenery the object
    motion equals the camera's, so the constants, the matching and the pixel conversion are
    right.
  - First cut-scene: the man in the car shows red to yellow on his moving shoulder and head,
    his own motion.
- **Before and after, DLSS Performance (864x360 to 1728x720), first cut-scene.**
  - With camera motion only, the officer at the window ghosts: his face shows twice.
  - With object motion his face is single and sharp.
  - The rest of the picture is unchanged.
- **Cost.** RenderDraw CPU time per frame in level 1, under DLSS Performance (temporary
  instrumentation, not committed):
  - with object motion: about 11.8 ms;
  - without, in two runs: 10.9 and 11.6 ms.

  The difference is within run-to-run noise. The extra vertex work is not measurable on the
  RTX 3080 Ti; as with the upscaler modes, the game thread is the limit.
- **Build.** No warnings. `ctest --test-dir build` passes 8 of 8.

### Limits

- A dynamic vertex buffer reused for a different object in the same order would get that
  object's previous constants. None was seen: the objects view is clean on static scenery.
- Vertex animation that is not in the constants (CPU-written vertex buffers) moves with the
  camera only.
- Unmatched draws (an object's first frame, or after a menu) use the camera's motion for
  that frame.
- The motion target costs about 10 MB at 1728x720.

## Draw translation CPU cost

In level 1 the GPU thread spent about 11.5 ms per frame turning the game's ~1,000 draws a
frame into D3D12 calls. That held the frame rate in the 50s on the RTX 3080 Ti.

### Measurement

I timed each part of `RenderDraw` with temporary instrumentation (not committed). Times are
per frame in level 1, standing still, upscaler off:

| Part | Before | After |
| --- | --- | --- |
| Shader constants (2,048 register reads per draw) | 4.6 ms | 0.16 ms |
| Geometry (index and vertex buffer checks) | 2.6 ms | about 2.2 ms |
| Textures (once-per-frame checks of guest bytes) | 2.4 ms | 0.8 ms |
| D3D12 calls | 1.4 ms | 1.3 ms |
| Pipeline lookup | 0.4 ms | 0.4 ms |

### Changes

- **Register and guest-memory reads.**
  - `GuestMemory::Read32` now uses one load and a byte swap; it used to assemble the word from
    four byte loads.
  - New `GuestMemory::Read32Array` and `Video::ReadRegisters` read many words in one
    vectorised pass. A draw's 1,024 vertex and 1,024 pixel constants are read this way.
- **Guest textures.** Every texture used to be fully hashed every frame (1.7 ms of XXH3).
  - A texture never seen to change now gets a sampled hash each frame: 64 runs of 64 bytes
    spread over it.
  - It still gets a full hash every 30 frames, staggered by address.
  - Once a texture has changed, it is fully hashed every frame, as before.
- **Guest vertex-buffer chunks.** These use the same scheme, with a 4-run sample of each
  4 KB chunk. Index buffers are still fully hashed on every use.
- **Per-draw overhead.**
  - The guest buffer and texture caches are hash maps instead of ordered maps.
  - `RefreshGuestChunks` takes its callbacks as templates, not `std::function`, and reuses
    its scratch buffers.

### Result

Window-title frame rate, same run and moments, VSync on, upscaler off:

| Moment | Before | After |
| --- | --- | --- |
| First cut-scene | 41.9 fps | 63.0 fps |
| Level 1, standing (three samples) | 55.9 / 54.8 / 51.9 fps | 80.9 / 81.0 / 81.7 fps |

- The pictures at the same moments are unchanged.
- No warnings. `ctest --test-dir build` passes 8 of 8.

### Limit

A texture or vertex chunk that has never changed could be rewritten in place only where the
samples do not look. That change would then show up to 30 frames (about 0.4 s) late. After it,
the item counts as dynamic and is fully hashed every frame. Replacing whole contents (streaming
a different texture or mesh into the same memory) changes the samples and is caught at once.

## Frame pacing (the menu frame-time spike)

The performance overlay's graph showed a spike in the main menu about every tenth frame.

### Cause

I measured it on the 144 Hz display with VSync on:

- Most menu frames took 7 ms. About every tenth took 14 ms, followed by two frames of 3.5 ms.
  - The spikes came every 69.5 ms on average, which is ten refreshes.
  - In 9 s there were 128 frames over 10 ms.
- All the extra time was spent in `Present` on the GPU thread. It blocked about 3.7 ms on
  most frames and 12 ms on the spike frames.
- The game thread waits for each frame's GPU work after `VdSwap` (`sub_826DFD88` waits on the
  event the GPU interrupt sets). So the stall in `Present` held up the next frame's
  simulation, and the game advanced unevenly: 14 ms of time, then two steps of 3.5 ms.
- What did not help:
  - limiting the swap-chain queue to 1, 2 or 3 frames while still waiting on the GPU thread;
  - a frame-rate cap of 138, which hid the spikes but made frames alternate between 6.2 and
    7.7 ms.
- With VSync off there were no spikes.

### Fix

- The swap chain is created with `DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT` and
  `SetMaximumFrameLatency(2)`.
- The game thread waits on that object in `LatencySleep` before each frame's simulation
  starts. This is where Reflex also sleeps (`Presenter::OnSwapIssued`). A frame therefore
  starts only when the swap chain has room for its present, and `Present` no longer blocks.
- Each wait is matched with a present already made, so a frame whose present failed cannot
  leave the game thread waiting. A wait gives up after 1 s and logs a warning once.
- A queue of 1 frame was too shallow: 128.6 fps, with spikes.

### Result

Frame intervals logged on the GPU thread, main menu, 35 to 44 s, two runs:

| | Frames | Average | Over 10 ms | 99th percentile | Worst |
| --- | --- | --- | --- | --- | --- |
| Before | 1,294 | 6.95 ms (143.8 fps) | 128 | 15.6 ms | 17.6 ms |
| After | 1,296 | 6.94 ms (144.0 fps) | 0 and 1 | 8.5 ms | 8.9 / 10.3 ms |

- **VSync off, main menu:** 273 fps before, 319 fps after. The 99th percentile is 4.0 ms.
- **Level 1:** about 81 fps, unchanged. The first cut-scene runs at 66 fps.
- **Tests:** no warnings, and `ctest --test-dir build` passes 8 of 8.
- **Latency:** at most 2 presents wait ahead of the display, against the DXGI default of 3.

## Dynamic resolution (target frame rate)

With an upscaler on, you can set `graphics.ini` `DynamicResolution` to a target frame rate,
for example `60`. The default is `off`. PC Settings > Graphics has a "Dynamic resolution" row
with Off and 30 to 165 fps, after "Upscaler mode".

The 3D scene's render size then follows the GPU's frame time:

- **Range.** It moves from the mode's size down to the smallest size the upscaler takes for
  that mode and output (`Rhi::Upscaler::MinRenderSize`):
  - FSR: a third of the display per axis.
  - DLSS: `slDLSSGetOptimalSettings`' `renderWidthMin` / `renderHeightMin`.
  - XeSS: `xessGetOptimalInputResolution`'s smallest size.
- **Rule.** The aim is for the GPU frame time to fit 90% of the target's frame time
  (`CommandProcessor::UpdateDynamicResolution`, at each swap).
  - The size changes in steps of 5% of the mode's size per axis, at most once every 15 scene
    frames.
  - It steps down while the smoothed GPU time is over that budget.
  - It steps up only while the size above is expected to stay under 85% of the budget,
    reckoning the GPU time as proportional to the pixels. That keeps it from flapping between
    two sizes.
  - Menus (frames without the scene camera) are not measured, and the size is left as it is.
- **GPU time.** `Rhi::Device::GpuFrameMs` comes from a timestamp when each frame's command
  list opens and one before it closes. They are resolved into a readback buffer and read when
  that frame slot is next used.
- **A new size.** The render-size textures (the scene colour copy, and the scene buffers'
  depth, normals and motion vectors) are made again at the new size. The camera history is
  kept, so motion vectors and the upscaler's history continue: the upscaler is not reset.

Destroying textures between frames showed that the D3D12 device freed a texture at once, even
while frames in flight still used it. The first size change removed the device
(`DXGI_ERROR_DEVICE_REMOVED`). Now:

- A destroyed texture's resource and descriptor slots are kept until the GPU has passed the
  frame being recorded (`ReleaseTexture` / `FreeRetired`).
- The slots are then reused, so repeated changes do not use up the 16,384 bindless views.
- The texture is also dropped from that frame's pending views and bound targets.

### Verification

Level 1, the upscaler in Quality mode, target 240 fps (a 3.75 ms budget, so the 3080 Ti has to
scale):

- **DLSS.** The log shows `Dynamic resolution: 240 fps target, render size from 1152x480 down
  to 864x360`. The size then moved between 1152x480 and 864x360 as the GPU time crossed the
  budget (for example `1152x480 -> 1094x456 (GPU 3.76 ms, budget 3.75 ms ...)`), with no D3D12
  errors.
- **FSR.** It went from 1152x480 down to 576x240 and back up as the GPU time fell (1.5 ms).
- **XeSS 2.0.2.** It reports only one input size for each mode, so it logs `takes only
  1017x424 in this mode; the size stays`.
- **Pictures.** At 178 s the picture is complete with DLSS and FSR at the reduced sizes: no
  offset, no seams, and the HUD is sharp.
- **Menu.** The Graphics page shows "Dynamic resolution: Off" between Upscaler mode and Low
  latency, and the page still fits.
- **Build and tests.** No warnings. `ctest --test-dir build` passes 8 of 8.

### Limits

- The game's GPU work is light on this GPU and hardly depends on the scene's size: 3.3 to
  3.9 ms whatever the size. A target this GPU already meets keeps the mode's size. The setting
  is for slower GPUs and the heavier rendering of Phase 5.
- In Native mode, DLSS (DLAA) and XeSS (AA) take only the native size, so the size stays
  there; FSR can scale.

## Controls & Audio page (PC Settings > Controls & Audio)

The mouse, gamepad and audio options were only in `bindings.ini` and `audio.ini`, read at
start-up. They are now also on a third PC Settings page, below Graphics, and take effect at
once.

- **Page.** `frontEnd_PCIn.xur`, built by `tools/xui_mod.py` like the Graphics page (`IN_ROWS`).
  Its rows:
  - Mouse sensitivity (x0.25 to x4)
  - Invert look
  - Gyro aim
  - Gyro sensitivity (x0.25 to x4)
  - Adaptive triggers
  - Volume (0 to 100 % in steps of 10)
  - Dynamic range (Home theater, Headphones, Night)
  - Mute in background
- **Not on the page.** `MouseAim` (direct or stick) and audio `Output` stay in the files only.
  `Output` needs a restart.
- **The PC page's footnote.** The PC page now has a second button. That left no room for the
  "* Applies after restarting the game" footnote, which overlapped Select / Back. HDR output
  and Aspect ratio now say "(restart)" in their labels instead.
- **Owners.** The settings are not graphics.ini's, so `patches/xui_pc_settings.cpp` sends them
  through `Port::SetOwnedSetting` (`port_config.h`).
  - The runner registers `HostInput` (bindings.ini) and `HostAudio` (audio.ini) as
    `Port::SettingsOwner`s.
  - An owner rewrites its file's line with `Port::WriteIniValue`. This is the same code that
    rewrites graphics.ini: other lines and comments are kept, and a missing line is added.
  - It then reads the whole file again, so a value is checked exactly as at start-up.
- **Threads.**
  - `HostInput`: the new options are handed to the main thread, which takes them in `Update`.
    `TakeLookDelta` now reads them under the input mutex.
  - Turning gyro aim on or off turns the gyro sensor of connected pads on or off. Turning
    adaptive triggers off clears the DualSense trigger effect.
  - `HostAudio`: volume and mute-on-focus-loss are atomics read by the render driver. A new
    dynamic-range preset is taken at its next frame.
- **InvertY.** It now accepts `on` / `off` like the other switches, and still accepts
  `true` / `false`.
- **`--config-dir DIR`.** A new runner option reads and writes the three .ini files in DIR.
  Scripted test runs use it, with `--save-dir`, so that they never change the player's own
  settings or saves.

### Verification

All runs used a scratch `--config-dir` and `--save-dir`. The player's own graphics.ini,
bindings.ini and audio.ini kept their hashes.

- **Changes take effect and are saved.** In the first run:
  - Mouse sensitivity was set to x1.25 and Invert look turned on. The log shows
    `Input options: mouse sensitivity 1.25, invert Y on, ...`.
  - Volume was set to 90 % and Dynamic range to Headphones. The log shows `Audio settings: ...
    dynamic range headphones, ..., volume 0.90`.
  - The scratch files then held `MouseSensitivity = 1.25`, `InvertY = on`, `Volume = 0.9` and
    `DynamicRange = headphones`, with their comments kept.
- **Values come back.** Leaving the page and opening it again showed the new values.
- **Switches off.** In a second run, Gyro aim, Adaptive triggers and Mute in background were
  each turned off, and each was logged as applied.
- **Layout.** Both pages fit the notepad. On the PC page, Controls & Audio sits above
  Select / Back.
- **Build and tests.** No warnings. `ctest --test-dir build` passes 8 of 8.

## First-run shader stutter

A first run on a machine compiled every shader with DXC when it was first drawn. The first
frame of the first level stalled for 799 ms (47 shaders), and menu frames for 25 to 55 ms.
Later runs read the DXIL from `shader_cache` (see "Shader and pipeline pre-compilation").

### Where the shaders are

- The title's shaders are in `ShaderLibraries\Dark.ShaderLib00p` inside `Layer0.Arch00`
  (zlib-compressed, 1.28 MB inflated).
  - It holds 434 containers in the older D3D layout, the same one as the 15 in the xex
    (`legacy_container.cpp` in the XenosRecomp fork).
  - That is 207 distinct microcodes, 108 of them pixel shaders.
- Phase 2 found no containers in the archives because their files are compressed.
- **Pixel shaders.** Of the 41 pixel shaders a run to the first level draws, 36 are in the
  library, matched by microcode hash.
- **Vertex shaders.** None of the 38 vertex shaders drawn match the library. Their sizes do
  match library vertex shaders, because the D3D library patches each vertex shader's fetch
  instructions for the vertex declaration it is drawn with. The microcode the GPU receives,
  which the translation depends on, therefore exists only at run time.

### What is new

- **Archive reader.** `runtime/kernel/game_archive.{h,cpp}` lists and reads files inside the
  `.Arch00` archives. It uses the layout of `tools/xui_mod.py` and inflates with zlib v1.4 (a
  new submodule, `docs/third-party-licenses.md`).
- **Launch-time pixel shader build** (`runtime/gpu/shader_prebuild.{h,cpp}`):
  - Runs on background threads at launch, below normal priority.
  - Reads every `*.ShaderLib00p` in the archives. A loose file of the same path in the mods
    folder replaces it, as it does for the title.
  - Translates each pixel shader for every interpolator count from 1 to the count its
    container declares (shader description +0x10).
  - Compiles them into the DXIL disk cache with the new `Rhi::Device::PrecompileShader`, which
    skips shaders already cached.
  - **Why every count.** At run time the count comes from SQ_PROGRAM_CNTL, which depends on
    the vertex shader it is paired with. For every library pixel shader seen, it was the
    declared count or lower (35 of 43 uses equal, 8 lower).
  - Cost: 424 variants, 412 compiled in 1.2 to 2.7 s on 6 threads on a first launch. Later
    launches only translate: 22 ms.
- **Vertex shaders made ahead** (`CommandProcessor::PrefetchShader`, `runtime/gpu/worker_pool.h`):
  - Before a ring-level indirect buffer runs, `kernel_video.cpp` walks its packets, and those
    of the buffers it calls, for IM_LOAD.
  - Each vertex shader not yet compiled is translated and compiled on one of 4 worker threads.
    A vertex shader's translation does not depend on draw state.
  - The draw that needs it waits for the result, usually for less time than compiling would
    take.
  - Pixel shaders are not made ahead this way: their interpolator count is known only at the
    draw.
- **Parallel DXC.** DXC now runs with one compiler per thread (`d3d12_shader_compiler.cpp`)
  instead of one compiler behind a mutex. The cache files are written under a temporary name
  and renamed.
- **Logging.** The shader-stall log line also gives the shaders made ahead and the time waited
  for them.

### Measured

Each column is a first run with no `shader_cache`: a scripted New Game to the first level,
with a scratch save folder and scratch settings files.

| | before | pixel shaders built at launch | + vertex shaders made ahead |
|---|---|---|---|
| first level frame | 799 ms (doc above) | 394.2 ms (DXIL 372.1) | 103.7 ms (waited 75.5, pipelines 20.3) |
| main menu, worst frame | not measured | 50.7 ms | 28.2 ms |
| all shader work, to the level | not measured | 617 ms | 279 ms |

- **Worker count.** With 8 workers instead of 4, the first level frame was the same
  (104.1 ms). The remaining wait is the short lead between the buffer's submission and its
  draws, not compile throughput, so the pool stays at 4.
- **Warm launch.** A launch with the cache in place logs `0 compiled now, 412 already cached ...;
  22 ms`.
- **Pixel shaders that fail.** 12 library pixel-shader variants failed in DXC. Fixed later:
  all 424 compile (docs/open-items.md, "Pixel shaders that failed to compile").
- **Build and tests.** No warnings. `ctest --test-dir build` passes 8 of 8. The machine's own
  `shader_cache` was moved aside for the cold runs and put back afterwards.

### Limits

- Vertex shaders still compile on their first draw, now in parallel and ahead of it. Building
  them at launch would need every vertex declaration each one is drawn with. Those come from
  the level's models, so it is left for later.
- The first frame of a level still waits about 75 ms for its vertex shaders and 20 ms for new
  pipelines on a first run. Later runs are unchanged: about 5 ms.

## Accessibility page (PC Settings > Controls & Audio > Accessibility)

CLAUDE.md §5.5 asks for subtitle and caption options, hold-vs-toggle controls and colour vision
filters, "where the game supports them". A new page, `frontEnd_PCAcc.xur`, is opened by the last
row of Controls & Audio. It has two rows, both stored in graphics.ini.

| Row | graphics.ini | Choices | When it applies |
|---|---|---|---|
| Colour filter | `ColorFilter` | off, protanopia, deuteranopia, tritanopia | at once |
| Subtitle size | `SubtitleSize` | normal, large, extra_large | from the next level or checkpoint load |

### Colour filter

- **Where:** applied as the picture is presented: one 3x3 matrix on linear colour in the present
  shader (`d3d12_device.cpp`, `ColorMatrix`), in SDR and in HDR10, before the HDR expansion. The
  overlay is not filtered. The RHI call is `SetColorMatrix`.
- **The matrix:** `Presenter::ApplyColorFilter` builds `I + E (I - S)`. S simulates the
  deficiency, using the severity-1.0 matrices of Machado, Oliveira and Fernandes (2009). E moves
  the colour lost to the deficiency into channels the viewer still tells apart: green and blue
  gain 0.7 of the red error, which is the daltonization step daltonize.js uses. The matrix is
  logged when it changes.
- **Verified:** a New Game run with `ColorFilter = deuteranopia` logged the deuteranopia matrix at
  start. In the menu, choosing Protanopia on the page changed the picture on the next frame; the
  log line is `ACC_ColorFilter -> Protanopia`.

### Subtitle size

- **How it works:** the subtitles are two XuiText elements of `HUDScene.xur`: `SubtitleTextBox`
  and its shadow, `SubtitleTextDropBox`, at 26 points in a 544 x 138 box. `tools/xui_mod.py`
  adds two copies of the HUD scene to the menu package, `HUDScene_SubL.xur` and
  `HUDScene_SubXL.xur`, each with its own copy of the per-language string tables. In the copies,
  both subtitle elements are scaled (Scale, about Pivot = the middle of the bottom edge) by
  32/26 and 38/26.
- **What does not work:** raising PointSize alone does not change the drawn glyphs. I tried it:
  the box moved and the text kept its size.
- **The redirect:** the XuiSceneCreate hook (`patches/xui_center.cpp`) points the file-name
  argument at the chosen copy when the title creates `HUDScene.xur`.
- **Verified:** New Game runs with `normal` and `extra_large`, screenshots 78 s after the
  intro's load screen. The line "Follow me. / Body's this way." is drawn about 1.5 times as large
  and stays centred on the box. The log line is
  `Subtitles: HUDScene_SubXL.xur instead of HUDScene.xur`. `large` was checked only in the dry-run
  package build (scale 32/26), not on screen.

### Not done

- **Hold vs toggle:**
  - The game's own control list (`frontEnd_Controls.xus`) names the actions. Sprint is on the
    left stick click and Block on LT; Aim and Crouch do not exist.
  - Scripted runs could not settle whether sprint and block are hold- or press-based. A tap
    and a hold of the sprint key look alike in screenshots, and at the start of the first level
    there is nothing to block with.
  - A toggle added without knowing would risk breaking the controls, so none was added.
- **Subtitle background opacity, speaker labels, directional captions:**
  - The HUD's subtitles have no background element.
  - The game passes only the line's text: no speaker and no direction.
  - These would need new data the game does not have, so they were not added.

## Achievements (added with the revised CLAUDE.md, §5.2 and §5.5)

Added after Phase 6, when CLAUDE.md gained the achievement items. Code:
`runtime/kernel/achievements.*` (list, unlocks, file), `runtime/kernel/achievement_list.*` (the
list's open state), `runtime/kernel/kernel_xam_misc.cpp` (the xam calls),
`runtime/gpu/achievement_popup.*` (pop-up and list), `runtime/audio/ui_sound.*` (chime).

**Where the list comes from.** The XEX's resource table (header 0x000002FF) has one resource,
"534507D2" (the title id), at guest 0x833D2100, 423985 bytes: an XDBF/SPA database. Its 'XACH'
entry lists 50 achievements (970 Gamerscore in all), each with English strings from the
'XSTR' table of language 1 and a 64x64 RGBA PNG icon (33 distinct images; the bird awards share
two). Layouts as XenonRecomp's `xdbf.h`, read with every offset checked
(`Achievements::ParseXdbf`). Locked descriptions are empty in Condemned's table.

**How the title uses it** (checked in the recompiled code):
- **Unlock:** sub_82A17278 builds one {user index, achievement id} entry and sub_82B5A538 sends
  XGI message 0xB0008 (XUserWriteAchievements) with an 8-byte buffer {count, pointer}. The
  runtime now unlocks each id, where it used to accept the message and do nothing.
- **Earned state:** sub_82A16B68 opens XamUserCreateAchievementEnumerator for 50 with every
  detail flag and a 25000-byte buffer (50 x (36 + 464)), takes the list as loaded when 50 come
  back, and later tests bit 0x20000 of an item's flags (+32) before unlocking again
  (sub_82A16C48). The enumerator now returns the 50 X_ACHIEVEMENT_DETAILS: id, string pointers
  (UTF-16BE, written after the items), image id, Gamerscore, unlock time, flags, with 0x20000
  set on earned ones. It returned an empty list before.

**Unlocks** are saved per profile in `<save dir>\profile\534507D2\achievements.json` (written to a
`.tmp` file, then moved over the old one), next to the profile settings: each earned id, its
name and the time (FILETIME and UTC). The Phase 7 launcher's profiles get their own save folders,
and so their own file.

**Pop-up:** described in `achievement_popup.h`. The icon square grows in, the panel opens out
from it, it stays, then closes. It shows the icon, "ACHIEVEMENT UNLOCKED", the title, the
description and the Gamerscore, in the SCU palette with scanlines, grain and a vignette. It is
sized from the window height, at least 0.85x of the 1080p size, so the description stays
readable at 720p. Fonts are the system's Bahnschrift and Consolas (DejaVu Sans Condensed and
Mono on Linux); no font is shipped. The chime is synthesised (`ui_sound.h`): about 2.2 s, peak
-12 dBFS. It is mixed after the dynamic-range preset at the master gain, so Volume, `--mute`
and mute-on-focus-loss apply to it.

**List:** F4, or a gamepad's Back + left stick click, opens the overlay's Achievements tab over
the dimmed game:
- what it shows: "CASE FILE // SCU EVIDENCE LOCKER", the earned count and Gamerscore, then one
  row per achievement. Each row has its icon (grey while locked), title, description ("Locked"
  until earned), Gamerscore and the local time it was earned;
- while it is open, the world stands still as in Photo Mode, and the title sees idle pads and
  no mouse look;
- to move: Up/Down, Page Up/Down, Home/End, the mouse wheel, the d-pad, the left stick or the
  bumpers;
- to close: F4, Escape or B. It does not open while Photo Mode is on.

**Settings** (graphics.ini, and rows on PC Settings > Controls & Audio > Accessibility, which now
has 5 rows):
- `AchievementPopups = on` ("Achievement pop-ups"): set to off for no pop-ups. Unlocks still
  happen and are kept.
- `AchievementPosition = bottom_center` ("Pop-up position"): also bottom_left, bottom_right,
  top_left, top_center or top_right.
- `AchievementSound = on` ("Pop-up sound").

All three take effect at once.

**Testing without playing to an unlock:** `--test-achievement ID@S[,ID@S...]` unlocks ID at S
seconds after start, as the title would. The unlock is kept in the profile, so use a scratch
save folder.

### Verification

Scratch config and save folders; RTX 3080 Ti, window 1728x720:
- **Build:** no new warnings (`b438.log`). **ctest:** 10/10 (new `achievements`: a made-up XDBF
  is parsed in two languages, damaged input is refused, unlocks are saved and read back, a
  repeat unlock is not new, an unknown id is refused, a damaged file keeps its readable
  entries).
- **Boot log:** "XEX resource "534507D2": 833D2100, 423985 bytes"; "Achievements: 50 in the
  title's XDBF (970 Gamerscore, 50 with icons); 0 earned". At the main menu the title opens the
  enumerator: "50 achievements from 0, 50 per call, detail flags FFFFFFFF".
- **Pop-ups** (`--test-achievement 33@45,27@46,48@47`):
  - three toasts one after the other, each with its own icon from the XDBF ("Chapter 1
    Completion Award" 10 G, "Gold Detective Badge" 50 G, "Chapter 1 Bronze Bird Award" 10 G);
  - the icon-first opening was caught mid-way;
  - with `AchievementPosition = top_right` the toast sat in the top-right corner;
  - `achievements.json` had both ids with their times.
- **List:** F4 opened it ("world frozen"). It showed "3 / 50 EARNED 70 / 970 G", the earned
  rows with amber frames and their times, and the locked rows greyed. Down x3 and Page Down
  moved the selection and scrolled the list. F4 closed it, and the clocks restarted after 8.0 s.
- **Settings page:** Accessibility opened with "5 of 5 rows". Right on "Pop-up position" wrote
  `AchievementPosition = bottom_left` to the scratch graphics.ini.

**Not checked:** an unlock reached by playing. The unlocks above came from the test flag, which
calls the same unlock as the XGI message. The message's layout is from the title's sender
(above), but no chapter was finished in these runs. Also not checked: the chime by ear (it was
mixed, but no recording was made), and a 4K or ultrawide window.

### Pause menu: Achievements button, and PC Settings from the pause menu

- **Achievements on the pause menu.** `tools/xui_mod.py` now also edits `inGameMenu.xur`. It adds
  an "Achievements" row after Options: a plain XuiNavButton cloned from Options, without its
  PressPath and class. The page had no room for an eighth row at the original spacing of about
  60 units, so the eight rows now sit 55.7 units apart from 186 to 576. Each row's Pivot moves
  with its Position, so the rows keep their tilt. Up/Down links are rewired.
  `patches/xui_pc_settings.cpp` finds the button when the scene is created. When the button
  reports a press (notification 14, action 1, data+4 = the button), it opens the overlay list
  and marks the message handled. Closing the list (F4, Escape, B, right click or the mouse's
  back button) leaves the pause menu as it was, with the focus still on Achievements. The list
  header now reads "OPEN ANY TIME: F4 / BACK + L3", so players learn the shortcut.
- **PC Settings from the pause menu.** The pause menu's Options opens the same
  `frontEnd_Options.xur` as the main menu, so it has the same PC Settings row and all five pages.
  Nothing needed adding. Settings that only apply at the next start say so on their row or
  page, as on the main menu: HDR output, Aspect ratio and Vulkan API are labelled "(restart)",
  and the Ray Tracing page says "Applied at the next start." Everything else applies at once and
  was already built to change mid-game.

Checked in the first level (scratch save and config):
- `Pause menu: Achievements pressed` / `Achievement list: open`. Escape closed the list
  (screenshot: pause menu, Achievements focused). Right click closed it too. A second Escape
  resumed the game.
- From pause > Options > PC Settings, each page opened with all its rows: PC 9/9, Graphics
  11/11, Ray Tracing 13/13, Controls & Audio 8/8, Accessibility 5/5. Performance overlay was
  switched on mid-game and showed at once.
- The keyboard's accept key is Space (bound to A); Return is Start, which resumes the game, as
  on the console.
- **Not checked:** a physical gamepad. The button goes through the same XUI press as A. B,
  Back + L3 and the d-pad use the code checked with keys.

## Button prompts: Xbox or PlayStation (`ButtonPrompts`)

The game draws its controller prompts ("A Select", "B Back" and so on) from images in its
menu package: `A.png`, `B.png`, `X.png`, `Y.png` (40 x 40 glossy balls), `B_Bright_Halo.png`
and `X_Bright_Halo.png` (64 x 64, focused), and `RT_in.png` / `RT_out.png` (the trigger, "RT").
With a DualShock 4 or DualSense, the renderer shows PlayStation versions of them instead:

- **The look stays the game's.** Each one is drawn from the game's own image when it is
  uploaded (`runtime/gpu/button_glyphs.h`):
  - the ball keeps its shading and gloss, in graphite;
  - the letter is painted out, and a cross, circle, square or triangle is drawn in its place
    with the same black outline as the letters, each in its usual colour;
  - the focused ball's glow takes the symbol's colour;
  - the trigger keeps its "R", and the "T" becomes a "2".

  The symbols are plain shapes drawn in code. None of the game's images are in the
  repository: they are read from the player's own package in the mods folder at startup.
- **Matching.** XUI uploads each image as an R8G8B8A8 texture whose texels are the PNG's
  pixels with red and blue swapped. This was checked byte for byte against
  `--dump-textures` for A and B. The renderer hashes each 40 x 40 / 64 x 64 texture it
  uploads (XXH3). A texture whose hash is one of the eight images' is a prompt, and is
  uploaded as its PlayStation version while that set is shown. A mod's own replacement
  texture still wins.
- **Switching.** bindings.ini `ButtonPrompts`, also on PC Settings > Controls & Audio >
  "Button prompts" (Automatic / Xbox / PlayStation, applied at once):
  - `auto` (the default) follows the gamepad last used: a button, a trigger past a third, or a
    stick past halfway. A just-connected pad counts until one is used. PS3, PS4 and PS5 types
    from SDL show PlayStation symbols; others show Xbox ones;
  - the keyboard and mouse change nothing, so using the mouse alongside a pad doesn't flicker;
  - on a change, only the prompt textures are uploaded again, at the next frame.

Verified (2026-12-10, scratch config, RTX 3080 Ti):
- `ButtonPrompts = playstation`: the log shows "8 of 8 images found", and the Options page
  shows a cross for Select and a circle for Back; `xbox` shows the game's A and B;
- live from Controls & Audio: Automatic → Xbox → PlayStation logged "2 prompt textures
  uploaded again" and the page's prompts changed in the same frame; back to Xbox restored them;
- `button_glyphs` (ctest): PNG and package reading, and the symbols drawn on a stand-in ball.

Not yet seen: the automatic switch with a real DualSense in the hand (no PlayStation pad was
connected to the test PC), and the X / Y / focused / trigger prompts on screen. Those were
drawn and checked from the package, not in game.

## Frame generation (DLSS, FSR, XeSS)

Added 2026-12-11 (CLAUDE.md §5.5). The files come from the SDK releases already pinned
(`tools/fetch_sdks.py`, commit f5a93fa; licences in docs/third-party-licenses.md).

### What it does

- **Setting.** graphics.ini `FrameGeneration`: `off` (the default), or `fsr`, `xess` or `dlss`
  with `_2x`, `_3x`, `_4x` or `_6x` (e.g. `dlss_4x`). Also on PC Settings > Graphics >
  "Frame generation". The row offers Off plus each SDK this GPU runs, at each multiple it
  allows, from the device's check at start. Changes apply between frames.
- **Where.** Behind the RHI: `Rhi::Device::SetFrameGeneration`, `FrameGenerationMax`,
  `SetFrameGenerationInputs` and `TakeFrameGenerationStats` (rhi.h). The D3D12 backend owns one
  `FrameGenBackend` (d3d12_frame_generation.h):
  - FSR: d3d12_framegen_fsr.cpp;
  - XeSS: d3d12_framegen_xess.cpp;
  - DLSS: in d3d12_streamline.cpp.

  Vulkan reports none: no Vulkan frame generation is pinned.
- **Swap chain.** Turning it on, off, or to another SDK remakes the swap chain:
  - GPU idle, generation off, back buffers and swap chain released, then the SDK;
  - FSR and XeSS make their own replacement swap chains, from a native DXGI factory and the
    native queue. With Streamline loaded, the queue is Streamline's proxy, and DXGI crashed
    presenting from it, so the native queue comes from `slGetNativeInterface`;
  - DLSS loads its Streamline plugin and the swap chain is made through Streamline's factory
    proxy, as usual. The plugin is unloaded again while DLSS frame generation is off
    (Streamline's DLSS-G guide, section 18);
  - a window resize remakes it the same way.
- **Inputs, each frame with the 3D scene** (`CommandProcessor::SetFrameGenerationInputs`):
  - the scene buffers' depth and motion vectors (render size, pixels, no jitter), the jitter
    offset, the camera, the near plane and the field of view;
  - the HUD-less colour from the element masks: the frame before the HUD is drawn. The masks
    are built whenever frame generation is on, whatever `MaskBuffers` says;
  - the device draws the HUD-less colour into a back-buffer-sized texture, the way the frame
    is presented, with the same aspect fit, black bars and colour filter. Each SDK finds the
    HUD and the performance overlay as the difference from it, so they are not warped:
    - FSR: HUD-less colour and generation rectangle;
    - XeSS: `UI_MODE_BACKBUFFER_HUDLESS`;
    - DLSS: HUD-less colour and back buffer area tags.
- **Frames without the 3D scene** (menus, loading screens, a debug view) pause generation, and
  the next frame with the scene starts afresh.
- **Latency.**
  - DLSS frame generation turns Reflex on while it runs: Streamline requires it.
  - XeSS frame generation requires Intel's Xe Low Latency (XeLL). The device routes the
    game thread's sleep and the latency markers to XeLL in place of Reflex or Anti-Lag 2.
- **VSync.** The setting is kept. The SDKs pace the generated frames between the rendered
  ones, and with VSync on the rendered rate is capped at half the refresh rate.
- **PIX markers:** "Frame generation: inputs", "...: HUD-less colour", "...: SDK inputs" or
  "...: paused (no 3D scene)".
- **PSO pre-build:**
  - XeSS builds its pipelines when its context is made (`xefgSwapChainD3D12BuildPipelines`,
    non-blocking);
  - FSR and DLSS keep theirs inside the SDK;
  - the HUD-less draw reuses the present pass's pipeline.
- **Statistics:** every 10 s the log has "Frame generation on/off: rendered fps, displayed fps,
  simulation start to present, Present". It is logged with frame generation off as well,
  for comparison.
- **Testing flag:** `--fg-generated-only` makes FSR and XeSS present only their generated
  frames, so that a screen capture shows them.

### Hardware

On this PC (RTX 3080 Ti), the start-up check logs:

- FSR: available, up to 2x (FSR 3.1.6 frame generation generates one frame on any GPU);
- XeSS: available, up to 2x (XeSS-FG 1.3.1; more than one generated frame needs Intel Arc);
- DLSS: unavailable, `eErrorNoSupportedAdapterFound` (it needs a GeForce RTX 40 or later). The
  menu does not offer it, and `FrameGeneration = dlss_2x` in graphics.ini is logged and left
  off.

### Measured (2026-12-11, RTX 3080 Ti, 1728x720 window, 144 Hz, HDR10)

Each line is a 10 s average from the log, in the opening alley after the intro, with the
same scripted run each time. "Latency" is from the frame's simulation start to its Present
returning.

| FrameGeneration | Low latency | Rendered fps | Displayed fps | Latency | Present call |
|---|---|---|---|---|---|
| off | Reflex On | 69.7 | 69.7 | 41.8 ms | 0.28 ms |
| fsr_2x | Reflex On | 66.5 | 132.9 | 43.8 ms | 0.27 ms |
| xess_2x | XeLL | 64.0 | 128.1 | 31.2 ms | 0.90 ms |

In the intro cutscene, with VSync on and the 144 Hz cap:

| FrameGeneration | Rendered fps | Displayed fps | Latency |
|---|---|---|---|
| off | 144 | 144 | 8.8 ms |
| fsr_2x | 72 | 144 | 54 ms |
| xess_2x | 72 | 144 | 22 ms |

How to read these numbers:

- Generation costs about 5 to 8 % of the rendered rate here.
- The latency figure does not include the time an SDK holds a rendered frame back to show the
  generated one first (about half a rendered frame). The real added latency is that much
  higher.
- FSR's figure at the VSync cap rises because its swap chain blocks the game's present: 7.4 ms
  Present calls.
- XeSS with XeLL had the lowest latency of the three in gameplay.

### Verification

- **Debug layer** (`--gpu-validation`), gameplay with FSR and with XeSS:
  - no errors or warnings from the port's own calls;
  - XeSS's own start-up gives five "CreatePlacedResource: Ignoring InitialState" notes
    (ID 1328, inside the SDK);
  - the back buffer is now cleared only where the picture does not cover it, as the SDKs'
    back buffers have no optimised clear colour (ID 820).
- **Generated frames:** captured from the screen with `--fg-generated-only` in gameplay, with
  the performance overlay on. For FSR and for XeSS, the health HUD and the overlay text were
  sharp, with no doubling or smearing.
- **Switching from the menu**, at run time: Off → AMD FSR 2x → Intel XeSS 2x → AMD FSR 2x →
  Off. Each change remade the swap chain within a frame, with no crash.
- **Window resize** with frame generation on, by switching borderless full screen (F11) on and
  off in gameplay, between 1728x720 and 3440x1440, for FSR and for XeSS:
  - the SDK's swap chain was remade at each size, with no crash;
  - generation was back at 2x within about 15 s of the switch (the next full 10 s interval).
- **Started in borderless 3440x1440:** both SDKs showed twice the rendered rate (FSR 61.5 →
  122.8, XeSS 60.5 → 121.0, with frame generation off 66.6).
- **Build and tests:** a clean build with no new warnings; ctest 14/14.

### Limits

- **DLSS frame generation is untested.** It needs an RTX 40 or 50, so neither the Multi Frame
  Generation multiples (3x/4x/6x) nor Dynamic Multi Frame Generation were run. The code
  follows Streamline's DLSS-G guide (v2.14.16):
  - common constants;
  - depth, motion, HUD-less colour and back buffer tags;
  - `slDLSSGSetOptions` with the frame count;
  - Reflex on;
  - the plugin unloaded while off.
- **No UI alpha for DLSS.** DLSS is given the HUD-less colour but not a UI alpha image. The
  element masks mark where the HUD is, but not its alpha.
- **Moving scenes.** The generated-frame captures were taken with the camera still. Fast
  camera turns were not captured.
- **Anti-Lag 2 with FSR frame generation** on AMD GPUs needs `SetFrameGenFrameType`, which is
  not called. That was not testable here (NVIDIA GPU).
- **XeLL without frame generation** (the LowLatency setting on Intel GPUs) is not offered.
- **No Vulkan frame generation.
