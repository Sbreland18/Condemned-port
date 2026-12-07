#pragma once
// 4 GB guest address space (CLAUDE.md §5.1). Guest address A lives at Base() + A.
// The recompiled code's indirect-call table sits right after the image
// (PPC_IMAGE_BASE + PPC_IMAGE_SIZE, 8 bytes per 4-byte code slot) inside the same
// reservation, as PPC_LOOKUP_FUNC in ppc_context.h expects.

#include <cstddef>
#include <cstdint>
#include <string>

struct PPCFuncMapping;
struct PPCContext;
typedef void PPCFunc(PPCContext& __restrict__ ctx, uint8_t* base);

namespace GuestMemory
{
    constexpr uint64_t kSize = 0x100000000ull;

    // Reserve and commit the 4 GB space. Returns false on failure (logged).
    bool Init();
    uint8_t* Base();

    // Load an unencrypted, uncompressed XEX2 (default_unpacked.xex) at its load address.
    // Returns the entry point (0 on failure, logged).
    uint32_t LoadXex(const std::string& path);

    // Fill the indirect-call table: every code slot gets `unmapped`, then each
    // recompiled function start gets its host function.
    size_t InstallFunctionTable(const PPCFuncMapping* mappings, PPCFunc* unmapped);

    // Guest virtual heap in [kHeapBegin, kHeapEnd): used by NtAllocateVirtualMemory and for
    // runtime-owned guest blocks (stacks, r13 block, import variables). First-fit over a
    // free list; `align` must be a power of 2. Freed memory is zero-filled on free, so new
    // allocations always start zeroed. Returns 0 on failure (logged).
    constexpr uint32_t kHeapBegin = 0x40000000;
    constexpr uint32_t kHeapEnd = 0x7F000000;
    uint32_t Alloc(uint32_t size, uint32_t align = 16);
    // Allocate exactly [addr, addr+size) if it is entirely free. Returns false otherwise.
    bool AllocAt(uint32_t addr, uint32_t size);
    // Free the allocation starting at `addr`; returns its size (0 if `addr` is not an allocation start).
    uint32_t Free(uint32_t addr);
    // Start and size of the allocation containing `addr`; false if none.
    bool FindAllocation(uint32_t addr, uint32_t* start, uint32_t* size);

    template <typename T>
    T* GuestToHost(uint32_t guest_addr)
    {
        return guest_addr == 0 ? nullptr : reinterpret_cast<T*>(Base() + guest_addr);
    }

    bool IsGuestPointer(const void* host);
    uint32_t HostToGuest(const void* host);

    // Big-endian guest stores/loads for runtime code (never cast raw guest memory, §6).
    void Write16(uint32_t guest_addr, uint16_t value);
    void Write32(uint32_t guest_addr, uint32_t value);
    void Write64(uint32_t guest_addr, uint64_t value);
    uint32_t Read32(uint32_t guest_addr);
}
