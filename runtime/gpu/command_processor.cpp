// Packet layouts below follow Xenia's command processor (src/xenia/gpu/command_processor.cc,
// xenos.h: opcode values, SET_CONSTANT / LOAD_ALU_CONSTANT operand packing and register
// bases, IM_LOAD operands, VGT_DRAW_INITIATOR fields). They are checked against the title by
// the summaries this file logs (shader sizes matching the xex containers, sane index counts).

#include "command_processor.h"
#include "guest_memory.h"
#include "log.h"

#include <ppc_config.h>

#include <cstdio>
#include <string>

namespace
{
    constexpr uint32_t PM4_DRAW_INDX = 0x22;
    constexpr uint32_t PM4_IM_LOAD = 0x27;
    constexpr uint32_t PM4_IM_LOAD_IMMEDIATE = 0x2B;
    constexpr uint32_t PM4_SET_CONSTANT = 0x2D;
    constexpr uint32_t PM4_LOAD_ALU_CONSTANT = 0x2F;
    constexpr uint32_t PM4_DRAW_INDX_2 = 0x36;

    // SET_CONSTANT / LOAD_ALU_CONSTANT type field -> register file base.
    uint32_t ConstantBase(uint32_t type)
    {
        switch (type)
        {
        case 0: return 0x4000; // ALU (float4) constants
        case 1: return 0x4800; // fetch constants (vertex / texture)
        case 2: return 0x4900; // boolean constants
        case 3: return 0x4908; // loop constants
        case 4: return 0x2000; // registers
        default: return 0xFFFFFFFF;
        }
    }

    uint64_t HashDwords(const uint32_t* dwords, uint32_t count)
    {
        uint64_t h = 0xCBF29CE484222325ull; // FNV-1a 64 over the big-endian bytes
        for (uint32_t i = 0; i < count; i++)
            for (int s = 24; s >= 0; s -= 8)
            {
                h ^= (dwords[i] >> s) & 0xFF;
                h *= 0x100000001B3ull;
            }
        return h;
    }

    std::vector<uint32_t> ReadGuestDwords(uint32_t guest, uint32_t count)
    {
        std::vector<uint32_t> out(count);
        for (uint32_t i = 0; i < count; i++)
            out[i] = GuestMemory::Read32(guest + 4 * i);
        return out;
    }
}

// Shader containers in the xex: header flags 0x102A0E00 / 0x102A0E01, +4 = size of the
// header part, +8 = size of the microcode that follows it (docs/phase2-render.md). The
// microcode is indexed by hash so that a shader loaded with IM_LOAD can be traced back to
// its container (constant tables, and the input XenosRecomp needs).
void CommandProcessor::IndexImageShaders()
{
    for (uint32_t a = uint32_t(PPC_IMAGE_BASE); a + 36 <= uint32_t(PPC_IMAGE_BASE + PPC_IMAGE_SIZE); a += 4)
    {
        if ((GuestMemory::Read32(a) & 0xFFFFFFFE) != 0x102A0E00)
            continue;
        const uint32_t header_size = GuestMemory::Read32(a + 4), microcode_size = GuestMemory::Read32(a + 8);
        if (header_size < 36 || header_size > 0x10000 || microcode_size == 0 || microcode_size > 0x10000 ||
            (microcode_size % 12) != 0 || a + header_size + microcode_size > uint32_t(PPC_IMAGE_BASE + PPC_IMAGE_SIZE))
            continue;
        const auto microcode = ReadGuestDwords(a + header_size, microcode_size / 4);
        const uint64_t hash = HashDwords(microcode.data(), uint32_t(microcode.size()));
        m_containers_by_microcode.emplace(hash, a);
        LOG_GPU(INFO, "Shader container 0x%08X: flags %08X, header 0x%X, microcode 0x%X bytes, hash %016llX", a,
                GuestMemory::Read32(a), header_size, microcode_size, static_cast<unsigned long long>(hash));
    }
    LOG_GPU(INFO, "%zu shader containers indexed in the xex image", m_containers_by_microcode.size());
}

void CommandProcessor::ExecutePacket(uint32_t opcode, const uint32_t* data, uint32_t count)
{
    switch (opcode)
    {
    case PM4_SET_CONSTANT:
        SetConstant(data, count);
        break;
    case PM4_LOAD_ALU_CONSTANT:
        LoadAluConstant(data, count);
        break;
    case PM4_IM_LOAD:
        if (count >= 2)
        {
            const uint32_t phys = data[0] & ~3u, dwords = data[1] & 0xFFFF;
            const uint32_t guest = GuestMemory::PhysicalToGuest(phys & 0x1FFFFFFF);
            if (guest == 0)
                LOG_GPU(WARN, "IM_LOAD from unallocated physical 0x%08X", phys);
            else
            {
                const auto microcode = ReadGuestDwords(guest, dwords);
                LoadShader((data[0] & 3) == 1, microcode.data(), dwords, guest);
            }
        }
        break;
    case PM4_IM_LOAD_IMMEDIATE:
        if (count >= 2)
        {
            const uint32_t dwords = data[1] & 0xFFFF;
            if (dwords <= count - 2)
                LoadShader((data[0] & 3) == 1, data + 2, dwords, 0);
        }
        break;
    case PM4_DRAW_INDX:
    case PM4_DRAW_INDX_2:
        Draw(opcode, data, count);
        break;
    default:
        m_frame.other_ops[opcode]++;
        break;
    }
}

