// Events, threads, waits, handle table and Ob*/Ke*/Nt* object calls. See kernel_objects.h.
//
// Signatures follow Xenia's xboxkrnl implementation. Verified against the game where
// noted (call sites shown with tools/show_code.py). Guest layouts:
//   DISPATCHER_HEADER (0x10): u8 type, u8 absolute, u8 size, u8 inserted, be32 signal_state,
//                             be32 wait_list_flink, be32 wait_list_blink
//   type: 0 = notification event (manual reset), 1 = synchronization event (auto reset),
//         6 = thread
//   timeouts: be64, negative = relative in 100 ns units, positive = absolute FILETIME.

#include "kernel_objects.h"
#include "guest_memory.h"
#include "imports.h"
#include "log.h"

#include <ppc_context.h>

#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <functional>
#include <string>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>

#define WIN32_LEAN_AND_MEAN
#define NOGDI // wingdi.h defines ERROR, which collides with LogSeverity::ERROR
#include <windows.h>

namespace
{
    constexpr uint32_t X_STATUS_SUCCESS = 0x00000000;
    constexpr uint32_t X_STATUS_TIMEOUT = 0x00000102;
    constexpr uint32_t X_STATUS_INVALID_HANDLE = 0xC0000008;
    constexpr uint32_t X_STATUS_INVALID_PARAMETER = 0xC000000D;
    constexpr uint32_t X_STATUS_NO_MEMORY = 0xC0000017;
    constexpr uint32_t X_STATUS_OBJECT_TYPE_MISMATCH = 0xC0000024;

    constexpr uint8_t kTypeNotificationEvent = 0;
    constexpr uint8_t kTypeSynchronizationEvent = 1;
    constexpr uint8_t kTypeThread = 6;

    constexpr uint32_t kEventBodySize = 0x10;
    constexpr uint32_t kThreadBodySize = 0x200;      // zeroed; header and thread id (+332) modelled
    constexpr uint32_t kPcrSize = 0x2000;            // r13 block, zeroed except the fields below
    // PCR + 268 (u8): number of the hardware thread the code runs on. The title's graphics
    // interrupt handler (sub_826CB210) does `lbz r10,268(r13)` and clears bit (1 << r10) of
    // the GPU interrupt mailbox, and the GPU raises that interrupt for the CPU mask given in
    // the PM4 INTERRUPT packet (mask 4 = hardware thread 2 in the boot log).
    constexpr uint32_t kPcrCurrentProcessor = 268;
    // PCR + 256 (u32): the current thread object (KTHREAD*). Verified from the title's use:
    // its SetLastError paths (sub_821747B8, sub_82179580) store and GetLastError
    // (sub_821795D0) loads a per-thread error code at *(r13+256)+352, and sub_826BCD68
    // returns *(r13+256)+332, which the GPU hang check (sub_826DEB98) compares with an owner
    // value saved in the device (+10376), i.e. a per-thread id. Both offsets are the last-error
    // and thread-id fields of Xenia's X_KTHREAD (0x160, 0x14C). The hang check also reads
    // *(r13+256)+88 as a millisecond time base (it reports a hang when it advances by 2000);
    // that field is not modelled and stays 0, so the check never fires.
    constexpr uint32_t kPcrCurrentThread = 256;
    constexpr uint32_t kThreadId = 332;

    // Lowest hardware thread allowed by an affinity mask (0 if none).
    uint8_t ProcessorFromAffinity(uint32_t affinity)
    {
        for (uint8_t i = 0; i < 6; i++)
            if (affinity & (1u << i))
                return i;
        return 0;
    }

    void SetPcrProcessor(uint32_t pcr, uint8_t processor)
    {
        if (uint8_t* p = GuestMemory::GuestToHost<uint8_t>(pcr + kPcrCurrentProcessor); pcr != 0 && p != nullptr)
            *p = processor;
    }
    constexpr uint32_t kMinGuestStack = 256 * 1024;
    constexpr SIZE_T kHostStackSize = 64ull * 1024 * 1024;
    constexpr SIZE_T kMainHostStackSize = 256ull * 1024 * 1024;
    constexpr uint32_t X_CREATE_SUSPENDED = 0x1;
    // ExCreateThread flag 0x80: return the thread object (KTHREAD*) instead of a handle. The
    // title's GPU setup (sub_826E01B0) creates its per-CPU interpreter threads with flags
    // 0x80 | affinity << 24 and passes the returned value to KeSetBasePriorityThread
    // (0x826E0320) and, at shutdown, to KeWaitForSingleObject (sub_826DEF78), both of which
    // take an object pointer. Same flag meaning as in Xenia's ExCreateThread.
    constexpr uint32_t X_CREATE_RETURN_OBJECT = 0x80;

    struct Object
    {
        uint8_t type = 0;
        uint32_t guest_addr = 0;
        bool signaled = false;  // guarded by g_dispatch
        virtual ~Object() = default;
    };

    struct Event : Object
    {
        bool manual_reset = false;
    };

    struct ThreadExit
    {
        uint32_t code;
    };

