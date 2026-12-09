// The title's lights, for ray tracing (runtime/rt/, docs/phase5-rt.md "Lights").
//
// The engine is a forward renderer that draws each lit object once per light. For each light
// type a pass function hands the engine's object drawer (sub_822ABD50, sub_822BBE00) a
// callback and the light's parameter block; the drawer calls the callback for every object,
// as callback(r3 mode, r4 object, r5, r6 object transform, r7 block), and the callback sets
// the light's shader parameters (the engine's global parameter records, named by their
// constructors: vObjectSpaceLightPos 0x831AAF50, fInvLightRadius 0x831AAFA8,
// vObjectLightColor 0x831AAFCC, mSpotProjector_LightTransform 0x831AB148, mCubeProjector_
// LightTransform 0x831AB1CC, vDirectional_Dir 0x831AB2E8, fDirectional_FarPlane 0x831AB314):
//
//   callback      pass function   parameters it sets
//   sub_822C18D0  sub_822C1B60    light pos, inv radius, spot projector transform + clip near
//   sub_822C3BB0  sub_822C3E78    light pos, inv radius, cube projector transform
//   sub_822C4308  sub_822C4598    light pos, inv radius, spot projector transform + clip near
//   sub_822C4C10  sub_822C4DC8    light pos, inv radius
//   sub_822C2ED0  sub_822C3248    directional direction, far plane
//
// Block layout, from the callbacks' code: +16 the light's world position (mode 1, world
// geometry, copies it to vObjectSpaceLightPos unchanged; modes 0 and 2 transform it into the
// object's space), +28 its inverse radius (copied to fInvLightRadius, times the object's scale
// at object+64 in mode 0), +4 its colour (r, g, b: sub_822BDC90 writes them to
// vObjectLightColor), +32 the projector's 4 x 4 world transform (copied before it is combined
// with the object's). Directional block: +4 the direction, +16 the far plane, +68 the colour.
// Each light's block is recorded once per frame for the renderer (Video::AddSceneLight).
#include "kernel_video.h"
#include "log.h"
#include <ppc_recomp_shared.h>
#include <cstring>
#include <mutex>
#include <unordered_set>

extern "C" void __imp__sub_822C18D0(PPCContext& ctx, uint8_t* base);
extern "C" void __imp__sub_822C3BB0(PPCContext& ctx, uint8_t* base);
extern "C" void __imp__sub_822C4308(PPCContext& ctx, uint8_t* base);
extern "C" void __imp__sub_822C4C10(PPCContext& ctx, uint8_t* base);
extern "C" void __imp__sub_822C2ED0(PPCContext& ctx, uint8_t* base);

namespace
{
    using Type = Video::SceneLight::Type;

    std::mutex g_mutex;
    uint64_t g_frame = 0;
    std::unordered_set<uint64_t> g_seen; // this frame's lights (type and block contents)

    float ReadFloat(const uint8_t* base, uint32_t address)
    {
        uint32_t v;
        memcpy(&v, base + address, 4);
        v = __builtin_bswap32(v);
        float f;
        memcpy(&f, &v, 4);
        return f;
    }

    uint64_t Hash(uint64_t h, const uint8_t* bytes, size_t size)
    {
        for (size_t i = 0; i < size; ++i)
            h = (h ^ bytes[i]) * 0x100000001B3ull; // FNV-1a 64
        return h;
    }

    void NoteLight(const uint8_t* base, uint32_t block, Type type)
    {
        if (block == 0)
            return;
        const bool directional = type == Type::Directional;
        const uint32_t size = directional ? 80 : (type == Type::Point ? 32 : 96);
        const uint64_t key = Hash(0xCBF29CE484222325ull ^ uint64_t(type), base + block, size);
        const uint64_t frame = Video::SwapsIssued() + 1;
        {
            std::lock_guard lock(g_mutex);
            if (g_frame != frame)
            {
                g_frame = frame;
                g_seen.clear();
            }
            if (!g_seen.insert(key).second)
                return;
        }
        Video::SceneLight light;
        light.type = type;
        for (int i = 0; i < 3; ++i)
        {
            if (directional)
            {
                light.direction[i] = ReadFloat(base, block + 4 + 4 * i);
                light.colour[i] = ReadFloat(base, block + 68 + 4 * i);
            }
            else
            {
                light.position[i] = ReadFloat(base, block + 16 + 4 * i);
                light.colour[i] = ReadFloat(base, block + 4 + 4 * i);
            }
        }
        if (!directional)
            light.inv_radius = ReadFloat(base, block + 28);
        if (type != Type::Point && !directional)
            for (int i = 0; i < 16; ++i)
                light.transform[i] = ReadFloat(base, block + 32 + 4 * i);
        Video::AddSceneLight(frame, light);
    }
}

PPC_FUNC(sub_822C18D0)
{
    NoteLight(base, ctx.r7.u32, Type::SpotProjector);
    __imp__sub_822C18D0(ctx, base);
}

PPC_FUNC(sub_822C3BB0)
{
    NoteLight(base, ctx.r7.u32, Type::CubeProjector);
    __imp__sub_822C3BB0(ctx, base);
}

PPC_FUNC(sub_822C4308)
{
    NoteLight(base, ctx.r7.u32, Type::SpotProjector2);
    __imp__sub_822C4308(ctx, base);
}

PPC_FUNC(sub_822C4C10)
{
    NoteLight(base, ctx.r7.u32, Type::Point);
    __imp__sub_822C4C10(ctx, base);
}

PPC_FUNC(sub_822C2ED0)
{
    NoteLight(base, ctx.r7.u32, Type::Directional);
    __imp__sub_822C2ED0(ctx, base);
}
