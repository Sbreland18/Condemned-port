// Phase 1 headless runner: load default_unpacked.xex into guest memory, install the
// recompiled function table and import stubs, then run the entry point (_xstart) on a
// host thread with a large stack. No window, GPU, audio or input.
//
// Usage: CondemnedHeadless [path\to\default_unpacked.xex] [--log boot.log] [--timeout seconds] [--trace]
//                         [--game-dir source/extracted] [--watch hexaddr]

#include "guest_memory.h"
#include "imports.h"
#include "vfs.h"
#include "log.h"

#include <ppc_recomp_shared.h>

#include <cstdlib>
#include <cstring>
#include <string>

#define WIN32_LEAN_AND_MEAN
#define NOGDI // wingdi.h defines ERROR, which collides with LogSeverity::ERROR
#include <windows.h>

namespace
{
    constexpr uint32_t kGuestStackSize = 1 * 1024 * 1024;  // main guest thread stack
    constexpr uint32_t kGuestR13BlockSize = 0x2000;        // placeholder for the r13 block (see Run)
    constexpr SIZE_T kHostStackSize = 256ull * 1024 * 1024; // recompiled code recurses on the host stack

    PPCContext* g_main_ctx = nullptr;

    void LogContext(const char* why)
    {
        uint32_t last_lr = 0;
        const char* last = Imports::LastImport(&last_lr);
        LOG_KERNEL(ERROR, "%s", why);
        LOG_KERNEL(ERROR, "  last import on this thread: %s (lr=%08X); distinct imports hit: %u",
                   last != nullptr ? last : "(none)", last_lr, Imports::UniqueImportsHit());
        if (g_main_ctx != nullptr)
        {
            const PPCContext& c = *g_main_ctx;
            LOG_KERNEL(ERROR, "  main ctx: lr=%08X ctr=%08X r1=%08X r3=%08X r4=%08X r5=%08X r13=%08X r31=%08X",
                       uint32_t(c.lr), c.ctr.u32, c.r1.u32, c.r3.u32, c.r4.u32, c.r5.u32, c.r13.u32, c.r31.u32);
        }
    }

    // Indirect call/branch to an address with no recompiled function.
    void UnmappedIndirectCall(PPCContext& ctx, uint8_t* base)
    {
        (void)base;
        LOG_KERNEL(ERROR, "Indirect call to unmapped guest address ctr=%08X (lr=%08X)", ctx.ctr.u32, uint32_t(ctx.lr));
        LogContext("Aborting: unmapped indirect call");
        ExitProcess(3);
    }

    LONG CALLBACK CrashHandler(EXCEPTION_POINTERS* info)
    {
        const EXCEPTION_RECORD* r = info->ExceptionRecord;
        const DWORD code = r->ExceptionCode;
        // Only report real faults; leave C++ exceptions, debug output etc. alone.
        if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_ILLEGAL_INSTRUCTION &&
            code != EXCEPTION_STACK_OVERFLOW && code != EXCEPTION_INT_DIVIDE_BY_ZERO &&
            code != EXCEPTION_PRIV_INSTRUCTION)
            return EXCEPTION_CONTINUE_SEARCH;

