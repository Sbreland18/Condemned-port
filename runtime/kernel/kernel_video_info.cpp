// Display queries and video-setup calls (Vd*) that used to be logging stubs (docs/phase3-
// playable.md, "Stub audit"). Layouts and values follow Xenia's xboxkrnl_video.cc / xbox.h
// for a 1280x720 60 Hz widescreen HD output, the mode this runtime presents
// (kernel_video.cpp). The title's uses are named at each function.

#include "guest_memory.h"
#include "imports.h"
#include "kernel_video.h"
#include "log.h"
#include "port_config.h"

#include <ppc_context.h>

#include <bit>
#include <cstring>

namespace
{
    // 1280x720, or wider with AspectRatio (graphics.ini): the title sizes its post-processing
    // passes from the display mode (device+20420, see VdQueryVideoMode), so a widened back
    // buffer needs a display mode of the same width (patches/widescreen.cpp).
    uint32_t Width() { return Port::Config::Get().render_width; }
    // 720, or 800 at 16:10 (AspectRatio): the same reason as the width.
    uint32_t Height() { return Port::Config::Get().render_height; }
    constexpr float kRefreshRate = 60.0f;

    void Zero(uint32_t addr, uint32_t size)
    {
        for (uint32_t i = 0; i < size; i += 4)
            GuestMemory::Write32(addr + i, 0);
    }

    // X_VIDEO_MODE (0x30 bytes, BE): +0 width, +4 height, +8 interlaced, +0xC widescreen,
    // +0x10 hi-def, +0x14 refresh rate (float), +0x18 video standard (1 = NTSC),
    // +0x1C 0x4A, +0x20 0x01 (Xenia's unknown fields), +0x24 reserved.
    void WriteVideoMode(uint32_t mode)
    {
        Zero(mode, 0x30);
        GuestMemory::Write32(mode + 0x00, Width());
        GuestMemory::Write32(mode + 0x04, Height());
        GuestMemory::Write32(mode + 0x08, 0);
        GuestMemory::Write32(mode + 0x0C, 1);
        GuestMemory::Write32(mode + 0x10, 1);
        GuestMemory::Write32(mode + 0x14, std::bit_cast<uint32_t>(kRefreshRate));
        GuestMemory::Write32(mode + 0x18, 1);
        GuestMemory::Write32(mode + 0x1C, 0x4A);
        GuestMemory::Write32(mode + 0x20, 0x01);
    }
}

namespace Video
{
    void WriteVideoModeForXam(uint32_t mode)
    {
        WriteVideoMode(mode);
    }
}

// void VdQueryVideoMode(X_VIDEO_MODE* mode). sub_826D9B98 (0x826D9C14) stores width and height
// into the device (+20420/+20424/+20428); sub_826DDE38 (0x826DDE74) reads the mode too. The old
// stub left both reading uninitialised stack.
PPC_FUNC(__imp__VdQueryVideoMode)
{
    (void)base;
    IMPORT_ENTER(VdQueryVideoMode);
    WriteVideoMode(ctx.r3.u32);
}

// u32 VdQueryVideoFlags(): bit 0 widescreen, bit 1 width >= 1024, bit 2 width >= 1920 (Xenia)
// -> 3. sub_826DC548 (0x826DC608) skips its height clamp when bit 0 is set.
PPC_FUNC(__imp__VdQueryVideoFlags)
{
    (void)base;
    IMPORT_ENTER(VdQueryVideoFlags);
    ctx.r3.u64 = 1 | (Width() >= 1024 ? 2 : 0) | (Width() >= 1920 ? 4 : 0);
}

// void VdGetCurrentDisplayInformation(X_DISPLAY_INFO* info), 0x58 bytes (Xenia):
// +0 front buffer width/height (u16), +8 scaler parameters (source rect 0,0,w,h; scaled output
// w,h; vertical and horizontal filter type 1), +0x40 overscan l/t/r/b (u16: 320,180,320,180),
// +0x48 display width/height (u16), +0x4C refresh rate (float), +0x56 actual display width.
// sub_826D9E40 (0x826D9EF8) copies +0x48, +0x4A, +0x56 and the byte at +4 into the device.
PPC_FUNC(__imp__VdGetCurrentDisplayInformation)
{
    (void)base;
    IMPORT_ENTER(VdGetCurrentDisplayInformation);
    const uint32_t info = ctx.r3.u32;
    Zero(info, 0x58);
    GuestMemory::Write16(info + 0x00, Width());
    GuestMemory::Write16(info + 0x02, Height());
    GuestMemory::Write32(info + 0x08 + 0x08, Width());  // scaler source rect x2
    GuestMemory::Write32(info + 0x08 + 0x0C, Height()); // scaler source rect y2
    GuestMemory::Write32(info + 0x08 + 0x10, Width());  // scaled output width
    GuestMemory::Write32(info + 0x08 + 0x14, Height()); // scaled output height
    GuestMemory::Write32(info + 0x08 + 0x18, 1);       // vertical filter type
    GuestMemory::Write32(info + 0x08 + 0x28, 1);       // horizontal filter type
    GuestMemory::Write16(info + 0x40, 320);
    GuestMemory::Write16(info + 0x42, 180);
    GuestMemory::Write16(info + 0x44, 320);
    GuestMemory::Write16(info + 0x46, 180);
    GuestMemory::Write16(info + 0x48, Width());
    GuestMemory::Write16(info + 0x4A, Height());
    GuestMemory::Write32(info + 0x4C, std::bit_cast<uint32_t>(kRefreshRate));
    GuestMemory::Write16(info + 0x56, Width());
}