void CommandProcessor::LoadShader(bool pixel, const uint32_t* microcode, uint32_t dwords, uint32_t source)
{
    const uint64_t hash = HashDwords(microcode, dwords);
    auto [it, inserted] = m_shaders.try_emplace(hash);
    if (inserted)
    {
        Shader& s = it->second;
        s.hash = hash;
        s.dwords = dwords;
        s.pixel = pixel;
        s.microcode.assign(microcode, microcode + dwords);
        if (auto c = m_containers_by_microcode.find(hash); c != m_containers_by_microcode.end())
            s.container = c->second;
        char container[32];
        if (s.container != 0)
            snprintf(container, sizeof(container), "0x%08X", s.container);
        else
            snprintf(container, sizeof(container), "not in xex");
        LOG_GPU(INFO, "New %s shader %016llX: %u dwords from %s, container %s", pixel ? "pixel" : "vertex",
                static_cast<unsigned long long>(hash), dwords, source != 0 ? "guest memory" : "the packet", container);
    }
    (pixel ? m_ps : m_vs) = hash;
}

void CommandProcessor::SetConstant(const uint32_t* data, uint32_t count)
{
    if (count < 2)
        return;
    const uint32_t base = ConstantBase((data[0] >> 16) & 0xFF);
    if (base == 0xFFFFFFFF)
    {
        m_frame.other_ops[PM4_SET_CONSTANT]++;
        return;
    }
    const uint32_t index = base + (data[0] & 0x7FF);
    for (uint32_t k = 1; k < count; k++)
        Video::WriteRegister(index + k - 1, data[k]);
}

void CommandProcessor::LoadAluConstant(const uint32_t* data, uint32_t count)
{
    if (count < 3)
        return;
    const uint32_t base = ConstantBase((data[1] >> 16) & 0xFF);
    const uint32_t guest = GuestMemory::PhysicalToGuest(data[0] & 0x1FFFFFFF);
    if (base == 0xFFFFFFFF || guest == 0)
    {
        m_frame.other_ops[PM4_LOAD_ALU_CONSTANT]++;
        return;
    }
    const uint32_t index = base + (data[1] & 0x7FF), dwords = data[2] & 0xFFF;
    for (uint32_t k = 0; k < dwords; k++)
        Video::WriteRegister(index + k, GuestMemory::Read32(guest + 4 * k));
}

// VGT_DRAW_INITIATOR: bits 0-5 primitive type, 6-7 index source (0 = DMA, 1 = immediate,
// 2 = auto-generated), bit 11 index size (32-bit), bits 16-31 index count.
void CommandProcessor::Draw(uint32_t opcode, const uint32_t* data, uint32_t count)
{
    const uint32_t initiator = opcode == PM4_DRAW_INDX ? (count >= 2 ? data[1] : 0) : (count >= 1 ? data[0] : 0);
    m_frame.draws++;
    m_frame.indices += initiator >> 16;
    m_frame.prim_types[initiator & 0x3F]++;
    m_frame.shader_pairs[{m_vs, m_ps}]++;
}

void CommandProcessor::EndFrame(uint64_t swap_index)
{
    m_frames++;
    const bool changed = !(m_frame == m_last_logged);
    if ((m_frames <= 3 || changed) && m_summaries < 200)
    {
        m_summaries++;
        std::string prims, ops, pairs;
        for (const auto& [p, n] : m_frame.prim_types)
            prims += " " + std::to_string(p) + "x" + std::to_string(n);
        char buf[96];
        for (const auto& [op, n] : m_frame.other_ops)
        {
            snprintf(buf, sizeof(buf), " %02X:%u", op, n);
            ops += buf;
        }
        for (const auto& [pair, n] : m_frame.shader_pairs)
        {
            snprintf(buf, sizeof(buf), " %04llX/%04llX:%u", static_cast<unsigned long long>(pair.first >> 48),
                     static_cast<unsigned long long>(pair.second >> 48), n);
            pairs += buf;
        }
        LOG_GPU(INFO, "Frame (VdSwap #%llu): %u draws, %u indices; prim types%s; shader pairs (VS/PS hash top 16 bits)%s; uninterpreted ops%s",
                static_cast<unsigned long long>(swap_index), m_frame.draws, m_frame.indices, prims.c_str(), pairs.c_str(),
                ops.c_str());
        m_last_logged = m_frame;
    }
    m_frame = {};
}
