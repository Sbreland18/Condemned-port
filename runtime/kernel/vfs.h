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
    // Loose-file mods (CLAUDE.md /mods/): a file at <mods dir>\<path> replaces the disc file
    // <path> (d:\, game:\ and \Device\Cdrom0\ paths) when the title opens it: the .Arch00
    // archives, the .wmv movies, loose config files. Files inside the archives are replaced the
    // same way by the archive-reader hook (patches/mods_archive.cpp), with <path> the file's
    // path inside the archive. Directory listings still show the disc. Empty path: no mods.
    void SetModsDirectory(const std::filesystem::path& dir);
    // True if the mods directory has a regular file at `relative` ('/' or '' separators).
    bool HasModFile(const std::string& relative);
    // The mods directory (empty: no mods). Set before the title starts.
    std::filesystem::path ModsDirectory();
    void SetSaveDirectory(const std::filesystem::path& dir);
    // %LOCALAPPDATA%\CondemnedPort\save (or .\save if LOCALAPPDATA is not set).
    std::filesystem::path DefaultSaveDirectory();
    // The save directory in use (the default once anything asked for it), created on demand.
    std::filesystem::path SaveDirectory();

    // Content packages (xam content, kernel_xam_content.cpp): "root:\..." -> host directory,
    // writable. `root` is the name without the colon, case-insensitive. False if `root` is
    // already mounted.
    bool MountContent(const std::string& root, const std::filesystem::path& host);
    bool UnmountContent(const std::string& root);

    // Translate a guest path to a host path. Returns false (and logs) for devices that are
    // not mapped; `host` is left empty then. `writable` reports whether the mount is writable.
    bool Resolve(const std::string& guest_path, std::filesystem::path& host, bool* writable = nullptr);
}
