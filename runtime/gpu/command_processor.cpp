// Packet layouts below follow Xenia's command processor (src/xenia/gpu/command_processor.cc,
// xenos.h: opcode values, SET_CONSTANT / LOAD_ALU_CONSTANT operand packing and register
// bases, IM_LOAD operands, VGT_DRAW_INITIATOR fields). They are checked against the title by
// the summaries this file logs (shader sizes matching the xex containers, sane index counts).

#include "command_processor.h"
#include "guest_memory.h"
#include "log.h"
#include "port_config.h"

#include <ppc_config.h>

#include <algorithm>
#include <chrono>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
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

    // Xenos registers read per draw (indices as in Xenia's register_table.inc).
    namespace Reg
    {
        constexpr uint32_t RB_SURFACE_INFO = 0x2000, RB_COLOR_INFO = 0x2001, RB_DEPTH_INFO = 0x2002;
        constexpr uint32_t PA_SC_WINDOW_OFFSET = 0x2080, PA_SC_WINDOW_SCISSOR_TL = 0x2081, PA_SC_WINDOW_SCISSOR_BR = 0x2082;
        constexpr uint32_t RB_COLOR_MASK = 0x2104;
        constexpr uint32_t PA_CL_VPORT_XSCALE = 0x210F; // XSCALE, XOFFSET, YSCALE, YOFFSET, ZSCALE, ZOFFSET
        constexpr uint32_t SQ_PROGRAM_CNTL = 0x2180, SQ_CONTEXT_MISC = 0x2181;
        constexpr uint32_t RB_DEPTHCONTROL = 0x2200, RB_BLENDCONTROL0 = 0x2201, RB_COLORCONTROL = 0x2202;
        constexpr uint32_t PA_SU_SC_MODE_CNTL = 0x2205, PA_CL_VTE_CNTL = 0x2206, RB_MODECONTROL = 0x2208;
        constexpr uint32_t PA_SU_VTX_CNTL = 0x2302;
        constexpr uint32_t RB_COPY_CONTROL = 0x2318, RB_COPY_DEST_BASE = 0x2319, RB_COPY_DEST_PITCH = 0x231A,
                           RB_COPY_DEST_INFO = 0x231B;
        constexpr uint32_t FETCH_CONSTANTS = 0x4800; // 32 x 6 dwords; vertex fetch constant n at +2n
    }

    float RegFloat(uint32_t index)
    {
        const uint32_t v = Video::ReadRegister(index);
        float f;
        memcpy(&f, &v, sizeof(f));
        return f;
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
    if (!m_frame_started && m_device != nullptr)
    {
        // The first packet of a frame: its render submission starts (low-latency markers).
        m_frame_started = true;
        m_device->MarkLatency(Rhi::LatencyMarker::RenderSubmitStart, m_last_swap + 1);
    }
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

void CommandProcessor::PrefetchShader(bool pixel, uint32_t guest, uint32_t dwords)
{
    if (pixel || m_device == nullptr || dwords == 0 || dwords > 0x4000)
        return;
    auto microcode = ReadGuestDwords(guest, dwords);
    const uint64_t hash = HashDwords(microcode.data(), dwords);
    if (m_prefetched.count(hash) != 0 || m_compiled.count({false, hash, 0, 0xFF}) != 0)
        return;
    auto task = std::make_shared<std::packaged_task<Prefetched()>>([device = m_device, microcode = std::move(microcode)] {
        Prefetched p;
        if (!XenosShader::Translate(microcode.data(), uint32_t(microcode.size()), false, 0, 0xFF, p.shader.translation, p.error))
            return p;
        p.translated = true;
        p.shader.ok = device->CompileShader(p.shader.translation.hlsl, false, p.shader.bytecode, p.error);
        return p;
    });
    m_prefetched.emplace(hash, task->get_future());
    m_prefetch_pool.Push([task] { (*task)(); });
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

    // SQ_PROGRAM_CNTL (Xenia registers.h): vs_export_count bits 20-23 and ps_num_reg bits 8-13,
    // both minus one; param_gen bit 18 with SQ_CONTEXT_MISC.param_gen_pos (bits 8-15) gives
    // the pixel shader register that receives the pixel position.
    const CompiledShader* vs = nullptr;
    const CompiledShader* ps = nullptr;
    if (m_device != nullptr && m_vs != 0 && m_ps != 0)
    {
        const uint32_t program = Video::ReadRegister(Reg::SQ_PROGRAM_CNTL);
        const uint32_t interpolators = std::min({((program >> 20) & 0xF) + 1, ((program >> 8) & 0x3F) + 1, 16u});
        const uint32_t sv_pos = (program & (1u << 18)) != 0 ? (Video::ReadRegister(Reg::SQ_CONTEXT_MISC) >> 8) & 0xFF : 0xFF;
        vs = &GetCompiledShader(false, m_vs, 0, 0xFF);
        ps = &GetCompiledShader(true, m_ps, interpolators, sv_pos);
    }
    if (Tracing())
        TraceDraw(opcode, data, count, initiator, vs);
    if (vs != nullptr && ps != nullptr)
        ExecuteDraw(opcode, data, count, initiator, *vs, *ps);
    m_draw_in_frame++;
}

const CommandProcessor::CompiledShader& CommandProcessor::GetCompiledShader(bool pixel, uint64_t hash, uint32_t interpolators,
                                                                            uint32_t sv_pos)
{
    auto [it, inserted] = m_compiled.try_emplace({pixel, hash, interpolators, sv_pos});
    CompiledShader& c = it->second;
    if (!inserted)
        return c;
    const auto shader = m_shaders.find(hash);
    if (shader == m_shaders.end())
        return c;
    if (auto pending = pixel ? m_prefetched.end() : m_prefetched.find(hash); pending != m_prefetched.end())
    {
        // Made ahead on a worker: wait for it (often already done).
        const auto w0 = std::chrono::steady_clock::now();
        Prefetched made = pending->second.get();
        m_prefetched.erase(pending);
        m_work_frame.shaders++;
        m_work_frame.prefetched++;
        m_work_frame.wait_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - w0).count();
        c = std::move(made.shader);
        if (!c.ok)
        {
            m_compiled_failed++;
            LOG_GPU(ERROR, "Vertex shader %016llX: %s failed: %s", static_cast<unsigned long long>(hash),
                    made.translated ? "HLSL compilation" : "translation", made.error.c_str());
            return c;
        }
        m_compiled_ok++;
        LOG_GPU(INFO, "Vertex shader %016llX compiled ahead: %zu bytes; %u compiled, %u failed", static_cast<unsigned long long>(hash),
                c.bytecode.size(), m_compiled_ok, m_compiled_failed);
        return c;
    }
    const auto& microcode = shader->second.microcode;
    std::string error;
    const auto t0 = std::chrono::steady_clock::now();
    m_work_frame.shaders++;
    struct Timed // adds the translation and compile times however the function returns
    {
        ShaderWork& work;
        std::chrono::steady_clock::time_point t0, t1{};
        ~Timed()
        {
            const auto t2 = std::chrono::steady_clock::now();
            if (t1 == std::chrono::steady_clock::time_point{})
                t1 = t2;
            work.translate_ms += std::chrono::duration<double, std::milli>(t1 - t0).count();
            work.compile_ms += std::chrono::duration<double, std::milli>(t2 - t1).count();
        }
    } timed{m_work_frame, t0};
    if (!XenosShader::Translate(microcode.data(), uint32_t(microcode.size()), pixel, interpolators, sv_pos, c.translation, error))
    {
        m_compiled_failed++;
        LOG_GPU(ERROR, "%s shader %016llX: translation failed: %s", pixel ? "Pixel" : "Vertex",
                static_cast<unsigned long long>(hash), error.c_str());
        return c;
    }
    if (!m_shader_dump_dir.empty())
    {
        char name[64];
        snprintf(name, sizeof(name), "%016llX_%s_i%u_p%u.hlsl", static_cast<unsigned long long>(hash), pixel ? "ps" : "vs",
                 interpolators, sv_pos);
        std::error_code ec;
        std::filesystem::create_directories(m_shader_dump_dir, ec);
        std::ofstream(std::filesystem::path(m_shader_dump_dir) / name, std::ios::binary) << c.translation.hlsl;
    }
    timed.t1 = std::chrono::steady_clock::now();
    if (!m_device->CompileShader(c.translation.hlsl, pixel, c.bytecode, error))
    {
        m_compiled_failed++;
        LOG_GPU(ERROR, "%s shader %016llX: HLSL compilation failed:\n%s", pixel ? "Pixel" : "Vertex",
                static_cast<unsigned long long>(hash), error.c_str());
        return c;
    }
    c.ok = true;
    m_compiled_ok++;
    LOG_GPU(INFO, "%s shader %016llX compiled (%u interpolators, position register %u): %zu bytes; %u compiled, %u failed",
            pixel ? "Pixel" : "Vertex", static_cast<unsigned long long>(hash), interpolators, sv_pos, c.bytecode.size(),
            m_compiled_ok, m_compiled_failed);
    return c;
}

