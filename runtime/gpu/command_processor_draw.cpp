// Draw execution of the command processor: guest draws and resolves translated to RHI calls
// (Phase 2, milestone 2). Register and fetch constant layouts follow Xenia (registers.h,
// xenos.h: PA_*, RB_*, SQ_*, xe_gpu_vertex_fetch_t, xe_gpu_texture_fetch_t) and are checked
// against the title's own draws (docs/phase2-render.md, "Frame structure").
//
// eDRAM model (docs/phase2-render.md, "Logical render target"): the title renders 1280x720
// with predicated tiling, i.e. the same commands once per eDRAM tile with a window offset.
// The host keeps one logical render target and ignores the window offset (the logical
// coordinates are the same for every tile), and a resolve copies its logical rectangle into
// the host texture that stands for the destination guest texture.

#include "command_processor.h"
#include "guest_memory.h"
#include "object_motion_shader.h"
#include "log.h"
#include "photo_mode.h"
#include "port_config.h"

#include <chrono>
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <numeric>

#define XXH_INLINE_ALL
#include <xxhash.h>

namespace
{
    constexpr uint32_t PM4_DRAW_INDX = 0x22;
    // The title's back buffer: 1280x720, or wider with AspectRatio (graphics.ini,
    // patches/widescreen.cpp). Fixed before the title creates its device.
    uint32_t RenderWidth() { return Port::Config::Get().render_width; }
    uint32_t RenderHeight() { return Port::Config::Get().render_height; }

    namespace Reg
    {
        constexpr uint32_t RB_SURFACE_INFO = 0x2000, RB_COLOR_INFO = 0x2001, RB_DEPTH_INFO = 0x2002;
        constexpr uint32_t PA_SC_WINDOW_OFFSET = 0x2080, PA_SC_WINDOW_SCISSOR_TL = 0x2081, PA_SC_WINDOW_SCISSOR_BR = 0x2082;
        constexpr uint32_t VGT_MAX_VTX_INDX = 0x2100, VGT_MIN_VTX_INDX = 0x2101, VGT_INDX_OFFSET = 0x2102;
        constexpr uint32_t RB_COLOR_MASK = 0x2104;
        constexpr uint32_t RB_STENCILREFMASK_BF = 0x210C, RB_STENCILREFMASK = 0x210D, RB_ALPHA_REF = 0x210E;
        constexpr uint32_t PA_CL_VPORT_XSCALE = 0x210F; // XSCALE, XOFFSET, YSCALE, YOFFSET, ZSCALE, ZOFFSET
        constexpr uint32_t RB_DEPTHCONTROL = 0x2200, RB_BLENDCONTROL0 = 0x2201, RB_COLORCONTROL = 0x2202;
        constexpr uint32_t PA_SU_SC_MODE_CNTL = 0x2205, PA_CL_VTE_CNTL = 0x2206, RB_MODECONTROL = 0x2208;
        constexpr uint32_t PA_SU_VTX_CNTL = 0x2302;
        constexpr uint32_t RB_COPY_CONTROL = 0x2318, RB_COPY_DEST_BASE = 0x2319, RB_COPY_DEST_PITCH = 0x231A,
                           RB_COPY_DEST_INFO = 0x231B;
        constexpr uint32_t RB_DEPTH_CLEAR = 0x231D, RB_COLOR_CLEAR = 0x231E;
        constexpr uint32_t ALU_CONSTANTS_VS = 0x4000, ALU_CONSTANTS_PS = 0x4400; // 256 float4 each
        constexpr uint32_t FETCH_CONSTANTS = 0x4800;
    }

    uint32_t R(uint32_t index) { return Video::ReadRegister(index); }

    float RegFloat(uint32_t index)
    {
        const uint32_t v = R(index);
        float f;
        memcpy(&f, &v, sizeof(f));
        return f;
    }

    // Sign-extended 15-bit field (PA_SC_WINDOW_OFFSET).
    int32_t Signed15(uint32_t v) { return int32_t(v << 17) >> 17; }

    // GPU endian swap (xenos.h Endian: 0 none, 1 8in16, 2 8in32, 3 16in32) as the XOR that
    // takes a byte address within a 32-bit unit to the address of the byte that ends up there
    // in the little-endian value the GPU sees.
    uint32_t EndianXor(uint32_t endian)
    {
        switch (endian & 3)
        {
        case 1: return 1;
        case 2: return 3;
        case 3: return 2;
        default: return 0;
        }
    }

    // Host pointer to `size` bytes of guest physical memory, or nullptr if the range is not
    // inside one allocation.
    const uint8_t* PhysicalRange(uint32_t phys, uint32_t size)
    {
        phys &= 0x1FFFFFFF;
        if (size == 0 || phys + uint64_t(size) > GuestMemory::kPhysicalSize)
            return nullptr;
        const uint32_t guest = GuestMemory::PhysicalToGuest(phys);
        if (guest == 0 || GuestMemory::PhysicalToGuest(phys + size - 1) != guest + size - 1)
            return nullptr;
        return GuestMemory::GuestToHost<const uint8_t>(guest);
    }

    // Copy guest bytes with an endian swap. `phys` must be aligned to 4.
    void CopySwapped(uint8_t* dst, const uint8_t* src, uint32_t size, uint32_t endian)
    {
        const uint32_t x = EndianXor(endian);
        for (uint32_t i = 0; i < size; i++)
            dst[i] = src[i ^ x];
    }

    // Xenia texture_address.h Tiled2D (BSD-3-Clause): byte offset of block (x, y) in a tiled
    // 2D surface with a 32-aligned pitch in blocks. Valid for negative offsets too.
    int32_t Tiled2D(int32_t x, int32_t y, uint32_t pitch_aligned, uint32_t bytes_per_block_log2)
    {
        const int32_t outer_blocks = ((y >> 5) * int32_t(pitch_aligned >> 5) + (x >> 5)) << 6;
        const int32_t inner_blocks = (((y >> 1) & 7) << 3) | (x & 7);
        const int32_t outer_inner_bytes = (outer_blocks | inner_blocks) << bytes_per_block_log2;
        const uint32_t bank = (y >> 4) & 1;
        const uint32_t pipe = ((x >> 3) & 3) ^ (((y >> 3) & 1) << 1);
        return int32_t(((y & 1) << 4) | (pipe << 6) | (bank << 11)) | (outer_inner_bytes & 15) |
               (((outer_inner_bytes >> 4) & 1) << 5) | (((outer_inner_bytes >> 5) & 7) << 8) | (outer_inner_bytes >> 8 << 12);
    }

    // Xenos vertex format (xenos.h VertexFormat) to an input-layout format; Unknown if not
    // supported yet. Components are in the low bits of the swapped 32-bit word (Xenia's vfetch
    // decoding), which is the host format's little-endian order.
    Rhi::Format VertexFormat(const MicrocodeVertexFetch& f)
    {
        switch (f.format)
        {
        case 6: // k_8_8_8_8
            if (f.isInteger)
                return Rhi::Format::Unknown; // unnormalised integer: needs a float conversion in the shader
            return f.isSigned ? Rhi::Format::R8G8B8A8_SNORM : Rhi::Format::R8G8B8A8_UNORM;
        case 36: return Rhi::Format::R32_FLOAT;
        case 37: return Rhi::Format::R32G32_FLOAT;
        case 38: return Rhi::Format::R32G32B32A32_FLOAT;
        case 57: return Rhi::Format::R32G32B32_FLOAT;
        default: return Rhi::Format::Unknown;
        }
    }

    bool IsFloatFormat(Rhi::Format f)
    {
        return f == Rhi::Format::R32_FLOAT || f == Rhi::Format::R32G32_FLOAT || f == Rhi::Format::R32G32B32_FLOAT ||
               f == Rhi::Format::R32G32B32A32_FLOAT;
    }

    // RB_BLENDCONTROL factor (xenos.h BlendFactor). `constant`: set when a constant factor
    // is used (the RHI pipeline has no blend constant yet).
    Rhi::BlendFactor BlendFactor(uint32_t v, bool& constant)
    {
        using F = Rhi::BlendFactor;
        switch (v)
        {
        case 0: return F::Zero;
        case 1: return F::One;
        case 4: return F::SrcColor;
        case 5: return F::InvSrcColor;
        case 6: return F::SrcAlpha;
        case 7: return F::InvSrcAlpha;
        case 8: return F::DestColor;
        case 9: return F::InvDestColor;
        case 10: return F::DestAlpha;
        case 11: return F::InvDestAlpha;
        case 12: case 14: constant = true; return F::Constant;
        case 13: case 15: constant = true; return F::InvConstant;
        case 16: return F::SrcAlphaSaturate;
        default: constant = true; return F::One;
        }
    }

    Rhi::BlendOp BlendOp(uint32_t v)
    {
        switch (v)
        {
        case 1: return Rhi::BlendOp::Subtract;
        case 2: return Rhi::BlendOp::Min;
        case 3: return Rhi::BlendOp::Max;
        case 4: return Rhi::BlendOp::RevSubtract;
        default: return Rhi::BlendOp::Add;
        }
    }

    Rhi::AddressMode AddressMode(uint32_t clamp)
    {
        switch (clamp)
        {
        case 0: return Rhi::AddressMode::Wrap;
        case 1: return Rhi::AddressMode::Mirror;
        case 6: return Rhi::AddressMode::Border;
        default: return Rhi::AddressMode::Clamp; // mirror-clamp and halfway modes: closest available
        }
    }

    template <typename T>
    void Append(std::string& key, const T& value)
    {
        key.append(reinterpret_cast<const char*>(&value), sizeof(value));
    }
}

void CommandProcessor::LogOnce(const char* format, ...)
{
    char buf[512];
    va_list args;
    va_start(args, format);
    vsnprintf(buf, sizeof(buf), format, args);
    va_end(args);
    if (m_logged_once.insert(buf).second)
        LOG_GPU(WARN, "%s (logged once)", buf);
}

void CommandProcessor::ExecuteDraw(uint32_t opcode, const uint32_t* data, uint32_t count, uint32_t initiator,
                                   const CompiledShader& vs, const CompiledShader& ps)
{
    // RB_MODECONTROL.edram_mode (xenos.h ModeControl): 4 color + depth, 5 depth only, 6 copy.
    const uint32_t mode = R(Reg::RB_MODECONTROL) & 7;
    switch (mode)
    {
    case 4: // colour + depth
    case 5: // depth only (colour writes masked in RenderDraw)
        if (vs.ok && ps.ok)
            RenderDraw(opcode, data, count, initiator, vs, ps);
        break;
    case 6:
        if (vs.ok)
            Resolve(vs);
        break;
    default:
        LogOnce("Draws in eDRAM mode %u are not rendered yet", mode);
        break;
    }
}

bool CommandProcessor::ReadVertexBuffer(uint32_t fetch_constant, std::vector<uint8_t>& out)
{
    const uint32_t d0 = R(Reg::FETCH_CONSTANTS + 2 * fetch_constant), d1 = R(Reg::FETCH_CONSTANTS + 2 * fetch_constant + 1);
    if ((d0 & 3) != 3) // xenos.h FetchConstantType::kVertex
    {
        LogOnce("Vertex fetch constant %u is not a vertex fetch constant (%08X %08X)", fetch_constant, d0, d1);
        return false;
    }
    const uint32_t phys = d0 & ~3u, size = ((d1 >> 2) & 0xFFFFFF) * 4;
    const uint8_t* src = PhysicalRange(phys, size);
    if (src == nullptr)
    {
        LogOnce("Vertex fetch constant %u: buffer 0x%08X (%u bytes) is not in allocated physical memory", fetch_constant, phys,
                size);
        return false;
    }
    out.resize(size);
    CopySwapped(out.data(), src, size, d1 & 3);
    return true;
}

uint64_t CommandProcessor::SampledHash(const uint8_t* data, size_t bytes, size_t runs)
{
    constexpr size_t kMaxRuns = 64, kRun = 64;
    runs = std::clamp<size_t>(runs, 2, kMaxRuns);
    if (bytes <= runs * kRun)
        return XXH3_64bits(data, bytes);
    uint8_t sample[kMaxRuns * kRun];
    for (size_t i = 0; i < runs; i++)
        memcpy(sample + i * kRun, data + i * (bytes - kRun) / (runs - 1), kRun);
    return XXH3_64bits(sample, runs * kRun);
}

// Guest buffer cache: a GPU copy of guest bytes (endian-swapped or converted), kept in chunks.
// A draw checks the chunks it reads (first..last) against the hash of the guest bytes each was
// uploaded from, and re-uploads the changed ones (consecutive ones in one copy). A chunk is
// checked once per frame (a sampled hash, the full hash every kFullCheckFrames frames) until
// it is seen to change, then fully on every use: the title rewrites
// dynamic vertex rings between draws of one frame (the post-process passes draw from a 512 KB
// ring), while its meshes share large static buffers.
template <typename Source, typename Build>
bool CommandProcessor::RefreshGuestChunks(GuestBuffer& e, uint32_t buffer_size, uint32_t chunks, uint32_t first, uint32_t last,
                                          const char* name, const Source& source, const Build& build)
{
    if (e.buffer == nullptr || e.buffer->Size() != buffer_size)
    {
        e.buffer = m_device->CreateBuffer(buffer_size, name);
        e.chunks.assign(chunks, {});
        if (e.buffer == nullptr)
            return false;
    }
    last = std::min(last, chunks - 1);
    std::vector<uint8_t>& run = m_chunk_run;
    std::vector<uint8_t>& bytes = m_chunk_bytes;
    run.clear();
    uint32_t run_offset = 0;
    auto flush = [&] {
        if (!run.empty())
            m_device->UploadBuffer(*e.buffer, run_offset, run.data(), uint32_t(run.size()));
        run.clear();
    };
    for (uint32_t c = first; c <= last; c++)
    {
        GuestBuffer::Chunk& k = e.chunks[c];
        if (k.uploaded && !k.dynamic && k.checked_frame == m_frames)
        {
            flush();
            continue;
        }
        const ChunkSource src = source(c);
        k.checked_frame = m_frames;
        // A chunk never seen to change: sampled hash each frame, full hash every
        // kFullCheckFrames frames (as guest textures).
        const uint64_t sampled = SampledHash(src.data, src.bytes, 4);
        if (k.uploaded && !k.dynamic && sampled == k.sampled && m_frames < k.full_frame + kFullCheckFrames)
        {
            flush();
            continue;
        }
        const uint64_t hash = XXH3_64bits(src.data, src.bytes);
        if (!k.uploaded)
        {
            const uint64_t spread = c % kFullCheckFrames;
            k.full_frame = m_frames >= spread ? m_frames - spread : 0;
        }
        else
            k.full_frame = m_frames;
        k.sampled = sampled;
        if (k.uploaded && hash == k.hash)
        {
            flush();
            continue;
        }
        k.dynamic |= k.uploaded;
        k.uploaded = true;
        k.hash = hash;
        bytes.clear();
        build(c, bytes);
        if (run.empty())
            run_offset = src.dst_offset;
        run.insert(run.end(), bytes.begin(), bytes.end());
        m_frame.buffer_uploads++;
    }
    flush();
    return true;
}

// Components of one vertex element converted to float4 (formats the input layout cannot
// read directly). Components are in the low bits first, as in VertexFormat().
bool CommandProcessor::ConvertVertexElement(const MicrocodeVertexFetch& f, const uint8_t* src, uint32_t endian, float out[4])
{
    const uint32_t x_or = EndianXor(endian);
    auto word = [&](uint32_t i) {
        uint32_t v = 0;
        for (uint32_t b = 0; b < 4; b++)
            v |= uint32_t(src[(4 * i + b) ^ x_or]) << (8 * b);
        return v;
    };
    auto field = [&](uint32_t v, uint32_t shift, uint32_t bits) {
        const uint32_t raw = (v >> shift) & ((1u << bits) - 1);
        if (f.isSigned)
        {
            const int32_t s = int32_t(raw << (32 - bits)) >> (32 - bits);
            if (f.isInteger)
                return float(s);
            return std::max(float(s) / float((1u << (bits - 1)) - 1), -1.0f);
        }
        return f.isInteger ? float(raw) : float(raw) / float((1u << bits) - 1);
    };
    auto half = [](uint32_t h) {
        const uint32_t sign = (h >> 15) & 1, e = (h >> 10) & 0x1F, m = h & 0x3FF;
        float v = e == 0 ? std::ldexp(float(m), -24) : std::ldexp(1.0f + float(m) / 1024.0f, int(e) - 15);
        return sign ? -v : v;
    };
    out[0] = out[1] = out[2] = 0.0f;
    out[3] = 1.0f;
    switch (f.format)
    {
    case 6: // k_8_8_8_8 (integer)
        for (uint32_t c = 0; c < 4; c++)
            out[c] = field(word(0), 8 * c, 8);
        break;
    case 7: // k_2_10_10_10
        out[0] = field(word(0), 0, 10), out[1] = field(word(0), 10, 10), out[2] = field(word(0), 20, 10);
        out[3] = field(word(0), 30, 2);
        break;
    case 25: // k_16_16
        out[0] = field(word(0), 0, 16), out[1] = field(word(0), 16, 16);
        break;
    case 26: // k_16_16_16_16
        out[0] = field(word(0), 0, 16), out[1] = field(word(0), 16, 16), out[2] = field(word(1), 0, 16), out[3] = field(word(1), 16, 16);
        break;
    case 31: // k_16_16_FLOAT
        out[0] = half(word(0) & 0xFFFF), out[1] = half(word(0) >> 16);
        break;
    case 32: // k_16_16_16_16_FLOAT
        out[0] = half(word(0) & 0xFFFF), out[1] = half(word(0) >> 16), out[2] = half(word(1) & 0xFFFF), out[3] = half(word(1) >> 16);
        break;
    default:
        return false;
    }
    if (f.expAdjust != 0)
        for (uint32_t c = 0; c < 4; c++)
            out[c] = std::ldexp(out[c], f.expAdjust);
    return true;
}

uint32_t CommandProcessor::VertexElementBytes(uint32_t format)
{
    switch (format)
    {
    case 6: case 7: case 25: case 31: case 36: return 4;
    case 26: case 32: case 37: return 8;
    case 57: return 12;
    case 38: return 16;
    default: return 0;
    }
}

// VGT_INDX_OFFSET (24 bits) is added to every vertex index, auto-generated or fetched, before
// the vertex fetch; the result is then clamped to [VGT_MIN_VTX_INDX, VGT_MAX_VTX_INDX] (Xenia's
// vertex_index_offset / vertex_index_min / vertex_index_max system constants). The title's
// full-screen post-process triangle is auto-indexed with an offset of 0x18A1 into a shared
// vertex pool. The clamp is not applied, so a draw that would need it is logged.
uint32_t CommandProcessor::IndexOffset(uint32_t min_index, uint32_t max_index)
{
    using namespace Reg;
    const uint32_t offset = R(VGT_INDX_OFFSET) & 0xFFFFFF;
    const uint32_t lo = R(VGT_MIN_VTX_INDX) & 0xFFFFFF, hi = R(VGT_MAX_VTX_INDX) & 0xFFFFFF;
    if (min_index + offset < lo || max_index + offset > hi)
        LogOnce("Vertex indices %u-%u + offset %u fall outside VGT_MIN/MAX_VTX_INDX %u-%u (clamp not emulated)", min_index,
                max_index, offset, lo, hi);
    return offset;
}

