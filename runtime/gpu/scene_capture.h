#pragma once
// Scene geometry for ray tracing (Phase 5, docs/phase5-rt.md "Scene geometry"). The renderer
// hands each frame's opaque 3D-scene triangles, in world space, to an observer (runtime/rt/),
// which builds its acceleration structures from them. The raster path does not depend on the
// observer: without one nothing is captured and nothing changes.
//
// How (command_processor_draw.cpp, CaptureDraw): after a scene draw that writes depth without
// blending (triangle lists and strips from the guest's vertex and index buffers), the same
// geometry is drawn once more with the capture variant of its vertex shader
// (ObjectMotionShader::MakeCaptureVariant) and stream output. The variant turns the guest's clip
// position into the world position relative to the eye with the inverse of the frame's scene
// camera (Video::GetSceneCamera), so every scene draw made with that camera lands in one world
// space. Stream output writes each triangle's three vertices (float4, w = 1) one after another,
// strips included, into the frame's capture buffer. A draw seen before in the frame (the same
// shader, vertex and index buffers, count and vertex constants: the scene is drawn in three
// tiles, and objects again for other passes) is not captured again.

#include "kernel_video.h"
#include "rhi.h"

#include <cstdint>
#include <vector>

struct CapturedDraw
{
    uint32_t first_vertex = 0, vertex_count = 0; // in CapturedScene::positions (16 bytes each)
    uint64_t vs = 0, ps = 0;                     // microcode hashes
    bool alpha_test = false;
};

struct CapturedScene
{
    uint64_t frame = 0;              // its VdSwap number
    Rhi::Buffer* positions = nullptr; // float4 per vertex (xyz: world position minus the eye, w = 1)
    uint32_t vertex_count = 0;
    std::vector<CapturedDraw> draws;
    Video::SceneCamera camera;
    float clip_to_world[16] = {};    // clip to eye-relative world, row-major, column vectors
    uint32_t width = 0, height = 0;  // the logical render target (the frame's size)
    Rhi::Texture* frame_texture = nullptr; // the frame as resolved (may be null)
    std::vector<Video::SceneLight> lights; // the frame's lights (Video::GetSceneLights)
};

class SceneObserver
{
public:
    virtual ~SceneObserver() = default;
    // GPU thread, at the frame's swap, while its commands are still being recorded. Returns a
    // texture to present instead of the frame (a debug view), or nullptr.
    virtual Rhi::Texture* OnSceneCaptured(const CapturedScene& scene) = 0;
};
