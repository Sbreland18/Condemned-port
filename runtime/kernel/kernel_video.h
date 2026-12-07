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
}