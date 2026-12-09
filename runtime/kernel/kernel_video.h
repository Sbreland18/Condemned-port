#pragma once
// Video kernel calls (kernel_video.cpp): hooks for the renderer.

#include <cstdint>
#include <functional>
#include <vector>

namespace Video
{
    struct SwapInfo
    {
        uint64_t index; // 1-based VdSwap number
    };

    // Called on the GPU command-processor thread when it reaches the swap packet that VdSwap
    // put in the command stream, i.e. in GPU order after the frame's rendering commands.
    // Set before the title starts; the headless runner sets none.
    using SwapHandler = std::function<void(const SwapInfo&)>;
    void SetSwapHandler(SwapHandler handler);

    // Called on the title's thread inside VdSwap, after the swap packet is written: the end of
    // frame `index`'s simulation and the start of the next (low-latency markers and the Reflex
    // wait, runtime/gpu/presenter.cpp). Set before the title starts.
    using SwapIssuedHandler = std::function<void(uint64_t index)>;
    void SetSwapIssuedHandler(SwapIssuedHandler handler);

    // Writes the 0x30-byte X_VIDEO_MODE of the presented mode (kernel_video_info.cpp); shared
    // by VdQueryVideoMode and xam's XGetVideoMode.
    void WriteVideoModeForXam(uint32_t mode);

    // Guest GPU register file (CLAUDE.md naming: Xenos register index n lives at guest
    // kRegisterBase + 4n, big-endian). Type-0/1 packets and the title's direct stores write it.
    constexpr uint32_t kRegisterBase = 0x7FC80000;
    constexpr uint32_t kRegisterCount = 0x8000;
    uint32_t ReadRegister(uint32_t index);
    // Registers first..first+count-1 into out (0 past the register file), in one pass.
    void ReadRegisters(uint32_t first, uint32_t count, uint32_t* out);
    void WriteRegister(uint32_t index, uint32_t value);

    // Rendering side of the command processor. The kernel's packet loop executes the packets
    // with CPU-visible effects itself (indirect buffers, register and memory writes, fences,
    // interrupts, waits, predication) and passes every other type-3 packet that is not
    // predicated off to the sink: draws, shader loads, constants. Without a sink (headless
    // runner, "null GPU") those packets are skipped. Called on the command-processor thread.
    class CommandSink
    {
    public:
        virtual ~CommandSink() = default;
        // data[0..count) = the packet's data dwords (host order).
        virtual void ExecutePacket(uint32_t opcode, const uint32_t* data, uint32_t count) = 0;
        // Before a ring-level indirect buffer runs: each shader it loads with IM_LOAD (its own
        // packets and those of the buffers it calls), `dwords` of microcode at `guest`, so the
        // sink can start on it ahead of the draw. Default: nothing.
        virtual void PrefetchShader(bool pixel, uint32_t guest, uint32_t dwords)
        {
            (void)pixel, (void)guest, (void)dwords;
        }
    };
    // Set before the title starts (the sink must outlive the process's GPU use).
    void SetCommandSink(CommandSink* sink);

    // VdSwap calls so far. The frame the title is building is SwapsIssued() + 1, which is also
    // the SwapInfo::index of the swap that ends it.
    uint64_t SwapsIssued();

    // The title's main scene camera of a frame, handed from the game's render thread
    // (patches/scene_camera.cpp) to the renderer, which uses it to export linear depth, normals
    // and motion vectors (runtime/gpu/scene_buffers.h). Matrices are row-major and act on
    // column vectors: clip = world_to_clip * (x, y, z, 1).
    struct SceneCamera
    {
        float world_to_clip[16] = {};
        float view_to_clip[16] = {};
        float eye[3] = {};
    };
    // Game thread: the camera of frame `frame` (SwapsIssued() + 1); replaces an earlier one.
    void SetSceneCamera(uint64_t frame, const SceneCamera& camera);
    // GPU thread, at the frame's swap: false if no camera was set for `frame` (menus, loading
    // screens) or it is too old to be kept.
    bool GetSceneCamera(uint64_t frame, SceneCamera& out);

    // The lights the title shaded the frame's objects with (patches/scene_lights.cpp), for ray
    // tracing (runtime/rt/). The engine lights each object once per light, setting that light's
    // shader parameters from a parameter block: these are the blocks, world space.
    struct SceneLight
    {
        enum class Type : uint8_t { Point, SpotProjector, CubeProjector, SpotProjector2, Directional };
        Type type = Type::Point;
        float position[3] = {};  // world (not for Directional)
        float inv_radius = 0.0f; // fInvLightRadius (not for Directional)
        float colour[3] = {};    // vObjectLightColor
        float direction[3] = {}; // Directional only: vDirectional_Dir
        float transform[16] = {}; // the projector's light transform (projector types), row-major
    };
    // Game thread: a light of frame `frame` (SwapsIssued() + 1), at most kMaxSceneLights each.
    constexpr size_t kMaxSceneLights = 256;
    void AddSceneLight(uint64_t frame, const SceneLight& light);
    // GPU thread, at the frame's swap: the frame's lights (empty if none or too old).
    void GetSceneLights(uint64_t frame, std::vector<SceneLight>& out);
}