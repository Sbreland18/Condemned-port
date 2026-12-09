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

#include "rhi.h"
#include "scene_capture.h"

#include <memory>

class RtScene final : public SceneObserver
{
public:
    enum class DebugView : uint8_t { Off, Normals, Depth, Draws };
    static bool ParseDebugView(const char* text, DebugView& out);

    // device must outlive this; false (logged) if it has no ray tracing.
    explicit RtScene(Rhi::Device& device) : m_device(device) {}
    bool Available() const { return m_device.RayTracingSupported(); }
    void SetDebugView(DebugView view) { m_view = view; }

    Rhi::Texture* OnSceneCaptured(const CapturedScene& scene) override;

private:
    Rhi::Texture* DrawDebugView(const CapturedScene& scene);

    Rhi::Device& m_device;
    DebugView m_view = DebugView::Off;
    std::unique_ptr<Rhi::AccelerationStructure> m_blas, m_tlas;
    std::unique_ptr<Rhi::Buffer> m_draw_ids; // per triangle: its draw's index (Draws view)
    std::unique_ptr<Rhi::ComputePipeline> m_view_pipeline;
    bool m_view_failed = false;
    std::unique_ptr<Rhi::Texture> m_output;
    uint64_t m_frames = 0;
};
