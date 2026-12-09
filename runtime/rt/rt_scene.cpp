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
    uint g_GeometryTable;    // byte offset in g_DrawStarts of the geometries' first triangles
    float2 g_Pad;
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
    const float3 dir = Direction(ndc) * (g_View == 6 ? -1.0 : 1.0); // behind: the cache view mirrored
    RayDesc ray;
    ray.Origin = 0.0;
    ray.Direction = dir;
    ray.TMin = 0.0;
    ray.TMax = 1e7;
    RayQuery<RAY_FLAG_FORCE_OPAQUE> q;
    // The cache view sees only the kept static geometry (instance mask 4, RtScene's static
    // cache); the others the frame's own (1 opaque, 2 alpha-tested), whose hits they look up.
    q.TraceRayInline(g_Scene, RAY_FLAG_NONE, g_View >= 5 ? 4 : 3, ray);
    q.Proceed();
    float3 rgb = 0.0;
    if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT && g_View >= 5)
    {
        // Kept geometry (its triangles are not in g_Positions): the depth view's scale, in orange.
        const float z = q.CommittedRayT() * abs(dot(dir, Direction(0.0)));
        const float nearz = max(g_Near, 1e-3);
        rgb = float3(1.0, 0.6, 0.2) * (1.0 - saturate(log2(max(z, nearz) / nearz) / log2(4096.0 / nearz)));
    }
    else if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        // The triangle's index in g_Positions: its geometry's first triangle (a table indexed
        // by the instance's ID plus the geometry's index) plus its index in the geometry.
        const uint prim = g_DrawStarts.Load(g_GeometryTable + (q.CommittedInstanceID() + q.CommittedGeometryIndex()) * 4u) +
                          q.CommittedPrimitiveIndex();
        const float3 a = asfloat(g_Positions.Load3(prim * 96u)); // 32 bytes per vertex (Rhi::kCapturedVertexBytes)
        const float3 b = asfloat(g_Positions.Load3(prim * 96u + 32u));
        const float3 c = asfloat(g_Positions.Load3(prim * 96u + 64u));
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

    // ReSTIR GI (docs/phase5-rt.md "ReSTIR GI"): the GI shader's helpers (kGiShader up to its
    // main) with one of these mains. A reservoir is three float4 per pixel:
    //   A: the sample's position (relative to its frame's camera eye), W (its weight)
    //   B: the light it sends towards the pixel (albedo there times its direct light), M (count)
    //   C: the pixel's own position (relative to the camera eye), its normal packed
    constexpr char kRestirCommon[] = R"HLSL(
RWTexture2D<float4> g_ReservoirA : register(u1);
RWTexture2D<float4> g_ReservoirB : register(u2);
RWTexture2D<float4> g_ReservoirC : register(u3);
static const float kPi = 3.14159265;

float Luminance(float3 c) { return dot(c, float3(0.299, 0.587, 0.114)); }
float Random(inout uint state)
{
    state = Hash(state + 0x9E3779B9u);
    return float(state & 0xFFFFFF) / 16777216.0;
}
// A unit normal as one float, exact in 32 bits: octahedral, 10 bits a component (0: none).
float PackNormal(float3 n)
{
    n /= abs(n.x) + abs(n.y) + abs(n.z);
    float2 o = n.z >= 0.0 ? n.xy : (1.0 - abs(n.yx)) * float2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    const uint2 q = uint2(round(saturate(o * 0.5 + 0.5) * 1022.0)) + 1u;
    return float(q.x * 1024u + q.y);
}
float3 UnpackNormal(float v)
{
    const uint u = uint(v);
    const float2 o = (float2(u / 1024u, u % 1024u) - 1.0) / 1022.0 * 2.0 - 1.0;
    float3 n = float3(o, 1.0 - abs(o.x) - abs(o.y));
    if (n.z < 0.0)
        n.xy = (1.0 - abs(n.yx)) * float2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    return normalize(n);
}
// The surface at pixel p: position (relative to the camera eye) in c, false if none.
bool Surface(int2 p, out float4 c, out float3 n)
{
    n = 0.0;
    c = ViewPos(p);
    if (c.w <= 0.0)
        return false;
    const float4 l = ViewPos(p + int2(-1, 0)), r = ViewPos(p + int2(1, 0));
    const float4 u = ViewPos(p + int2(0, -1)), d = ViewPos(p + int2(0, 1));
    const float3 dx = l.w > 0.0 && (r.w == 0.0 || length(c.xyz - l.xyz) < length(r.xyz - c.xyz)) ? c.xyz - l.xyz : r.xyz - c.xyz;
    const float3 dy = u.w > 0.0 && (d.w == 0.0 || length(c.xyz - u.xyz) < length(d.xyz - c.xyz)) ? c.xyz - u.xyz : d.xyz - c.xyz;
    n = cross(dy, dx);
    if (dot(n, n) <= 0.0)
        return false;
    n = normalize(n);
    if (dot(n, c.xyz) > 0.0)
        n = -n;
    return true;
}
// The sample (position x, light L) as seen from the pixel at c with normal n: its target
// weight (the light's luminance times the cosine).
float Target(float3 x, float3 L, float3 c, float3 n)
{
    const float3 d = x - c;
    const float len = length(d);
    return len > 0.0 ? Luminance(L) * max(dot(n, d / len), 0.0) : 0.0;
}
struct Reservoir
{
    float3 x, L;
    float w_sum, M;
};
// Streams in a sample of weight w (already target * W * M), keeping it with probability w / sum.
void Add(inout Reservoir r, float3 x, float3 L, float w, float M, inout uint rng)
{
    r.w_sum += w;
    r.M += M;
    if (w > 0.0 && Random(rng) * r.w_sum < w)
    {
        r.x = x;
        r.L = L;
    }
}
)HLSL";

    // Pass 1: a new sample per pixel (one cosine ray, its hit lit by one of the engine's lights),
    // merged with the pixel's reservoir of the previous frame where the surface is the same.
    constexpr char kRestirSampleMain[] = R"HLSL(
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    const int2 p = int2(g_Rect.xy + id.xy);
    if (p.x >= int(g_Rect.z) || p.y >= int(g_Rect.w))
        return;
    float open = 1.0;
    float3 texture = -1.0; // none
    float4 A = 0.0, B = 0.0, C = 0.0;
    float4 c;
    float3 n;
    if (Surface(p, c, n))
    {
        float3 colour;
        const bool textured = PixelTexture(c.xyz, colour);
        const float3 t = normalize(abs(n.z) < 0.9 ? cross(n, float3(0, 0, 1)) : cross(n, float3(1, 0, 0)));
        const float3 b = cross(n, t);
        const float3 origin = c.xyz + g_EyeShift.xyz + n * (0.5 + 0.001 * length(c.xyz));
        uint rng = Hash(uint(p.x) * 1973u + uint(p.y) * 9277u + g_Info.w * 26699u);
        if (g_Params.w > 0.0)
        {
            // Ambient occlusion, as the GI pass's (a fixed spiral per pixel).
            const uint rays = uint(g_Params.y);
            const float rotate = float(Hash(uint(p.x) * 1973u + uint(p.y) * 9277u) & 0xFFFF) / 65536.0;
            float blocked = 0.0;
            for (uint i = 0; i < rays; i++)
            {
                const float v = (float(i) + 0.5) / float(rays);
                const float phi = 6.2831853 * frac(float(i) * 0.618034 + rotate);
                const float s = sqrt(v);
                RayDesc ray;
                ray.Origin = origin;
                ray.Direction = t * (cos(phi) * s) + b * (sin(phi) * s) + n * sqrt(1.0 - v);
                ray.TMin = 0.0;
                ray.TMax = g_Params.x;
                RayQuery<RAY_FLAG_FORCE_OPAQUE> q;
                q.TraceRayInline(g_Scene, RAY_FLAG_NONE, kSolidMask, ray);
                q.Proceed();
                if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
                    blocked += 1.0 - q.CommittedRayT() / g_Params.x;
            }
            open = 1.0 - blocked / float(rays);
        }
        if (textured)
        {
            texture = colour;
            Reservoir r;
            r.x = 0.0;
            r.L = 0.0;
            r.w_sum = 0.0;
            r.M = 0.0;
            // The new sample: a cosine-distributed ray (pdf cos / pi).
            const float v = Random(rng), phi = 6.2831853 * Random(rng);
            const float3 dir = t * (cos(phi) * sqrt(v)) + b * (sin(phi) * sqrt(v)) + n * sqrt(1.0 - v);
            RayDesc ray;
            ray.Origin = origin;
            ray.Direction = dir;
            ray.TMin = 0.0;
            ray.TMax = g_Params.z;
            RayQuery<RAY_FLAG_FORCE_OPAQUE> q;
            q.TraceRayInline(g_Scene, RAY_FLAG_NONE, kOpaqueMask, ray);
            q.Proceed();
            float3 x = 0.0, L = 0.0;
            if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
            {
                const float hit_t = q.CommittedRayT();
                const uint prim = Prim(q.CommittedInstanceID(), q.CommittedGeometryIndex(), q.CommittedPrimitiveIndex());
                const uint4 draw = FindDraw(prim);
                if ((draw.w & 1u) != 0u)
                {
                    const float3 pa = Corner(prim, 0);
                    float3 hn = normalize(cross(Corner(prim, 1) - pa, Corner(prim, 2) - pa));
                    if (dot(hn, dir) > 0.0)
                        hn = -hn;
                    const float3 albedo = SampleDraw(prim, draw, q.CommittedTriangleBarycentrics(), hit_t * 0.5).rgb;
                    L = albedo * DirectLight(origin + dir * hit_t, hn, Random(rng));
                    x = origin + dir * hit_t - g_EyeShift.xyz;
                }
            }
            const float cosine = max(dot(n, dir), 1e-4);
            Add(r, x, L, Target(x, L, c.xyz, n) / (cosine / kPi), 1.0, rng);
            // The previous frame's reservoir of the same surface.
            if (g_PrevShift.w > 0.0)
            {
                const float4 h = float4(c.xyz, 1.0);
                const float4 pc = float4(dot(g_PrevClip[0], h), dot(g_PrevClip[1], h), dot(g_PrevClip[2], h), dot(g_PrevClip[3], h));
                if (pc.w > 0.0)
                {
                    const float2 ndc = pc.xy / pc.w;
                    const int2 q = int2(floor(float2(ndc.x + 1.0, 1.0 - ndc.y) * 0.5 * float2(g_Info.yz)));
                    if (all(q >= 0) && all(q < int2(g_Info.yz)))
                    {
                        const float4 pC = g_Textures[g_Reservoirs.z].Load(int3(q, 0));
                        const float3 there = pC.xyz + g_PrevShift.xyz;
                        if (pC.w > 0.0 && length(there - c.xyz) < 1.0 + 0.02 * length(c.xyz) && dot(UnpackNormal(pC.w), n) > 0.9)
                        {
                            const float4 pA = g_Textures[g_Reservoirs.x].Load(int3(q, 0));
                            const float4 pB = g_Textures[g_Reservoirs.y].Load(int3(q, 0));
                            const float M = min(pB.w, float(g_Reuse.z));
                            const float3 px = pA.xyz + g_PrevShift.xyz;
                            Add(r, px, pB.rgb, Target(px, pB.rgb, c.xyz, n) * pA.w * M, M, rng);
                        }
                    }
                }
            }
            const float target = Target(r.x, r.L, c.xyz, n);
            A = float4(r.x, target > 0.0 ? r.w_sum / (r.M * target) : 0.0);
            B = float4(r.L, r.M);
            C = float4(c.xyz, PackNormal(n));
        }
    }
    g_Output[p] = float4(texture, open);
    g_ReservoirA[p] = A;
    g_ReservoirB[p] = B;
    g_ReservoirC[p] = C;
}
)HLSL";

    // Pass 2: each pixel's reservoir merged with a few neighbours' on the same surface, its
    // sample checked for visibility, and the light it brings: texture * L * cos / pi * W.
    constexpr char kRestirResolveMain[] = R"HLSL(
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    const int2 p = int2(g_Rect.xy + id.xy);
    if (p.x >= int(g_Rect.z) || p.y >= int(g_Rect.w))
        return;
    const float4 info = g_Textures[g_Reservoirs.w].Load(int3(p, 0));
    const float4 C = g_Textures[g_Reservoirs.z].Load(int3(p, 0));
    if (info.r < 0.0 || C.w <= 0.0)
    {
        g_Output[p] = float4(0.0, 0.0, 0.0, info.a);
        return;
    }
    const float3 c = C.xyz, n = UnpackNormal(C.w);
    uint rng = Hash(uint(p.x) * 7919u + uint(p.y) * 104729u + g_Info.w * 15485863u);
    Reservoir r;
    r.x = 0.0;
    r.L = 0.0;
    r.w_sum = 0.0;
    r.M = 0.0;
    {
        const float4 a = g_Textures[g_Reservoirs.x].Load(int3(p, 0)), b = g_Textures[g_Reservoirs.y].Load(int3(p, 0));
        Add(r, a.xyz, b.rgb, Target(a.xyz, b.rgb, c, n) * a.w * b.w, b.w, rng);
    }
    for (uint k = 0; k < g_Reuse.x; k++)
    {
        const float radius = float(g_Reuse.y) * sqrt(Random(rng)), angle = 6.2831853 * Random(rng);
        const int2 q = p + int2(round(float2(cos(angle), sin(angle)) * radius));
        if (any(q < int2(g_Rect.xy)) || any(q >= int2(g_Rect.zw)) || all(q == p))
            continue;
        const float4 qC = g_Textures[g_Reservoirs.z].Load(int3(q, 0));
        if (qC.w <= 0.0 || abs(dot(n, qC.xyz - c)) > 1.0 + 0.01 * length(c) || dot(UnpackNormal(qC.w), n) < 0.9)
            continue;
        const float4 a = g_Textures[g_Reservoirs.x].Load(int3(q, 0)), b = g_Textures[g_Reservoirs.y].Load(int3(q, 0));
        Add(r, a.xyz, b.rgb, Target(a.xyz, b.rgb, c, n) * a.w * b.w, b.w, rng);
    }
    float3 bounce = 0.0;
    const float target = Target(r.x, r.L, c, n);
    if (target > 0.0)
    {
        const float W = r.w_sum / (r.M * target);
        // Visible from here? (A neighbour's sample may be behind something.) Stops short of
        // the sample's surface.
        const float3 origin = c + g_EyeShift.xyz + n * (0.5 + 0.001 * length(c));
        const float3 to = r.x + g_EyeShift.xyz - origin;
        const float d = length(to);
        RayDesc ray;
        ray.Origin = origin;
        ray.Direction = to / max(d, 1e-4);
        ray.TMin = 0.0;
        ray.TMax = max(d - 1.0, 0.0);
        RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> q;
        q.TraceRayInline(g_Scene, RAY_FLAG_NONE, kSolidMask, ray);
        q.Proceed();
        if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT)
            bounce = info.rgb * r.L * (max(dot(n, ray.Direction), 0.0) / kPi * W);
    }
    g_Output[p] = float4(bounce, info.a);
}
)HLSL";

    // Static geometry cache: each captured draw's bounds (RtScene::RequestBounds), one group per draw.
    constexpr char kBoundsShader[] = R"HLSL(
