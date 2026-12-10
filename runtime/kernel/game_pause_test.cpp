// game_pause.h: the title's clocks stand still while paused and continue without a jump.
// Portable, no game data needed. Exit code 0 on success.

#include "game_pause.h"

#ifdef _WIN32
#include <intrin.h>
#else
#include <x86intrin.h>
#endif

#include <chrono>
#include <cstdio>
#include <thread>

namespace
{
    int g_failures = 0;
    void Expect(bool ok, const char* what)
    {
        std::printf("%s: %s\n", ok ? "ok  " : "FAIL", what);
        if (!ok)
            g_failures++;
    }
}

int main()
{
    using namespace std::chrono;
    // TSC ticks per millisecond, roughly.
    const uint64_t t0 = __rdtsc();
    std::this_thread::sleep_for(milliseconds(50));
    const double tsc_per_ms = double(__rdtsc() - t0) / 50.0;

    const uint64_t ms0 = Kernel::GuestMilliseconds(), tb0 = Kernel::GuestTimebase();
    std::this_thread::sleep_for(milliseconds(100));
    const uint64_t ms1 = Kernel::GuestMilliseconds(), tb1 = Kernel::GuestTimebase();
    Expect(ms1 - ms0 >= 90 && ms1 - ms0 < 400, "clocks run while not paused (ms)");
    Expect(double(tb1 - tb0) / tsc_per_ms >= 90, "clocks run while not paused (timebase)");

    Kernel::SetGamePaused(true);
    Expect(Kernel::GamePaused(), "paused flag set");
    const uint64_t ms2 = Kernel::GuestMilliseconds(), tb2 = Kernel::GuestTimebase();
    std::this_thread::sleep_for(milliseconds(300));
    const uint64_t ms3 = Kernel::GuestMilliseconds(), tb3 = Kernel::GuestTimebase();
    Expect(ms3 == ms2, "millisecond clock stands still while paused");
    Expect(tb3 == tb2, "timebase stands still while paused");
    Expect(Kernel::PausedHundredNanoseconds() >= 2'900'000, "paused time counted (100 ns units)");

    Kernel::SetGamePaused(false);
    Expect(!Kernel::GamePaused(), "paused flag cleared");
    const uint64_t ms4 = Kernel::GuestMilliseconds(), tb4 = Kernel::GuestTimebase();
    Expect(ms4 >= ms3 && ms4 - ms3 < 50, "millisecond clock continues without a jump");
    Expect(tb4 >= tb3 && double(tb4 - tb3) / tsc_per_ms < 50, "timebase continues without a jump");
    std::this_thread::sleep_for(milliseconds(100));
    const uint64_t ms5 = Kernel::GuestMilliseconds();
    Expect(ms5 - ms4 >= 90 && ms5 - ms4 < 400, "clocks run again after resume");

    // WaitWhileGamePaused returns once resumed from another thread.
    Kernel::SetGamePaused(true);
    std::thread resume([] {
        std::this_thread::sleep_for(milliseconds(100));
        Kernel::SetGamePaused(false);
    });
    const auto w0 = steady_clock::now();
    Kernel::WaitWhileGamePaused();
    const auto waited = duration_cast<milliseconds>(steady_clock::now() - w0).count();
    resume.join();
    Expect(waited >= 80 && waited < 1000, "WaitWhileGamePaused blocks until resumed");

    // Photo Mode's stopped clocks: they stand still without the paused flag, and a focus pause
    // that starts and ends inside them restarts nothing.
    Kernel::SetClocksStopped(true);
    Expect(Kernel::ClocksStopped() && !Kernel::GamePaused(), "clocks stopped without the paused flag");
    const uint64_t ms6 = Kernel::GuestMilliseconds(), tb6 = Kernel::GuestTimebase();
    Kernel::SetGamePaused(true);
    std::this_thread::sleep_for(milliseconds(100));
    Kernel::SetGamePaused(false);
    std::this_thread::sleep_for(milliseconds(100));
    Expect(Kernel::GuestMilliseconds() == ms6 && Kernel::GuestTimebase() == tb6, "clocks still while stopped, across a pause");
    Kernel::SetClocksStopped(false);
    Expect(!Kernel::ClocksStopped(), "stopped flag cleared");
    const uint64_t ms7 = Kernel::GuestMilliseconds();
    Expect(ms7 >= ms6 && ms7 - ms6 < 50, "clocks continue without a jump after being stopped");

    std::printf("%s\n", g_failures == 0 ? "all passed" : "FAILED");
    return g_failures == 0 ? 0 : 1;
}