    struct Thread : Object
    {
        HANDLE host = nullptr;
        uint32_t id = 0;
        uint32_t entry = 0;
        uint32_t arg_r3 = 0, arg_r4 = 0;
        uint32_t stack = 0, stack_size = 0, pcr = 0;
        int suspend_count = 0;      // guarded by g_dispatch
        int host_suspends = 0;      // SuspendThread calls on `host` not yet resumed (g_dispatch)
        bool resume_pending = false; // resumed while running; its next self-suspend returns (g_dispatch)
        bool started = false;
        uint32_t affinity = 0, priority = 0, disable_boost = 0;
        uint32_t exit_code = 0;
        PPCContext* ctx = nullptr;
        std::function<void(PPCContext&, uint8_t*)> host_body; // runtime-driven thread (no guest entry)
        std::string name;
        ~Thread() override
        {
            if (host != nullptr)
                CloseHandle(host);
        }
    };

    std::mutex g_dispatch;
    std::condition_variable g_dispatch_cv;

    std::mutex g_table_mutex;
    std::unordered_map<uint32_t, std::shared_ptr<Object>> g_handles;   // handle -> object
    std::unordered_map<uint32_t, std::shared_ptr<Object>> g_by_guest;  // guest body -> object
    std::unordered_map<uint32_t, std::shared_ptr<Thread>> g_threads;   // thread id -> thread
    uint32_t g_next_handle = Kernel::kFirstObjectHandle;
    std::atomic<uint32_t> g_next_thread_id{1};
    HANDLE g_main_thread_host = nullptr; // host thread of the title's first guest thread

    thread_local Thread* t_thread = nullptr;

    void WriteSignalState(const Object& o)
    {
        GuestMemory::Write32(o.guest_addr + 4, o.signaled ? 1 : 0);
    }

    uint32_t AllocBody(uint8_t type, uint32_t size)
    {
        const uint32_t addr = GuestMemory::Alloc(size, 16);
        if (addr != 0)
        {
            GuestMemory::Base()[addr] = type;
            GuestMemory::Base()[addr + 2] = uint8_t(size / 4);
        }
        return addr;
    }

    uint32_t AddHandle(const std::shared_ptr<Object>& o)
    {
        std::lock_guard lock(g_table_mutex);
        const uint32_t h = g_next_handle;
        g_next_handle += 4;
        g_handles.emplace(h, o);
        g_by_guest.emplace(o->guest_addr, o);
        return h;
    }

    std::shared_ptr<Object> FromHandle(uint32_t handle)
    {
        if (handle == Kernel::kCurrentThreadHandle && t_thread != nullptr)
        {
            std::lock_guard lock(g_table_mutex);
            auto it = g_threads.find(t_thread->id);
            return it == g_threads.end() ? nullptr : it->second;
        }
        std::lock_guard lock(g_table_mutex);
        auto it = g_handles.find(handle);
        return it == g_handles.end() ? nullptr : it->second;
    }

    // Object for a guest body pointer; game-initialised events are adopted on first use.
    std::shared_ptr<Object> FromPointer(uint32_t ptr)
    {
        if (ptr == 0)
            return nullptr;
        std::lock_guard lock(g_table_mutex);
        auto it = g_by_guest.find(ptr);
        if (it != g_by_guest.end())
            return it->second;
        const uint8_t type = GuestMemory::Base()[ptr];
        if (type != kTypeNotificationEvent && type != kTypeSynchronizationEvent)
        {
            LOG_KERNEL(WARN, "Object at 0x%08X has dispatcher type %u: not supported yet", ptr, type);
            return nullptr;
        }
        auto ev = std::make_shared<Event>();
        ev->type = type;
        ev->guest_addr = ptr;
        ev->manual_reset = type == kTypeNotificationEvent;
        ev->signaled = GuestMemory::Read32(ptr + 4) != 0;
        g_by_guest.emplace(ptr, ev);
        return ev;
    }

    // Deadline from a guest timeout pointer; nullopt = infinite.
    std::optional<std::chrono::steady_clock::time_point> Deadline(uint32_t timeout_ptr)
    {
        if (timeout_ptr == 0)
            return std::nullopt;
        const int64_t t = int64_t((uint64_t(GuestMemory::Read32(timeout_ptr)) << 32) | GuestMemory::Read32(timeout_ptr + 4));
        int64_t relative_100ns;
        if (t <= 0)
        {
            relative_100ns = -t;
        }
        else
        {
            FILETIME now;
            GetSystemTimeAsFileTime(&now);
            const int64_t n = int64_t((uint64_t(now.dwHighDateTime) << 32) | now.dwLowDateTime);
            relative_100ns = t > n ? t - n : 0;
        }
        return std::chrono::steady_clock::now() + std::chrono::microseconds(relative_100ns / 10);
    }

    uint32_t Wait(const std::shared_ptr<Object>& o, uint32_t timeout_ptr)
    {
        const auto deadline = Deadline(timeout_ptr);
        std::unique_lock lock(g_dispatch);
        auto ready = [&] { return o->signaled; };
        if (deadline)
        {
            if (!g_dispatch_cv.wait_until(lock, *deadline, ready))
                return X_STATUS_TIMEOUT;
        }
        else
        {
            g_dispatch_cv.wait(lock, ready);
        }
        if (auto* ev = dynamic_cast<Event*>(o.get()); ev != nullptr && !ev->manual_reset)
        {
            ev->signaled = false;
            WriteSignalState(*ev);
        }
        return X_STATUS_SUCCESS;
    }

