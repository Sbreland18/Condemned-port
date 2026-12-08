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
- Two earlier uncapped runs showed the player walking on through the taped door with no
  scripted input; this did not repeat in the next three runs at either rate, and the movement
  followed the level path (crouching under the tape), which the test script cannot produce, so
  it is treated as outside input rather than a frame-rate effect.
