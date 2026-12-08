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

        static const Config& Get();
    };

    // Defaults, then `path` over them; writes the defaults if `path` does not exist. Problems
    // are logged and the line skipped. Call once, before the title starts.
    void LoadConfig(const std::string& path);
}
