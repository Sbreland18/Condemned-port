#pragma once
// Ray tracing scene (Phase 5, docs/phase5-rt.md): each frame's captured scene geometry
// (runtime/gpu/scene_capture.h) becomes a bottom-level acceleration structure (all opaque
// triangles, world space relative to the eye, rebuilt every frame) under a one-instance
// top-level structure. Everything goes through the RHI (rhi.h, Rhi::AccelerationStructure);
// the D3D12 calls are in runtime/gpu/d3d12/.
//
// Debug views (--rt-view, CLAUDE.md §8): a compute pass traces one ray per pixel from the eye
// through the scene and shows what it hit, to compare with the rasterised frame:
//   normals  the hit triangle's world normal, facing the eye, as n * 0.5 + 0.5 (the scene
//            buffers' normals view, --scene-view normals, uses the same colours)
//   depth    view distance on the scene buffers' log scale (white at the near plane, black at
//            4096 units and for misses)
//   draws    a colour per captured draw (which triangles came from which draw)
//   lights   the frame's lights (Video::SceneLight) on the traced geometry, with traced
//            shadows: each light but the directional one lights what it reaches within its
//            radius, NdotL and a (1 - d / radius)^2 falloff, spot projectors in a round cone
//            (their textures are not sampled), plus a dot at each light's position; to check
//            the light list against the frame

#include "rhi.h"
#include "scene_capture.h"

#include <memory>

class RtScene final : public SceneObserver
{
public:
    enum class DebugView : uint8_t { Off, Normals, Depth, Draws, Lights };
    static bool ParseDebugView(const char* text, DebugView& out);

    // device must outlive this; false (logged) if it has no ray tracing.
    explicit RtScene(Rhi::Device& device) : m_device(device) {}
    bool Available() const { return m_device.RayTracingSupported(); }
    void SetDebugView(DebugView view) { m_view = view; }

    Rhi::Texture* OnSceneCaptured(const CapturedScene& scene) override;
    // Ray-traced shadows: rays from each pixel of the rectangle to the light, through the last
    // frame's acceleration structures (this frame's are built at its swap, after its lights
    // are drawn), so moving objects' shadows are one frame late.
    Rhi::Texture* TraceShadows(const TraceQuery& query) override;
    // Ray-traced ambient occlusion: per pixel of the rectangle, how open its hemisphere is.
    Rhi::Texture* TraceAmbientOcclusion(const TraceQuery& query) override;

private:
    Rhi::Texture* DrawDebugView(const CapturedScene& scene);

    Rhi::Device& m_device;
    DebugView m_view = DebugView::Off;
    std::unique_ptr<Rhi::AccelerationStructure> m_blas, m_blas_alpha, m_tlas; // opaque (mask 1), alpha-tested (2)
    std::vector<uint32_t> m_geometry_starts; // per instance's geometries: the first triangle in the positions
    std::unique_ptr<Rhi::Buffer> m_view_data; // Draws view: each draw's first triangle; Lights view: the lights
    std::unique_ptr<Rhi::ComputePipeline> m_view_pipeline;
    bool m_view_failed = false;
    std::unique_ptr<Rhi::Texture> m_output;
    uint64_t m_frames = 0;
    // The last built structures: whether there are any, and the eye their positions are
    // relative to.
    bool m_built = false;
    double m_built_eye[3] = {};
    // A compute pass over a rectangle of the scene's depth (TraceShadows, TraceAmbientOcclusion).
    struct TracePass
    {
        std::unique_ptr<Rhi::ComputePipeline> pipeline;
        bool failed = false;
        std::unique_ptr<Rhi::Texture> output;
        uint64_t queries = 0;
    } m_shadow_pass, m_ao_pass;
    Rhi::Texture* RunTrace(TracePass& pass, const char* name, const char* shader, const TraceQuery& query,
                           const float (&params)[4]);
};
