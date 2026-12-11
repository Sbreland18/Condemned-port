// XAudio render-driver imports (xboxkrnl): the title's own audio engine mixes in guest code and
// hands the kernel one frame at a time; the kernel calls the engine back whenever the output
// can take another frame. Semantics follow Xenia (xboxkrnl_audio.cc, apu/audio_system.cc,
// apu/xaudio2/xaudio2_audio_driver.cc):
//
// XAudioRegisterRenderDriverClient(u32 callback_ptr[2], u32* driver_out) -> status.
//   callback_ptr[0] is the guest callback, callback_ptr[1] its argument (the title builds this
//   pair on the stack in sub_82C381D8 and keeps the handle at this+16). The handle written is
//   0x41550000 | client index ('AU'). The callback is called with r3 = the guest address of a
//   u32 holding the argument (Xenia's wrapped_callback_arg).
// XAudioUnregisterRenderDriverClient(handle) -> status.
// XAudioSubmitRenderDriverFrame(handle, samples) -> status. `samples` is 256 big-endian floats
//   per channel, six channel planes one after another (FL, FR, FC, LFE, BL, BR).
// XAudioGetVoiceCategoryVolumeChangeMask(handle, u32* mask): 0 (no category volume changed).
// XAudioGetVoiceCategoryVolume(category, float* volume): 1.0.
//
// Flow control: each client has one runtime thread that calls the callback whenever the sink
// has room (a few frames queued, ~5.3 ms each), so the title's audio clock (movie playback
// included) runs at the output's real rate. Without a sink the thread paces itself at the
// hardware rate (48000 / 256 callbacks a second) and the frames are dropped. While the game is
// paused (game_pause.h) the thread makes no callbacks.

#include "audio_sink.h"
#include "game_pause.h"
#include "guest_memory.h"
#include "imports.h"
#include "kernel_objects.h"
#include "log.h"

#include <ppc_context.h>

#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

namespace
{
    constexpr uint32_t STATUS_SUCCESS = 0;
    constexpr uint32_t STATUS_INVALID_PARAMETER = 0xC000000D;
    constexpr uint32_t STATUS_NO_MEMORY = 0xC0000017;
    constexpr uint32_t kHandleTag = 0x41550000; // 'AU' << 16, Xenia xboxkrnl_audio.cc
    constexpr uint32_t kMaxClients = 8;          // Xenia audio_system.h kMaximumClientCount
    // Frames kept queued at the sink: ~32 ms of latency. A host choice; Xenia lets up to 64
    // frames (341 ms) queue.
    constexpr uint32_t kQueuedFrames = 6;

    std::atomic<Kernel::AudioSink*> g_sink{nullptr};

    struct Client
    {
        std::atomic<bool> active{false};
        uint32_t callback = 0;
        uint32_t wrapped_arg = 0; // guest u32 holding the callback argument
        uint32_t thread_id = 0;
        std::atomic<uint64_t> callbacks{0}, frames{0};
        bool heard = false; // a non-silent frame was submitted (logged once)
    };
    std::array<Client, kMaxClients> g_clients;
    std::mutex g_mutex; // registration

