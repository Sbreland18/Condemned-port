// xam calls that used to be logging stubs returning 0 without filling their outputs
// (docs/phase3-playable.md, "Stub audit"): system info, notifications, XMsg app requests,
// sessions, achievements and Winsock startup. Behaviour and values follow Xenia (xam_info.cc,
// xam_video.cc, xam_notify.cc, xam_msg.cc, apps/*.cc, xam_user.cc, xam_net.cc); the title's
// call sites are named at each function.

#include "guest_memory.h"
#include "imports.h"
#include "kernel_video.h"
#include "log.h"
#include "xam_common.h"

#include <ppc_context.h>

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

namespace
{
    constexpr uint32_t X_E_FAIL = 0x80004005;
    constexpr uint32_t X_STATUS_SUCCESS = 0;
    constexpr uint32_t X_STATUS_NOT_FOUND = 0xC0000225;

    // Xenia's XAM apps (app_manager.cc RegisterApps): XMP 0xFA, XGI 0xFB, XLiveBase 0xFC, XAM 0xFE.
    bool IsKnownApp(uint32_t app)
    {
        return app == 0xFA || app == 0xFB || app == 0xFC || app == 0xFE;
    }

    // Messages handled as Xenia's handlers (apps/xgi_app.cc, apps/xmp_app.cc, master):
    //   XGI 0xFB: 0xB0006 set context, 0xB0007 set property, 0xB0008 write achievements,
    //     0xB0010 session create, 0xB0011 session delete, 0xB0012 session join local,
    //     0xB0014 session start, 0xB0015 session end, 0xB0071 (unnamed): read only, success.
    //     0xB0041 get context: writes 0 to the context's value (+4) and fails (X_E_FAIL).
    //   XMP 0xFA: 0x7001A set playback controller: success. 0x7001B get playback controller
    //     (12 bytes: client, u32* controller, u32* locked): writes 0 to both, success.
    // Title senders: 0xB0006 sub_82B5A5B8 (0x82B5A600); 0xB0010 / 0xB0012 after
    // XamSessionRefObjByHandle (0x82CD1B80, 0x82CD1E44); 0xB0014 0x82CD2144, which retried it
    // thousands of times while it failed; 0x7001A sub_82CD61D0 (0x82CD6230) and 0x7001B
    // (0x82CD62B8), which turn a failure into an error code. Others return `handled` false.
    uint32_t HandleMessage(uint32_t app, uint32_t message, uint32_t buffer, uint32_t length, bool& handled)
    {
        handled = true;
        if (app == 0xFB)
        {
            switch (message)
            {
            case 0x000B0006: case 0x000B0007: case 0x000B0008: case 0x000B0010: case 0x000B0011:
            case 0x000B0012: case 0x000B0014: case 0x000B0015: case 0x000B0071:
                return X_STATUS_SUCCESS;
            case 0x000B0041:
                if (buffer != 0 && length >= 0x14)
                    if (const uint32_t context = GuestMemory::Read32(buffer + 0x10); context != 0)
                        GuestMemory::Write32(context + 4, 0);
                return X_E_FAIL;
            }
        }
        else if (app == 0xFA)
        {
            switch (message)
            {
            case 0x0007001A:
                return X_STATUS_SUCCESS;
            case 0x0007001B:
                if (buffer != 0 && length >= 12)
                {
                    if (const uint32_t controller = GuestMemory::Read32(buffer + 4); controller != 0)
                        GuestMemory::Write32(controller, 0);
                    if (const uint32_t locked = GuestMemory::Read32(buffer + 8); locked != 0)
                        GuestMemory::Write32(locked, 0);
                }
                return X_STATUS_SUCCESS;
            }
        }
        handled = false;
        return IsKnownApp(app) ? X_E_FAIL : Xam::X_E_INVALIDARG; // Xenia: unknown message / app
    }

