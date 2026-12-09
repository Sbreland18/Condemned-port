# patches

Game-specific fixes applied at recompile time (XenonRecomp mid-asm hooks / function overrides) or at runtime. Keep them small and documented.

Patches are built into the `CondemnedPatches` object library (`runtime/CMakeLists.txt`); each
overrides a recompiled function with a strong `PPC_FUNC(sub_X)` that calls `__imp__sub_X`.

- `mouse_aim.cpp`: direct 1:1 mouse aim through the player look update (sub_8295A730), see
  `docs/phase3-playable.md`, Milestone 1.
- `mods_archive.cpp`: `/mods/` override for files inside the `.Arch00` archives, through the
  archive source's open (sub_8225A3B0), see `docs/phase3-playable.md`, /mods/.
- `frame_rate.cpp`: unlocked frame rate through the frame limiter (sub_8217B530) and the
  swap-interval interrupt (sub_826CA318), behind `graphics.ini`, see `docs/phase4-modern.md`.
- `focus_pause.cpp`: the title's QueryPerformanceCounter (sub_826BBCB0) with paused time
  left out, for PauseOnFocusLoss (runtime/kernel/game_pause.h).
- `post_fx.cpp`: effect toggles (head bob, camera kick, blur when hit, bloom, letterbox) through
  the engine's console-variable lookup and reads (sub_821ADFE8, sub_821870B0, sub_821ED658,
  sub_82186D48), behind `graphics.ini` and PC Settings > Effects, see `docs/phase4-modern.md`.
- `photo_mode.cpp`: Photo Mode's free camera through the title's view setup (sub_8229E9A8),
  and its HUD hide (the HUD scene's XUI opacity), behind `PhotoMode` in `graphics.ini`, see
  `docs/phase5-rt.md`, Photo Mode.
- `scene_camera.cpp`: the main scene camera of each frame (world-to-clip matrix, projection, eye)
  from the engine's per-object shader parameter setup (sub_822AB060), handed to the renderer
  for the depth / normals / motion vectors export, see `docs/phase4-modern.md`, scene buffers.
- `widescreen.cpp`: Hor+ back buffer through the renderer's device creation (sub_8227D2A8),
  behind `AspectRatio` in `graphics.ini`, see `docs/phase4-modern.md`, Milestone 2.
- `xui_center.cpp`: centres the XUI menu scenes (authored 1280 wide) in a wider frame, through
  XuiSceneCreate (sub_82C92B40), see `docs/phase4-modern.md`, Milestone 2, menus and title cards.
- `xui_menu_input.cpp`: tracks whether a menu scene has the focus, so Escape (bindings.ini
  `MenuBack`) goes back a screen in menus and still opens the pause menu in the game.
- `xui_pc_settings.cpp`: the PC Settings page in Options (main and pause menus) and its Effects
  page: fills their rows
  from `graphics.ini`, applies and saves what the player picks, through XuiSendMessage
  (sub_82C86090); the page itself is built into the mods folder by `tools/xui_mod.py`, see
  `docs/phase4-modern.md`, Native PC Settings menu.
- `xui_schema_dump.cpp`: development option `--dump-xui-schema NAMES@OUT`; writes the XUI class
  property tables that `tools/xui_mod.py` needs, see `docs/phase4-modern.md`, Native PC Settings menu.
