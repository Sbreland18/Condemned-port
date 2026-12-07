#include "vfs.h"
#include "log.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <set>

namespace
{
    std::filesystem::path g_game_dir = "source/extracted";
    std::filesystem::path g_save_dir;

    std::string Lower(std::string s)
    {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        return s;
    }

    struct Mount
    {
        const char* prefix; // lower-case, no trailing separator
        bool writable;
    };
    // Longest prefixes first: d:\save must win over d:.
    const Mount kMounts[] = {
        {"d:\\save", true},
        {"d:", false},
        {"game:", false},
        {"\\device\\cdrom0", false},
    };

    // Strip `n` prefix characters and leading separators; refuse '..'.
    bool Remainder(const std::string& path, size_t n, const std::string& guest_path, std::string& rest)
    {
        rest = path.substr(n);
        while (!rest.empty() && rest.front() == '\\')
            rest.erase(rest.begin());
        for (const auto& part : std::filesystem::path(rest))
        {
            if (part == "..")
            {
                LOG_KERNEL(WARN, "VFS: refusing path with '..': %s", guest_path.c_str());
                return false;
            }
        }
        return true;
    }
}

namespace Vfs
{
    void SetGameDirectory(const std::filesystem::path& dir)
    {
        g_game_dir = dir;
        LOG_KERNEL(INFO, "VFS: d:\\ and game:\\ -> %s (read-only)", std::filesystem::absolute(dir).string().c_str());
    }

    void SetSaveDirectory(const std::filesystem::path& dir)
    {
        g_save_dir = dir;
        LOG_KERNEL(INFO, "VFS: d:\\Save -> %s (writable)", std::filesystem::absolute(dir).string().c_str());
    }

    std::filesystem::path DefaultSaveDirectory()
    {
        char* appdata = nullptr;
        size_t len = 0;
        std::filesystem::path root = ".";
        if (_dupenv_s(&appdata, &len, "LOCALAPPDATA") == 0 && appdata != nullptr)
        {
            root = appdata;
            free(appdata);
        }
        return root / "CondemnedPort" / "save";
    }

    bool Resolve(const std::string& guest_path, std::filesystem::path& host, bool* writable)
    {
        host.clear();
        if (writable != nullptr)
            *writable = false;
        std::string p = guest_path;
        std::replace(p.begin(), p.end(), '/', '\\');
        const std::string lower = Lower(p);

        for (const Mount& m : kMounts)
        {
            const size_t n = strlen(m.prefix);
            if (lower.compare(0, n, m.prefix) != 0 || (lower.size() > n && lower[n] != '\\'))
                continue;
            std::string rest;
            if (!Remainder(p, n, guest_path, rest))
                return false;
            if (m.writable)
            {
                if (g_save_dir.empty())
                    SetSaveDirectory(DefaultSaveDirectory());
                std::error_code ec;
                std::filesystem::create_directories(g_save_dir, ec);
                host = rest.empty() ? g_save_dir : g_save_dir / rest;
            }
            else
            {
                host = rest.empty() ? g_game_dir : g_game_dir / rest;
            }
            if (writable != nullptr)
                *writable = m.writable;
            return true;
        }

        static std::mutex mutex;
        static std::set<std::string> reported;
        std::lock_guard lock(mutex);
        const std::string device = lower.substr(0, lower.find('\\'));
        if (reported.insert(device).second)
            LOG_KERNEL(WARN, "VFS: device not mapped: \"%s\" (first path: %s)", device.c_str(), guest_path.c_str());
        return false;
    }
}
