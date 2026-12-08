#pragma once
// Runtime options of the PC port (CLAUDE.md §7: modern enhancements behind config flags), read
// from graphics.ini next to the executable (written with the defaults when missing). Patches
// (/patches) and the windowed runner read them through Port::Config::Get(); the headless
// runner and ctest keep the defaults.

#include <string>

namespace Port
{
    struct Config
    {
        // Frame rate (patches/frame_rate.cpp). unlock_fps: the title presents every frame as
        // soon as it is drawn (presentation interval 0) and its own 45 fps cap (MaxFPS in
        // autoexec.cfg) is replaced by fps_limit. fps_limit: 0 = no cap.
        bool unlock_fps = true;
        float fps_limit = 0.0f;
        // Host swap chain: wait for the display's vertical blank. Off presents immediately
        // (with tearing where the display allows it, e.g. VRR / G-Sync / FreeSync).
        bool vsync = true;
        // Aspect ratio of the game's back buffer (patches/widescreen.cpp): 0 = the desktop
        // display's. Wider than 16:9 widens the picture (Hor+: the same height, more to the
        // sides); 16:9 and narrower keep the Xbox 360's 1280x720.
        float aspect = 0.0f;
        // Derived at startup by ResolveRenderSize: the back buffer the title creates and the
        // host's logical render target (1280 x 720 unless widened).
        unsigned render_width = 1280, render_height = 720;

        static const Config& Get();
    };

    // Defaults, then `path` over them; writes the defaults if `path` does not exist. Problems
    // are logged and the line skipped. Call once, before the title starts.
    void LoadConfig(const std::string& path);

    // Back-buffer width for `aspect` (or, when it is 0, for display_width : display_height),
    // rounded to a multiple of 32 pixels: from 1280 (16:9) to 2560 (32:9). Call after
    // LoadConfig and before the title starts; the headless runner keeps 1280.
    void ResolveRenderSize(int display_width, int display_height);
}
