// Ray tracing scene: acceleration structures from the captured scene geometry, and the debug
// views that check them (rt_scene.h, docs/phase5-rt.md).

#include "rt_scene.h"
#include "log.h"

#include <algorithm>
#include <cstdio>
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
    uint g_View;             // 1 normals, 2 depth, 3 draws, 4 lights
    uint g_DrawCount;        // draws (draws view) or lights (lights view)
    float g_Near;
    float3 g_Pad;
};
RaytracingAccelerationStructure g_Scene : register(t0);
ByteAddressBuffer g_Positions : register(t1);  // float4 per vertex, three per triangle
ByteAddressBuffer g_DrawStarts : register(t2); // draws view: per captured draw, its first triangle;
                                               // lights view: per light five float4 (LoadLight, SpotMask)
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

struct Light
{
    float3 position; // relative to the eye
    float inv_radius;
    float3 colour;
    uint type;       // Video::SceneLight::Type
};

Light LoadLight(uint i)
{
    Light l;
    l.position = asfloat(g_DrawStarts.Load3(i * 80u));
    l.inv_radius = asfloat(g_DrawStarts.Load(i * 80u + 12u));
    l.colour = asfloat(g_DrawStarts.Load3(i * 80u + 16u));
    l.type = g_DrawStarts.Load(i * 80u + 28u);
    return l;
}

// Spot projectors: the projector transform's rows 0, 1 and 3, eye-relative, map a point to
// (u * w, v * w, w), with (u, v) in [0, 1] inside the projected texture and w the distance
// along the light's axis. The texture is not sampled here: a round cone, soft at its edge.
float SpotMask(uint i, float3 p)
{
    const float4 r0 = asfloat(g_DrawStarts.Load4(i * 80u + 32u));
    const float4 r1 = asfloat(g_DrawStarts.Load4(i * 80u + 48u));
    const float4 r3 = asfloat(g_DrawStarts.Load4(i * 80u + 64u));
    const float w = dot(r3.xyz, p) + r3.w;
    if (w <= 0.0)
        return 0.0;
    const float2 uv = float2(dot(r0.xyz, p) + r0.w, dot(r1.xyz, p) + r1.w) / w;
    return 1.0 - smoothstep(0.35, 0.5, length(uv - 0.5));
}

bool Visible(float3 from, float3 to)
{
    RayDesc ray;
    ray.Origin = from;
    ray.Direction = to - from;
    ray.TMin = 0.001;
    ray.TMax = 0.999;
    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> q;
    q.TraceRayInline(g_Scene, RAY_FLAG_NONE, 0xFF, ray);
    q.Proceed();
    return q.CommittedStatus() != COMMITTED_TRIANGLE_HIT;
}