// Geometry drawn from cached GPU buffers: point/line/triangle lists and strips.
bool CommandProcessor::GpuGeometry(uint32_t opcode, const uint32_t* data, uint32_t count, uint32_t initiator,
                                   const CompiledShader& vs, Geometry& g)
{
    const uint32_t prim = initiator & 0x3F, source = (initiator >> 6) & 3, index_count = initiator >> 16;
    g.gpu = true;
    g.count = index_count;
    switch (prim)
    {
    case 0x01: g.desc.topology = Rhi::Topology::PointList; break;
    case 0x02: g.desc.topology = Rhi::Topology::LineList; break;
    case 0x03: g.desc.topology = Rhi::Topology::LineStrip; break;
    case 0x04: g.desc.topology = Rhi::Topology::TriangleList; break;
    case 0x06: g.desc.topology = Rhi::Topology::TriangleStrip; break;
    default:
        LogOnce("Primitive type %u is not supported yet", prim);
        return false;
    }

    // Indices: auto-generated (0..n-1) or a cached DMA index buffer.
    uint32_t min_index = 0, max_index = index_count - 1;
    if (source == 0 && opcode == PM4_DRAW_INDX && count >= 4)
    {
        const bool index32 = ((initiator >> 11) & 1) != 0;
        const uint32_t phys = data[2] & 0x1FFFFFFF, endian = data[3] >> 30, bytes = index_count * (index32 ? 4 : 2);
        // The endian swap works on 32-bit units of memory: read from the unit that holds the
        // first index (16-bit index buffers are only 2-byte aligned).
        const uint32_t lead = phys & 3, span = (lead + bytes + 3) & ~3u;
        const uint8_t* src = PhysicalRange(phys - lead, span);
        if (src == nullptr)
        {
            LogOnce("Index buffer 0x%08X (%u bytes) is not in allocated physical memory", phys, bytes);
            return false;
        }
        // One chunk, checked on every use (index buffers are keyed by the exact bytes a draw reads).
        GuestBuffer& e = m_guest_buffers[{0, phys, index_count, (index32 ? 4u : 0u) | endian, 0}];
        if (!e.chunks.empty())
            e.chunks[0].dynamic = true;
        if (!RefreshGuestChunks(e, bytes, 1, 0, 0, "guest index buffer", [&](uint32_t) { return ChunkSource{src, span, 0}; },
                                [&](uint32_t, std::vector<uint8_t>& out) {
                                    std::vector<uint8_t> swapped(span);
                                    CopySwapped(swapped.data(), src, span, endian);
                                    out.assign(swapped.begin() + lead, swapped.begin() + lead + bytes);
                                    e.min_index = ~0u, e.max_index = 0;
                                    for (uint32_t i = 0; i < index_count; i++)
                                    {
                                        uint32_t v = 0;
                                        memcpy(&v, out.data() + i * (index32 ? 4 : 2), index32 ? 4 : 2);
                                        e.min_index = std::min(e.min_index, v), e.max_index = std::max(e.max_index, v);
                                    }
                                }))
            return false;
        min_index = e.min_index;
        max_index = e.max_index;
        g.gpu_index = e.buffer.get();
        g.gpu_index32 = index32;
        g.indexed = true;
    }
    else if (source != 2)
    {
        LogOnce("Draw packet %02X with index source %u is not supported yet", opcode, source);
        return false;
    }
    g.base_vertex = IndexOffset(min_index, max_index);
    min_index += g.base_vertex, max_index += g.base_vertex;

    // Vertex streams: one cached buffer per fetch constant for formats the input layout reads,
    // and one converted float4 stream per element for the others.
    struct Source
    {
        uint32_t fetch_constant, phys, size, endian;
        uint32_t begin, end; // bytes this draw reads (direct formats)
        const uint8_t* src;
    };
    std::vector<Source> sources;
    auto source_for = [&](uint32_t fc) -> Source* {
        for (auto& s : sources)
            if (s.fetch_constant == fc)
                return &s;
        const uint32_t d0 = R(Reg::FETCH_CONSTANTS + 2 * fc), d1 = R(Reg::FETCH_CONSTANTS + 2 * fc + 1);
        if ((d0 & 3) != 3) // xenos.h FetchConstantType::kVertex
        {
            LogOnce("Vertex fetch constant %u is not a vertex fetch constant (%08X %08X)", fc, d0, d1);
            return nullptr;
        }
        const uint32_t phys = (d0 & ~3u) & 0x1FFFFFFF, size = ((d1 >> 2) & 0xFFFFFF) * 4;
        const uint8_t* src = PhysicalRange(phys, size);
        if (src == nullptr)
        {
            LogOnce("Vertex fetch constant %u: buffer 0x%08X (%u bytes) is not in allocated physical memory", fc, phys, size);
            return nullptr;
        }
        sources.push_back({fc, phys, size, d1 & 3, ~0u, 0, src});
        return &sources.back();
    };
    // First pass: check every element and find how much of each buffer the draw reads.
    for (const auto& f : vs.translation.vertex_fetches)
    {
        Source* s = source_for(f.fetchConstant);
        if (s == nullptr)
            return false;
        const uint32_t stride = f.stride * 4, offset = f.offset * 4, element_bytes = VertexElementBytes(f.format);
        if (element_bytes == 0)
        {
            LogOnce("Vertex format %u%s%s (VS %016llX) is not supported yet", f.format, f.isSigned ? " signed" : "",
                    f.isInteger ? " integer" : "", static_cast<unsigned long long>(m_vs));
            return false;
        }
        const uint64_t end = uint64_t(max_index) * stride + offset + element_bytes;
        if (end > s->size)
        {
            LogOnce("Draw reads past vertex buffer %u (index %u, stride %u, %u bytes)", s->fetch_constant, max_index, stride, s->size);
            return false;
        }
        if (f.expAdjust == 0 && VertexFormat(f) != Rhi::Format::Unknown)
        {
            s->begin = std::min(s->begin, uint32_t(std::min<uint64_t>(uint64_t(min_index) * stride + offset, s->size)));
            s->end = std::max(s->end, std::min(uint32_t((end + 3) & ~3ull), s->size));
        }
    }
    for (const auto& f : vs.translation.vertex_fetches)
    {
        Source* s = source_for(f.fetchConstant);
        const uint32_t stride = f.stride * 4, offset = f.offset * 4, element_bytes = VertexElementBytes(f.format);
        const Rhi::Format direct = f.expAdjust == 0 ? VertexFormat(f) : Rhi::Format::Unknown;
        if (direct != Rhi::Format::Unknown)
        {
            GuestBuffer& e = m_guest_buffers[{1, s->phys, s->size, s->endian, 0}];
            constexpr uint32_t kChunk = 4096;
            const uint32_t chunks = (s->size + kChunk - 1) / kChunk;
            auto chunk_source = [&](uint32_t c) {
                const uint32_t at = c * kChunk;
                return ChunkSource{s->src + at, std::min(kChunk, s->size - at), at};
            };
            if (!RefreshGuestChunks(e, s->size, chunks, s->begin / kChunk, (s->end - 1) / kChunk, "guest vertex buffer", chunk_source,
                                    [&](uint32_t c, std::vector<uint8_t>& out) {
                                        const ChunkSource cs = chunk_source(c);
                                        out.resize(cs.bytes);
                                        CopySwapped(out.data(), cs.data, cs.bytes, s->endian);
                                    }))
                return false;
            // one slot per (buffer, stride)
            uint32_t slot = 0;
            for (; slot < g.gpu_streams.size(); slot++)
                if (g.gpu_streams[slot].buffer == e.buffer.get() && g.gpu_streams[slot].stride == stride)
                    break;
            if (slot == g.gpu_streams.size())
                g.gpu_streams.push_back({e.buffer.get(), stride});
            g.desc.elements.push_back({f.usageIndex, direct, slot, offset});
            continue;
        }
        // Converted stream: float4 per vertex for every vertex the guest buffer has room for,
        // in chunks of 256 vertices.
        constexpr uint32_t kChunkVertices = 256;
        const uint32_t capacity = stride == 0 ? 1 : (s->size - offset - element_bytes) / stride + 1;
        const uint32_t chunks = (capacity + kChunkVertices - 1) / kChunkVertices;
        const uint32_t key = f.format | (f.isSigned ? 0x100 : 0) | (f.isInteger ? 0x200 : 0) | (uint32_t(f.expAdjust & 0x3F) << 10);
        GuestBuffer& e = m_guest_buffers[{2, s->phys, s->size, s->endian | (key << 2), stride | (offset << 16)}];
        auto chunk_source = [&](uint32_t c) {
            const uint32_t v0 = c * kChunkVertices, v1 = std::min(v0 + kChunkVertices, capacity);
            const uint32_t at = v0 * stride + offset, end = (v1 - 1) * stride + offset + element_bytes;
            return ChunkSource{s->src + at, end - at, v0 * 16};
        };
        bool converted = true;
        if (!RefreshGuestChunks(e, capacity * 16, chunks, min_index / kChunkVertices, max_index / kChunkVertices,
                                "converted vertex stream", chunk_source, [&](uint32_t c, std::vector<uint8_t>& out) {
                                    const uint32_t v0 = c * kChunkVertices, v1 = std::min(v0 + kChunkVertices, capacity);
                                    out.resize(size_t(v1 - v0) * 16);
                                    for (uint32_t v = v0; v < v1; v++)
                                    {
                                        float value[4];
                                        converted &= ConvertVertexElement(f, s->src + size_t(v) * stride + offset, s->endian, value);
                                        memcpy(out.data() + size_t(v - v0) * 16, value, 16);
                                    }
                                }))
            return false;
        if (!converted)
        {
            LogOnce("Vertex format %u could not be converted", f.format);
            return false;
        }
        g.desc.elements.push_back({f.usageIndex, Rhi::Format::R32G32B32A32_FLOAT, uint32_t(g.gpu_streams.size()), 0});
        g.gpu_streams.push_back({e.buffer.get(), 16});
    }
    return true;
}

