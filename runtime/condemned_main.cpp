// Windowed runner (Phase 2): the title with an SDL3 window and the RHI (D3D12 backend). The host main
// thread pumps window events while the guest runs on its own threads; frames are presented
// on the GPU command-processor thread when it reaches each VdSwap. Options and exit codes as
// in runtime/kernel/runner.cpp (no watchdog unless --timeout is given), plus:
//   --gpu-validation   enable the RHI backend's debug/validation layer (D3D12 debug layer)
//   --trace-draws N[@F] log every draw's GPU state for N frames, from frame F (default 0)
//   --shader-dump DIR  write each translated shader's HLSL to DIR
//   --show-resolve A   present the resolve target at guest address A (hex) instead of the frame
//   --show-draw N      present the logical render target as it is after draw N of each frame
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
#include <cstdlib>
#include <cstring>

#define WIN32_LEAN_AND_MEAN
#define NOGDI // wingdi.h defines ERROR, which collides with LogSeverity::ERROR
#include <windows.h>

int main(int argc, char** argv)
{
    // Options of the windowed runner only: removed before Runner::Load parses the rest.
    bool gpu_validation = false;
    uint32_t trace_draw_frames = 0, trace_draw_first = 0;
    const char* shader_dump_dir = "";
    uint32_t show_resolve = 0, show_draw = 0;
    for (int i = 1; i < argc;)
    {
        int consumed = 0;
        if (strcmp(argv[i], "--gpu-validation") == 0)
            gpu_validation = true, consumed = 1;
        else if (strcmp(argv[i], "--trace-draws") == 0 && i + 1 < argc)
        {
            char* end = nullptr;
            trace_draw_frames = uint32_t(strtoul(argv[i + 1], &end, 10));
            if (*end == '@')
                trace_draw_first = uint32_t(strtoul(end + 1, nullptr, 10));
            consumed = 2;
        }
        else if (strcmp(argv[i], "--shader-dump") == 0 && i + 1 < argc)
            shader_dump_dir = argv[i + 1], consumed = 2;
        else if (strcmp(argv[i], "--show-resolve") == 0 && i + 1 < argc)
            show_resolve = uint32_t(strtoul(argv[i + 1], nullptr, 16)), consumed = 2;
        else if (strcmp(argv[i], "--show-draw") == 0 && i + 1 < argc)
            show_draw = uint32_t(strtoul(argv[i + 1], nullptr, 10)), consumed = 2;
        if (consumed == 0)
        {
            i++;
            continue;
        }
        for (int k = i; k + consumed < argc; k++)
            argv[k] = argv[k + consumed];
        argc -= consumed;
    }

    uint32_t entry = 0;
    if (const int code = Runner::Load(argc, argv, "Condemned (windowed)", 0, &entry); code != 0)
        return code;

    SDL_SetMainReady();
    Presenter presenter;
    if (!presenter.Init(1280, 720, gpu_validation))
        return 5;
    CommandProcessor command_processor(&presenter.GetDevice());
    command_processor.SetDrawTrace(trace_draw_frames, trace_draw_first);
    command_processor.SetShaderDumpDir(shader_dump_dir);
    command_processor.SetShowResolve(show_resolve);
    command_processor.SetShowDraw(show_draw);
    command_processor.IndexImageShaders();
    Video::SetCommandSink(&command_processor);
    Video::SetSwapHandler([&](const Video::SwapInfo& swap) {
        command_processor.EndFrame(swap.index);
        presenter.OnSwap(swap, command_processor.FrontBuffer());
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
