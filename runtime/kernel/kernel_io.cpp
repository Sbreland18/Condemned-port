// File-system kernel calls on top of the minimal VFS (vfs.h), plus DbgPrint.
// Phase 1 scope: synchronous I/O; the disc (d:\, game:\) is read-only, d:\Save is writable.
//
// Signatures and guest layouts follow Xenia's xboxkrnl implementation and match the
// boot-log arguments (e.g. NtCreateFile attributes in r5, NtReadFile IO_STATUS_BLOCK in r7,
// NtQueryInformationFile length 0x38 for class 0x22). Guest layouts used here:
//   OBJECT_ATTRIBUTES : be32 root_directory, be32 name (ANSI_STRING*), be32 attributes
//   ANSI_STRING       : be16 length, be16 maximum_length, be32 buffer
//   IO_STATUS_BLOCK   : be32 status, be32 information
//   FILE_NETWORK_OPEN_INFORMATION (0x38): be64 creation, last_access, last_write, change,
//                       allocation_size, end_of_file; be32 attributes; 4 bytes padding
//   FILE_STANDARD_INFORMATION (0x18): be64 allocation_size, end_of_file; be32 links;
//                       u8 delete_pending, u8 directory; 2 bytes padding
//   FILE_POSITION_INFORMATION (8): be64 current_byte_offset

#include "guest_memory.h"
#include "imports.h"
#include "kernel_objects.h"
#include "log.h"
#include "vfs.h"
#include "xam_common.h"

#include <ppc_context.h>

#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#define NOGDI // wingdi.h defines ERROR, which collides with LogSeverity::ERROR
#include <windows.h>

namespace
{
    constexpr uint32_t X_STATUS_SUCCESS = 0x00000000;
    constexpr uint32_t X_STATUS_INVALID_INFO_CLASS = 0xC0000003;
    constexpr uint32_t X_STATUS_INFO_LENGTH_MISMATCH = 0xC0000004;
    constexpr uint32_t X_STATUS_INVALID_HANDLE = 0xC0000008;
    constexpr uint32_t X_STATUS_END_OF_FILE = 0xC0000011;
    constexpr uint32_t X_STATUS_ACCESS_DENIED = 0xC0000022;
    constexpr uint32_t X_STATUS_OBJECT_NAME_NOT_FOUND = 0xC0000034;
    constexpr uint32_t X_STATUS_OBJECT_PATH_NOT_FOUND = 0xC000003A;

    // Creation dispositions; the disc is read-only, so only "open existing" variants work.
    constexpr uint32_t X_FILE_SUPERSEDE = 0;
    constexpr uint32_t X_FILE_OPEN = 1;
    constexpr uint32_t X_FILE_CREATE = 2;
    constexpr uint32_t X_FILE_OPEN_IF = 3;
    constexpr uint32_t X_FILE_OVERWRITE = 4;
    constexpr uint32_t X_FILE_OVERWRITE_IF = 5;
    // IO_STATUS_BLOCK.information after an open
    constexpr uint32_t X_FILE_OPENED = 1;
    constexpr uint32_t X_FILE_CREATED = 2;
    constexpr uint32_t X_FILE_OVERWRITTEN = 3;
    constexpr uint32_t X_FILE_DIRECTORY_FILE = 0x1; // create option
    constexpr uint32_t X_STATUS_OBJECT_NAME_COLLISION = 0xC0000035;

    constexpr uint32_t X_FileStandardInformation = 5;
    constexpr uint32_t X_FilePositionInformation = 14;
    constexpr uint32_t X_FileNetworkOpenInformation = 34;

    // Guest handle values for files: a runtime choice (non-zero, 4-aligned, far from the
    // pseudo handles -1/-2). Not a console value.
    constexpr uint32_t kFirstFileHandle = 0xF8000004;

    struct HostFile
    {
        HANDLE handle = INVALID_HANDLE_VALUE;
        bool directory = false;
        bool writable = false;
        uint64_t position = 0;
        std::string guest_path;
        std::filesystem::path host_path;

        // Directory enumeration state (NtQueryDirectoryFile).
        bool enumerated = false;
        std::vector<WIN32_FIND_DATAW> entries;
        size_t next_entry = 0;