// Geometry rebuilt on the CPU: vertex data read and expanded per draw.
bool CommandProcessor::CpuGeometry(uint32_t opcode, const uint32_t* data, uint32_t count, uint32_t initiator,
                                   const CompiledShader& vs, Geometry& g)
{
    const uint32_t prim = initiator & 0x3F, source = (initiator >> 6) & 3, index_count = initiator >> 16;
    // Indices (VGT_DRAW_INITIATOR source: 0 DMA, 2 auto-generated).
    std::vector<uint32_t> indices(index_count);
    if (source == 2)
        std::iota(indices.begin(), indices.end(), 0u);
    else if (source == 0 && opcode == PM4_DRAW_INDX && count >= 4)
    {
        const bool index32 = ((initiator >> 11) & 1) != 0;
        const uint32_t phys = data[2], endian = data[3] >> 30, bytes = index_count * (index32 ? 4 : 2);
        // The endian swap works on 32-bit units of memory, so read from the unit that holds
        // the first index (16-bit index buffers are only 2-byte aligned).
        const uint32_t lead = phys & 3, span = (lead + bytes + 3) & ~3u;
        const uint8_t* src = PhysicalRange(phys - lead, span);
        if (src == nullptr)
        {
            LogOnce("Index buffer 0x%08X (%u bytes) is not in allocated physical memory", phys, bytes);
            return false;
        }
        std::vector<uint8_t> swapped(span);
        CopySwapped(swapped.data(), src, span, endian);
        const uint8_t* first = swapped.data() + lead;
        for (uint32_t i = 0; i < index_count; i++)
        {
            if (index32)
                memcpy(&indices[i], first + 4 * i, 4);
            else
            {
                uint16_t v;
                memcpy(&v, first + 2 * i, 2);
                indices[i] = v;
            }
        }
    }
    else
    {
        LogOnce("Draw packet %02X with index source %u is not supported yet", opcode, source);
        return false;
    }
    uint32_t index_offset = 0;
    if (!indices.empty())
    {
        const auto [lo, hi] = std::minmax_element(indices.begin(), indices.end());
        index_offset = IndexOffset(*lo, *hi);
        for (uint32_t& i : indices)
            i += index_offset;
    }

    // Vertex streams: one per vertex fetch constant the shader reads.
    struct Stream
    {
        uint32_t fetch_constant = 0, stride = 0;
        std::vector<uint8_t> data;
    };
    std::vector<Stream> streams;
    Rhi::PipelineDesc& desc = g.desc;
    for (const auto& f : vs.translation.vertex_fetches)
    {
        const Rhi::Format format = VertexFormat(f);
        if (format == Rhi::Format::Unknown)
        {
            LogOnce("Vertex format %u%s%s (VS %016llX) is not supported yet", f.format, f.isSigned ? " signed" : "",
                    f.isInteger ? " integer" : "", static_cast<unsigned long long>(m_vs));
            return false;
        }
        auto it = std::find_if(streams.begin(), streams.end(), [&](const Stream& s) { return s.fetch_constant == f.fetchConstant; });
        if (it == streams.end())
        {
            Stream s;
            s.fetch_constant = f.fetchConstant;
            s.stride = f.stride * 4;
            if (!ReadVertexBuffer(f.fetchConstant, s.data))
                return false;
            streams.push_back(std::move(s));
            it = streams.end() - 1;
        }
        desc.elements.push_back({f.usageIndex, format, uint32_t(it - streams.begin()), f.offset * 4});
    }

    // Every vertex the indices reach must be inside its buffer.
    const uint32_t max_index = *std::max_element(indices.begin(), indices.end());
    for (const auto& e : desc.elements)
    {
        const Stream& s = streams[e.slot];
        if (uint64_t(max_index) * s.stride + e.offset + Rhi::FormatBytes(e.format) > s.data.size())
        {
            LogOnce("Draw reads past vertex buffer %u (index %u, stride %u, %zu bytes)", s.fetch_constant, max_index, s.stride,
                    s.data.size());
            return false;
        }
    }

    // Primitive type (xenos.h PrimitiveType) to a host topology.
    bool indexed = source != 2 || index_offset != 0;
    switch (prim)
    {
    case 0x01: desc.topology = Rhi::Topology::PointList; break;
    case 0x02: desc.topology = Rhi::Topology::LineList; break;
    case 0x03: desc.topology = Rhi::Topology::LineStrip; break;
    case 0x04: desc.topology = Rhi::Topology::TriangleList; break;
    case 0x06: desc.topology = Rhi::Topology::TriangleStrip; break;
    case 0x05: // fan -> list
    {
        std::vector<uint32_t> list;
        for (uint32_t i = 1; i + 1 < indices.size(); i++)
            list.insert(list.end(), {indices[0], indices[i], indices[i + 1]});
        indices = std::move(list);
        indexed = true;
        break;
    }
    case 0x0D: // quad list -> list
    {
        std::vector<uint32_t> list;
        for (uint32_t i = 0; i + 3 < indices.size(); i += 4)
            list.insert(list.end(), {indices[i], indices[i + 1], indices[i + 2], indices[i], indices[i + 2], indices[i + 3]});
        indices = std::move(list);
        indexed = true;
        break;
    }
    case 0x08: // rectangle list: three corners per rectangle, the fourth derived (below)
        break;
    default:
        LogOnce("Primitive type %u is not supported yet", prim);
        return false;
    }
    if (indices.empty())
        return false; // VERIFIED_NOOP: fewer vertices than one primitive draws nothing.

    // Rectangle lists: each rectangle becomes two triangles. The diagonal is the longest edge
    // of the triangle given by the first vertex element (the position the clear and resolve
    // shaders pass through); the fourth corner of every float attribute is a + b - corner.
    if (prim == 0x08)
    {
        const Rhi::VertexElement* position = nullptr;
        for (const auto& e : desc.elements)
            if (e.semantic_index == 0)
                position = &e;
        if (position == nullptr || !IsFloatFormat(position->format) || Rhi::FormatBytes(position->format) < 8)
        {
            LogOnce("Rectangle list without a float position in its first vertex element (VS %016llX)",
                    static_cast<unsigned long long>(m_vs));
            return false;
        }
        const uint32_t rects = uint32_t(indices.size() / 3);
        std::vector<std::vector<uint8_t>> expanded(streams.size());
        for (uint32_t r = 0; r < rects; r++)
        {
            const uint32_t* v = &indices[3 * r];
            auto xy = [&](uint32_t vertex, float out[2]) {
                const Stream& s = streams[position->slot];
                memcpy(out, s.data.data() + size_t(vertex) * s.stride + position->offset, 8);
            };
            float p[3][2];
            for (int i = 0; i < 3; i++)
                xy(v[i], p[i]);
            auto dist = [&](int a, int b) {
                const float dx = p[a][0] - p[b][0], dy = p[a][1] - p[b][1];
                return dx * dx + dy * dy;
            };
            // corner k is the vertex opposite the longest edge (i, j)
            int k = 2;
            if (dist(1, 2) >= dist(0, 1) && dist(1, 2) >= dist(0, 2))
                k = 0;
            else if (dist(0, 2) >= dist(0, 1))
                k = 1;
            const int i = (k + 1) % 3, j = (k + 2) % 3;
            for (size_t s = 0; s < streams.size(); s++)
            {
                const Stream& st = streams[s];
                std::vector<uint8_t>& out = expanded[s];
                const size_t stride = st.stride == 0 ? 0 : st.stride;
                auto vertex = [&](uint32_t idx) { return st.data.data() + size_t(idx) * stride; };
                for (uint32_t idx : {v[0], v[1], v[2], v[i], v[j]})
                    out.insert(out.end(), vertex(idx), vertex(idx) + stride);
                // fourth corner: start from the corner vertex, then derive the float elements
                const size_t fourth = out.size();
                out.insert(out.end(), vertex(v[k]), vertex(v[k]) + stride);
                for (const auto& e : desc.elements)
                {
                    if (e.slot != s || !IsFloatFormat(e.format))
                        continue;
                    for (uint32_t c = 0; c < Rhi::FormatBytes(e.format) / 4; c++)
                    {
                        float a, b, corner;
                        memcpy(&a, vertex(v[i]) + e.offset + 4 * c, 4);
                        memcpy(&b, vertex(v[j]) + e.offset + 4 * c, 4);
                        memcpy(&corner, vertex(v[k]) + e.offset + 4 * c, 4);
                        const float d = a + b - corner;
                        memcpy(out.data() + fourth + e.offset + 4 * c, &d, 4);
                    }
                }
            }
        }
        for (size_t s = 0; s < streams.size(); s++)
            streams[s].data = std::move(expanded[s]);
        indices.resize(size_t(rects) * 6);
        std::iota(indices.begin(), indices.end(), 0u);
        indexed = false;
        desc.topology = Rhi::Topology::TriangleList;
    }

    g.gpu = false;
    g.indexed = indexed;
    g.count = uint32_t(indices.size());
    g.cpu_indices = std::move(indices);
    for (auto& s : streams)
    {
        g.cpu_streams.push_back(std::move(s.data));
        g.cpu_strides.push_back(s.stride);
    }
    return true;
}
void CommandProcessor::RenderDraw(uint32_t opcode, const uint32_t* data, uint32_t count, uint32_t initiator,
                                  const CompiledShader& vs, const CompiledShader& ps)
{
    using namespace Reg;
    const uint32_t prim = initiator & 0x3F, source = (initiator >> 6) & 3, index_count = initiator >> 16;
    if (index_count == 0)
    {
        if (Tracing())
            LOG_GPU(INFO, "  draw %u not rendered (line %d)", m_draw_in_frame, __LINE__);
        return; // VERIFIED_NOOP: a draw of zero vertices draws nothing.
    }

    // Geometry: fans, quads and rectangle lists are rebuilt on the CPU; everything else draws
    // straight from cached GPU copies of the guest's vertex and index buffers.
    Geometry g;
    const bool cpu_path = prim == 0x05 || prim == 0x08 || prim == 0x0D;
    if (!(cpu_path ? CpuGeometry(opcode, data, count, initiator, vs, g) : GpuGeometry(opcode, data, count, initiator, vs, g)))
    {
        if (Tracing())
            LOG_GPU(INFO, "  draw %u not rendered (line %d)", m_draw_in_frame, __LINE__);
        return;
    }
    Rhi::PipelineDesc& desc = g.desc;
    if (!EnsureTargets())
    {
        if (Tracing())
            LOG_GPU(INFO, "  draw %u not rendered (line %d)", m_draw_in_frame, __LINE__);
        return;
    }
    if (const uint32_t pitch = R(RB_SURFACE_INFO) & 0x3FFF; pitch != RenderWidth())
        LogOnce("Render target pitch %u drawn into the %ux%u logical target", pitch, RenderWidth(), RenderHeight());
    if (const uint32_t format = (R(RB_COLOR_INFO) >> 16) & 0xF; format > 1)
        LogOnce("Render target format %u drawn as 8_8_8_8", format);
    // RB_DEPTHCONTROL (registers.h): stencil_enable 0, z_enable 1, z_write_enable 2, zfunc 4-6
    // (CompareFunction, the same order as Rhi::CompareFunc).
    const uint32_t depth_control = R(RB_DEPTHCONTROL);
    desc.depth_format = Rhi::Format::D32_FLOAT_S8;
    desc.depth_test = (depth_control & 2) != 0;
    desc.depth_write = desc.depth_test && (depth_control & 4) != 0;
    desc.depth_func = Rhi::CompareFunc((depth_control >> 4) & 7);
    // Stencil (registers.h): backface_enable 7; front stencilfunc 8-10, stencilfail 11-13,
    // stencilzpass 14-16, stencilzfail 17-19; the back-face set at 20-31 in the same order,
    // used only with backface_enable. RB_STENCILREFMASK (0x210D; _BF 0x210C): ref 0-7,
    // mask 8-15, write mask 16-23.
    uint8_t stencil_ref = 0;
    desc.stencil_test = (depth_control & 1) != 0;
    if (desc.stencil_test)
    {
        auto face = [](uint32_t bits) {
            return Rhi::StencilFace{Rhi::CompareFunc(bits & 7), Rhi::StencilOp((bits >> 3) & 7), Rhi::StencilOp((bits >> 9) & 7),
                                    Rhi::StencilOp((bits >> 6) & 7)};
        };
        desc.front = face(depth_control >> 8);
        desc.back = (depth_control & 0x80) != 0 ? face(depth_control >> 20) : desc.front;
        const uint32_t refmask = R(RB_STENCILREFMASK);
        stencil_ref = uint8_t(refmask);
        desc.stencil_read_mask = uint8_t(refmask >> 8);
        desc.stencil_write_mask = uint8_t(refmask >> 16);
        if ((depth_control & 0x80) != 0 && (R(RB_STENCILREFMASK_BF) & 0xFFFFFF) != (refmask & 0xFFFFFF))
            LogOnce("Back-face stencil reference/masks %08X differ from the front's %08X: the front's are used for both",
                    R(RB_STENCILREFMASK_BF), refmask);
    }

    // Pipeline state: cull, blend, colour mask.
    const uint32_t mode_cntl = R(PA_SU_SC_MODE_CNTL);
    if ((mode_cntl & 3) == 3)
    {
        if (Tracing())
            LOG_GPU(INFO, "  draw %u not rendered (line %d)", m_draw_in_frame, __LINE__);
        return; // VERIFIED_NOOP: both faces culled draws nothing.
    }
    if (prim != 0x08)
        desc.cull = (mode_cntl & 1) != 0 ? Rhi::CullMode::Front : (mode_cntl & 2) != 0 ? Rhi::CullMode::Back : Rhi::CullMode::None;
    desc.front_ccw = (mode_cntl & 4) == 0; // registers.h: face 0 = front is CCW
    const uint32_t blend = R(RB_BLENDCONTROL0);
    bool constant = false;
    desc.src = BlendFactor(blend & 0x1F, constant);
    desc.op = BlendOp((blend >> 5) & 7);
    desc.dst = BlendFactor((blend >> 8) & 0x1F, constant);
    desc.src_alpha = BlendFactor((blend >> 16) & 0x1F, constant);
    desc.op_alpha = BlendOp((blend >> 21) & 7);
    desc.dst_alpha = BlendFactor((blend >> 24) & 0x1F, constant);
    desc.blend = !(desc.src == Rhi::BlendFactor::One && desc.dst == Rhi::BlendFactor::Zero && desc.op == Rhi::BlendOp::Add &&
                   desc.src_alpha == Rhi::BlendFactor::One && desc.dst_alpha == Rhi::BlendFactor::Zero &&
                   desc.op_alpha == Rhi::BlendOp::Add);
    if (constant)
        LogOnce("Blend control %08X uses constant factors: blend constant not implemented yet", blend);
    desc.write_mask = (R(RB_MODECONTROL) & 7) == 5 ? 0 : uint8_t(R(RB_COLOR_MASK) & 0xF);
    desc.vertex_shader = &vs.bytecode;
    desc.pixel_shader = &ps.bytecode;
    desc.color_format = Rhi::Format::R8G8B8A8_UNORM;

    // Per-object motion: scene draws that write depth, unblended, take the motion variants and
    // write the motion target too. Blended draws (glass, smoke, particles) and those that write
    // no depth (shadow volumes, decals) leave the motion of what is behind them.
    const bool scaled = ScaledDraw();
    const bool scene_draw = scaled || SceneDraw();
    bool motion = false;
    // With the element masks on, the scene's draws take the variants without an upscaler too:
    // their motion target carries the arms flag (element_masks.h).
    const bool masks_scene = Port::Config::Get().MasksWanted() && SceneCameraDraw();
    if (m_object_motion && (scene_draw || masks_scene) && desc.depth_write && !desc.blend && desc.write_mask != 0 && prim != 0x08)
    {
        const CompiledShader* mvs = GetMotionShader(false, vs, m_vs);
        const CompiledShader* mps = mvs != nullptr ? GetMotionShader(true, ps, m_ps) : nullptr;
        if (mps != nullptr && m_object_motion_rt != nullptr)
        {
            desc.vertex_shader = &mvs->bytecode;
            desc.pixel_shader = &mps->bytecode;
            desc.second_format = Rhi::Format::R16G16B16A16_FLOAT;
            motion = true;
        }
    }

    std::string key;
    Append(key, desc.vertex_shader);
    Append(key, desc.pixel_shader);
    for (const auto& e : desc.elements)
        Append(key, e);
    Append(key, desc.topology);
    Append(key, desc.cull);
    Append(key, desc.front_ccw);
    Append(key, desc.blend);
    for (auto f : {desc.src, desc.dst, desc.src_alpha, desc.dst_alpha})
        Append(key, f);
    Append(key, desc.op);
    Append(key, desc.op_alpha);
    Append(key, desc.write_mask);
    Append(key, desc.second_format);
    Append(key, desc.depth_test);
    Append(key, desc.depth_write);
    Append(key, desc.depth_func);
    Append(key, desc.stencil_test);
    if (desc.stencil_test)
    {
        Append(key, desc.front);
        Append(key, desc.back);
        Append(key, desc.stencil_read_mask);
        Append(key, desc.stencil_write_mask);
    }
    auto [pipeline_it, created] = m_pipelines.try_emplace(key);
    if (created)
    {
        const auto t0 = std::chrono::steady_clock::now();
        pipeline_it->second = m_device->CreatePipeline(desc);
        m_work_frame.pipeline_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        m_work_frame.pipelines++;
        if (pipeline_it->second == nullptr)
            LOG_GPU(ERROR, "  for VS %016llX PS %016llX", static_cast<unsigned long long>(m_vs),
                    static_cast<unsigned long long>(m_ps));
    }
    if (pipeline_it->second == nullptr)
    {
        if (Tracing())
            LOG_GPU(INFO, "  draw %u not rendered (line %d)", m_draw_in_frame, __LINE__);
        return; // creation failure logged by the device
    }

    // Shared constants: texture and sampler indices for s0-s15, then c16-c19
    // (xenos_shader_common.h).
    uint32_t shared[112] = {};
    // c20-c27: the 32 loop constants, for loops whose count the shader reads at run time
    // (xenosLoopCount, xenos_shader_common.h).
    for (uint32_t i = 0; i < 32; i++)
        shared[80 + i] = R(0x4908 + i); // SHADER_CONSTANT_LOOP_00 + i
    bool reads_resolved = false; // a resolve target is sampled (post-processing, element_masks.h)
    std::vector<uint32_t> fetches = vs.translation.texture_fetches;
    fetches.insert(fetches.end(), ps.translation.texture_fetches.begin(), ps.translation.texture_fetches.end());
    for (uint32_t n : fetches)
    {
        if (n >= 16)
        {
            LogOnce("Texture fetch constant %u: only 0-15 are bound", n);
            continue;
        }
        uint32_t kind = 0;
        const uint32_t index = BindTexture(n, shared[48 + n], kind);
        shared[16 * kind + n] = index;
        reads_resolved = reads_resolved || m_resolved.count(R(Reg::FETCH_CONSTANTS + 6 * n + 1) & 0x1FFFF000) != 0;
        if (Tracing())
        {
            const uint32_t base = R(Reg::FETCH_CONSTANTS + 6 * n + 1) & 0x1FFFF000;
            const uint32_t size = R(Reg::FETCH_CONSTANTS + 6 * n + 2);
            LOG_GPU(INFO, "  tf%u: base %08X%s, %s texture %u, sampler %u, guest size %ux%u", n, base, m_resolved.count(base) ? " (resolved)" : "",
                    kind == 0 ? "2D" : kind == 1 ? "3D" : "cube", index, shared[48 + n], (size & 0x1FFF) + 1, ((size >> 13) & 0x1FFF) + 1);
        }
    }
    // Alpha test (RB_COLORCONTROL alpha_func bits 0-2, enable bit 3; the translated shader
    // clips alpha < threshold).
    uint32_t spec = 0;
    float alpha_threshold = 0.0f;
    if (const uint32_t cc = R(RB_COLORCONTROL); (cc & 8) != 0)
    {
        const uint32_t func = cc & 7;
        const float ref = RegFloat(RB_ALPHA_REF);
        if (func == 0)
        {
            if (Tracing())
                LOG_GPU(INFO, "  draw %u not rendered (line %d)", m_draw_in_frame, __LINE__);
            return; // VERIFIED_NOOP: alpha test "never" rejects every pixel.
        }
        if (func == 6 || func == 4)
        {
            spec |= 2; // SPEC_CONSTANT_ALPHA_TEST
            alpha_threshold = func == 6 ? ref : std::nextafter(ref, 2.0f);
        }
        else if (func != 7)
            LogOnce("Alpha test function %u is not supported yet (drawn without the test)", func);
    }
    memcpy(&shared[68], &alpha_threshold, 4); // c17.x
    shared[69] = spec;                        // c17.y
    // Viewport transform (PA_CL_VTE_CNTL enables, PA_CL_VPORT_*), folded into clip space for
    // the logical target; PA_SU_VTX_CNTL.pix_center 0 (D3D) puts pixel centres on integers.
    const uint32_t vte = R(PA_CL_VTE_CNTL);
    float scale[3], offset[3];
    for (uint32_t a = 0; a < 3; a++)
    {
        scale[a] = (vte & (1u << (2 * a))) != 0 ? RegFloat(PA_CL_VPORT_XSCALE + 2 * a) : 1.0f;
        offset[a] = (vte & (2u << (2 * a))) != 0 ? RegFloat(PA_CL_VPORT_XSCALE + 2 * a + 1) : 0.0f;
    }
    const float half = (R(PA_SU_VTX_CNTL) & 1) == 0 ? 0.5f : 0.0f;
    const float W = float(RenderWidth()), H = float(RenderHeight());
    // At a lower render resolution (upscaler modes) the logical target's picture is drawn into
    // its top-left RW x RH pixels: the same clip space, a smaller viewport and scissor.
    const float RW = scaled ? float(m_render_size[0]) : W, RH = scaled ? float(m_render_size[1]) : H;
    shared[70] = ((vte >> 8) & 1) | (((vte >> 9) & 1) << 1) | (((vte >> 10) & 1) << 2); // c17.z
    const float ndc_scale[4] = {2.0f * scale[0] / W, -2.0f * scale[1] / H, scale[2], 0.0f};
    float ndc_offset[4] = {2.0f * (offset[0] + half) / W - 1.0f, 1.0f - 2.0f * (offset[1] + half) / H, offset[2], 0.0f};
    if (scaled ? prim != 0x08 : JitterDraw(prim))
    {
        // Moves the picture by m_jitter render pixels (+x right, +y down): clip xy += offset * w.
        ndc_offset[0] += 2.0f * m_jitter[0] / RW;
        ndc_offset[1] -= 2.0f * m_jitter[1] / RH;
        m_jittered = true;
    }
    memcpy(&shared[72], ndc_scale, 16);  // c18
    memcpy(&shared[76], ndc_offset, 16); // c19
    // Ray-traced reflections (xenos_shader_common.h): scene draws whose pixel shader samples a
    // cube map trace the reflection ray instead and take the colour of the surface it hits.
    if (m_rt_reflections && m_observer != nullptr && ps.translation.samples_cube && (scene_draw || SceneCameraDraw()) &&
        RtReflectionsBound(RW, RH))
        shared[69] |= 4; // SPEC_CONSTANT_RT_REFLECTIONS

    uint32_t vs_constants[1024], ps_constants[1024];
    Video::ReadRegisters(ALU_CONSTANTS_VS, 1024, vs_constants);
    Video::ReadRegisters(ALU_CONSTANTS_PS, 1024, ps_constants);
    // XUI text (Hor+ widescreen, patches/widescreen.cpp and patches/xui_center.cpp). The text
    // vertex shader 2590AC1DDF317525 is the only one that projects with c0 itself
    // (shaderdump: oPos.x = (dot(pos, c3) + c3.w) * c0.x - c255.z), and the title sets
    // c0 = (1/640, 1/368), a fixed 1280 x 736 space, whatever the device width (seen in
    // --trace-draws on the 1728-wide front end). Every other XUI element is drawn in back-buffer
    // pixels, so at a wider render width the text alone was stretched by width / 1280 and drifted
    // off its boxes. c0.x becomes 2 / width so the text is in pixels like the rest; at 1280 the
    // value is the title's own. c0.y is left alone: the height is the console's.
    constexpr uint64_t kXuiTextVs = 0x2590AC1DDF317525ull;
    constexpr uint32_t kOneOver640 = 0x3ACCCCCDu;
    if (m_vs == kXuiTextVs && RenderWidth() != 1280 && vs_constants[0] == kOneOver640)
    {
        const float x = 2.0f / float(RenderWidth());
        memcpy(&vs_constants[0], &x, 4);
    }
    // Bloom (Hor+): the last full-screen pass of the frame, in gameplay and in the in-engine
    // title sequence ("Sega of America ... present"). Two passes address the whole scene in
    // texels with c255.xy (shaderdump):
    //   5260FB3AEDA898C7 downsample: texcoord = (pos * c255.zw + c255.z) * c255.xy, reading the
    //                    scene (guest size = back buffer) into the 320x180 bloom target;
    //   098CE098D0C98C0A composite:  texcoord0 = uv * c255.xy (scene), texcoord1 = uv * c255.zw
    //                    (bloom target).
    // The title sets c255.xy = (1280, 720) whatever the back-buffer width (--trace-draws in the
    // title sequence and in level 1: (1280 720 0.5 -0.5) and (1280 720 320 180) while the scene
    // texture is 1728x720), so at 1728 the composite showed the left 1280 columns stretched by
    // 1.35: the cards sat right of centre and ran off the right edge, and gameplay lost the
    // extra Hor+ width to a stretch. Where the 1280 comes from
    // in the title is not found yet (vScene_ScreenRes, 0x831AA938, is set from a render target's
    // own size and is not it). Only exactly (1280, 720) is replaced, by the back-buffer width,
    // so a pass that already gets the real width, and 16:9, are unchanged; the 320x180 bloom
    // target then holds the whole scene, slightly squeezed, which a blur does not show.
    constexpr uint64_t kBloomDownsampleVs = 0x5260FB3AEDA898C7ull, kBloomCompositeVs = 0x098CE098D0C98C0Aull;
    constexpr uint32_t kFloat1280 = 0x44A00000u, kFloat720 = 0x44340000u;
    // The same holds for the height at 16:10 (1280x800): (1280, 720) becomes the back buffer's
    // size in both.
    if ((m_vs == kBloomDownsampleVs || m_vs == kBloomCompositeVs) && (RenderWidth() != 1280 || RenderHeight() != 720) &&
        vs_constants[255 * 4] == kFloat1280 && vs_constants[255 * 4 + 1] == kFloat720)
    {
        const float w = float(RenderWidth()), h = float(RenderHeight());
        memcpy(&vs_constants[255 * 4], &w, 4);
        memcpy(&vs_constants[255 * 4 + 1], &h, 4);
    }

    // Per-object motion: this scene draw's previous-frame constants, or its own when it has
    // none (and then the flag says to use the camera's motion).
    const uint32_t* previous_constants = motion ? NoteObjectDraw(g, vs_constants) : nullptr;

    // Scissor (logical coordinates; the window offset is not applied, see the file comment).
    const uint32_t tl = R(PA_SC_WINDOW_SCISSOR_TL), br = R(PA_SC_WINDOW_SCISSOR_BR);
    const int32_t left = int32_t(std::min(tl & 0x3FFF, RenderWidth())), top = int32_t(std::min((tl >> 16) & 0x3FFF, RenderHeight()));
    const int32_t right = int32_t(std::min(br & 0x3FFF, RenderWidth())), bottom = int32_t(std::min((br >> 16) & 0x3FFF, RenderHeight()));
    if (right <= left || bottom <= top)
    {
        if (Tracing())
            LOG_GPU(INFO, "  draw %u not rendered (line %d)", m_draw_in_frame, __LINE__);
        return; // VERIFIED_NOOP: an empty scissor rectangle draws nothing.
    }

    char name[96];
    snprintf(name, sizeof(name), "Draw %u: prim %u, %u vertices, VS %04llX PS %04llX", m_draw_in_frame, prim, g.count,
             static_cast<unsigned long long>(m_vs >> 48), static_cast<unsigned long long>(m_ps >> 48));
    Rhi::ScopedMarker marker(*m_device, name);
    const Rhi::Rect scissor = scaled ? ScaleRect({left, top, right, bottom}) : Rhi::Rect{left, top, right, bottom};
    // Soft shadows: the light's draws are noted (and drawn as usual); any other draw that
    // writes colour first weighs them by the light's visibility (FlushShadowLight).
    const bool shadow_light_draw = m_shadow_light.active && ShadowLightDraw(desc, stencil_ref, scissor);
    if (m_shadow_light.active && !shadow_light_draw && desc.write_mask != 0)
        FlushShadowLight();
    // Ray-traced ambient occlusion and global illumination, applied once the tile's base pass
    // is drawn.
    if ((m_rt_ao || m_rt_gi) && m_observer != nullptr)
        RtAoDraw(desc.depth_write && !desc.blend && desc.write_mask != 0 && (scene_draw || SceneCameraDraw()),
                 desc.blend && desc.write_mask != 0, scissor, RW, RH);
    // Ray-traced shadows: shadow volumes whose stencil the traced pass has written are not drawn.
    if (m_rt_shadows && m_observer != nullptr && RtShadowDraw(desc, depth_control, stencil_ref, vs_constants, scissor, RW, RH))
        return; // VERIFIED_NOOP: the traced stencil pass wrote what this shadow volume would have.
    // Element masks: after the scene's resolve, a draw that reads no resolved texture is the
    // HUD's; the first in a tile copies the picture before it (element_masks.h).
    if (m_scene_resolved && desc.write_mask != 0 && Port::Config::Get().MasksWanted())
        m_masks.NoteDraw(*m_rt, scissor, reads_resolved);
    if (motion)
    {
        m_device->SetRenderTargets(*m_rt, *m_object_motion_rt, m_depth.get());
        uint32_t previous[ObjectMotionShader::kPreviousBlockFloat4s * 4];
        memcpy(previous, previous_constants != nullptr ? previous_constants : vs_constants, sizeof(vs_constants));
        // w: the scene camera's near plane, for the arms flag (element_masks.h), with the masks on.
        const float params[4] = {previous_constants != nullptr ? 1.0f : 0.0f, RW, RH,
                                 Port::Config::Get().MasksWanted() ? m_scene_near : 0.0f};
        memcpy(&previous[1024], params, sizeof(params));
        m_device->SetConstants(Rhi::ConstantBlock::Previous, previous, sizeof(previous));
    }
    else
        m_device->SetRenderTarget(*m_rt, m_depth.get());
    m_device->SetViewport(0.0f, 0.0f, RW, RH);
    m_device->SetScissor(scissor.left, scissor.top, scissor.right, scissor.bottom);
    m_device->SetPipeline(*pipeline_it->second);
    m_device->SetStencilRef(stencil_ref);
    m_device->SetConstants(Rhi::ConstantBlock::Vertex, vs_constants, sizeof(vs_constants));
    m_device->SetConstants(Rhi::ConstantBlock::Pixel, ps_constants, sizeof(ps_constants));
    m_device->SetConstants(Rhi::ConstantBlock::Shared, shared, sizeof(shared));
    if (g.gpu)
    {
        for (uint32_t s = 0; s < g.gpu_streams.size(); s++)
            m_device->SetVertexBuffer(s, *g.gpu_streams[s].buffer, 0, g.gpu_streams[s].buffer->Size(), g.gpu_streams[s].stride);
        if (g.gpu_index != nullptr)
            m_device->SetIndexBuffer(*g.gpu_index, 0, g.gpu_index->Size(), g.gpu_index32);
    }
    else
    {
        for (uint32_t s = 0; s < g.cpu_streams.size(); s++)
            m_device->SetVertexBuffer(s, g.cpu_streams[s].data(), uint32_t(g.cpu_streams[s].size()), g.cpu_strides[s]);
        if (g.indexed)
            m_device->SetIndexBuffer(g.cpu_indices.data(), uint32_t(g.cpu_indices.size() * 4), true);
    }
    if (g.indexed)
        m_device->DrawIndexed(g.count, int32_t(g.base_vertex));
    else
        m_device->Draw(g.count, g.base_vertex);
    m_frame.rendered++;
    // Ray tracing: opaque scene geometry (scene_capture.h).
    if (m_observer != nullptr && g.gpu && (prim == 0x04 || prim == 0x06) && desc.depth_write && !desc.blend &&
        (scene_draw || SceneCameraDraw()))
        CaptureDraw(g, vs, prim, vs_constants, shared, (spec & 2) != 0);
    if (m_show_draw != 0 && m_draw_in_frame == m_show_draw)
    {
        if (m_draw_snapshot == nullptr)
        {
            Rhi::TextureDesc td;
            td.width = RenderWidth();
            td.height = RenderHeight();
            td.render_target = true;
            td.name = "draw snapshot";
            m_draw_snapshot = m_device->CreateTexture(td);
        }
        if (m_draw_snapshot != nullptr)
        {
            m_device->CopyTexture(*m_draw_snapshot, 0, 0, *m_rt, 0, 0, RenderWidth(), RenderHeight());
            m_front = m_draw_snapshot.get();
        }
    }
    if (Tracing())
    {
        // As uploaded (after the XUI text fix-up above).
        const auto c = [&](uint32_t n, uint32_t k) {
            float f;
            memcpy(&f, &vs_constants[4 * n + k], 4);
            return double(f);
        };
        LOG_GPU(INFO, "  draw %u rendered: %u %s, scissor (%d,%d)-(%d,%d), colour %08X depth %08X surface %08X, VS %016llX c255 (%g %g %g %g) c0 (%g %g %g %g) c3 (%g %g %g %g)",
                m_draw_in_frame, g.count, g.indexed ? "indices" : "vertices", left, top, right, bottom, R(RB_COLOR_INFO), R(RB_DEPTH_INFO),
                R(RB_SURFACE_INFO),
                static_cast<unsigned long long>(m_vs), c(255, 0), c(255, 1),
                c(255, 2), c(255, 3), c(0, 0), c(0, 1), c(0, 2), c(0, 3), c(3, 0), c(3, 1), c(3, 2), c(3, 3));
    }
}


