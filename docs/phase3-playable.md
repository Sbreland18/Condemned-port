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
  buttons, plus MouseSensitivity, InvertY and MouseAim (direct or stick). Unknown names are logged and skipped. Checked by
  rebinding Start to Backspace: Enter no longer opens the menu, Backspace does.
- Default keys: WASD left stick (Left Ctrl walks at half deflection), mouse right stick, left /
  right mouse button right / left trigger, Space A, C B, E X, R Y, Q LB, F RB, Left Shift LS,
  V RS, Esc or Enter START, Tab BACK, arrow keys d-pad. Clicking the window captures the mouse
  (relative mode); F10 or losing focus releases it.
- Mouse aim is direct by default (`MouseAim = direct`): each mouse count turns the view by
  0.066 degrees times MouseSensitivity, with no dead zone, smoothing or acceleration.
  `patches/mouse_aim.cpp` hooks the player look update sub_8295A730 and, only while it runs,
  adds the mouse motion since the last update to the "Yaw" (12) and "Pitch" (11) commands it
  reads through sub_8292D758. Those are the title's unscaled per-frame turn in radians (a
  constant 0.01 gave exactly 0.01 in the player's yaw delta); nothing binds them on the
  console, so they read 0. Positive Pitch looks down, so the hook flips the provider's sign.
  Checked in the first level: 250 counts right turned the view right about 16 degrees, mouse
  up looked up, mouse down looked down. The gamepad stick keeps its own curve alongside.
- `MouseAim = stick` falls back to the earlier stick emulation: the mouse drives the right
  stick by its smoothed velocity (full deflection at 1500 counts/s).
- XamInputGetKeystrokeEx: key down / up / repeat (400 ms, then every 100 ms) for buttons,
  triggers and thumb directions (VK_PAD_*), after any `--press` script keystrokes.
