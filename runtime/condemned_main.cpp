// Windowed runner (Phase 2): the title with an SDL3 window and the RHI (D3D12 backend). The host main
// thread pumps window events while the guest runs on its own threads; frames are presented
// on the GPU command-processor thread when it reaches each VdSwap. Options and exit codes as
// in runtime/kernel/runner.cpp (no watchdog unless --timeout is given), plus:
//   --gpu-validation   enable the RHI backend's debug/validation layer (D3D12 debug layer)
// Closing the window ends the process with exit code 0.

#include "command_processor.h"
#include "kernel_objects.h"
#include "kernel_video.h"
#include "log.h"
#include "presenter.h"
#include "runner.h"

#define SDL_MAIN_HANDLED // console program: plain main(), SDL_SetMainReady below
#include <SDL3/SDL_main.h>

#include <chrono>
#include <cstring>

#define WIN32_LEAN_AND_MEAN
#define NOGDI // wingdi.h defines ERROR, which collides with LogSeverity::ERROR
#include <windows.h>

int main(int argc, char** argv)
{
    bool gpu_validation = false;
    for (int i = 1; i < argc; i++)
        if (strcmp(argv[i], "--gpu-validation") == 0)
        {
            gpu_validation = true;
            argv[i] = argv[argc - 1]; // remove it before Runner::Load parses the rest
            argc--;
            i--;
        }

    uint32_t entry = 0;
    if (const int code = Runner::Load(argc, argv, "Condemned (windowed)", 0, &entry); code != 0)
        return code;

    SDL_SetMainReady();
    Presenter presenter;
    if (!presenter.Init(1280, 720, gpu_validation))
        return 5;
    CommandProcessor command_processor;
    command_processor.IndexImageShaders();
    Video::SetCommandSink(&command_processor);
    Video::SetSwapHandler([&](const Video::SwapInfo& swap) {
        command_processor.EndFrame(swap.index);
        presenter.OnSwap(swap);
    });

    if (!Kernel::StartMainThread(entry))
        return 1;
    const uint32_t timeout_ms = Runner::TimeoutMs();
    const auto start = std::chrono::steady_clock::now();
    for (;;)
    {
        if (!presenter.PumpEvents())
        {
            LOG_KERNEL(INFO, "Window closed; exiting");
            ExitProcess(0); // guest threads are still running; end them with the process
        }
        if (Kernel::WaitMainThread(5))
            return Runner::ReportExit();
        if (timeout_ms != INFINITE && std::chrono::steady_clock::now() - start > std::chrono::milliseconds(timeout_ms))
            Runner::ReportTimeoutAndExit();
    }
}
