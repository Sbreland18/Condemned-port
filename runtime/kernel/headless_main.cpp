// Phase 1 headless runner: runs the title with no window, renderer, audio or input. The null
// GPU (kernel_video.cpp) executes only the command-stream side effects the title waits for.
// Used by the boot ctests (runtime/CMakeLists.txt). Options and exit codes: runner.cpp.

#include "kernel_objects.h"
#include "runner.h"

int main(int argc, char** argv)
{
    uint32_t entry = 0;
    if (const int code = Runner::Load(argc, argv, "CondemnedHeadless", 30, &entry); code != 0)
        return code;
    if (!Kernel::RunMainThread(entry, Runner::TimeoutMs()))
        Runner::ReportTimeoutAndExit();
    return Runner::ReportExit();
}