    // Returns the previous state, or -1 if `o` is not an event.
    int SetEvent(const std::shared_ptr<Object>& o, bool state)
    {
        auto* ev = dynamic_cast<Event*>(o.get());
        if (ev == nullptr)
            return -1;
        std::lock_guard lock(g_dispatch);
        const int previous = ev->signaled ? 1 : 0;
        ev->signaled = state;
        WriteSignalState(*ev);
        if (state)
            g_dispatch_cv.notify_all();
        return previous;
    }

    // ---- threads -------------------------------------------------------------------

    void RunThreadBody(Thread* t)
    {
        uint8_t* base = GuestMemory::Base();
        auto* ctx = static_cast<PPCContext*>(_aligned_malloc(sizeof(PPCContext), alignof(PPCContext)));
        memset(static_cast<void*>(ctx), 0, sizeof(PPCContext));
        ctx->msr = 0x200A000; // memset cleared the default member initializer (ppc_context.h)
        ctx->r1.u64 = t->stack + t->stack_size - 0x100;
        ctx->r13.u64 = t->pcr;
        ctx->r3.u64 = t->arg_r3;
        ctx->r4.u64 = t->arg_r4;
        ctx->fpscr.loadFromHost();
        t->ctx = ctx;

        uint32_t exit_code = 0;
        if (t->host_body)
        {
            t->host_body(*ctx, base);
        }
        else if (t->entry < PPC_CODE_BASE || t->entry >= PPC_CODE_BASE + PPC_CODE_SIZE)
        {
            LOG_KERNEL(ERROR, "Thread %u: entry 0x%08X is outside the code range", t->id, t->entry);
        }
        else
        {
            try
            {
                ctx->ctr.u64 = t->entry; // as a bctrl would leave it (--trace-lr relies on ctr)
                PPCFunc* fn = PPC_LOOKUP_FUNC(base, t->entry);
                fn(*ctx, base);
                exit_code = ctx->r3.u32;
            }
            catch (const ThreadExit& e)
            {
                exit_code = e.code;
            }
        }
        LOG_KERNEL(INFO, "Thread %u (entry 0x%08X) exited with 0x%08X", t->id, t->entry, exit_code);
        std::lock_guard lock(g_dispatch);
        t->exit_code = exit_code;
        t->signaled = true;
        WriteSignalState(*t);
        g_dispatch_cv.notify_all();
    }

    DWORD WINAPI HostThreadProc(LPVOID param)
    {
        auto* t = static_cast<Thread*>(param);
        t_thread = t;
        {
            std::unique_lock lock(g_dispatch);
            g_dispatch_cv.wait(lock, [&] { return t->suspend_count <= 0; });
            t->started = true;
        }
        RunThreadBody(t);
        return 0;
    }

    std::shared_ptr<Thread> CreateThreadObject(uint32_t entry, uint32_t r3, uint32_t r4, uint32_t stack_size,
                                               bool suspended, SIZE_T host_stack)
    {
        auto t = std::make_shared<Thread>();
        t->type = kTypeThread;
        t->guest_addr = AllocBody(kTypeThread, kThreadBodySize);
        t->id = g_next_thread_id.fetch_add(1);
        t->entry = entry;
        t->arg_r3 = r3;
        t->arg_r4 = r4;
        t->stack_size = (stack_size > kMinGuestStack ? stack_size + 0xFFFF : kMinGuestStack) & ~0xFFFFu;
        t->stack = GuestMemory::Alloc(t->stack_size, 0x10000);
        t->pcr = GuestMemory::Alloc(kPcrSize, 0x1000);
        t->suspend_count = suspended ? 1 : 0;
        if (t->guest_addr == 0 || t->stack == 0 || t->pcr == 0)
            return nullptr;
        GuestMemory::Write32(t->pcr + kPcrCurrentThread, t->guest_addr);
        GuestMemory::Write32(t->guest_addr + kThreadId, t->id);
        {
            std::lock_guard lock(g_table_mutex);
            g_threads.emplace(t->id, t);
        }
        t->host = CreateThread(nullptr, host_stack, HostThreadProc, t.get(), STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
        if (t->host == nullptr)
        {
            LOG_KERNEL(ERROR, "CreateThread failed (%lu)", GetLastError());
            return nullptr;
        }
        return t;
    }

    std::shared_ptr<Thread> ThreadFromPointer(uint32_t ptr)
    {
        auto o = FromPointer(ptr);
        return std::dynamic_pointer_cast<Thread>(o);
    }
}

namespace Kernel
{
    bool SetEventHandle(uint32_t handle)
    {
        auto o = FromHandle(handle);
        return o != nullptr && SetEvent(o, true) >= 0;
    }

    bool ResetEventHandle(uint32_t handle)
    {
        auto o = FromHandle(handle);
        return o != nullptr && SetEvent(o, false) >= 0;
    }

    bool CloseObjectHandle(uint32_t handle)
    {
        // The object (and its guest body) stays alive: Ke*/Ob* callers may still hold the
        // body pointer, and a thread keeps running after its handle is closed.
        std::lock_guard lock(g_table_mutex);
        return g_handles.erase(handle) != 0;
    }

    bool StartMainThread(uint32_t entry)
    {
        auto t = CreateThreadObject(entry, 0, 0, 1024 * 1024, false, kMainHostStackSize);
        if (t == nullptr)
            return false;
        AddHandle(t);
        g_main_thread_host = t->host;
        LOG_KERNEL(INFO, "Main thread %u: entry 0x%08X, stack 0x%08X-0x%08X, r13 placeholder 0x%08X (zeroed)", t->id,
                   entry, t->stack, t->stack + t->stack_size, t->pcr);
        return true;
    }

