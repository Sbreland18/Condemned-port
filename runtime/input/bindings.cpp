#include "bindings.h"
#include "log.h"

#include <SDL3/SDL.h>

#include <cctype>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace
{
    constexpr const char* kControlNames[size_t(Control::Count)] = {
        "A", "B", "X", "Y", "LB", "RB", "LeftStickClick", "RightStickClick", "Start", "Back",
        "DpadUp", "DpadDown", "DpadLeft", "DpadRight", "LeftTrigger", "RightTrigger",
        "MoveForward", "MoveBack", "MoveLeft", "MoveRight", "Walk", "LookUp", "LookDown", "LookLeft", "LookRight", "MenuBack",
    };
    constexpr const char* kMouseButtonNames[] = {"", "Mouse Left", "Mouse Middle", "Mouse Right", "Mouse X1", "Mouse X2"};

    // The default file, also the source of the defaults.
    constexpr char kDefaultFile[] = R"(# Condemned keyboard and mouse bindings (user 0). Edit and restart the game; the mouse and
# gamepad options below are also in Options > PC Settings > Controls & Audio.
# Each line: Control = input[, input...]. Inputs are SDL key names (W, Space, Left Ctrl,
# Left Shift, Return, Escape, Up, ...) or Mouse Left / Mouse Right / Mouse Middle / Mouse X1 /
# Mouse X2. A control left empty is unbound. A gamepad works at the same time.

# Gamepad buttons
A = Space
B = C
X = E
Y = R
LB = Q
RB = F
LeftStickClick = Left Shift
RightStickClick = V
Start = Escape, Return
Back = Tab
DpadUp = Up
DpadDown = Down
DpadLeft = Left
DpadRight = Right
LeftTrigger = Mouse Right
RightTrigger = Mouse Left

# Left stick (Walk halves the deflection)
MoveForward = W
MoveBack = S
MoveLeft = A
MoveRight = D
Walk = Left Ctrl

# Right stick from keys
LookUp =
LookDown =
LookLeft =
LookRight =

# Menus: these go back a screen (as B) while a menu is up, instead of what else they are bound
# to; in the game Escape stays Start, which opens the pause menu.
MenuBack = Escape

# Mouse aim. direct: each mouse count turns the camera by 0.066 degrees times
# MouseSensitivity (no dead zone, no acceleration). stick: the mouse drives the right stick
# by its speed, full deflection at 1500 / MouseSensitivity counts per second.
MouseAim = direct
MouseSensitivity = 1.0
InvertY = false

# Gamepads with a gyroscope (DualSense, DualShock 4, Switch Pro, Steam Deck): turning the
# controller turns the camera, GyroSensitivity degrees per degree. InvertY applies too.
GyroAim = on
GyroSensitivity = 1.0
# DualSense adaptive triggers: resistance on both triggers, and a vibrating trigger while the
# game rumbles the controller.
AdaptiveTriggers = on
# Button prompts in the menus and on screen: auto (the symbols of the gamepad last used:
# PlayStation for a DualShock 4 or DualSense, Xbox for others), xbox or playstation.
ButtonPrompts = auto
)";

    std::string Trim(const std::string& s)
    {
        size_t a = 0, b = s.size();
        while (a < b && isspace(static_cast<unsigned char>(s[a])))
            a++;
        while (b > a && isspace(static_cast<unsigned char>(s[b - 1])))
            b--;
        return s.substr(a, b - a);
    }

    void Apply(std::istream& in, const char* source, Bindings& b)
    {
        bool replaced[size_t(Control::Count)] = {};
        std::string line;
        for (int number = 1; std::getline(in, line); number++)
        {
            line = Trim(line);
            if (line.empty() || line[0] == '#')
                continue;
            const size_t eq = line.find('=');
            if (eq == std::string::npos)
            {
                LOG_INPUT(WARN, "%s:%d: expected Control = input", source, number);
                continue;
            }
            const std::string name = Trim(line.substr(0, eq)), value = Trim(line.substr(eq + 1));
            if (_stricmp(name.c_str(), "MouseSensitivity") == 0)
            {
                const float s = strtof(value.c_str(), nullptr);
                if (s > 0)
                    b.mouse_sensitivity = s;
                else
                    LOG_INPUT(WARN, "%s:%d: MouseSensitivity must be above 0", source, number);
                continue;
            }
            if (_stricmp(name.c_str(), "MouseAim") == 0)
            {
                if (_stricmp(value.c_str(), "direct") == 0)
                    b.mouse_aim_direct = true;
                else if (_stricmp(value.c_str(), "stick") == 0)
                    b.mouse_aim_direct = false;
                else
                    LOG_INPUT(WARN, "%s:%d: MouseAim must be direct or stick", source, number);
                continue;
            }
            if (_stricmp(name.c_str(), "GyroSensitivity") == 0)
            {
                const float s = strtof(value.c_str(), nullptr);
                if (s > 0)
                    b.gyro_sensitivity = s;
                else
                    LOG_INPUT(WARN, "%s:%d: GyroSensitivity must be above 0", source, number);
                continue;
            }
            if (_stricmp(name.c_str(), "ButtonPrompts") == 0)
            {
                if (_stricmp(value.c_str(), "auto") == 0)
                    b.prompts = Bindings::Prompts::Auto;
                else if (_stricmp(value.c_str(), "xbox") == 0)
                    b.prompts = Bindings::Prompts::Xbox;
                else if (_stricmp(value.c_str(), "playstation") == 0)
                    b.prompts = Bindings::Prompts::PlayStation;
                else
                    LOG_INPUT(WARN, "%s:%d: ButtonPrompts must be auto, xbox or playstation", source, number);
                continue;
            }
            if (_stricmp(name.c_str(), "GyroAim") == 0 || _stricmp(name.c_str(), "AdaptiveTriggers") == 0 ||
                _stricmp(name.c_str(), "InvertY") == 0)
            {
                bool& flag = _stricmp(name.c_str(), "GyroAim") == 0            ? b.gyro_aim
                             : _stricmp(name.c_str(), "AdaptiveTriggers") == 0 ? b.adaptive_triggers
                                                                               : b.invert_y;
                if (_stricmp(value.c_str(), "on") == 0 || _stricmp(value.c_str(), "true") == 0 || value == "1")
                    flag = true;
                else if (_stricmp(value.c_str(), "off") == 0 || _stricmp(value.c_str(), "false") == 0 || value == "0")
                    flag = false;
                else
                    LOG_INPUT(WARN, "%s:%d: %s must be on or off", source, number, name.c_str());
                continue;
            }
            size_t c = 0;
            while (c < size_t(Control::Count) && _stricmp(name.c_str(), kControlNames[c]) != 0)
                c++;
            if (c == size_t(Control::Count))
            {
                LOG_INPUT(WARN, "%s:%d: unknown control \"%s\"", source, number, name.c_str());
                continue;
            }
            if (!replaced[c]) // the file's line replaces the defaults of this control
            {
                std::erase_if(b.list, [&](const Binding& x) { return size_t(x.control) == c; });
                replaced[c] = true;
            }
            std::stringstream inputs(value);
            std::string input;
            while (std::getline(inputs, input, ','))
            {
                input = Trim(input);
                if (input.empty())
                    continue;
                bool found = false;
                for (uint32_t m = 1; m < 6 && !found; m++)
                    if (_stricmp(input.c_str(), kMouseButtonNames[m]) == 0)
                        b.list.push_back({Control(c), true, m}), found = true;
                if (!found)
                {
                    const SDL_Scancode key = SDL_GetScancodeFromName(input.c_str());
                    if (key != SDL_SCANCODE_UNKNOWN)
                        b.list.push_back({Control(c), false, uint32_t(key)}), found = true;
                }
                if (!found)
                    LOG_INPUT(WARN, "%s:%d: unknown key or mouse button \"%s\"", source, number, input.c_str());
            }
        }
    }
}

Bindings LoadBindings(const std::string& path)
{
    Bindings b;
    std::istringstream defaults(kDefaultFile);
    Apply(defaults, "default bindings", b);
    std::ifstream file(path);
    if (!file)
    {
        if (std::ofstream(path) << kDefaultFile)
            LOG_INPUT(INFO, "Key bindings: wrote the defaults to %s", path.c_str());
        else
            LOG_INPUT(WARN, "Key bindings: %s could not be written; using the defaults", path.c_str());
        return b;
    }
    Apply(file, path.c_str(), b);
    LOG_INPUT(INFO, "Key bindings: %s (%zu inputs, mouse aim %s, sensitivity %.2f%s; gyro aim %s x%.2f, adaptive triggers %s, "
              "button prompts %s)",
              path.c_str(), b.list.size(), b.mouse_aim_direct ? "direct" : "stick", b.mouse_sensitivity,
              b.invert_y ? ", Y inverted" : "", b.gyro_aim ? "on" : "off", b.gyro_sensitivity,
              b.adaptive_triggers ? "on" : "off",
              b.prompts == Bindings::Prompts::Auto ? "auto" : b.prompts == Bindings::Prompts::Xbox ? "xbox" : "playstation");
    return b;
}