    uint32_t StartIORequest(const char* api, const PPCContext& ctx)
    {
        const uint32_t app = ctx.r3.u32, message = ctx.r4.u32, overlapped = ctx.r5.u32, buffer = ctx.r6.u32,
                       length = ctx.r7.u32;
        bool handled = false;
        const uint32_t result = HandleMessage(app, message, buffer, length, handled);
        if (!handled)
            LOG_KERNEL(WARN, "%s(app %02X, message %08X, buffer %08X, %u bytes): not handled -> %08X (lr=%08X)", api, app,
                       message, buffer, length, result, uint32_t(ctx.lr));
        if (overlapped != 0)
        {
            Xam::CompleteOverlappedImmediate(overlapped, result);
            return Xam::X_ERROR_IO_PENDING;
        }
        return result;
    }
}

// u32 XGetLanguage() -> 1 (English), as Xenia for an NTSC-U title. sub_828EB370 (0x828EB4D8)
// switches on 3-6 (German, French, Spanish, Italian) and sub_82AB0E68 (0x82AB0E78) on 1-9; the
// old stub's 0 is XLanguage "invalid".
PPC_FUNC(__imp__XGetLanguage)
{
    (void)base;
    IMPORT_ENTER(XGetLanguage);
    ctx.r3.u64 = 1;
}

// void XGetVideoMode(X_VIDEO_MODE* mode): the same structure as VdQueryVideoMode (Xenia).
// sub_82742BD0 (0x82742C10) keeps the width and height as floats in its object (+132/+136) and
// reads the widescreen flag (+0xC); the old stub left them as stack contents.
PPC_FUNC(__imp__XGetVideoMode)
{
    (void)base;
    IMPORT_ENTER(XGetVideoMode);
    Video::WriteVideoModeForXam(ctx.r3.u32);
}

// u32 XamGetSystemVersion() -> 0. VERIFIED_NOOP: Xenia's value. sub_82CD81B0 (0x82CD81C0)
// compares (version & 0x00FFFF00) with 0x0008A100 and takes its older-system path below it;
// that is the path Xenia runs this title on.
PPC_FUNC(__imp__XamGetSystemVersion)
{
    (void)base;
    IMPORT_ENTER(XamGetSystemVersion);
    ctx.r3.u64 = 0;
}

// NTSTATUS XamGetExecutionId(u32* info): *info = guest pointer to the XEX execution info
// header (0x18 bytes: media id, version, base version, title id +0xC, ...), as Xenia.
// sub_82B5B170 (0x82B5B19C) dereferences it and compares the title id's high half (+12); the old
// stub left *info as stack contents.
PPC_FUNC(__imp__XamGetExecutionId)
{
    (void)base;
    IMPORT_ENTER(XamGetExecutionId);
    static std::once_flag once;
    static uint32_t guest_info = 0;
    std::call_once(once, [] {
        const std::vector<uint8_t>& info = GuestMemory::XexExecutionInfo();
        if (info.empty())
            return;
        guest_info = GuestMemory::Alloc(static_cast<uint32_t>(info.size()), 16);
        if (guest_info != 0)
            for (size_t i = 0; i < info.size(); i++)
                GuestMemory::Write8(guest_info + static_cast<uint32_t>(i), info[i]);
    });
    if (guest_info == 0)
    {
        LOG_KERNEL(WARN, "XamGetExecutionId: no execution info header (lr=%08X)", uint32_t(ctx.lr));
        ctx.r3.u64 = X_STATUS_NOT_FOUND;
        return;
    }
    GuestMemory::Write32(ctx.r3.u32, guest_info);
    ctx.r3.u64 = X_STATUS_SUCCESS;
}

// u32 XamNotifyCreateListener(u64 mask, u32 max_version) -> 0. VERIFIED_NOOP: no system
// notifications (sign-in changes, storage devices, UI) are generated by this runtime, so no
// listener is created; sub_82932508 (0x8293256C) stores the handle without checking it and
// later polls it with XNotifyGetNext, which reports "nothing" for it.
PPC_FUNC(__imp__XamNotifyCreateListener)
{
    (void)base;
    IMPORT_ENTER(XamNotifyCreateListener);
    ctx.r3.u64 = 0;
}

