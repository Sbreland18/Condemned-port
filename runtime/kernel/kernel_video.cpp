// Headless video kernel calls (Vd*) and a minimal "null GPU" so graphics setup can finish
// without a renderer (Phase 1). Nothing is drawn. The null GPU:
// - walks the ring buffer and its indirect buffers (PM4 packets) and executes only the
//   packets that have CPU-visible effects: register writes, memory writes, shadowed event
//   writes (fences) and interrupts; draw/state packets are skipped and counted;
// - reports progress through the read-pointer write-back word;
// - delivers a 60 Hz vblank interrupt.
//
// Facts used, and where they were checked:
// - Ring write pointer: the title stores it to guest 0x7FC80714 (register 0x1C5, CP_RB_WPTR
//   in Xenia's register table): `stw r4,1812(r11)` with r11 = 0x7FC80000 (ppc_recomp.202.cpp).
// - VdInitializeRingBuffer(r3 = physical base from MmGetPhysicalAddress, r4 = log2 of the
//   size in 8-byte units): sub_826CD088 passes log2(bytes) - 3 (boot log: 12 for 0x8000).
// - VdEnableRingBufferRPtrWriteBack(r3 = physical address, r4 = block size log2); the title
//   computes r3 = phys(device[10384] + 60) inline at 0x826CD2A4.
// - Packet format, checked against the title's own ring contents: type-3 header
//   0xC0114800 = ME_INIT with 18 data dwords, 0xC0013F00 = INDIRECT_BUFFER (address, size
//   in dwords), type-0 register writes, 0xC0043C00 = WAIT_REG_MEM (5 dwords), 0xC0025800 =
//   EVENT_WRITE_SHD (initiator, address | endian, value). The fences written this way land
//   at physical 0x9000 = guest 0xE0008000, which is the word the title polls
//   (device[10384]) while waiting for the GPU.
// - Address low 2 bits = endian swap mode; mode 2 (8-in-32) is used for the fences above,
//   whose values are guest pointers/counters read with lwz, so mode 2 stores big-endian.
// - The interrupt callback sub_826CB210 is called as callback(source, user_data):
//   source 1 = command-processor interrupt, 0 = vblank; for a vblank it only proceeds when
//   bit 0 of the register at guest 0x7FC86544 is set.
// - The GPU hang check sub_826DEB98 fails after 2000 ms without read-pointer progress.

#include "kernel_video.h"
#include "guest_memory.h"
#include "imports.h"
#include "kernel_objects.h"
#include "log.h"

#include <ppc_context.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

namespace
{
    using Video::kRegisterBase;  // guest GPU register block
    using Video::kRegisterCount;
    constexpr uint32_t kRegCpRbWptr = kRegisterBase + 0x1C5 * 4;
    constexpr uint32_t kRegVblankStatus = 0x7FC86544;    // tested by the vblank path of the callback
    // Display timing registers read by the GPU callback sub_826CA318: it computes
    // (reg 0x194C * 100) / (reg 0x1961 & 0xFFF) and traps (twllei) on a zero divisor, i.e. the
    // current scanline as a percentage of the visible height. Names per Xenia's register
    // table: D1MODE_V_COUNTER (0x194C) and D1MODE_VIEWPORT_SIZE (0x1961, width << 16 | height).
    // The title runs at 1280x720 (VdQueryVideoFlags caller passes r4 = 0x500, r5 = 0x2D0).
    constexpr uint32_t kRegD1ModeVCounter = kRegisterBase + 0x194C * 4;
    constexpr uint32_t kRegD1ModeViewportSize = kRegisterBase + 0x1961 * 4;
    constexpr uint32_t kDisplayWidth = 1280, kDisplayHeight = 720;
    constexpr auto kVblankPeriod = std::chrono::microseconds(16667);

    // PM4 type-3 opcodes handled here (values as seen in the title's ring, see above).
    // Scratch registers with memory write-back. The title programs SCRATCH_ADDR = 0xA000 (the
    // physical address of its interrupt mailbox, device[10388] = guest 0xE0009000) and
    // SCRATCH_UMSK = 0x20033 in its first indirect buffer, then posts GPU callbacks by writing
    // scratch 4/5 (function, argument) and scratch 0 (CPU mask) before a PM4 INTERRUPT; its
    // interrupt handler sub_826CB210 reads them back from mailbox +16/+20/+0. Register
    // numbers as in Xenia's register table (SCRATCH_REG0..7 = 0x578..0x57F, UMSK 0x1DC,
    // ADDR 0x1DD), matching those buffer contents.
    constexpr uint32_t kRegScratchUmsk = 0x1DC;
    constexpr uint32_t kRegScratchAddr = 0x1DD;
    constexpr uint32_t kRegScratch0 = 0x578;
    constexpr uint32_t kRegCoherStatusHost = 0xA31; // name per Xenia's register table

