# Phase 3: playable native port

Goal (CLAUDE.md §10): SDL3 input, XMA audio with spatial output, portable saves, the `/mods/`
loose-file layer, and stability through the game.

## Milestone 1: input

`runtime/input/host_input.cpp` (SDL3) is the windowed runner's `Kernel::InputProvider`
(`runtime/kernel/input_provider.h`); the xam imports in `kernel_input.cpp` read it. The
headless runner installs none: every pad reads as connected and idle, as before.

- Gamepads take users 0-3 in the order they connect. SDL buttons and axes map to XINPUT_GAMEPAD
  as in Xenia's `sdl_input_driver.cc`: thumb Y inverted (`~v`), triggers `v >> 7`.
- Keyboard and mouse are merged into user 0 together with its gamepad (buttons OR'd, the larger
  stick deflection wins), so both work at once. User 0 is always connected; users 1-3 only with
  a gamepad (`ERROR_DEVICE_NOT_CONNECTED` otherwise).
- Bindings: `bindings.ini` next to the executable (written with the defaults on first run;
  `runtime/input/bindings.cpp`): `Control = input[, input...]` with SDL key names or mouse
  buttons, plus MouseSensitivity and InvertY. Unknown names are logged and skipped. Checked by
  rebinding Start to Backspace: Enter no longer opens the menu, Backspace does.
- Default keys: WASD left stick (Left Ctrl walks at half deflection), mouse right stick, left /
  right mouse button right / left trigger, Space A, C B, E X, R Y, Q LB, F RB, Left Shift LS,
  V RS, Esc or Enter START, Tab BACK, arrow keys d-pad. Clicking the window captures the mouse
  (relative mode); F10 or losing focus releases it.
- The mouse drives the right stick by its smoothed velocity (full deflection at 1500 counts/s).
  This is the stick emulation the title understands as is; direct mouse aiming (no stick
  acceleration) needs a hook in the title's look code, to be found first.
- XamInputGetKeystrokeEx: key down / up / repeat (400 ms, then every 100 ms) for buttons,
  triggers and thumb directions (VK_PAD_*), after any `--press` script keystrokes.
- XamInputGetCapabilities: a wired gamepad with every control (Xenia's values).
  XamInputSetState: motor speeds to `SDL_RumbleGamepad` on the main thread.
- Argument handling as Xenia's `xam_input.cc`: flags without XINPUT_FLAG_GAMEPAD ask for another
  device type; user 0xFF or flag `1 << 30` is any user, taken as user 0.

Checked with real key presses (Win32 `keybd_event` into the window): Enter opens the main menu
from the title screen, Space starts New Game.

## Audio: XAudio render driver (milestone 2, part 1)

- The title mixes all of its audio in guest code (its XAudio engine) and hands the kernel one
  frame at a time through the render-driver imports (`runtime/kernel/kernel_audio.cpp`, after
  Xenia's `xboxkrnl_audio.cc` / `audio_system.cc`).
  - `XAudioRegisterRenderDriverClient(u32 pair[2], u32* handle)`: pair = {callback, argument}
    (built on the stack in sub_82C381D8). Handle `0x41550000 | client`.
  - A runtime thread per client calls the callback whenever the output has room. The callback
    (0x82C48DC8) ignores r3 and tail-calls 0x82C3B9F0 with a global.
  - `XAudioSubmitRenderDriverFrame(handle, samples)`: 6 planes of 256 big-endian floats
    (FL, FR, FC, LFE, BL, BR), 48 kHz. Converted to interleaved floats for the sink.
  - Category volume imports return Xenia's values (mask 0, volume 1.0).
- Output: `runtime/audio/xaudio2_output.cpp`, an XAudio2 5.1 float source voice; XAudio2 mixes it
  to the device layout. About 6 frames (32 ms) are kept queued. `--mute` keeps the output running
  at volume 0 (the ctest windowed runs use it). The headless runner has no output: the client
  thread paces itself at 187.5 callbacks a second and the frames are dropped (logged).
- Checked: the callback runs at ~190/s, and the first non-silent frame arrives as wblogo.wmv
  starts (1.8 s). The movie soundtracks are WMA (format 0x161/0x162), decoded by the title.
- Movie timing is not fixed by this: the intro movies still end after ~0.9 s / 0.25 s / ~0 s
  (play durations 8.97 / 14.54 / 11.01 s). Still being traced.