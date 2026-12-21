// Hor+ widescreen (patches/widescreen.cpp): centre the XUI menus in the wide frame.
//
// The title's menus are XUI scenes (global\ui\XUI\assets.xzp) authored at 1280x720. The XUI
// canvas is sized to the back buffer (sub_828EBEA8: XuiCreateObject(L"XuiCanvas") =
// sub_82C89C68, then XuiElementSetBounds = sub_82C91940 with the size from sub_82CBA260),
// so at 1728 wide a menu scene sits at x = 0 and leaves the right of the frame empty. The HUD
// scene (HUDScene.xur) lays itself out across the canvas and is left alone.
//
// Every scene, the title's own (sub_828EBDF8) and the ones its nav buttons open, is made by
// XuiSceneCreate = sub_82C92B40(r3 base path, r4 file name (UTF-16), r5 init data,
// r6 HXUIOBJ* out). After it, a scene that is exactly 1280 wide is moved right by
// (back buffer width - 1280) / 2 with XuiElementSetPosition = sub_82C8DDF8(r3 handle,
// r4 D3DXVECTOR3*); its children follow.
//
// Element layout used (the XUI element class's property table, built in sub_82C8B0B0:
// index, offset, name): Width +12, Height +16, Position +44 (x, y, z floats). The element is
// found from the handle with sub_82C8CE08(handle, class key at 0x832156B0), as
// XuiElementSetBounds does.
//
// At 16:10 (1280 x 800) the canvas is taller instead: a 1280 x 720 scene is moved down by
// (back buffer height - 720) / 2 the same way, so menus sit in the middle, not at the top.
//
// The same hook tells patches/xui_pc_settings.cpp about every new scene (its PC Settings page).
//
// The HUD crosshair. HUDScene.xur is laid out by the title across the canvas, except one element:
// XuiScene 'XuiScene1' > XuiGroup 'HUD' > XuiProgressBar 'HUDCrosshair' (64 x 64 at (640, 360),
// Visual 'HUDCrossHair', class HUDElementControl), placed for a 1280 x 720 canvas. At 1728 wide
// it stayed at x 640..704, 224 px left of the centre (864), while shots go to the centre. After
// the HUD scene is created, the element is found with XuiElementGetChildById = sub_82C8E128(
// r3 parent, r4 Id (UTF-16), r5 HXUIOBJ* out) and moved by ((width - 1280) / 2,
// (height - 720) / 2) with XuiElementSetPosition. sub_82C8E128 searches direct children only
// (sub_82C9B420: the list at element+24, next sibling at child+32, Id string at child+4), so the
// lookup goes through 'HUD', as the title's own HUD code does: sub_8292A830 at 0x8292A87C calls
// sub_82C8E128(*0x8320923C, L"HUD" at 0x8206F7E4, &out). The title's other crosshair
// (CHUDCrosshair, vtable 0x8207D180, drawn at ((width - 1) / 2, (height - 1) / 2)) is already
// centred; its Render (sub_82A3E5A0) did not run in level 1.
//
// Larger subtitles (graphics.ini SubtitleSize): when the title creates HUDScene.xur, the file
// name argument is pointed at HUDScene_SubL.xur or HUDScene_SubXL.xur instead, copies of the
// HUD with larger subtitle text that tools/xui_mod.py adds to the menu package.

#include "guest_memory.h"
#include "log.h"
#include "photo_mode_hud.h"
#include "port_config.h"
#include "xui_menu_input.h"
#include "xui_pc_settings.h"

#include <ppc_recomp_shared.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <string>

extern "C" void __imp__sub_82C92B40(PPCContext& ctx, uint8_t* base);
extern "C" void __imp__sub_82C8CE08(PPCContext& ctx, uint8_t* base);
extern "C" void __imp__sub_82C8DDF8(PPCContext& ctx, uint8_t* base);
extern "C" void __imp__sub_82C8E128(PPCContext& ctx, uint8_t* base);

namespace
{
    constexpr uint32_t kElementClassKey = 0x832156B0; // u32: the XuiElement class key
    constexpr float kAuthoredWidth = 1280.0f, kAuthoredHeight = 720.0f;

    std::string FileName(uint32_t address, uint8_t* base)
    {
        std::string name;
        for (uint32_t i = 0; address != 0 && i < 128; i++)
        {
            const uint16_t c = PPC_LOAD_U16(address + i * 2);
            if (c == 0)
                break;
            name += c < 128 ? char(c) : '?';
        }
        return name;
    }

