#pragma once
// Rendering side of the Xenos command processor (Phase 2). The kernel's packet loop
// (kernel_video.cpp) keeps executing the packets with CPU-visible effects; this sink receives
// the rest: constants, shader microcode loads and draws.
//
// Current stage (towards milestone 2): constants are written to the register file, loaded
// shader microcode is identified (hash, and the shader container in the xex it came from),
// each draw's shaders are translated (XenosRecomp) and compiled by the RHI device, and draws
// are decoded and counted per frame. Nothing is rasterised yet.

#include "kernel_video.h"
#include "rhi.h"
#include "xenos_shader.h"

#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <tuple>
#include <vector>

class CommandProcessor final : public Video::CommandSink
{
public:
    // device: compiles the translated shaders; nullptr skips translation.
    explicit CommandProcessor(Rhi::Device* device) : m_device(device) {}

    // Debugging aids. Log every draw's state for the first rames frames; write each
    // translated shader's HLSL to dump_dir (empty: none).
    void SetDrawTrace(uint32_t frames) { m_trace_frames = frames; }
    void SetShaderDumpDir(std::string dir) { m_shader_dump_dir = std::move(dir); }

    // Index the shader containers in the loaded xex image (call after loading the title).
    void IndexImageShaders();

    void ExecutePacket(uint32_t opcode, const uint32_t* data, uint32_t count) override;

    // End of a frame (the swap packet): logs a summary for the first frames and when the
    // frame's draw/shader mix changes, then resets the per-frame counters.
    void EndFrame(uint64_t swap_index);

    struct Shader
    {
        uint64_t hash = 0;           // FNV-1a 64 of the microcode bytes
        uint32_t dwords = 0;
        bool pixel = false;
        uint32_t container = 0;      // guest address of the matching xex container, 0 if none
        std::vector<uint32_t> microcode;
    };

    struct CompiledShader
    {
        bool ok = false;
        XenosShader::Translation translation;
        std::vector<uint8_t> bytecode;
    };

private:
    // Translated and compiled shader for the current microcode and draw state (cached by
    // microcode hash, interpolator count and position register).
    const CompiledShader& GetCompiledShader(bool pixel, uint64_t hash, uint32_t interpolators, uint32_t sv_pos);
    void TraceDraw(uint32_t opcode, const uint32_t* data, uint32_t count, uint32_t initiator,
                   const CompiledShader* vs);

    void LoadShader(bool pixel, const uint32_t* microcode, uint32_t dwords, uint32_t source);
    void SetConstant(const uint32_t* data, uint32_t count);
    void LoadAluConstant(const uint32_t* data, uint32_t count);
    void Draw(uint32_t opcode, const uint32_t* data, uint32_t count);

    struct FrameStats
    {
        uint32_t draws = 0;
        uint32_t indices = 0;
        std::map<uint32_t, uint32_t> prim_types;   // primitive type -> draws
        std::map<uint32_t, uint32_t> other_ops;    // opcode -> packets not yet interpreted
        std::map<std::pair<uint64_t, uint64_t>, uint32_t> shader_pairs; // (VS hash, PS hash) -> draws
        bool operator==(const FrameStats&) const = default;
    };

    Rhi::Device* m_device = nullptr;
    uint32_t m_trace_frames = 0;
    std::string m_shader_dump_dir;
    uint32_t m_draw_in_frame = 0;
    std::map<std::tuple<bool, uint64_t, uint32_t, uint32_t>, CompiledShader> m_compiled;
    uint32_t m_compiled_ok = 0, m_compiled_failed = 0;
    std::map<uint64_t, uint32_t> m_containers_by_microcode; // microcode hash -> container address
    std::map<uint64_t, Shader> m_shaders;                   // microcode hash -> shader
    uint64_t m_vs = 0, m_ps = 0;                            // currently loaded shaders
    FrameStats m_frame, m_last_logged;
    uint64_t m_frames = 0;
    uint32_t m_summaries = 0;
};