float3 Lights(float3 p, float3 n, float3 dir, float hit_t)
{
    float3 rgb = 0.02;
    for (uint i = 0; i < g_DrawCount; i++)
    {
        const Light l = LoadLight(i);
        if (l.type == 4 || l.inv_radius <= 0.0)
            continue; // directional: not yet
        // A dot at the light, if it is in front of what the ray hit.
        const float t = dot(l.position, dir);
        if (t > 0.0 && t < hit_t && length(l.position - t * dir) < 0.004 * t)
            return saturate(l.colour) * 0.5 + 0.5;
        const float3 to = l.position - p;
        const float d = length(to);
        const float falloff = saturate(1.0 - d * l.inv_radius);
        const float ndotl = dot(n, to / max(d, 1e-4));
        const float mask = (l.type == 1 || l.type == 3) ? SpotMask(i, p) : 1.0;
        if (falloff <= 0.0 || ndotl <= 0.0 || mask <= 0.0)
            continue;
        if (Visible(p + n * 0.05, l.position))
            rgb += l.colour * ndotl * falloff * falloff * mask;
    }
    return rgb;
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
        float3 n = normalize(cross(b - a, c - a));
        n = dot(n, dir) > 0.0 ? -n : n;
        if (g_View == 1)
            rgb = n * 0.5 + 0.5;
        else if (g_View == 4)
            rgb = Lights(dir * q.CommittedRayT(), n, dir, q.CommittedRayT());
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

    // Ray-traced shadows (TraceShadows): one ray per pixel of the query's rectangle, from the
    // position its depth gives toward the light.
    constexpr char kShadowShader[] = R"HLSL(
cbuffer ShadowConstants : register(b0)
{
    float4 g_ClipToWorld[4]; // this frame's clip -> world relative to this frame's eye
    float4 g_EyeShift;       // xyz: this frame's eye - the structures' eye
    float4 g_Light;          // xyz: light position relative to the structures' eye, w: 1 / radius
    uint4 g_Rect;            // left, top, right, bottom (pixels)
    uint4 g_Info;            // x: depth texture index, y: width, z: height
};
RaytracingAccelerationStructure g_Scene : register(t0);
Texture2D<float4> g_Textures[] : register(t0, space10);
RWTexture2D<float4> g_Output : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    const uint2 p = g_Rect.xy + id.xy;
    if (p.x >= g_Rect.z || p.y >= g_Rect.w)
        return;
    float blocked = 0.0;
    const float d = g_Textures[g_Info.x].Load(int3(p, 0)).r;
    if (d < 1.0)
    {
        const float2 ndc = (float2(p) + 0.5) / float2(g_Info.yz) * float2(2.0, -2.0) + float2(-1.0, 1.0);
        const float4 c = float4(ndc, d, 1.0);
        const float4 h = float4(dot(g_ClipToWorld[0], c), dot(g_ClipToWorld[1], c), dot(g_ClipToWorld[2], c), dot(g_ClipToWorld[3], c));
        const float3 view = h.xyz / h.w;
        const float3 pos = view + g_EyeShift.xyz;
        const float3 to = g_Light.xyz - pos;
        const float dist = length(to);
        // Every pixel is traced: the game's light draws reach past 1 / inv_radius (a cut there
        // let the light through shadowed walls).
        if (h.w > 0.0)
        {
            // Start off the surface (depth and the captured triangles differ slightly) and stop
            // short of the light (its own fixture surrounds it).
            const float bias = 1.0 + 0.002 * length(view);
            RayDesc ray;
            ray.Origin = pos;
            ray.Direction = to / dist;
            ray.TMin = bias;
            ray.TMax = max(dist - 12.0, bias);
            RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> q;
            q.TraceRayInline(g_Scene, RAY_FLAG_NONE, 0xFF, ray);
            q.Proceed();
            blocked = q.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? 1.0 : 0.0;
        }
    }
    g_Output[p] = float4(blocked, 0.0, 0.0, 1.0);
}
)HLSL";

    struct ShadowConstants
    {
        float clip_to_world[16];
        float eye_shift[4];
        float light[4];
        uint32_t rect[4];
        uint32_t info[4];
    };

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

namespace
{
    std::string Matrix(const float (&m)[16])
    {
        char text[256];
        snprintf(text, sizeof(text), ", transform %.4f %.4f %.4f %.1f | %.4f %.4f %.4f %.1f | %.4f %.4f %.4f %.1f | %.4f %.4f %.4f %.1f",
                 m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8], m[9], m[10], m[11], m[12], m[13], m[14], m[15]);
        return text;
    }
}

