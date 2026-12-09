// Effect toggles (CLAUDE.md §5.5 post-processing / comfort toggles), behind HeadBob,
// CameraShake, DamageBlur, Bloom and Letterbox (graphics.ini, runtime/kernel/port_config.h;
// also on the PC Settings > Effects page).
//
// Each effect is driven by one or more of the engine's console variables, read through one of
// two client interfaces, the game's (object at 0x83203938, vtable 0x82002888) and the
// engine's own (object at 0x831C4DC0, vtable 0x82007580, used by the bloom manager):
//   +248 GetConsoleVariable(r3 iface, r4 name) -> r3 handle: sub_82187060 / sub_821ED5A0,
//        both ending in sub_821ADFE8(r3 console, r4 name), the console's lookup by name
//        (strlen, then the hash table at console+44: sub_822045D0, sub_822044A8; 0 if none)
//   +256 GetConsoleVariableFloat(r3 iface, r4 handle) -> f1: sub_821870B0 / sub_821ED658,
//        both: handle == 0: lfs f1,7688(0x82000000) (0.0); else lfs f1,28(r4)
// Most readers go through these: the game's VarTrack (sub_822DCB68 Init: +248, then +256
// on each read) and one-off reads (sub_828FA628(r3 name, f1 default): +248 then +256, e.g.
// "HeadBob" each frame in sub_82A1F550). The server console's values are read by name with
//   +436 sub_82186D48(r3 iface, r4 name, r5 float* out) -> r3 0, or 60 / 61 (no name / none):
//        *out = 0.0; bl sub_821ADFE8 (console at [0x831A3054] + 184); *out = lfs 28(handle)
// which is how the bloom manager takes its intensity each frame: sub_8299E798 (CBloomMgr,
// when its blend material at +16 exists) calls sub_8299E1F0("ScreenBloom", 0.0) -> +436 and
// sets the result as the material's fBloomIntensity (iface +176). So ScreenBloom is the
// bloom's strength, and 0 turns the bloom pass's contribution off.
//
// The disc's autoexec.cfg has "HeadBob" "1.000000"; a d:\settings.cfg or an edited
// autoexec.cfg is read at boot (0.58 s) but HeadBob still reads 1 in the level, so a file
// cannot turn these off. Instead the hook on the lookup notes the handle of each variable
// below when the game looks it up, and the hooks on both float getters answer the "off"
// value for those handles while the toggle is off (otherwise the engine's own value). The
// toggles are read on every call, so a change on the PC Settings page applies at once.
//
// Variables and their engine defaults (VarTrack Init, seen at run time):
//   HeadBob                         1     scales the head bob of camera and weapon
//   CamDamage                       1     camera kick (pitch / yaw / roll) when the player is hit
//   CameraMeleeDamageOverlay        1     the screen overlay when hit by a melee attack
//   CameraMeleeDamageOverlayBlur    0.5   its blur
//   CameraMeleeDamageDistortion     1     its screen distortion
//   ScreenBloom                     1     the bloom pass (CBloomMgr)
//   LetterBoxDisabled               0     1: no black bars in scripted scenes
//
// Photo Mode (runtime/kernel/photo_mode.h) also sets two more of the engine's variables while
// it is on: DrawInterface (0: none of the engine's own 2D interface; Photo Mode's H key shows
// it again) and DrawWeapon (0: no first-person arms, which would hang in front of the free
// camera). The XUI HUD (health bar, subtitles) is hidden by patches/photo_mode.cpp.

#include "log.h"
#include "photo_mode.h"
#include "port_config.h"

#include <ppc_recomp_shared.h>

#include <array>
#include <atomic>
#include <cstring>

extern "C" void __imp__sub_821ADFE8(PPCContext& ctx, uint8_t* base);
extern "C" void __imp__sub_821870B0(PPCContext& ctx, uint8_t* base);
extern "C" void __imp__sub_821ED658(PPCContext& ctx, uint8_t* base);
extern "C" void __imp__sub_82186D48(PPCContext& ctx, uint8_t* base);

namespace
{
    enum class Toggle
    {
        HeadBob,
        CameraShake,
        DamageBlur,
        Bloom,
        Letterbox,
        PhotoHud,
        PhotoWeapon,
    };

    struct Override
    {
        const char* name; // engine console variable
        Toggle toggle;
        float off_value;  // answered while the toggle is off
    };