cbuffer BoundsConstants : register(b0)
{
    uint4 g_Count; // x: draws
};
ByteAddressBuffer g_Vertices : register(t1); // the capture's: float4 position, float4 TEXCOORD0
ByteAddressBuffer g_Ranges : register(t2);   // per draw: uint2 (first vertex, vertex count)
RWTexture2D<float4> g_Output : register(u0); // per draw: min at (2i, 0), max at (2i + 1, 0)
groupshared float3 s_lo[64], s_hi[64];

[numthreads(64, 1, 1)]
void main(uint3 group : SV_GroupID, uint t : SV_GroupIndex)
{
    if (group.x >= g_Count.x)
        return;
    const uint2 r = g_Ranges.Load2(group.x * 8u);
    float3 lo = 1e30, hi = -1e30;
    for (uint i = t; i < r.y; i += 64u)
    {
        const float3 p = asfloat(g_Vertices.Load3((r.x + i) * 32u));
        lo = min(lo, p);
        hi = max(hi, p);
    }
    s_lo[t] = lo;
    s_hi[t] = hi;
    GroupMemoryBarrierWithGroupSync();
    for (uint s = 32u; s > 0u; s >>= 1)
    {
        if (t < s)
        {
            s_lo[t] = min(s_lo[t], s_lo[t + s]);
            s_hi[t] = max(s_hi[t], s_hi[t + s]);
        }
        GroupMemoryBarrierWithGroupSync();
    }
    if (t == 0u)
    {
        g_Output[uint2(group.x * 2u, 0)] = float4(s_lo[0], 1.0);
        g_Output[uint2(group.x * 2u + 1u, 0)] = float4(s_hi[0], 1.0);
    }
}
)HLSL";

    // Hit-table helpers for the trace shaders that read it (kShadowShader, kGiShader; spliced
    // in at HIT_HELPERS by Source): they use g_TableInfo, g_Vertices, g_Table, g_Textures and
    // g_Samplers, which those shaders declare.
    constexpr char kHitHelpers[] = R"HLSL(
// The draw a triangle came from: uint4 (first triangle, texture, sampler, flags).
uint4 FindDraw(uint prim)
{
    uint lo = 0, hi = g_TableInfo.x; // the last draw whose first triangle is <= prim
    while (hi - lo > 1u)
    {
        const uint mid = (lo + hi) / 2u;
        if (g_Table.Load((g_TableInfo.y + mid * 4u) * 4u) <= prim)
            lo = mid;
        else
            hi = mid;
    }
    return g_Table.Load4((g_TableInfo.y + lo * 4u) * 4u);
}
uint Prim(uint instance, uint geometry, uint primitive)
{
    return g_Table.Load((instance + geometry) * 4u) + primitive;
}
float3 Corner(uint prim, uint i) { return asfloat(g_Vertices.Load3(prim * 96u + i * 32u)); }
// The draw's texture at barycentrics bary of triangle prim, for a footprint of spread units.
float4 SampleDraw(uint prim, uint4 draw, float2 bary, float spread)
{
    const float2 ta = asfloat(g_Vertices.Load2(prim * 96u + 16u)), tb = asfloat(g_Vertices.Load2(prim * 96u + 48u)),
                 tc = asfloat(g_Vertices.Load2(prim * 96u + 80u));
    const float3 pa = Corner(prim, 0), pb = Corner(prim, 1), pc = Corner(prim, 2);
    Texture2D<float4> texture = g_Textures[draw.y];
    uint w, h;
    texture.GetDimensions(w, h);
    const float2 e1 = (tb - ta) * float2(w, h), e2 = (tc - ta) * float2(w, h);
    const float texels = abs(e1.x * e2.y - e1.y * e2.x) / max(length(cross(pb - pa, pc - pa)), 1e-6);
    const float level = 0.5 * log2(max(texels * spread * spread, 1.0));
    return texture.SampleLevel(g_Samplers[draw.z], ta + bary.x * (tb - ta) + bary.y * (tc - ta), level);
}

)HLSL";

    // shader with kHitHelpers in place of its HIT_HELPERS line.
    std::string Source(const char* shader)
    {
        std::string s(shader);
        const size_t at = s.find("HIT_HELPERS\n");
        if (at != std::string::npos)
            s.replace(at, 12, kHitHelpers);
        return s;
    }

    // Ray-traced shadows (TraceShadows): one ray per pixel of the query's rectangle, from the
    // position its depth gives toward the light.
    constexpr char kShadowShader[] = R"HLSL(
