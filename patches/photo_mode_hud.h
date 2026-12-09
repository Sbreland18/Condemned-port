#pragma once
// Photo Mode's HUD helpers (defined in patches/photo_mode.cpp; runtime/kernel/photo_mode.h).

#include <ppc_recomp_shared.h>

#include <cstdint>

// From the XuiSceneCreate hook (patches/xui_center.cpp): the HUD scene (HUDScene*.xur) was
// created with this handle.
void PhotoModeHudScene(uint32_t scene);
// Once a main-loop iteration, on the title's main thread between frames (the frame limiter
// hook, patches/frame_rate.cpp): shows or hides the HUD scene as Photo Mode asks.
void PhotoModeFrame(PPCContext& ctx, uint8_t* base);
