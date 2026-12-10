// Unlocked frame rate (CLAUDE.md §5.5), behind UnlockFrameRate / FrameRateLimit (graphics.ini,
// runtime/kernel/port_config.h).
//
// The title paces itself twice:
//
// 1. Its frame limiter sub_8217B530, called once per main-loop iteration by sub_8217D420
//    (bl at 0x8217D7F8) with f1 = seconds elapsed in this frame (sub_822736E0):
//        lis r11,-31974 ; lfs f0,14860(r11)     MaxFPS (float at 0x831A3A0C)
//        lfs f13,7688(r11 = 0x82000000)         0.0: no cap when MaxFPS == 0
//        lfs f13,7684 ; fdivs f0,f13,f0         1.0 / MaxFPS
//        ... while (now - start < 1/MaxFPS - f1) Sleep(1)   (sub_8217A110 with r3 = 1)
//    MaxFPS is the engine console variable "MaxFPS" (string at 0x820041B4), 45 in the disc's
//    autoexec.cfg ("MaxFPS" "45"); read at run time from 0x831A3A0C = 0x42340000 (45.0).
//
// 2. Its D3D swap sub_826CA3E8 queues a GPU interrupt (sub_826CC1C0, function 0x826CA318 built
//    with lis/addi at 0x826CA4E0) whose argument is interval << 16 | threshold, then makes the
//    GPU wait (WAIT_REG_MEM) until device[10388]+4 is cleared. sub_826CA318(r3 = that argument)
//    computes the vblanks still to wait, (interval - (vblank count +15584 -
//    vblank count of the last flip +15588)); when none are left and the current scanline is at
//    most `threshold` percent of the frame it releases the flip at once (device[10388]+4 = 0),
//    otherwise it stores the count at +15592, which the vblank handler sub_826CB210 counts
//    down before it releases the flip. With VSyncOnFlip 1 the title flips every second vblank:
//    about 31 fps on 60 Hz, whatever the GPU time.
//
// With UnlockFrameRate on, the hook on (2) passes interval 0, threshold 100: every flip is
// released at once and the host swap chain (VSync, graphics.ini) decides the presentation
// rate. The hook on (1) replaces the 45 fps cap with FrameRateLimit (0 = none), waited on the
// host's high-resolution clock instead of Sleep(1) steps. With UnlockFrameRate off both
// functions run unchanged.
//
// Window focus (graphics.ini PauseOnFocusLoss / BackgroundFrameRate): the hook on (1) runs
// once per main-loop iteration on the title's main thread, between frames. With the window
// unfocused or minimised it either holds the main thread there until focus returns
// (Kernel::SetGamePaused, runtime/kernel/game_pause.h: clocks stopped, audio held), or, with
// pausing off, stretches each frame to at least 1 / BackgroundFrameRate. Both apply whether or
// not the frame rate is unlocked.
//
// Fixed-tick audit (no further patch needed): the engine is variable-timestep. The main loop
// passes the frame's elapsed seconds ([r10+44], f31) to the physics step sub_821D26E0 together
// with f2 = 1.0 / N, N = the int at 0x831239F8 (45 at run time) clamped to 1..60. That step
// skips frames shorter than 1e-5 s (float at 0x82005A1C), asks sub_821D2330 for a substep
// count (1 when the frame is at most 1/N s, else the count whose multiple of 1/N is nearest the
// frame time, capped by the int at 0x83123A00 = 2) and steps the world that many times by
// frame / count; shorter frames only mean smaller steps. Measured: scripted dialogue
// timestamps and the opening walk-through match the locked run, and walking forward for 2.5 s
// covers the same distance at 30 fps and uncapped (about 50-100 fps).

#include "game_pause.h"
#include "log.h"
#include "photo_mode_hud.h"
#include "port_config.h"

#include <ppc_recomp_shared.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <timeapi.h>
#undef ERROR
#endif