// Instance masks (RtScene::OnSceneCaptured): opaque geometry 1, alpha-tested 2. Shadow and
// occlusion rays see only the opaque (an alpha-tested surface, the chain-link fence or the
// litter on the ground, would be solid).
static const uint kOpaqueMask = 1;
static const uint kAlphaTestedMask = 2;
static const uint kSolidMask = 1 | 4; // the frame's opaque geometry and the kept static geometry (RtScene's cache)
cbuffer TraceConstants : register(b0)
{
    float4 g_ClipToWorld[4]; // this frame's clip -> world relative to this frame's eye
    float4 g_EyeShift;       // xyz: this frame's eye - the structures' eye
    float4 g_Light;          // xyz: light position relative to the structures' eye, w: 1 / radius
    uint4 g_Rect;            // left, top, right, bottom (pixels)
    uint4 g_Info;            // x: depth texture index, y: width, z: height, w: frame
    uint4 g_TableInfo;       // the hit table (x: draws, 0 if there is none; y: where they start)
    float4 g_Footprint;
};
RaytracingAccelerationStructure g_Scene : register(t0);
ByteAddressBuffer g_Vertices : register(t1);
ByteAddressBuffer g_Table : register(t2);
Texture2D<float4> g_Textures[] : register(t0, space10);
SamplerState g_Samplers[] : register(s0, space11);
RWTexture2D<float4> g_Output : register(u0);

HIT_HELPERS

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
            q.TraceRayInline(g_Scene, RAY_FLAG_NONE, kSolidMask, ray);
            q.Proceed();
            blocked = q.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? 1.0 : 0.0;
            // Alpha-tested geometry (the chain-link fence, the litter): it blocks where its
            // texture's alpha passes (0.5; the draw's own threshold is not captured), so its
            // holes let the light through.
            if (blocked == 0.0 && g_TableInfo.x > 0)
            {
                RayQuery<RAY_FLAG_FORCE_NON_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> a;
                a.TraceRayInline(g_Scene, RAY_FLAG_NONE, kAlphaTestedMask, ray);
                while (a.Proceed())
                {
                    const uint prim = Prim(a.CandidateInstanceID(), a.CandidateGeometryIndex(), a.CandidatePrimitiveIndex());
                    const uint4 draw = FindDraw(prim);
                    if ((draw.w & 1u) == 0u || SampleDraw(prim, draw, a.CandidateTriangleBarycentrics(), 1.0).a >= 0.5)
                        a.CommitNonOpaqueTriangleHit();
                }
                blocked = a.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? 1.0 : 0.0;
            }
        }
    }
    g_Output[p] = float4(blocked, 0.0, 0.0, 1.0);
}
)HLSL";

    // Ray-traced ambient occlusion (TraceAmbientOcclusion): from the position each pixel's
    // depth gives, rays over the hemisphere about the normal (from the neighbours' positions);
    // red: the fraction of the hemisphere open within the radius, nearer hits weighing more.
    constexpr float kAoRadius = 48.0f; // world units
    constexpr uint32_t kAoRays = 12;
    constexpr char kAoShader[] = R"HLSL(
static const uint kSolidMask = 1 | 4; // as the shadow shader's
cbuffer TraceConstants : register(b0)
{
    float4 g_ClipToWorld[4];
    float4 g_EyeShift;
    float4 g_Params; // x: radius, y: rays
    uint4 g_Rect;
    uint4 g_Info;    // x: depth texture index, y: width, z: height, w: frame
};
RaytracingAccelerationStructure g_Scene : register(t0);
Texture2D<float4> g_Textures[] : register(t0, space10);
RWTexture2D<float4> g_Output : register(u0);

// Position relative to this frame's eye at pixel p; w = 0 where nothing was drawn.
float4 ViewPos(int2 p)
{
    p = clamp(p, int2(0, 0), int2(g_Info.yz) - 1);
    const float d = g_Textures[g_Info.x].Load(int3(p, 0)).r;
    const float2 ndc = (float2(p) + 0.5) / float2(g_Info.yz) * float2(2.0, -2.0) + float2(-1.0, 1.0);
    const float4 c = float4(ndc, d, 1.0);
    const float4 h = float4(dot(g_ClipToWorld[0], c), dot(g_ClipToWorld[1], c), dot(g_ClipToWorld[2], c), dot(g_ClipToWorld[3], c));
    return d < 1.0 && h.w > 0.0 ? float4(h.xyz / h.w, 1.0) : float4(0, 0, 0, 0);
}
uint Hash(uint x)
{
    x ^= x >> 16; x *= 0x7feb352dU; x ^= x >> 15; x *= 0x846ca68bU; x ^= x >> 16;
    return x;
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    const int2 p = int2(g_Rect.xy + id.xy);
    if (p.x >= int(g_Rect.z) || p.y >= int(g_Rect.w))
        return;
    float open = 1.0;
    const float4 c = ViewPos(p);
    if (c.w > 0.0)
    {
        // The nearer neighbour on each axis, so edges take the surface the pixel is on.
        const float4 l = ViewPos(p + int2(-1, 0)), r = ViewPos(p + int2(1, 0));
        const float4 u = ViewPos(p + int2(0, -1)), d = ViewPos(p + int2(0, 1));
        const float3 dx = l.w > 0.0 && (r.w == 0.0 || length(c.xyz - l.xyz) < length(r.xyz - c.xyz)) ? c.xyz - l.xyz : r.xyz - c.xyz;
        const float3 dy = u.w > 0.0 && (d.w == 0.0 || length(c.xyz - u.xyz) < length(d.xyz - c.xyz)) ? c.xyz - u.xyz : d.xyz - c.xyz;
        float3 n = cross(dy, dx);
        if (dot(n, n) > 0.0)
        {
            n = normalize(n);
            if (dot(n, c.xyz) > 0.0)
                n = -n; // toward the eye
            const float3 t = normalize(abs(n.z) < 0.9 ? cross(n, float3(0, 0, 1)) : cross(n, float3(1, 0, 0)));
            const float3 b = cross(n, t);
            const float3 origin = c.xyz + g_EyeShift.xyz + n * (0.5 + 0.001 * length(c.xyz));
            const uint rays = uint(g_Params.y);
            // Fixed per pixel: a pattern that changes every frame flickers until a denoiser
            // accumulates it (a later milestone); a still one reads as texture.
            const uint seed = Hash(uint(p.x) * 1973u + uint(p.y) * 9277u);
            const float rotate = float(seed & 0xFFFF) / 65536.0;
            float blocked = 0.0;
            for (uint i = 0; i < rays; i++)
            {
                // Cosine-weighted directions on a rotated spiral.
                const float v = (float(i) + 0.5) / float(rays);
                const float phi = 6.2831853 * frac(float(i) * 0.618034 + rotate);
                const float s = sqrt(v);
                const float3 dir = t * (cos(phi) * s) + b * (sin(phi) * s) + n * sqrt(1.0 - v);
                RayDesc ray;
                ray.Origin = origin;
                ray.Direction = dir;
                ray.TMin = 0.0;
                ray.TMax = g_Params.x;
                RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> q;
                q.TraceRayInline(g_Scene, RAY_FLAG_NONE, kSolidMask, ray);
                q.Proceed();
                if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
                    blocked += 1.0 - q.CommittedRayT() / g_Params.x;
            }
            open = 1.0 - blocked / float(rays);
        }
    }
    g_Output[p] = float4(0.0, 0.0, 0.0, open);
}
)HLSL";

    // Ray-traced global illumination (TraceIndirect): one bounce of the engine's lights onto
    // each pixel of the base pass, with the occlusion as the AO shader's (when asked for) from
    // the same rays.
    //  - The pixel's texture: a ray from the eye to the position its depth gives finds the
    //    surface there, and its draw's texture (the hit table: fetch constant 0) is sampled at
    //    the interpolated coordinates, alpha-tested surfaces (the litter) where alpha >= 0.5.
    //  - Gather: cosine-weighted rays over the hemisphere (the AO spiral). Each hit is lit as
    //    the game lights it (as the lights debug view: NdotL, (1 - d / radius)^2, spot cones),
    //    by one light picked in proportion to its unshadowed light there, with a shadow ray, and
    //    shaded by its texture (coarse mip level: the ray's cone).
    //  - rgb = the pixel's texture * the average light coming back: the light a surface of the
    //    game's (colour = texture * light) receives, cosine-weighted, needs no further factor.
    constexpr float kGiLength = 400.0f; // world units: the lamps' reach in the alley
    constexpr char kGiShader[] = R"HLSL(
