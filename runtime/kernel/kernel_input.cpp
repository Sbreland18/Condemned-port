// xam controller input. Phase 3 replaces this with SDL3 input (runtime/input/); until then
// every pad reads as connected and idle, except for the debug input script.
//
// Debug input script (--press, runner.cpp): timed button presses on user 0, so a debug run
// can get past the front end before real input exists. It is a debugging aid only: it is
// off unless given on the command line, and every scripted press is logged.
//
// XamInputGetState(user_index, flags, XINPUT_STATE* state) -> Win32 error code. XINPUT_STATE
// (big-endian, 16 bytes, Xenia xam_input.cc / the XInput SDK): +0 packet number (u32),
// +4 buttons (u16), +6 left trigger (u8), +7 right trigger (u8), +8 thumb LX, LY, RX, RY
// (s16 each). The title polls users 0-3 with consecutive 16-byte states (boot log:
// r5 = 4016D6C8, 4016D6D8, ...).
//
// XamInputGetKeystrokeEx(u32* user_index, flags, XINPUT_KEYSTROKE* keystroke) -> Win32 error
// (Xenia xam_input.cc). *user_index is in/out (0xFF = any user). XINPUT_KEYSTROKE
// (big-endian, 8 bytes): +0 virtual key (u16, VK_PAD_*), +2 unicode (u16), +4 flags (u16:
// 1 key down, 2 key up, 4 repeat), +6 user index (u8), +7 HID code (u8). With nothing queued
// it returns ERROR_EMPTY.

#include "guest_memory.h"
#include "imports.h"
#include "kernel_objects.h"
#include "log.h"

#include <ppc_context.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace
{
    constexpr uint32_t ERROR_SUCCESS = 0;
    constexpr uint32_t ERROR_BAD_ARGUMENTS = 0xA0;
    constexpr uint32_t ERROR_EMPTY = 0x10D2;

    // XInput button bits (XINPUT_GAMEPAD_*).
    struct ButtonName
    {
        const char* name;
        uint16_t bit;
        uint16_t virtual_key; // VK_PAD_* (XInput.h)
    };
    constexpr ButtonName kButtons[] = {
        {"UP", 0x0001, 0x5810},   {"DOWN", 0x0002, 0x5811}, {"LEFT", 0x0004, 0x5812}, {"RIGHT", 0x0008, 0x5813},
        {"START", 0x0010, 0x5814}, {"BACK", 0x0020, 0x5815}, {"LS", 0x0040, 0x5816},   {"RS", 0x0080, 0x5817},
        {"LB", 0x0100, 0x5805},   {"RB", 0x0200, 0x5804},   {"A", 0x1000, 0x5800},    {"B", 0x2000, 0x5801},
        {"X", 0x4000, 0x5802},    {"Y", 0x8000, 0x5803},
    };

    struct Press
    {
        std::string spec;
        uint16_t buttons = 0;
        double start_s = 0, end_s = 0;
        bool logged_down = false, logged_up = false;
        uint16_t keys_down = 0, keys_up = 0; // buttons already reported as keystrokes
    };

    std::mutex g_mutex;
    std::vector<Press> g_script;
    const auto g_start = std::chrono::steady_clock::now();
    uint32_t g_packet = 0;
    uint16_t g_last_buttons = 0;
    std::atomic<bool> g_logged_idle{false};

    double Seconds()
    {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - g_start).count();
    }

    // Buttons held by the script now (logs each press and release once).
    uint16_t ScriptedButtons()
    {
        std::lock_guard lock(g_mutex);
        const double now = Seconds();
        uint16_t buttons = 0;
        for (Press& p : g_script)
        {
            if (now >= p.start_s && now < p.end_s)
            {
                buttons |= p.buttons;
                if (!p.logged_down)
                {
                    LOG_KERNEL(INFO, "INPUT SCRIPT: press %s at %.2f s (user 0)", p.spec.c_str(), now);
                    p.logged_down = true;
                }
            }
            else if (now >= p.end_s && p.logged_down && !p.logged_up)
            {
                LOG_KERNEL(INFO, "INPUT SCRIPT: release %s at %.2f s", p.spec.c_str(), now);
                p.logged_up = true;
            }
        }
        return buttons;
    }
}