uint32_t CommandProcessor::BindTexture(uint32_t n, uint32_t& sampler, uint32_t& kind)
{
    uint32_t d[6];
    for (uint32_t k = 0; k < 6; k++)
        d[k] = R(Reg::FETCH_CONSTANTS + 6 * n + k);
    sampler = 0;
    // xenos.h DataDimension (dword 5 bits 9-10): 0 1D, 1 2D/stacked, 2 3D, 3 cube.
    const uint32_t dimension = (d[5] >> 9) & 3;
    kind = dimension == 2 ? 1 : dimension == 3 ? 2 : 0;
    if ((d[0] & 3) != 2) // xenos.h FetchConstantType::kTexture
    {
        LogOnce("Texture fetch constant %u is not a texture fetch constant (%08X)", n, d[0]);
        return 0;
    }
    if (dimension == 0)
    {
        LogOnce("1D textures are not supported yet (fetch constant %08X %08X)", d[0], d[1]);
        return 0;
    }
    if ((d[0] >> 2) & 0xFF)
        LogOnce("Signed texture components (fetch constant %08X) are sampled as unsigned", d[0]);

    Rhi::SamplerDesc sd;
    auto filter = [](uint32_t f) { return f == 0 ? Rhi::Filter::Point : Rhi::Filter::Linear; };
    sd.mag = filter((d[3] >> 19) & 3);
    sd.min = filter((d[3] >> 21) & 3);
    sd.mip = Rhi::Filter::Point;
    sd.u = AddressMode((d[0] >> 10) & 7);
    sd.v = AddressMode((d[0] >> 13) & 7);
    sd.w = AddressMode((d[0] >> 16) & 7);
    sampler = m_device->SamplerIndex(sd);

    const uint32_t format = d[1] & 0x3F, endian = (d[1] >> 6) & 3, base = d[1] & 0xFFFFF000;
    // Size (xenos.h xe_gpu_texture_fetch_t dword 2): 2D and cube 13/13 bits (cube: 6 faces),
    // 3D 11/11/10 bits; each field holds size - 1. Stacked 2D textures use their first slice.
    const bool volume = dimension == 2;
    const uint32_t width = volume ? (d[2] & 0x7FF) + 1 : (d[2] & 0x1FFF) + 1;
    const uint32_t height = volume ? ((d[2] >> 11) & 0x7FF) + 1 : ((d[2] >> 13) & 0x1FFF) + 1;
    const uint32_t slices = volume ? ((d[2] >> 22) & 0x3FF) + 1 : dimension == 3 ? 6 : 1;
    const uint32_t pitch = ((d[0] >> 22) & 0x1FF) * 32;
    const bool tiled = (d[0] >> 31) != 0;

    // Components before the swizzle: single- and two-component formats replicate their last
    // component into the rest (xenos.h TextureFormat notes); then the fetch constant swizzle
    // (dword 3 bits 1-12: 0-3 component, 4 zero, 5 one).
    // Blocks: one texel, or 4x4 texels for the DXT formats (stored as BCn after the endian
    // swap, as Xenia's texture_util does).
    uint32_t log2_bpp = 0, block = 1;
    Rhi::Format host_format = Rhi::Format::Unknown;
    uint8_t components[4] = {0, 1, 2, 3};
    switch (format)
    {
    case 2: host_format = Rhi::Format::R8_UNORM, log2_bpp = 0, components[1] = components[2] = components[3] = 0; break;
    case 10: host_format = Rhi::Format::R8G8_UNORM, log2_bpp = 1, components[2] = components[3] = 1; break;
    case 6: host_format = Rhi::Format::R8G8B8A8_UNORM, log2_bpp = 2; break;
    case 18: host_format = Rhi::Format::BC1_UNORM, log2_bpp = 3, block = 4; break; // k_DXT1
    case 19: host_format = Rhi::Format::BC2_UNORM, log2_bpp = 4, block = 4; break; // k_DXT2_3
    case 20: host_format = Rhi::Format::BC3_UNORM, log2_bpp = 4, block = 4; break; // k_DXT4_5
    case 49: host_format = Rhi::Format::BC5_UNORM, log2_bpp = 4, block = 4; break; // k_DXN (Xenia: BC5)
    default:
        LogOnce("Texture format %u is not supported yet (sampled as black)", format);
        return 0;
    }

    // A texture that a resolve wrote holds the render target's colours; a resolve with the
    // red/blue swap stored them swapped in memory.
    const auto resolved = m_resolved.find(base & 0x1FFFFFFF);
    if (resolved != m_resolved.end() && format == 6 && kind == 0)
    {
        if (resolved->second.swap_rb)
            std::swap(components[0], components[2]);
    }
    Rhi::Swizzle swizzle;
    for (uint32_t i = 0; i < 4; i++)
    {
        const uint32_t s = (d[3] >> (1 + 3 * i)) & 7;
        swizzle.c[i] = s < 4 ? components[s] : s == 5 ? 5 : 4;
    }
    if (resolved != m_resolved.end() && format == 6 && kind == 0)
        return m_device->TextureIndex(*resolved->second.texture, swizzle);
    if (volume && tiled)
    {
        LogOnce("Tiled 3D textures are not supported yet (fetch constant %08X %08X)", d[0], d[1]);
        return 0;
    }

    const uint32_t blocks_w = (width + block - 1) / block, blocks_h = (height + block - 1) / block;
    if (block > 1 && ((width | height) & 3) != 0)
        LogOnce("DXT texture %ux%u is not a whole number of blocks: stored padded to %ux%u", width, height, blocks_w * 4,
                blocks_h * 4);
    GuestTexture& gt = m_guest_textures[{base, d[0], d[1], d[2]}];
    // The texture as the guest describes it, or (material overrides) its replacement's.
    auto create = [&](const MaterialOverrides::Image* image) {
        Rhi::TextureDesc td;
        td.width = image != nullptr ? image->width : blocks_w * block;
        td.height = image != nullptr ? image->height : blocks_h * block;
        td.format = image != nullptr ? image->format : host_format;
        td.kind = volume ? Rhi::TextureKind::Texture3D : dimension == 3 ? Rhi::TextureKind::Cube : Rhi::TextureKind::Texture2D;
        td.depth = volume ? slices : 1;
        td.name = image != nullptr ? "guest texture (replaced)" : "guest texture";
        gt.texture = m_device->CreateTexture(td);
        gt.replacement = image;
        return gt.texture != nullptr;
    };
    if (gt.texture == nullptr && !create(nullptr))
        return 0;
    // The bindless index, noting the material of a texture an override gave one.
    auto bound = [&]() {
        const uint32_t index = m_device->TextureIndex(*gt.texture, swizzle);
        if (gt.material.custom)
            m_texture_materials[index] = gt.material;
        else if (!m_texture_materials.empty())
            m_texture_materials.erase(index);
        return index;
    };
    // Checked once per frame: re-uploaded only when the guest bytes' hash changes.
    if (gt.checked_frame != m_frames)
    {
        gt.checked_frame = m_frames;
        // A replacement that was still being read when the texture was uploaded: uploaded
        // again once it is ready.
        if (gt.waiting && m_materials.Poll(gt.identity))
            gt.waiting = false, gt.uploaded = false;
        const uint32_t bpp = 1u << log2_bpp, pitch_blocks = pitch / block;
        const uint32_t pitch_aligned = (std::max(pitch_blocks, blocks_w) + 31) & ~31u;
        // Slices (Xenia texture_util GetGuestTextureLayout): rows of pitch (tiled: aligned to
        // 32 blocks) times the height aligned to 32 texels; a 3D texture's depth slices follow
        // each other at that stride, cube faces at that stride aligned to 4 KB.
        const uint32_t row_bytes = (tiled ? pitch_aligned : pitch_blocks) * bpp;
        uint32_t slice_rows = ((height + 31) & ~31u) / block;
        if (tiled)
            slice_rows = (slice_rows + 31) & ~31u;
        const uint32_t slice_stride = volume ? row_bytes * slice_rows : (row_bytes * slice_rows + 4095) & ~4095u;
        const uint32_t extent = tiled ? pitch_aligned * ((blocks_h + 31) & ~31u) * bpp : (pitch_blocks * (blocks_h - 1) + blocks_w) * bpp;
        const uint8_t* src = PhysicalRange(base, slice_stride * (slices - 1) + extent);
        if (src == nullptr)
        {
            LogOnce("Texture at 0x%08X (%ux%ux%u, format %u) is not in allocated physical memory", base, width, height, slices, format);
            return 0;
        }
        const size_t bytes = size_t(slice_stride) * (slices - 1) + extent;
        const uint64_t sampled = SampledHash(src, bytes);
        if (gt.uploaded && !gt.dynamic && sampled == gt.sampled && m_frames < gt.full_frame + kFullCheckFrames)
            return bound();
        const uint64_t hash = XXH3_64bits(src, bytes);
        gt.full_frame = m_frames;
        gt.sampled = sampled;
        if (gt.uploaded && hash == gt.hash)
            return bound();
        if (!gt.uploaded)
        {
            const uint64_t spread = (base >> 12) % kFullCheckFrames; // spread the full checks over frames
            gt.full_frame = m_frames >= spread ? m_frames - spread : 0;
        }
        gt.dynamic |= gt.uploaded;
        gt.hash = hash;
        gt.uploaded = true;
        m_frame.texture_uploads++;
        const uint32_t x_or = EndianXor(endian);
        std::vector<uint8_t> texels(size_t(blocks_w) * blocks_h * bpp);
        for (uint32_t z = 0; z < slices; z++)
        {
            const uint8_t* slice = src + size_t(z) * slice_stride;
            for (uint32_t y = 0; y < blocks_h; y++)
                for (uint32_t x = 0; x < blocks_w; x++)
                {
                    const uint32_t offset = tiled ? uint32_t(Tiled2D(int32_t(x), int32_t(y), pitch_aligned, log2_bpp))
                                                  : (y * pitch_blocks + x) * bpp;
                    for (uint32_t b = 0; b < bpp; b++)
                        texels[(size_t(y) * blocks_w + x) * bpp + b] = slice[(offset + b) ^ x_or];
                }
            // Material overrides (2D textures): the top level's identity names its replacement
            // and material; --dump-textures writes it out (not a texture that keeps changing).
            const MaterialOverrides::Image* image = nullptr;
            gt.material = {};
            if (z == 0 && dimension == 1 && m_materials.Active())
            {
                const uint64_t identity = MaterialOverrides::Identity(host_format, blocks_w * block, blocks_h * block, texels.data(), texels.size());
                if (!gt.dynamic)
                    m_materials.Dump(identity, host_format, blocks_w * block, blocks_h * block, texels.data(), texels.size());
                if (m_materials_on)
                {
                    const MaterialOverrides::Entry& e = m_materials.Find(identity);
                    image = e.replacement.get();
                    gt.material = e.material;
                    gt.identity = identity;
                    gt.waiting = e.pending;
                }
            }
            // The controller prompts: the PlayStation version while that set is shown (a mod's
            // replacement wins). Matched by the hash of the texels XUI uploads for the images.
            if (z == 0 && dimension == 1 && image == nullptr && bpp == 4 && m_glyphs.Loaded())
            {
                ButtonGlyphs::Kind kind;
                gt.glyph = m_glyphs.Match(blocks_w, blocks_h, XXH3_64bits(texels.data(), texels.size()), kind);
                if (gt.glyph && m_prompt_set == Port::PromptSet::PlayStation)
                    image = &m_glyphs.PlayStation(kind, host_format, blocks_w, blocks_h, texels.data());
            }
            if (z == 0 && image != gt.replacement && !create(image))
                return 0;
            if (image != nullptr)
            {
                m_device->UploadTexture(*gt.texture, image->data.data(), image->row_pitch, 0);
                break; // a 2D texture's replacement: its one slice
            }
            m_device->UploadTexture(*gt.texture, texels.data(), blocks_w * bpp, z);
        }
    }
    return bound();
}

