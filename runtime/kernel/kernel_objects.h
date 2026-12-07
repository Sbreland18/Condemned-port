#pragma once
// Kernel objects (events, threads), the handle table and waiting (CLAUDE.md §5.2).
//
// Every object has a guest-memory body (a DISPATCHER_HEADER followed by type-specific
// space) so that handle-based calls (Nt*) and pointer-based calls (Ke*, Ob*) reach the same
// host object. Objects the game initialises itself in its own memory (e.g. a KEVENT passed
// to KeSetEvent) are adopted on first use from their header's type and signal state.
//
// All waiting goes through one dispatcher lock and condition variable, which keeps
// multi-object semantics simple and correct at Phase 1 scale.

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

struct PPCContext;

namespace Kernel
{
    // Guest handle values for kernel objects: a runtime choice (non-zero, 4-aligned,
    // disjoint from file handles at 0xF8000000 and from the pseudo handles -1/-2).
    constexpr uint32_t kFirstObjectHandle = 0xF9000004;
    constexpr uint32_t kCurrentProcessHandle = 0xFFFFFFFF;
    constexpr uint32_t kCurrentThreadHandle = 0xFFFFFFFE;

    // Signal / reset an event handle (used by NtReadFile completion). False if `handle`
    // is not an event (logged by the caller).
    bool SetEventHandle(uint32_t handle);
    bool ResetEventHandle(uint32_t handle);

    // Close a kernel-object handle; false if the handle is not one.
    bool CloseObjectHandle(uint32_t handle);

    // Start the title: runs `entry` (no arguments) as the first guest thread and returns
    // when it exits or after `timeout_ms` (returns false on timeout).
    bool RunMainThread(uint32_t entry, uint32_t timeout_ms);
    // The same in two steps, for runners whose host main thread has other work (the windowed
    // runner pumps window events): StartMainThread returns false if the thread could not be
    // created; WaitMainThread returns true once the guest main thread has exited.
    bool StartMainThread(uint32_t entry);
    bool WaitMainThread(uint32_t timeout_ms);

    // Start a runtime-driven guest thread: a host function that runs with its own guest
    // context, stack and r13 block (e.g. to deliver GPU interrupts into guest callbacks).
    // Returns the guest thread id (0 on failure).
    uint32_t StartRuntimeThread(const char* name, std::function<void(PPCContext&, uint8_t*)> body);

    // Log every guest thread's state (watchdog / crash reports).
    void LogAllThreads();

    // Set the hardware-thread number (PCR + 268) seen by guest code on the calling thread,
    // e.g. before the null GPU delivers an interrupt aimed at a given CPU.
    void SetCurrentProcessor(uint8_t processor);

    // Context of the guest thread running on the calling host thread (nullptr if none).
    PPCContext* CurrentContext();
    // Guest thread id of the calling host thread (0 if not a guest thread).
    uint32_t CurrentThreadId();

    // Headless test milestones (runner flags --exit-after-swaps / --exit-on-open, used by
    // ctest): when one is reached it is logged and the process ends with exit code 0.
    void SetExitAfterSwaps(uint64_t swaps);           // 0 = off
    void SetExitOnOpen(const std::string& substring); // case-insensitive; empty = off
    void NoteSwap(uint64_t swap_count);               // called by VdSwap
    void NoteFileOpened(const std::string& guest_path);

    // Debug input script (runner flag --press, kernel_input.cpp): "BUTTON[+BUTTON]@s[:hold_s]".
    bool AddInputScriptPress(const char* spec);
}