    constexpr uint32_t PM4_NOP = 0x10;
    // Predicated tiling. The title's D3D replays one command buffer per screen tile: before
    // each pass it sets the bin select (0x51), and draws/fences/callbacks are tagged with
    // a mask (0x50) and the predicate bit (bit 0 of the type-3 header). A predicated packet
    // runs only if (mask & select) != 0, so per-frame side effects (e.g. the movie player's
    // frame-release callback in its draw buffer) happen once per frame, not once per tile.
    // Opcodes and the predicate rule as in Xenia's command processor; operands (high word
    // first) as in the title's buffers: mask 0x3 / 0xC / 0xF / 0x80000000, select 0x8 /
    // 0x80000002 / all ones.
    constexpr uint32_t PM4_SET_BIN_MASK = 0x50;
    constexpr uint32_t PM4_SET_BIN_SELECT = 0x51;
    constexpr uint32_t PM4_ME_INIT = 0x48;
    constexpr uint32_t PM4_INDIRECT_BUFFER = 0x3F;
    constexpr uint32_t PM4_IM_LOAD = 0x27; // as in runtime/gpu/command_processor.cpp
    constexpr uint32_t PM4_WAIT_REG_MEM = 0x3C;
    constexpr uint32_t PM4_EVENT_WRITE_SHD = 0x58;
    constexpr uint32_t PM4_MEM_WRITE = 0x3D;
    constexpr uint32_t PM4_INTERRUPT = 0x54;
    // Runtime-private type-3 opcode for the swap packet that VdSwap writes (not a hardware
    // opcode; Xenia uses the same value, PM4_XE_SWAP, for the same purpose). Its first data
    // dword is kSwapMagic, so a stray 0x64 packet is not mistaken for a swap.
    constexpr uint32_t PM4_RUNTIME_SWAP = 0x64;
    constexpr uint32_t kSwapMagic = 0x53574150; // 'SWAP'

    std::mutex g_mutex;
    uint32_t g_callback = 0, g_callback_user = 0;
    uint32_t g_ring_phys = 0, g_ring_size_log2 = 0;
    uint32_t g_writeback_phys = 0;
    std::atomic<bool> g_gpu_running{false};
    std::atomic<uint64_t> g_vblanks{0};
    std::atomic<uint64_t> g_fences{0};
    Video::SwapHandler g_swap_handler; // set before the title starts, read-only afterwards
    Video::CommandSink* g_sink = nullptr; // likewise
    std::atomic<uint64_t> g_swaps_issued{0}; // VdSwap calls
    Video::SwapIssuedHandler g_swap_issued_handler;

    // Scene cameras of the last frames, by frame number (slot = frame % size). The game thread
    // sets the frame it builds while the GPU thread may still be on earlier ones.
    struct SceneCameraSlot
    {
        uint64_t frame = 0;
        Video::SceneCamera camera;
    };
    std::mutex g_scene_camera_mutex;
    std::array<SceneCameraSlot, 8> g_scene_cameras;

    struct SceneLightSlot
    {
        uint64_t frame = 0;
        std::vector<Video::SceneLight> lights;
    };
    std::mutex g_scene_light_mutex;
    std::array<SceneLightSlot, 8> g_scene_lights;

    struct NullGpu
    {
        PPCContext* ctx = nullptr;
        uint8_t* base = nullptr;
        uint32_t stack_top = 0;
        uint32_t callback = 0, callback_user = 0;
        std::map<uint32_t, uint64_t> skipped; // opcode -> count (logged once per opcode)
        uint64_t indirect_buffers = 0;
        uint64_t bin_mask = ~0ull, bin_select = ~0ull;
        std::vector<uint32_t> sink_data; // packet data handed to the command sink
        // Last packets seen, logged when a WAIT_REG_MEM stalls for long (diagnosis aid).
        struct Recent { uint32_t header, d0, d1, d2; };
        std::array<Recent, 48> recent{};
        uint32_t recent_next = 0;

