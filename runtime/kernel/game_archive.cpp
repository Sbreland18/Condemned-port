#include "game_archive.h"
#include "log.h"

#include <zlib.h>

#include <fstream>

namespace GameArchive
{
    namespace
    {
        uint32_t Be32(const uint8_t* p)
        {
            return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
        }

        uint64_t Be64(const uint8_t* p)
        {
            return (uint64_t(Be32(p)) << 32) | Be32(p + 4);
        }

        bool ReadAt(std::ifstream& in, uint64_t offset, size_t size, std::vector<uint8_t>& out)
        {
            out.resize(size);
            in.seekg(std::streamoff(offset));
            in.read(reinterpret_cast<char*>(out.data()), std::streamsize(size));
            return bool(in);
        }
    }

    bool List(const std::filesystem::path& archive, std::vector<Entry>& out)
    {
        out.clear();
        std::ifstream in(archive, std::ios::binary);
        std::vector<uint8_t> head;
        if (!in || !ReadAt(in, 0, 48, head) || Be32(head.data()) != 0x5241544C /* RATL */ || Be32(head.data() + 4) != 3)
        {
            LOG_KERNEL(WARN, "Archive %s: not readable or not an archive", archive.string().c_str());
            return false;
        }
        const uint32_t string_size = Be32(head.data() + 8), folders = Be32(head.data() + 12), files = Be32(head.data() + 16);
        std::vector<uint8_t> strings, file_table, folder_table;
        if (string_size > (64u << 20) || folders > (1u << 20) || files > (1u << 20) || !ReadAt(in, 48, string_size, strings) ||
            !ReadAt(in, 48 + uint64_t(string_size), size_t(files) * 32, file_table) ||
            !ReadAt(in, 48 + uint64_t(string_size) + uint64_t(files) * 32, size_t(folders) * 16, folder_table))
        {
            LOG_KERNEL(WARN, "Archive %s: tables could not be read", archive.string().c_str());
            return false;
        }
        auto name = [&](uint32_t offset) -> std::string {
            if (offset >= strings.size())
                return {};
            size_t end = offset;
            while (end < strings.size() && strings[end] != 0)
                end++;
            return std::string(reinterpret_cast<const char*>(strings.data()) + offset, end - offset);
        };
        uint32_t index = 0;
        for (uint32_t f = 0; f < folders; f++)
        {
            const uint8_t* fo = folder_table.data() + size_t(f) * 16;
            const std::string folder = name(Be32(fo));
            const uint32_t count = Be32(fo + 12);
            if (count > files - index)
            {
                LOG_KERNEL(WARN, "Archive %s: folder %u lists more files than the archive has", archive.string().c_str(), f);
                return false;
            }
            for (uint32_t i = 0; i < count; i++, index++)
            {
                const uint8_t* fi = file_table.data() + size_t(index) * 32;
                Entry e;
                e.path = (folder.empty() ? "" : folder + "\\") + name(Be32(fi));
                e.offset = Be64(fi + 4);
                e.stored = Be64(fi + 12);
                e.size = Be64(fi + 20);
                e.compressed = Be32(fi + 28) != 0;
                out.push_back(std::move(e));
            }
        }
        return true;
    }

    bool Read(const std::filesystem::path& archive, const Entry& entry, std::vector<uint8_t>& out)
    {
        std::ifstream in(archive, std::ios::binary);
        std::vector<uint8_t> stored;
        if (entry.stored > (256ull << 20) || entry.size > (256ull << 20) || !in || !ReadAt(in, entry.offset, size_t(entry.stored), stored))
        {
            LOG_KERNEL(WARN, "Archive %s: %s could not be read", archive.string().c_str(), entry.path.c_str());
            return false;
        }
        if (!entry.compressed)
        {
            out = std::move(stored);
            return out.size() == entry.size;
        }
        out.resize(size_t(entry.size));
        uLongf size = uLongf(out.size());
        if (uncompress(out.data(), &size, stored.data(), uLong(stored.size())) != Z_OK || size != entry.size)
        {
            LOG_KERNEL(WARN, "Archive %s: %s could not be inflated", archive.string().c_str(), entry.path.c_str());
            return false;
        }
        return true;
    }
}
