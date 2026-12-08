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
// The same hook tells patches/xui_pc_settings.cpp about every new scene (its PC Settings page).

#include "log.h"
#include "port_config.h"
#include "xui_menu_input.h"
#include "xui_pc_settings.h"

#include <ppc_recomp_shared.h>

#include <atomic>
#include <cstring>
#include <string>

extern "C" void __imp__sub_82C92B40(PPCContext& ctx, uint8_t* base);
extern "C" void __imp__sub_82C8CE08(PPCContext& ctx, uint8_t* base);
extern "C" void __imp__sub_82C8DDF8(PPCContext& ctx, uint8_t* base);

namespace
{
    constexpr uint32_t kElementClassKey = 0x832156B0; // u32: the XuiElement class key
    constexpr float kAuthoredWidth = 1280.0f;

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
}

PPC_FUNC(sub_82C92B40)
{
    const uint32_t file = ctx.r4.u32, out = ctx.r6.u32;
    const uint64_t sp = ctx.r1.u64;
    __imp__sub_82C92B40(ctx, base);
    if (int32_t(ctx.r3.u32) >= 0 && out != 0 && PPC_LOAD_U32(out) != 0)
    {
        const uint64_t result = ctx.r3.u64;
        XuiMenuSceneCreated(FileName(file, base), PPC_LOAD_U32(out));
        XuiPcSettingsSceneCreated(FileName(file, base), PPC_LOAD_U32(out), ctx, base);
        ctx.r3.u64 = result;
    }
    const unsigned width = Port::Config::Get().render_width;
    if (int32_t(ctx.r3.u32) < 0 || out == 0 || width <= unsigned(kAuthoredWidth))
        return;
    const uint32_t scene = PPC_LOAD_U32(out);
    const std::string name = FileName(file, base);
    if (scene == 0 || _stricmp(name.c_str(), "HUDScene.xur") == 0)
    {
        LOG_PATCH(INFO, "XUI scene %s left in place (handle %08X)", name.c_str(), scene);
        return;
    }

    const uint64_t result = ctx.r3.u64;
    PPCContext c = ctx;
    c.r3.u64 = scene;
    c.r4.u64 = PPC_LOAD_U32(kElementClassKey);
    __imp__sub_82C8CE08(c, base);
    const uint32_t element = c.r3.u32;
    if (element == 0 || LoadFloat(element + 12, base) != kAuthoredWidth)
    {
        LOG_PATCH(INFO, "XUI scene %s left in place: element %08X, %.0f x %.0f at (%.0f, %.0f), scale (%.3f, %.3f)", name.c_str(),
                  element, element ? double(LoadFloat(element + 12, base)) : 0.0, element ? double(LoadFloat(element + 16, base)) : 0.0,
                  element ? double(LoadFloat(element + 44, base)) : 0.0, element ? double(LoadFloat(element + 48, base)) : 0.0,
                  element ? double(LoadFloat(element + 56, base)) : 0.0, element ? double(LoadFloat(element + 60, base)) : 0.0);
        return;
    }
    const float dx = (float(width) - kAuthoredWidth) * 0.5f;
    // The vector on the guest stack below the caller's frame (free once the call returned).
    c.r1.u64 = sp - 128;
    const uint32_t vec = c.r1.u32 + 80;
    StoreFloat(vec + 0, LoadFloat(element + 44, base) + dx, base);
    StoreFloat(vec + 4, LoadFloat(element + 48, base), base);
    StoreFloat(vec + 8, LoadFloat(element + 52, base), base);
    c.r3.u64 = scene;
    c.r4.u64 = vec;
    __imp__sub_82C8DDF8(c, base);
    static std::atomic<int> logged{0};
    if (logged.fetch_add(1) < 40)
        LOG_PATCH(INFO, "XUI scene %s centred: x %+.0f (handle %08X, result %08X)", name.c_str(), double(dx), scene, c.r3.u32);
    ctx.r3.u64 = result;
}