void CommandProcessor::TraceDraw(uint32_t opcode, const uint32_t* data, uint32_t count, uint32_t initiator, const CompiledShader* vs)
{
    using namespace Reg;
    auto r = [](uint32_t index) { return Video::ReadRegister(index); };
    std::string line;
    char buf[256];
    snprintf(buf, sizeof(buf), "Draw %llu.%u: op %02X prim %u src %u idx32 %u count %u", static_cast<unsigned long long>(m_frames + 1),
             m_draw_in_frame, opcode, initiator & 0x3F, (initiator >> 6) & 3, (initiator >> 11) & 1, initiator >> 16);
    line += buf;
    if (opcode == PM4_DRAW_INDX && ((initiator >> 6) & 3) == 0 && count >= 4)
    {
        snprintf(buf, sizeof(buf), " ib %08X size %u endian %u", data[2], data[3] & 0xFFFFFF, data[3] >> 30);
        line += buf;
    }
    snprintf(buf, sizeof(buf), " | VS %016llX PS %016llX prog %08X misc %08X",
             static_cast<unsigned long long>(m_vs), static_cast<unsigned long long>(m_ps), r(SQ_PROGRAM_CNTL), r(SQ_CONTEXT_MISC));
    line += buf;
    snprintf(buf, sizeof(buf), " | mode %X surf %08X color %08X depth %08X mask %08X blend %08X zctl %08X cctl %08X sc %08X",
             r(RB_MODECONTROL), r(RB_SURFACE_INFO), r(RB_COLOR_INFO), r(RB_DEPTH_INFO), r(RB_COLOR_MASK), r(RB_BLENDCONTROL0),
             r(RB_DEPTHCONTROL), r(RB_COLORCONTROL), r(PA_SU_SC_MODE_CNTL));
    line += buf;
    snprintf(buf, sizeof(buf), " | indx offset %X min %X max %X", r(0x2102), r(0x2101), r(0x2100));
    line += buf;
    snprintf(buf, sizeof(buf), " | vte %08X vtx %08X vport %g %g %g %g %g %g win %08X %08X %08X", r(PA_CL_VTE_CNTL), r(PA_SU_VTX_CNTL),
             RegFloat(PA_CL_VPORT_XSCALE), RegFloat(PA_CL_VPORT_XSCALE + 1), RegFloat(PA_CL_VPORT_XSCALE + 2),
             RegFloat(PA_CL_VPORT_XSCALE + 3), RegFloat(PA_CL_VPORT_XSCALE + 4), RegFloat(PA_CL_VPORT_XSCALE + 5),
             r(PA_SC_WINDOW_OFFSET), r(PA_SC_WINDOW_SCISSOR_TL), r(PA_SC_WINDOW_SCISSOR_BR));
    line += buf;
    snprintf(buf, sizeof(buf), " | copy %08X base %08X pitch %08X info %08X", r(RB_COPY_CONTROL), r(RB_COPY_DEST_BASE),
             r(RB_COPY_DEST_PITCH), r(RB_COPY_DEST_INFO));
    line += buf;
    if (vs != nullptr)
        for (const auto& f : vs->translation.vertex_fetches)
        {
            snprintf(buf, sizeof(buf), " | vf%u c%u %08X %08X fmt %u off %u stride %u%s%s%s", f.usageIndex, f.fetchConstant,
                     r(FETCH_CONSTANTS + 2 * f.fetchConstant), r(FETCH_CONSTANTS + 2 * f.fetchConstant + 1), f.format, f.offset,
                     f.stride, f.isSigned ? " signed" : "", f.isInteger ? " int" : "", f.isMini ? " mini" : "");
            line += buf;
        }
    for (uint32_t t = 0; t < 4; t++)
    {
        const uint32_t base = FETCH_CONSTANTS + 6 * t;
        if ((r(base) & 3) != 2) // fetch constant type 2 = texture
            continue;
        snprintf(buf, sizeof(buf), " | tf%u %08X %08X %08X %08X %08X %08X", t, r(base), r(base + 1), r(base + 2), r(base + 3),
                 r(base + 4), r(base + 5));
        line += buf;
    }
    LOG_GPU(INFO, "%s", line.c_str());
}

