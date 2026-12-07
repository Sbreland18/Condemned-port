#pragma once
// Minimal virtual file system (CLAUDE.md §5.2): maps Xbox 360 device paths to host
// directories. Phase 1 scope: read-only disc access.
//   d:\..., game:\..., \Device\Cdrom0\...  ->  <game dir>\...
// Lookup is case-insensitive (Windows host file system). Unknown devices are refused.

#include <cstdint>
#include <filesystem>
#include <string>

namespace Vfs
{
    // Directory that holds the extracted disc (default.xex, *.Arch00, ...).
    void SetGameDirectory(const std::filesystem::path& dir);

    // Translate a guest path to a host path. Returns false (and logs) for devices that are
    // not mapped; `host` is left empty then.
    bool Resolve(const std::string& guest_path, std::filesystem::path& host);
}
