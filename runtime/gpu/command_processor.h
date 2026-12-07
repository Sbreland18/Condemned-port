#pragma once
// Rendering side of the Xenos command processor (Phase 2). The kernel's packet loop
// (kernel_video.cpp) keeps executing the packets with CPU-visible effects; this sink receives
// the rest: constants, shader microcode loads and draws.
//
// Current stage (towards milestone 2): constants are written to the register file, loaded
// shader microcode is identified (hash, and the shader container in the xex it came from),
// and draws are decoded and counted per frame. Nothing is rasterised yet.

#include "kernel_video.h"

#include <cstdint>
#include <map>
#include <mutex>
#include <vector>

class CommandProcessor final : public Video::CommandSink
{
public:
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

private:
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

    std::map<uint64_t, uint32_t> m_containers_by_microcode; // microcode hash -> container address
    std::map<uint64_t, Shader> m_shaders;                   // microcode hash -> shader
    uint64_t m_vs = 0, m_ps = 0;                            // currently loaded shaders
    FrameStats m_frame, m_last_logged;
    uint64_t m_frames = 0;
    uint32_t m_summaries = 0;
};