        void CallInterrupt(uint32_t source)
        {
            if (callback == 0)
                return;
            ctx->r1.u64 = stack_top;
            ctx->r3.u64 = source;
            ctx->r4.u64 = callback_user;
            ctx->ctr.u64 = callback; // as a bctrl would leave it (--trace-lr relies on ctr)
            PPCFunc* fn = PPC_LOOKUP_FUNC(base, callback);
            fn(*ctx, base);
        }

        void WriteRegister(uint32_t index, uint32_t value)
        {
            if (index >= kRegisterCount)
                return;
            // Coherency requests complete at once: the null GPU has no caches. The title polls
            // bit 31 of this register (WAIT_REG_MEM 0xA31, mask 0x80000000, == 0) after each request.
            if (index == kRegCoherStatusHost)
                value &= ~0x80000000u;
            GuestMemory::Write32(kRegisterBase + index * 4, value);
            if (index >= kRegScratch0 && index < kRegScratch0 + 8)
            {
                const uint32_t n = index - kRegScratch0;
                if ((GuestMemory::Read32(kRegisterBase + kRegScratchUmsk * 4) & (1u << n)) != 0)
                {
                    const uint32_t phys = GuestMemory::Read32(kRegisterBase + kRegScratchAddr * 4) + n * 4;
                    if (const uint32_t guest = GuestMemory::PhysicalToGuest(phys); guest != 0)
                        GuestMemory::Write32(guest, value); // big-endian, read by the CPU with lwz
                    else
                        LOG_GPU(WARN, "null GPU: scratch %u write-back to unallocated physical 0x%08X", n, phys);
                }
            }
        }

        void WriteMemory(uint32_t address_and_endian, uint32_t value)
        {
            const uint32_t endian = address_and_endian & 3;
            const uint32_t guest = GuestMemory::PhysicalToGuest(address_and_endian & ~3u);
            if (guest == 0)
            {
                LOG_GPU(WARN, "null GPU: write to unallocated physical 0x%08X ignored", address_and_endian & ~3u);
                return;
            }
            uint32_t v = value;
            switch (endian)
            {
            case 0: v = _byteswap_ulong(value); break;                                   // no swap: little-endian in memory
            case 1: v = ((value & 0x00FF00FF) << 8) | ((value >> 8) & 0x00FF00FF); v = _byteswap_ulong(v); break; // 8-in-16
            case 2: v = value; break;                                                    // 8-in-32: big-endian
            case 3: v = _byteswap_ulong((value << 16) | (value >> 16)); break;           // 16-in-32
            }
            GuestMemory::Write32(guest, v);
        }

        uint32_t ReadMemory(uint32_t address_and_endian)
        {
            const uint32_t guest = GuestMemory::PhysicalToGuest(address_and_endian & ~3u);
            if (guest == 0)
                return 0;
            const uint32_t v = GuestMemory::Read32(guest);
            switch (address_and_endian & 3)
            {
            case 0: return _byteswap_ulong(v);
            case 1: { const uint32_t s = _byteswap_ulong(v); return ((s & 0x00FF00FF) << 8) | ((s >> 8) & 0x00FF00FF); }
            case 3: { const uint32_t s = _byteswap_ulong(v); return (s << 16) | (s >> 16); }
            default: return v;
            }
        }

