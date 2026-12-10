// Escape goes back a screen in menus (bindings.ini MenuBack): the input layer turns the
// MenuBack keys into the B button while Port::MenuActive() is true, and leaves them to their
// other bindings (Escape: Start, which opens the pause menu) otherwise. This file decides
// when a menu is up.
//
// XUI gives the focus to a scene before one of its elements: XM_SET_FOCUS (message 12) goes
// to the scene's handle, then to the element (seen in the title for every scene change:
// frontEndMenu, the loading screen, HUDScene when a level starts, inGameMenu on pause, and
// HUDScene again on resume). So the scene that last received message 12 is the one in front.
// Each scene's kind is known from its file name when XuiSceneCreate returns: HUDScene, the
// logos, attract mode, the video player, the loading screen and the credits are not menus;
// every other scene of the title (main menu, Options and its pages, the PC Settings page, the
// pause menu, load / save, extras, the restart prompts) is.

#include "xui_menu_input.h"

#include "log.h"
#include "port_config.h"

#include <cstring>
#include <map>

namespace
{
    constexpr uint32_t kSetFocus = 12;

    // Scene handle -> menu or not, and its name for the log. Game thread only (XUI).
    std::map<uint32_t, std::pair<bool, std::string>> g_scenes;

    bool Contains(const std::string& s, const char* part)
    {
        std::string a = s, b = part;
        for (char& c : a)
            c = char(tolower(static_cast<unsigned char>(c)));
        for (char& c : b)
            c = char(tolower(static_cast<unsigned char>(c)));
        return a.find(b) != std::string::npos;
    }

    bool IsMenu(const std::string& file)
    {
        for (const char* not_menu : {"HUDScene", "Logo", "Attract", "xui_video", "LoadScreen", "EndCredits"})
            if (Contains(file, not_menu))
                return false;
        return true;
    }
}

void XuiMenuSceneCreated(const std::string& file, uint32_t scene)
{
    g_scenes[scene] = {IsMenu(file), file};
}

void XuiMenuMessage(uint32_t handle, uint32_t message)
{
    if (message != kSetFocus)
        return;
    const auto it = g_scenes.find(handle);
    if (it == g_scenes.end())
        return;
    const bool menu = it->second.first;
    if (Port::MenuActive() != menu)
        LOG_PATCH(INFO, "Menu input %s (%s has the focus)", menu ? "on: Escape goes back" : "off", it->second.second.c_str());
    Port::SetMenuActive(menu);
    // PC Settings > HDR calibration (patches/xui_pc_settings.cpp): its test marks are drawn
    // while it has the focus.
    const bool calibrating = _stricmp(it->second.second.c_str(), "frontEnd_PCHdr.xur") == 0;
    if (Port::HdrCalibrating() != calibrating)
        Port::SetHdrCalibrating(calibrating);
}
