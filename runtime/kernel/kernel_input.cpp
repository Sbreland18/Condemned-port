// xam controller input. Pads, keystrokes and vibration come from the installed input provider
// (input_provider.h; the windowed runner's SDL3 input, runtime/input); without one (headless
// runner) every pad reads as connected and idle. The debug input script is added to user 0.
//
// Argument handling as Xenia's xam_input.cc: a flags low byte without XINPUT_FLAG_GAMEPAD (1)
// asks for another device type (not connected); user 0xFF or flag 1 << 30 means any user,
// taken as user 0. XINPUT_CAPABILITIES (20 bytes): +0 type (u8), +1 sub type (u8), +2 flags
// (u16), +4 XINPUT_GAMEPAD (12 bytes), +16 XINPUT_VIBRATION (two u16 motor speeds).
//
// Debug input script (--press, runner.cpp): timed button presses on user 0, so a debug run
// can get past the front end before real input exists, and stick pushes (LSLEFT, RSRIGHT, ...:
// the stick held fully that way), so a test can move or turn the camera. It is a debugging aid
// only: it is off unless given on the command line, and every scripted press is logged.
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
#include "input_provider.h"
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
    constexpr uint32_t ERROR_DEVICE_NOT_CONNECTED = 0x48F;
    constexpr uint32_t XINPUT_FLAG_GAMEPAD = 1, XINPUT_FLAG_ANY_USER = 1u << 30;

    std::atomic<Kernel::InputProvider*> g_provider{nullptr};

    bool OtherDeviceType(uint32_t flags)
    {
        return (flags & 0xFF) != 0 && (flags & XINPUT_FLAG_GAMEPAD) == 0;
    }

    uint32_t PinUser(uint32_t user, uint32_t flags)
    {
        return (user & 0xFF) == 0xFF || (flags & XINPUT_FLAG_ANY_USER) != 0 ? 0 : user;
    }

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

    // Stick pushes: a stick (axis 0 LX, 1 LY, 2 RX, 3 RY, as XINPUT_GAMEPAD's thumbs) held fully one way.
    struct StickName
    {
        const char* name;
        int axis;
        int16_t value;
    };
    constexpr StickName kSticks[] = {
        {"LSLEFT", 0, -32767}, {"LSRIGHT", 0, 32767}, {"LSDOWN", 1, -32767}, {"LSUP", 1, 32767},
        {"RSLEFT", 2, -32767}, {"RSRIGHT", 2, 32767}, {"RSDOWN", 3, -32767}, {"RSUP", 3, 32767},
    };

    struct Press
    {
        std::string spec;
        uint16_t buttons = 0;
        int16_t axes[4] = {};
        bool axis_set[4] = {};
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

    // Buttons held by the script now (logs each press and release once), and into `pad`, if
    // given, the sticks it pushes now.
    uint16_t ScriptedButtons(Kernel::PadState* pad = nullptr)
    {
        std::lock_guard lock(g_mutex);
        const double now = Seconds();
        uint16_t buttons = 0;
        for (Press& p : g_script)
        {
            if (now >= p.start_s && now < p.end_s)
            {
                buttons |= p.buttons;
                if (pad != nullptr)
                {
                    int16_t* const thumbs[4] = {&pad->thumb_lx, &pad->thumb_ly, &pad->thumb_rx, &pad->thumb_ry};
                    for (int a = 0; a < 4; a++)
                        if (p.axis_set[a])
                            *thumbs[a] = p.axes[a];
                }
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
            for (const auto& s : kSticks)
                if (_stricmp(name.c_str(), s.name) == 0)
                    p.axes[s.axis] = s.value, p.axis_set[s.axis] = true, found = true;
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

void Kernel::SetInputProvider(InputProvider* provider)
{
    g_provider = provider;
}

bool Kernel::TakeLookDelta(float& yaw_degrees, float& pitch_degrees)
{
    InputProvider* provider = g_provider.load();
    return provider != nullptr && provider->TakeLookDelta(yaw_degrees, pitch_degrees);
}

namespace
{
    // The pad of `user` (0-3) as the title sees it: the provider's, plus the script on user 0.
    // False if no device is connected for the user.
    bool ReadPad(uint32_t user, Kernel::PadState& pad)
    {
        pad = {};
        Kernel::InputProvider* provider = g_provider.load();
        if (provider != nullptr && !provider->GetPad(user, pad))
            return false;
        if (user == 0)
            pad.buttons |= ScriptedButtons(&pad);
        return true;
    }

    // Packet numbers per user: incremented when the state changes (Xenia sdl_input_driver).
    std::mutex g_packet_mutex;
    Kernel::PadState g_last_pad[4];
    uint32_t g_packet_number[4] = {};
}

PPC_FUNC(__imp__XamInputGetState)
{
    (void)base;
    IMPORT_ENTER(XamInputGetState);
    const uint32_t flags = ctx.r4.u32, state = ctx.r5.u32;
    const uint32_t user = PinUser(ctx.r3.u32, flags);
    if (OtherDeviceType(flags))
    {
        ctx.r3.u64 = ERROR_DEVICE_NOT_CONNECTED;
        return;
    }
    if (user > 3)
    {
        ctx.r3.u64 = ERROR_BAD_ARGUMENTS;
        return;
    }
    Kernel::PadState pad;
    if (!ReadPad(user, pad))
    {
        ctx.r3.u64 = ERROR_DEVICE_NOT_CONNECTED;
        return;
    }
    uint32_t packet;
    {
        std::lock_guard lock(g_packet_mutex);
        if (!(pad == g_last_pad[user]))
            g_packet_number[user]++, g_last_pad[user] = pad;
        packet = g_packet_number[user];
    }
    if (state != 0) // a null state is a connection query
    {
        GuestMemory::Write32(state + 0, packet);
        GuestMemory::Write16(state + 4, pad.buttons);
        GuestMemory::Write8(state + 6, pad.left_trigger);
        GuestMemory::Write8(state + 7, pad.right_trigger);
        GuestMemory::Write16(state + 8, uint16_t(pad.thumb_lx));
        GuestMemory::Write16(state + 10, uint16_t(pad.thumb_ly));
        GuestMemory::Write16(state + 12, uint16_t(pad.thumb_rx));
        GuestMemory::Write16(state + 14, uint16_t(pad.thumb_ry));
    }
    ctx.r3.u64 = ERROR_SUCCESS;
}

PPC_FUNC(__imp__XamInputGetCapabilities)
{
    (void)base;
    IMPORT_ENTER(XamInputGetCapabilities);
    const uint32_t flags = ctx.r4.u32, caps = ctx.r5.u32;
    const uint32_t user = PinUser(ctx.r3.u32, flags);
    if (caps == 0 || user > 3)
    {
        ctx.r3.u64 = ERROR_BAD_ARGUMENTS;
        return;
    }
    Kernel::PadState pad;
    if (OtherDeviceType(flags) || !ReadPad(user, pad))
    {
        ctx.r3.u64 = ERROR_DEVICE_NOT_CONNECTED;
        return;
    }
    // A standard wired gamepad with every control (Xenia sdl_input_driver UpdateXCapabilities).
    GuestMemory::Write8(caps + 0, 1);  // XINPUT_DEVTYPE_GAMEPAD
    GuestMemory::Write8(caps + 1, 1);  // XINPUT_DEVSUBTYPE_GAMEPAD
    GuestMemory::Write16(caps + 2, 0); // flags
    GuestMemory::Write16(caps + 4, 0xF3FF);
    GuestMemory::Write8(caps + 6, 0xFF);
    GuestMemory::Write8(caps + 7, 0xFF);
    for (uint32_t i = 0; i < 4; i++)
        GuestMemory::Write16(caps + 8 + 2 * i, 0xFFFF);
    GuestMemory::Write16(caps + 16, 0xFFFF);
    GuestMemory::Write16(caps + 18, 0xFFFF);
    ctx.r3.u64 = ERROR_SUCCESS;
}

// XamInputSetState(user_index, unknown, XINPUT_VIBRATION* vibration).
PPC_FUNC(__imp__XamInputSetState)
{
    (void)base;
    IMPORT_ENTER(XamInputSetState);
    const uint32_t vibration = ctx.r5.u32;
    const uint32_t user = PinUser(ctx.r3.u32, 0);
    if (vibration == 0 || user > 3)
    {
        ctx.r3.u64 = ERROR_BAD_ARGUMENTS;
        return;
    }
    Kernel::InputProvider* provider = g_provider.load();
    if (provider != nullptr &&
        !provider->SetVibration(user, GuestMemory::Read16(vibration + 0), GuestMemory::Read16(vibration + 2)))
    {
        ctx.r3.u64 = ERROR_DEVICE_NOT_CONNECTED;
        return;
    }
    ctx.r3.u64 = ERROR_SUCCESS; // VERIFIED_NOOP without a provider: headless, nothing to vibrate.
}

PPC_FUNC(__imp__XamInputGetKeystrokeEx)
{
    (void)base;
    IMPORT_ENTER(XamInputGetKeystrokeEx);
    const uint32_t user_ptr = ctx.r3.u32, flags = ctx.r4.u32, keystroke = ctx.r5.u32;
    if (user_ptr == 0 || keystroke == 0)
    {
        ctx.r3.u64 = ERROR_BAD_ARGUMENTS;
        return;
    }
    if (OtherDeviceType(flags))
    {
        ctx.r3.u64 = ERROR_DEVICE_NOT_CONNECTED;
        return;
    }
    const uint32_t requested = GuestMemory::Read32(user_ptr);
    const bool any = (requested & 0xFF) == 0xFF || (flags & XINPUT_FLAG_ANY_USER) != 0;
    auto write = [&](uint16_t virtual_key, uint16_t key_flags, uint8_t user) {
        GuestMemory::Write16(keystroke + 0, virtual_key);
        GuestMemory::Write16(keystroke + 2, 0);
        GuestMemory::Write16(keystroke + 4, key_flags);
        GuestMemory::Write8(keystroke + 6, user);
        GuestMemory::Write8(keystroke + 7, 0); // HID code
        GuestMemory::Write32(user_ptr, user);
        ctx.r3.u64 = ERROR_SUCCESS;
    };
    // Scripted presses (user 0) first.
    if (any || requested == 0)
    {
        ScriptedButtons(); // logs presses and releases
        std::lock_guard lock(g_mutex);
        const double now = Seconds();
        for (Press& p : g_script)
            for (const auto& b : kButtons)
            {
                if ((p.buttons & b.bit) == 0)
                    continue;
                uint16_t key_flags = 0;
                if (now >= p.start_s && (p.keys_down & b.bit) == 0)
                    key_flags = 1, p.keys_down |= b.bit;
                else if (now >= p.end_s && (p.keys_up & b.bit) == 0)
                    key_flags = 2, p.keys_up |= b.bit;
                if (key_flags == 0)
                    continue;
                LOG_KERNEL(INFO, "INPUT SCRIPT: keystroke %s %s", b.name, key_flags == 1 ? "down" : "up");
                write(b.virtual_key, key_flags, 0);
                return;
            }
    }
    Kernel::Keystroke k;
    if (Kernel::InputProvider* provider = g_provider.load();
        provider != nullptr && provider->PopKeystroke(any ? 0xFF : requested, k))
    {
        write(k.virtual_key, k.flags, k.user);
        return;
    }
    ctx.r3.u64 = ERROR_EMPTY;
}