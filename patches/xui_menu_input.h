#pragma once
// Which kind of XUI scene has the focus: a menu (Escape goes back a screen) or not (gameplay
// HUD, logos, attract mode, loading screens). patches/xui_menu_input.cpp.

#include <cstdint>
#include <string>

// From the XuiSceneCreate hook (patches/xui_center.cpp): a new scene and its file name.
void XuiMenuSceneCreated(const std::string& file, uint32_t scene);
// From the XuiSendMessage hook (patches/xui_pc_settings.cpp), for every message.
void XuiMenuMessage(uint32_t handle, uint32_t message);