        char what[256];
        if (code == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2)
        {
            const auto* addr = reinterpret_cast<const uint8_t*>(r->ExceptionInformation[1]);
            const char* op = r->ExceptionInformation[0] == 0 ? "read" : r->ExceptionInformation[0] == 1 ? "write" : "execute";
            if (GuestMemory::IsGuestPointer(addr))
                snprintf(what, sizeof(what), "Access violation (%s) at guest 0x%08X, host rip %p", op,
                         GuestMemory::HostToGuest(addr), r->ExceptionAddress);
            else
                snprintf(what, sizeof(what), "Access violation (%s) at host %p (outside guest space), host rip %p", op,
                         static_cast<const void*>(addr), r->ExceptionAddress);
        }
        else
        {
            snprintf(what, sizeof(what), "Exception 0x%08lX at host rip %p", code, r->ExceptionAddress);
        }
        const auto rip = reinterpret_cast<uintptr_t>(r->ExceptionAddress);
        const auto module = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        LOG_KERNEL(ERROR, "  host rip = exe+0x%llX (symbolize with llvm-symbolizer --obj=CondemnedHeadless.exe)",
                   static_cast<unsigned long long>(rip - module));
        LogContext(what);
        ExitProcess(2);
    }

    DWORD WINAPI GuestMainThread(LPVOID param)
    {
        const uint32_t entry = *static_cast<uint32_t*>(param);
        uint8_t* base = GuestMemory::Base();

        auto* ctx = static_cast<PPCContext*>(_aligned_malloc(sizeof(PPCContext), alignof(PPCContext)));
        memset(static_cast<void*>(ctx), 0, sizeof(PPCContext));
        ctx->msr = 0x200A000; // memset cleared the default member initializer (ppc_context.h)
        g_main_ctx = ctx;

        const uint32_t stack = GuestMemory::Alloc(kGuestStackSize, 0x1000);
        ctx->r1.u64 = stack + kGuestStackSize - 0x100;

        // On the console r13 points at the processor control region, which code reads
        // through fixed offsets (TLS, current thread). Its layout is not modelled yet;
        // a zeroed block gives deterministic reads until boot logs show which fields matter.
        const uint32_t r13_block = GuestMemory::Alloc(kGuestR13BlockSize, 0x1000);
        ctx->r13.u64 = r13_block;
        ctx->fpscr.loadFromHost();

        LOG_KERNEL(INFO, "Guest main thread: stack 0x%08X-0x%08X r1=%08X, r13 placeholder block 0x%08X (zeroed)", stack,
                   stack + kGuestStackSize, ctx->r1.u32, r13_block);

        PPCFunc* fn = PPC_LOOKUP_FUNC(base, entry);
        LOG_KERNEL(INFO, "Calling entry point 0x%08X", entry);
        fn(*ctx, base);
        LOG_KERNEL(INFO, "Entry point returned: r3=%08X", ctx->r3.u32);
        return 0;
    }
}

int main(int argc, char** argv)
{
    std::string xex = "source/default_unpacked.xex";
    std::string log_path;
    DWORD timeout_ms = 30000;
    std::string game_dir = "source/extracted";
    uint32_t watch = 0;
    for (int i = 1; i < argc; i++)
    {
        if (strcmp(argv[i], "--log") == 0 && i + 1 < argc)
            log_path = argv[++i];
        else if (strcmp(argv[i], "--game-dir") == 0 && i + 1 < argc)
            game_dir = argv[++i];
        else if (strcmp(argv[i], "--watch") == 0 && i + 1 < argc)
            watch = uint32_t(strtoul(argv[++i], nullptr, 16));
        else if (strcmp(argv[i], "--trace") == 0)
            LogSetMinSeverity(LogSeverity::TRACE);
        else if (strcmp(argv[i], "--timeout") == 0 && i + 1 < argc)
            timeout_ms = DWORD(strtoul(argv[++i], nullptr, 10) * 1000);
        else
            xex = argv[i];
    }
    if (!log_path.empty())
        LogOpenFile(log_path.c_str());

    LOG_KERNEL(INFO, "CondemnedHeadless (phase 1): %s", xex.c_str());
    AddVectoredExceptionHandler(1, CrashHandler);

    Vfs::SetGameDirectory(game_dir);
    if (!GuestMemory::Init())
        return 1;
    uint32_t entry = GuestMemory::LoadXex(xex);
    if (entry == 0)
        return 1;
    GuestMemory::InstallFunctionTable(PPCFuncMappings, UnmappedIndirectCall);
    Imports::InstallVariableImports();
    if (watch != 0)
        Imports::SetWatch(watch);

    HANDLE thread = CreateThread(nullptr, kHostStackSize, GuestMainThread, &entry, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (thread == nullptr)
    {
        LOG_KERNEL(ERROR, "CreateThread failed (%lu)", GetLastError());
        return 1;
    }
    if (WaitForSingleObject(thread, timeout_ms) == WAIT_TIMEOUT)
    {
        LogContext("Watchdog: guest main thread still running after timeout (hang or main loop?)");
        LOG_KERNEL(INFO, "Stopping after %lu s", timeout_ms / 1000);
        ExitProcess(4);
    }
    LOG_KERNEL(INFO, "Guest main thread exited; distinct imports hit: %u", Imports::UniqueImportsHit());
    return 0;
}