    bool WaitMainThread(uint32_t timeout_ms)
    {
        return g_main_thread_host == nullptr || WaitForSingleObject(g_main_thread_host, timeout_ms) != WAIT_TIMEOUT;
    }

    bool RunMainThread(uint32_t entry, uint32_t timeout_ms)
    {
        return !StartMainThread(entry) || WaitMainThread(timeout_ms);
    }

    void LogAllThreads()
    {
        std::lock_guard lock(g_table_mutex);
        for (const auto& [id, t] : g_threads)
        {
            const PPCContext* c = t->ctx;
            if (c == nullptr)
            {
                LOG_KERNEL(ERROR, "  thread %u: entry 0x%08X not started (suspend %d)", id, t->entry, t->suspend_count);
                continue;
            }
            LOG_KERNEL(ERROR, "  thread %u: entry 0x%08X %s lr=%08X ctr=%08X r1=%08X r3=%08X r4=%08X r31=%08X", id, t->entry,
                       t->signaled ? "exited" : "running", uint32_t(c->lr), c->ctr.u32, c->r1.u32, c->r3.u32, c->r4.u32,
                       c->r31.u32);
            // Guest back chain: 0(r1) = caller frame; functions save LR at -8 of the caller's
            // frame (stw r12,-8(r1) before stwu), so return addresses are at frame - 8.
            char chain[512];
            int len = 0;
            uint32_t frame = c->r1.u32;
            for (int i = 0; i < 16 && frame >= t->stack && frame < t->stack + t->stack_size; i++)
            {
                const uint32_t next = GuestMemory::Read32(frame);
                if (next <= frame || next >= t->stack + t->stack_size)
                    break;
                len += snprintf(chain + len, sizeof(chain) - len, " %08X", GuestMemory::Read32(next - 8));
                frame = next;
            }
            if (len > 0)
                LOG_KERNEL(ERROR, "    return addresses:%s", chain);
        }
    }

    uint32_t StartRuntimeThread(const char* name, std::function<void(PPCContext&, uint8_t*)> body)
    {
        auto t = CreateThreadObject(0, 0, 0, 0, true, kHostStackSize);
        if (t == nullptr)
            return 0;
        t->name = name;
        t->host_body = std::move(body);
        {
            std::lock_guard lock(g_dispatch);
            t->suspend_count = 0;
            g_dispatch_cv.notify_all();
        }
        LOG_KERNEL(INFO, "Runtime thread %u: %s", t->id, name);
        return t->id;
    }

    void SetCurrentProcessor(uint8_t processor)
    {
        if (t_thread != nullptr)
            SetPcrProcessor(t_thread->pcr, processor);
    }

    PPCContext* CurrentContext()
    {
        return t_thread != nullptr ? t_thread->ctx : nullptr;
    }

