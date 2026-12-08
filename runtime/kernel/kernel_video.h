#pragma once
// Video kernel calls (kernel_video.cpp): hooks for the renderer.

#include <cstdint>
#include <functional>

namespace Video
{
    struct SwapInfo
    {
        uint64_t index; // 1-based VdSwap number
    };

    // Called on the GPU command-processor thread when it reaches the swap packet that VdSwap
    // put in the command stream, i.e. in GPU order after the frame's rendering commands.
    // Set before the title starts; the headless runner sets none.
    using SwapHandler = std::function<void(const SwapInfo&)>;
    void SetSwapHandler(SwapHandler handler);

    // Writes the 0x30-byte X_VIDEO_MODE of the presented mode (kernel_video_info.cpp); shared
    // by VdQueryVideoMode and xam's XGetVideoMode.
    void WriteVideoModeForXam(uint32_t mode);

    // Guest GPU register file (CLAUDE.md naming: Xenos register index n lives at guest
    // kRegisterBase + 4n, big-endian). Type-0/1 packets and the title's direct stores write it.
    constexpr uint32_t kRegisterBase = 0x7FC80000;
    constexpr uint32_t kRegisterCount = 0x8000;
    uint32_t ReadRegister(uint32_t index);
    void WriteRegister(uint32_t index, uint32_t value);

    // Rendering side of the command processor. The kernel's packet loop executes the packets
    // with CPU-visible effects itself (indirect buffers, register and memory writes, fences,
    // interrupts, waits, predication) and passes every other type-3 packet that is not
    // predicated off to the sink: draws, shader loads, constants. Without a sink (headless
    // runner, "null GPU") those packets are skipped. Called on the command-processor thread.
    class CommandSink
    {
    public:
        virtual ~CommandSink() = default;
        // data[0..count) = the packet's data dwords (host order).
        virtual void ExecutePacket(uint32_t opcode, const uint32_t* data, uint32_t count) = 0;
    };
    // Set before the title starts (the sink must outlive the process's GPU use).
    void SetCommandSink(CommandSink* sink);
}