// Gather rays need the hit's texture: the frame's opaque geometry (1), whose hits the hit table
// describes. Shadow rays also see the kept static geometry (4, RtScene's cache).
static const uint kOpaqueMask = 1;
static const uint kSolidMask = 1 | 4;
cbuffer TraceConstants : register(b0)
{
    float4 g_ClipToWorld[4];
    float4 g_EyeShift;
    float4 g_Params;    // x: occlusion radius, y: rays, z: gather ray length, w: 1 with occlusion
    uint4 g_Rect;
    uint4 g_Info;       // x: depth texture index, y: width, z: height, w: frame
    uint4 g_TableInfo;  // x: draws, y: where they start in g_Table (uints), z: lights, w: where they start
    float4 g_Footprint; // x: a pixel's size per unit of distance
    // ReSTIR passes only (RtScene::TraceRestir; RestirConstants):
    float4 g_PrevClip[4]; // this frame's eye-relative world to the previous frame's clip
    float4 g_PrevShift;   // xyz: the previous frame's eye less this frame's; w: 1 if the history is usable
    uint4 g_Reservoirs;   // texture indices: the reservoirs read (A, B, C) and the pixel information
    uint4 g_Reuse;        // x: spatial neighbours, y: their radius in pixels, z: the history's sample count cap
};
RaytracingAccelerationStructure g_Scene : register(t0);
ByteAddressBuffer g_Vertices : register(t1); // float4 position, float4 TEXCOORD0; three per triangle
ByteAddressBuffer g_Table : register(t2);    // RtScene::BuildHitTable
Texture2D<float4> g_Textures[] : register(t0, space10);
SamplerState g_Samplers[] : register(s0, space11);
RWTexture2D<float4> g_Output : register(u0);

float4 ViewPos(int2 p)
{
    p = clamp(p, int2(0, 0), int2(g_Info.yz) - 1);
    const float d = g_Textures[g_Info.x].Load(int3(p, 0)).r;
    const float2 ndc = (float2(p) + 0.5) / float2(g_Info.yz) * float2(2.0, -2.0) + float2(-1.0, 1.0);
    const float4 c = float4(ndc, d, 1.0);
    const float4 h = float4(dot(g_ClipToWorld[0], c), dot(g_ClipToWorld[1], c), dot(g_ClipToWorld[2], c), dot(g_ClipToWorld[3], c));
    return d < 1.0 && h.w > 0.0 ? float4(h.xyz / h.w, 1.0) : float4(0, 0, 0, 0);
}
uint Hash(uint x)
{
    x ^= x >> 16; x *= 0x7feb352dU; x ^= x >> 15; x *= 0x846ca68bU; x ^= x >> 16;
    return x;
}

HIT_HELPERS
struct Light
{
    float3 position; // relative to the structures' eye
    float inv_radius;
    float3 colour;
    uint type;       // Video::SceneLight::Type
};
Light LoadLight(uint i)
{
    const uint at = (g_TableInfo.w + i * 20u) * 4u;
    Light l;
    l.position = asfloat(g_Table.Load3(at));
    l.inv_radius = asfloat(g_Table.Load(at + 12u));
    l.colour = asfloat(g_Table.Load3(at + 16u));
    l.type = g_Table.Load(at + 28u);
    return l;
}
// As the lights debug view's: spot projectors light a round cone, soft at its edge.
float SpotMask(uint i, float3 p)
{
    const uint at = (g_TableInfo.w + i * 20u) * 4u;
    const float4 r0 = asfloat(g_Table.Load4(at + 32u)), r1 = asfloat(g_Table.Load4(at + 48u)), r3 = asfloat(g_Table.Load4(at + 64u));
    const float w = dot(r3.xyz, p) + r3.w;
    if (w <= 0.0)
        return 0.0;
    const float2 uv = float2(dot(r0.xyz, p) + r0.w, dot(r1.xyz, p) + r1.w) / w;
    return 1.0 - smoothstep(0.35, 0.5, length(uv - 0.5));
}
// Light i at p (normal n), unshadowed; its luminance in weight.
float3 LightAt(uint i, float3 p, float3 n, out float weight, out float3 to)
{
    weight = 0.0;
    to = 0.0;
    const Light l = LoadLight(i);
    if (l.type == 4 || l.inv_radius <= 0.0)
        return 0.0; // directional: as the lights view, not yet
    to = l.position - p;
    const float d = length(to);
    const float falloff = saturate(1.0 - d * l.inv_radius);
    const float ndotl = dot(n, to / max(d, 1e-4));
    if (falloff <= 0.0 || ndotl <= 0.0)
        return 0.0;
    const float mask = (l.type == 1 || l.type == 3) ? SpotMask(i, p) : 1.0;
    const float3 light = max(l.colour, 0.0) * (ndotl * falloff * falloff * mask);
    weight = dot(light, float3(0.299, 0.587, 0.114));
    return light;
}
// The light at p from one light, picked by u in proportion to its unshadowed light there.
float3 DirectLight(float3 p, float3 n, float u)
{
    float total = 0.0, weight;
    float3 to;
    for (uint i = 0; i < g_TableInfo.z; i++)
    {
        LightAt(i, p, n, weight, to);
        total += weight;
    }
    if (total <= 0.0)
        return 0.0;
    float pick = u * total;
    for (uint j = 0; j < g_TableInfo.z; j++)
    {
        const float3 light = LightAt(j, p, n, weight, to);
        if (weight <= 0.0)
            continue;
        pick -= weight;
        if (pick > 0.0 && j + 1 < g_TableInfo.z)
            continue;
        // Stop short of the light (its own fixture surrounds it), as the shadow shader.
        const float d = length(to);
        RayDesc ray;
        ray.Origin = p + n * 0.5;
        ray.Direction = to / d;
        ray.TMin = 0.0;
        ray.TMax = max(d - 12.0, 0.0);
        RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> q;
        q.TraceRayInline(g_Scene, RAY_FLAG_NONE, kSolidMask, ray);
        q.Proceed();
        return q.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? 0.0 : light * (total / weight);
    }
    return 0.0;
}

