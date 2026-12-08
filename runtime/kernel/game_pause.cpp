#include "game_pause.h"
#include "log.h"

#include <intrin.h>

#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>

namespace
{
    using Clock = std::chrono::steady_clock;

    std::mutex g_mutex;
    bool g_paused = false;
    std::atomic<bool> g_paused_flag{false};
    uint64_t g_pause_tsc = 0;   // at the start of the current pause
    Clock::time_point g_pause_time;
    uint64_t g_paused_tsc = 0;  // completed pauses
    Clock::duration g_paused_time{};
    const Clock::time_point g_start = Clock::now();

    // Paused TSC ticks / steady time up to `now`, the current pause included (g_mutex held).
    uint64_t PausedTsc(uint64_t now)
    {
        return g_paused_tsc + (g_paused ? now - g_pause_tsc : 0);
    }
    Clock::duration PausedTime(Clock::time_point now)
    {
        return g_paused_time + (g_paused ? now - g_pause_time : Clock::duration{});
    }
}

namespace Kernel
{
    void SetGamePaused(bool paused)
    {
        std::lock_guard lock(g_mutex);
        if (paused == g_paused)
            return;
        const uint64_t tsc = __rdtsc();
        const Clock::time_point now = Clock::now();
        if (paused)
        {
            g_pause_tsc = tsc;
            g_pause_time = now;
            LOG_KERNEL(INFO, "Game paused (window not focused)");
        }
        else
        {
            g_paused_tsc += tsc - g_pause_tsc;
            g_paused_time += now - g_pause_time;
            LOG_KERNEL(INFO, "Game resumed after %.1f s paused (%.1f s in all)",
                       std::chrono::duration<double>(now - g_pause_time).count(), std::chrono::duration<double>(g_paused_time).count());
        }
        g_paused = paused;
        g_paused_flag = paused;
    }

    bool GamePaused()
    {
        return g_paused_flag.load();
    }

    void WaitWhileGamePaused()
    {
        while (g_paused_flag.load())
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    uint64_t GuestTimebase()
    {
        std::lock_guard lock(g_mutex);
        const uint64_t now = __rdtsc();
        return now - PausedTsc(now);
    }

    uint64_t GuestMilliseconds()
    {
        std::lock_guard lock(g_mutex);
        const Clock::time_point now = Clock::now();
        return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(now - g_start - PausedTime(now)).count());
    }

    uint64_t PausedHundredNanoseconds()
    {
        std::lock_guard lock(g_mutex);
        return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(PausedTime(Clock::now())).count() / 100);
    }
}