    uint32_t CurrentThreadId()
    {
        return t_thread != nullptr ? t_thread->id : 0;
    }
}

// ---------------------------------------------------------------------------------------
// Events
// ---------------------------------------------------------------------------------------

// NtCreateEvent(u32* handle_out, OBJECT_ATTRIBUTES* attrs, u32 event_type, u32 initial_state)
// event_type 0 = notification (manual reset), 1 = synchronization (auto reset).
PPC_FUNC(__imp__NtCreateEvent)
{
    (void)base;
    IMPORT_ENTER(NtCreateEvent);
    const uint32_t handle_out = ctx.r3.u32, attrs = ctx.r4.u32, type = ctx.r5.u32, initial = ctx.r6.u32;
    if (attrs != 0 && GuestMemory::Read32(attrs + 4) != 0)
        LOG_KERNEL(WARN, "NtCreateEvent: named events are not shared yet (attrs 0x%08X, lr=%08X)", attrs,
                   uint32_t(ctx.lr));
    auto ev = std::make_shared<Event>();
    ev->type = type == 0 ? kTypeNotificationEvent : kTypeSynchronizationEvent;
    ev->manual_reset = type == 0;
    ev->signaled = initial != 0;
    ev->guest_addr = AllocBody(ev->type, kEventBodySize);
    if (ev->guest_addr == 0)
    {
        ctx.r3.u64 = X_STATUS_NO_MEMORY;
        return;
    }
    WriteSignalState(*ev);
    const uint32_t h = AddHandle(ev);
    if (handle_out != 0)
        GuestMemory::Write32(handle_out, h);
    LOG_KERNEL(TRACE, "NtCreateEvent -> %08X (%s, initial %u)", h, ev->manual_reset ? "manual" : "auto", initial);
    ctx.r3.u64 = X_STATUS_SUCCESS;
}

// NtSetEvent(u32 handle, u32* previous_state)
PPC_FUNC(__imp__NtSetEvent)
{
    (void)base;
    IMPORT_ENTER(NtSetEvent);
    const int previous = SetEvent(FromHandle(ctx.r3.u32), true);
    if (previous < 0)
    {
        LOG_KERNEL(WARN, "NtSetEvent: %08X is not an event (lr=%08X)", ctx.r3.u32, uint32_t(ctx.lr));
        ctx.r3.u64 = X_STATUS_INVALID_HANDLE;
        return;
    }
    if (ctx.r4.u32 != 0)
        GuestMemory::Write32(ctx.r4.u32, uint32_t(previous));
    ctx.r3.u64 = X_STATUS_SUCCESS;
}

// NtClearEvent(u32 handle)
PPC_FUNC(__imp__NtClearEvent)
{
    (void)base;
    IMPORT_ENTER(NtClearEvent);
    if (SetEvent(FromHandle(ctx.r3.u32), false) < 0)
    {
        LOG_KERNEL(WARN, "NtClearEvent: %08X is not an event (lr=%08X)", ctx.r3.u32, uint32_t(ctx.lr));
        ctx.r3.u64 = X_STATUS_INVALID_HANDLE;
        return;
    }
    ctx.r3.u64 = X_STATUS_SUCCESS;
}

// KeSetEvent(KEVENT* event, u32 increment, u32 wait) -> previous state
PPC_FUNC(__imp__KeSetEvent)
{
    (void)base;
    IMPORT_ENTER(KeSetEvent);
    const int previous = SetEvent(FromPointer(ctx.r3.u32), true);
    if (previous < 0)
        LOG_KERNEL(WARN, "KeSetEvent: 0x%08X is not an event (lr=%08X)", ctx.r3.u32, uint32_t(ctx.lr));
    ctx.r3.u64 = previous < 0 ? 0 : uint32_t(previous);
}

// KeResetEvent(KEVENT* event) -> previous state
PPC_FUNC(__imp__KeResetEvent)
{
    (void)base;
    IMPORT_ENTER(KeResetEvent);
    const int previous = SetEvent(FromPointer(ctx.r3.u32), false);
    if (previous < 0)
        LOG_KERNEL(WARN, "KeResetEvent: 0x%08X is not an event (lr=%08X)", ctx.r3.u32, uint32_t(ctx.lr));
    ctx.r3.u64 = previous < 0 ? 0 : uint32_t(previous);
}

// ---------------------------------------------------------------------------------------
// Waits
// ---------------------------------------------------------------------------------------

// NtWaitForSingleObjectEx(u32 handle, u32 wait_mode, u32 alertable, u64* timeout)
PPC_FUNC(__imp__NtWaitForSingleObjectEx)
{
    (void)base;
    IMPORT_ENTER(NtWaitForSingleObjectEx);
    auto o = FromHandle(ctx.r3.u32);
    if (o == nullptr)
    {
        LOG_KERNEL(WARN, "NtWaitForSingleObjectEx: invalid handle %08X (lr=%08X)", ctx.r3.u32, uint32_t(ctx.lr));
        ctx.r3.u64 = X_STATUS_INVALID_HANDLE;
        return;
    }
    ctx.r3.u64 = Wait(o, ctx.r6.u32);
}

// KeWaitForSingleObject(void* object, u32 wait_reason, u32 processor_mode, u32 alertable, u64* timeout)
PPC_FUNC(__imp__KeWaitForSingleObject)
{
    (void)base;
    IMPORT_ENTER(KeWaitForSingleObject);
    auto o = FromPointer(ctx.r3.u32);
    if (o == nullptr)
    {
        LOG_KERNEL(WARN, "KeWaitForSingleObject: unsupported object 0x%08X (lr=%08X)", ctx.r3.u32, uint32_t(ctx.lr));
        ctx.r3.u64 = X_STATUS_INVALID_PARAMETER;
        return;
    }
    ctx.r3.u64 = Wait(o, ctx.r7.u32);
}

// ---------------------------------------------------------------------------------------
// Threads
// ---------------------------------------------------------------------------------------

// ExCreateThread(u32* handle_out, u32 stack_size, u32* thread_id_out, u32 xapi_startup,
//                u32 start_routine, u32 start_context, u32 creation_flags)
// Verified at the XAPI CreateThread wrapper sub_826BD950: r6 = XAPI startup 0x826BE498,
// r7 = start routine, r8 = context, r9 = flags (bit 0 = suspended, bits 24-31 = affinity).
// With an XAPI startup routine the thread runs startup(start_routine, start_context).
PPC_FUNC(__imp__ExCreateThread)
{
    (void)base;
    IMPORT_ENTER(ExCreateThread);
    const uint32_t handle_out = ctx.r3.u32, stack_size = ctx.r4.u32, id_out = ctx.r5.u32;
    const uint32_t startup = ctx.r6.u32, routine = ctx.r7.u32, context = ctx.r8.u32, flags = ctx.r9.u32;
    const uint32_t entry = startup != 0 ? startup : routine;
    const uint32_t r3 = startup != 0 ? routine : context;
    const uint32_t r4 = startup != 0 ? context : 0;
    auto t = CreateThreadObject(entry, r3, r4, stack_size, (flags & X_CREATE_SUSPENDED) != 0, kHostStackSize);
    if (t == nullptr)
    {
        ctx.r3.u64 = X_STATUS_NO_MEMORY;
        return;
    }
    t->affinity = flags >> 24;
    SetPcrProcessor(t->pcr, ProcessorFromAffinity(t->affinity));
    const uint32_t h = AddHandle(t); // also keeps the thread alive when the object is returned
    if (handle_out != 0)
        GuestMemory::Write32(handle_out, (flags & X_CREATE_RETURN_OBJECT) != 0 ? t->guest_addr : h);
    if (id_out != 0)
        GuestMemory::Write32(id_out, t->id);
    LOG_KERNEL(INFO, "ExCreateThread: thread %u handle %08X%s routine 0x%08X ctx 0x%08X%s stack 0x%X (lr=%08X)", t->id, h,
               (flags & X_CREATE_RETURN_OBJECT) != 0 ? " (object returned)" : "", routine, context,
               (flags & X_CREATE_SUSPENDED) ? " suspended" : "", t->stack_size, uint32_t(ctx.lr));
    ctx.r3.u64 = X_STATUS_SUCCESS;
}

// NtResumeThread(u32 handle, u32* previous_suspend_count)
PPC_FUNC(__imp__NtResumeThread)
{
    (void)base;
    IMPORT_ENTER(NtResumeThread);
    auto t = std::dynamic_pointer_cast<Thread>(FromHandle(ctx.r3.u32));
    if (t == nullptr)
    {
        ctx.r3.u64 = X_STATUS_INVALID_HANDLE;
        return;
    }
    int previous;
    {
        // A thread that suspended itself waits on g_dispatch_cv (NtSuspendThread); one
        // suspended by another thread was stopped with SuspendThread and is resumed here.
        std::lock_guard lock(g_dispatch);
        previous = t->suspend_count;
        LOG_KERNEL(INFO, "NtResumeThread: thread %u (count %d -> %d) (lr=%08X)", t->id, previous,
                   previous > 0 ? previous - 1 : 0, uint32_t(ctx.lr));
        if (t->suspend_count > 0)
        {
            t->suspend_count--;
            if (t->host_suspends > 0)
            {
                t->host_suspends--;
                ResumeThread(t->host);
            }
        }
        else if (t->started && t.get() != t_thread)
            t->resume_pending = true; // see NtSuspendThread
        g_dispatch_cv.notify_all();
    }
    if (ctx.r4.u32 != 0)
        GuestMemory::Write32(ctx.r4.u32, uint32_t(previous));
    ctx.r3.u64 = X_STATUS_SUCCESS;
}

// NtSuspendThread(u32 handle, u32* previous_suspend_count)
PPC_FUNC(__imp__NtSuspendThread)
{
    (void)base;
    IMPORT_ENTER(NtSuspendThread);
    auto t = std::dynamic_pointer_cast<Thread>(FromHandle(ctx.r3.u32));
    if (t == nullptr)
    {
        ctx.r3.u64 = X_STATUS_INVALID_HANDLE;
        return;
    }
    int previous;
    const auto log = [&] {
        LOG_KERNEL(INFO, "NtSuspendThread: thread %u (count %d -> %d)%s (lr=%08X)", t->id, previous, previous + 1,
                   t.get() == t_thread ? " itself" : "", uint32_t(ctx.lr));
    };
    if (t.get() == t_thread)
    {
        // Suspending itself: block until the count drops back to 0. The count changes under
        // g_dispatch, so a resume from another thread can never be lost between the
        // increment and the wait (with a host SuspendThread after the increment, a resume in
        // between found the thread still running, did nothing, and the thread then stayed
        // suspended: the movie player's threads suspend themselves this way and the player
        // resumes them to shut them down).
        //
        // A resume that found the thread running is not lost either: the movie player's
        // threads (sub_82752958) set an "idle" event, check a stop flag and then suspend
        // themselves; the player sets the flag and resumes them. On the console the player
        // evidently never runs in the gap between the check and the suspend (presumably the
        // threads share a hardware thread); on the host it can, and its resume then found
        // nothing to resume (1 run in 6 hung after a movie). So such a resume makes the
        // thread's next self-suspend return at once (the player's threads re-check their flag
        // after every resume, so an early return only costs one more loop).
        std::unique_lock lock(g_dispatch);
        previous = t->suspend_count;
        if (t->resume_pending)
        {
            t->resume_pending = false;
            LOG_KERNEL(INFO, "NtSuspendThread: thread %u itself, already resumed: returns at once (lr=%08X)", t->id,
                       uint32_t(ctx.lr));
        }
        else
        {
            t->suspend_count++;
            log();
            g_dispatch_cv.wait(lock, [&] { return t->suspend_count <= 0; });
        }
    }
    else
    {
        // Another thread: stop it under the lock, so the resume that undoes this cannot run
        // before it.
        std::lock_guard lock(g_dispatch);
        previous = t->suspend_count++;
        log();
        if (t->started)
        {
            SuspendThread(t->host);
            t->host_suspends++;
        }
    }
    if (ctx.r4.u32 != 0)
        GuestMemory::Write32(ctx.r4.u32, uint32_t(previous));
    ctx.r3.u64 = X_STATUS_SUCCESS;
}

// ExTerminateThread(u32 exit_code): never returns.
PPC_FUNC(__imp__ExTerminateThread)
{
    (void)base;
    IMPORT_ENTER(ExTerminateThread);
    throw ThreadExit{ctx.r3.u32};
}

// KeDelayExecutionThread(u32 processor_mode, u32 alertable, u64* interval)
PPC_FUNC(__imp__KeDelayExecutionThread)
{
    (void)base;
    IMPORT_ENTER(KeDelayExecutionThread);
    const auto deadline = Deadline(ctx.r5.u32);
    if (!deadline || *deadline <= std::chrono::steady_clock::now())
        SwitchToThread();
    else
        std::this_thread::sleep_until(*deadline);
    ctx.r3.u64 = X_STATUS_SUCCESS;
}

// NtYieldExecution()
PPC_FUNC(__imp__NtYieldExecution)
{
    (void)base;
    IMPORT_ENTER(NtYieldExecution);
    SwitchToThread();
    ctx.r3.u64 = X_STATUS_SUCCESS;
}

// KeSetAffinityThread(KTHREAD* thread, u32 affinity) -> previous affinity.
// VERIFIED_NOOP (host scheduling): the mask is recorded and returned and the thread's PCR
// processor number follows it, but host scheduling is left to Windows (pinning guest
// hardware threads to host cores would only add contention).
PPC_FUNC(__imp__KeSetAffinityThread)
{
    (void)base;
    IMPORT_ENTER(KeSetAffinityThread);
    auto t = ThreadFromPointer(ctx.r3.u32);
    if (t == nullptr)
    {
        LOG_KERNEL(WARN, "KeSetAffinityThread: 0x%08X is not a thread (lr=%08X)", ctx.r3.u32, uint32_t(ctx.lr));
        ctx.r3.u64 = 0;
        return;
    }
    const uint32_t previous = t->affinity;
    t->affinity = ctx.r4.u32;
    SetPcrProcessor(t->pcr, ProcessorFromAffinity(t->affinity));
    ctx.r3.u64 = previous;
}

// KeSetBasePriorityThread(KTHREAD* thread, s32 increment) -> previous increment.
// VERIFIED_NOOP: recorded only; host priorities are not changed.
PPC_FUNC(__imp__KeSetBasePriorityThread)
{
    (void)base;
    IMPORT_ENTER(KeSetBasePriorityThread);
    auto t = ThreadFromPointer(ctx.r3.u32);
    if (t == nullptr)
    {
        LOG_KERNEL(WARN, "KeSetBasePriorityThread: 0x%08X is not a thread (lr=%08X)", ctx.r3.u32, uint32_t(ctx.lr));
        ctx.r3.u64 = 0;
        return;
    }
    const uint32_t previous = t->priority;
    t->priority = ctx.r4.u32;
    ctx.r3.u64 = previous;
}

// KeQueryBasePriorityThread(KTHREAD* thread) -> increment set by KeSetBasePriorityThread
PPC_FUNC(__imp__KeQueryBasePriorityThread)
{
    (void)base;
    IMPORT_ENTER(KeQueryBasePriorityThread);
    auto t = ThreadFromPointer(ctx.r3.u32);
    ctx.r3.u64 = t != nullptr ? t->priority : 0;
}

// KeSetDisableBoostThread(KTHREAD* thread, u32 disable) -> previous value.
// VERIFIED_NOOP: recorded only (no priority boosts on the host side).
PPC_FUNC(__imp__KeSetDisableBoostThread)
{
    (void)base;
    IMPORT_ENTER(KeSetDisableBoostThread);
    auto t = ThreadFromPointer(ctx.r3.u32);
    const uint32_t previous = t != nullptr ? t->disable_boost : 0;
    if (t != nullptr)
        t->disable_boost = ctx.r4.u32;
    ctx.r3.u64 = previous;
}

// ---------------------------------------------------------------------------------------
// Object manager
// ---------------------------------------------------------------------------------------

// ObReferenceObjectByHandle(u32 handle, u32 object_type, u32* object_out)
PPC_FUNC(__imp__ObReferenceObjectByHandle)
{
    (void)base;
    IMPORT_ENTER(ObReferenceObjectByHandle);
    auto o = FromHandle(ctx.r3.u32);
    if (o == nullptr)
    {
        LOG_KERNEL(WARN, "ObReferenceObjectByHandle: invalid handle %08X (lr=%08X)", ctx.r3.u32, uint32_t(ctx.lr));
        ctx.r3.u64 = X_STATUS_INVALID_HANDLE;
        return;
    }
    if (ctx.r5.u32 != 0)
        GuestMemory::Write32(ctx.r5.u32, o->guest_addr);
    ctx.r3.u64 = X_STATUS_SUCCESS;
}

// ObDereferenceObject(void* object)
// VERIFIED_NOOP: objects are never destroyed while the title runs (see CloseObjectHandle),
// so reference counts have nothing to release.
PPC_FUNC(__imp__ObDereferenceObject)
{
    (void)base;
    IMPORT_ENTER(ObDereferenceObject);
}

// ObLookupThreadByThreadId(u32 thread_id, u32* thread_out)
PPC_FUNC(__imp__ObLookupThreadByThreadId)
{
    (void)base;
    IMPORT_ENTER(ObLookupThreadByThreadId);
    std::shared_ptr<Thread> t;
    {
        std::lock_guard lock(g_table_mutex);
        auto it = g_threads.find(ctx.r3.u32);
        if (it != g_threads.end())
            t = it->second;
    }
    if (t == nullptr)
    {
        LOG_KERNEL(WARN, "ObLookupThreadByThreadId: no thread %u (lr=%08X)", ctx.r3.u32, uint32_t(ctx.lr));
        ctx.r3.u64 = X_STATUS_INVALID_PARAMETER;
        return;
    }
    if (ctx.r4.u32 != 0)
        GuestMemory::Write32(ctx.r4.u32, t->guest_addr);
    ctx.r3.u64 = X_STATUS_SUCCESS;
}

// ---------------------------------------------------------------------------------------
// IRQL, spin locks, critical regions
// Spin locks are a guest u32: 0 = free, otherwise the owner's guest thread id.
// ---------------------------------------------------------------------------------------

namespace
{
    thread_local uint32_t t_irql = 0;