#include <atomic>
#include <chrono>
#include <thread>

extern "C" void __imp__sub_8217B530(PPCContext& ctx, uint8_t* base);
extern "C" void __imp__sub_826CA318(PPCContext& ctx, uint8_t* base);

namespace
{
    std::atomic<bool> g_logged_interval{false};

    // Waits until `deadline` on the steady clock: sleeps in 1 ms steps while more than 2 ms
    // remain (with a 1 ms timer period), then yields.
    void WaitUntil(std::chrono::steady_clock::time_point deadline)
    {
        using namespace std::chrono;
        for (;;)
        {
            const auto left = deadline - steady_clock::now();
            if (left <= nanoseconds(0))
                return;
            if (left > milliseconds(2))
                std::this_thread::sleep_for(milliseconds(1));
            else
                std::this_thread::yield();
        }
    }
}

// Frame limiter: f1 = seconds already spent in this frame.
PPC_FUNC(sub_8217B530)
{
    using namespace std::chrono;
    const Port::Config& config = Port::Config::Get();
#ifdef _WIN32
    static bool timer_period = (timeBeginPeriod(1), true); // 1 ms sleeps (Linux timers are already fine-grained)
    (void)timer_period;
#endif
    const auto entry = steady_clock::now();
    const double spent = ctx.f1.f64;
    const auto after = [&](double seconds) { return entry + duration_cast<steady_clock::duration>(duration<double>(seconds)); };

    // Log lines for the focus handling: the frame time the game measures for the first frame
    // after a pause, and the frame rate it ran at while unfocused (pausing off).
    static bool after_pause = false;
    static uint64_t background_frames = 0;
    static steady_clock::time_point background_start;
    if (after_pause)
    {
        LOG_PATCH(INFO, "First frame after the pause: the game measured %.1f ms", spent * 1000.0);
        after_pause = false;
    }
    const bool focused = Port::WindowFocused();
    if (!focused && config.pause_on_focus_loss)
    {
        Kernel::SetGamePaused(true);
        while (!Port::WindowFocused())
            std::this_thread::sleep_for(milliseconds(10));
        Kernel::SetGamePaused(false);
        after_pause = true;
    }
    else if (!focused)
    {
        if (background_frames++ == 0)
            background_start = entry;
    }
    else if (background_frames != 0)
    {
        const double seconds = duration<double>(entry - background_start).count();
        LOG_PATCH(INFO, "Unfocused for %.1f s: %llu frames (%.1f fps, cap %.0f)", seconds,
                  static_cast<unsigned long long>(background_frames), double(background_frames) / seconds,
                  double(config.background_fps));
        background_frames = 0;
    }

    PhotoModeFrame(ctx, base);
    // Photo Mode stops the clocks the title's limiter waits on: wait on the host's instead, at
    // its 45 fps.
    if (!config.unlock_fps && Kernel::ClocksStopped())
        WaitUntil(after(1.0 / 45.0));
    else if (!config.unlock_fps)
        __imp__sub_8217B530(ctx, base);
    else if (config.fps_limit > 0)
        WaitUntil(after(1.0 / config.fps_limit - spent));

    // Unfocused and running: at most BackgroundFrameRate.
    if (!Port::WindowFocused() && config.background_fps > 0)
        WaitUntil(after(1.0 / config.background_fps - spent));
}

// Swap interrupt: r3 = presentation interval << 16 | immediate-flip scanline threshold (%).
PPC_FUNC(sub_826CA318)
{
    if (Port::Config::Get().unlock_fps)
    {
        if (!g_logged_interval.exchange(true))
            LOG_PATCH(INFO, "Frame rate unlocked: swap interval %u (threshold %u%%) -> 0 (threshold 100%%)",
                      ctx.r3.u32 >> 16, ctx.r3.u32 & 0xFFFF);
        ctx.r3.u64 = 100;
    }
    __imp__sub_826CA318(ctx, base);
}
