# patches

Game-specific fixes applied at recompile time (XenonRecomp mid-asm hooks / function overrides) or at runtime. Keep them small and documented.

Patches are built into the `CondemnedPatches` object library (`runtime/CMakeLists.txt`); each
overrides a recompiled function with a strong `PPC_FUNC(sub_X)` that calls `__imp__sub_X`.

- `mouse_aim.cpp`: direct 1:1 mouse aim through the player look update (sub_8295A730), see
  `docs/phase3-playable.md`, Milestone 1.
