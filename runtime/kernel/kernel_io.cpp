// File-system entry points and debug output, ahead of the real VFS (CLAUDE.md §5.2).
// For now, opening or querying any path logs the guest path and reports "not found", so
// the game sees an honest failure instead of a success with no handle. The paths logged
// here are the input for the VFS mapping (game:\, d:\, cache:\ -> local directories).
//
// Signatures and the OBJECT_ATTRIBUTES / ANSI_STRING layouts follow Xenia's xboxkrnl
// implementation and match the boot-log arguments (attributes pointer in r5 for
// NtCreateFile, in r3 for NtQueryFullAttributesFile).

#include "guest_memory.h"
#include "imports.h"
#include "log.h"

#include <ppc_context.h>

#include <cstring>
#include <string>

#define WIN32_LEAN_AND_MEAN
#define NOGDI // wingdi.h defines ERROR, which collides with LogSeverity::ERROR
#include <windows.h>

namespace
{
    constexpr uint32_t X_STATUS_OBJECT_NAME_NOT_FOUND = 0xC0000034;

    uint16_t Read16(uint32_t addr)
    {
        const uint8_t* p = GuestMemory::Base() + addr;
        return uint16_t((p[0] << 8) | p[1]);
    }

    // OBJECT_ATTRIBUTES: be32 root_directory, be32 name (ANSI_STRING*), be32 attributes.
    // ANSI_STRING: be16 Length, be16 MaximumLength, be32 Buffer.
    std::string ObjectAttributesPath(uint32_t obj_attrs)
    {
        if (obj_attrs == 0)
            return "(null attributes)";
        const uint32_t name = GuestMemory::Read32(obj_attrs + 4);
        if (name == 0)
            return "(null name)";
        const uint16_t len = Read16(name);
        const uint32_t buf = GuestMemory::Read32(name + 4);
        if (buf == 0)
            return "(null buffer)";
        std::string path(reinterpret_cast<const char*>(GuestMemory::Base() + buf), len);
        const uint32_t root = GuestMemory::Read32(obj_attrs);
        if (root != 0)
            path = "<root " + std::to_string(root) + ">\\" + path;
        return path;
    }

    std::string GuestCString(uint32_t addr, size_t max = 512)
    {
        if (addr == 0)
            return "(null)";
        const char* s = reinterpret_cast<const char*>(GuestMemory::Base() + addr);
        return std::string(s, strnlen(s, max));
    }
}

// NtCreateFile(u32* handle_out, u32 desired_access, OBJECT_ATTRIBUTES* attrs, IO_STATUS_BLOCK* io_status,
//              u64* allocation_size, u32 file_attributes, u32 share_access, u32 creation_disposition)
PPC_FUNC(__imp__NtCreateFile)
{
    (void)base;
    IMPORT_ENTER(NtCreateFile);
    const std::string path = ObjectAttributesPath(ctx.r5.u32);
    LOG_KERNEL(WARN, "NtCreateFile \"%s\" access=%08X disposition=%u -> NOT FOUND (no VFS yet, lr=%08X)", path.c_str(),
               ctx.r4.u32, ctx.r10.u32, uint32_t(ctx.lr));
    if (ctx.r3.u32 != 0)
        GuestMemory::Write32(ctx.r3.u32, 0);
    ctx.r3.u64 = X_STATUS_OBJECT_NAME_NOT_FOUND;
}

// NtOpenFile(u32* handle_out, u32 desired_access, OBJECT_ATTRIBUTES* attrs, IO_STATUS_BLOCK* io_status,
//            u32 share_access, u32 open_options)
PPC_FUNC(__imp__NtOpenFile)
{
    (void)base;
    IMPORT_ENTER(NtOpenFile);
    const std::string path = ObjectAttributesPath(ctx.r5.u32);
    LOG_KERNEL(WARN, "NtOpenFile \"%s\" access=%08X -> NOT FOUND (no VFS yet, lr=%08X)", path.c_str(), ctx.r4.u32,
               uint32_t(ctx.lr));
    if (ctx.r3.u32 != 0)
        GuestMemory::Write32(ctx.r3.u32, 0);
    ctx.r3.u64 = X_STATUS_OBJECT_NAME_NOT_FOUND;
}

// NtQueryFullAttributesFile(OBJECT_ATTRIBUTES* attrs, X_FILE_NETWORK_OPEN_INFORMATION* info)
PPC_FUNC(__imp__NtQueryFullAttributesFile)
{
    (void)base;
    IMPORT_ENTER(NtQueryFullAttributesFile);
    const std::string path = ObjectAttributesPath(ctx.r3.u32);
    LOG_KERNEL(WARN, "NtQueryFullAttributesFile \"%s\" -> NOT FOUND (no VFS yet, lr=%08X)", path.c_str(),
               uint32_t(ctx.lr));
    ctx.r3.u64 = X_STATUS_OBJECT_NAME_NOT_FOUND;
}

// DbgPrint(const char* format, ...): log the format string and the first register args.
PPC_FUNC(__imp__DbgPrint)
{
    (void)base;
    IMPORT_ENTER(DbgPrint);
    std::string fmt = GuestCString(ctx.r3.u32);
    while (!fmt.empty() && (fmt.back() == '\n' || fmt.back() == '\r'))
        fmt.pop_back();
    LOG_KERNEL(INFO, "DbgPrint: \"%s\" args r4=%08X r5=%08X r6=%08X r7=%08X (lr=%08X)", fmt.c_str(), ctx.r4.u32,
               ctx.r5.u32, ctx.r6.u32, ctx.r7.u32, uint32_t(ctx.lr));
    ctx.r3.u64 = 0;
}
