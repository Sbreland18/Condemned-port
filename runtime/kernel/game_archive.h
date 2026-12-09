#pragma once
// Host-side reader for the title's .Arch00 archives (Layer0.Arch00, Layer1.Arch00), for work
// the port does ahead of the title, such as building shaders at launch (gpu/shader_prebuild.h).
// The title reads them with its own code.
//
// Layout (big-endian; the same as tools/xui_mod.py read_archive_file, checked against the
// title's files):
//   header, 48 bytes: "RATL", version 3, string table size, folder count, file count, then
//     bytes not used here
//   string table: NUL-terminated names, addressed by offset
//   files, 32 bytes each: name offset (u32), data offset (u64), stored size (u64), size (u64),
//     compressed (u32: zlib stream when non-zero)
//   folders, 16 bytes each: name offset (u32), two words not used here, file count (u32); the
//     files are listed folder by folder in this order
// A file's path is "<folder>\<name>" ("<name>" in the root folder).

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace GameArchive
{
    struct Entry
    {
        std::string path; // inside the archive, backslashes
        uint64_t offset = 0, stored = 0, size = 0;
        bool compressed = false;
    };

    // The files of `archive`; false (logged) if it cannot be read or is not an archive.
    bool List(const std::filesystem::path& archive, std::vector<Entry>& out);
    // The bytes of one listed file, inflated; false (logged) on a read or inflate error.
    bool Read(const std::filesystem::path& archive, const Entry& entry, std::vector<uint8_t>& out);
}
