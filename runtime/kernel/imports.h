#pragma once
#include <cstdint>

namespace Imports
{
    // Point every variable-import record at a zeroed placeholder block (logged).
    void InstallVariableImports();

    // Record a call to an implemented import (for crash reports).
    void NoteCall(const char* name, uint32_t lr);

    // Debug: log every change of the guest u32 at guest_addr, checked at each import call.
    void SetWatch(uint32_t guest_addr);

    // Name and caller lr of the last import called on this thread (nullptr if none).
    const char* LastImport(uint32_t* lr);

    // Number of distinct stubbed imports called at least once.
    uint32_t UniqueImportsHit();
}

// Start of every implemented import: remember it for crash reports and trace-log the call.
#define IMPORT_ENTER(Name)                                                                          \
    do {                                                                                            \
        Imports::NoteCall(#Name, uint32_t(ctx.lr));                                                 \
        LOG_KERNEL(TRACE, "%s r3=%08X r4=%08X r5=%08X r6=%08X lr=%08X", #Name, ctx.r3.u32, ctx.r4.u32, \
                   ctx.r5.u32, ctx.r6.u32, uint32_t(ctx.lr));                                       \
    } while (0)

namespace Kernel
{
    // Start refreshing the KeTimeStampBundle variable import at guest lock (kernel_core.cpp).
    void StartTimeStampBundle(uint32_t block);
}