        ~HostFile()
        {
            if (handle != INVALID_HANDLE_VALUE)
                CloseHandle(handle);
        }
    };

    std::mutex g_files_mutex;
    std::unordered_map<uint32_t, std::shared_ptr<HostFile>> g_files;
    uint32_t g_next_handle = kFirstFileHandle;

    std::shared_ptr<HostFile> LookupFile(uint32_t handle)
    {
        std::lock_guard lock(g_files_mutex);
        auto it = g_files.find(handle);
        return it == g_files.end() ? nullptr : it->second;
    }

    uint16_t Read16(uint32_t addr)
    {
        const uint8_t* p = GuestMemory::Base() + addr;
        return uint16_t((p[0] << 8) | p[1]);
    }

    uint64_t Read64(uint32_t addr)
    {
        return (uint64_t(GuestMemory::Read32(addr)) << 32) | GuestMemory::Read32(addr + 4);
    }

    // Path named by an OBJECT_ATTRIBUTES. Absolute guest paths ("d:\x") are used as they
    // are; a root directory handle that is one of our file handles is prefixed.
    std::string ObjectAttributesPath(uint32_t obj_attrs)
    {
        if (obj_attrs == 0)
            return {};
        const uint32_t name = GuestMemory::Read32(obj_attrs + 4);
        if (name == 0)
            return {};
        const uint16_t len = Read16(name);
        const uint32_t buf = GuestMemory::Read32(name + 4);
        if (buf == 0)
            return {};
        std::string path(reinterpret_cast<const char*>(GuestMemory::Base() + buf), len);
        const uint32_t root = GuestMemory::Read32(obj_attrs);
        if (auto dir = LookupFile(root); dir != nullptr && dir->directory)
            path = dir->guest_path + "\\" + path;
        // Other root values (boot log: 0xFFFFFFFD with "d:\..." names) carry no prefix.
        return path;
    }

    void SetIoStatus(uint32_t io_status, uint32_t status, uint32_t information)
    {
        if (io_status == 0)
            return;
        GuestMemory::Write32(io_status, status);
        GuestMemory::Write32(io_status + 4, information);
    }