// Frame generation (graphics.ini FrameGeneration; rhi.h FrameGenInputs): this frame's scene
// buffers and HUD-less colour for the device's present, or none (a frame without the 3D scene,
// or a debug view on screen): generation pauses on it.
void CommandProcessor::SetFrameGenerationInputs(uint64_t swap_index, bool debug_view)
{
    if (Port::Config::Get().frame_gen == Port::Config::FrameGen::Off)
        return; // VERIFIED_NOOP: frame generation off; the device has no SDK to give inputs to
    const auto now = std::chrono::steady_clock::now();
    const float frame_ms = m_fg_frames == 0 ? 16.7f : std::chrono::duration<float, std::milli>(now - m_last_fg_frame).count();
    m_last_fg_frame = now;
    Rhi::Texture* hudless = m_masks.HudLessColour();
    if (hudless == nullptr)
        hudless = m_front; // no HUD drawn over the scene this frame: the frame itself
    if (debug_view || m_scene.Exported() != swap_index || hudless == nullptr || m_scene.DeviceDepth() == nullptr ||
        m_scene.MotionVectors() == nullptr)
    {
        m_device->SetFrameGenerationInputs(nullptr);
        m_fg_reset = true;
        return;
    }
    Rhi::FrameGenInputs in;
    in.hudless = hudless;
    in.ui = m_masks.UiColourAlpha();
    in.depth = m_scene.DeviceDepth();
    in.motion = m_scene.MotionVectors();
    in.render_width = in.depth->Width();
    in.render_height = in.depth->Height();
    in.jitter[0] = m_jittered ? m_jitter[0] : 0.0f;
    in.jitter[1] = m_jittered ? m_jitter[1] : 0.0f;
    in.frame_ms = frame_ms;
    in.near_plane = m_scene.NearPlane();
    in.fov_y = m_scene.FovY();
    in.reset = m_fg_reset || !m_scene.HasHistory();
    in.camera = &m_scene.Camera();
    in.frame = swap_index;
    m_device->SetFrameGenerationInputs(&in);
    m_fg_reset = false;
    m_fg_frames++;
}

