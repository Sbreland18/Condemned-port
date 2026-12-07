#pragma once
// Minimal virtual file system (CLAUDE.md §5.2): maps Xbox 360 device paths to host
// directories.
//   d:\Save\...                              -> <save dir>\...   (writable)
//   d:\..., game:\..., \Device\Cdrom0\...    -> <game dir>\...   (read-only disc)
// The save directory lives outside the repository (default %LOCALAPPDATA%\CondemnedPort\save)
// so nothing the game writes can end up next to the extracted disc or in git.
// Lookup is case-insensitive (Windows host file system). Unknown devices are refused.

#include <cstdint>
#include <filesystem>
#include <string>

namespace Vfs
{
    // Directory that holds the extracted disc (default.xex, *.Arch00, ...).
    void SetGameDirectory(const std::filesystem::path& dir);
    // Writable directory for d:\Save (created on demand).
    void SetSaveDirectory(const std::filesystem::path& dir);
    // %LOCALAPPDATA%\CondemnedPort\save (or .\save if LOCALAPPDATA is not set).
    std::filesystem::path DefaultSaveDirectory();

    // Translate a guest path to a host path. Returns false (and logs) for devices that are
    // not mapped; `host` is left empty then. `writable` reports whether the mount is writable.
    bool Resolve(const std::string& guest_path, std::filesystem::path& host, bool* writable = nullptr);
}