// The texture of the surface the eye sees at view (relative to this frame's eye); false if the
// structures have no textured surface there.
bool PixelTexture(float3 view, out float3 colour)
{
    colour = 0.0;
    const float dist = length(view);
    const float tolerance = 1.0 + 0.01 * dist;
    RayDesc ray;
    ray.Origin = g_EyeShift.xyz;
    ray.Direction = view / dist;
    ray.TMin = max(dist - tolerance, 0.0);
    ray.TMax = dist + tolerance;
    RayQuery<RAY_FLAG_FORCE_NON_OPAQUE> q;
    q.TraceRayInline(g_Scene, RAY_FLAG_NONE, 1 | 2, ray); // the frame's own geometry (the hit table's)
    while (q.Proceed())
    {
        const uint prim = Prim(q.CandidateInstanceID(), q.CandidateGeometryIndex(), q.CandidatePrimitiveIndex());
        const uint4 draw = FindDraw(prim);
        if ((draw.w & 2u) == 0u ||
            ((draw.w & 1u) != 0u && SampleDraw(prim, draw, q.CandidateTriangleBarycentrics(), dist * g_Footprint.x).a >= 0.5))
            q.CommitNonOpaqueTriangleHit();
    }
    if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT)
        return false;
    const uint prim = Prim(q.CommittedInstanceID(), q.CommittedGeometryIndex(), q.CommittedPrimitiveIndex());
    const uint4 draw = FindDraw(prim);
    if ((draw.w & 1u) == 0u)
        return false;
    colour = SampleDraw(prim, draw, q.CommittedTriangleBarycentrics(), dist * g_Footprint.x).rgb;
    return true;
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    const int2 p = int2(g_Rect.xy + id.xy);
    if (p.x >= int(g_Rect.z) || p.y >= int(g_Rect.w))
        return;
    float open = 1.0;
    float3 bounce = 0.0;
    const float4 c = ViewPos(p);
    if (c.w > 0.0)
    {
        const float4 l = ViewPos(p + int2(-1, 0)), r = ViewPos(p + int2(1, 0));
        const float4 u = ViewPos(p + int2(0, -1)), d = ViewPos(p + int2(0, 1));
        const float3 dx = l.w > 0.0 && (r.w == 0.0 || length(c.xyz - l.xyz) < length(r.xyz - c.xyz)) ? c.xyz - l.xyz : r.xyz - c.xyz;
        const float3 dy = u.w > 0.0 && (d.w == 0.0 || length(c.xyz - u.xyz) < length(d.xyz - c.xyz)) ? c.xyz - u.xyz : d.xyz - c.xyz;
        float3 n = cross(dy, dx);
        float3 texture;
        const bool textured = PixelTexture(c.xyz, texture);
        if (dot(n, n) > 0.0 && (textured || g_Params.w > 0.0))
        {
            n = normalize(n);
            if (dot(n, c.xyz) > 0.0)
                n = -n;
            const float3 t = normalize(abs(n.z) < 0.9 ? cross(n, float3(0, 0, 1)) : cross(n, float3(1, 0, 0)));
            const float3 b = cross(n, t);
            const float3 origin = c.xyz + g_EyeShift.xyz + n * (0.5 + 0.001 * length(c.xyz));
            const uint rays = uint(g_Params.y);
            const uint seed = Hash(uint(p.x) * 1973u + uint(p.y) * 9277u); // fixed per pixel, as AO
            const float rotate = float(seed & 0xFFFF) / 65536.0;
            const float cone = 2.0 / sqrt(float(rays)); // a gather ray's share of the hemisphere, as a width per unit
            float blocked = 0.0;
            float3 gathered = 0.0;
            for (uint i = 0; i < rays; i++)
            {
                const float v = (float(i) + 0.5) / float(rays);
                const float phi = 6.2831853 * frac(float(i) * 0.618034 + rotate);
                const float s = sqrt(v);
                const float3 dir = t * (cos(phi) * s) + b * (sin(phi) * s) + n * sqrt(1.0 - v);
                RayDesc ray;
                ray.Origin = origin;
                ray.Direction = dir;
                ray.TMin = 0.0;
                ray.TMax = textured ? max(g_Params.x, g_Params.z) : g_Params.x;
                RayQuery<RAY_FLAG_FORCE_OPAQUE> q;
                q.TraceRayInline(g_Scene, RAY_FLAG_NONE, kOpaqueMask, ray);
                q.Proceed();
                if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT)
                    continue;
                const float hit_t = q.CommittedRayT();
                if (hit_t < g_Params.x)
                    blocked += 1.0 - hit_t / g_Params.x;
                if (!textured)
                    continue;
                const uint prim = Prim(q.CommittedInstanceID(), q.CommittedGeometryIndex(), q.CommittedPrimitiveIndex());
                const uint4 draw = FindDraw(prim);
                if ((draw.w & 1u) == 0u)
                    continue;
                const float3 pa = Corner(prim, 0);
                float3 hn = normalize(cross(Corner(prim, 1) - pa, Corner(prim, 2) - pa));
                if (dot(hn, dir) > 0.0)
                    hn = -hn;
                const float3 albedo = SampleDraw(prim, draw, q.CommittedTriangleBarycentrics(), hit_t * cone).rgb;
                const float pick = float(Hash(seed + i * 0x9E3779B9u) & 0xFFFF) / 65536.0;
                gathered += albedo * DirectLight(origin + dir * hit_t, hn, pick);
            }
            if (g_Params.w > 0.0)
                open = 1.0 - blocked / float(rays);
            bounce = texture * gathered / float(rays);
        }
    }
    g_Output[p] = float4(bounce, open);
}
)HLSL";

    struct TraceConstants
    {
        float clip_to_world[16];
        float eye_shift[4];
        float params[4];
        uint32_t rect[4];
        uint32_t info[4];
        uint32_t table[4];   // the hit table (kGiShader): draws, where they start, lights, where they start
        float footprint[4];  // x: a pixel's size per unit of distance
    };

    // The frame's lights for the shaders (the lights debug view's LoadLight / SpotMask, the GI
    // shader's): 20 words each, position and projector rows relative to the eye (in double:
    // world coordinates are in the thousands).
    void PackLights(const CapturedScene& scene, std::vector<uint32_t>& data)
    {
        for (const Video::SceneLight& l : scene.lights)
        {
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
    }

    struct ViewConstants
    {
        float clip_to_world[16];
        uint32_t size[2];
        uint32_t view;
        uint32_t draw_count;
        float near_plane;
        uint32_t geometry_table;
        float pad[2];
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
        {"draws", DebugView::Draws}, {"lights", DebugView::Lights}, {"cache", DebugView::Cache}, {"behind", DebugView::Behind}};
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
        m_blas = m_device.CreateAccelerationStructure("scene BLAS (opaque)");
        m_blas_alpha = m_device.CreateAccelerationStructure("scene BLAS (alpha-tested)");
        m_tlas = m_device.CreateAccelerationStructure("scene TLAS");
        if (m_blas == nullptr || m_blas_alpha == nullptr || m_tlas == nullptr)
            return nullptr;
    }
    // The frame's geometry in two bottom-level structures, opaque and alpha-tested, rebuilt
    // every frame: positions are re-captured each frame (animated and skinned meshes, and the
    // eye moves the origin). Consecutive draws of the same kind are one geometry (their
    // vertices are consecutive in the buffer).
    std::vector<Rhi::RayGeometry> opaque, alpha;
    for (const CapturedDraw& d : scene.draws)
    {
        auto& list = d.alpha_test ? alpha : opaque;
        if (!list.empty() && list.back().offset / Rhi::kCapturedVertexBytes + list.back().vertex_count == d.first_vertex)
            list.back().vertex_count += d.vertex_count;
        else
        {
            Rhi::RayGeometry g;
            g.vertices = scene.positions;
            g.offset = d.first_vertex * Rhi::kCapturedVertexBytes;
            g.vertex_count = d.vertex_count;
            list.push_back(g);
        }
    }
    // Each instance's ID is where its geometries start in m_geometry_starts (the debug views
    // find a hit triangle's place in the positions through it).
    std::vector<Rhi::RayInstance> instances;
    m_geometry_starts.clear();
    auto add = [&](Rhi::AccelerationStructure& blas, const std::vector<Rhi::RayGeometry>& list, uint8_t mask) {
        if (list.empty() || !m_device.BuildBottomLevel(blas, list, true))
            return;
        Rhi::RayInstance instance;
        instance.blas = &blas;
        instance.mask = mask;
        instance.id = uint32_t(m_geometry_starts.size());
        for (const Rhi::RayGeometry& g : list)
            m_geometry_starts.push_back(g.offset / (3 * Rhi::kCapturedVertexBytes));
        instances.push_back(instance);
    };
    add(*m_blas, opaque, 1);
    add(*m_blas_alpha, alpha, 2);
    if (m_static_cache || m_view == DebugView::Cache || m_view == DebugView::Behind)
        UpdateStaticCache(scene, instances);
    if (instances.empty() || !m_device.BuildTopLevel(*m_tlas, instances))
    {
        m_built = false;
        return nullptr;
    }
    m_built = true;
    for (int i = 0; i < 3; i++)
        m_built_eye[i] = scene.camera.eye[i];
    BuildHitTable(scene);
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

// Static geometry cache (rt_scene.h).
bool RtScene::SameBounds(const Bounds& a, const Bounds& b)
{
    for (int i = 0; i < 3; i++)
    {
        const double tolerance = 0.5 + 1e-5 * (std::abs(a.lo[i]) + std::abs(a.hi[i]));
        if (std::abs(a.lo[i] - b.lo[i]) > tolerance || std::abs(a.hi[i] - b.hi[i]) > tolerance)
            return false;
    }
    return true;
}

void RtScene::RequestBounds(const CapturedScene& scene, const std::vector<const CapturedDraw*>& draws)
{
    if (m_bounds_failed || draws.empty() || m_bounds_reads.size() >= 8)
        return;
    if (m_bounds_pipeline == nullptr)
    {
        std::string error;
        m_bounds_pipeline = m_device.CreateComputePipeline(kBoundsShader, "Static geometry cache: bounds", error);
        Rhi::TextureDesc td;
        td.width = kBoundsDraws * 2;
        td.height = 1;
        td.format = Rhi::Format::R32G32B32A32_FLOAT;
        td.unordered_access = true;
        td.name = "ray tracing static cache bounds";
        m_bounds_output = m_device.CreateTexture(td);
        m_bounds_ranges = m_device.CreateBuffer(kBoundsDraws * 8, "ray tracing static cache ranges");
        if (m_bounds_pipeline == nullptr || m_bounds_output == nullptr || m_bounds_ranges == nullptr)
        {
            LOG_RT(ERROR, "Static geometry cache: the bounds pass did not build (no geometry is kept):\n%s", error.c_str());
            m_bounds_failed = true;
            return;
        }
    }
    BoundsRead read;
    std::vector<uint32_t> ranges;
    for (const CapturedDraw* d : draws)
    {
        if (read.draws.size() >= kBoundsDraws)
            break;
        ranges.push_back(d->first_vertex);
        ranges.push_back(d->vertex_count);
        read.draws.push_back(d->identity);
    }
    m_device.UploadBuffer(*m_bounds_ranges, 0, ranges.data(), uint32_t(ranges.size() * 4));
    const uint32_t constants[4] = {uint32_t(read.draws.size()), 0, 0, 0};
    Rhi::ComputeBindings bind;
    bind.constants = constants;
    bind.constants_size = sizeof(constants);
    bind.buffers[0] = scene.positions;
    bind.buffers[1] = m_bounds_ranges.get();
    bind.output = m_bounds_output.get();
    {
        Rhi::ScopedMarker marker(m_device, "Static geometry cache: bounds");
        m_device.Dispatch(*m_bounds_pipeline, bind, uint32_t(read.draws.size()), 1, 1);
    }
    read.ticket = m_device.RequestRead(*m_bounds_output);
    if (read.ticket == 0)
        return;
    for (int i = 0; i < 3; i++)
        read.eye[i] = scene.camera.eye[i];
    m_bounds_reads.push_back(std::move(read));
}

