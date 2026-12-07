// Phase 1 import stubs: one __imp__<Name> per xboxkrnl/xam function import of the xex
// (generated list: import_table.inc) that has no real implementation yet. Every stub logs
// lib!Name, ordinal, r3..r8 and ctx.lr (CLAUDE.md §2: no silent stubs) and returns 0 in r3.
// Imports with a real implementation (kernel_*.cpp) are emitted as CONDEMNED_IMPORT_IMPL
// by tools/gen_import_stubs.py and skipped here.

#include "imports.h"
#include "guest_memory.h"
#include "kernel_objects.h"
#include "log.h"

#include <ppc_context.h>

#include <atomic>
#include <cstring>

namespace
{
    constexpr uint32_t kLogFirstCalls = 8;    // full log line for the first N calls of each import
    constexpr uint32_t kLogEveryNth = 10000;  // then one line every Nth call

    std::atomic<uint32_t> g_unique_imports_hit{0};
    thread_local const char* g_last_import = nullptr;
    thread_local uint32_t g_last_import_lr = 0;

    // Debug watch (--watch ADDR): a guest u32 checked at every import call; a change is
    // logged with the import that observed it, which brackets the code that wrote it.
    uint32_t g_watch_addr = 0;
    uint32_t g_watch_value = 0;

    void CheckWatch(const char* name, uint32_t lr)
    {
        if (g_watch_addr == 0)
            return;
        const uint32_t v = GuestMemory::Read32(g_watch_addr);
        if (v != g_watch_value)
        {
            LOG_KERNEL(WARN, "WATCH 0x%08X: %08X -> %08X (seen on thread %u at %s, lr=%08X; previous import: %s lr=%08X)",
                       g_watch_addr, g_watch_value, v, Kernel::CurrentThreadId(), name, lr, g_last_import ? g_last_import : "(none)",
                       g_last_import_lr);
            g_watch_value = v;
        }
    }

    void LogStubCall(std::atomic<uint32_t>& counter, const char* lib, uint32_t ordinal, const char* name,
                     const PPCContext& ctx)
    {
        CheckWatch(name, uint32_t(ctx.lr));
        g_last_import = name;
        g_last_import_lr = uint32_t(ctx.lr);
        const uint32_t n = counter.fetch_add(1) + 1;
        if (n == 1)
            g_unique_imports_hit.fetch_add(1);
        if (n <= kLogFirstCalls || n % kLogEveryNth == 0)
        {
            LOG_KERNEL(WARN, "STUB %s!%s (ord 0x%03X) #%u r3=%08X r4=%08X r5=%08X r6=%08X r7=%08X r8=%08X lr=%08X -> 0",
                       lib, name, ordinal, n, ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r7.u32, ctx.r8.u32,
                       uint32_t(ctx.lr));
            if (n == kLogFirstCalls)
                LOG_KERNEL(WARN, "STUB %s!%s: further calls logged every %u", lib, name, kLogEveryNth);
        }
    }
}

#define CONDEMNED_IMPORT_FUNC(lib, ordinal, Name, thunk)                         \
    namespace { std::atomic<uint32_t> g_calls_##Name{0}; }                       \
    PPC_FUNC(__imp__##Name)                                                      \
    {                                                                            \
        (void)base;                                                              \
        LogStubCall(g_calls_##Name, #lib, ordinal, #Name, ctx);                  \
        ctx.r3.u64 = 0;                                                          \
    }
#define CONDEMNED_IMPORT_VAR(lib, ordinal, Name, record)
#define CONDEMNED_IMPORT_IMPL(lib, ordinal, Name, thunk) // defined in kernel_*.cpp
#include "import_table.inc"
#undef CONDEMNED_IMPORT_FUNC
#undef CONDEMNED_IMPORT_VAR
#undef CONDEMNED_IMPORT_IMPL

namespace Imports
{
    void InstallVariableImports()
    {
        // A variable import's record slot receives the guest address of the exported
        // variable. The real kernel objects are not modelled yet: each gets a zeroed
        // placeholder block so reads are well-defined and show up as 0 in traces.
        constexpr uint32_t kPlaceholderSize = 0x100;
#define CONDEMNED_IMPORT_FUNC(lib, ordinal, Name, thunk)
#define CONDEMNED_IMPORT_IMPL(lib, ordinal, Name, thunk)
#define CONDEMNED_IMPORT_VAR(lib, ordinal, Name, record)                                              \
        {                                                                                             \
            const uint32_t block = GuestMemory::Alloc(kPlaceholderSize, 16);                          \
            GuestMemory::Write32(record, block);                                                      \
            LOG_KERNEL(WARN, "VAR  %s!%s (ord 0x%03X): record 0x%08X -> zeroed placeholder 0x%08X",    \
                       #lib, #Name, ordinal, uint32_t(record), block);                                \
            if (strcmp(#Name, "KeTimeStampBundle") == 0)                                              \
                Kernel::StartTimeStampBundle(block);                                                  \
        }
#include "import_table.inc"
#undef CONDEMNED_IMPORT_FUNC
#undef CONDEMNED_IMPORT_VAR
#undef CONDEMNED_IMPORT_IMPL
    }

    void NoteCall(const char* name, uint32_t lr)
    {
        CheckWatch(name, lr);
        g_last_import = name;
        g_last_import_lr = lr;
    }

    void SetWatch(uint32_t guest_addr)
    {
        g_watch_addr = guest_addr;
        g_watch_value = guest_addr != 0 ? GuestMemory::Read32(guest_addr) : 0;
        LOG_KERNEL(INFO, "WATCH 0x%08X = %08X", guest_addr, g_watch_value);
    }

    const char* LastImport(uint32_t* lr)
    {
        if (lr != nullptr)
            *lr = g_last_import_lr;
        return g_last_import;
    }

    uint32_t UniqueImportsHit()
    {
        return g_unique_imports_hit.load();
    }
}