bool RtScene::ParseDebugView(const char* text, DebugView& out)
{
    static const std::pair<const char*, DebugView> kNames[] = {
        {"off", DebugView::Off},     {"normals", DebugView::Normals}, {"depth", DebugView::Depth},
        {"draws", DebugView::Draws}, {"lights", DebugView::Lights}};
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
    {
        m_built = false;
        return nullptr;
    }
    m_built = true;
    for (int i = 0; i < 3; i++)
        m_built_eye[i] = scene.camera.eye[i];
    if ((m_frames++ % 600) == 0)
    {
        LOG_RT(INFO, "Ray tracing: frame %llu, BLAS of %u triangles from %zu draws, TLAS of 1 instance, %zu lights",
               static_cast<unsigned long long>(scene.frame), scene.vertex_count / 3, scene.draws.size(),
               scene.lights.size());
        static const char* const kTypes[] = {"point", "spot projector", "cube projector", "spot projector 2", "directional"};
        for (const Video::SceneLight& l : scene.lights)
            if (l.type == Video::SceneLight::Type::Directional)
                LOG_RT(INFO, "  directional: direction (%.3f, %.3f, %.3f), colour (%.3f, %.3f, %.3f)", l.direction[0],
                       l.direction[1], l.direction[2], l.colour[0], l.colour[1], l.colour[2]);
            else
                LOG_RT(INFO, "  %s: position (%.1f, %.1f, %.1f), radius %.1f, colour (%.3f, %.3f, %.3f)%s",
                       kTypes[size_t(l.type)], l.position[0], l.position[1], l.position[2],
                       l.inv_radius != 0.0f ? 1.0f / l.inv_radius : 0.0f, l.colour[0], l.colour[1], l.colour[2],
                       l.type == Video::SceneLight::Type::Point ? "" : Matrix(l.transform).c_str());
    }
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
    // Draws view: each draw's first triangle. Lights view: the lights, relative to the eye.
    std::vector<uint32_t> data;
    uint32_t count = 0;
    if (m_view == DebugView::Lights)
    {
        for (const Video::SceneLight& l : scene.lights)
        {
            // Position and projector rows relative to the eye (in double: world coordinates are
            // in the thousands).
            float words[20] = {};
            for (int i = 0; i < 3; i++)
                words[i] = float(double(l.position[i]) - double(scene.camera.eye[i]));
            words[3] = l.inv_radius;
            for (int i = 0; i < 3; i++)
                words[4 + i] = l.colour[i];
            const int rows[3] = {0, 1, 3};
            for (int r = 0; r < 3; r++)
            {
                const float* m = &l.transform[rows[r] * 4];
                double t = m[3];
                for (int i = 0; i < 3; i++)
                {
                    words[8 + r * 4 + i] = m[i];
                    t += double(m[i]) * double(scene.camera.eye[i]);
                }
                words[8 + r * 4 + 3] = float(t);
            }
            const size_t at = data.size();
            data.resize(at + 20);
            std::memcpy(&data[at], words, sizeof(words));
            data[at + 7] = uint32_t(l.type);
        }
        count = uint32_t(scene.lights.size());
    }
    else
    {
        for (const CapturedDraw& d : scene.draws)
            data.push_back(d.first_vertex / 3);
        count = uint32_t(scene.draws.size());
    }
    const uint32_t bytes = uint32_t(std::max<size_t>(data.size(), 1) * 4);
    if (m_view_data == nullptr || m_view_data->Size() < bytes)
        m_view_data = m_device.CreateBuffer(std::max<uint32_t>(bytes * 2, 4096), "ray tracing debug view data");
    if (m_view_data == nullptr)
        return nullptr;
    if (!data.empty())
        m_device.UploadBuffer(*m_view_data, 0, data.data(), uint32_t(data.size() * 4));

    ViewConstants c{};
    std::memcpy(c.clip_to_world, scene.clip_to_world, sizeof(c.clip_to_world));
    c.size[0] = scene.width;
    c.size[1] = scene.height;
    c.view = uint32_t(m_view);
    c.draw_count = count;
    // view_to_clip row 2 is (0, 0, a, b): depth = a + b / z, 0 at the near plane z = -b / a.
    const float a = scene.camera.view_to_clip[10], b = scene.camera.view_to_clip[11];
    c.near_plane = a != 0.0f ? -b / a : 1.0f;
    Rhi::ComputeBindings bind;
    bind.constants = &c;
    bind.constants_size = sizeof(c);
    bind.scene = m_tlas.get();
    bind.buffers[0] = scene.positions;
    bind.buffers[1] = m_view_data.get();
    bind.output = m_output.get();
    {
        Rhi::ScopedMarker marker(m_device, "Ray tracing debug view");
        m_device.Dispatch(*m_view_pipeline, bind, (scene.width + 7) / 8, (scene.height + 7) / 8, 1);
    }
    return m_output.get();
}

