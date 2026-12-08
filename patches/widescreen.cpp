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

extern "C" void __imp__sub_8227D2A8(PPCContext& ctx, uint8_t* base);

PPC_FUNC(sub_8227D2A8)
{
    const uint32_t mode = ctx.r6.u32;
    const Port::Config& config = Port::Config::Get();
    if (mode != 0 && config.render_width != 1280)
    {
        const uint32_t width = PPC_LOAD_U32(mode), height = PPC_LOAD_U32(mode + 4);
        if (width == 1280 && height == 720)
        {
            PPC_STORE_U32(mode, config.render_width);
            LOG_PATCH(INFO, "Widescreen: device mode %u x %u -> %u x %u (mode at %08X)", width, height,
                      config.render_width, height, mode);
        }
        else
            LOG_PATCH(WARN, "Widescreen: device mode %u x %u at %08X is not 1280 x 720; left unchanged", width, height, mode);
    }
    __imp__sub_8227D2A8(ctx, base);
}