    std::atomic_ref<uint32_t> LockWord(uint32_t ptr)
    {
        return std::atomic_ref<uint32_t>(*reinterpret_cast<uint32_t*>(GuestMemory::Base() + ptr));
    }

    uint32_t OwnerValue()
    {
        const uint32_t id = Kernel::CurrentThreadId() != 0 ? Kernel::CurrentThreadId() : 0xFFFF;
        return _byteswap_ulong(id); // stored big-endian
    }

    void Acquire(uint32_t ptr)
    {
        auto word = LockWord(ptr);
        uint32_t expected = 0;
        while (!word.compare_exchange_weak(expected, OwnerValue(), std::memory_order_acquire))
        {
            expected = 0;
            YieldProcessor();
        }
    }

    void Release(uint32_t ptr)
    {
        LockWord(ptr).store(0, std::memory_order_release);
    }
}

// KfAcquireSpinLock(u32* lock) -> previous IRQL
PPC_FUNC(__imp__KfAcquireSpinLock)
{
    (void)base;
    IMPORT_ENTER(KfAcquireSpinLock);
    const uint32_t previous = t_irql;
    t_irql = 2; // DISPATCH_LEVEL
    Acquire(ctx.r3.u32);
    ctx.r3.u64 = previous;
}

// KfReleaseSpinLock(u32* lock, u32 old_irql)
PPC_FUNC(__imp__KfReleaseSpinLock)
{
    (void)base;
    IMPORT_ENTER(KfReleaseSpinLock);
    Release(ctx.r3.u32);
    t_irql = ctx.r4.u32;
}

// KeAcquireSpinLockAtRaisedIrql(u32* lock)
PPC_FUNC(__imp__KeAcquireSpinLockAtRaisedIrql)
{
    (void)base;
    IMPORT_ENTER(KeAcquireSpinLockAtRaisedIrql);
    Acquire(ctx.r3.u32);
}

// KeReleaseSpinLockFromRaisedIrql(u32* lock)
PPC_FUNC(__imp__KeReleaseSpinLockFromRaisedIrql)
{
    (void)base;
    IMPORT_ENTER(KeReleaseSpinLockFromRaisedIrql);
    Release(ctx.r3.u32);
}

// KeTryToAcquireSpinLockAtRaisedIrql(u32* lock) -> TRUE if acquired
PPC_FUNC(__imp__KeTryToAcquireSpinLockAtRaisedIrql)
{
    (void)base;
    IMPORT_ENTER(KeTryToAcquireSpinLockAtRaisedIrql);
    uint32_t expected = 0;
    ctx.r3.u64 = LockWord(ctx.r3.u32).compare_exchange_strong(expected, OwnerValue(), std::memory_order_acquire) ? 1 : 0;
}

// KeRaiseIrqlToDpcLevel() -> previous IRQL
PPC_FUNC(__imp__KeRaiseIrqlToDpcLevel)
{
    (void)base;
    IMPORT_ENTER(KeRaiseIrqlToDpcLevel);
    ctx.r3.u64 = t_irql;
    t_irql = 2;
}

// KfLowerIrql(u32 irql)
PPC_FUNC(__imp__KfLowerIrql)
{
    (void)base;
    IMPORT_ENTER(KfLowerIrql);
    t_irql = ctx.r3.u32;
}

// KeEnterCriticalRegion() / KeLeaveCriticalRegion()
// VERIFIED_NOOP: these only disable/enable normal kernel APC delivery, and APCs are not
// delivered by this runtime yet.
PPC_FUNC(__imp__KeEnterCriticalRegion)
{
    (void)base;
    IMPORT_ENTER(KeEnterCriticalRegion);
}

PPC_FUNC(__imp__KeLeaveCriticalRegion)
{
    (void)base;
    IMPORT_ENTER(KeLeaveCriticalRegion);
}

// ---------------------------------------------------------------------------------------
// Headless test milestones
// ---------------------------------------------------------------------------------------

namespace
{
    std::atomic<uint64_t> g_exit_after_swaps{0};
    std::string g_exit_on_open; // lower case; set before the title starts, read-only afterwards

    std::string ToLower(std::string s)
    {
        for (char& c : s)
            c = char(tolower(static_cast<unsigned char>(c)));
        return s;
    }

    [[noreturn]] void ExitMilestone(const char* what, const std::string& detail)
    {
        LOG_KERNEL(INFO, "Milestone reached: %s %s (thread %u); exiting with code 0", what, detail.c_str(),
                   Kernel::CurrentThreadId());
        ExitProcess(0);
    }
}

void Kernel::SetExitAfterSwaps(uint64_t swaps)
{
    g_exit_after_swaps = swaps;
}

void Kernel::SetExitOnOpen(const std::string& substring)
{
    g_exit_on_open = ToLower(substring);
}

void Kernel::NoteSwap(uint64_t swap_count)
{
    const uint64_t limit = g_exit_after_swaps.load();
    if (limit != 0 && swap_count >= limit)
        ExitMilestone("VdSwap count", std::to_string(swap_count));
}

void Kernel::NoteFileOpened(const std::string& guest_path)
{
    if (!g_exit_on_open.empty() && ToLower(guest_path).find(g_exit_on_open) != std::string::npos)
        ExitMilestone("file opened", guest_path);
}