namespace Kernel
{
    // "BUTTON[+BUTTON...]@seconds[:hold_seconds]", e.g. START@12, A@15.5:0.3, DOWN+A@20.
    // Seconds count from process start. Returns false (logged) for a malformed spec.
    bool AddInputScriptPress(const char* spec)
    {
        Press p;
        p.spec = spec;
        const char* at = strchr(spec, '@');
        if (at == nullptr)
        {
            LOG_KERNEL(ERROR, "--press %s: expected BUTTON@seconds", spec);
            return false;
        }
        std::string names(spec, at);
        size_t pos = 0;
        while (pos <= names.size())
        {
            const size_t plus = names.find('+', pos);
            const std::string name = names.substr(pos, plus == std::string::npos ? std::string::npos : plus - pos);
            bool found = false;
            for (const auto& b : kButtons)
                if (_stricmp(name.c_str(), b.name) == 0)
                    p.buttons |= b.bit, found = true;
            if (!found)
            {
                LOG_KERNEL(ERROR, "--press %s: unknown button \"%s\"", spec, name.c_str());
                return false;
            }
            if (plus == std::string::npos)
                break;
            pos = plus + 1;
        }
        char* end = nullptr;
        p.start_s = strtod(at + 1, &end);
        const double hold = *end == ':' ? strtod(end + 1, nullptr) : 0.2;
        p.end_s = p.start_s + (hold > 0 ? hold : 0.2);
        LOG_KERNEL(INFO, "INPUT SCRIPT: %s -> buttons %04X from %.2f s to %.2f s (debug aid, user 0)", spec, p.buttons, p.start_s,
                   p.end_s);
        std::lock_guard lock(g_mutex);
        g_script.push_back(p);
        return true;
    }
}

PPC_FUNC(__imp__XamInputGetState)
{
    (void)base;
    IMPORT_ENTER(XamInputGetState);
    const uint32_t user = ctx.r3.u32, state = ctx.r5.u32;
    if (state == 0)
    {
        ctx.r3.u64 = ERROR_BAD_ARGUMENTS;
        return;
    }
    if (!g_logged_idle.exchange(true))
        LOG_KERNEL(WARN, "XamInputGetState: no host input before Phase 3; pads 0-3 report connected and idle "
                         "(plus --press scripts on user 0)");
    uint16_t buttons = 0;
    uint32_t packet = 0;
    if (user == 0)
    {
        buttons = ScriptedButtons();
        std::lock_guard lock(g_mutex);
        if (buttons != g_last_buttons)
            g_packet++, g_last_buttons = buttons;
        packet = g_packet;
    }
    GuestMemory::Write32(state + 0, packet);
    GuestMemory::Write16(state + 4, buttons);
    GuestMemory::Write16(state + 6, 0); // triggers
    GuestMemory::Write32(state + 8, 0); // thumb LX, LY
    GuestMemory::Write32(state + 12, 0); // thumb RX, RY
    ctx.r3.u64 = ERROR_SUCCESS;
}

PPC_FUNC(__imp__XamInputGetKeystrokeEx)
{
    (void)base;
    IMPORT_ENTER(XamInputGetKeystrokeEx);
    const uint32_t user_ptr = ctx.r3.u32, keystroke = ctx.r5.u32;
    if (user_ptr == 0 || keystroke == 0)
    {
        ctx.r3.u64 = ERROR_BAD_ARGUMENTS;
        return;
    }
    const uint32_t user = GuestMemory::Read32(user_ptr);
    if (user != 0 && user != 0xFF)
    {
        ctx.r3.u64 = ERROR_EMPTY;
        return;
    }
    ScriptedButtons(); // logs presses and releases
    std::lock_guard lock(g_mutex);
    const double now = Seconds();
    for (Press& p : g_script)
        for (const auto& b : kButtons)
        {
            if ((p.buttons & b.bit) == 0)
                continue;
            uint16_t flags = 0;
            if (now >= p.start_s && (p.keys_down & b.bit) == 0)
                flags = 1, p.keys_down |= b.bit;
            else if (now >= p.end_s && (p.keys_up & b.bit) == 0)
                flags = 2, p.keys_up |= b.bit;
            if (flags == 0)
                continue;
            GuestMemory::Write16(keystroke + 0, b.virtual_key);
            GuestMemory::Write16(keystroke + 2, 0);
            GuestMemory::Write16(keystroke + 4, flags);
            GuestMemory::Write16(keystroke + 6, 0); // user 0, HID code 0
            GuestMemory::Write32(user_ptr, 0);
            LOG_KERNEL(INFO, "INPUT SCRIPT: keystroke %s %s", b.name, flags == 1 ? "down" : "up");
            ctx.r3.u64 = ERROR_SUCCESS;
            return;
        }
    ctx.r3.u64 = ERROR_EMPTY;
}