    constexpr Override kOverrides[] = {
        {"HeadBob", Toggle::HeadBob, 0.0f},
        {"CamDamage", Toggle::CameraShake, 0.0f},
        {"CameraMeleeDamageOverlay", Toggle::DamageBlur, 0.0f},
        {"CameraMeleeDamageOverlayBlur", Toggle::DamageBlur, 0.0f},
        {"CameraMeleeDamageDistortion", Toggle::DamageBlur, 0.0f},
        {"ScreenBloom", Toggle::Bloom, 0.0f},
        {"LetterBoxDisabled", Toggle::Letterbox, 1.0f},
        {"DrawInterface", Toggle::PhotoHud, 0.0f},
        {"DrawWeapon", Toggle::PhotoWeapon, 0.0f},
    };
    constexpr size_t kCount = sizeof(kOverrides) / sizeof(kOverrides[0]);

    // Handles of each variable once the game has looked it up (the engine's variable record,
    // which lives as long as its console). A name can have more than one: ScreenBloom is in
    // two consoles (handles 0x42DB56D0 and 0x449F52A0 in one run), looked up in turn each frame.
    constexpr size_t kSlots = 4;
    std::array<std::array<std::atomic<uint32_t>, kSlots>, kCount> g_handles{};

    bool Enabled(Toggle t)
    {
        const auto& c = Port::Config::Get();
        switch (t)
        {
        case Toggle::HeadBob:
            return c.head_bob;
        case Toggle::CameraShake:
            return c.camera_shake;
        case Toggle::DamageBlur:
            return c.damage_blur;
        case Toggle::Bloom:
            return c.bloom;
        case Toggle::Letterbox:
            return c.letterbox;
        case Toggle::PhotoHud:
            return !Port::Photo::HideHud();
        case Toggle::PhotoWeapon:
            return !Port::Photo::HideWeapon();
        }
        return true;
    }

    // True (and f1 set) when `handle` is a variable whose toggle is off.
    bool Overridden(PPCContext& ctx, uint32_t handle)
    {
        if (handle == 0)
            return false;
        for (size_t i = 0; i < kCount; ++i)
        {
            for (const auto& slot : g_handles[i])
            {
                if (slot.load(std::memory_order_relaxed) == handle)
                {
                    if (Enabled(kOverrides[i].toggle))
                        return false;
                    ctx.f1.f64 = double(kOverrides[i].off_value);
                    return true;
                }
            }
        }
        return false;
    }
}

// The console's lookup by name: note the handles of the variables above.
PPC_FUNC(sub_821ADFE8)
{
    const uint32_t name = ctx.r4.u32;
    __imp__sub_821ADFE8(ctx, base);
    const uint32_t handle = ctx.r3.u32;
    if (name == 0 || handle == 0)
        return;
    const char* text = reinterpret_cast<const char*>(base + name);
    for (size_t i = 0; i < kCount; ++i)
    {
        if (_stricmp(text, kOverrides[i].name) != 0)
            continue;
        for (auto& slot : g_handles[i])
        {
            uint32_t expected = 0;
            if (slot.load(std::memory_order_relaxed) == handle)
                return;
            if (slot.compare_exchange_strong(expected, handle) || expected == handle)
            {
                if (expected == 0)
                    LOG_PATCH(INFO, "Effect toggles: console variable %s (handle %08X)", kOverrides[i].name, handle);
                return;
            }
        }
        return; // more copies than slots: this one keeps the engine's value
    }
}

// GetConsoleVariableFloat(handle) of the game's and the engine's interface.
PPC_FUNC(sub_821870B0)
{
    if (!Overridden(ctx, ctx.r4.u32))
        __imp__sub_821870B0(ctx, base);
}

PPC_FUNC(sub_821ED658)
{
    if (!Overridden(ctx, ctx.r4.u32))
        __imp__sub_821ED658(ctx, base);
}

// GetSConValueFloat(name, float* out) (the server console, by name): the "off" value too.
PPC_FUNC(sub_82186D48)
{
    const uint32_t name = ctx.r4.u32, out = ctx.r5.u32;
    __imp__sub_82186D48(ctx, base);
    if (ctx.r3.u32 != 0 || name == 0 || out == 0)
        return;
    const char* text = reinterpret_cast<const char*>(base + name);
    for (const Override& o : kOverrides)
    {
        if (_stricmp(text, o.name) == 0)
        {
            if (!Enabled(o.toggle))
            {
                PPCRegister v{};
                v.f32 = o.off_value;
                PPC_STORE_U32(out, v.u32);
            }
            return;
        }
    }
}