void RtScene::UpdateStaticCache(const CapturedScene& scene, std::vector<Rhi::RayInstance>& instances)
{
    const uint64_t now = m_frames + 1; // this capture (m_frames counts the ones before)
    // A level load or a jump: nothing kept applies (the same buffers may hold other geometry).
    double jump = 0.0;
    for (int i = 0; i < 3; i++)
        jump += (scene.camera.eye[i] - m_last_eye[i]) * (scene.camera.eye[i] - m_last_eye[i]);
    if (m_last_scene_frame != 0 && (scene.frame > m_last_scene_frame + 30 || jump > 1500.0 * 1500.0) &&
        (!m_cached.empty() || !m_tracks.empty()))
    {
        LOG_RT(INFO, "Static cache: cleared (%s)", scene.frame > m_last_scene_frame + 30 ? "a gap in frames" : "the eye jumped");
        ClearStaticCache();
    }
    m_last_scene_frame = scene.frame;
    for (int i = 0; i < 3; i++)
        m_last_eye[i] = scene.camera.eye[i];

    // The frame's draws that are their identity's only one (not instances of a shared mesh).
    std::unordered_map<uint64_t, uint32_t> counts;
    for (const CapturedDraw& d : scene.draws)
        counts[d.identity]++;
    std::vector<const CapturedDraw*> own;
    for (const CapturedDraw& d : scene.draws)
        if (counts[d.identity] == 1 && !d.alpha_test && d.vertex_count >= 3)
            own.push_back(&d);
        else if (counts[d.identity] > 1)
            m_cache_shared++;

    // Bounds back from the GPU: still or moved.
    while (!m_bounds_reads.empty())
    {
        BoundsRead& r = m_bounds_reads.front();
        std::vector<uint8_t> data;
        if (!m_device.FetchRead(r.ticket, data))
            break;
        for (size_t i = 0; i < r.draws.size() && (i + 1) * 32 <= data.size(); i++)
        {
            float v[8];
            std::memcpy(v, &data[i * 32], sizeof(v));
            if (!(v[0] <= v[4]))
                continue;
            Bounds b;
            for (int k = 0; k < 3; k++)
            {
                b.lo[k] = r.eye[k] + v[k];
                b.hi[k] = r.eye[k] + v[4 + k];
            }
            Track& t = m_tracks[r.draws[i]];
            t.stable = t.stable > 0 && SameBounds(t.bounds, b) ? t.stable + 1 : 1;
            t.bounds = b;
            t.frame = now;
            t.near = true;
            for (int k = 0; k < 3; k++)
                t.near = t.near && std::max(std::abs(v[k]), std::abs(v[4 + k])) < kNearUnits;
            if (auto it = m_cached.find(r.draws[i]); it != m_cached.end() && !SameBounds(it->second.bounds, b))
            {
                m_cache_moved++;
                DropCached(it);
            }
        }
        m_bounds_reads.erase(m_bounds_reads.begin());
    }
    if ((now % 600) == 0)
        for (auto it = m_tracks.begin(); it != m_tracks.end();)
            it = it->second.frame + 60 < now ? m_tracks.erase(it) : std::next(it);

    // Seen draws; those still for kStaticFrames frames are kept.
    std::vector<const CapturedDraw*> fresh;
    for (const CapturedDraw* d : own)
    {
        if (auto it = m_cached.find(d->identity); it != m_cached.end())
        {
            it->second.last_seen = now;
            it->second.missing = 0;
            if (m_chunks[it->second.chunk] != nullptr)
                m_chunks[it->second.chunk]->last_seen = now;
            continue;
        }
        const auto t = m_tracks.find(d->identity);
        if (t == m_tracks.end() || t->second.stable < kStaticFrames || t->second.frame + 8 < now || t->second.dropped >= kMaxDrops)
            continue;
        if (t->second.near)
        {
            m_cache_near++; // follows the camera: in the frame's own structures only
            continue;
        }
        fresh.push_back(d);
    }
    RequestBounds(scene, own);
    if (!fresh.empty())
        MakeChunk(scene, fresh);

    // Kept draws well inside the view but not drawn: moved, opened, broken or picked up.
    const float* m = scene.camera.world_to_clip;
    for (auto it = m_cached.begin(); it != m_cached.end();)
    {
        CachedDraw& c = it->second;
        if (c.last_seen == now)
        {
            ++it;
            continue;
        }
        bool inside = true;
        for (int corner = 0; corner < 8 && inside; corner++)
        {
            const double p[3] = {corner & 1 ? c.bounds.hi[0] : c.bounds.lo[0], corner & 2 ? c.bounds.hi[1] : c.bounds.lo[1],
                                 corner & 4 ? c.bounds.hi[2] : c.bounds.lo[2]};
            double clip[4];
            for (int r = 0; r < 4; r++)
                clip[r] = m[r * 4] * p[0] + m[r * 4 + 1] * p[1] + m[r * 4 + 2] * p[2] + m[r * 4 + 3];
            inside = clip[3] > 1.0 && std::abs(clip[0]) <= 0.9 * clip[3] && std::abs(clip[1]) <= 0.9 * clip[3] && clip[2] >= 0.0 &&
                     clip[2] <= clip[3];
        }
        if (inside && ++c.missing >= kEvictFrames)
        {
            m_cache_missing++;
            DropCached(it++);
        }
        else
            ++it;
    }

    // Over budget: the chunks seen least recently go.
    while (m_cache_bytes > kCacheBytes)
    {
        uint32_t oldest = UINT32_MAX;
        for (uint32_t i = 0; i < m_chunks.size(); i++)
            if (m_chunks[i] != nullptr && (oldest == UINT32_MAX || m_chunks[i]->last_seen < m_chunks[oldest]->last_seen))
                oldest = i;
        if (oldest == UINT32_MAX)
            break;
        FreeChunk(oldest);
    }

    // Chunks that lost draws are rebuilt without them (a few a frame).
    uint32_t rebuilt = 0;
    for (uint32_t i = 0; i < m_chunks.size() && rebuilt < 4; i++)
    {
        Chunk* c = m_chunks[i].get();
        if (c == nullptr || !c->dirty)
            continue;
        c->dirty = false;
        std::vector<Rhi::RayGeometry> list;
        for (uint64_t identity : c->draws)
        {
            auto it = m_cached.find(identity);
            if (it == m_cached.end() || it->second.chunk != i)
                continue;
            Rhi::RayGeometry g;
            g.vertices = c->vertices.get();
            g.offset = it->second.first_vertex * Rhi::kCapturedVertexBytes;
            g.vertex_count = it->second.vertex_count;
            list.push_back(g);
        }
        if (list.empty() || !m_device.BuildBottomLevel(*c->blas, list, false))
            FreeChunk(i);
        rebuilt++;
    }

    // In the TLAS where they were kept: vertices relative to the chunk's eye, moved to this
    // frame's.
    for (const std::unique_ptr<Chunk>& c : m_chunks)
    {
        if (c == nullptr)
            continue;
        Rhi::RayInstance instance;
        instance.blas = c->blas.get();
        instance.mask = 4;
        for (int i = 0; i < 3; i++)
            instance.transform[i * 4 + 3] = float(c->eye[i] - double(scene.camera.eye[i]));
        instances.push_back(instance);
    }
    if ((now % 600) == 1)
    {
        size_t chunks = 0;
        for (const std::unique_ptr<Chunk>& c : m_chunks)
            chunks += c != nullptr ? 1 : 0;
        LOG_RT(INFO,
               "Static cache: %zu draws kept in %zu chunks, %.1f MB; dropped %llu moved, %llu missing in view; not kept: %llu "
               "draws of shared meshes, %llu near the eye",
               m_cached.size(), chunks, double(m_cache_bytes) / (1 << 20), static_cast<unsigned long long>(m_cache_moved),
               static_cast<unsigned long long>(m_cache_missing), static_cast<unsigned long long>(m_cache_shared),
               static_cast<unsigned long long>(m_cache_near));
    }
}

void RtScene::MakeChunk(const CapturedScene& scene, const std::vector<const CapturedDraw*>& draws)
{
    auto chunk = std::make_unique<Chunk>();
    uint32_t vertices = 0;
    std::vector<const CapturedDraw*> taken;
    for (const CapturedDraw* d : draws)
    {
        if (taken.size() >= kChunkDraws || vertices + d->vertex_count > kChunkVertices)
            break; // the rest next frame
        taken.push_back(d);
        vertices += d->vertex_count;
    }
    if (taken.empty())
        return;
    chunk->bytes = vertices * Rhi::kCapturedVertexBytes;
    chunk->vertices = m_device.CreateBuffer(chunk->bytes, "ray tracing static cache vertices");
    chunk->blas = m_device.CreateAccelerationStructure("ray tracing static cache BLAS");
    if (chunk->vertices == nullptr || chunk->blas == nullptr)
        return;
    for (int i = 0; i < 3; i++)
        chunk->eye[i] = scene.camera.eye[i];
    const uint32_t index = uint32_t(m_chunks.size());
    std::vector<Rhi::RayGeometry> list;
    uint32_t at = 0;
    Rhi::ScopedMarker marker(m_device, "Static geometry cache: keep");
    for (const CapturedDraw* d : taken)
    {
        m_device.CopyBuffer(*chunk->vertices, at * Rhi::kCapturedVertexBytes, *scene.positions, d->first_vertex * Rhi::kCapturedVertexBytes,
                            d->vertex_count * Rhi::kCapturedVertexBytes);
        Rhi::RayGeometry g;
        g.vertices = chunk->vertices.get();
        g.offset = at * Rhi::kCapturedVertexBytes;
        g.vertex_count = d->vertex_count;
        list.push_back(g);
        chunk->draws.push_back(d->identity);
        at += d->vertex_count;
    }
    if (!m_device.BuildBottomLevel(*chunk->blas, list, false))
        return;
    at = 0;
    for (const CapturedDraw* d : taken)
    {
        CachedDraw c;
        c.chunk = index;
        c.first_vertex = at;
        c.vertex_count = d->vertex_count;
        c.last_seen = m_frames + 1;
        c.bounds = m_tracks[d->identity].bounds;
        m_cached[d->identity] = c;
        at += d->vertex_count;
    }
    chunk->last_seen = m_frames + 1;
    m_cache_bytes += chunk->bytes;
    m_chunks.push_back(std::move(chunk));
}

