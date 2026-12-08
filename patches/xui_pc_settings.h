#pragma once
// The PC Settings page in the game's Options (patches/xui_pc_settings.cpp).

#include <cstdint>
#include <string>

struct PPCContext;

// Called by the XuiSceneCreate hook (patches/xui_center.cpp) for every scene, after the scene
// exists: `scene` is the handle XuiSceneCreate returned, `ctx` the caller's context (its stack
// pointer is used for scratch space below the caller's frame).
void XuiPcSettingsSceneCreated(const std::string& file, uint32_t scene, PPCContext& ctx, uint8_t* base);
