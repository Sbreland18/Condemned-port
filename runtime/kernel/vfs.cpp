#include "vfs.h"
#include "log.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <mutex>
#include <set>

namespace
{
    std::filesystem::path g_game_dir = "source/extracted";

    std::string Lower(std::string s)
    {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        return s;
    }

    // Guest devices that name the disc. Compared lower-case, without the trailing separator.
    const char* const kDiscDevices[] = {"d:", "game:", "\\device\\cdrom0"};
}

namespace Vfs
{
    void SetGameDirectory(const std::filesystem::path& dir)
    {
        g_game_dir = dir;
        LOG_KERNEL(INFO, "VFS: d:\\ and game:\\ -> %s", std::filesystem::absolute(dir).string().c_str());
    }

    bool Resolve(const std::string& guest_path, std::filesystem::path& host)
    {
        host.clear();
        std::string p = guest_path;
        std::replace(p.begin(), p.end(), '/', '\\');
        const std::string lower = Lower(p);

        for (const char* device : kDiscDevices)
        {
            const size_t n = strlen(device);
            if (lower.compare(0, n, device) != 0 || (lower.size() > n && lower[n] != '\\'))
                continue;
            std::string rest = p.substr(n);
            while (!rest.empty() && rest.front() == '\\')
                rest.erase(rest.begin());
            // Refuse any attempt to climb out of the game directory.
            for (const auto& part : std::filesystem::path(rest))
            {
                if (part == "..")
                {
                    LOG_KERNEL(WARN, "VFS: refusing path with '..': %s", guest_path.c_str());
                    return false;
                }
            }
            host = rest.empty() ? g_game_dir : g_game_dir / rest;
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