// BOOL XNotifyGetNext(handle, match_id, u32* id, u32* param) -> 0 with *id = *param = 0: no
// notification pending (Xenia's result for an empty queue or unknown listener). sub_82932640
// (0x82932670) only reads the outputs when the result is non-zero.
PPC_FUNC(__imp__XNotifyGetNext)
{
    (void)base;
    IMPORT_ENTER(XNotifyGetNext);
    if (ctx.r6.u32 != 0)
        GuestMemory::Write32(ctx.r6.u32, 0);
    if (ctx.r5.u32 != 0)
        GuestMemory::Write32(ctx.r5.u32, 0);
    ctx.r3.u64 = 0;
}

// u32 XMsgStartIORequest(app, message, XOVERLAPPED*, buffer, length) and
// XMsgStartIORequestEx(..., u32* unknown): see HandleMessage. Anything else fails the way
// Xenia's handlers do (unknown app X_E_INVALIDARG, unknown message X_E_FAIL), logged.
PPC_FUNC(__imp__XMsgStartIORequest)
{
    (void)base;
    IMPORT_ENTER(XMsgStartIORequest);
    ctx.r3.u64 = StartIORequest("XMsgStartIORequest", ctx);
}

PPC_FUNC(__imp__XMsgStartIORequestEx)
{
    (void)base;
    IMPORT_ENTER(XMsgStartIORequestEx);
    ctx.r3.u64 = StartIORequest("XMsgStartIORequestEx", ctx);
}

// u32 XMsgInProcessCall(app, message, arg1, arg2): not reached by the title so far; fails as
// Xenia does for an unhandled message (X_E_FAIL, or not found for an unknown app), logged.
PPC_FUNC(__imp__XMsgInProcessCall)
{
    (void)base;
    IMPORT_ENTER(XMsgInProcessCall);
    const uint32_t app = ctx.r3.u32, message = ctx.r4.u32;
    const uint32_t result = IsKnownApp(app) ? X_E_FAIL : Xam::HresultFromWin32(0x490);
    LOG_KERNEL(WARN, "XMsgInProcessCall(app %02X, message %08X): not handled -> %08X (lr=%08X)", app, message, result,
               uint32_t(ctx.lr));
    ctx.r3.u64 = result;
}

// u32 XamSessionCreateHandle(u32* handle) -> 0, *handle = 0xCAFEDEAD, and
// u32 XamSessionRefObjByHandle(handle, u32* object) -> 0, *object = 0xDEADF00D: Xenia's
// placeholders. The title (sub_82CD1A98, 0x82CD1B64 / 0x82CD1B80) creates a session handle,
// takes its object and passes it to the XGI session messages above; with the old stubs it
// asked for the object of handle 0xFFFFFFFF and passed 0.
PPC_FUNC(__imp__XamSessionCreateHandle)
{
    (void)base;
    IMPORT_ENTER(XamSessionCreateHandle);
    if (ctx.r3.u32 != 0)
        GuestMemory::Write32(ctx.r3.u32, 0xCAFEDEAD);
    ctx.r3.u64 = Xam::X_ERROR_SUCCESS;
}

PPC_FUNC(__imp__XamSessionRefObjByHandle)
{
    (void)base;
    IMPORT_ENTER(XamSessionRefObjByHandle);
    const uint32_t handle = ctx.r3.u32, object = ctx.r4.u32;
    if (handle != 0xCAFEDEAD)
    {
        LOG_KERNEL(WARN, "XamSessionRefObjByHandle(%08X): not a session handle (lr=%08X)", handle, uint32_t(ctx.lr));
        ctx.r3.u64 = Xam::X_ERROR_INVALID_HANDLE;
        return;
    }
    if (object != 0)
        GuestMemory::Write32(object, 0xDEADF00D);
    ctx.r3.u64 = Xam::X_ERROR_SUCCESS;
}