void RtScene::FreeChunk(uint32_t index)
{
    Chunk* c = m_chunks[index].get();
    if (c == nullptr)
        return;
    for (uint64_t identity : c->draws)
        if (auto it = m_cached.find(identity); it != m_cached.end() && it->second.chunk == index)
            m_cached.erase(it);
    m_cache_bytes -= c->bytes;
    m_chunks[index].reset(); // the device keeps its resources until the GPU is done with them
}

// A kept draw moved or went away: out of the cache, and its chunk rebuilt without it.
void RtScene::DropCached(std::unordered_map<uint64_t, CachedDraw>::iterator it)
{
    if (auto t = m_tracks.find(it->first); t != m_tracks.end())
    {
        t->second.dropped++;
        t->second.stable = 0;
    }
    if (m_chunks[it->second.chunk] != nullptr)
        m_chunks[it->second.chunk]->dirty = true;
    m_cached.erase(it);
}

void RtScene::ClearStaticCache()
{
    for (uint32_t i = 0; i < m_chunks.size(); i++)
        FreeChunk(i);
    m_chunks.clear();
    m_cached.clear();
    m_tracks.clear();
    m_cache_bytes = 0;
}

// The hit table (xenos_shader_common.h, g_RayTable): each geometry's first triangle, then per
// draw its first triangle and texture. The next frame's reflective pixel shaders read it with
// this frame's vertices (the renderer captures the next frame into its other buffer).
void RtScene::BuildHitTable(const CapturedScene& scene)
{
    std::vector<uint32_t> data(m_geometry_starts);
    m_hit_draws_at = uint32_t(data.size());
    for (const CapturedDraw& d : scene.draws)
    {
        data.push_back(d.first_vertex / 3);
        data.push_back(d.texture);
        data.push_back(d.sampler);
        data.push_back((d.has_texture ? 1u : 0u) | (d.alpha_test ? 2u : 0u));
    }
    m_hit_draws = uint32_t(scene.draws.size());
    m_hit_lights_at = uint32_t(data.size());
    PackLights(scene, data);
    m_hit_lights = uint32_t(scene.lights.size());
    m_hit_vertices = scene.positions;
    const uint32_t bytes = uint32_t(data.size() * 4);
    if (m_hit_table == nullptr || m_hit_table->Size() < bytes)
        m_hit_table = m_device.CreateBuffer(std::max<uint32_t>(bytes * 2, 4096), "ray tracing hit table");
    if (m_hit_table == nullptr || data.empty())
        m_hit_draws = 0;
    else
        m_device.UploadBuffer(*m_hit_table, 0, data.data(), bytes);
}

bool RtScene::ReflectionBindings(const ReflectionQuery& query, Rhi::RasterRayBindings& bindings)
{
    if (!m_built || m_hit_draws == 0 || m_hit_vertices == nullptr || query.width <= 0.0f || query.height <= 0.0f)
        return false;
    // This frame's clip -> world relative to this frame's eye, moved to the structures' eye
    // (rows 0-2 += shift * row 3: the shift is added after the divide by w).
    float shift[3];
    for (int i = 0; i < 3; i++)
        shift[i] = float(double(query.camera.eye[i]) - m_built_eye[i]);
    std::memcpy(m_reflection_constants.clip_to_world, query.clip_to_world, sizeof(query.clip_to_world));
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 4; c++)
            m_reflection_constants.clip_to_world[r * 4 + c] += shift[r] * query.clip_to_world[12 + c];
    m_reflection_constants.screen[0] = 2.0f / query.width;
    m_reflection_constants.screen[1] = -2.0f / query.height;
    m_reflection_constants.screen[2] = kReflectionStart;
    m_reflection_constants.screen[3] = kReflectionLength;
    // A pixel's height at distance 1: 2 / (height * view_to_clip[1][1]).
    const float yy = query.camera.view_to_clip[5];
    m_reflection_constants.footprint[0] = yy > 0.0f ? 2.0f / (query.height * yy) : 0.0f;
    for (int i = 0; i < 3; i++)
        m_reflection_constants.footprint[1 + i] = shift[i];
    m_reflection_constants.info[0] = m_hit_draws;
    m_reflection_constants.info[1] = m_hit_draws_at;
    bindings = {};
    bindings.scene = m_tlas.get();
    bindings.buffers[0] = m_hit_vertices;
    bindings.buffers[1] = m_hit_table.get();
    bindings.constants = &m_reflection_constants;
    bindings.constants_size = sizeof(m_reflection_constants);
    if ((m_reflection_frames++ % 600) == 0)
        LOG_RT(INFO, "Ray-traced reflections: %u draws in the hit table", m_hit_draws);
    return true;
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
        PackLights(scene, data);
        count = uint32_t(scene.lights.size());
    }
    else
    {
        for (const CapturedDraw& d : scene.draws)
            data.push_back(d.first_vertex / 3);
        count = uint32_t(scene.draws.size());
    }
    const uint32_t geometry_table = uint32_t(data.size() * 4);
    data.insert(data.end(), m_geometry_starts.begin(), m_geometry_starts.end());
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
    c.geometry_table = geometry_table;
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

Rhi::Texture* RtScene::RunTrace(TracePass& pass, const char* name, const char* shader, const TraceQuery& query,
                               const float (&params)[4], Rhi::Format format, HitTable hit_table)
{
    if (!m_built || pass.failed || query.depth == nullptr)
        return nullptr;
    const bool table = m_hit_draws != 0 && m_hit_vertices != nullptr && m_hit_table != nullptr;
    if (hit_table == HitTable::Needed && !table)
        return nullptr;
    if (pass.pipeline == nullptr)
    {
        std::string error;
        pass.pipeline = m_device.CreateComputePipeline(Source(shader).c_str(), name, error);
        if (pass.pipeline == nullptr)
        {
            LOG_RT(ERROR, "%s: the compute shader did not build:\n%s", name, error.c_str());
            pass.failed = true;
            return nullptr;
        }
    }
    const uint32_t width = query.depth->Width(), height = query.depth->Height();
    if (pass.output == nullptr || pass.output->Width() != width || pass.output->Height() != height)
    {
        Rhi::TextureDesc td;
        td.width = width;
        td.height = height;
        td.format = format;
        td.unordered_access = true;
        td.name = name;
        pass.output = m_device.CreateTexture(td);
        if (pass.output == nullptr)
        {
            pass.failed = true;
            return nullptr;
        }
    }
    TraceConstants c{};
    std::memcpy(c.clip_to_world, query.clip_to_world, sizeof(c.clip_to_world));
    for (int i = 0; i < 3; i++)
        c.eye_shift[i] = float(double(query.camera.eye[i]) - m_built_eye[i]);
    std::memcpy(c.params, params, sizeof(c.params));
    c.rect[0] = uint32_t(std::max(query.rect.left, 0));
    c.rect[1] = uint32_t(std::max(query.rect.top, 0));
    c.rect[2] = std::min(uint32_t(std::max(query.rect.right, 0)), width);
    c.rect[3] = std::min(uint32_t(std::max(query.rect.bottom, 0)), height);
    if (c.rect[2] <= c.rect[0] || c.rect[3] <= c.rect[1])
        return nullptr;
    c.info[0] = m_device.TextureIndex(*query.depth, Rhi::Swizzle{});
    c.info[1] = width;
    c.info[2] = height;
    c.info[3] = uint32_t(m_frames);
    Rhi::ComputeBindings bind;
    bind.constants = &c;
    bind.constants_size = sizeof(c);
    if (hit_table != HitTable::None && table)
    {
        c.table[0] = m_hit_draws;
        c.table[1] = m_hit_draws_at;
        c.table[2] = m_hit_lights;
        c.table[3] = m_hit_lights_at;
        // A pixel's height at distance 1: 2 / (height * view_to_clip[1][1]).
        const float yy = query.camera.view_to_clip[5];
        c.footprint[0] = yy > 0.0f ? 2.0f / (float(height) * yy) : 0.0f;
        bind.buffers[0] = m_hit_vertices;
        bind.buffers[1] = m_hit_table.get();
    }
    bind.scene = m_tlas.get();
    bind.output = pass.output.get();
    {
        Rhi::ScopedMarker marker(m_device, name);
        m_device.Dispatch(*pass.pipeline, bind, (c.rect[2] - c.rect[0] + 7) / 8, (c.rect[3] - c.rect[1] + 7) / 8, 1);
    }
    if ((pass.queries++ % 3000) == 0)
        LOG_RT(INFO, "%s: query %llu, rectangle %u,%u-%u,%u of %ux%u, hit table of %u draws and %u lights", name,
               static_cast<unsigned long long>(pass.queries), c.rect[0], c.rect[1], c.rect[2], c.rect[3], width, height,
               c.table[0], c.table[2]);
    return pass.output.get();
}

