#pragma once
// Pause on focus loss (Phase 4, graphics.ini PauseOnFocusLoss): while paused, the title's main
// loop is held in its frame limiter (patches/frame_rate.cpp), the audio render driver stops
// asking the title for frames (kernel_audio.cpp), and the clocks the title measures time with
// stand still. On resume they continue from where they stopped, so no frame sees the paused
// time as elapsed (no physics jump, no skipped dialogue or timers).
//
// The title's clocks: QueryPerformanceCounter (sub_826BBCB0, mftb = host TSC; hooked in
// patches/focus_pause.cpp to return GuestTimebase()) and the millisecond tick at
// KeTimeStampBundle+16 (kernel_core.cpp, from GuestMilliseconds()).

#include <cstdint>

namespace Kernel
{
    // Enter or leave the paused state (logged with the paused duration).
    void SetGamePaused(bool paused);
    // Photo Mode (photo_mode.h): stop or restart the title's clocks without holding any thread,
    // so the main loop keeps drawing a frozen world (its frames last no time: the physics step
    // skips frames under 1e-5 s, patches/frame_rate.cpp). Paused time as above.
    void SetClocksStopped(bool stopped);
    bool ClocksStopped();
    bool GamePaused();
    // Block the calling host thread while the game is paused.
    void WaitWhileGamePaused();

    // Host TSC minus all paused time; constant while paused.
    uint64_t GuestTimebase();
    // Milliseconds of host steady time since the first call, minus all paused time; constant
    // while paused.
    uint64_t GuestMilliseconds();
    // Total paused time so far in 100 ns units (for the interrupt time at KeTimeStampBundle+0).
    uint64_t PausedHundredNanoseconds();
}