    float LoadFloat(uint32_t address, uint8_t* base)
    {
        const uint32_t bits = PPC_LOAD_U32(address);
        float f;
        std::memcpy(&f, &bits, 4);
        return f;
    }

    void StoreFloat(uint32_t address, float f, uint8_t* base)
    {
        uint32_t bits;
        std::memcpy(&bits, &f, 4);
        PPC_STORE_U32(address, bits);
    }

    // Scratch on the guest stack below the hooked call's frame (`sp` = its r1, free once it
    // returned): the Id string, out handle and position vector at sp - 0x200 .. sp - 0x100, and
    // the callees' frames from sp - 0x400 down.
    constexpr uint32_t kScratch = 0x200, kCalleeStack = 0x400;

    // The element of a handle (sub_82C8CE08 with the XuiElement class key), or 0.
    uint32_t ElementOf(PPCContext& ctx, uint8_t* base, uint64_t sp, uint32_t handle)
    {
        PPCContext c = ctx;
        c.r1.u64 = sp - kCalleeStack;
        c.r3.u64 = handle;
        c.r4.u64 = PPC_LOAD_U32(kElementClassKey);
        __imp__sub_82C8CE08(c, base);
        return c.r3.u32;
    }

    // XuiElementGetChildById(parent, id): the direct child's handle, or 0.
    uint32_t ChildById(PPCContext& ctx, uint8_t* base, uint64_t sp, uint32_t parent, const char* id)
    {
        const uint32_t text = uint32_t(sp - kScratch), out = text + 64;
        const size_t n = strlen(id);
        for (size_t i = 0; i <= n; i++)
            PPC_STORE_U16(text + uint32_t(i) * 2, i < n ? uint16_t(id[i]) : 0);
        PPC_STORE_U32(out, 0);
        PPCContext c = ctx;
        c.r1.u64 = sp - kCalleeStack;
        c.r3.u64 = parent;
        c.r4.u64 = text;
        c.r5.u64 = out;
        __imp__sub_82C8E128(c, base);
        return int32_t(c.r3.u32) < 0 ? 0 : PPC_LOAD_U32(out);
    }

    // Moves HUDScene's 'HUDCrosshair' (under 'HUD') by half the canvas's extra width and height.
    void CentreHudCrosshair(PPCContext& ctx, uint8_t* base, uint64_t sp, uint32_t scene, const std::string& name,
                            unsigned width, unsigned height)
    {
        const uint32_t hud = ChildById(ctx, base, sp, scene, "HUD");
        const uint32_t handle = hud != 0 ? ChildById(ctx, base, sp, hud, "HUDCrosshair") : 0;
        const uint32_t element = handle != 0 ? ElementOf(ctx, base, sp, handle) : 0;
        if (element == 0)
        {
            LOG_PATCH(WARN, "XUI %s: HUDCrosshair not found (scene %08X, HUD %08X, crosshair %08X)", name.c_str(), scene, hud, handle);
            return;
        }
        const float dx = std::max(0.0f, (float(width) - kAuthoredWidth) * 0.5f);
        const float dy = std::max(0.0f, (float(height) - kAuthoredHeight) * 0.5f);
        const float x = LoadFloat(element + 44, base), y = LoadFloat(element + 48, base);
        const uint32_t vec = uint32_t(sp - kScratch) + 128;
        StoreFloat(vec + 0, x + dx, base);
        StoreFloat(vec + 4, y + dy, base);
        StoreFloat(vec + 8, LoadFloat(element + 52, base), base);
        PPCContext c = ctx;
        c.r1.u64 = sp - kCalleeStack;
        c.r3.u64 = handle;
        c.r4.u64 = vec;
        __imp__sub_82C8DDF8(c, base);
        LOG_PATCH(INFO, "XUI %s: HUDCrosshair (handle %08X, element %08X) moved from (%.1f, %.1f) to (%.1f, %.1f), result %08X",
                  name.c_str(), handle, element, double(x), double(y), double(LoadFloat(element + 44, base)),
                  double(LoadFloat(element + 48, base)), c.r3.u32);
    }
}