// Resolve (eDRAM mode copy): the rectangle is the bounding box of the draw's rectangle-list
// vertices. The destination texel of an eDRAM pixel has the same coordinates (Xenia
// texture_address.h); D3D9 resolves a tile to its place in the texture by moving the
// destination base, so the texture the whole frame lands in starts at
// base + Tiled2D(eDRAM origin) - Tiled2D(logical origin).
void CommandProcessor::Resolve(const CompiledShader& vs)
{
    using namespace Reg;
    const uint32_t copy_control = R(RB_COPY_CONTROL), dest_info = R(RB_COPY_DEST_INFO), dest_pitch = R(RB_COPY_DEST_PITCH);
    if (!EnsureTargets())
        return;
    FlushShadowLight(); // a soft-shadowed light's draws, before the target is read

    if (vs.translation.vertex_fetches.empty())
    {
        LogOnce("Resolve vertex shader %016llX fetches no vertices", static_cast<unsigned long long>(m_vs));
        return;
    }
    const auto& f = vs.translation.vertex_fetches[0];
    std::vector<uint8_t> vertices;
    const uint32_t first = IndexOffset(0, 2); // the rectangle's three auto-indexed vertices
    if ((f.format != 37 && f.format != 38 && f.format != 57) || !ReadVertexBuffer(f.fetchConstant, vertices) ||
        vertices.size() < (size_t(first) + 2) * f.stride * 4 + f.offset * 4 + 8)
    {
        LogOnce("Resolve rectangle (vertex format %u) could not be read", f.format);
        return;
    }
    float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
    for (uint32_t v = first; v < first + 3; v++)
    {
        float p[2];
        memcpy(p, vertices.data() + size_t(v) * f.stride * 4 + f.offset * 4, 8);
        x0 = std::min(x0, p[0]), y0 = std::min(y0, p[1]);
        x1 = std::max(x1, p[0]), y1 = std::max(y1, p[1]);
    }
    // Vertices are logical when the window offset is applied to them (PA_SU_SC_MODE_CNTL
    // bit 16), eDRAM coordinates otherwise.
    const uint32_t window = R(PA_SC_WINDOW_OFFSET);
    const int32_t wx = Signed15(window), wy = Signed15(window >> 16);
    const bool logical_vertices = ((R(PA_SU_SC_MODE_CNTL) >> 16) & 1) != 0;
    // The title's resolve rectangles have their corners on pixel edges in D3D coordinates
    // (e.g. -0.5..647.5 for pixels 0-647), so round to the nearest edge.
    int32_t lx0 = int32_t(std::floor(x0 + 0.5f)), ly0 = int32_t(std::floor(y0 + 0.5f));
    int32_t lx1 = int32_t(std::floor(x1 + 0.5f)), ly1 = int32_t(std::floor(y1 + 0.5f));
    if (!logical_vertices)
        lx0 -= wx, lx1 -= wx, ly0 -= wy, ly1 -= wy;
    // A resolve copies eDRAM, i.e. only the current tile: clip to the eDRAM surface (x in
    // [0, RB_SURFACE_INFO pitch), y >= 0 in eDRAM coordinates). The title's full-screen post
    // passes resolve (-0.5,-0.5)-(1279.5,719.5) in both tiles; without the clip the second
    // tile would also copy the first tile's half, which its clear-after-resolve has blanked.
    const int32_t surface_pitch = int32_t(R(RB_SURFACE_INFO) & 0x3FFF);
    if (surface_pitch != 0)
        lx0 = std::max(lx0, -wx), lx1 = std::min(lx1, surface_pitch - wx);
    ly0 = std::max(ly0, -wy);
    lx0 = std::clamp(lx0, 0, int32_t(RenderWidth())), lx1 = std::clamp(lx1, 0, int32_t(RenderWidth()));
    ly0 = std::clamp(ly0, 0, int32_t(RenderHeight())), ly1 = std::clamp(ly1, 0, int32_t(RenderHeight()));
    if (lx1 <= lx0 || ly1 <= ly0)
        return; // VERIFIED_NOOP: an empty resolve rectangle copies nothing.
    const Rhi::Rect rect{lx0, ly0, lx1, ly1};
    const uint32_t pitch = dest_pitch & 0x3FFF, height = (dest_pitch >> 16) & 0x3FFF;
    // A full-size resolve of a scene drawn at the render resolution (see ScaledDraw) reads and
    // clears the scaled rectangle; the destination texture stays logical-size.
    const bool scaled = m_scaled && m_scaled_drawn && !m_scene_resolved && pitch == RenderWidth() && height == RenderHeight();
    const Rhi::Rect read_rect = scaled ? ScaleRect(rect) : rect;

    // Copies not supported yet still clear: the clear is independent of the copy (Xenia's
    // IssueCopy clears after any copy command, kNull included). Skipping it would leave e.g.
    // the shadow map's depth in the shared logical depth target for the scene that follows.
    // RB_COPY_CONTROL copy_src_select (bits 0-2): 0-3 colour target, 4 depth; copy_command
    // (bits 20-21): 0 raw, 1 convert, 2 constant one, 3 null (Xenia registers.h / xenos.h).
    bool supported = true;
    const uint32_t source = copy_control & 7, command = (copy_control >> 20) & 3;
    const bool depth = source == 4;
    if (source != 0 && !depth)
    {
        LogOnce("Resolve from colour target %u is not supported yet (cleared only)", source);
        supported = false;
    }
    else if (command > 1)
    {
        LogOnce("Resolve copy command %u is not supported yet (cleared only)", command);
        supported = false;
    }
    else if (depth && ((R(RB_DEPTH_INFO) >> 16) & 1) != 0)
    {
        LogOnce("Resolve of 20e4 float depth is not supported yet (cleared only)");
        supported = false;
    }
    else if (const uint32_t format = (dest_info >> 7) & 0x3F; format != 6)
    {
        LogOnce("Resolve to format %u is not supported yet (cleared only)", format);
        supported = false;
    }
    if (!supported)
    {
        if (Tracing())
            LOG_GPU(INFO, "  resolve (%d,%d)-(%d,%d) not copied, copy control %08X", lx0, ly0, lx1, ly1, copy_control);
        ClearAfterResolve(copy_control, read_rect);
        return;
    }

    const uint32_t pitch_aligned = (pitch + 31) & ~31u;
    if (pitch == 0 || height == 0)
        return; // VERIFIED_NOOP: an empty destination receives nothing.
    const int32_t ex0 = lx0 + wx, ey0 = ly0 + wy;
    const uint32_t base = (R(RB_COPY_DEST_BASE) + uint32_t(Tiled2D(ex0, ey0, pitch_aligned, 2) - Tiled2D(lx0, ly0, pitch_aligned, 2))) &
                          0x1FFFFFFF;

    ResolvedTexture& rt = m_resolved[base];
    if (rt.texture == nullptr || rt.texture->Width() != pitch || rt.texture->Height() != height)
    {
        Rhi::TextureDesc td;
        td.width = pitch;
        td.height = height;
        td.format = Rhi::Format::R8G8B8A8_UNORM;
        td.render_target = true;
        td.clear_color[3] = 1; // cleared to opaque black below
        td.name = "resolved texture";
        rt.texture = m_device->CreateTexture(td);
        if (rt.texture == nullptr)
        {
            m_resolved.erase(base);
            return;
        }
        const float black[4] = {0, 0, 0, 1};
        m_device->ClearTexture(*rt.texture, black);
        LOG_GPU(INFO, "Resolve target 0x%08X: %ux%u (copy base 0x%08X, window offset %d,%d)", base, pitch, height,
                R(RB_COPY_DEST_BASE), wx, wy);
    }
    // The title samples its depth copies as 8_8_8_8 and rebuilds depth from alpha, blue and green
    // (high to low byte, e.g. PS 5709F0B62A87117C), so the packed word is not red/blue swapped.
    rt.swap_rb = !depth && ((dest_info >> 24) & 1) != 0;
    if (Tracing())
        LOG_GPU(INFO, "  resolve (%d,%d)-(%d,%d) to 0x%08X %ux%u, copy %08X, vertices (%.1f,%.1f)-(%.1f,%.1f) logical %d", lx0, ly0, lx1, ly1, base,
                pitch, height, copy_control, x0, y0, x1, y1, int(logical_vertices));
    char name[96];
    snprintf(name, sizeof(name), "Resolve (%d,%d)-(%d,%d) to 0x%08X", lx0, ly0, lx1, ly1, base);
    Rhi::ScopedMarker marker(*m_device, name);
    if (depth)
    {
        if (scaled)
            PackDepth(*rt.texture, rect, float(m_render_size[0]) / float(RenderWidth()), float(m_render_size[1]) / float(RenderHeight()));
        else
            PackDepth(*rt.texture, rect);
        // The scene's depth (full-size resolves; the shadow map and other small targets are not)
        // for the scene buffers export at the swap, at the scene's render resolution.
        if (pitch == RenderWidth() && height == RenderHeight())
            m_scene.CaptureDepth(*m_depth, read_rect, scaled ? m_render_size[0] : RenderWidth(), scaled ? m_render_size[1] : RenderHeight(),
                                 m_object_motion ? m_object_motion_rt.get() : nullptr);
    }
    else if (scaled)
    {
        // Into the render-size copy; once the scene colour is complete it is upscaled into the
        // logical-size texture (or stretched, if the upscaler could not run). Other full-size
        // colour resolves of the scene are stretched at once.
        if (rt.low == nullptr || rt.low->Width() != m_render_size[0] || rt.low->Height() != m_render_size[1])
        {
            Rhi::TextureDesc td;
            td.width = m_render_size[0];
            td.height = m_render_size[1];
            td.format = Rhi::Format::R8G8B8A8_UNORM;
            td.render_target = true;
            td.name = "resolved texture (render size)";
            rt.low = m_device->CreateTexture(td);
        }
        if (rt.low != nullptr)
        {
            m_device->CopyTexture(*rt.low, uint32_t(read_rect.left), uint32_t(read_rect.top), *m_rt, uint32_t(read_rect.left), uint32_t(read_rect.top),
                                  uint32_t(read_rect.right - read_rect.left), uint32_t(read_rect.bottom - read_rect.top));
            const bool was_resolved = m_scene_resolved;
            NoteSceneColourResolve(base, lx0, lx1, (copy_control & 0x100) != 0);
            if (base != m_scene_colour_base)
                Stretch(*rt.texture, rect, *rt.low, read_rect);
            else if (!was_resolved && m_scene_resolved && !UpscaleScene(*rt.texture, *rt.low))
                Stretch(*rt.texture, Rhi::Rect{0, 0, int32_t(RenderWidth()), int32_t(RenderHeight())}, *rt.low,
                        Rhi::Rect{0, 0, int32_t(m_render_size[0]), int32_t(m_render_size[1])});
            if (base == m_scene_colour_base && !was_resolved && m_scene_resolved)
                PhotoDepthOfField(*rt.texture);
        }
        else
            LogOnce("Render-size resolve texture could not be created");
    }
    else
    {
        m_device->CopyTexture(*rt.texture, uint32_t(lx0), uint32_t(ly0), *m_rt, uint32_t(lx0), uint32_t(ly0), uint32_t(lx1 - lx0),
                              uint32_t(ly1 - ly0));
        if (pitch == RenderWidth() && height == RenderHeight())
        {
            const bool was_resolved = m_scene_resolved;
            NoteSceneColourResolve(base, lx0, lx1, (copy_control & 0x100) != 0);
            if (!was_resolved && m_scene_resolved && m_upscaler != nullptr && base == m_scene_colour_base)
                UpscaleScene(*rt.texture, *rt.texture);
            if (!was_resolved && m_scene_resolved && base == m_scene_colour_base)
                PhotoDepthOfField(*rt.texture);
        }
    }
    if (m_show_draw == 0 && (m_show_resolve == 0 || base == m_show_resolve))
        m_front = rt.texture.get();
    m_frame.resolves++;
    ClearAfterResolve(copy_control, read_rect);
}

// The scene's colour is resolved to one texture, a tile at a time (gameplay: three tiles,
// (0-584), (576-1160), (1152-1728) at 1728x720); the scene is complete once those resolves
// cover the width from x = 0.
//
// Its texture is the frame's first full-size colour resolve that clears the colour. The title
// clears after every tile but the last, e.g. 0x0119E000 copy 00100340, 00100340, 00100040. A
// full-size copy that leaves the colour in eDRAM before that is taken in the middle of a tile,
// and the tile's scene goes on being drawn after it: in level 1's phone-call corridor each tile
// copies its picture to 0x00310000 (copy 00100040) twice before its scene resolve to
// 0x00CC4000 (--trace-draws there, DLSS Quality at 1728x720). Taken for the scene, the third
// tile's 0x00310000 copy ended the scene early: that tile's scene resolve then read the logical
// rectangle (1152-1728) of a target drawn at the render size (1152x480), i.e. pixels no draw
// had reached, and the right third of the screen turned white. A single resolve of the whole
// width (no tiling) is the scene's whether or not it clears.
void CommandProcessor::NoteSceneColourResolve(uint32_t base, int32_t left, int32_t right, bool clears_colour)
{
    if (m_scene_resolved)
        return;
    if (m_scene_colour_base == 0)
    {
        if (!clears_colour && (left > 0 || right < int32_t(RenderWidth())))
            return;
        m_scene_colour_base = base;
    }
    if (base != m_scene_colour_base || left > m_scene_colour_right)
        return;
    m_scene_colour_right = std::max(m_scene_colour_right, right);
    m_scene_resolved = m_scene_colour_right >= int32_t(RenderWidth());
}

bool CommandProcessor::JitterDraw(uint32_t prim) const
{
    return prim != 0x08 && SceneDraw();
}

bool CommandProcessor::SceneDraw() const
{
    return (m_jitter_on || m_upscaler != nullptr) && SceneCameraDraw();
}

bool CommandProcessor::SceneCameraDraw() const
{
    // PA_SC_WINDOW_SCISSOR_TL/BR y (bits 16-29), logical coordinates as in RenderDraw.
    const uint32_t top = (R(Reg::PA_SC_WINDOW_SCISSOR_TL) >> 16) & 0x3FFF, bottom = (R(Reg::PA_SC_WINDOW_SCISSOR_BR) >> 16) & 0x3FFF;
    if (m_scene_resolved || top != 0 || bottom < RenderHeight())
        return false;
    if (m_scene_camera < 0)
    {
        // The frame being drawn is the one the next swap ends; its camera is set on the game
        // thread before its objects are drawn, so it is known by the time they reach us.
        Video::SceneCamera camera;
        m_scene_camera = Video::GetSceneCamera(m_last_swap + 1, camera) ? 1 : 0;
        m_scene_near = m_scene_camera == 1 ? -camera.view_to_clip[11] : 0.0f;
    }
    return m_scene_camera == 1;
}

namespace
{
    uint64_t Mix(uint64_t h, uint64_t v)
    {
        h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
        return h * 0xFF51AFD7ED558CCDull;
    }
}

const uint32_t* CommandProcessor::NoteObjectDraw(const Geometry& g, const uint32_t* vs_constants)
{
    // The cached GPU buffers stand for the guest buffers they copy (one per guest address and
    // layout, kept across frames); CPU-built geometry has only its shape.
    uint64_t key = Mix(Mix(m_vs, m_ps), (uint64_t(g.count) << 32) | g.base_vertex);
    key = Mix(key, uint64_t(g.gpu) | uint64_t(g.indexed) << 1);
    for (const auto& s : g.gpu_streams)
        key = Mix(key, reinterpret_cast<uintptr_t>(s.buffer));
    key = Mix(key, reinterpret_cast<uintptr_t>(g.gpu_index));
    const uint32_t occurrence = m_draw_occurrences[key]++;
    key = Mix(key, occurrence);

    auto& data = m_draw_constant_data[m_draw_current];
    m_draw_constants[m_draw_current][key] = uint32_t(data.size());
    data.insert(data.end(), vs_constants, vs_constants + kKeptConstants);
    m_object_draws++;
    const auto& previous = m_draw_constants[m_draw_current ^ 1];
    const auto it = previous.find(key);
    if (it == previous.end())
        return nullptr;
    m_object_matched++;
    return m_draw_constant_data[m_draw_current ^ 1].data() + it->second;
}

const CommandProcessor::CompiledShader* CommandProcessor::GetMotionShader(bool pixel, const CompiledShader& original, uint64_t hash)
{
    auto [it, created] = m_motion_shaders.try_emplace(&original);
    CompiledShader& c = it->second;
    if (created)
    {
        std::string hlsl, error;
        if (!ObjectMotionShader::MakeVariant(original.translation.hlsl, pixel, hlsl, error))
            LOG_GPU(WARN, "Object motion: %s shader %016llX has no motion variant (%s); its draws get camera motion",
                    pixel ? "pixel" : "vertex", static_cast<unsigned long long>(hash), error.c_str());
        else if (!m_device->CompileShader(hlsl, pixel, c.bytecode, error))
            LOG_GPU(ERROR, "Object motion: %s shader %016llX's motion variant did not compile; its draws get camera motion:\n%s",
                    pixel ? "pixel" : "vertex", static_cast<unsigned long long>(hash), error.c_str());
        else
        {
            c.ok = true;
            c.translation = original.translation;
            c.translation.hlsl = std::move(hlsl);
        }
        if (!m_shader_dump_dir.empty() && c.ok)
        {
            char name[64];
            snprintf(name, sizeof(name), "%016llX_%s_motion.hlsl", static_cast<unsigned long long>(hash), pixel ? "ps" : "vs");
            std::ofstream(std::filesystem::path(m_shader_dump_dir) / name, std::ios::binary) << c.translation.hlsl;
        }
    }
    return c.ok ? &c : nullptr;
}

