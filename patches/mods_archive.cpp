// /mods/ override for files inside the title's .Arch00 archives.
//
// The title's file manager (sub_822088D8: r3 = manager, r4 = path) walks its list of sources
// (manager +44 .. +48, 8 bytes each: {type, object}) and returns the first stream it gets:
//     type 0: archive   -> sub_8225A3B0(archive, path)
//     type 1: directory -> sub_82259168(directory, path): formats "<dir>\<path>" (format at
//             0x82009000) and opens it with sub_8225BC20
// Both return the same stream interface (a pointer the caller reads through its vtable), or 0.
//
// sub_8225A3B0 looks the path up in the archive's table (sub_82259E78: folder part up to the
// last '\' or '/', then a binary search of the folder's files) and returns a sub-stream of the
// archive file (stored data) or a decompressing stream (sub_82269518; 1317 of the 1318 files
// in Layer0.Arch00 are compressed).
//
// The hook runs first: if <mods dir>\<path> exists it returns the title's own loose-file stream
// for it, sub_8225BC20("d:\<path>"), exactly as a directory source would; the VFS resolves
// d:\<path> to the mod file (vfs.cpp). Otherwise, or if that open fails, the archive is
// searched as before. Every archive source asks the hook first, so a mod file wins over all
// archives, and a mod file whose path is in no archive is found too.
//
// The mods directory: mods\ next to the executable, or --mods-dir (condemned_main.cpp).

#include "log.h"
#include "vfs.h"

#include <ppc_recomp_shared.h>

#include <mutex>
#include <set>
#include <string>

extern "C" void __imp__sub_8225A3B0(PPCContext& ctx, uint8_t* base);
extern "C" void __imp__sub_8225BC20(PPCContext& ctx, uint8_t* base);

namespace
{
    constexpr size_t kMaxPath = 260; // the title's own path buffers are 261 bytes (sub_82259168)
    // Guest stack used for the path string: below the caller's frame, above the frame
    // sub_8225BC20 and its callees build under the new r1.
    constexpr uint32_t kStackReserve = 0x200;
    constexpr uint32_t kStringOffset = 0x100;

    std::string ReadGuestString(const uint8_t* base, uint32_t address)
    {
        std::string s;
        if (address == 0)
            return s;
        for (size_t i = 0; i <= kMaxPath; i++)
        {
            const char c = static_cast<char>(base[address + i]);
            if (c == 0)
                return s;
            s.push_back(c);
        }
        return {}; // unterminated or too long: not a path we can replace
    }

    std::mutex g_reported_mutex;
    std::set<std::string> g_reported;
}

// Archive source: open the file `path` (r4) in archive r3 -> stream or 0.
PPC_FUNC(sub_8225A3B0)
{
    std::string path = ReadGuestString(base, ctx.r4.u32);
    while (!path.empty() && (path.front() == '\\' || path.front() == '/'))
        path.erase(0, 1);
    if (path.empty() || path.find(':') != std::string::npos || !Vfs::HasModFile(path))
    {
        __imp__sub_8225A3B0(ctx, base);
        return;
    }

    const std::string guest_path = "d:\\" + path;
    const PPCRegister archive = ctx.r3, name = ctx.r4, stack = ctx.r1;
    const uint32_t new_sp = stack.u32 - kStackReserve;
    const uint32_t buffer = new_sp + kStringOffset;
    PPC_STORE_U32(new_sp, stack.u32); // back chain, as stwu would leave it
    for (size_t i = 0; i < guest_path.size(); i++)
        PPC_STORE_U8(buffer + i, static_cast<uint8_t>(guest_path[i]));
    PPC_STORE_U8(buffer + guest_path.size(), 0);
    ctx.r1.u32 = new_sp;
    ctx.r3.u32 = buffer;
    __imp__sub_8225BC20(ctx, base);
    ctx.r1 = stack;
    const uint32_t stream = ctx.r3.u32;

    bool first = false;
    {
        std::lock_guard lock(g_reported_mutex);
        first = g_reported.insert(path).second;
    }
    if (stream != 0)
    {
        if (first)
            LOG_PATCH(INFO, "Archive file %s: replaced by the mod file (stream %08X)", path.c_str(), stream);
        return;
    }
    if (first)
        LOG_PATCH(WARN, "Archive file %s: the mod file could not be opened; using the archive", path.c_str());
    ctx.r3 = archive;
    ctx.r4 = name;
    __imp__sub_8225A3B0(ctx, base);
}