- XamInputGetCapabilities: a wired gamepad with every control (Xenia's values).
- Gyro aim (`GyroAim = on`, `GyroSensitivity`, bindings.ini): a gamepad with a gyroscope
  (DualSense, DualShock 4, Switch Pro, Steam Deck) has its gyro sensor enabled through SDL3,
  and each sample's turn rate times the sample interval adds to the same direct look path as
  the mouse (patches/mouse_aim.cpp), one degree of camera per degree of controller at
  sensitivity 1. Axes per SDL_sensor.h (data[1] > 0 turns left, data[0] > 0 tilts the far end
  up); rates under 0.5 degrees/s are treated as rest, InvertY applies, focus loss drops
  pending motion. Works alongside the sticks and the mouse.
- DualSense adaptive triggers (`AdaptiveTriggers = on`): both triggers get constant
  resistance while the game has focus and switch to resistance with vibration while the title
  rumbles the controller; cleared on focus loss and on exit (the controller keeps an effect
  otherwise). Sent with SDL_SendGamepadEffect in SDL's DS5EffectsState_t layout
  (src/joystick/hidapi/SDL_hidapi_ps5.c), using the effect presets of SDL's
  test/testcontroller.c.
- Haptics: the title's vibration requests (XamInputSetState, left and right motors) go to
  SDL_RumbleGamepad, which on a DualSense drives its haptic actuators (SDL's rumble emulation).
- Untested on hardware: no controller was attached to this machine; the build is clean and
  keyboard and mouse play is unchanged (mouse turn checked in the first level, ctest 4/4).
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
  to the device layout (or the spatial backend, part 3 below). About 6 frames (32 ms) are kept queued. `--mute` keeps the output running
  at volume 0 (the ctest windowed runs use it). The headless runner has no output: the client
  thread paces itself at 187.5 callbacks a second and the frames are dropped (logged).
- Checked: the callback runs at ~190/s, and the first non-silent frame arrives as wblogo.wmv
  starts (1.8 s). The movie soundtracks are WMA (format 0x161/0x162), decoded by the title.
- Intro movies (fixed): they used to end after ~0.9 s / 0.25 s / ~0 s. The title's WMV9
  (WMV3, 1280x720, main profile) decoder raised internal error 4 in sub_8288D9C0 (per-macroblock
  decode) when its bit reader at decoder+80 overran its input, and the player's decode thread
  (vtable slot 136, 0x82752BC0) then stopped the movie on E_UNEXPECTED from sub_82743D40.
- Root cause: the recompiled CRT memset (0x825CD5A0) was cut short. XenonAnalyse ended it at the
  first `bdzlr` of its byte tail (0x825CD62C), so the stores at 0x825CD630 (`stb r4,1(r6)`) and
  0x825CD638 (`stb r4,2(r6)`) were never translated (memmove starts at 0x825CD640). memset(p,0,6)
  on the per-macroblock coded-block flags left p[5] stale, so a skipped macroblock after a coded
  one still had its last chroma block marked coded: the decoder read residual bits that were not
  there and ran out of bits. Fixed in `tools/config.toml` (`functions` entry: 0x825CD5A0, size
  0xA0), no hand edits to `/recomp/`.
- Found with `tools/vc1ref/` (debug-only, never linked into the game, see its README): FFmpeg's
  WMV3 decoder built from the FFmpeg submodule with a probe that logs every macroblock's bit
  position. Against a temporary hook in the game's MB loop, segalogo frame 32 matched
  macroblock by macroblock until the first skipped MB after a coded one.
- Checked: all three movies now play to their natural end (normal end status 0x00500004 from
  sub_82749B50); AttractVideo.wmv opens ~44 s after boot. A 32 s macroblock trace
  showed no decode errors.
- Thread suspend/resume (fixed with it): the movie player's four threads (sub_82752958) set an
  idle event, check a stop flag and NtSuspendThread themselves; at shutdown the player sets the
  flag, NtResumeThread's them and waits for them to exit. On the host the resume can land in
  the gap before the self-suspend, and one run in six hung there. Self-suspends now wait on the
  kernel's dispatch lock (no host SuspendThread), and a resume of a running thread is kept and
  makes its next self-suspend return at once. Checked: 6/6 headless runs to AttractVideo.
- ctest timings follow the longer front end: `boot_reaches_front_end` has a 90 s timeout and
  `title_screen_renders` checks swap 1000 (~34 s) instead of 300.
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
## Audio: spatial output, dynamic range, focus mute (milestone 2, part 3)

- `audio.ini` next to the executable (written with the defaults on first run;
  `runtime/audio/audio_settings.cpp`): `Output = auto | spatial | xaudio2`,
  `DynamicRange = home_theater | headphones | night`, `MuteOnFocusLoss = on | off`, `Volume`.
- `runtime/audio/host_audio.cpp` is the sink the render driver sees. Each 256-sample frame goes
  through the dynamic-range preset and the master gain, then to the backend.
- Spatial backend (`runtime/audio/spatial_output.cpp`): an `ISpatialAudioClient` stream on the
  default render device with six static objects (FrontLeft, FrontRight, FrontCenter,
  LowFrequency, BackLeft, BackRight), mono float 48 kHz, category GameEffects, event-driven
  on its own MTA thread from a 32-frame sample ring. The renderer turned on for the device
  (Windows Sonic for Headphones, Dolby Atmos, DTS:X) places those speakers in 3D. If the stream
  is invalidated (device or format change) it is reopened twice a second.
  - Why a static bed and not per-emitter objects: the title positions and mixes its 3D sounds
    to 5.1 in guest code (its XAudio engine) before the render driver hands the frame over, so
    no emitter positions reach the host. Per-emitter objects would need hooks in that engine.
  - `auto` uses it only when a spatial format is on (`GetMaxDynamicObjectCount() > 0`), else
    XAudio2 (unchanged). `spatial` uses it whenever the client activates (Windows then renders
    the bed as plain surround/stereo) and falls back to XAudio2 if it cannot.
- Dynamic-range presets (`runtime/audio/dynamic_range.cpp`), a peak compressor linked across
  the six channels plus make-up gain and a 0.98 ceiling (values are this port's choice):
  home_theater = untouched; headphones = 2:1 above -20 dBFS, +4 dB, 10/200 ms; night = 4:1
  above -30 dBFS, +10 dB, 5/300 ms, LFE at half level. Unit test `audio_dynamic_range`.
- Master gain = `Volume`, x0 with `--mute`, x0 while the window is unfocused with
  `MuteOnFocusLoss = on` (SDL focus events). Gain changes ramp over one frame (5.3 ms). The
  title keeps running and its audio clock keeps advancing while muted.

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
- Directory listings still show the disc.
- Checked: with `StartupAssets\SEGALOGO.wmv` in a mods directory (a copy of wblogo.wmv),
  `game:\StartupAssets\segalogo.wmv` opens the mod file and plays as wblogo does.

### Files inside the archives (Phase 3, archive-reader hook)

- Archive format, read from the loader sub_8225A008 (version check `cmplwi r9,3`) and checked
  against Layer0.Arch00 with a scratch parser. Big-endian: magic `LTAR` (bytes `RATL`),
  version 3, string-table size, folder count, file count, three u32, a 16-byte id; the string
  table; 32-byte file entries {name offset, u64 data offset, u64 stored size, u64 size, u32
  compressed}; 16-byte folder entries {name offset, first subfolder, next folder, file
  count}. Folder names are full paths (`database_string\English`), file names are leaves.
  Compressed data is one zlib stream per file (1317 of the 1318 files in Layer0).
- The file manager (sub_822088D8) asks each source in turn: archive sources through
  sub_8225A3B0(archive, path), directory sources through sub_82259168, which opens
  `<dir>\<path>` with the title's loose-file stream sub_8225BC20. Both return the same
  stream interface.
- `patches/mods_archive.cpp` hooks sub_8225A3B0: if `<mods dir>\<path>` exists it returns
  sub_8225BC20("d:\<path>"), the stream a directory source would give, and the VFS resolves it
  to the mod file. Otherwise the archive is searched as before. Mod files are plain
  (uncompressed) files, at the same path they have inside the archive, for example
  `mods\database_string\English\DARK.Strdb00p`. A mod file wins over every archive, and a
  path in no archive is found too. Each replaced file is logged once (`[PATCH]`).
- Checked: with `global\ui\XUI\assets.xzp` (the XUI package, unpacked from Layer0 with zlib)
  edited so "Continue Game" reads "MOD Loaded!!!", the main menu shows the edited line, and
  the log shows the hook returning the loose-file stream. With an unpacked, edited
  `database_string\English\DARK.Strdb00p` in place as well, a 450 s play-through ran on the
  mod files with no crash (31.8 fps). Mod files made from game data stay outside the
  repository (the test used a folder under `build\`).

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
  effects and music (XMA, see above).
- Correction (later pass): that run did not actually move or turn the player; the level ignored
  all stick and button input. The title's bind manager (0x8320A488, value reader sub_8292D758)
  had no bindings: sub_829802F0 rebuilds them from the profile's list (device "Pad0" plus an
  object name such as "Left Stick X") and looks each object up by name, and every name was
  empty. The names go through RtlMultiByteToUnicodeN, which was still a logged stub returning
  success without writing anything. Fixed in `runtime/kernel/kernel_strings.cpp` with
  RtlMultiByteToUnicodeN / RtlUnicodeToMultiByteN (Latin-1, as Xenia) and the printf family
  (sprintf, _snprintf, vsprintf, _vsnprintf, swprintf, _snwprintf, vswprintf, _vscwprintf),
  which were stubs too: register varargs r3-r10 then r1+0x54, a va_list as 8-byte slots, and
  Xenia's return and termination rules. Checked: after New Game, W walks forward and the
  mouse (right stick) turns the view in the first level.
- Test-script note: arrow keys sent with `keybd_event` without KEYEVENTF_EXTENDEDKEY arrive as
  keypad keys, so the d-pad binding does not see them; WASD does.
## Stub audit (milestone 5, second pass)

Two bugs so far came from logged stubs that returned success without filling their outputs
(directory listing, string conversion). Every stub the title reaches between boot and the
first level (32 of the 208 left, from the stub log of a run to gameplay) was checked at its
call site and replaced, following Xenia's behaviour and values:

- `runtime/kernel/kernel_rtl.cpp`: RtlNtStatusToDosError (Xenia's table for the statuses
  that matter; before, every failure such as 0xC0000034 file-not-found read back as
  ERROR_SUCCESS through the title's SetLastError helper), RtlTimeToTimeFields /
  RtlTimeFieldsToTime (the title copied uninitialised stack as the date), RtlFillMemoryUlong
  (it fills its scaler command buffer with NOPs this way), RtlCompareMemory(Ulong),
  ExGetXConfigSetting (Xenia's settings table; failures for unknown settings),
  XexCheckExecutablePrivilege (the XEX system flags, 0 for this title), and documented no-ops
  for KeEnableFpuExceptions and KiApcNormalRoutineNop.
- `runtime/kernel/kernel_core.cpp`: MmQueryAddressProtect, with physical allocations keeping
  their cache flags (a copy routine picks its cached path from it).
- `runtime/kernel/kernel_video_info.cpp`: VdQueryVideoMode, VdGetCurrentDisplayInformation,
  VdGetCurrentDisplayGamma, VdGetSystemCommandBuffer and VdQueryVideoFlags for 1280x720 60 Hz
  widescreen (the D3D device copied display width and height from uninitialised stack);
  VdPersistDisplay reports nothing persisted; scaler, EDRAM and display-mode calls are
  documented no-ops.
- `runtime/kernel/kernel_xam_misc.cpp`: XGetLanguage (English), XGetVideoMode,
  XamGetExecutionId (a pointer to the XEX execution info; the old stub left the pointer as
  stack contents, which the title dereferenced), XNotifyGetNext / XamNotifyCreateListener (no
  notifications), XMsgStartIORequest(Ex) / XMsgInProcessCall with Xenia's XGI (0xFB) and XMP
  (0xFA) message handlers and failures for the rest, XamSessionCreateHandle /
  XamSessionRefObjByHandle (Xenia's placeholders), XamUserCreateAchievementEnumerator (an
  empty enumerator), NetDll_WSAStartup (filled WSADATA).
- Checked: a run from boot to the first level hits no stub at all; the intro, menus and the
  level render as before; ctest 4/4. Two XGI messages the title sends once after this
  (0xB0013, 0xB0025) fail as they do in Xenia, logged.

Second batch: the 170 stubs the title has not reached. Each import's call sites were listed
(`bl` to its thunk, with the instructions that follow) to see how the result is used:

- Implemented (29): ExAllocatePool(WithTag) / ExFreePool and XamAlloc / XamFree on the guest
  heap, NtQueryVirtualMemory, RtlInitUnicodeString / RtlUnicodeStringToAnsiString /
  RtlFreeAnsiString, XeCryptSha and XeCryptShaInit/Update/Final (SHA-1, checked against the
  FIPS test vectors), XeCryptRc4Key/Ecb (the title's RC4 state is 258 bytes), XeCryptRandom,
  XNetRandom, XNetStartup / XNetCleanup / XNetGetEthernetLinkStatus / XNetGetTitleXnAddr
  (Xenia's values: no link), WSAGetLastError (WSAENETDOWN), inet_addr, documented no-ops for
  KeLockL2 / KeUnlockL2 / MmSetAddressProtect, and exits for XamLoaderTerminateTitle,
  XamLoaderLaunchTitle and XamShowDirtyDiscErrorUI (the title is leaving).
- Failing (107, `kStubResults` in `runtime/kernel/imports.cpp`, still logged): system UI
  (X_ERROR_FUNCTION_FAILED, so no overlapped is left pending), enumerators, tiles, content
  install, I/O completion ports, APCs, module loading (STATUS_NOT_IMPLEMENTED / NOT_FOUND),
  Winsock (SOCKET_ERROR), XNet address and QoS calls (WSAENETDOWN) and the system-side Xnp*
  calls. The callers test these results.
- Left returning 0 (34): calls where 0 already is the failure or "none" answer (BOOL and
  event Winsock calls, RSA crypt and signature checks, RtlImageXexHeaderField "absent",
  release calls without outputs), the exception and debugger calls (RtlRaiseException,
  RtlUnwind, __C_specific_handler, DbgBreakPoint), and six with outputs that remain gaps:
  XeCryptAesKey/Ecb, XeCryptBnQw_SwapDwQwLeBe, XeCryptRotSumSha (signature code reached only
  after the RSA calls above, which fail), RtlCaptureContext and XAudioQueryDriverPerformance.
  Also unclear and untouched: `Refresh`, VdSet/QuerySystemCommandBuffer,
  XNetGetConnectStatus, XNetGetDebugXnAddr, XNetGetBroadcastVersionStatus.
- Checked: boot to the first level hits no stub, ctest 4/4.
