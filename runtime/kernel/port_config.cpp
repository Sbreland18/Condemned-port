#include "port_config.h"

#include "log.h"

#include <cctype>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

namespace Port
{
    namespace
    {
        Config g_config;

        constexpr char kDefaultFile[] = R"(# Condemned PC port graphics and frame-rate options. Edit and restart the game.

# on: the game presents each frame as soon as it is drawn, instead of the Xbox 360's 30 fps
# (two vertical blanks per frame) and 45 fps cap. off: the original pacing.
UnlockFrameRate = on

# Frame-rate cap with UnlockFrameRate = on (0 = none).
FrameRateLimit = 0

# Wait for the display's refresh. off: present at once (tearing unless the display has VRR,
# G-Sync or FreeSync).
VSync = on
)";

        std::string Trim(const std::string& s)
        {
            size_t a = 0, b = s.size();
            while (a < b && isspace(static_cast<unsigned char>(s[a])))
                a++;
            while (b > a && isspace(static_cast<unsigned char>(s[b - 1])))
                b--;
            return s.substr(a, b - a);
        }

        bool Is(const std::string& a, const char* b)
        {
            return _stricmp(a.c_str(), b) == 0;
        }

        bool ParseBool(const std::string& value, bool& out)
        {
            if (Is(value, "on") || Is(value, "true") || value == "1")
                out = true;
            else if (Is(value, "off") || Is(value, "false") || value == "0")
                out = false;
            else
                return false;
            return true;
        }

        void Apply(std::istream& in, const char* source, Config& c)
        {
            std::string line;
            for (int number = 1; std::getline(in, line); number++)
            {
                line = Trim(line);
                if (line.empty() || line[0] == '#')
                    continue;
                const size_t eq = line.find('=');
                if (eq == std::string::npos)
                {
                    LOG_PATCH(WARN, "%s:%d: expected Name = value", source, number);
                    continue;
                }
                const std::string name = Trim(line.substr(0, eq)), value = Trim(line.substr(eq + 1));
                bool ok = true;
                if (Is(name, "UnlockFrameRate"))
                    ok = ParseBool(value, c.unlock_fps);
                else if (Is(name, "FrameRateLimit"))
                {
                    char* end = nullptr;
                    const float v = strtof(value.c_str(), &end);
                    ok = end != value.c_str() && v >= 0 && v <= 1000;
                    if (ok)
                        c.fps_limit = v;
                }
                else if (Is(name, "VSync"))
                    ok = ParseBool(value, c.vsync);
                else
                {
                    LOG_PATCH(WARN, "%s:%d: unknown setting \"%s\"", source, number, name.c_str());
                    continue;
                }
                if (!ok)
                    LOG_PATCH(WARN, "%s:%d: invalid value \"%s\" for %s", source, number, value.c_str(), name.c_str());
            }
        }
    }

    const Config& Config::Get()
    {
        return g_config;
    }

    void LoadConfig(const std::string& path)
    {
        Config c;
        std::istringstream defaults(kDefaultFile);
        Apply(defaults, "default graphics settings", c);
        std::ifstream file(path);
        if (!file)
        {
            if (std::ofstream(path) << kDefaultFile)
                LOG_PATCH(INFO, "Graphics settings: wrote the defaults to %s", path.c_str());
            else
                LOG_PATCH(WARN, "Graphics settings: %s could not be written; using the defaults", path.c_str());
        }
        else
            Apply(file, path.c_str(), c);
        g_config = c;
        LOG_PATCH(INFO, "Graphics settings: unlocked frame rate %s, limit %.0f fps, vsync %s",
                  c.unlock_fps ? "on" : "off", static_cast<double>(c.fps_limit), c.vsync ? "on" : "off");
    }
}