    uint64_t FileTimeToU64(const FILETIME& ft)
    {
        return (uint64_t(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
    }

    // Fill a FILE_NETWORK_OPEN_INFORMATION (0x38 bytes) from host attribute data.
    void WriteNetworkOpenInfo(uint32_t info, const WIN32_FILE_ATTRIBUTE_DATA& a)
    {
        const uint64_t size = (uint64_t(a.nFileSizeHigh) << 32) | a.nFileSizeLow;
        GuestMemory::Write64(info + 0x00, FileTimeToU64(a.ftCreationTime));
        GuestMemory::Write64(info + 0x08, FileTimeToU64(a.ftLastAccessTime));
        GuestMemory::Write64(info + 0x10, FileTimeToU64(a.ftLastWriteTime));
        GuestMemory::Write64(info + 0x18, FileTimeToU64(a.ftLastWriteTime)); // change time
        GuestMemory::Write64(info + 0x20, size);                              // allocation size
        GuestMemory::Write64(info + 0x28, size);                              // end of file
        // Only directory/read-only/normal bits are meaningful for the disc.
        uint32_t attrs = a.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_READONLY);
        if (attrs == 0)
            attrs = FILE_ATTRIBUTE_NORMAL;
        GuestMemory::Write32(info + 0x30, attrs);
        GuestMemory::Write32(info + 0x34, 0);
    }

    // Shared body of NtCreateFile / NtOpenFile. `options` are the NT create options
    // (FILE_DIRECTORY_FILE = 1 creates/opens a directory).
    uint32_t OpenFile(const char* api, uint32_t handle_out, uint32_t access, uint32_t obj_attrs, uint32_t io_status,
                      uint32_t disposition, uint32_t options, uint32_t lr)
    {
        if (handle_out != 0)
            GuestMemory::Write32(handle_out, 0);
        const std::string guest_path = ObjectAttributesPath(obj_attrs);
        std::filesystem::path host;
        bool writable = false;
        if (guest_path.empty() || !Vfs::Resolve(guest_path, host, &writable))
        {
            LOG_KERNEL(WARN, "%s \"%s\" -> path not found (lr=%08X)", api, guest_path.c_str(), lr);
            SetIoStatus(io_status, X_STATUS_OBJECT_PATH_NOT_FOUND, 0);
            return X_STATUS_OBJECT_PATH_NOT_FOUND;
        }
        const bool opens_existing_only = disposition == X_FILE_OPEN;
        if (!writable && disposition != X_FILE_OPEN && disposition != X_FILE_OPEN_IF)
        {
            LOG_KERNEL(WARN, "%s \"%s\" disposition %u on read-only disc -> access denied (lr=%08X)", api,
                       guest_path.c_str(), disposition, lr);
            SetIoStatus(io_status, X_STATUS_ACCESS_DENIED, 0);
            return X_STATUS_ACCESS_DENIED;
        }

        DWORD attrs = GetFileAttributesW(host.c_str());
        const bool exists = attrs != INVALID_FILE_ATTRIBUTES;
        uint32_t information = X_FILE_OPENED;
        if (!exists && (!writable || opens_existing_only))
        {
            LOG_KERNEL(INFO, "%s \"%s\" -> not found (lr=%08X)", api, guest_path.c_str(), lr);
            SetIoStatus(io_status, X_STATUS_OBJECT_NAME_NOT_FOUND, 0);
            return X_STATUS_OBJECT_NAME_NOT_FOUND;
        }
        if (exists && disposition == X_FILE_CREATE)
        {
            SetIoStatus(io_status, X_STATUS_OBJECT_NAME_COLLISION, 0);
            return X_STATUS_OBJECT_NAME_COLLISION;
        }
        if (!exists && (options & X_FILE_DIRECTORY_FILE))
        {
            std::error_code ec;
            std::filesystem::create_directories(host, ec);
            if (ec)
            {
                LOG_KERNEL(WARN, "%s \"%s\": cannot create directory (%s)", api, guest_path.c_str(), ec.message().c_str());
                SetIoStatus(io_status, X_STATUS_ACCESS_DENIED, 0);
                return X_STATUS_ACCESS_DENIED;
            }
            attrs = FILE_ATTRIBUTE_DIRECTORY;
            information = X_FILE_CREATED;
        }

        auto file = std::make_shared<HostFile>();
        file->directory = exists ? (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0 : (options & X_FILE_DIRECTORY_FILE) != 0;
        file->guest_path = guest_path;
        file->host_path = host;
        DWORD host_disposition = OPEN_EXISTING;
        if (writable && !file->directory)
        {
            switch (disposition)
            {
            case X_FILE_SUPERSEDE:
            case X_FILE_OVERWRITE_IF: host_disposition = CREATE_ALWAYS; break;
            case X_FILE_CREATE: host_disposition = CREATE_NEW; break;
            case X_FILE_OPEN_IF: host_disposition = OPEN_ALWAYS; break;
            case X_FILE_OVERWRITE: host_disposition = TRUNCATE_EXISTING; break;
            default: host_disposition = OPEN_EXISTING; break;
            }
            if (!exists)
                information = X_FILE_CREATED;
            else if (disposition == X_FILE_SUPERSEDE || disposition == X_FILE_OVERWRITE ||
                     disposition == X_FILE_OVERWRITE_IF)
                information = X_FILE_OVERWRITTEN;
        }
        const DWORD host_access = writable ? (GENERIC_READ | GENERIC_WRITE) : GENERIC_READ;
        file->writable = writable;
        file->handle = CreateFileW(host.c_str(), host_access, FILE_SHARE_READ | (writable ? FILE_SHARE_WRITE : 0), nullptr,
                                   host_disposition, file->directory ? FILE_FLAG_BACKUP_SEMANTICS : FILE_ATTRIBUTE_NORMAL,
                                   nullptr);
        if (file->handle == INVALID_HANDLE_VALUE)
        {
            LOG_KERNEL(WARN, "%s \"%s\": host open failed (error %lu) (lr=%08X)", api, guest_path.c_str(),
                       GetLastError(), lr);
            SetIoStatus(io_status, X_STATUS_ACCESS_DENIED, 0);
            return X_STATUS_ACCESS_DENIED;
        }

        uint32_t handle;
        {
            std::lock_guard lock(g_files_mutex);
            handle = g_next_handle;
            g_next_handle += 4;
            g_files.emplace(handle, file);
        }
        if (handle_out != 0)
            GuestMemory::Write32(handle_out, handle);
        SetIoStatus(io_status, X_STATUS_SUCCESS, information);
        LOG_KERNEL(INFO, "%s \"%s\" access=%08X disposition=%u -> handle %08X%s%s (lr=%08X)", api, guest_path.c_str(),
                   access, disposition, handle, file->directory ? " [dir]" : "",
                   information == X_FILE_CREATED ? " [created]" : "", lr);
        Kernel::NoteFileOpened(guest_path);
        return X_STATUS_SUCCESS;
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
    // 9th argument (create_options) is on the caller's stack at r1 + 0x54 (verified at the
    // XAPI caller sub_826BBE78: stw r11,84(r1) with r11 = 0x4021 before the call).
    const uint32_t options = GuestMemory::Read32(ctx.r1.u32 + 0x54);
    ctx.r3.u64 = OpenFile("NtCreateFile", ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r10.u32, options,
                          uint32_t(ctx.lr));
}

// NtOpenFile(u32* handle_out, u32 desired_access, OBJECT_ATTRIBUTES* attrs, IO_STATUS_BLOCK* io_status,
//            u32 share_access, u32 open_options)
PPC_FUNC(__imp__NtOpenFile)
{
    (void)base;
    IMPORT_ENTER(NtOpenFile);
    ctx.r3.u64 = OpenFile("NtOpenFile", ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, X_FILE_OPEN, ctx.r8.u32,
                          uint32_t(ctx.lr));
}

// NtQueryFullAttributesFile(OBJECT_ATTRIBUTES* attrs, FILE_NETWORK_OPEN_INFORMATION* info)
PPC_FUNC(__imp__NtQueryFullAttributesFile)
{
    (void)base;
    IMPORT_ENTER(NtQueryFullAttributesFile);
    const std::string guest_path = ObjectAttributesPath(ctx.r3.u32);
    std::filesystem::path host;
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (guest_path.empty() || !Vfs::Resolve(guest_path, host) ||
        !GetFileAttributesExW(host.c_str(), GetFileExInfoStandard, &a))
    {
        LOG_KERNEL(INFO, "NtQueryFullAttributesFile \"%s\" -> not found (lr=%08X)", guest_path.c_str(),
                   uint32_t(ctx.lr));
        ctx.r3.u64 = X_STATUS_OBJECT_NAME_NOT_FOUND;
        return;
    }
    if (ctx.r4.u32 != 0)
        WriteNetworkOpenInfo(ctx.r4.u32, a);
    LOG_KERNEL(INFO, "NtQueryFullAttributesFile \"%s\" -> size %llu (lr=%08X)", guest_path.c_str(),
               (static_cast<unsigned long long>(a.nFileSizeHigh) << 32) | a.nFileSizeLow, uint32_t(ctx.lr));
    ctx.r3.u64 = X_STATUS_SUCCESS;
}

// NtReadFile(u32 handle, u32 event, u32 apc_routine, u32 apc_context, IO_STATUS_BLOCK* io_status,
//            void* buffer, u32 length, u64* byte_offset)
// Completes synchronously. An event/APC is not signalled yet (logged).
PPC_FUNC(__imp__NtReadFile)
{
    IMPORT_ENTER(NtReadFile);
    const uint32_t handle = ctx.r3.u32, event = ctx.r4.u32, apc = ctx.r5.u32, io_status = ctx.r7.u32;
    const uint32_t buffer = ctx.r8.u32, length = ctx.r9.u32, offset_ptr = ctx.r10.u32;
    auto file = LookupFile(handle);
    if (file == nullptr || file->directory)
    {
        LOG_KERNEL(WARN, "NtReadFile: invalid handle %08X (lr=%08X)", handle, uint32_t(ctx.lr));
        SetIoStatus(io_status, X_STATUS_INVALID_HANDLE, 0);
        ctx.r3.u64 = X_STATUS_INVALID_HANDLE;
        return;
    }
    if (apc != 0)
        LOG_KERNEL(WARN, "NtReadFile %s: APC %08X not delivered (APCs not implemented) (lr=%08X)",
                   file->guest_path.c_str(), apc, uint32_t(ctx.lr));
    // The read completes synchronously below; the event (if any) is set once it has, so a
    // caller that waits on it returns immediately.
    struct SignalOnExit
    {
        uint32_t event;
        ~SignalOnExit()
        {
            if (event != 0 && !Kernel::SetEventHandle(event))
                LOG_KERNEL(WARN, "NtReadFile: completion event %08X is not an event", event);
        }
    } signal_on_exit{event};
    if (event != 0)
        Kernel::ResetEventHandle(event);

    uint64_t offset = file->position;
    if (offset_ptr != 0)
    {
        const uint64_t requested = Read64(offset_ptr);
        // 0xFFFFFFFF'FFFFFFFE = FILE_USE_FILE_POINTER_POSITION
        if (requested != 0xFFFFFFFFFFFFFFFEull)
            offset = requested;
    }

    OVERLAPPED ov{};
    ov.Offset = DWORD(offset);
    ov.OffsetHigh = DWORD(offset >> 32);
    DWORD got = 0;
    const BOOL ok = ReadFile(file->handle, base + buffer, length, &got, &ov);
    if (!ok && GetLastError() != ERROR_HANDLE_EOF)
    {
        LOG_KERNEL(WARN, "NtReadFile %s: host read failed (error %lu)", file->guest_path.c_str(), GetLastError());
        SetIoStatus(io_status, X_STATUS_ACCESS_DENIED, 0);
        ctx.r3.u64 = X_STATUS_ACCESS_DENIED;
        return;
    }
    file->position = offset + got;
    LOG_KERNEL(TRACE, "NtReadFile %s @%llu len %u -> %lu", file->guest_path.c_str(),
               static_cast<unsigned long long>(offset), length, got);
    if (got == 0 && length != 0)
    {
        SetIoStatus(io_status, X_STATUS_END_OF_FILE, 0);
        ctx.r3.u64 = X_STATUS_END_OF_FILE;
        return;
    }
    SetIoStatus(io_status, X_STATUS_SUCCESS, got);
    ctx.r3.u64 = X_STATUS_SUCCESS;
}

// NtWriteFile(u32 handle, u32 event, u32 apc_routine, u32 apc_context, IO_STATUS_BLOCK* io_status,
//             const void* buffer, u32 length, u64* byte_offset)  (same layout as NtReadFile)
// Only files on a writable mount (d:\Save) accept writes. Completes synchronously.
PPC_FUNC(__imp__NtWriteFile)
{
    IMPORT_ENTER(NtWriteFile);
    const uint32_t handle = ctx.r3.u32, event = ctx.r4.u32, io_status = ctx.r7.u32;
    const uint32_t buffer = ctx.r8.u32, length = ctx.r9.u32, offset_ptr = ctx.r10.u32;
    auto file = LookupFile(handle);
    if (file == nullptr || file->directory || !file->writable)
    {
        LOG_KERNEL(WARN, "NtWriteFile: handle %08X is not a writable file (lr=%08X)", handle, uint32_t(ctx.lr));
        SetIoStatus(io_status, X_STATUS_ACCESS_DENIED, 0);
        ctx.r3.u64 = file == nullptr ? X_STATUS_INVALID_HANDLE : X_STATUS_ACCESS_DENIED;
        return;
    }
    uint64_t offset = file->position;
    if (offset_ptr != 0)
    {
        const uint64_t requested = Read64(offset_ptr);
        if (requested != 0xFFFFFFFFFFFFFFFEull) // FILE_USE_FILE_POINTER_POSITION
            offset = requested;
    }
    OVERLAPPED ov{};
    ov.Offset = DWORD(offset);
    ov.OffsetHigh = DWORD(offset >> 32);
    DWORD written = 0;
    if (!WriteFile(file->handle, base + buffer, length, &written, &ov))
    {
        LOG_KERNEL(WARN, "NtWriteFile %s: host write failed (error %lu)", file->guest_path.c_str(), GetLastError());
        SetIoStatus(io_status, X_STATUS_ACCESS_DENIED, 0);
        ctx.r3.u64 = X_STATUS_ACCESS_DENIED;
        return;
    }
    file->position = offset + written;
    LOG_KERNEL(INFO, "NtWriteFile %s @%llu len %u", file->guest_path.c_str(), static_cast<unsigned long long>(offset),
               length);
    SetIoStatus(io_status, X_STATUS_SUCCESS, written);
    if (event != 0)
        Kernel::SetEventHandle(event);
    ctx.r3.u64 = X_STATUS_SUCCESS;
}

// NtFlushBuffersFile(u32 handle, IO_STATUS_BLOCK* io_status)
PPC_FUNC(__imp__NtFlushBuffersFile)
{
    (void)base;
    IMPORT_ENTER(NtFlushBuffersFile);
    auto file = LookupFile(ctx.r3.u32);
    if (file == nullptr)
    {
        ctx.r3.u64 = X_STATUS_INVALID_HANDLE;
        return;
    }
    if (file->writable && !file->directory)
        FlushFileBuffers(file->handle);
    SetIoStatus(ctx.r4.u32, X_STATUS_SUCCESS, 0);
    ctx.r3.u64 = X_STATUS_SUCCESS;
}
// NtQueryInformationFile(u32 handle, IO_STATUS_BLOCK* io_status, void* info, u32 length, u32 info_class)
PPC_FUNC(__imp__NtQueryInformationFile)
{
    (void)base;
    IMPORT_ENTER(NtQueryInformationFile);
    const uint32_t handle = ctx.r3.u32, io_status = ctx.r4.u32, info = ctx.r5.u32, length = ctx.r6.u32;
    const uint32_t info_class = ctx.r7.u32;
    auto file = LookupFile(handle);
    if (file == nullptr)
    {
        LOG_KERNEL(WARN, "NtQueryInformationFile: invalid handle %08X (lr=%08X)", handle, uint32_t(ctx.lr));
        ctx.r3.u64 = X_STATUS_INVALID_HANDLE;
        return;
    }
    BY_HANDLE_FILE_INFORMATION h;
    GetFileInformationByHandle(file->handle, &h);
    const uint64_t size = (uint64_t(h.nFileSizeHigh) << 32) | h.nFileSizeLow;

    uint32_t needed = 0;
    switch (info_class)
    {
    case X_FileNetworkOpenInformation: needed = 0x38; break;
    case X_FileStandardInformation: needed = 0x18; break;
    case X_FilePositionInformation: needed = 0x08; break;
    default:
        LOG_KERNEL(WARN, "NtQueryInformationFile %s: class %u not implemented (lr=%08X)", file->guest_path.c_str(),
                   info_class, uint32_t(ctx.lr));
        ctx.r3.u64 = X_STATUS_INVALID_INFO_CLASS;
        return;
    }
    if (length < needed)
    {
        ctx.r3.u64 = X_STATUS_INFO_LENGTH_MISMATCH;
        return;
    }
    if (info_class == X_FileNetworkOpenInformation)
    {
        WIN32_FILE_ATTRIBUTE_DATA a{};
        a.dwFileAttributes = h.dwFileAttributes;
        a.ftCreationTime = h.ftCreationTime;
        a.ftLastAccessTime = h.ftLastAccessTime;
        a.ftLastWriteTime = h.ftLastWriteTime;
        a.nFileSizeHigh = h.nFileSizeHigh;
        a.nFileSizeLow = h.nFileSizeLow;
        WriteNetworkOpenInfo(info, a);
    }
    else if (info_class == X_FileStandardInformation)
    {
        GuestMemory::Write64(info + 0x00, size);
        GuestMemory::Write64(info + 0x08, size);
        GuestMemory::Write32(info + 0x10, 1);
        base[info + 0x14] = 0;
        base[info + 0x15] = file->directory ? 1 : 0;
        GuestMemory::Write16(info + 0x16, 0);
    }
    else
    {
        GuestMemory::Write64(info, file->position);
    }
    SetIoStatus(io_status, X_STATUS_SUCCESS, needed);
    ctx.r3.u64 = X_STATUS_SUCCESS;
}

// NtSetInformationFile(u32 handle, IO_STATUS_BLOCK* io_status, void* info, u32 length, u32 info_class)
// Only FilePositionInformation is supported (read-only disc).
PPC_FUNC(__imp__NtSetInformationFile)
{
    (void)base;
    IMPORT_ENTER(NtSetInformationFile);
    const uint32_t handle = ctx.r3.u32, io_status = ctx.r4.u32, info = ctx.r5.u32, length = ctx.r6.u32;
    const uint32_t info_class = ctx.r7.u32;
    auto file = LookupFile(handle);
    if (file == nullptr)
    {
        LOG_KERNEL(WARN, "NtSetInformationFile: invalid handle %08X (lr=%08X)", handle, uint32_t(ctx.lr));
        ctx.r3.u64 = X_STATUS_INVALID_HANDLE;
        return;
    }
    if (info_class != X_FilePositionInformation)
    {
        LOG_KERNEL(WARN, "NtSetInformationFile %s: class %u not implemented (lr=%08X)", file->guest_path.c_str(),
                   info_class, uint32_t(ctx.lr));
        ctx.r3.u64 = X_STATUS_INVALID_INFO_CLASS;
        return;
    }
    if (length < 8)
    {
        ctx.r3.u64 = X_STATUS_INFO_LENGTH_MISMATCH;
        return;
    }
    file->position = Read64(info);
    SetIoStatus(io_status, X_STATUS_SUCCESS, 0);
    ctx.r3.u64 = X_STATUS_SUCCESS;
}

namespace
{
    constexpr uint32_t X_STATUS_NO_MORE_FILES = 0x80000006;
    constexpr uint32_t X_STATUS_NO_SUCH_FILE = 0xC000000F;
    constexpr uint32_t X_STATUS_BUFFER_OVERFLOW = 0x80000005;

    // Case-insensitive match with '*' and '?' (the patterns FindFirstFile-style callers use).
    bool WildcardMatch(const char* pattern, const char* name)
    {
        if (*pattern == '\0')
            return *name == '\0';
        if (*pattern == '*')
            return WildcardMatch(pattern + 1, name) || (*name != '\0' && WildcardMatch(pattern, name + 1));
        if (*name == '\0')
            return false;
        if (*pattern == '?' || tolower((unsigned char)*pattern) == tolower((unsigned char)*name))
            return WildcardMatch(pattern + 1, name + 1);
        return false;
    }

    std::string Narrow(const wchar_t* w)
    {
        char buf[MAX_PATH * 2];
        const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, buf, sizeof(buf), nullptr, nullptr);
        return n > 0 ? std::string(buf) : std::string();
    }
}

// NtQueryDirectoryFile(u32 handle, u32 event, u32 apc_routine, u32 apc_context, IO_STATUS_BLOCK* io_status,
//                      FILE_DIRECTORY_INFORMATION* info, u32 length, ANSI_STRING* file_name, [restart_scan])
// Boot log: handle in r3, io_status r7, info r8. Returns one entry per call; the pattern
// is taken from the first call on a handle. The 9th argument (restart_scan, on the stack)
// is not read yet.
// FILE_DIRECTORY_INFORMATION: be32 next_entry_offset, be32 file_index, be64 creation,
//   last_access, last_write, change, end_of_file, allocation_size, be32 attributes,
//   be32 file_name_length, char file_name[] (at 0x40, not terminated).
PPC_FUNC(__imp__NtQueryDirectoryFile)
{
    IMPORT_ENTER(NtQueryDirectoryFile);
    const uint32_t handle = ctx.r3.u32, io_status = ctx.r7.u32, info = ctx.r8.u32, length = ctx.r9.u32;
    const uint32_t name_ptr = ctx.r10.u32;
    auto file = LookupFile(handle);
    if (file == nullptr || !file->directory)
    {
        LOG_KERNEL(WARN, "NtQueryDirectoryFile: invalid handle %08X (lr=%08X)", handle, uint32_t(ctx.lr));
        SetIoStatus(io_status, X_STATUS_INVALID_HANDLE, 0);
        ctx.r3.u64 = X_STATUS_INVALID_HANDLE;
        return;
    }

    if (!file->enumerated)
    {
        file->enumerated = true;
        std::string pattern = "*";
        if (name_ptr != 0)
        {
            const uint16_t len = Read16(name_ptr);
            const uint32_t buf = GuestMemory::Read32(name_ptr + 4);
            if (buf != 0 && len != 0)
                pattern.assign(reinterpret_cast<const char*>(base + buf), len);
        }
        WIN32_FIND_DATAW fd;
        HANDLE find = FindFirstFileW((file->host_path / L"*").c_str(), &fd);
        if (find != INVALID_HANDLE_VALUE)
        {
            do
            {
                if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0)
                    continue;
                if (WildcardMatch(pattern.c_str(), Narrow(fd.cFileName).c_str()))
                    file->entries.push_back(fd);
            } while (FindNextFileW(find, &fd));
            FindClose(find);
        }
        LOG_KERNEL(INFO, "NtQueryDirectoryFile \"%s\" pattern \"%s\": %zu entries (lr=%08X)", file->guest_path.c_str(),
                   pattern.c_str(), file->entries.size(), uint32_t(ctx.lr));
        if (file->entries.empty())
        {
            SetIoStatus(io_status, X_STATUS_NO_SUCH_FILE, 0);
            ctx.r3.u64 = X_STATUS_NO_SUCH_FILE;
            return;
        }
    }

    if (file->next_entry >= file->entries.size())
    {
        SetIoStatus(io_status, X_STATUS_NO_MORE_FILES, 0);
        ctx.r3.u64 = X_STATUS_NO_MORE_FILES;
        return;
    }

    const WIN32_FIND_DATAW& fd = file->entries[file->next_entry];
    const std::string name = Narrow(fd.cFileName);
    const uint32_t needed = 0x40 + uint32_t(name.size());
    if (length < needed)
    {
        SetIoStatus(io_status, X_STATUS_BUFFER_OVERFLOW, 0);
        ctx.r3.u64 = X_STATUS_BUFFER_OVERFLOW;
        return;
    }
    file->next_entry++;
    const uint64_t size = (uint64_t(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
    GuestMemory::Write32(info + 0x00, 0); // single entry
    GuestMemory::Write32(info + 0x04, 0);
    GuestMemory::Write64(info + 0x08, FileTimeToU64(fd.ftCreationTime));
    GuestMemory::Write64(info + 0x10, FileTimeToU64(fd.ftLastAccessTime));
    GuestMemory::Write64(info + 0x18, FileTimeToU64(fd.ftLastWriteTime));
    GuestMemory::Write64(info + 0x20, FileTimeToU64(fd.ftLastWriteTime));
    GuestMemory::Write64(info + 0x28, size);
    GuestMemory::Write64(info + 0x30, size);
    uint32_t attrs = fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_READONLY);
    GuestMemory::Write32(info + 0x38, attrs != 0 ? attrs : FILE_ATTRIBUTE_NORMAL);
    GuestMemory::Write32(info + 0x3C, uint32_t(name.size()));
    memcpy(base + info + 0x40, name.data(), name.size());
    SetIoStatus(io_status, X_STATUS_SUCCESS, needed);
    ctx.r3.u64 = X_STATUS_SUCCESS;
}

// NtClose(u32 handle): files here, kernel objects in kernel_objects.cpp.
PPC_FUNC(__imp__NtClose)
{
    (void)base;
    IMPORT_ENTER(NtClose);
    const uint32_t handle = ctx.r3.u32;
    std::shared_ptr<HostFile> file;
    {
        std::lock_guard lock(g_files_mutex);
        auto it = g_files.find(handle);
        if (it != g_files.end())
        {
            file = it->second;
            g_files.erase(it);
        }
    }
    if (file != nullptr)
    {
        LOG_KERNEL(TRACE, "NtClose %08X (%s)", handle, file->guest_path.c_str());
    }
    else if (Xam::CloseHandle(handle))
    {
        LOG_KERNEL(TRACE, "NtClose %08X (xam enumerator)", handle);
    }
    else if (!Kernel::CloseObjectHandle(handle))
    {
        LOG_KERNEL(WARN, "NtClose %08X: invalid handle (lr=%08X)", handle, uint32_t(ctx.lr));
        ctx.r3.u64 = X_STATUS_INVALID_HANDLE;
        return;
    }
    ctx.r3.u64 = X_STATUS_SUCCESS;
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
