#pragma once
// Keyboard and mouse bindings for user 0 (host_input.cpp), read from a text file the player can
// edit (bindings.ini next to the executable, written with the defaults when missing).

#include <cstdint>
#include <string>
#include <vector>

enum class Control : uint8_t
{
    A, B, X, Y, LeftShoulder, RightShoulder, LeftThumb, RightThumb, Start, Back,
    DpadUp, DpadDown, DpadLeft, DpadRight, LeftTrigger, RightTrigger,
    MoveForward, MoveBack, MoveLeft, MoveRight, Walk, LookUp, LookDown, LookLeft, LookRight,
    Count
};

struct Binding
{
    Control control;
    bool mouse;    // code is an SDL mouse button (1 left, 2 middle, 3 right, 4 X1, 5 X2)
    uint32_t code; // otherwise an SDL_Scancode
};

struct Bindings
{
    std::vector<Binding> list;
    float mouse_sensitivity = 1.0f; // full right stick at 1500 / sensitivity mouse counts per second
    bool invert_y = false;
};

// The defaults, then `path` applied over them (a control named in the file replaces its
// default inputs). Writes the default file if `path` does not exist. Problems are logged and
// the line is skipped.
Bindings LoadBindings(const std::string& path);