PPC_FUNC(sub_82C92B40)
{
    if (const auto size = Port::Config::Get().subtitle_size; size != Port::Config::SubtitleSize::Normal &&
                                                             _stricmp(FileName(ctx.r4.u32, base).c_str(), "HUDScene.xur") == 0)
    {
        // The other name, in guest memory once per variant (UTF-16, as the title passes it).
        static uint32_t names[2] = {};
        const bool xl = size == Port::Config::SubtitleSize::ExtraLarge;
        const char* name = xl ? "HUDScene_SubXL.xur" : "HUDScene_SubL.xur";
        uint32_t& guest = names[xl ? 1 : 0];
        if (guest == 0 && (guest = GuestMemory::Alloc(uint32_t(strlen(name) + 1) * 2)) != 0)
            for (size_t i = 0; i <= strlen(name); i++)
                PPC_STORE_U16(guest + uint32_t(i) * 2, uint16_t(name[i]));
        if (guest != 0)
        {
            ctx.r4.u64 = guest;
            LOG_PATCH(INFO, "Subtitles: %s instead of HUDScene.xur", name);
        }
    }
    const uint32_t file = ctx.r4.u32, out = ctx.r6.u32;
    const uint64_t sp = ctx.r1.u64;
    __imp__sub_82C92B40(ctx, base);
    if (int32_t(ctx.r3.u32) >= 0 && out != 0 && PPC_LOAD_U32(out) != 0)
    {
        const uint64_t result = ctx.r3.u64;
        XuiMenuSceneCreated(FileName(file, base), PPC_LOAD_U32(out));
        XuiPcSettingsSceneCreated(FileName(file, base), PPC_LOAD_U32(out), ctx, base);
        if (_strnicmp(FileName(file, base).c_str(), "HUDScene", 8) == 0)
            PhotoModeHudScene(PPC_LOAD_U32(out));
        ctx.r3.u64 = result;
    }
    const unsigned width = Port::Config::Get().render_width, height = Port::Config::Get().render_height;
    if (int32_t(ctx.r3.u32) < 0 || out == 0 || (width <= unsigned(kAuthoredWidth) && height <= unsigned(kAuthoredHeight)))
        return;
    const uint32_t scene = PPC_LOAD_U32(out);
    const std::string name = FileName(file, base);
    if (scene == 0 || _strnicmp(name.c_str(), "HUDScene", 8) == 0)
    {
        LOG_PATCH(INFO, "XUI scene %s left in place (handle %08X)", name.c_str(), scene);
        if (scene != 0)
        {
            const uint64_t result = ctx.r3.u64;
            CentreHudCrosshair(ctx, base, sp, scene, name, width, height);
            ctx.r3.u64 = result;
        }
        return;
    }

    const uint64_t result = ctx.r3.u64;
    PPCContext c = ctx;
    c.r3.u64 = scene;
    c.r4.u64 = PPC_LOAD_U32(kElementClassKey);
    __imp__sub_82C8CE08(c, base);
    const uint32_t element = c.r3.u32;
    if (element == 0 || LoadFloat(element + 12, base) != kAuthoredWidth || (height > unsigned(kAuthoredHeight) && LoadFloat(element + 16, base) != kAuthoredHeight))
    {
        LOG_PATCH(INFO, "XUI scene %s left in place: element %08X, %.0f x %.0f at (%.0f, %.0f), scale (%.3f, %.3f)", name.c_str(),
                  element, element ? double(LoadFloat(element + 12, base)) : 0.0, element ? double(LoadFloat(element + 16, base)) : 0.0,
                  element ? double(LoadFloat(element + 44, base)) : 0.0, element ? double(LoadFloat(element + 48, base)) : 0.0,
                  element ? double(LoadFloat(element + 56, base)) : 0.0, element ? double(LoadFloat(element + 60, base)) : 0.0);
        return;
    }
    const float dx = std::max(0.0f, (float(width) - kAuthoredWidth) * 0.5f);
    const float dy = std::max(0.0f, (float(height) - kAuthoredHeight) * 0.5f);
    // The vector on the guest stack below the caller's frame (free once the call returned).
    c.r1.u64 = sp - 128;
    const uint32_t vec = c.r1.u32 + 80;
    StoreFloat(vec + 0, LoadFloat(element + 44, base) + dx, base);
    StoreFloat(vec + 4, LoadFloat(element + 48, base) + dy, base);
    StoreFloat(vec + 8, LoadFloat(element + 52, base), base);
    c.r3.u64 = scene;
    c.r4.u64 = vec;
    __imp__sub_82C8DDF8(c, base);
    static std::atomic<int> logged{0};
    if (logged.fetch_add(1) < 40)
        LOG_PATCH(INFO, "XUI scene %s centred: x %+.0f, y %+.0f (handle %08X, result %08X)", name.c_str(), double(dx), double(dy), scene, c.r3.u32);
    ctx.r3.u64 = result;
}
