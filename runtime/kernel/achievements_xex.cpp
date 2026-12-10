// Achievements::Load: the title's XDBF from the loaded XEX (see achievements.h). Apart from
// achievements.cpp so that file builds without guest memory (achievements_test.cpp).
#include "achievements.h"

#include "guest_memory.h"
#include "log.h"
#include "vfs.h"

#include <cstdio>

namespace Achievements
{
    void Load()
    {
        const uint32_t title_id = GuestMemory::TitleId();
        char name[16];
        snprintf(name, sizeof(name), "%08X", title_id);
        uint32_t address = 0, size = 0;
        if (title_id == 0 || !GuestMemory::FindXexResource(name, address, size) || address == 0)
        {
            LOG_KERNEL(WARN, "Achievements: the XEX has no \"%s\" resource (XDBF); none will unlock", name);
            return;
        }
        std::vector<Info> list;
        std::string error;
        // XDBF language 1 is English, the language XGetLanguage reports (kernel_xam_misc.cpp).
        if (!ParseXdbf(GuestMemory::GuestToHost<const uint8_t>(address), size, 1, list, error))
        {
            LOG_KERNEL(ERROR, "Achievements: XDBF at %08X (%u bytes) not read: %s", address, size, error.c_str());
            return;
        }
        uint32_t total = 0;
        size_t icons = 0;
        for (const Info& a : list)
            total += a.gamerscore, icons += a.image_png.empty() ? 0 : 1;
        const size_t count = list.size();
        const auto file = Vfs::SaveDirectory() / "profile" / name / "achievements.json";
        LoadFrom(std::move(list), file, title_id);
        size_t earned = 0;
        for (const Info& a : List())
            earned += UnlockTime(a.id) != 0 ? 1 : 0;
        LOG_KERNEL(INFO, "Achievements: %zu in the title's XDBF (%u Gamerscore, %zu with icons); %zu earned on this profile (%s)",
                   count, total, icons, earned, file.string().c_str());
    }

}