    void DriverThread(uint32_t index, PPCContext& ctx, uint8_t* base)
    {
        Client& client = g_clients[index];
        const uint32_t stack_top = ctx.r1.u32;
        constexpr auto kFramePeriod = std::chrono::nanoseconds(1'000'000'000ull * Kernel::kAudioFrameSamples / Kernel::kAudioSampleRate);
        auto next = std::chrono::steady_clock::now();
        bool logged_no_sink = false;
        while (client.active.load())
        {
            if (Kernel::GamePaused())
            {
                // Paused (game_pause.h): the title's voices stop where they are.
                Kernel::WaitWhileGamePaused();
                next = std::chrono::steady_clock::now();
            }
            if (Kernel::ClocksStopped())
            {
                // Photo Mode (game_pause.h): the world is frozen, so its sound is too. No
                // callbacks: the title's voices hold where they are and the output plays
                // silence until Photo Mode closes. Only this thread waits; the game keeps drawing.
                const auto held_from = std::chrono::steady_clock::now();
                LOG_AUDIO(INFO, "Photo Mode: render-driver client %u holds at callback #%llu", index,
                          static_cast<unsigned long long>(client.callbacks.load()));
                while (client.active.load() && Kernel::ClocksStopped() && !Kernel::GamePaused())
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                next = std::chrono::steady_clock::now();
                LOG_AUDIO(INFO, "Photo Mode: render-driver client %u resumes at callback #%llu after %.1f s", index,
                          static_cast<unsigned long long>(client.callbacks.load()),
                          std::chrono::duration<double>(next - held_from).count());
                continue;
            }
            Kernel::AudioSink* sink = g_sink.load();
            if (sink != nullptr)
            {
                if (sink->WaitForSpace(kQueuedFrames, 100) >= kQueuedFrames)
                    continue;
            }
            else
            {
                if (!logged_no_sink)
                {
                    LOG_AUDIO(WARN, "No audio output: render-driver client %u is paced by a timer and its frames dropped", index);
                    logged_no_sink = true;
                }
                next += kFramePeriod;
                const auto now = std::chrono::steady_clock::now();
                if (next < now - std::chrono::milliseconds(100))
                    next = now; // fell far behind (debugger, stall): do not burst
                std::this_thread::sleep_until(next);
            }
            if (!client.active.load())
                break;
            ctx.r1.u64 = stack_top;
            ctx.r3.u64 = client.wrapped_arg;
            ctx.ctr.u64 = client.callback; // as a bctrl would leave it (--trace-lr relies on ctr)
            PPCFunc* fn = PPC_LOOKUP_FUNC(base, client.callback);
            fn(ctx, base);
            const uint64_t n = client.callbacks.fetch_add(1) + 1;
            if (n == 1 || n % 18750 == 0) // first call, then every ~100 s
                LOG_AUDIO(INFO, "Render-driver client %u: callback #%llu, %llu frames submitted", index,
                          static_cast<unsigned long long>(n), static_cast<unsigned long long>(client.frames.load()));
        }
        LOG_AUDIO(INFO, "Render-driver client %u thread exits", index);
    }

    Client* ClientFromHandle(uint32_t handle, uint32_t* index_out)
    {
        const uint32_t index = handle & 0xFFFF;
        if ((handle & 0xFFFF0000) != kHandleTag || index >= kMaxClients || !g_clients[index].active.load())
            return nullptr;
        if (index_out != nullptr)
            *index_out = index;
        return &g_clients[index];
    }

    // Planar big-endian 6 x 256 floats -> interleaved host floats (Xenia conversion.h
    // sequential_6_BE_to_interleaved_6_LE: plane c goes to slot c).
    void Deinterleave(const uint8_t* src, float* dst)
    {
        for (uint32_t c = 0; c < Kernel::kAudioFrameChannels; ++c)
        {
            const uint8_t* plane = src + c * Kernel::kAudioFrameSamples * 4;
            for (uint32_t s = 0; s < Kernel::kAudioFrameSamples; ++s)
            {
                uint32_t bits;
                std::memcpy(&bits, plane + s * 4, 4);
                bits = (bits >> 24) | ((bits >> 8) & 0xFF00) | ((bits << 8) & 0xFF0000) | (bits << 24);
                std::memcpy(&dst[s * Kernel::kAudioFrameChannels + c], &bits, 4);
            }
        }
    }
}

namespace Kernel
{
    void SetAudioSink(AudioSink* sink)
    {
        g_sink.store(sink);
    }
}

PPC_FUNC(__imp__XAudioRegisterRenderDriverClient)
{
    (void)base;
    IMPORT_ENTER(XAudioRegisterRenderDriverClient);
    const uint32_t callback_ptr = ctx.r3.u32, driver_out = ctx.r4.u32;
    if (callback_ptr == 0 || driver_out == 0)
    {
        LOG_AUDIO(WARN, "XAudioRegisterRenderDriverClient(%08X, %08X): null pointer (lr=%08X)", callback_ptr, driver_out, uint32_t(ctx.lr));
        ctx.r3.u64 = STATUS_INVALID_PARAMETER;
        return;
    }
    const uint32_t callback = GuestMemory::Read32(callback_ptr);
    const uint32_t arg = GuestMemory::Read32(callback_ptr + 4);
    std::lock_guard lock(g_mutex);
    uint32_t index = 0;
    while (index < kMaxClients && g_clients[index].active.load())
        ++index;
    const uint32_t wrapped = index < kMaxClients ? GuestMemory::Alloc(4, 4) : 0;
    if (index == kMaxClients || wrapped == 0 || callback == 0)
    {
        LOG_AUDIO(ERROR, "XAudioRegisterRenderDriverClient: cannot register callback %08X (client %u, lr=%08X)", callback, index, uint32_t(ctx.lr));
        if (wrapped != 0)
            GuestMemory::Free(wrapped);
        ctx.r3.u64 = STATUS_NO_MEMORY;
        return;
    }
    GuestMemory::Write32(wrapped, arg);
    Client& client = g_clients[index];
    client.callback = callback;
    client.wrapped_arg = wrapped;
    client.callbacks = 0;
    client.frames = 0;
    client.active = true;
    GuestMemory::Write32(driver_out, kHandleTag | index);
    const std::string name = "XAudio render driver " + std::to_string(index);
    client.thread_id = Kernel::StartRuntimeThread(name.c_str(), [index](PPCContext& c, uint8_t* b) { DriverThread(index, c, b); });
    LOG_AUDIO(INFO, "XAudioRegisterRenderDriverClient: callback %08X arg %08X (wrapped at %08X) -> handle %08X (lr=%08X)",
              callback, arg, wrapped, kHandleTag | index, uint32_t(ctx.lr));
    ctx.r3.u64 = STATUS_SUCCESS;
}

PPC_FUNC(__imp__XAudioUnregisterRenderDriverClient)
{
    (void)base;
    IMPORT_ENTER(XAudioUnregisterRenderDriverClient);
    uint32_t index = 0;
    Client* client = ClientFromHandle(ctx.r3.u32, &index);
    if (client == nullptr)
    {
        LOG_AUDIO(WARN, "XAudioUnregisterRenderDriverClient(%08X): not a driver handle (lr=%08X)", ctx.r3.u32, uint32_t(ctx.lr));
        ctx.r3.u64 = STATUS_INVALID_PARAMETER;
        return;
    }
    // The client's thread sees `active` clear and exits after its current callback; the
    // wrapped argument is left allocated (4 bytes) since that callback may still read it.
    client->active = false;
    LOG_AUDIO(INFO, "XAudioUnregisterRenderDriverClient: client %u after %llu frames (lr=%08X)", index,
              static_cast<unsigned long long>(client->frames.load()), uint32_t(ctx.lr));
    ctx.r3.u64 = STATUS_SUCCESS;
}

PPC_FUNC(__imp__XAudioSubmitRenderDriverFrame)
{
    IMPORT_ENTER(XAudioSubmitRenderDriverFrame);
    Client* client = ClientFromHandle(ctx.r3.u32, nullptr);
    const uint32_t samples = ctx.r4.u32;
    if (client == nullptr || samples == 0)
    {
        LOG_AUDIO(WARN, "XAudioSubmitRenderDriverFrame(%08X, %08X): bad handle or samples (lr=%08X)", ctx.r3.u32, samples, uint32_t(ctx.lr));
        ctx.r3.u64 = STATUS_INVALID_PARAMETER;
        return;
    }
    const uint64_t frame_number = client->frames.fetch_add(1) + 1;
    if (!client->heard)
    {
        for (uint32_t i = 0; i < Kernel::kAudioFrameChannels * Kernel::kAudioFrameSamples && !client->heard; ++i)
            client->heard = GuestMemory::Read32(samples + i * 4) != 0;
        if (client->heard)
            LOG_AUDIO(INFO, "Render-driver frame #%llu is the first that is not silent", static_cast<unsigned long long>(frame_number));
    }
    if (Kernel::AudioSink* sink = g_sink.load())
    {
        std::array<float, Kernel::kAudioFrameChannels * Kernel::kAudioFrameSamples> frame;
        Deinterleave(base + samples, frame.data());
        sink->Submit(frame.data());
    }
    ctx.r3.u64 = STATUS_SUCCESS;
}

PPC_FUNC(__imp__XAudioGetVoiceCategoryVolumeChangeMask)
{
    (void)base;
    IMPORT_ENTER(XAudioGetVoiceCategoryVolumeChangeMask);
    // As Xenia: no category volume ever changes (the system volume settings are not modelled).
    if (ctx.r4.u32 != 0)
        GuestMemory::Write32(ctx.r4.u32, 0);
    ctx.r3.u64 = STATUS_SUCCESS;
}

PPC_FUNC(__imp__XAudioGetVoiceCategoryVolume)
{
    (void)base;
    IMPORT_ENTER(XAudioGetVoiceCategoryVolume);
    // As Xenia: every voice category plays at full volume (1.0f).
    if (ctx.r4.u32 != 0)
        GuestMemory::Write32(ctx.r4.u32, std::bit_cast<uint32_t>(1.0f));
    ctx.r3.u64 = STATUS_SUCCESS;
}
