// Ray tracing scene: acceleration structures from the captured scene geometry, and the debug
// views that check them (rt_scene.h, docs/phase5-rt.md).

#include "rt_scene.h"
#include "log.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

namespace
{
    // One ray per pixel from the eye (the origin: positions are relative to it).
    constexpr char kViewShader[] = R"HLSL(
cbuffer ViewConstants : register(b0)
{
    float4 g_ClipToWorld[4]; // clip -> eye-relative world (homogeneous)
    uint2 g_Size;
    uint g_View;             // 1 normals, 2 depth, 3 draws
    uint g_DrawCount;
    float g_Near;
    float3 g_Pad;
};
RaytracingAccelerationStructure g_Scene : register(t0);
ByteAddressBuffer g_Positions : register(t1);  // float4 per vertex, three per triangle
ByteAddressBuffer g_DrawStarts : register(t2); // per captured draw: its first triangle
RWTexture2D<float4> g_Output : register(u0);

float3 Direction(float2 ndc)
{
    float4 c = float4(ndc, 0.5, 1.0);
    float4 p = float4(dot(g_ClipToWorld[0], c), dot(g_ClipToWorld[1], c), dot(g_ClipToWorld[2], c), dot(g_ClipToWorld[3], c));
    return normalize(p.xyz / p.w);
}

float3 HashColour(uint i)
{
    i = i * 747796405u + 2891336453u;
    uint w = ((i >> ((i >> 28u) + 4u)) ^ i) * 277803737u;
    w = (w >> 22u) ^ w;
    return float3(w & 255u, (w >> 8u) & 255u, (w >> 16u) & 255u) / 255.0 * 0.8 + 0.2;
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= g_Size.x || id.y >= g_Size.y)
        return;
    const float2 ndc = (float2(id.xy) + 0.5) / float2(g_Size) * float2(2.0, -2.0) + float2(-1.0, 1.0);
    const float3 dir = Direction(ndc);
    RayDesc ray;
    ray.Origin = 0.0;
    ray.Direction = dir;
    ray.TMin = 0.0;
    ray.TMax = 1e7;
    RayQuery<RAY_FLAG_FORCE_OPAQUE> q;
    q.TraceRayInline(g_Scene, RAY_FLAG_NONE, 0xFF, ray);
    q.Proceed();
    float3 rgb = 0.0;
    if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        const uint prim = q.CommittedPrimitiveIndex();
        const float3 a = asfloat(g_Positions.Load3(prim * 48u));
        const float3 b = asfloat(g_Positions.Load3(prim * 48u + 16u));
        const float3 c = asfloat(g_Positions.Load3(prim * 48u + 32u));
        if (g_View == 1)
        {
            float3 n = normalize(cross(b - a, c - a));
            rgb = (dot(n, dir) > 0.0 ? -n : n) * 0.5 + 0.5;
        }
        else if (g_View == 2)
        {
            const float z = q.CommittedRayT() * dot(dir, Direction(0.0));
            const float nearz = max(g_Near, 1e-3);
            rgb = 1.0 - saturate(log2(max(z, nearz) / nearz) / log2(4096.0 / nearz));
        }
        else
        {
            uint lo = 0, hi = g_DrawCount; // the last draw whose first triangle is <= prim
            while (hi - lo > 1)
            {
                const uint mid = (lo + hi) / 2;
                if (g_DrawStarts.Load(mid * 4u) <= prim)
                    lo = mid;
                else
                    hi = mid;
            }
            rgb = HashColour(lo);
        }
    }
    g_Output[id.xy] = float4(rgb, 1.0);
}
)HLSL";

    struct ViewConstants
    {
        float clip_to_world[16];
        uint32_t size[2];
        uint32_t view;
        uint32_t draw_count;
        float near_plane;
        float pad[3];
    };
}

bool RtScene::ParseDebugView(const char* text, DebugView& out)
{
    static const std::pair<const char*, DebugView> kNames[] = {
        {"off", DebugView::Off}, {"normals", DebugView::Normals}, {"depth", DebugView::Depth}, {"draws", DebugView::Draws}};
    for (const auto& [name, view] : kNames)
        if (_stricmp(text, name) == 0)
        {
            out = view;
            return true;
        }
    return false;
}