Rhi::Texture* RtScene::TraceShadows(const TraceQuery& query)
{
    if (query.light.inv_radius <= 0.0f)
        return nullptr;
    float params[4];
    for (int i = 0; i < 3; i++)
        params[i] = float(double(query.light.position[i]) - m_built_eye[i]);
    params[3] = query.light.inv_radius;
    return RunTrace(m_shadow_pass, "Ray-traced shadows", kShadowShader, query, params, Rhi::Format::R8G8B8A8_UNORM,
                    HitTable::IfAny);
}

Rhi::Texture* RtScene::TraceAmbientOcclusion(const TraceQuery& query)
{
    const float params[4] = {kAoRadius, float(kAoRays), 0.0f, 0.0f};
    return RunTrace(m_ao_pass, "Ray-traced ambient occlusion", kAoShader, query, params);
}

namespace
{
    // kGiShader's helpers and constants with another main (the ReSTIR passes).
    std::string GiWith(const char* common, const char* main)
    {
        const std::string gi = kGiShader;
        return gi.substr(0, gi.find("[numthreads(8, 8, 1)]")) + common + main;
    }

    struct RestirConstants
    {
        TraceConstants trace;
        float prev_clip[16];   // this frame's eye-relative world to the last frame's clip
        float prev_shift[4];   // xyz: the last frame's eye less this frame's; w: history usable
        uint32_t reservoirs[4]; // texture indices (A, B, C read, pixel information)
        uint32_t reuse[4];      // spatial neighbours, their radius in pixels, history count cap
    };
}

Rhi::Texture* RtScene::TraceRestir(const TraceQuery& query, bool occlusion)
{
    if (!m_built || query.depth == nullptr || m_restir_sample.failed || m_restir_resolve.failed || m_hit_draws == 0 ||
        m_hit_vertices == nullptr || m_hit_table == nullptr)
        return nullptr;
    static const std::string sample_source = GiWith(kRestirCommon, kRestirSampleMain);
    static const std::string resolve_source = GiWith(kRestirCommon, kRestirResolveMain);
    struct
    {
        TracePass& pass;
        const std::string& source;
        const char* name;
    } passes[2] = {{m_restir_sample, sample_source, "ReSTIR GI: samples and temporal reuse"},
                   {m_restir_resolve, resolve_source, "ReSTIR GI: spatial reuse and resolve"}};
    for (auto& [pass, source, name] : passes)
        if (pass.pipeline == nullptr)
        {
            std::string error;
            pass.pipeline = m_device.CreateComputePipeline(Source(source.c_str()).c_str(), name, error);
            if (pass.pipeline == nullptr)
            {
                LOG_RT(ERROR, "%s: the compute shader did not build:\n%s", name, error.c_str());
                pass.failed = true;
                return nullptr;
            }
        }
    const uint32_t width = query.depth->Width(), height = query.depth->Height();
    auto make = [&](std::unique_ptr<Rhi::Texture>& texture, Rhi::Format format, const char* name) {
        if (texture != nullptr && texture->Width() == width && texture->Height() == height)
            return true;
        Rhi::TextureDesc td;
        td.width = width;
        td.height = height;
        td.format = format;
        td.unordered_access = true;
        td.name = name;
        texture = m_device.CreateTexture(td);
        m_restir_history = false;
        return texture != nullptr;
    };
    bool ok = make(m_restir_info, Rhi::Format::R16G16B16A16_FLOAT, "ReSTIR GI pixel information") &&
              make(m_restir_resolve.output, Rhi::Format::R16G16B16A16_FLOAT, "ReSTIR GI");
    for (auto& set : m_reservoirs)
        for (auto& texture : set)
            ok = ok && make(texture, Rhi::Format::R32G32B32A32_FLOAT, "ReSTIR GI reservoir");
    if (!ok)
    {
        m_restir_sample.failed = true;
        return nullptr;
    }

    // A new frame: last frame's reservoirs become the history (if they are last frame's).
    if (m_restir_frame != m_frames)
    {
        m_restir_history = m_restir_frame != UINT64_MAX && m_restir_frame + 1 == m_frames;
        m_restir_set ^= 1;
        if (m_restir_history)
            m_restir_camera_prev = m_restir_camera;
        m_restir_camera = query.camera;
        m_restir_frame = m_frames;
    }

    RestirConstants c{};
    std::memcpy(c.trace.clip_to_world, query.clip_to_world, sizeof(c.trace.clip_to_world));
    for (int i = 0; i < 3; i++)
        c.trace.eye_shift[i] = float(double(query.camera.eye[i]) - m_built_eye[i]);
    c.trace.params[0] = kAoRadius;
    c.trace.params[1] = float(kAoRays);
    c.trace.params[2] = kGiLength;
    c.trace.params[3] = occlusion ? 1.0f : 0.0f;
    c.trace.rect[0] = uint32_t(std::max(query.rect.left, 0));
    c.trace.rect[1] = uint32_t(std::max(query.rect.top, 0));
    c.trace.rect[2] = std::min(uint32_t(std::max(query.rect.right, 0)), width);
    c.trace.rect[3] = std::min(uint32_t(std::max(query.rect.bottom, 0)), height);
    if (c.trace.rect[2] <= c.trace.rect[0] || c.trace.rect[3] <= c.trace.rect[1])
        return nullptr;
    c.trace.info[1] = width;
    c.trace.info[2] = height;
    c.trace.info[3] = uint32_t(m_frames);
    c.trace.table[0] = m_hit_draws;
    c.trace.table[1] = m_hit_draws_at;
    c.trace.table[2] = m_hit_lights;
    c.trace.table[3] = m_hit_lights_at;
    const float yy = query.camera.view_to_clip[5];
    c.trace.footprint[0] = yy > 0.0f ? 2.0f / (float(height) * yy) : 0.0f;
    // The last frame's clip from this frame's eye-relative world: its world_to_clip with this
    // frame's eye folded into the translation (in double: world coordinates are large).
    if (m_restir_history)
    {
        const float* m = m_restir_camera_prev.world_to_clip;
        for (int r = 0; r < 4; r++)
        {
            double t = m[r * 4 + 3];
            for (int k = 0; k < 3; k++)
            {
                c.prev_clip[r * 4 + k] = m[r * 4 + k];
                t += double(m[r * 4 + k]) * double(query.camera.eye[k]);
            }
            c.prev_clip[r * 4 + 3] = float(t);
        }
        for (int i = 0; i < 3; i++)
            c.prev_shift[i] = float(double(m_restir_camera_prev.eye[i]) - double(query.camera.eye[i]));
        c.prev_shift[3] = 1.0f;
    }
    c.reuse[0] = kRestirNeighbours;
    c.reuse[1] = kRestirRadius;
    c.reuse[2] = kRestirHistory;
    const uint32_t groups_x = (c.trace.rect[2] - c.trace.rect[0] + 7) / 8, groups_y = (c.trace.rect[3] - c.trace.rect[1] + 7) / 8;
    auto (&written)[3] = m_reservoirs[m_restir_set];
    auto (&history)[3] = m_reservoirs[m_restir_set ^ 1];

    Rhi::ComputeBindings bind;
    bind.constants = &c;
    bind.constants_size = sizeof(c);
    bind.scene = m_tlas.get();
    bind.buffers[0] = m_hit_vertices;
    bind.buffers[1] = m_hit_table.get();
    // Pass 1 writes this frame's reservoirs and reads the last frame's.
    c.trace.info[0] = m_device.TextureIndex(*query.depth, Rhi::Swizzle{});
    for (int i = 0; i < 3; i++)
        c.reservoirs[i] = m_device.TextureIndex(*history[i], Rhi::Swizzle{});
    bind.output = m_restir_info.get();
    for (int i = 0; i < 3; i++)
        bind.more_outputs[i] = written[i].get();
    {
        Rhi::ScopedMarker marker(m_device, passes[0].name);
        m_device.Dispatch(*m_restir_sample.pipeline, bind, groups_x, groups_y, 1);
    }
    // Pass 2 reads them (now shader resources) and writes the light.
    c.trace.info[0] = m_device.TextureIndex(*query.depth, Rhi::Swizzle{});
    for (int i = 0; i < 3; i++)
        c.reservoirs[i] = m_device.TextureIndex(*written[i], Rhi::Swizzle{});
    c.reservoirs[3] = m_device.TextureIndex(*m_restir_info, Rhi::Swizzle{});
    bind.output = m_restir_resolve.output.get();
    for (auto& more : bind.more_outputs)
        more = nullptr;
    {
        Rhi::ScopedMarker marker(m_device, passes[1].name);
        m_device.Dispatch(*m_restir_resolve.pipeline, bind, groups_x, groups_y, 1);
    }
    if ((m_restir_resolve.queries++ % 3000) == 0)
        LOG_RT(INFO, "ReSTIR GI: query %llu, rectangle %u,%u-%u,%u of %ux%u, history %s, %u lights",
               static_cast<unsigned long long>(m_restir_resolve.queries), c.trace.rect[0], c.trace.rect[1], c.trace.rect[2],
               c.trace.rect[3], width, height, m_restir_history ? "used" : "none", c.trace.table[2]);
    return m_restir_resolve.output.get();
}

Rhi::Texture* RtScene::TraceIndirect(const TraceQuery& query, bool occlusion)
{
    if (m_restir)
        return TraceRestir(query, occlusion);
    const float params[4] = {kAoRadius, float(kAoRays), kGiLength, occlusion ? 1.0f : 0.0f};
    return RunTrace(m_gi_pass, "Ray-traced global illumination", kGiShader, query, params, Rhi::Format::R16G16B16A16_FLOAT,
                    HitTable::Needed);
}