Rhi::Texture* RtScene::TraceShadows(const ShadowQuery& query)
{
    if (!m_built || m_shadow_failed || query.depth == nullptr || query.rect.right <= query.rect.left ||
        query.rect.bottom <= query.rect.top || query.light.inv_radius <= 0.0f)
        return nullptr;
    if (m_shadow_pipeline == nullptr)
    {
        std::string error;
        m_shadow_pipeline = m_device.CreateComputePipeline(kShadowShader, "ray-traced shadows", error);
        if (m_shadow_pipeline == nullptr)
        {
            LOG_RT(ERROR, "Ray-traced shadows: the compute shader did not build:\n%s", error.c_str());
            m_shadow_failed = true;
            return nullptr;
        }
    }
    const uint32_t width = query.depth->Width(), height = query.depth->Height();
    if (m_shadow_mask == nullptr || m_shadow_mask->Width() != width || m_shadow_mask->Height() != height)
    {
        Rhi::TextureDesc td;
        td.width = width;
        td.height = height;
        td.format = Rhi::Format::R8G8B8A8_UNORM;
        td.unordered_access = true;
        td.name = "ray-traced shadow mask";
        m_shadow_mask = m_device.CreateTexture(td);
        if (m_shadow_mask == nullptr)
        {
            m_shadow_failed = true;
            return nullptr;
        }
    }
    ShadowConstants c{};
    std::memcpy(c.clip_to_world, query.clip_to_world, sizeof(c.clip_to_world));
    for (int i = 0; i < 3; i++)
    {
        c.eye_shift[i] = float(double(query.camera.eye[i]) - m_built_eye[i]);
        c.light[i] = float(double(query.light.position[i]) - m_built_eye[i]);
    }
    c.light[3] = query.light.inv_radius;
    const uint32_t right = std::min(uint32_t(query.rect.right), width), bottom = std::min(uint32_t(query.rect.bottom), height);
    c.rect[0] = uint32_t(std::max(query.rect.left, 0));
    c.rect[1] = uint32_t(std::max(query.rect.top, 0));
    c.rect[2] = right;
    c.rect[3] = bottom;
    if (c.rect[2] <= c.rect[0] || c.rect[3] <= c.rect[1])
        return nullptr;
    c.info[0] = m_device.TextureIndex(*query.depth, Rhi::Swizzle{});
    c.info[1] = width;
    c.info[2] = height;
    Rhi::ComputeBindings bind;
    bind.constants = &c;
    bind.constants_size = sizeof(c);
    bind.scene = m_tlas.get();
    bind.output = m_shadow_mask.get();
    {
        Rhi::ScopedMarker marker(m_device, "Ray-traced shadows");
        m_device.Dispatch(*m_shadow_pipeline, bind, (c.rect[2] - c.rect[0] + 7) / 8, (c.rect[3] - c.rect[1] + 7) / 8, 1);
    }
    if ((m_shadow_queries++ % 3000) == 0)
        LOG_RT(INFO, "Ray-traced shadows: query %llu, light at (%.1f, %.1f, %.1f), rectangle %u,%u-%u,%u of %ux%u",
               static_cast<unsigned long long>(m_shadow_queries), query.light.position[0], query.light.position[1],
               query.light.position[2], c.rect[0], c.rect[1], c.rect[2], c.rect[3], width, height);
    return m_shadow_mask.get();
}