        // WAIT_REG_MEM (wait_info, address, reference, mask, interval): stall the command
        // stream until (value & mask) <op> reference. wait_info bit 4 selects memory (address |
        // endian) instead of a register index; the low 3 bits select the comparison (title
        // data: 3 = equal, used to wait for the CPU to acknowledge an interrupt through the
        // mailbox, and for the presentation-interval flag the vblank handler clears).
        // Comparison codes as in Xenia: 0 never, 1 <, 2 <=, 3 ==, 4 !=, 5 >=, 6 >, 7 always.
        void WaitRegMem(uint32_t wait_info, uint32_t address, uint32_t reference, uint32_t mask)
        {
            const auto start = std::chrono::steady_clock::now();
            bool warned = false;
            while (g_gpu_running.load())
            {
                const uint32_t value =
                    ((wait_info & 0x10) != 0 ? ReadMemory(address) : GuestMemory::Read32(kRegisterBase + (address & 0x7FFF) * 4)) & mask;
                bool matched = false;
                switch (wait_info & 7)
                {
                case 1: matched = value < reference; break;
                case 2: matched = value <= reference; break;
                case 3: matched = value == reference; break;
                case 4: matched = value != reference; break;
                case 5: matched = value >= reference; break;
                case 6: matched = value > reference; break;
                case 7: matched = true; break;
                default: break;
                }
                if (matched)
                    return;
                if (!warned && std::chrono::steady_clock::now() - start > std::chrono::seconds(5))
                {
                    warned = true;
                    LOG_GPU(WARN, "null GPU: WAIT_REG_MEM %08X on %s 0x%08X (ref %08X mask %08X, now %08X) still waiting after 5 s",
                            wait_info, (wait_info & 0x10) != 0 ? "memory" : "register", address, reference, mask, value);
                    LOG_GPU(WARN, "  SCRATCH_UMSK %08X SCRATCH_ADDR %08X scratch0 %08X scratch4 %08X",
                            GuestMemory::Read32(kRegisterBase + kRegScratchUmsk * 4), GuestMemory::Read32(kRegisterBase + kRegScratchAddr * 4),
                            GuestMemory::Read32(kRegisterBase + kRegScratch0 * 4), GuestMemory::Read32(kRegisterBase + (kRegScratch0 + 4) * 4));
                    for (uint32_t k = 0; k < recent.size(); k++)
                    {
                        const Recent& r = recent[(recent_next + k) % recent.size()];
                        LOG_GPU(WARN, "  earlier packet: %08X %08X %08X %08X", r.header, r.d0, r.d1, r.d2);
                    }
                }
                std::this_thread::sleep_for(std::chrono::microseconds(100));
            }
        }

        // The shaders a buffer loads, for CommandSink::PrefetchShader: packet headers only, the
        // same walk as ExecutePacket.
        void ScanForShaders(uint32_t guest, uint32_t count, int depth)
        {
            for (uint32_t i = 0; i < count;)
            {
                const uint32_t h = GuestMemory::Read32(guest + 4 * i);
                if ((h >> 30) == 0)
                {
                    i += 2 + ((h >> 16) & 0x3FFF);
                    continue;
                }
                if ((h >> 30) != 3)
                {
                    i += (h >> 30) == 1 ? 3 : 1;
                    continue;
                }
                const uint32_t op = (h >> 8) & 0x7F, n = ((h >> 16) & 0x3FFF) + 1;
                if (i + n >= count)
                    break;
                if (op == PM4_IM_LOAD && n >= 2)
                {
                    const uint32_t d0 = GuestMemory::Read32(guest + 4 * (i + 1)), d1 = GuestMemory::Read32(guest + 4 * (i + 2));
                    if (const uint32_t shader = GuestMemory::PhysicalToGuest((d0 & ~3u) & 0x1FFFFFFF); shader != 0)
                        g_sink->PrefetchShader((d0 & 3) == 1, shader, d1 & 0xFFFF);
                }
                else if (op == PM4_INDIRECT_BUFFER && depth < 4)
                {
                    if (const uint32_t ib = GuestMemory::PhysicalToGuest(GuestMemory::Read32(guest + 4 * (i + 1))); ib != 0)
                        ScanForShaders(ib, GuestMemory::Read32(guest + 4 * (i + 2)), depth + 1);
                }
                i += 1 + n;
            }
        }

        // Execute packets in [start, start + count) dwords of a linear buffer at `guest`.
        void ExecuteBuffer(uint32_t guest, uint32_t count, int depth)
        {
            uint32_t i = 0;
            while (i < count)
                i += ExecutePacket([&](uint32_t k) { return GuestMemory::Read32(guest + 4 * k); }, i, depth);
        }

