// Hor+ widescreen (CLAUDE.md §5.3), behind AspectRatio (graphics.ini, runtime/kernel/
// port_config.h).
//
// The renderer creates its D3D device in sub_8227D2A8(renderer r3, r4, r5, mode r6, r7):
//     stw r30,332(r31)          renderer+332 = mode
//     bl 0x8227cdd8             presentation parameters at renderer+352 from the mode:
//                               +352 = mode[0] (width), +356 = mode[4] (height),
//                               +360 = 0x18280186 (back-buffer format)
//     addi r30,r31,352 ; mr r7,r30 ; bl 0x826ca120     the XDK's device creation
// The mode is 1280 x 720 (seen at run time: pparams 1280 x 720, format 18280186, lr 8227D33C).
// The device sizes its back buffer, front buffer and predicated tiling from those parameters:
// with a wider width the title draws more tiles and resolves a wider front buffer (seen: a
// 1696 x 720 resolve target). The hook sets the mode's width to the back-buffer width that
// ResolveRenderSize chose before the call, so the renderer's own copy (+332) and the device
// agree; the host's logical render target (command_processor_draw.cpp) has the same size.

#include "log.h"
#include "port_config.h"

#include <ppc_recomp_shared.h>

#include <cmath>

extern "C" void __imp__sub_8227D2A8(PPCContext& ctx, uint8_t* base);

PPC_FUNC(sub_8227D2A8)
{
    const uint32_t mode = ctx.r6.u32;
    const Port::Config& config = Port::Config::Get();
    if (mode != 0 && (config.render_width != 1280 || config.render_height != 720))
    {
        const uint32_t width = PPC_LOAD_U32(mode), height = PPC_LOAD_U32(mode + 4);
        if (width == 1280 && height == 720)
        {
            PPC_STORE_U32(mode, config.render_width);
            PPC_STORE_U32(mode + 4, config.render_height);
            LOG_PATCH(INFO, "Widescreen: device mode %u x %u -> %u x %u (mode at %08X)", width, height,
                      config.render_width, config.render_height, mode);
        }
        else
            LOG_PATCH(WARN, "Widescreen: device mode %u x %u at %08X is not 1280 x 720; left unchanged", width, height, mode);
    }
    __imp__sub_8227D2A8(ctx, base);
}

// Vert+ at 16:10. sub_828F8DE0(camera r3, rect r4, fov_y f1, scale f2) stores the vertical
// field of view (clamped) at camera+4, then derives the horizontal one from the rectangle:
//     bl 0x825d4938                tan(fov_y * 0.5)
//     lwz r6,24(r29) ; lwz r5,28(r29)          rect width, height
//     fmuls f4,f6,f11 ; fdivs f1,f4,f5          * width / height
//     bl 0x825d2ee0                atan, then * scale * 2 -> camera+0 (fov_x, clamped)
// With a 1280 x 800 rectangle and the same fov_y, fov_x would shrink (Hor-). For a rectangle
// taller than 16:9 the hook widens fov_y so that fov_x is what 16:9 gives:
//     tan(fov_y' / 2) = tan(fov_y / 2) * (16/9) / (width / height).
// Wider than 16:9 is unchanged (the title's own Hor+).
extern "C" void __imp__sub_828F8DE0(PPCContext& ctx, uint8_t* base);

PPC_FUNC(sub_828F8DE0)
{
    const uint32_t rect = ctx.r4.u32;
    if (rect != 0)
    {
        const int32_t w = int32_t(PPC_LOAD_U32(rect + 24)), h = int32_t(PPC_LOAD_U32(rect + 28));
        if (w > 0 && h > 0 && double(w) / double(h) < 16.0 / 9.0 - 0.001 && ctx.f1.f64 > 0.0 && ctx.f1.f64 < 3.0)
        {
            const double widened = 2.0 * std::atan(std::tan(ctx.f1.f64 * 0.5) * (16.0 / 9.0) / (double(w) / double(h)));
            static bool s_logged = false;
            if (!s_logged)
            {
                s_logged = true;
                LOG_PATCH(INFO, "Vert+: rect %d x %d, fov_y %.4f -> %.4f rad (lr %08X)", w, h, ctx.f1.f64, widened, uint32_t(ctx.lr));
            }
            ctx.f1.f64 = widened;
        }
    }
    __imp__sub_828F8DE0(ctx, base);
}