void CommandProcessor::CaptureDraw(const Geometry& g, const CompiledShader& vs, uint32_t prim, const uint32_t* vs_constants,
                                   const uint32_t* shared, bool alpha_test)
{
    if (m_capture_failed)
        return;
    if (!m_capture_started)
    {
        m_capture_started = true;
        m_captured.draws.clear();
        m_captured.vertex_count = 0;
        m_capture_keys.clear();
        m_capture_skipped = 0;
        m_capture_camera = Video::GetSceneCamera(m_last_swap + 1, m_captured.camera) &&
                           SceneBuffers::ClipToEyeRelativeWorld(m_captured.camera, m_captured.clip_to_world);
        if (m_capture_camera && m_capture_buffers[0] == nullptr)
        {
            m_capture_buffers[0] = m_device->CreateStreamOutputBuffer(kCaptureBytes, "ray tracing geometry capture 0");
            m_capture_buffers[1] = m_device->CreateStreamOutputBuffer(kCaptureBytes, "ray tracing geometry capture 1");
            if (m_capture_buffers[0] == nullptr || m_capture_buffers[1] == nullptr)
            {
                LOG_GPU(WARN, "Scene capture: no stream-output buffer (no ray tracing on this device): nothing is captured");
                m_capture_failed = true;
                return;
            }
        }
    }
    if (!m_capture_camera)
        return;
    // Triangles stream output writes: lists as they are, strips as one triangle per vertex
    // after the second (no strip cuts: the renderer has no primitive reset).
    const uint32_t vertices = prim == 0x04 ? g.count - g.count % 3 : g.count >= 3 ? (g.count - 2) * 3 : 0;
    if (vertices == 0)
        return;
    // Once per frame for the same geometry and placement.
    uint64_t key = Mix(m_vs, (uint64_t(g.count) << 32) | g.base_vertex);
    key = Mix(key, uint64_t(g.indexed) | uint64_t(prim) << 1);
    for (const auto& s : g.gpu_streams)
        key = Mix(key, reinterpret_cast<uintptr_t>(s.buffer));
    key = Mix(key, reinterpret_cast<uintptr_t>(g.gpu_index));
    const uint64_t identity = key; // without the constants (the camera is in them)
    key = Mix(key, XXH3_64bits(vs_constants, kKeptConstants * 4));
    if (!m_capture_keys.try_emplace(key, uint32_t(m_captured.draws.size())).second)
        return;
    if (uint64_t(m_captured.vertex_count + vertices) * Rhi::kCapturedVertexBytes > kCaptureBytes)
    {
        m_capture_skipped++;
        return;
    }

    auto [shader_it, created] = m_capture_shaders.try_emplace(&vs);
    CompiledShader& cvs = shader_it->second;
    if (created)
    {
        std::string hlsl, error;
        if (!ObjectMotionShader::MakeCaptureVariant(vs.translation.hlsl, hlsl, error))
            LOG_GPU(WARN, "Scene capture: vertex shader %016llX has no capture variant (%s); its draws are not captured",
                    static_cast<unsigned long long>(m_vs), error.c_str());
        else if (!m_device->CompileShader(hlsl, false, cvs.bytecode, error))
            LOG_GPU(ERROR, "Scene capture: vertex shader %016llX's capture variant did not compile; its draws are not captured:\n%s",
                    static_cast<unsigned long long>(m_vs), error.c_str());
        else
            cvs.ok = true;
    }
    if (!cvs.ok)
        return;
    Rhi::PipelineDesc desc;
    desc.vertex_shader = &cvs.bytecode;
    desc.elements = g.desc.elements;
    desc.topology = g.desc.topology;
    desc.stream_output = true;
    std::string pkey;
    Append(pkey, desc.vertex_shader);
    for (const auto& e : desc.elements)
        Append(pkey, e);
    Append(pkey, desc.topology);
    auto [pipeline_it, made] = m_capture_pipelines.try_emplace(pkey);
    if (made)
    {
        const auto t0 = std::chrono::steady_clock::now();
        pipeline_it->second = m_device->CreatePipeline(desc);
        m_work_frame.pipeline_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        m_work_frame.pipelines++;
    }
    if (pipeline_it->second == nullptr)
        return;

    Rhi::ScopedMarker marker(*m_device, "Scene capture");
    // The viewport epilogue as the identity (c18 scale 1, c19 offset 0) and no half-pixel
    // offset (c16.zw): the variant sees the guest's own clip position.
    uint32_t constants[80];
    memcpy(constants, shared, sizeof(constants));
    const float one = 1.0f, zero = 0.0f;
    for (uint32_t i = 0; i < 3; i++)
        memcpy(&constants[72 + i], &one, 4);
    memcpy(&constants[75], &zero, 4);
    for (uint32_t i = 76; i < 80; i++)
        memcpy(&constants[i], &zero, 4);
    memcpy(&constants[66], &zero, 4);
    memcpy(&constants[67], &zero, 4);
    m_device->SetStreamOutput(m_capture_buffers[m_capture_index].get(), m_captured.draws.empty());
    m_device->SetPipeline(*pipeline_it->second);
    m_device->SetConstants(Rhi::ConstantBlock::Vertex, vs_constants, kKeptConstants * 4);
    m_device->SetConstants(Rhi::ConstantBlock::Shared, constants, sizeof(constants));
    m_device->SetConstants(Rhi::ConstantBlock::Previous, m_captured.clip_to_world, sizeof(m_captured.clip_to_world));
    for (uint32_t s = 0; s < g.gpu_streams.size(); s++)
        m_device->SetVertexBuffer(s, *g.gpu_streams[s].buffer, 0, g.gpu_streams[s].buffer->Size(), g.gpu_streams[s].stride);
    if (g.gpu_index != nullptr)
        m_device->SetIndexBuffer(*g.gpu_index, 0, g.gpu_index->Size(), g.gpu_index32);
    if (g.indexed)
        m_device->DrawIndexed(g.count, int32_t(g.base_vertex));
    else
        m_device->Draw(g.count, g.base_vertex);
    m_device->SetStreamOutput(nullptr, false);
    CapturedDraw d;
    d.first_vertex = m_captured.vertex_count;
    d.vertex_count = vertices;
    d.vs = m_vs;
    d.ps = m_ps;
    d.identity = identity;
    d.alpha_test = alpha_test;
    // shared: bindless indices for s0-s15 by kind (c0-c3 2D, c4-c7 3D, c8-c11 cube), then the
    // samplers (c12-c15). A 2D texture at fetch constant 0 has a 2D index other than 0 (the
    // default black texture).
    d.texture = shared[0];
    d.sampler = shared[48];
    d.has_texture = d.texture != 0;
    if (const auto m = m_texture_materials.find(d.texture); d.has_texture && m != m_texture_materials.end())
    {
        d.roughness = m->second.roughness;
        d.metallic = m->second.metallic;
        std::memcpy(d.emissive, m->second.emissive, sizeof(d.emissive));
    }
    m_captured.draws.push_back(d);
    m_captured.vertex_count += vertices;
}

void CommandProcessor::EndCaptureFrame(uint64_t swap_index)
{
    const bool had = m_capture_started && m_capture_camera && !m_captured.draws.empty();
    m_capture_started = false;
    if (m_observer == nullptr || !had)
        return;
    m_captured.frame = swap_index;
    m_captured.positions = m_capture_buffers[m_capture_index].get();
    m_capture_index ^= 1; // the next frame captures into the other buffer
    m_captured.width = RenderWidth();
    m_captured.height = RenderHeight();
    m_captured.frame_texture = m_front;
    Video::GetSceneLights(swap_index, m_captured.lights);
    if ((m_capture_frames++ % 600) == 0)
        LOG_GPU(INFO, "Scene capture: frame %llu, %zu draws, %u triangles, %zu lights%s",
                static_cast<unsigned long long>(swap_index), m_captured.draws.size(), m_captured.vertex_count / 3,
                m_captured.lights.size(),
                m_capture_skipped != 0 ? (", " + std::to_string(m_capture_skipped) + " left out (buffer full)").c_str() : "");
    if (Rhi::Texture* view = m_observer->OnSceneCaptured(m_captured))
        m_present = view;
}

void CommandProcessor::EndObjectFrame()
{
    if (!m_object_motion)
        return;
    if (m_object_draws != 0 && (m_object_frames++ % 600) == 0)
        LOG_GPU(INFO, "Object motion: frame %llu, %u scene draws with motion, %u (%.0f%%) matched to the previous frame",
                static_cast<unsigned long long>(m_last_swap + 1), m_object_draws, m_object_matched,
                100.0 * double(m_object_matched) / double(m_object_draws));
    // A frame without scene draws (menus, loading) breaks the chain: nothing to match next.
    m_draw_current ^= 1;
    m_draw_constants[m_draw_current].clear();
    m_draw_constant_data[m_draw_current].clear();
    if (m_object_draws == 0)
    {
        m_draw_constants[m_draw_current ^ 1].clear();
        m_draw_constant_data[m_draw_current ^ 1].clear();
    }
    m_draw_occurrences.clear();
    m_object_draws = m_object_matched = 0;
}

bool CommandProcessor::ScaledDraw()
{
    if (!m_scaled || m_scene_resolved)
        return false;
    const uint32_t surface = R(Reg::RB_SURFACE_INFO);
    if (SceneDraw())
    {
        if (!m_scaled_drawn)
            m_scaled_surface = surface;
        m_scaled_drawn = true;
        return true;
    }
    if (m_scaled_drawn && surface == m_scaled_surface)
    {
        if (m_partial_scene_draws++ < 3)
        {
            const uint32_t tl = R(Reg::PA_SC_WINDOW_SCISSOR_TL), br = R(Reg::PA_SC_WINDOW_SCISSOR_BR);
            LOG_GPU(INFO, "Upscaler: frame %llu draw %u, scissor (%u,%u)-(%u,%u), is drawn at the render resolution with the scene",
                    static_cast<unsigned long long>(m_last_swap + 1), m_draw_in_frame, tl & 0x3FFF, (tl >> 16) & 0x3FFF, br & 0x3FFF,
                    (br >> 16) & 0x3FFF);
        }
        return true;
    }
    return false;
}

Rhi::Rect CommandProcessor::ScaleRect(const Rhi::Rect& r) const
{
    const float sx = float(m_render_size[0]) / float(RenderWidth()), sy = float(m_render_size[1]) / float(RenderHeight());
    return {int32_t(std::lround(float(r.left) * sx)), int32_t(std::lround(float(r.top) * sy)), int32_t(std::lround(float(r.right) * sx)),
            int32_t(std::lround(float(r.bottom) * sy))};
}

void CommandProcessor::UpdateUpscaler()
{
    if (m_device == nullptr)
        return;
    const auto setting = Port::Config::Get().upscaler;
    const auto mode = Port::Config::Get().upscaler_mode;
    // DLSS Ray Reconstruction denoises the ray-traced GI (ReSTIR's) in place of NRD.
    const bool rr = setting == Port::Config::Upscaler::Dlss && Port::Config::Get().rt_ray_reconstruction && m_rt_gi &&
                    m_observer != nullptr && (Port::Config::Get().rt_restir || Port::Config::Get().rt_path_tracing);
    const int key = int(setting) | int(mode) << 4 | int(rr) << 8;
    const uint32_t w = RenderWidth(), h = RenderHeight();
    if (key == m_upscaler_setting && w == m_upscaler_size[0] && h == m_upscaler_size[1])
        return;
    m_upscaler_setting = key;
    m_upscaler_size[0] = w, m_upscaler_size[1] = h;
    m_upscaler.reset();
    m_upscaler_reset = true;
    m_scaled = false;
    m_render_size[0] = w, m_render_size[1] = h;
    m_jitter_phases = 8;
    if (setting == Port::Config::Upscaler::Off)
    {
        LOG_GPU(INFO, "Upscaler: off");
        return;
    }
    Rhi::UpscalerDesc desc;
    desc.kind = setting == Port::Config::Upscaler::Xess   ? Rhi::UpscalerKind::Xess
                : setting == Port::Config::Upscaler::Dlss ? Rhi::UpscalerKind::Dlss
                                                           : Rhi::UpscalerKind::Fsr;
    // Port::Config::UpscalerMode is in Rhi::UpscalerQuality's order.
    static constexpr Rhi::UpscalerQuality kModes[] = {Rhi::UpscalerQuality::Native, Rhi::UpscalerQuality::Quality,
                                                      Rhi::UpscalerQuality::Balanced, Rhi::UpscalerQuality::Performance,
                                                      Rhi::UpscalerQuality::UltraPerformance};
    static constexpr const char* kModeNames[] = {"native", "Quality", "Balanced", "Performance", "Ultra Performance"};
    const size_t m = std::min(size_t(mode), std::size(kModes) - 1);
    desc.quality = kModes[m];
    const float ratio = Rhi::UpscaleRatio(desc.quality);
    desc.display_width = w;
    desc.display_height = h;
    desc.render_width = std::max(1u, uint32_t(std::lround(float(w) / ratio)));
    desc.render_height = std::max(1u, uint32_t(std::lround(float(h) / ratio)));
    desc.ray_reconstruction = rr;
    m_upscaler = m_device->CreateUpscaler(desc);
    if (m_upscaler == nullptr)
    {
        LOG_GPU(WARN, "Upscaler: not available, the scene is drawn without it");
        return;
    }
    uint32_t rw = 0, rh = 0;
    m_upscaler->RenderSize(rw, rh);
    if (rw == 0 || rh == 0 || rw > w || rh > h)
    {
        LOG_GPU(ERROR, "Upscaler: %s asks for a render size of %ux%u for %ux%u, not used", m_upscaler->Name().c_str(), rw, rh, w, h);
        m_upscaler.reset();
        return;
    }
    m_render_size[0] = rw, m_render_size[1] = rh;
    m_mode_render_size[0] = rw, m_mode_render_size[1] = rh;
    m_upscaler->MinRenderSize(m_min_render_size[0], m_min_render_size[1]);
    m_drs_scale = 1.0f;
    m_drs_gpu_ms = 0.0f;
    m_drs_frames = 0;
    m_drs_target = -1.0f;
    m_scaled = rw != w || rh != h;
    // As FSR and DLSS advise: 8 phases at native resolution, 8 x ratio^2 below it, so the
    // jitter covers each display pixel.
    const float r = float(w) / float(rw);
    m_jitter_phases = std::max(8u, uint32_t(std::ceil(8.0f * r * r - 0.01f)));
    if (m_scaled)
        LOG_GPU(INFO, "Upscaler: %s, %s mode: the scene at %ux%u, upscaled to %ux%u (%u jitter phases)", m_upscaler->Name().c_str(),
                kModeNames[m], rw, rh, w, h, m_jitter_phases);
    else
        LOG_GPU(INFO, "Upscaler: %s at %ux%u (native anti-aliasing)", m_upscaler->Name().c_str(), w, h);
}

// Render size for a scale of the mode's size (dynamic resolution), at least the upscaler's
// smallest; between frames.
void CommandProcessor::SetRenderScale(float scale)
{
    m_drs_scale = scale;
    const uint32_t w = RenderWidth(), h = RenderHeight();
    for (int i = 0; i < 2; i++)
        m_render_size[i] = std::clamp(uint32_t(std::lround(float(m_mode_render_size[i]) * scale)), std::max(1u, m_min_render_size[i]),
                                      m_mode_render_size[i]);
    m_scaled = m_render_size[0] != w || m_render_size[1] != h;
    const float r = float(w) / float(m_render_size[0]);
    m_jitter_phases = std::max(8u, uint32_t(std::ceil(8.0f * r * r - 0.01f)));
}

// At each swap, after UpdateUpscaler. Only scene frames (with the camera, so upscaled) are
// measured and changed; menus keep the size the last scene had.
void CommandProcessor::UpdateDynamicResolution()
{
    if (m_upscaler == nullptr || m_mode_render_size[0] == 0)
        return;
    const float fps = Port::Config::Get().dynamic_res_fps;
    const float min_scale = std::max(float(m_min_render_size[0]) / float(m_mode_render_size[0]),
                                     float(m_min_render_size[1]) / float(m_mode_render_size[1]));
    if (fps != m_drs_target)
    {
        m_drs_target = fps;
        if (fps <= 0.0f)
            LOG_GPU(INFO, "Dynamic resolution: off");
        else if (min_scale >= 1.0f)
            LOG_GPU(INFO, "Dynamic resolution: %g fps target, but %s takes only %ux%u in this mode; the size stays", double(fps),
                    m_upscaler->Name().c_str(), m_mode_render_size[0], m_mode_render_size[1]);
        else
            LOG_GPU(INFO, "Dynamic resolution: %g fps target, render size from %ux%u down to %ux%u", double(fps), m_mode_render_size[0],
                    m_mode_render_size[1], std::max(m_min_render_size[0], uint32_t(std::lround(float(m_mode_render_size[0]) * min_scale))),
                    std::max(m_min_render_size[1], uint32_t(std::lround(float(m_mode_render_size[1]) * min_scale))));
    }
    if (fps <= 0.0f || min_scale >= 1.0f)
    {
        if (m_drs_scale != 1.0f)
            SetRenderScale(1.0f);
        return;
    }
    const float gpu = m_device->GpuFrameMs();
    if (!m_jittered || gpu <= 0.0f)
        return;
    m_drs_gpu_ms = m_drs_gpu_ms <= 0.0f ? gpu : m_drs_gpu_ms * 0.9f + gpu * 0.1f;
    if (++m_drs_frames < kDrsInterval)
        return;
    // GPU time taken as proportional to the pixels drawn (scale squared), which overstates the
    // gain (post-processing and the HUD stay at full size), so it is approached step by step:
    // down while over the budget, up only while the estimate for the larger size stays under
    // 85% of it (no flapping between two sizes).
    const float budget = 0.9f * 1000.0f / fps;
    const float wanted = m_drs_scale * std::sqrt(budget / m_drs_gpu_ms);
    float scale = std::clamp(std::floor(wanted / kDrsStep + 1e-3f) * kDrsStep, min_scale, 1.0f);
    if (std::fabs(scale - m_drs_scale) < 0.5f * kDrsStep)
        return;
    if (scale > m_drs_scale)
    {
        scale = std::min(1.0f, m_drs_scale + kDrsStep);
        if (m_drs_gpu_ms * (scale * scale) / (m_drs_scale * m_drs_scale) > 0.85f * budget)
            return;
    }
    const uint32_t old_w = m_render_size[0], old_h = m_render_size[1];
    SetRenderScale(scale);
    m_drs_frames = 0;
    if (m_drs_changes++ < 20 || m_drs_changes % 100 == 0)
        LOG_GPU(INFO, "Dynamic resolution: %ux%u -> %ux%u (GPU %.2f ms, budget %.2f ms for %g fps; change %u)", old_w, old_h,
                m_render_size[0], m_render_size[1], double(m_drs_gpu_ms), double(budget), double(fps), m_drs_changes);
}

// The scene texture is complete (its last tile resolved): export the scene buffers for this
// frame and upscale into the scene texture. Frames without a camera (menus) are left alone.
namespace
{
    // Depth of field: a 48-tap disc gather. Each pixel's blur radius is the strength (pixels
    // at 1080 lines, the blur at infinity) times |1 - focus / depth|, capped at twice that; a
    // tap counts where its own blur reaches this pixel, so a sharp subject does not smear onto
    // the background behind it.
    constexpr char kDepthOfFieldShader[] = R"HLSL(
cbuffer Constants : register(b0)
{
    uint4 g_Info;   // x: scene texture index, y: linear depth texture index, zw: scene size
    uint4 g_Depth;  // xy: linear depth size
    float4 g_Blur;  // x: strength in pixels, y: largest radius in pixels
};
Texture2D<float4> g_Textures[] : register(t0, space10);
RWTexture2D<float4> g_Output : register(u0);

float Depth(float2 p) // scene pixel to linear depth (world units)
{
    const int2 q = clamp(int2(p * float2(g_Depth.xy) / float2(g_Info.zw)), int2(0, 0), int2(g_Depth.xy) - 1);
    const float d = g_Textures[g_Info.y].Load(int3(q, 0)).r;
    return d > 0.0 ? min(d, 1e6) : 1e6;
}
float Radius(float depth, float focus)
{
    return min(g_Blur.x * abs(1.0 - focus / depth), g_Blur.y);
}
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= g_Info.zw))
        return;
    const float2 centre = float2(g_Info.zw) * 0.5;
    float focus = 1e6;
    for (int y = -2; y <= 2; y++) // the nearest depth around the screen centre
        for (int x = -2; x <= 2; x++)
            focus = min(focus, Depth(centre + float2(x, y) * 4.0));
    const float2 p = float2(id.xy) + 0.5;
    const float r = Radius(Depth(p), focus);
    float4 sum = float4(g_Textures[g_Info.x].Load(int3(id.xy, 0)).rgb, 1.0);
    if (r >= 0.5)
    {
        const float golden = 2.39996323;
        for (int i = 1; i < 48; i++)
        {
            const float d = r * sqrt(float(i) / 47.0);
            const float a = float(i) * golden;
            const float2 s = p + d * float2(cos(a), sin(a));
            const int2 q = clamp(int2(s), int2(0, 0), int2(g_Info.zw) - 1);
            const float w = saturate(Radius(Depth(s), focus) - d + 1.0);
            sum += float4(g_Textures[g_Info.x].Load(int3(q, 0)).rgb * w, w);
        }
    }
    g_Output[id.xy] = float4(sum.rgb / sum.w, 1.0);
}
)HLSL";
}