        // Returns the packet size in dwords. `rd(k)` reads dword k of the current buffer.
        template <typename Reader>
        uint32_t ExecutePacket(Reader rd, uint32_t at, int depth)
        {
            const uint32_t h = rd(at);
            recent[recent_next++ % recent.size()] = {h, rd(at + 1), rd(at + 2), rd(at + 3)};
            switch (h >> 30)
            {
            case 0:
            {
                const uint32_t n = ((h >> 16) & 0x3FFF) + 1;
                const uint32_t reg = h & 0x7FFF;
                const bool one_reg = (h & 0x8000) != 0;
                for (uint32_t k = 0; k < n; k++)
                    WriteRegister(one_reg ? reg : reg + k, rd(at + 1 + k));
                return 1 + n;
            }
            case 1:
                WriteRegister(h & 0x7FF, rd(at + 1));
                WriteRegister((h >> 11) & 0x7FF, rd(at + 2));
                return 3;
            case 2:
                return 1;
            default:
                break;
            }
            const uint32_t op = (h >> 8) & 0x7F;
            const uint32_t n = ((h >> 16) & 0x3FFF) + 1;
            LOG_GPU(TRACE, "PM4 type3 op 0x%02X n %u%s: %08X %08X %08X %08X", op, n, (h & 1) ? " (predicated)" : "", rd(at + 1),
                    n > 1 ? rd(at + 2) : 0, n > 2 ? rd(at + 3) : 0, n > 3 ? rd(at + 4) : 0);
            if ((h & 1) != 0 && (bin_mask & bin_select) == 0)
                return 1 + n; // predicated off for the current tile
            switch (op)
            {
            case PM4_INDIRECT_BUFFER:
            {
                const uint32_t phys = rd(at + 1), size = rd(at + 2);
                const uint32_t guest = GuestMemory::PhysicalToGuest(phys);
                if (guest == 0 || depth > 4)
                    LOG_GPU(WARN, "null GPU: indirect buffer at physical 0x%08X (%u dwords) skipped", phys, size);
                else
                {
                    if (++indirect_buffers <= 32)
                        LOG_GPU(INFO, "null GPU: indirect buffer #%llu physical 0x%08X (guest 0x%08X), %u dwords, depth %d",
                                static_cast<unsigned long long>(indirect_buffers), phys, guest, size, depth);
                    if (depth == 0 && g_sink != nullptr)
                        ScanForShaders(guest, size, 0);
                    ExecuteBuffer(guest, size, depth + 1);
                }
                break;
            }
            case PM4_SET_BIN_MASK:
                bin_mask = (uint64_t(rd(at + 1)) << 32) | rd(at + 2);
                break;
            case PM4_SET_BIN_SELECT:
                bin_select = (uint64_t(rd(at + 1)) << 32) | rd(at + 2);
                break;
            case PM4_MEM_WRITE:
                for (uint32_t k = 1; k < n; k++)
                    WriteMemory(rd(at + 1) + 4 * (k - 1), rd(at + 1 + k));
                break;
            case PM4_EVENT_WRITE_SHD:
                WriteMemory(rd(at + 2), rd(at + 3));
                g_fences.fetch_add(1);
                break;
            case PM4_INTERRUPT:
            {
                // Data dword = mask of CPUs (hardware threads) to interrupt; the handler runs once
                // per CPU and uses its PCR processor number to acknowledge (see kernel_objects.cpp).
                const uint32_t cpu_mask = rd(at + 1);
                for (uint8_t cpu = 0; cpu < 6; cpu++)
                {
                    if ((cpu_mask & (1u << cpu)) == 0)
                        continue;
                    Kernel::SetCurrentProcessor(cpu);
                    CallInterrupt(1);
                }
                Kernel::SetCurrentProcessor(0);
                break;
            }
            case PM4_WAIT_REG_MEM:
                WaitRegMem(rd(at + 1), rd(at + 2), rd(at + 3), rd(at + 4));
                break;
            case PM4_RUNTIME_SWAP:
                if (rd(at + 1) == kSwapMagic && g_swap_handler)
                    g_swap_handler(Video::SwapInfo{rd(at + 2)});
                break;
            case PM4_ME_INIT:
            case PM4_NOP:
                break;
            default:
                if (g_sink != nullptr)
                {
                    sink_data.resize(n);
                    for (uint32_t k = 0; k < n; k++)
                        sink_data[k] = rd(at + 1 + k);
                    g_sink->ExecutePacket(op, sink_data.data(), n);
                }
                else if (skipped[op]++ == 0)
                    LOG_GPU(INFO, "null GPU: skipping PM4 opcode 0x%02X (first seen, %u dwords)", op, n);
                break;
            }
            return 1 + n;
        }
    };