// void VdGetCurrentDisplayGamma(u32* type, float* power): type 2 (BT.709), power 2.22222233
// (Xenia's defaults). sub_826D9258 (0x826D927C) builds its gamma ramp from them.
PPC_FUNC(__imp__VdGetCurrentDisplayGamma)
{
    (void)base;
    IMPORT_ENTER(VdGetCurrentDisplayGamma);
    GuestMemory::Write32(ctx.r3.u32, 2);
    GuestMemory::Write32(ctx.r4.u32, std::bit_cast<uint32_t>(2.22222233f));
}

// void VdGetSystemCommandBuffer(void* buffer, u32* value): Xenia zeroes 0x94 bytes, writes
// 0xBEEF0000 to the first word and 0xBEEF0001 to *value. sub_826CA558 (0x826CA698) passes both
// to VdSwap (which ignores them) and keeps buffer +4 in the device (+20552).
PPC_FUNC(__imp__VdGetSystemCommandBuffer)
{
    (void)base;
    IMPORT_ENTER(VdGetSystemCommandBuffer);
    Zero(ctx.r3.u32, 0x94);
    GuestMemory::Write32(ctx.r3.u32, 0xBEEF0000);
    GuestMemory::Write32(ctx.r4.u32, 0xBEEF0001);
}

// BOOL VdPersistDisplay(u32, u32* buffer) -> 0, *buffer = 0. The console keeps the last frame
// on screen across a title switch; there is none here. sub_826CA558 (0x826CAAB4) frees *buffer
// with MmFreePhysicalMemory only when the result is non-zero, so 0 is the "nothing persisted"
// path. (Xenia returns 1 with a 64-byte allocation.)
PPC_FUNC(__imp__VdPersistDisplay)
{
    (void)base;
    IMPORT_ENTER(VdPersistDisplay);
    if (ctx.r4.u32 != 0)
        GuestMemory::Write32(ctx.r4.u32, 0);
    ctx.r3.u64 = 0;
}

// u32 VdInitializeScalerCommandBuffer(12 args, dest = arg 10, count = arg 11) -> dwords written.
// VERIFIED_NOOP: returns 0 and writes nothing. sub_826DE3B8 (0x826DE5F0) has already filled
// dest with NOPs and copies `result` dwords of it into its command buffer, so 0 adds no scaler
// commands; this runtime presents through VdSwap and scales on the host. (Xenia returns the
// count after writing that many NOPs, the same commands in effect.)
PPC_FUNC(__imp__VdInitializeScalerCommandBuffer)
{
    (void)base;
    IMPORT_ENTER(VdInitializeScalerCommandBuffer);
    ctx.r3.u64 = 0;
}

// u32 VdGetGraphicsAsicID() -> 0. VERIFIED_NOOP: sub_826D9F20 (0x826DA0BC) retrains the EDRAM
// for ids >= 0x10 and calls VdInitializeEDRAM otherwise; neither has hardware to act on here.
// (Xenia returns 0x11.) Kept at the value every boot so far has used.
PPC_FUNC(__imp__VdGetGraphicsAsicID)
{
    (void)base;
    IMPORT_ENTER(VdGetGraphicsAsicID);
    ctx.r3.u64 = 0;
}

// VERIFIED_NOOP: EDRAM training, display-mode and clock-gating calls have no PC counterpart.
// Results as Xenia: 0 (VdRetrainEDRAM, VdRetrainEDRAMWorker, VdSetDisplayMode,
// VdCallGraphicsNotificationRoutines); VdInitializeEDRAM and VdEnableDisableClockGating
// return nothing the title reads (callers at 0x826DA0E8 and none seen).
#define CONDEMNED_VIDEO_NOOP(Name, result)  \
    PPC_FUNC(__imp__##Name)                  \
    {                                        \
        (void)base;                          \
        IMPORT_ENTER(Name);                  \
        ctx.r3.u64 = result;                 \
    }
CONDEMNED_VIDEO_NOOP(VdRetrainEDRAM, 0)
CONDEMNED_VIDEO_NOOP(VdRetrainEDRAMWorker, 0)
CONDEMNED_VIDEO_NOOP(VdSetDisplayMode, 0)
CONDEMNED_VIDEO_NOOP(VdCallGraphicsNotificationRoutines, 0)
CONDEMNED_VIDEO_NOOP(VdInitializeEDRAM, 0)
CONDEMNED_VIDEO_NOOP(VdEnableDisableClockGating, 0)
#undef CONDEMNED_VIDEO_NOOP