void CommandProcessor::PhotoDepthOfField(Rhi::Texture& scene)
{
    float strength = 0;
    if (!Port::Photo::DepthOfField(strength) || m_dof_failed)
        return;
    // This frame's linear depth (exported once a frame; the upscaler may have done it already).
    m_scene.Export(m_last_swap + 1, m_jittered ? m_jitter : nullptr);
    Rhi::Texture* depth = m_scene.LinearDepth();
    if (m_scene.Exported() != m_last_swap + 1 || depth == nullptr)
    {
        LogOnce("Photo Mode: no depth for this frame; depth of field skipped");
        return;
    }
    const uint32_t w = scene.Width(), h = scene.Height();
    if (m_dof_pipeline == nullptr)
    {
        std::string error;
        m_dof_pipeline = m_device->CreateComputePipeline(kDepthOfFieldShader, "Photo Mode: depth of field", error);
        if (m_dof_pipeline == nullptr)
        {
            LOG_GPU(ERROR, "Photo Mode: the depth of field shader did not build:\n%s", error.c_str());
            m_dof_failed = true;
            return;
        }
    }
    if (m_dof_source == nullptr || m_dof_source->Width() != w || m_dof_source->Height() != h || m_dof_source->GetFormat() != scene.GetFormat())
    {
        Rhi::TextureDesc td;
        td.width = w;
        td.height = h;
        td.format = scene.GetFormat();
        td.name = "Photo Mode depth of field source";
        m_dof_source = m_device->CreateTexture(td);
        td.unordered_access = true;
        td.name = "Photo Mode depth of field output";
        m_dof_output = m_device->CreateTexture(td);
        if (m_dof_source == nullptr || m_dof_output == nullptr)
        {
            LOG_GPU(ERROR, "Photo Mode: depth of field textures could not be created");
            m_dof_source.reset(), m_dof_output.reset();
            m_dof_failed = true;
            return;
        }
    }
    Rhi::ScopedMarker marker(*m_device, "Photo Mode: depth of field");
    m_device->CopyTexture(*m_dof_source, 0, 0, scene, 0, 0, w, h);
    struct
    {
        uint32_t info[4];
        uint32_t depth[4];
        float blur[4];
    } c{};
    c.info[0] = m_device->TextureIndex(*m_dof_source, Rhi::Swizzle{});
    c.info[1] = m_device->TextureIndex(*depth, Rhi::Swizzle{});
    c.info[2] = w, c.info[3] = h;
    c.depth[0] = depth->Width(), c.depth[1] = depth->Height();
    c.blur[0] = strength * float(h) / 1080.0f;
    c.blur[1] = 2.0f * c.blur[0];
    Rhi::ComputeBindings bind;
    bind.constants = &c;
    bind.constants_size = sizeof(c);
    bind.output = m_dof_output.get();
    m_device->Dispatch(*m_dof_pipeline, bind, (w + 7) / 8, (h + 7) / 8, 1);
    m_device->CopyTexture(scene, 0, 0, *m_dof_output, 0, 0, w, h);
}

bool CommandProcessor::UpscaleScene(Rhi::Texture& scene, Rhi::Texture& input)
{
    if (!m_jittered || !m_scene.Export(m_last_swap + 1, m_jitter))
        return false;
    if (Rhi::Texture* depth = m_scene.DeviceDepth(); depth == nullptr || depth->Width() != input.Width() || depth->Height() != input.Height())
    {
        LogOnce("Upscaler: the scene depth is not at the scene's render size; frame not upscaled");
        return false;
    }
    if (m_upscaled == nullptr || m_upscaled->Width() != scene.Width() || m_upscaled->Height() != scene.Height() ||
        m_upscaled->GetFormat() != scene.GetFormat())
    {
        Rhi::TextureDesc td;
        td.width = scene.Width();
        td.height = scene.Height();
        td.format = scene.GetFormat();
        td.unordered_access = true;
        td.name = "upscaled scene";
        m_upscaled = m_device->CreateTexture(td);
        m_upscaler_reset = true;
        if (m_upscaled == nullptr)
            return false;
    }
    const auto now = std::chrono::steady_clock::now();
    Rhi::UpscaleParams p;
    p.colour = &input;
    p.depth = m_scene.DeviceDepth();
    p.motion = m_scene.MotionVectors();
    p.output = m_upscaled.get();
    p.render_width = input.Width();
    p.render_height = input.Height();
    p.jitter[0] = m_jitter[0];
    p.jitter[1] = m_jitter[1];
    p.frame_ms = m_upscaled_frames == 0 ? 16.7f : std::chrono::duration<float, std::milli>(now - m_last_upscale).count();
    p.near_plane = m_scene.NearPlane();
    p.fov_y = m_scene.FovY();
    p.reset = m_upscaler_reset || !m_scene.HasHistory();
    p.camera = &m_scene.Camera();
    p.frame = m_last_swap + 1;
    if (m_upscaler->RayReconstruction())
    {
        RayReconstructionGuides guides;
        if (m_observer == nullptr || !m_observer->GetRayReconstructionGuides(input.Width(), input.Height(), guides))
        {
            LogOnce("Upscaler: DLSS Ray Reconstruction has no guides for this frame (no ray-traced GI drawn); frame not upscaled");
            return false;
        }
        p.diffuse_albedo = guides.diffuse_albedo;
        p.specular_albedo = guides.specular_albedo;
        p.normal_roughness = guides.normal_roughness;
        p.specular_hit_distance = guides.specular_hit_distance;
    }
    m_last_upscale = now;
    if (!m_upscaler->Dispatch(p))
        return false;
    m_device->CopyTexture(scene, 0, 0, *m_upscaled, 0, 0, scene.Width(), scene.Height());
    m_upscaler_reset = false;
    if (m_upscaled_frames++ == 0)
        LOG_GPU(INFO, "Upscaler: first upscaled frame (VdSwap #%llu)", static_cast<unsigned long long>(m_last_swap + 1));
    return true;
}

// Depth resolve: the eDRAM depth-stencil word (24-bit unorm depth in bits 8-31, stencil in
// bits 0-7, see ClearAfterResolve) written to an 8_8_8_8 texture with red in bits 0-7, by a
// pass over the rectangle reading the logical depth target. The stencil byte is written as 0.
void CommandProcessor::PackDepth(Rhi::Texture& target, const Rhi::Rect& rect, float scale_x, float scale_y)
{
    if (m_depth_pack == nullptr && !m_depth_pack_failed)
    {
        static const char kVertex[] = R"HLSL(
float4 main(uint id : SV_VertexID) : SV_Position
{
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}
)HLSL";
        static const char kPixel[] = R"HLSL(
cbuffer SharedConstants : register(b2, space4) { uint g_Depth; float2 g_Scale; };
Texture2D<float4> g_Textures[] : register(t0, space0);
float4 main(float4 pos : SV_Position) : SV_Target
{
    // g_Scale: depth pixels per target pixel (below 1 for a scene drawn at a lower resolution).
    uint d24 = uint(round(saturate(g_Textures[g_Depth].Load(int3(pos.xy * g_Scale, 0)).r) * 16777215.0));
    return float4(0, d24 & 0xFF, (d24 >> 8) & 0xFF, d24 >> 16) / 255.0;
}
)HLSL";
        std::vector<uint8_t> vs, ps;
        std::string error;
        Rhi::PipelineDesc desc;
        desc.vertex_shader = &vs;
        desc.pixel_shader = &ps;
        if (m_device->CompileShader(kVertex, false, vs, error) && m_device->CompileShader(kPixel, true, ps, error))
            m_depth_pack = m_device->CreatePipeline(desc);
        else
            LOG_GPU(ERROR, "Depth resolve shader compilation failed:\n%s", error.c_str());
        m_depth_pack_failed = m_depth_pack == nullptr;
    }
    if (m_depth_pack == nullptr)
        return; // logged above
    LogOnce("Depth resolves write the stencil byte as 0");
    uint32_t shared[4] = {m_device->TextureIndex(*m_depth, Rhi::Swizzle{}), 0, 0, 0};
    memcpy(&shared[1], &scale_x, 4);
    memcpy(&shared[2], &scale_y, 4);
    m_device->SetRenderTarget(target, nullptr);
    m_device->SetViewport(0.0f, 0.0f, float(target.Width()), float(target.Height()));
    m_device->SetScissor(rect.left, rect.top, std::min(rect.right, int32_t(target.Width())), std::min(rect.bottom, int32_t(target.Height())));
    m_device->SetPipeline(*m_depth_pack);
    m_device->SetConstants(Rhi::ConstantBlock::Vertex, shared, sizeof(shared));
    m_device->SetConstants(Rhi::ConstantBlock::Pixel, shared, sizeof(shared));
    m_device->SetConstants(Rhi::ConstantBlock::Shared, shared, sizeof(shared));
    m_device->Draw(3);
}

// Bilinear stretch by a pass over target_rect: target pixel centre t maps to source position
// (t - target origin) * (source size / target size) + source origin, its four texels read with
// Load (no sampler) and clamped to source_rect.
void CommandProcessor::Stretch(Rhi::Texture& target, const Rhi::Rect& target_rect, Rhi::Texture& source, const Rhi::Rect& source_rect)
{
    if (target_rect.right <= target_rect.left || target_rect.bottom <= target_rect.top || source_rect.right <= source_rect.left ||
        source_rect.bottom <= source_rect.top)
        return; // VERIFIED_NOOP: an empty rectangle copies nothing.
    if (m_stretch == nullptr && !m_stretch_failed)
    {
        static const char kVertex[] = R"HLSL(
float4 main(uint id : SV_VertexID) : SV_Position
{
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}
)HLSL";
        static const char kPixel[] = R"HLSL(
cbuffer StretchConstants : register(b1, space4)
{
    float4 g_Map;   // source position = target position * xy + zw
    float4 g_Clamp; // source texel centres: left, top, right, bottom
};
cbuffer SharedConstants : register(b2, space4) { uint g_Source; };
Texture2D<float4> g_Textures[] : register(t0, space0);
float4 main(float4 pos : SV_Position) : SV_Target
{
    float2 p = clamp(pos.xy * g_Map.xy + g_Map.zw - 0.5, g_Clamp.xy, g_Clamp.zw);
    int2 i = int2(floor(p));
    float2 f = p - float2(i);
    int2 j = min(i + 1, int2(g_Clamp.zw));
    Texture2D<float4> t = g_Textures[g_Source];
    float4 a = lerp(t.Load(int3(i, 0)), t.Load(int3(j.x, i.y, 0)), f.x);
    float4 b = lerp(t.Load(int3(i.x, j.y, 0)), t.Load(int3(j, 0)), f.x);
    return lerp(a, b, f.y);
}
)HLSL";
        std::vector<uint8_t> vs, ps;
        std::string error;
        Rhi::PipelineDesc desc;
        desc.vertex_shader = &vs;
        desc.pixel_shader = &ps;
        if (m_device->CompileShader(kVertex, false, vs, error) && m_device->CompileShader(kPixel, true, ps, error))
            m_stretch = m_device->CreatePipeline(desc);
        else
            LOG_GPU(ERROR, "Stretch shader compilation failed:\n%s", error.c_str());
        m_stretch_failed = m_stretch == nullptr;
    }
    if (m_stretch == nullptr)
        return; // logged above
    const float sx = float(source_rect.right - source_rect.left) / float(target_rect.right - target_rect.left);
    const float sy = float(source_rect.bottom - source_rect.top) / float(target_rect.bottom - target_rect.top);
    const float constants[8] = {sx, sy, float(source_rect.left) - float(target_rect.left) * sx, float(source_rect.top) - float(target_rect.top) * sy,
                                float(source_rect.left), float(source_rect.top), float(source_rect.right - 1), float(source_rect.bottom - 1)};
    const uint32_t shared[4] = {m_device->TextureIndex(source, Rhi::Swizzle{}), 0, 0, 0};
    Rhi::ScopedMarker marker(*m_device, "Stretch to the logical size");
    m_device->SetRenderTarget(target, nullptr);
    m_device->SetViewport(0.0f, 0.0f, float(target.Width()), float(target.Height()));
    m_device->SetScissor(target_rect.left, target_rect.top, std::min(target_rect.right, int32_t(target.Width())),
                         std::min(target_rect.bottom, int32_t(target.Height())));
    m_device->SetPipeline(*m_stretch);
    m_device->SetConstants(Rhi::ConstantBlock::Vertex, constants, sizeof(constants));
    m_device->SetConstants(Rhi::ConstantBlock::Pixel, constants, sizeof(constants));
    m_device->SetConstants(Rhi::ConstantBlock::Shared, shared, sizeof(shared));
    m_device->Draw(3);
}

// RB_COPY_CONTROL color_clear_enable (bit 8) / depth_clear_enable (bit 9): after the copy the
// resolved eDRAM rectangle is filled with RB_COLOR_CLEAR / RB_DEPTH_CLEAR. Both hold the raw
// 32-bit eDRAM value: for 8_8_8_8 colour, red in bits 0-7; for depth, depth in bits 8-31 and
// stencil in bits 0-7, the depth being 24-bit unorm (RB_DEPTH_INFO bit 16 = 0) or 20e4 float
// (bit 16 = 1). Packing as in Xenia's render target transfer shaders
// (d3d12_render_target_cache.cc).
void CommandProcessor::ClearAfterResolve(uint32_t copy_control, const Rhi::Rect& rect)
{
    using namespace Reg;
    if ((copy_control & 0x100) != 0)
    {
        const uint32_t v = R(RB_COLOR_CLEAR);
        if (const uint32_t format = (R(RB_COLOR_INFO) >> 16) & 0xF; format > 1)
            LogOnce("Colour clear 0x%08X for render target format %u treated as 8_8_8_8", v, format);
        const float rgba[4] = {float(v & 0xFF) / 255.0f, float((v >> 8) & 0xFF) / 255.0f, float((v >> 16) & 0xFF) / 255.0f,
                               float(v >> 24) / 255.0f};
        m_device->ClearTexture(*m_rt, rgba, &rect);
    }
    if ((copy_control & 0x300) != 0 && m_object_motion_rt != nullptr)
    {
        const float none[4] = {0, 0, 0, 0};
        m_device->ClearTexture(*m_object_motion_rt, none, &rect);
    }
    if ((copy_control & 0x200) != 0)
    {
        const uint32_t v = R(RB_DEPTH_CLEAR), d24 = v >> 8;
        float depth;
        if ((R(RB_DEPTH_INFO) >> 16) & 1)
        {
            // 20e4: 4-bit exponent (bias 15), 20-bit mantissa; exponent 0 is denormal.
            const uint32_t e = d24 >> 20, m = d24 & 0xFFFFF;
            depth = e == 0 ? std::ldexp(float(m), -34) : std::ldexp(1.0f + float(m) / 1048576.0f, int(e) - 15);
        }
        else
            depth = float(d24) / 16777215.0f;
        m_device->ClearDepth(*m_depth, std::min(depth, 1.0f), uint8_t(v & 0xFF), &rect);
    }
}

bool CommandProcessor::EnsureTargets()
{
    if (m_rt != nullptr)
        return true;
    Rhi::TextureDesc td;
    td.width = RenderWidth();
    td.height = RenderHeight();
    td.format = Rhi::Format::R8G8B8A8_UNORM;
    td.render_target = true;
    td.name = "eDRAM colour (logical)"; // the title clears it to 0 (RB_COLOR_CLEAR), the optimized value
    auto rt = m_device->CreateTexture(td);
    td.format = Rhi::Format::D32_FLOAT_S8;
    td.render_target = false;
    td.depth_stencil = true;
    td.name = "eDRAM depth (logical)";
    m_depth = m_device->CreateTexture(td);
    if (rt == nullptr || m_depth == nullptr)
        return false;
    m_rt = std::move(rt);
    // Zero, as the title's own clears after each resolve (eDRAM starts undefined on the console).
    const float zero[4] = {0, 0, 0, 0};
    m_device->ClearTexture(*m_rt, zero);
    if (m_object_motion && !m_object_motion_failed)
    {
        td.format = Rhi::Format::R16G16B16A16_FLOAT;
        td.render_target = true;
        td.depth_stencil = false;
        td.name = "object motion (logical)";
        m_object_motion_rt = m_device->CreateTexture(td);
        if (m_object_motion_rt == nullptr)
        {
            m_object_motion_failed = true;
            LOG_GPU(ERROR, "Object motion: the %ux%u motion target could not be created; camera motion only", td.width, td.height);
        }
        else
        {
            const float none[4] = {0, 0, 0, 0};
            m_device->ClearTexture(*m_object_motion_rt, none);
        }
    }
    m_device->ClearDepth(*m_depth, 1.0f, 0);
    return true;
}

// Ray-traced shadows (scene_capture.h, TraceQuery; docs/phase5-rt.md "Milestone 3"). Each light
// of the game that casts shadows is drawn as a group, all in the light's screen rectangle:
//   1. a quad with colour writes off, no depth test and stencil ALWAYS / REPLACE: the
//      rectangle's stencil becomes the reference value (RB_DEPTHCONTROL 0x00008701);
//   2. the shadow volumes: colour writes off, two-sided stencil (backface_enable) that
//      changes the stencil where a pixel is in shadow (0xE07C0793, 0x1871C793);
//   3. the light's draws, additive, where the stencil equals the reference (0x00700223).
// The volumes of world geometry carry the light's world position in vertex constant 4 (c0
// of the light's draws of world geometry), bit for bit the position in its parameter block
// (patches/scene_lights.cpp), which identifies the light. At the group's first volume, if its
// light is known, the volumes are replaced: the observer traces the rectangle's pixels toward
// the light and this writes reference + 1 to the stencil of those it does not reach. A group
// whose light is not found keeps the game's volumes.
bool CommandProcessor::RtShadowDraw(const Rhi::PipelineDesc& desc, uint32_t depth_control, uint8_t stencil_ref,
                                    const uint32_t* vs_constants, const Rhi::Rect& scissor, float width, float height)
{
    const bool colourless = desc.write_mask == 0 && desc.stencil_test;
    const bool backface = (depth_control & 0x80) != 0;
    if (colourless && !backface && !desc.depth_test && desc.front.func == Rhi::CompareFunc::Always &&
        desc.front.pass == Rhi::StencilOp::Replace)
    {
        // A new group: the last soft-shadowed light's draws are over (a group that keeps the
        // game's volumes may reuse its reference value).
        FlushShadowLight();
        m_shadow_group = {};
        m_shadow_group.active = true;
        m_shadow_group.ref = stencil_ref;
        return false;
    }
    if (!(colourless && backface))
    {
        m_shadow_group.active = false; // the volumes are over (or this is no shadow group)
        return false;
    }
    if (!m_shadow_group.active)
        return false;
    if (m_shadow_group.decided)
        return m_shadow_group.traced;
    m_shadow_group.decided = true;
    const uint64_t frame = m_last_swap + 1;
    if (m_shadow_lights_frame != frame)
    {
        m_shadow_lights_frame = frame;
        Video::GetSceneLights(frame, m_shadow_lights);
        m_shadow_camera = Video::GetSceneCamera(frame, m_shadow_camera_data) &&
                          SceneBuffers::ClipToEyeRelativeWorld(m_shadow_camera_data, m_shadow_clip_to_world);
    }
    const Video::SceneLight* light = nullptr;
    for (const Video::SceneLight& l : m_shadow_lights)
        if (l.type != Video::SceneLight::Type::Directional && l.inv_radius > 0.0f &&
            memcmp(&vs_constants[4 * 4], l.position, sizeof(l.position)) == 0)
        {
            light = &l;
            break;
        }
    // An object's volumes hold the light in the object's space (c4) and their object-to-clip
    // matrix in c0-c3 (rows; the world volumes' c0-c3 are the camera's world-to-clip, bit for
    // bit). The light's clip position, taken back to the world with the frame's camera, names
    // the light: the alley's object volumes give the dim blue point light at (-2796, -2406,
    // 1602) to within 0.1 unit.
    if (light == nullptr && m_shadow_camera)
    {
        float c4[4], c[4][4];
        memcpy(c4, &vs_constants[4 * 4], sizeof(c4));
        memcpy(c, vs_constants, sizeof(c));
        double clip[4], h[4];
        for (int r = 0; r < 4; r++)
            clip[r] = double(c[r][0]) * c4[0] + double(c[r][1]) * c4[1] + double(c[r][2]) * c4[2] + double(c[r][3]);
        for (int r = 0; r < 4; r++)
        {
            const float* m = &m_shadow_clip_to_world[r * 4];
            h[r] = m[0] * clip[0] + m[1] * clip[1] + m[2] * clip[2] + m[3] * clip[3];
        }
        if (h[3] != 0.0)
        {
            double best = 0.0;
            for (const Video::SceneLight& l : m_shadow_lights)
            {
                if (l.type == Video::SceneLight::Type::Directional || l.inv_radius <= 0.0f)
                    continue;
                double d2 = 0.0, size = 0.0;
                for (int i = 0; i < 3; i++)
                {
                    const double world = h[i] / h[3] + m_shadow_camera_data.eye[i];
                    d2 += (world - l.position[i]) * (world - l.position[i]);
                    size += double(l.position[i]) * l.position[i];
                }
                // Within 1 unit plus 0.05% of the distance from the origin (float rounding
                // through two projections).
                const double tolerance = 1.0 + 0.0005 * std::sqrt(size);
                if (d2 <= tolerance * tolerance && (light == nullptr || d2 < best))
                {
                    light = &l;
                    best = d2;
                }
            }
        }
        if (light != nullptr)
            m_shadow_object_groups++;
    }
    m_shadow_group.traced = light != nullptr && (m_rt_soft_shadows ? TraceShadowSoft(*light, scissor, m_shadow_group.ref, width, height)
                                                                    : TraceShadowStencil(*light, scissor, uint8_t(m_shadow_group.ref + 1), width, height));
    (m_shadow_group.traced ? m_shadow_traced : m_shadow_kept)++;
    if (((m_shadow_traced + m_shadow_kept) % 3000) == 1)
        LOG_GPU(INFO, "Ray-traced shadows: %llu light groups traced (%llu of them objects' volumes), %llu kept the game's "
                "shadow volumes (light %s)",
                static_cast<unsigned long long>(m_shadow_traced), static_cast<unsigned long long>(m_shadow_object_groups),
                static_cast<unsigned long long>(m_shadow_kept), light != nullptr ? "found" : "not found");
    return m_shadow_group.traced;
}

