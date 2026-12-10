#pragma once
// Achievements (CLAUDE.md §5.2 "Achievement Shim & Metadata Parser", §5.5 pop-ups).
//
// The list comes from the title's XDBF/SPA data, the XEX resource named after the title id
// ("534507D2" for Condemned): an XDBF database whose metadata entry 'XACH' lists each
// achievement (id, string ids, image id, Gamerscore, flags), with the strings in the 'XSTR'
// table of the language and the icons (PNG) in the image namespace. Layouts: XenonUtils
// xdbf.h (XenonRecomp), checked against Condemned's own data: 50 achievements, 64x64 RGBA PNG
// icons, English strings.
//
// The title unlocks one through XUserWriteAchievements (XGI message 0xB0008, buffer {u32
// count, u32 pointer to {u32 user index, u32 achievement id} entries}; Condemned's sender is
// sub_82B5A538, called from sub_82A17278 with a count of 1), and reads the earned state back
// through XamUserCreateAchievementEnumerator (sub_82A16B68: 50 items, every detail flag, then
// bit 0x20000 of each item's flags, sub_82A16C48).
//
// Unlocks are kept per profile in <save dir>\profile\<title id>\achievements.json (the
// profile's settings live in the same folder) and each new unlock is queued for the pop-up.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace Achievements
{
    // XACH flags (xdbf.h EXACHFlags): type in the low 3 bits; set on an earned achievement.
    constexpr uint32_t kFlagEarned = 1u << 17;
    constexpr uint32_t kFlagEarnedOnline = 1u << 16;

    struct Info
    {
        uint16_t id = 0;
        std::string name;          // UTF-8
        std::string unlocked_desc; // shown once earned
        std::string locked_desc;   // shown before (often empty)
        uint16_t gamerscore = 0;
        uint32_t flags = 0;        // XACH flags as stored
        uint32_t image_id = 0;
        std::vector<uint8_t> image_png; // empty if the XDBF has no image for it
    };

    // Parse an XDBF/SPA blob (big-endian) for the given XDBF language (1 = English). Every
    // offset is checked against `size`. False, with `error` set, if it is not a usable SPA.
    bool ParseXdbf(const uint8_t* data, size_t size, uint32_t language, std::vector<Info>& out, std::string& error);

    // After GuestMemory::LoadXex: parse the title's resource and load the profile's unlocks.
    // Logs what it found; with no resource the list stays empty and nothing unlocks.
    void Load();
    // For tests and other hosts: use this list and keep unlocks in `file`.
    void LoadFrom(std::vector<Info> list, const std::filesystem::path& file, uint32_t title_id);

    // Copies, safe from any thread.
    std::vector<Info> List();
    bool Find(uint16_t id, Info& info);
    // 100 ns units since 1601 (FILETIME) of the unlock, 0 if not earned.
    uint64_t UnlockTime(uint16_t id);
    uint32_t EarnedGamerscore();
    uint32_t TotalGamerscore();

    enum class UnlockResult
    {
        Unlocked,
        AlreadyEarned,
        Unknown, // not in the title's list (logged)
    };
    // Earn `id` now: saved at once and queued for the pop-up.
    UnlockResult Unlock(uint16_t id);

    // The pop-up's queue (the presenter's thread): the next newly earned achievement.
    bool PopUnlocked(uint16_t& id);

    // The FILETIME now.
    uint64_t NowFileTime();
}