Rhi::Texture* RtScene::OnSceneCaptured(const CapturedScene& scene)
{
    if (!m_device.RayTracingSupported() || scene.positions == nullptr || scene.vertex_count < 3)
        return nullptr;
    if (m_blas == nullptr)
    {
        m_blas = m_device.CreateAccelerationStructure("scene BLAS");
        m_tlas = m_device.CreateAccelerationStructure("scene TLAS");
        if (m_blas == nullptr || m_tlas == nullptr)
            return nullptr;
    }
    // The whole frame's geometry in one bottom-level structure, rebuilt every frame: positions
    // are re-captured each frame (animated and skinned meshes, and the eye moves the origin).
    Rhi::RayGeometry geometry;
    geometry.vertices = scene.positions;
    geometry.vertex_count = scene.vertex_count;
    if (!m_device.BuildBottomLevel(*m_blas, {geometry}, true))
        return nullptr;
    Rhi::RayInstance instance;
    instance.blas = m_blas.get();
    if (!m_device.BuildTopLevel(*m_tlas, {instance}))
        return nullptr;
    if ((m_frames++ % 600) == 0)
        LOG_RT(INFO, "Ray tracing: frame %llu, BLAS of %u triangles from %zu draws, TLAS of 1 instance",
               static_cast<unsigned long long>(scene.frame), scene.vertex_count / 3, scene.draws.size());
    return m_view != DebugView::Off ? DrawDebugView(scene) : nullptr;
}

Rhi::Texture* RtScene::DrawDebugView(const CapturedScene& scene)
{
    if (m_view_failed)
        return nullptr;
    if (m_view_pipeline == nullptr)
    {
        std::string error;
        m_view_pipeline = m_device.CreateComputePipeline(kViewShader, "ray tracing debug view", error);
        if (m_view_pipeline == nullptr)
        {
            LOG_RT(ERROR, "Ray tracing debug view: the compute shader did not build:\n%s", error.c_str());
            m_view_failed = true;
            return nullptr;
        }
    }
    if (m_output == nullptr || m_output->Width() != scene.width || m_output->Height() != scene.height)
    {
        Rhi::TextureDesc td;
        td.width = scene.width;
        td.height = scene.height;
        td.format = Rhi::Format::R8G8B8A8_UNORM;
        td.unordered_access = true;
        td.name = "ray tracing debug view";
        m_output = m_device.CreateTexture(td);
        if (m_output == nullptr)
        {
            m_view_failed = true;
            return nullptr;
        }
    }
    // Draws view: each draw's first triangle.
    std::vector<uint32_t> starts(scene.draws.size());
    for (size_t i = 0; i < scene.draws.size(); i++)
        starts[i] = scene.draws[i].first_vertex / 3;
    const uint32_t bytes = uint32_t(std::max<size_t>(starts.size(), 1) * 4);
    if (m_draw_ids == nullptr || m_draw_ids->Size() < bytes)
        m_draw_ids = m_device.CreateBuffer(std::max<uint32_t>(bytes * 2, 4096), "ray tracing draw starts");
    if (m_draw_ids == nullptr)
        return nullptr;
    if (!starts.empty())
        m_device.UploadBuffer(*m_draw_ids, 0, starts.data(), uint32_t(starts.size() * 4));

    ViewConstants c{};
    std::memcpy(c.clip_to_world, scene.clip_to_world, sizeof(c.clip_to_world));
    c.size[0] = scene.width;
    c.size[1] = scene.height;
    c.view = uint32_t(m_view);
    c.draw_count = uint32_t(scene.draws.size());
    // view_to_clip row 2 is (0, 0, a, b): depth = a + b / z, 0 at the near plane z = -b / a.
    const float a = scene.camera.view_to_clip[10], b = scene.camera.view_to_clip[11];
    c.near_plane = a != 0.0f ? -b / a : 1.0f;
    Rhi::ComputeBindings bind;
    bind.constants = &c;
    bind.constants_size = sizeof(c);
    bind.scene = m_tlas.get();
    bind.buffers[0] = scene.positions;
    bind.buffers[1] = m_draw_ids.get();
    bind.output = m_output.get();
    {
        Rhi::ScopedMarker marker(m_device, "Ray tracing debug view");
        m_device.Dispatch(*m_view_pipeline, bind, (scene.width + 7) / 8, (scene.height + 7) / 8, 1);
    }
    return m_output.get();
}
