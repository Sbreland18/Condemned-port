#pragma once
// Photo Mode (graphics.ini PhotoMode, PC Settings > Graphics; docs/phase5-rt.md "Photo Mode"):
// F9 (or a gamepad's Back + right stick click) freezes the game world and hands the camera to
// a free camera, with field of view, depth of field and HUD controls.
//
// Threads:
//   host main thread  RequestToggle, Steer (runtime/input/host_input.cpp)
//   guest threads     ResolveCamera (patches/photo_mode.cpp, the title's camera setup),
//                     HideHud / HideWeapon (patches/post_fx.cpp)
//   GPU thread        DepthOfField (runtime/gpu/command_processor_draw.cpp)
// Everything is behind one mutex, apart from the Active flag.

#include <cstdint>

namespace Port::Photo
{
    // Host main thread: enter or leave (only if Config::photo_mode, and not in a menu; logged).
    void RequestToggle();
    // Entered: the world is frozen and the free camera is in use (or is about to be).
    bool Active();

    // One host input update while Active: the free camera's controls.
    struct Controls
    {
        float move[3] = {};     // camera-local: x right, y up, z forward; -1..1 each
        float turn[2] = {};     // degrees this update: yaw (+ right), pitch (+ up)
        float roll = 0;         // -1..1 (+: clockwise)
        float zoom = 0;         // field-of-view steps (+ narrower)
        float speed = 1;        // move speed multiplier (fast / slow keys)
        bool reset = false;     // back to the player's view
        bool toggle_hud = false;
        bool toggle_dof = false;
        float dof_strength = 0; // steps (+ stronger)
    };
    void Steer(const Controls& controls, float seconds);

    // Guest: the title's camera setup is about to build a view from eye (world position) and
    // q (the camera-to-world rotation, x y z w). main: it is the frame's main view. Returns
    // true and replaces eye and q (and scales the projection's tangents by *fov_scale) when the
    // free camera takes this view. On entering, the first main view is the starting pose.
    bool ResolveCamera(bool main, float eye[3], float q[4], float* fov_scale);

    // Guest: the HUD (DrawInterface) and the first-person arms (DrawWeapon) are hidden.
    bool HideHud();
    bool HideWeapon();

    // GPU thread: depth of field for this frame. False when off; else the focus is at the
    // screen centre and strength is the blur at infinity, in pixels at 1080 lines.
    bool DepthOfField(float& strength);
}
