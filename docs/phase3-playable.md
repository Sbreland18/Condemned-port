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
- Movie early end, traced (not fixed): the player's decode thread (vtable slot 136,
  0x82752BC0) gets E_UNEXPECTED (0x8000FFFF) from sub_82743D40 and calls slot 92, which stops
  the movie. The error comes from the title's WMV9 (WMV3, 1280x720, main profile) video decoder,
  not from audio: internal error 4 from sub_8288D9C0 (per-macroblock decode), raised when the
  bit reader at decoder+80 overruns its input (+16 set). The bytes the decoder is fed
  (sub_82755F30) hash-match the ASF video payloads of the file, so input delivery is correct.
  For segalogo.wmv the failure is in frame 32, the first P frame with coded (non-skipped)
  macroblocks; the only decoder function first called in that frame is sub_82868490, which
  reads the escape-mode-3 level/run sizes (it matches FFmpeg's vc1 logic). Next step: compare
  per-macroblock parsing against a reference VC-1 decoder to find the mistranslated step.
- Debug aid: `--trace-lr ADDR` (repeatable, plus `--trace-lr-unique`) wraps every indirect-call
  target and logs the calls returning to ADDR with the target and the returned r3/f1. It finds
  which function a `bctrl` reaches. Host-to-guest calls (thread entry, audio and graphics
  callbacks) now set ctr to the target, as a `bctrl` would.

## Audio: XMA decoding (milestone 2, part 2)

- The title's sound effects, voices and music are XMA. Its audio engine drives the XMA
  decoder hardware through the 19 `XMA*` xboxkrnl imports (ordinals 0x224-0x237), now in
  `runtime/kernel/kernel_xma.cpp`, after Xenia's `xma_context.h`, `xma_context_new.cc`,
  `xma_decoder.cc` and `xboxkrnl_audio_xma.cc`:
  - 320 contexts of 64 bytes (`XMA_CONTEXT_DATA`, 16 big-endian dwords) in physical memory;
    `XMACreateContext` hands one out, `XMAInitializeContext` fills it from the 56-byte
    `XMA_CONTEXT_INIT` and clears it (valid flags off, read offset 32), the getters/setters
    touch single fields, `XMAEnableContext` / `XMADisableContext` start and stop it.
  - One worker thread decodes every enabled context while its output ring (256-byte blocks)
    has room: frames are split out of the 2 KB packets (15-bit length, a frame and its length
    may span packets and input buffers; a clear "more frames" bit sends the next frame to the
    following packet's first-frame offset), loops follow the loop data (loop end subframe,
    loop start skip, count, 255 = forever), a finished input buffer is invalidated and the
    other one used. Output is 512 big-endian int16 samples per channel per frame.
  - The title uses 44.1 kHz contexts: mono (a silent loop that runs all the time) and stereo
    music, which loops at its loop end as it should.
- Decoder: FFmpeg n9.1 (LGPL 2.1+, `docs/third-party-licenses.md`), only libavutil/libavcodec
  with the WMA Pro/XMA decoders, built by `runtime/thirdparty/ffmpeg_build/`.
  `runtime/audio/xma_codec.cpp` wraps each frame in a WMA Pro packet of its own (an XMA frame
  is a WMA Pro frame with decode flags 0x10D6). FFmpeg's XMA1/XMA2 decoders take whole
  packets and hold 4096 samples back, which would cut the end of every short sound. All 512
  samples of each frame are kept (the hardware does not trim encoder delay).
- Checked (`Condemned.exe ... --timeout 40 --mute`, temporary RMS logging of the
  render-driver frames, since removed): with XMA the mixed output has RMS 0.03-0.055
  every second from 2.7 s through 40 s; with contexts never enabled it is 0 after the first
  movie. Dumped context output: continuous across frame boundaries (mean sample step at frame
  edges 208 vs 194 mid-frame), read offsets advance packet by packet to the loop end.
## Portable saves (milestone 3)

- Profile (`runtime/kernel/kernel_xam_user.cpp`): one local profile signed in as user 0, as
  Xenia's `user_profile.cc` (XUID 0xB13EBABEBABEBABE, name "User"). Before this the title saw
  no signed-in user and never saved. Profile settings read with Xenia's defaults; the
  title-specific binary settings (the title writes 0x63E83FFF, 1000 bytes, at New Game) are
  stored in `<save dir>\profile\534507D2\<setting id>.bin`.
- Devices and content (`runtime/kernel/kernel_xam_content.cpp`, after Xenia's `xam_content.cc`,
  `xam_content_device.cc`, `xam_enum.cc`, `xam_ui.cc`): one hard disk (id 1), selected by
  XamShowDeviceSelectorUI without a dialog. Content packages are directories under
  `<save dir>\content\<title id>\<content type>\<file name>\`, with the title's XCONTENT_DATA
  beside them (`<file name>.xcontent`, keeps the display name). XamContentCreate(Ex) mounts a
  package as `<root>:\` in the VFS until XamContentClose. Enumerators (XamEnumerate) are
  runtime handles 0xFA000004 upward, closed by NtClose.
- The title id 0x534507D2 is read from the XEX execution info header (0x40006, +0xC).
- XamContentCreateEx's ninth argument (the XOVERLAPPED) is on the caller's stack at r1 + 0x54
  (`stw r11,84(r1)` before the `bl` in sub_826BB910).
- XOVERLAPPED completion writes result, extended error and length and signals the event
  (Xenia CompleteOverlappedEx); completion routines (APCs) are logged, not called.
- Rolling backups: when a package changed while it was open, XamContentClose copies it to
  `<save dir>\backups\<title id>\<content type>\<file name>\<yyyymmdd-hhmmss-mmm>\`; the newest
  5 are kept. Packages are also backed up before XamContentDelete or a create that replaces them.
- The save directory is `%LOCALAPPDATA%\CondemnedPort\save` (or `--save-dir`).
- Checked (three runs on one save directory): New Game creates `save:\checkpoint.sav` in
  package `65535_65535_33568_52744_65535_65535` and backs it up; the next run's main menu offers
  Load Game, which enumerates the package, opens it read-only (no backup) and loads into the
  level; New Game over an existing save backs it up before deleting it.
## /mods/ loose-file override (milestone 4)

- `runtime/kernel/vfs.cpp`: a file at `<mods dir>\<path>` replaces the disc file `<path>` for
  `d:\`, `game:\` and `\Device\Cdrom0\` paths (logged once per file). The mods directory is
  `mods\` next to the executable if it exists, or `--mods-dir dir`.
- Only files the title opens through the file system can be replaced: the two `.Arch00`
  archives, the `.wmv` movies and the loose config files. Assets inside the archives need a
  hook in the title's archive reader (not done). Directory listings still show the disc.
- Checked: with `StartupAssets\SEGALOGO.wmv` in a mods directory (a copy of wblogo.wmv),
  `game:\StartupAssets\segalogo.wmv` opens the mod file and plays as wblogo does.
## Stability: first level (milestone 5, first pass)

- Played with real key presses (Win32 `keybd_event` into the window, scratch script): title,
  New Game, the intro cutscene skipped with A (Space), then walking (W), turning (stick keys)
  and searching (E) in the first level for about two minutes. 170 s in total, at 30-33 fps.
  No crash, no hang, the HUD (health bar) is drawn, and a checkpoint is saved on entry.
- Recurring warnings in that run, none of them new: NtClose of 0xFFFFFFFF (the title closes
  failed opens; the kernel answers STATUS_INVALID_HANDLE as the real one does), XamEnumerate
  on the never-created achievement enumerator (XamUserCreateAchievementEnumerator is still a
  logged stub), and the XMsg/XamSession stubs (Live).
- Not yet covered: a full playthrough of the level (needs a person at the controls), sound
  effects and music (XMA, see above), and the intro movies' early end.
- Test-script note: arrow keys sent with `keybd_event` without KEYEVENTF_EXTENDEDKEY arrive as
  keypad keys, so the d-pad binding does not see them; WASD does.