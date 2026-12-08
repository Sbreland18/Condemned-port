// The title's main scene camera, for the renderer's scene buffers export: linear depth,
// normals and motion vectors (runtime/gpu/scene_buffers.h, CLAUDE.md §5.4 / §8).
//
// sub_822AB060(r3, r4 mode, r5 object transform, r6, r7 render context) sets the per-object
// shader parameters before the engine draws an object (the parameters are the engine's global
// shader-parameter records, named by their constructors sub_830EEF60.. : fScene_FarZ at
// 0x831AA8F0, fScene_NearZ 0x831AA914, mObjectToClip 0x831AA960, mObjectToWorld 0x831AA9C0,
// vObjectSpaceEyePos 0x831AAF24, value at +32 of each; matrices set through sub_8227A7C8):
//   mode 0  mObjectToWorld = the object's transform (r5), mObjectToClip = the product
//           sub_8229D0F0(context+236, r5), vObjectSpaceEyePos = context+640 in object space
//   mode 1  mObjectToWorld = context+300 (identity), mObjectToClip = context+236,
//           vObjectSpaceEyePos = context+640..648 (world geometry)
//   mode 2  mObjectToWorld = context+300, mObjectToClip = context+108 (view space)
// So context+236 is the camera's world-to-clip matrix, context+108 its view-to-clip
// (projection) and context+640 the eye. Logged at run time in the first level (one sample):
//   +108  0.6621 0 0 0 | 0 1.5890 0 0 | 0 0 1 -4.3 | 0 0 1 0
//   +236  0.6621 0 0 1745.26 | 0 1.5890 0 4113.75 | 0 0 1 -658.41 | 0 0 1 -654.11
//   +640  (-2636.00, -2588.89, 654.11)
// i.e. row-major matrices acting on column vectors (translation in the fourth column; the
// eye maps to clip w = 0), a projection with near plane 4.3 and no far plane (clip z = view z
// - 4.3, w = view z, so depth = 1 - 4.3 / view z), and a 2.4 : 1 aspect at 1728 x 720.
//
// The render context lives on the game's render thread's stack (0x4010EC40..0x4010F0A0 in
// that run) and several cameras draw in a frame: the player's view (most objects), a second
// pass with the same eye, and others with their own eye (e.g. 4.3 vs 0.01 near plane). The
// scene camera of a frame is the world-to-clip matrix that the most objects (modes 0 and 1)
// were drawn with; each change of the leader is handed to the renderer for the frame being
// built (Video::SetSceneCamera), which reads it at that frame's swap.
#include "kernel_video.h"
#include "log.h"
#include <ppc_recomp_shared.h>
#include <cstring>
#include <mutex>
#include <unordered_map>

extern "C" void __imp__sub_822AB060(PPCContext& ctx, uint8_t* base);

namespace
{
    constexpr uint32_t kWorldToClip = 236, kViewToClip = 108, kEye = 640;

    struct FrameCameras
    {
        uint64_t frame = 0;
        std::unordered_map<uint64_t, uint32_t> draws; // world-to-clip hash -> objects drawn
        uint64_t leader = 0;
        uint32_t leader_draws = 0;
    };
    std::mutex g_mutex;
    FrameCameras g_frame;

    float ReadFloat(const uint8_t* base, uint32_t address)
    {
        uint32_t v;
        memcpy(&v, base + address, 4);
        v = __builtin_bswap32(v);
        float f;
        memcpy(&f, &v, 4);
        return f;
    }

    uint64_t Hash(const uint8_t* bytes, size_t size)
    {
        uint64_t h = 0xCBF29CE484222325ull; // FNV-1a 64
        for (size_t i = 0; i < size; ++i)
            h = (h ^ bytes[i]) * 0x100000001B3ull;
        return h;
    }

    void NoteDraw(const uint8_t* base, uint32_t context)
    {
        const uint64_t hash = Hash(base + context + kWorldToClip, 64);
        const uint64_t frame = Video::SwapsIssued() + 1;
        std::lock_guard lock(g_mutex);
        if (g_frame.frame != frame)
        {
            g_frame.frame = frame;
            g_frame.draws.clear();
            g_frame.leader = 0;
            g_frame.leader_draws = 0;
        }
        const uint32_t draws = ++g_frame.draws[hash];
        if (draws <= g_frame.leader_draws)
            return;
        g_frame.leader_draws = draws;
        if (g_frame.leader == hash)
            return;
        g_frame.leader = hash;
        Video::SceneCamera camera;
        for (int i = 0; i < 16; ++i)
        {
            camera.world_to_clip[i] = ReadFloat(base, context + kWorldToClip + 4 * i);
            camera.view_to_clip[i] = ReadFloat(base, context + kViewToClip + 4 * i);
        }
        for (int i = 0; i < 3; ++i)
            camera.eye[i] = ReadFloat(base, context + kEye + 4 * i);
        Video::SetSceneCamera(frame, camera);
        static bool logged = false;
        if (!logged)
        {
            logged = true;
            LOG_PATCH(INFO, "Scene camera: first one in frame %llu, eye (%.2f, %.2f, %.2f), near plane %.3f",
                      static_cast<unsigned long long>(frame), camera.eye[0], camera.eye[1], camera.eye[2],
                      -camera.view_to_clip[11]);
        }
    }
}

PPC_FUNC(sub_822AB060)
{
    const uint32_t mode = ctx.r4.u32, context = ctx.r7.u32;
    if (mode <= 1 && context != 0)
        NoteDraw(base, context);
    __imp__sub_822AB060(ctx, base);
}