bool CommandProcessor::TraceShadowStencil(const Video::SceneLight& light, const Rhi::Rect& scissor, uint8_t value, float width,
                                          float height)
{
    if (m_shadow_stencil_failed || m_depth == nullptr || m_rt == nullptr)
        return false;
    if (m_shadow_stencil == nullptr)
    {
        // Full-screen triangle; pixels the mask marks as blocked keep their fragment, the rest
        // are discarded. No colour; the stencil becomes the reference where a fragment passes.
        static const char kVertex[] = R"HLSL(
float4 main(uint id : SV_VertexID) : SV_Position
{
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}
)HLSL";
        static const char kPixel[] = R"HLSL(
cbuffer SharedConstants : register(b2, space4)
{
    uint g_Mask;
};
Texture2D<float4> g_Textures[] : register(t0, space0);
float4 main(float4 pos : SV_Position) : SV_Target
{
    if (g_Textures[g_Mask].Load(int3(pos.xy, 0)).r < 0.5)
        discard;
    return 0;
}
)HLSL";
        static std::vector<uint8_t> s_vs, s_ps; // the pipeline's bytecode (one pipeline per process)
        std::string error;
        if (!m_device->CompileShader(kVertex, false, s_vs, error) || !m_device->CompileShader(kPixel, true, s_ps, error))
        {
            LOG_GPU(ERROR, "Ray-traced shadows: stencil pass shader compilation failed:\n%s", error.c_str());
            m_shadow_stencil_failed = true;
            return false;
        }
        Rhi::PipelineDesc desc;
        desc.vertex_shader = &s_vs;
        desc.pixel_shader = &s_ps;
        desc.color_format = Rhi::Format::R8G8B8A8_UNORM;
        desc.write_mask = 0;
        desc.depth_format = Rhi::Format::D32_FLOAT_S8;
        desc.stencil_test = true;
        desc.front = desc.back = Rhi::StencilFace{Rhi::CompareFunc::Always, Rhi::StencilOp::Keep, Rhi::StencilOp::Keep,
                                                  Rhi::StencilOp::Replace};
        m_shadow_stencil = m_device->CreatePipeline(desc);
        if (m_shadow_stencil == nullptr)
        {
            m_shadow_stencil_failed = true;
            return false;
        }
    }
    TraceQuery query;
    query.light = light;
    if (!MakeTraceQuery(scissor, width, height, query))
        return false;
    Rhi::Texture* mask = m_observer->TraceShadows(query);
    if (mask == nullptr)
        return false;
    Rhi::ScopedMarker marker(*m_device, "Ray-traced shadows: stencil");
    const uint32_t shared[4] = {m_device->TextureIndex(*mask, Rhi::Swizzle{}), 0, 0, 0};
    m_device->SetRenderTarget(*m_rt, m_depth.get());
    m_device->SetViewport(0.0f, 0.0f, width, height);
    m_device->SetScissor(scissor.left, scissor.top, scissor.right, scissor.bottom);
    m_device->SetPipeline(*m_shadow_stencil);
    m_device->SetStencilRef(value);
    m_device->SetConstants(Rhi::ConstantBlock::Shared, shared, sizeof(shared));
    m_device->Draw(3);
    return true;
}

bool CommandProcessor::TraceShadowSoft(const Video::SceneLight& light, const Rhi::Rect& scissor, uint8_t ref, float width,
                                       float height)
{
    FlushShadowLight(); // the previous group's, if its draws were the last thing drawn
    if (m_shadow_composite_failed || m_depth == nullptr || m_rt == nullptr)
        return false;
    if (m_shadow_composite == nullptr)
    {
        // Full-screen triangle: the frame before the light's draws and after them, blended by
        // the light's visibility (1 - the mask's red), written over the colour target.
        static const char kVertex[] = R"HLSL(
float4 main(uint id : SV_VertexID) : SV_Position
{
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}
)HLSL";
        static const char kPixel[] = R"HLSL(
cbuffer SharedConstants : register(b2, space4)
{
    uint g_Before;
    uint g_After;
    uint g_Mask;
    uint g_Pad;
    int4 g_Traced; // the mask's rectangle: outside it the light is not blocked (as with the stencil)
};
Texture2D<float4> g_Textures[] : register(t0, space0);
float4 main(float4 pos : SV_Position) : SV_Target
{
    const int3 p = int3(pos.xy, 0);
    const bool traced = all(p.xy >= g_Traced.xy) && all(p.xy < g_Traced.zw);
    const float lit = traced ? saturate(1.0 - g_Textures[g_Mask].Load(p).r) : 1.0;
    return lerp(g_Textures[g_Before].Load(p), g_Textures[g_After].Load(p), lit);
}
)HLSL";
        static std::vector<uint8_t> s_vs, s_ps;
        std::string error;
        if (!m_device->CompileShader(kVertex, false, s_vs, error) || !m_device->CompileShader(kPixel, true, s_ps, error))
        {
            LOG_GPU(ERROR, "Soft shadows: composite shader compilation failed:\n%s", error.c_str());
            m_shadow_composite_failed = true;
            return false;
        }
        Rhi::PipelineDesc desc;
        desc.vertex_shader = &s_vs;
        desc.pixel_shader = &s_ps;
        desc.color_format = m_rt->GetFormat();
        desc.depth_format = Rhi::Format::D32_FLOAT_S8;
        m_shadow_composite = m_device->CreatePipeline(desc);
        if (m_shadow_composite == nullptr)
        {
            m_shadow_composite_failed = true;
            return false;
        }
    }
    if (m_light_before == nullptr || m_light_before->Width() != m_rt->Width() || m_light_before->Height() != m_rt->Height())
    {
        Rhi::TextureDesc td;
        td.width = m_rt->Width();
        td.height = m_rt->Height();
        td.format = m_rt->GetFormat();
        td.name = "Soft shadows: the frame before a light";
        m_light_before = m_device->CreateTexture(td);
        td.name = "Soft shadows: the frame after a light";
        m_light_after = m_device->CreateTexture(td);
        if (m_light_before == nullptr || m_light_after == nullptr)
        {
            m_shadow_composite_failed = true;
            return false;
        }
    }
    TraceQuery query;
    query.light = light;
    query.soft = true;
    if (!MakeTraceQuery(scissor, width, height, query))
        return false;
    Rhi::Texture* mask = m_observer->TraceShadows(query);
    if (mask == nullptr)
        return false;
    // The ray-traced ambient light is applied at the first blended draw after the base pass,
    // which would be this light's first draw: apply it now, so that it is in the frame before
    // the light (and not weighed by the light's visibility).
    if ((m_rt_ao || m_rt_gi) && m_observer != nullptr)
        RtAoDraw(false, true, scissor, width, height);
    {
        Rhi::ScopedMarker marker(*m_device, "Ray-traced soft shadows: frame before the light");
        m_device->CopyTexture(*m_light_before, 0, 0, *m_rt, 0, 0, m_rt->Width(), m_rt->Height());
    }
    m_shadow_light = {};
    m_shadow_light.active = true;
    m_shadow_light.ref = ref;
    m_shadow_light.rect = scissor;
    m_shadow_light.mask = mask;
    m_shadow_light.width = width;
    m_shadow_light.height = height;
    m_soft_groups++;
    return true;
}

bool CommandProcessor::ShadowLightDraw(const Rhi::PipelineDesc& desc, uint8_t stencil_ref, const Rhi::Rect& scissor)
{
    if (!m_shadow_light.active || desc.write_mask == 0 || !desc.stencil_test || desc.front.func != Rhi::CompareFunc::Equal ||
        stencil_ref != m_shadow_light.ref)
        return false;
    Rhi::Rect& d = m_shadow_light.drawn;
    if (m_shadow_light.draws++ == 0)
        d = scissor;
    else
        d = {std::min(d.left, scissor.left), std::min(d.top, scissor.top), std::max(d.right, scissor.right),
             std::max(d.bottom, scissor.bottom)};
    return true;
}

void CommandProcessor::FlushShadowLight()
{
    if (!m_shadow_light.active)
        return;
    m_shadow_light.active = false;
    if (m_shadow_light.draws == 0 || m_shadow_light.mask == nullptr || m_rt == nullptr)
        return;
    Rhi::ScopedMarker marker(*m_device, "Ray-traced soft shadows: light composite");
    const Rhi::Rect& t = m_shadow_light.rect;
    const Rhi::Rect& r = m_shadow_light.drawn;
    const uint32_t left = uint32_t(std::max(r.left, 0)), top = uint32_t(std::max(r.top, 0));
    const uint32_t right = std::min(uint32_t(std::max(r.right, 0)), m_rt->Width());
    const uint32_t bottom = std::min(uint32_t(std::max(r.bottom, 0)), m_rt->Height());
    if (right <= left || bottom <= top)
        return;
    m_device->CopyTexture(*m_light_after, left, top, *m_rt, left, top, right - left, bottom - top);
    const uint32_t shared[8] = {m_device->TextureIndex(*m_light_before, Rhi::Swizzle{}),
                                m_device->TextureIndex(*m_light_after, Rhi::Swizzle{}),
                                m_device->TextureIndex(*m_shadow_light.mask, Rhi::Swizzle{}),
                                0,
                                uint32_t(t.left),
                                uint32_t(t.top),
                                uint32_t(t.right),
                                uint32_t(t.bottom)};
    m_device->SetRenderTarget(*m_rt, m_depth.get());
    m_device->SetViewport(0.0f, 0.0f, m_shadow_light.width, m_shadow_light.height);
    m_device->SetScissor(r.left, r.top, r.right, r.bottom);
    m_device->SetPipeline(*m_shadow_composite);
    m_device->SetConstants(Rhi::ConstantBlock::Shared, shared, sizeof(shared));
    m_device->Draw(3);
    if ((m_soft_groups % 3000) == 1)
        LOG_GPU(INFO, "Soft shadows: %llu light groups composited (this one %u draws)", static_cast<unsigned long long>(m_soft_groups),
                m_shadow_light.draws);
}

bool CommandProcessor::RtReflectionsBound(float width, float height)
{
    const uint64_t frame = m_last_swap + 1;
    if (m_reflection_frame != frame)
    {
        m_reflection_frame = frame;
        m_reflection_ok = false;
        ReflectionQuery query;
        query.width = width;
        query.height = height;
        if (m_device->RasterRayQueries() && Video::GetSceneCamera(frame, query.camera) &&
            SceneBuffers::ClipToEyeRelativeWorld(query.camera, query.clip_to_world))
            m_reflection_ok = m_observer->ReflectionBindings(query, m_reflection_bindings);
    }
    // Every such draw binds them again: the device starts each of its frames with none.
    if (m_reflection_ok)
        m_device->SetRasterRayBindings(&m_reflection_bindings);
    return m_reflection_ok;
}

bool CommandProcessor::MakeTraceQuery(const Rhi::Rect& rect, float width, float height, TraceQuery& query)
{
    query.rect = rect;
    if (m_depth == nullptr || !Video::GetSceneCamera(m_last_swap + 1, query.camera) ||
        !SceneBuffers::ClipToEyeRelativeWorld(query.camera, query.clip_to_world))
        return false;
    query.depth = m_scene.CopyDepthForShadows(*m_depth, rect, uint32_t(width), uint32_t(height));
    return query.depth != nullptr;
}

void CommandProcessor::RtAoDraw(bool base_pass, bool blended, const Rhi::Rect& scissor, float width, float height)
{
    if (base_pass)
    {
        m_ao_pending = true;
        m_ao_rect = scissor;
        return;
    }
    if (!m_ao_pending || !blended || m_scene_resolved)
        return;
    m_ao_pending = false;
    if (m_ao_apply_failed || m_rt == nullptr)
        return;
    if (m_ao_apply == nullptr)
    {
        // Full-screen triangle; the colour target becomes colour * occlusion + indirect light
        // (SceneObserver::TraceAmbientOcclusion / TraceIndirect), each averaged over the pixel's
        // neighbours of a similar depth (the rays are few per pixel): the occlusion over 3x3,
        // the indirect light, which changes slowly over a surface, over 5x5. Not with DLSS Ray
        // Reconstruction (g_Raw), which denoises the frame and needs each pixel's own value:
        // averaged, a pixel's rare bright sample (a glowing surface found by one ray) became a
        // 5x5 square that it kept as detail.
        static const char kVertex[] = R"HLSL(
float4 main(uint id : SV_VertexID) : SV_Position
{
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}
)HLSL";
        static const char kPixel[] = R"HLSL(
cbuffer SharedConstants : register(b2, space4)
{
    uint g_Ao, g_Depth, g_Width, g_Height;
    uint g_Raw, g_Pad0, g_Pad1, g_Pad2;
};
Texture2D<float4> g_Textures[] : register(t0, space0);
float4 main(float4 pos : SV_Position) : SV_Target
{
    const int2 p = int2(pos.xy), size = int2(g_Width, g_Height) - 1;
    if (g_Raw != 0)
        return g_Textures[g_Ao].Load(int3(p, 0));
    const float d = g_Textures[g_Depth].Load(int3(p, 0)).r;
    float3 light = 0.0;
    float open = 0.0, near = 0.0, all = 0.0;
    for (int y = -2; y <= 2; y++)
        for (int x = -2; x <= 2; x++)
        {
            const int2 q = clamp(p + int2(x, y), int2(0, 0), size);
            const float dq = g_Textures[g_Depth].Load(int3(q, 0)).r;
            if (abs(dq - d) >= 0.0005)
                continue;
            const float4 s = g_Textures[g_Ao].Load(int3(q, 0));
            light += s.rgb;
            all += 1.0;
            if (abs(x) <= 1 && abs(y) <= 1)
            {
                open += s.a;
                near += 1.0;
            }
        }
    return float4(all > 0.0 ? light / all : 0.0, near > 0.0 ? open / near : 1.0);
}
)HLSL";
        static std::vector<uint8_t> s_vs, s_ps; // the pipeline's bytecode (one pipeline per process)
        std::string error;
        if (!m_device->CompileShader(kVertex, false, s_vs, error) || !m_device->CompileShader(kPixel, true, s_ps, error))
        {
            LOG_GPU(ERROR, "Ray-traced ambient occlusion: shader compilation failed:\n%s", error.c_str());
            m_ao_apply_failed = true;
            return;
        }
        Rhi::PipelineDesc desc;
        desc.vertex_shader = &s_vs;
        desc.pixel_shader = &s_ps;
        desc.color_format = Rhi::Format::R8G8B8A8_UNORM;
        desc.write_mask = 0x7; // RGB
        desc.blend = true;     // colour * occlusion + indirect light
        desc.src = Rhi::BlendFactor::One;
        desc.dst = Rhi::BlendFactor::SrcAlpha;
        desc.src_alpha = Rhi::BlendFactor::Zero;
        desc.dst_alpha = Rhi::BlendFactor::One;
        desc.depth_format = Rhi::Format::D32_FLOAT_S8;
        m_ao_apply = m_device->CreatePipeline(desc);
        if (m_ao_apply == nullptr)
        {
            m_ao_apply_failed = true;
            return;
        }
    }
    TraceQuery query;
    if (!MakeTraceQuery(m_ao_rect, width, height, query))
        return;
    query.guides = m_upscaler != nullptr && m_upscaler->RayReconstruction();
    query.ray_regeneration = !query.guides && m_upscaler != nullptr && Port::Config::Get().upscaler == Port::Config::Upscaler::Fsr &&
                             Port::Config::Get().rt_ray_regeneration;
    if (m_jittered)
    {
        query.jitter[0] = m_jitter[0];
        query.jitter[1] = m_jitter[1];
    }
    Rhi::Texture* ao = m_rt_gi ? m_observer->TraceIndirect(query, m_rt_ao) : m_observer->TraceAmbientOcclusion(query);
    if (ao == nullptr)
        return;
    Rhi::ScopedMarker marker(*m_device, m_rt_gi ? "Ray-traced global illumination: apply" : "Ray-traced ambient occlusion: apply");
    const uint32_t shared[8] = {m_device->TextureIndex(*ao, Rhi::Swizzle{}), m_device->TextureIndex(*query.depth, Rhi::Swizzle{}),
                                uint32_t(width), uint32_t(height), query.guides ? 1u : 0u, 0, 0, 0};
    m_device->SetRenderTarget(*m_rt, m_depth.get());
    m_device->SetViewport(0.0f, 0.0f, width, height);
    m_device->SetScissor(m_ao_rect.left, m_ao_rect.top, m_ao_rect.right, m_ao_rect.bottom);
    m_device->SetPipeline(*m_ao_apply);
    m_device->SetConstants(Rhi::ConstantBlock::Shared, shared, sizeof(shared));
    m_device->Draw(3);
}