// u32 XamUserCreateAchievementEnumerator(title_id, user_index, xuid, flags, offset, count,
//                                        u32* buffer_size, u32* handle)
// Xenia: X_ERROR_INVALID_PARAMETER for count 0, null outputs or user >= 4; otherwise
// *buffer_size = count * (36 + (flags & 7 ? 464 : 0)) and *handle = an enumerator over the
// title's achievements. This runtime has no achievement data (the XDBF is not parsed), so the
// enumerator is empty and the first XamEnumerate returns X_ERROR_NO_MORE_FILES. sub_82B5AAA8
// (0x82B5AB28) returns the result to its caller; the old stub returned success with no handle.
PPC_FUNC(__imp__XamUserCreateAchievementEnumerator)
{
    (void)base;
    IMPORT_ENTER(XamUserCreateAchievementEnumerator);
    const uint32_t user_index = ctx.r4.u32, flags = ctx.r6.u32, count = ctx.r8.u32, buffer_size = ctx.r9.u32,
                   handle = ctx.r10.u32;
    if (count == 0 || buffer_size == 0 || handle == 0 || user_index >= 4)
    {
        ctx.r3.u64 = Xam::X_ERROR_INVALID_PARAMETER;
        return;
    }
    const uint32_t item_size = 36 + ((flags & 7) != 0 ? 464 : 0);
    GuestMemory::Write32(buffer_size, item_size * count);
    GuestMemory::Write32(handle, Xam::CreateEnumerator(item_size, count, {}));
    ctx.r3.u64 = Xam::X_ERROR_SUCCESS;
}

// int NetDll_WSAStartup(caller, u16 version, X_WSADATA* data) -> 0. Xenia's non-Windows path:
// wVersion and wHighVersion = the requested version, empty description and status strings,
// iMaxSockets 100 (+0x186), iMaxUdpDg 1024 (+0x188). The title's network library (sub_82741098,
// called from 0x82CD1458) continues its setup on 0; no socket calls follow in play so far.
PPC_FUNC(__imp__NetDll_WSAStartup)
{
    (void)base;
    IMPORT_ENTER(NetDll_WSAStartup);
    const uint16_t version = ctx.r4.u16;
    const uint32_t data = ctx.r5.u32;
    if (data != 0)
    {
        GuestMemory::Write16(data + 0x00, version);
        GuestMemory::Write16(data + 0x02, version);
        GuestMemory::Write8(data + 0x04, 0);
        GuestMemory::Write8(data + 0x105, 0);
        GuestMemory::Write16(data + 0x186, 100);
        GuestMemory::Write16(data + 0x188, 1024);
    }
    ctx.r3.u64 = 0;
}

// ---- Not reached in play so far (stub audit, second batch) ----

// void XamShowDirtyDiscErrorUI(user): the console shows "the disc is unreadable" and the title
// cannot continue; Xenia exits as well. Reached only after a failed read (sub_82B5AC30 then
// launches the dashboard).
PPC_FUNC(__imp__XamShowDirtyDiscErrorUI)
{
    (void)base;
    IMPORT_ENTER(XamShowDirtyDiscErrorUI);
    LOG_KERNEL(ERROR, "XamShowDirtyDiscErrorUI: the title hit an unreadable file and cannot continue (lr=%08X)",
               uint32_t(ctx.lr));
    std::exit(1);
}

// Networking: no network is offered. Winsock calls fail (see imports.cpp); these return what
// Xenia returns so the title sees a machine without a link.
// int XNetStartup(caller, params) / XNetCleanup(caller) -> 0.
PPC_FUNC(__imp__NetDll_XNetStartup)
{
    (void)base;
    IMPORT_ENTER(NetDll_XNetStartup);
    ctx.r3.u64 = 0;
}

PPC_FUNC(__imp__NetDll_XNetCleanup)
{
    (void)base;
    IMPORT_ENTER(NetDll_XNetCleanup);
    ctx.r3.u64 = 0;
}

// u32 XNetGetEthernetLinkStatus(caller) -> 0: no cable (Xenia).
PPC_FUNC(__imp__NetDll_XNetGetEthernetLinkStatus)
{
    (void)base;
    IMPORT_ENTER(NetDll_XNetGetEthernetLinkStatus);
    ctx.r3.u64 = 0;
}

