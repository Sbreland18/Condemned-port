#include "guest_memory.h"
#include "log.h"

#include <ppc_context.h>

#include <cstring>
#include <fstream>
#include <mutex>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#define NOGDI // wingdi.h defines ERROR, which collides with LogSeverity::ERROR
#include <windows.h>

namespace
{
    uint8_t* g_base = nullptr;
    std::mutex g_heap_mutex;
    uint32_t g_heap_next = GuestMemory::kHeapBegin;

    uint32_t BE32(const uint8_t* p)
    {
        return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
    }
    uint16_t BE16(const uint8_t* p)
    {
        return uint16_t((p[0] << 8) | p[1]);
    }
}

namespace GuestMemory
{
    bool Init()
    {
        // Commit everything up front: Windows backs untouched committed pages lazily.
        void* p = VirtualAlloc(nullptr, kSize, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (p == nullptr)
        {
            LOG_KERNEL(ERROR, "VirtualAlloc of 4 GB guest space failed (error %lu)", GetLastError());
            return false;
        }
        g_base = static_cast<uint8_t*>(p);
        LOG_KERNEL(INFO, "Guest memory: 4 GB at host %p", static_cast<void*>(g_base));
        return true;
    }

    uint8_t* Base()
    {
        return g_base;
    }

    uint32_t LoadXex(const std::string& path)
    {
        std::ifstream f(path, std::ios::binary);
        if (!f)
        {
            LOG_KERNEL(ERROR, "Cannot open %s", path.c_str());
            return 0;
        }
        std::vector<uint8_t> d((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        if (d.size() < 0x200 || memcmp(d.data(), "XEX2", 4) != 0)
        {
            LOG_KERNEL(ERROR, "%s is not an XEX2 file", path.c_str());
            return 0;
        }

        const uint32_t pe_offset = BE32(&d[0x08]);
        const uint32_t security_offset = BE32(&d[0x10]);
        const uint32_t header_count = BE32(&d[0x14]);

        uint32_t entry = 0, image_base = 0, file_format = 0;
        for (uint32_t i = 0; i < header_count; i++)
        {
            const uint32_t key = BE32(&d[0x18 + i * 8]);
            const uint32_t value = BE32(&d[0x18 + i * 8 + 4]);
            if (key == 0x00010100) entry = value;
            else if (key == 0x00010201) image_base = value;
            else if (key == 0x000003FF) file_format = value;
        }

        const uint32_t image_size = BE32(&d[security_offset + 0x4]);
        const uint32_t load_address = BE32(&d[security_offset + 0x110]);
        if (image_base == 0)
            image_base = load_address;

        if (file_format != 0)
        {
            const uint16_t encryption = BE16(&d[file_format + 4]);
            const uint16_t compression = BE16(&d[file_format + 6]);
            if (encryption != 0 || compression > 1)
            {
                LOG_KERNEL(ERROR, "XEX must be unencrypted and uncompressed (enc %u, comp %u): use default_unpacked.xex",
                           encryption, compression);
                return 0;
            }
            if (compression == 1)
            {
                // Basic compression: (data size, zero size) block list after the header.
                const uint32_t info_size = BE32(&d[file_format]);
                const uint32_t blocks = (info_size - 8) / 8;
                uint32_t src = pe_offset, dst = image_base;
                for (uint32_t b = 0; b < blocks; b++)
                {
                    const uint32_t data_size = BE32(&d[file_format + 8 + b * 8]);
                    const uint32_t zero_size = BE32(&d[file_format + 12 + b * 8]);
                    memcpy(g_base + dst, &d[src], data_size);
                    src += data_size;
                    dst += data_size + zero_size; // memory is already zero
                }
                LOG_KERNEL(INFO, "Loaded %s (basic blocks: %u) at 0x%08X, image size 0x%X, entry 0x%08X",
                           path.c_str(), blocks, image_base, image_size, entry);
                return entry;
            }
        }

        const size_t available = d.size() - pe_offset;
        memcpy(g_base + image_base, &d[pe_offset], available < image_size ? available : image_size);
        LOG_KERNEL(INFO, "Loaded %s at 0x%08X, image size 0x%X, entry 0x%08X", path.c_str(), image_base, image_size, entry);
        return entry;
    }

    size_t InstallFunctionTable(const PPCFuncMapping* mappings, PPCFunc* unmapped)
    {
        // Every 4-byte code slot first points at `unmapped`, so an indirect call to an
        // address the recompiler did not see as a function start is caught and logged.
        for (uint64_t a = PPC_CODE_BASE; a < PPC_CODE_BASE + PPC_CODE_SIZE; a += 4)
            PPC_LOOKUP_FUNC(g_base, a) = unmapped;
        size_t n = 0;
        for (const PPCFuncMapping* m = mappings; m->host != nullptr; m++)
        {
            if (m->guest < PPC_CODE_BASE || m->guest >= PPC_CODE_BASE + PPC_CODE_SIZE)
                continue;
            PPC_LOOKUP_FUNC(g_base, m->guest) = m->host;
            n++;
        }
        LOG_KERNEL(INFO, "Indirect-call table: %zu functions", n);
        return n;
    }

    uint32_t Alloc(uint32_t size, uint32_t align)
    {
        std::lock_guard lock(g_heap_mutex);
        const uint32_t addr = (g_heap_next + align - 1) & ~(align - 1);
        if (uint64_t(addr) + size > kHeapEnd)
        {
            LOG_KERNEL(ERROR, "Runtime guest heap exhausted (request 0x%X)", size);
            return 0;
        }
        g_heap_next = addr + size;
        return addr;
    }

    bool IsGuestPointer(const void* host)
    {
        const auto* p = static_cast<const uint8_t*>(host);
        return g_base != nullptr && p >= g_base && p < g_base + kSize;
    }

    uint32_t HostToGuest(const void* host)
    {
        return uint32_t(static_cast<const uint8_t*>(host) - g_base);
    }

    void Write32(uint32_t guest_addr, uint32_t value)
    {
        uint8_t* p = g_base + guest_addr;
        p[0] = uint8_t(value >> 24);
        p[1] = uint8_t(value >> 16);
        p[2] = uint8_t(value >> 8);
        p[3] = uint8_t(value);
    }

    uint32_t Read32(uint32_t guest_addr)
    {
        return BE32(g_base + guest_addr);
    }
}