    void NullGpuThread(PPCContext& ctx, uint8_t* base)
    {
        NullGpu gpu;
        gpu.ctx = &ctx;
        gpu.base = base;
        gpu.stack_top = ctx.r1.u32;
        uint32_t rptr = 0;
        while (g_gpu_running.load())
        {
            uint32_t ring_phys, ring_log2, writeback_phys;
            {
                std::lock_guard lock(g_mutex);
                gpu.callback = g_callback;
                gpu.callback_user = g_callback_user;
                ring_phys = g_ring_phys;
                ring_log2 = g_ring_size_log2;
                writeback_phys = g_writeback_phys;
            }
            const uint32_t ring = ring_log2 != 0 ? GuestMemory::PhysicalToGuest(ring_phys) : 0;
            const uint32_t writeback = writeback_phys != 0 ? GuestMemory::PhysicalToGuest(writeback_phys) : 0;
            if (ring != 0)
            {
                const uint32_t ring_dwords = 1u << (ring_log2 + 1);
                uint32_t wptr;
                while ((wptr = GuestMemory::Read32(kRegCpRbWptr) & (ring_dwords - 1)) != rptr && g_gpu_running.load())
                {
                    const uint32_t size = gpu.ExecutePacket(
                        [&](uint32_t k) { return GuestMemory::Read32(ring + 4 * (k & (ring_dwords - 1))); }, rptr, 0);
                    rptr = (rptr + size) & (ring_dwords - 1);
                    if (writeback != 0)
                        GuestMemory::Write32(writeback, rptr);
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }

    // 60 Hz vblank on its own guest context, so that it keeps running while the command
    // stream is stalled in a WAIT_REG_MEM (the title waits for the vblank handler there).
    void VblankThread(PPCContext& ctx, uint8_t* base)
    {
        NullGpu sink;
        sink.ctx = &ctx;
        sink.base = base;
        sink.stack_top = ctx.r1.u32;
        GuestMemory::Write32(kRegD1ModeViewportSize, (kDisplayWidth << 16) | kDisplayHeight);
        auto next_vblank = std::chrono::steady_clock::now() + kVblankPeriod;
        while (g_gpu_running.load())
        {
            const auto now = std::chrono::steady_clock::now();
            {
                // Scanline estimate: position within the current 60 Hz frame.
                const auto into_frame = kVblankPeriod - std::chrono::duration_cast<std::chrono::microseconds>(next_vblank - now);
                const auto line = into_frame.count() <= 0 ? 0 : into_frame.count() * kDisplayHeight / kVblankPeriod.count();
                GuestMemory::Write32(kRegD1ModeVCounter, static_cast<uint32_t>(line < kDisplayHeight ? line : kDisplayHeight - 1));
            }
            if (now >= next_vblank)
            {
                next_vblank += kVblankPeriod;
                {
                    std::lock_guard lock(g_mutex);
                    sink.callback = g_callback;
                    sink.callback_user = g_callback_user;
                }
                if (sink.callback != 0)
                {
                    GuestMemory::Write32(kRegVblankStatus, GuestMemory::Read32(kRegVblankStatus) | 1);
                    sink.CallInterrupt(0);
                    const uint64_t n = g_vblanks.fetch_add(1) + 1;
                    if (n == 1 || n % 600 == 0)
                        LOG_GPU(INFO, "vblank #%llu, %llu fences written so far", static_cast<unsigned long long>(n),
                                static_cast<unsigned long long>(g_fences.load()));
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    void StartNullGpu()
    {
        bool expected = false;
        if (g_gpu_running.compare_exchange_strong(expected, true))
        {
            Kernel::StartRuntimeThread("null GPU command processor (PM4 side effects)", NullGpuThread);
            Kernel::StartRuntimeThread("null GPU 60 Hz vblank", VblankThread);
            LOG_GPU(WARN, "Null GPU started: nothing is rendered in the headless runner");
        }
    }
}

// VdInitializeEngines(u32 unknown, u32 callback, ...) -> 1  (boot log: r3 = 0x08330006,
// r4 = 0x826D98A8, r5..r7 = 0)
// The caller (sub_826D98C0) ignores the result.
PPC_FUNC(__imp__VdInitializeEngines)
{
    (void)base;
    IMPORT_ENTER(VdInitializeEngines);
    LOG_GPU(INFO, "VdInitializeEngines(%08X, callback %08X) (lr=%08X)", ctx.r3.u32, ctx.r4.u32, uint32_t(ctx.lr));
    ctx.r3.u64 = 1;
}

// VdShutdownEngines()
PPC_FUNC(__imp__VdShutdownEngines)
{
    (void)base;
    IMPORT_ENTER(VdShutdownEngines);
    LOG_GPU(INFO, "VdShutdownEngines (lr=%08X)", uint32_t(ctx.lr));
}

// VdSetGraphicsInterruptCallback(u32 callback, u32 user_data)
PPC_FUNC(__imp__VdSetGraphicsInterruptCallback)
{
    (void)base;
    IMPORT_ENTER(VdSetGraphicsInterruptCallback);
    {
        std::lock_guard lock(g_mutex);
        g_callback = ctx.r3.u32;
        g_callback_user = ctx.r4.u32;
    }
    LOG_GPU(INFO, "VdSetGraphicsInterruptCallback(0x%08X, user 0x%08X) (lr=%08X)", ctx.r3.u32, ctx.r4.u32,
            uint32_t(ctx.lr));
    if (ctx.r3.u32 != 0)
        StartNullGpu();
}

// VdSetSystemCommandBufferGpuIdentifierAddress(u32 address)
// VERIFIED_NOOP: the address is where a real command processor would write its GPU
// identifier; the null GPU executes no commands, so it is only recorded in the log.
PPC_FUNC(__imp__VdSetSystemCommandBufferGpuIdentifierAddress)
{
    (void)base;
    IMPORT_ENTER(VdSetSystemCommandBufferGpuIdentifierAddress);
    LOG_GPU(TRACE, "VdSetSystemCommandBufferGpuIdentifierAddress(0x%08X)", ctx.r3.u32);
}

// VdInitializeRingBuffer(u32 physical_base, u32 size_log2)
PPC_FUNC(__imp__VdInitializeRingBuffer)
{
    (void)base;
    IMPORT_ENTER(VdInitializeRingBuffer);
    std::lock_guard lock(g_mutex);
    g_ring_phys = ctx.r3.u32;
    g_ring_size_log2 = ctx.r4.u32;
    LOG_GPU(INFO, "VdInitializeRingBuffer(phys 0x%08X, size log2 %u) (lr=%08X)", g_ring_phys, g_ring_size_log2,
            uint32_t(ctx.lr));
}

// VdEnableRingBufferRPtrWriteBack(u32 physical_address, u32 block_size_log2)
PPC_FUNC(__imp__VdEnableRingBufferRPtrWriteBack)
{
    (void)base;
    IMPORT_ENTER(VdEnableRingBufferRPtrWriteBack);
    std::lock_guard lock(g_mutex);
    g_writeback_phys = ctx.r3.u32;
    LOG_GPU(INFO, "VdEnableRingBufferRPtrWriteBack(phys 0x%08X -> guest 0x%08X, block log2 %u) (lr=%08X)",
            g_writeback_phys, GuestMemory::PhysicalToGuest(g_writeback_phys), ctx.r4.u32, uint32_t(ctx.lr));
}

// VdIsHSIOTrainingSucceeded() -> 1. Checked in sub_826D9F20 (at 0x826DA0F8): the title stores
// (result == 0) to the global at 0x831E28E0; when that global is set, every D3D kick
// (sub_826CCA88) waits for the GPU to go idle and then sets bit 0x04 of device byte 10433,
// which makes the ring submit (sub_826CBA08) drop all later indirect buffers. With the old
// logging stub returning 0, kicks stopped after boot and frame fences never retired. There is
// no HSIO link to train on the PC, so report success.
PPC_FUNC(__imp__VdIsHSIOTrainingSucceeded)
{
    (void)base;
    IMPORT_ENTER(VdIsHSIOTrainingSucceeded);
    LOG_GPU(INFO, "VdIsHSIOTrainingSucceeded -> 1 (lr=%08X)", uint32_t(ctx.lr));
    ctx.r3.u64 = 1;
}

// VdSwap(r3 = command-buffer space, ...) -> 0. The caller (sub_826CA558) reserves 64 dwords
// with sub_826CCD10 (which returns the cursor = last written dword), passes cursor + 4 as r3
// and afterwards moves the cursor to cursor + 256. Command writes are pre-incremented
// (stwu rX,4(cursor), e.g. 0x826CD444), so the cursor is the last written dword and the
// kernel owns the 64 dwords cursor + 4 ... cursor + 256 that the GPU will execute. The real
// kernel writes its swap packet there. This runtime writes its own swap packet
// (PM4_RUNTIME_SWAP: magic, swap number), which the command processor turns into a
// Video::SwapHandler call in GPU order, and fills the rest with type-2 (one-dword) NOPs. All
// 64 dwords must be written: boot 20 executed a stale 64th dword (0x10000042) as a
// 4097-register type-0 write that overwrote SCRATCH_UMSK/ADDR and stalled the GPU callback
// handshake.
PPC_FUNC(__imp__VdSwap)
{
    (void)base;
    IMPORT_ENTER(VdSwap);
    constexpr uint32_t kSwapDwords = 64;
    constexpr uint32_t kType2Nop = 0x80000000;
    const uint32_t buffer = ctx.r3.u32;
    const uint64_t n = g_swaps_issued.fetch_add(1) + 1;
    // Type-3 header: count field = data dwords - 1, so 2 data dwords -> 1.
    GuestMemory::Write32(buffer, 0xC0000000u | (1u << 16) | (PM4_RUNTIME_SWAP << 8));
    GuestMemory::Write32(buffer + 4, kSwapMagic);
    GuestMemory::Write32(buffer + 8, uint32_t(n));
    for (uint32_t i = 3; i < kSwapDwords; i++)
        GuestMemory::Write32(buffer + 4 * i, kType2Nop);
    if (n <= 4 || n % 600 == 0)
        LOG_GPU(INFO, "VdSwap #%llu: buffer 0x%08X, r4=%08X r5=%08X (lr=%08X)", static_cast<unsigned long long>(n), buffer,
                ctx.r4.u32, ctx.r5.u32, uint32_t(ctx.lr));
    Kernel::NoteSwap(n);
    if (g_swap_issued_handler)
        g_swap_issued_handler(n);
    ctx.r3.u64 = 0;
}

void Video::SetSwapHandler(SwapHandler handler)
{
    g_swap_handler = std::move(handler);
}

void Video::SetSwapIssuedHandler(SwapIssuedHandler handler)
{
    g_swap_issued_handler = std::move(handler);
}

void Video::SetCommandSink(CommandSink* sink)
{
    g_sink = sink;
}

uint64_t Video::SwapsIssued()
{
    return g_swaps_issued.load();
}

void Video::SetSceneCamera(uint64_t frame, const SceneCamera& camera)
{
    std::lock_guard lock(g_scene_camera_mutex);
    auto& slot = g_scene_cameras[frame % g_scene_cameras.size()];
    slot.frame = frame;
    slot.camera = camera;
}

bool Video::GetSceneCamera(uint64_t frame, SceneCamera& out)
{
    std::lock_guard lock(g_scene_camera_mutex);
    const auto& slot = g_scene_cameras[frame % g_scene_cameras.size()];
    if (frame == 0 || slot.frame != frame)
        return false;
    out = slot.camera;
    return true;
}

void Video::AddSceneLight(uint64_t frame, const SceneLight& light)
{
    std::lock_guard lock(g_scene_light_mutex);
    auto& slot = g_scene_lights[frame % g_scene_lights.size()];
    if (slot.frame != frame)
    {
        slot.frame = frame;
        slot.lights.clear();
    }
    if (slot.lights.size() < kMaxSceneLights)
        slot.lights.push_back(light);
}

void Video::GetSceneLights(uint64_t frame, std::vector<SceneLight>& out)
{
    std::lock_guard lock(g_scene_light_mutex);
    const auto& slot = g_scene_lights[frame % g_scene_lights.size()];
    if (frame != 0 && slot.frame == frame)
        out = slot.lights;
    else
        out.clear();
}

uint32_t Video::ReadRegister(uint32_t index)
{
    return index < kRegisterCount ? GuestMemory::Read32(kRegisterBase + index * 4) : 0;
}

void Video::ReadRegisters(uint32_t first, uint32_t count, uint32_t* out)
{
    const uint32_t inside = first >= kRegisterCount ? 0 : std::min(count, kRegisterCount - first);
    if (inside != 0)
        GuestMemory::Read32Array(kRegisterBase + first * 4, inside, out);
    for (uint32_t i = inside; i < count; i++)
        out[i] = 0;
}

void Video::WriteRegister(uint32_t index, uint32_t value)
{
    if (index < kRegisterCount)
        GuestMemory::Write32(kRegisterBase + index * 4, value);
}