// u32 XNetGetTitleXnAddr(caller, XNADDR* addr) -> 4 (XNET_GET_XNADDR_STATIC), Xenia's values:
// ina 127.0.0.1 (+0, network order), inaOnline 0 (+4), wPortOnline 0 (+8), abEnet six 0xCC
// bytes (+0xA), abOnline 20 zero bytes (+0x10).
PPC_FUNC(__imp__NetDll_XNetGetTitleXnAddr)
{
    (void)base;
    IMPORT_ENTER(NetDll_XNetGetTitleXnAddr);
    const uint32_t addr = ctx.r4.u32;
    if (addr != 0)
    {
        GuestMemory::Write32(addr + 0, 0x7F000001);
        GuestMemory::Write32(addr + 4, 0);
        GuestMemory::Write16(addr + 8, 0);
        for (uint32_t i = 0; i < 6; i++)
            GuestMemory::Write8(addr + 0xA + i, 0xCC);
        for (uint32_t i = 0; i < 20; i++)
            GuestMemory::Write8(addr + 0x10 + i, 0);
    }
    ctx.r3.u64 = 4;
}

// int WSAGetLastError() -> WSAENETDOWN (10050): the error every failing Winsock call stands for.
PPC_FUNC(__imp__NetDll_WSAGetLastError)
{
    (void)base;
    IMPORT_ENTER(NetDll_WSAGetLastError);
    ctx.r3.u64 = 10050;
}

// u32 inet_addr(const char* text): dotted-quad parse to a network-order address (the value
// the guest stores, big-endian like the console); INADDR_NONE (0xFFFFFFFF) if malformed, 0
// for an empty string (Xenia).
PPC_FUNC(__imp__NetDll_inet_addr)
{
    IMPORT_ENTER(NetDll_inet_addr);
    const uint32_t text = ctx.r3.u32;
    if (text == 0)
    {
        ctx.r3.u64 = 0xFFFFFFFF;
        return;
    }
    const char* p = reinterpret_cast<const char*>(base + text);
    if (*p == 0)
    {
        ctx.r3.u64 = 0;
        return;
    }
    uint32_t result = 0;
    for (int part = 0; part < 4; part++)
    {
        uint32_t v = 0;
        int digits = 0;
        while (*p >= '0' && *p <= '9' && digits < 4)
            v = v * 10 + uint32_t(*p++ - '0'), digits++;
        if (digits == 0 || v > 255 || (part < 3 ? *p++ != '.' : *p != 0))
        {
            ctx.r3.u64 = 0xFFFFFFFF;
            return;
        }
        result = result << 8 | v;
    }
    ctx.r3.u64 = result;
}

// u32 XamAlloc(u32 flags, u32 size, u32* out) -> X_ERROR_SUCCESS with *out = a zeroed guest
// block, or X_ERROR_NOT_ENOUGH_MEMORY (8); void XamFree(void*) (Xenia: system heap). The
// caller sub_82CD1818 asks for 1088 bytes with flags 0, tests the result (< 0) and frees the
// block with XamFree.
PPC_FUNC(__imp__XamAlloc)
{
    (void)base;
    IMPORT_ENTER(XamAlloc);
    const uint32_t size = ctx.r4.u32, out = ctx.r5.u32;
    const uint32_t block = GuestMemory::Alloc(size == 0 ? 1 : size, 16);
    if (out != 0)
        GuestMemory::Write32(out, block);
    ctx.r3.u64 = block != 0 ? Xam::X_ERROR_SUCCESS : 8;
}

PPC_FUNC(__imp__XamFree)
{
    (void)base;
    IMPORT_ENTER(XamFree);
    if (ctx.r3.u32 != 0 && GuestMemory::Free(ctx.r3.u32) == 0)
        LOG_KERNEL(WARN, "XamFree: 0x%08X is not an XamAlloc block (lr=%08X)", ctx.r3.u32, uint32_t(ctx.lr));
}