void CommandProcessor::EndFrame(uint64_t swap_index)
{
    FlushShadowLight();
    // Element masks (element_masks.h), before the scene buffers' frame ends (their copy of the
    // motion target, with the arms flags, is this frame's until then).
    Rhi::Texture* mask_view = nullptr;
    if (Port::Config::Get().MasksWanted() && m_front != nullptr)
    {
        Rhi::Texture* motion = m_scene.ObjectMotionThisFrame();
        mask_view = m_masks.EndFrame(swap_index, *m_front, motion, motion != nullptr ? motion->Width() : 0, motion != nullptr ? motion->Height() : 0);
    }
    m_present = m_scene.EndFrame(swap_index, m_front, m_jittered ? m_jitter : nullptr);
    if (mask_view != nullptr)
        m_present = mask_view;
    EndCaptureFrame(swap_index);
    EndObjectFrame();
    SetFrameGenerationInputs(swap_index, mask_view != nullptr);
    if (!m_jittered)
        m_upscaler_reset = true; // a frame without the 3D scene: the next one starts afresh
    UpdateUpscaler();
    UpdateDynamicResolution();
    if (m_jittered && !m_logged_jitter)
    {
        m_logged_jitter = true;
        LOG_GPU(INFO, "Camera jitter: first jittered frame (VdSwap #%llu), offset (%.3f, %.3f) pixels",
                static_cast<unsigned long long>(swap_index), m_jitter[0], m_jitter[1]);
    }
    // Next frame's jitter: Halton(2, 3), indices 1..m_jitter_phases, centred on 0.
    {
        auto halton = [](uint32_t i, uint32_t b) {
            float f = 1.0f, r = 0.0f;
            for (; i > 0; i /= b)
                f /= float(b), r += f * float(i % b);
            return r;
        };
        m_jitter_index = m_jitter_index % m_jitter_phases + 1;
        m_jitter[0] = halton(m_jitter_index, 2) - 0.5f;
        m_jitter[1] = halton(m_jitter_index, 3) - 0.5f;
        m_jittered = false;
        // Drawn at the render size, but no clearing full-size colour resolve covered the width
        // (NoteSceneColourResolve): the scene was never upscaled into the frame.
        if (m_scaled_drawn && !m_scene_resolved)
            LogOnce("Upscaler: a frame was drawn at the render resolution but its scene colour was not resolved across the width "
                    "(scene resolve 0x%08X, resolved to x = %d)",
                    m_scene_colour_base, m_scene_colour_right);
        m_scene_colour_base = 0;
        m_scene_colour_right = 0;
        m_scene_resolved = false;
        m_scene_camera = -1;
        m_scaled_drawn = false;
        m_scaled_surface = 0;
        m_last_swap = swap_index;
        m_frame_started = false;
    }
    // Material overrides switched on or off (graphics.ini MaterialOverrides): every texture is
    // uploaded again, with or without its replacement.
    const bool materials = Port::Config::Get().material_overrides && m_materials.HasOverrides();
    if (materials != m_materials_on)
    {
        m_materials_on = materials;
        for (auto& [key, gt] : m_guest_textures)
            gt.uploaded = false, gt.checked_frame = ~0ull;
        m_texture_materials.clear();
        LOG_GPU(INFO, "Material overrides %s", materials ? "on" : "off");
    }
    // The controller prompts switched (Xbox / PlayStation, button_glyphs.h): the prompt images
    // are uploaded again, with or without their PlayStation versions.
    if (const Port::PromptSet set = Port::GetPromptSet(); set != m_prompt_set)
    {
        m_prompt_set = set;
        int again = 0;
        for (auto& [key, gt] : m_guest_textures)
            if (gt.glyph)
                gt.uploaded = false, gt.checked_frame = ~0ull, again++;
        LOG_GPU(INFO, "Button prompts: %s (%d prompt textures uploaded again)",
                ButtonGlyphs::Name(set == Port::PromptSet::PlayStation ? ButtonGlyphs::Set::PlayStation : ButtonGlyphs::Set::Xbox), again);
    }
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
        LOG_GPU(INFO, "Frame (VdSwap #%llu): %u draws (%u rendered, %u resolves), %u indices, %u buffer / %u texture uploads; prim types%s; shader pairs (VS/PS hash top 16 bits)%s; uninterpreted ops%s",
                static_cast<unsigned long long>(swap_index), m_frame.draws, m_frame.rendered, m_frame.resolves, m_frame.indices,
                m_frame.buffer_uploads, m_frame.texture_uploads, prims.c_str(), pairs.c_str(), ops.c_str());
        m_last_logged = m_frame;
    }
    // Frames in which making shaders or pipelines took more than 1 ms (first 200 logged).
    m_device->TakeComputeWork(m_work_frame.compute_ms, m_work_frame.compute);
    const ShaderWork& w = m_work_frame;
    const double work_ms = w.translate_ms + w.compile_ms + w.wait_ms + w.pipeline_ms + w.compute_ms;
    m_work_total.translate_ms += w.translate_ms, m_work_total.compile_ms += w.compile_ms, m_work_total.pipeline_ms += w.pipeline_ms;
    m_work_total.wait_ms += w.wait_ms, m_work_total.prefetched += w.prefetched;
    m_work_total.shaders += w.shaders, m_work_total.pipelines += w.pipelines;
    m_work_total.compute_ms += w.compute_ms, m_work_total.compute += w.compute;
    if (work_ms > 1.0 && m_work_logged < 200)
    {
        m_work_logged++;
        const ShaderWork& t = m_work_total;
        LOG_GPU(INFO, "Shader stall in frame %llu: %.1f ms (%u shaders: translate %.1f, DXIL %.1f, %u made ahead, waited %.1f; "
                      "%u pipelines %.1f; %u compute pipelines %.1f); so far %u shaders %.0f ms, %u pipelines %.0f ms, %u compute %.0f ms",
                static_cast<unsigned long long>(m_frames), work_ms, w.shaders, w.translate_ms, w.compile_ms, w.prefetched, w.wait_ms,
                w.pipelines, w.pipeline_ms, w.compute, w.compute_ms, t.shaders, t.translate_ms + t.compile_ms + t.wait_ms, t.pipelines,
                t.pipeline_ms, t.compute, t.compute_ms);
    }
    m_work_frame = {};
    m_frame = {};
    m_draw_in_frame = 0;
}
