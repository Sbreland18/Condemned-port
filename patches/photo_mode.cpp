// Photo Mode's free camera (runtime/kernel/photo_mode.h; docs/phase5-rt.md "Photo Mode").
//
// The title builds each view's matrices in sub_8229E9A8(r3 render context, r4 camera,
// r5 projection, r6 viewport rectangle) (disassembly):
//     addi r3,r31,656 ; bl 0x8229edf8      context+656.. = a copy of the camera (r4)
//     addi r28,r31,744 ; bl 0x8229d6b8     normalise the copied rotation (context+744 = r4+88)
//     ...                                  context+640.. = the eye (context+732 = r4+76)
//     bl 0x821a4f20 ; bl 0x8219ee50        the view: the inverse of (eye, rotation), as a matrix
//     bl 0x8229d0f0 (addi r4,r31,108)      context+108 = the projection from r5
//     bl 0x8229d0f0 (addi r5,r31,236)      context+236 = world to clip (patches/scene_camera.cpp)
// so the camera holds the eye at +76 (x y z) and its camera-to-world rotation as a quaternion
// at +88 (x y z w; sub_8219EE50 turns it into the standard rotation matrix). The projection
// holds the tangents of the half field of view at +8 (x) and +12 (y), then the near and far
// planes (+16, +20): logged at run time 1.5104 / 0.6293 / 4.3 / 34179 in the first level
// (2.4 : 1 at 1728 x 720), 0.7567 / 0.3153 in a scripted scene. With the identity rotation the
// camera looks along world +Z with +X right and +Y up (the first level starts with it), and
// turning changes the quaternion's y alone: world +Y is up.
//
// Calls seen in one frame of the first level (return address, viewport, eye):
//   0x8229EDE0  1728 x 720  the player's eye, near 4.3      the main view
//   0x8229EDE0  320 x 240   the player's eye                a small pass with the same view
//   0x8229EDE0  128 x 128   a fixed eye                     a light's view
//   0x822BE530  1728 x 720 and 320 x 240, eye (4744, -2560, -6578), near 0.01 / 4.3: the
//               first-person arms, drawn with a camera of their own (hidden in Photo Mode)
// The main view is the first: return address 0x8229EDE0 with a viewport as wide as the
// frame. While Photo Mode is on, every view from the frozen player's eye (the main view and
// its small pass) is built from the free camera's eye and rotation instead, its field of view
// scaled, and the camera and projection are put back after the call.
//
// The HUD (health bar, prompts, subtitles) is the XUI scene HUDScene.xur (or its larger
// subtitle copies). XuiElement's property table (tools/xui_schema.json, from
// patches/xui_schema_dump.cpp) has Opacity, a float at element+0x14 with no setter, which the
// renderer applies to the element and its children. Between frames on the main thread, the
// scene's element is looked up from its handle (sub_82C8CE08 with the XuiElement class key, as
// patches/xui_center.cpp does; 0 for a handle that no longer exists) and its opacity set to 0
// while Photo Mode hides the HUD, then put back.

#include "photo_mode_hud.h"
#include "photo_mode.h"
#include "log.h"
#include "port_config.h"

#include <ppc_recomp_shared.h>

#include <atomic>
#include <cmath>

extern "C" void __imp__sub_8229E9A8(PPCContext& ctx, uint8_t* base);
extern "C" void __imp__sub_82C8CE08(PPCContext& ctx, uint8_t* base);

namespace
{
    constexpr uint32_t kMainViewReturn = 0x8229EDE0;
    constexpr uint32_t kEye = 76, kRotation = 88;   // camera (r4)
    constexpr uint32_t kTanX = 8, kTanY = 12;       // projection (r5)
    constexpr uint32_t kViewportWidth = 8;          // viewport (r6): left, top, right, bottom
    constexpr uint32_t kWorldToClip = 236;          // context (r3), after the call

    float Load(uint8_t* base, uint32_t address)
    {
        PPCRegister r{};
        r.u32 = PPC_LOAD_U32(address);
        return r.f32;
    }
    void Store(uint8_t* base, uint32_t address, float value)
    {
        PPCRegister r{};
        r.f32 = value;
        PPC_STORE_U32(address, r.u32);
    }

    // Checks, logged twice (the first free view, then the first one turned well away from it):
    // the view the title built looks along the free camera's forward axis.
    int g_checks = 0;
    float g_first_forward[3] = {};

    constexpr uint32_t kElementClassKey = 0x832156B0; // u32: the XuiElement class key
    constexpr uint32_t kOpacity = 0x14;
    std::atomic<uint32_t> g_hud_scene{0};
    // Main thread: the scene whose opacity is changed and what it was (0: none changed).
    uint32_t g_hidden_scene = 0;
    float g_saved_opacity = 1.0f;

    uint32_t Element(PPCContext& ctx, uint8_t* base, uint32_t scene)
    {
        PPCContext c = ctx;
        c.r1.u64 = ctx.r1.u64 - 256; // below the caller's frame
        c.r3.u64 = scene;
        c.r4.u64 = PPC_LOAD_U32(kElementClassKey);
        __imp__sub_82C8CE08(c, base);
        return c.r3.u32;
    }
}

void PhotoModeHudScene(uint32_t scene)
{
    g_hud_scene = scene;
}

void PhotoModeFrame(PPCContext& ctx, uint8_t* base)
{
    const uint32_t scene = g_hud_scene.load();
    const bool hide = Port::Photo::HideHud() && scene != 0;
    if (hide && g_hidden_scene == 0)
    {
        if (const uint32_t element = Element(ctx, base, scene); element != 0)
        {
            g_saved_opacity = Load(base, element + kOpacity);
            Store(base, element + kOpacity, 0.0f);
            g_hidden_scene = scene;
            LOG_PATCH(INFO, "Photo Mode: HUD scene %08X hidden (opacity %.2f -> 0)", scene, g_saved_opacity);
        }
    }
    else if (!hide && g_hidden_scene != 0)
    {
        if (const uint32_t element = Element(ctx, base, g_hidden_scene); element != 0)
            Store(base, element + kOpacity, g_saved_opacity);
        LOG_PATCH(INFO, "Photo Mode: HUD scene %08X shown again", g_hidden_scene);
        g_hidden_scene = 0;
    }
}

PPC_FUNC(sub_8229E9A8)
{
    const uint32_t context = ctx.r3.u32, camera = ctx.r4.u32, projection = ctx.r5.u32, viewport = ctx.r6.u32;
    if (!Port::Photo::Active() || camera == 0 || projection == 0 || viewport == 0)
    {
        __imp__sub_8229E9A8(ctx, base);
        return;
    }
    const bool main = uint32_t(ctx.lr) == kMainViewReturn &&
                      std::fabs(Load(base, viewport + kViewportWidth) - float(Port::Config::Get().render_width)) < 0.5f;
    float eye[3], q[4], saved_eye[3], saved_q[4];
    for (int i = 0; i < 3; i++)
        eye[i] = saved_eye[i] = Load(base, camera + kEye + 4 * i);
    for (int i = 0; i < 4; i++)
        q[i] = saved_q[i] = Load(base, camera + kRotation + 4 * i);
    float fov_scale = 1;
    if (!Port::Photo::ResolveCamera(main, eye, q, &fov_scale))
    {
        __imp__sub_8229E9A8(ctx, base);
        return;
    }
    const float tan_x = Load(base, projection + kTanX), tan_y = Load(base, projection + kTanY);
    for (int i = 0; i < 3; i++)
        Store(base, camera + kEye + 4 * i, eye[i]);
    for (int i = 0; i < 4; i++)
        Store(base, camera + kRotation + 4 * i, q[i]);
    Store(base, projection + kTanX, tan_x * fov_scale);
    Store(base, projection + kTanY, tan_y * fov_scale);
    __imp__sub_8229E9A8(ctx, base);
    for (int i = 0; i < 3; i++)
        Store(base, camera + kEye + 4 * i, saved_eye[i]);
    for (int i = 0; i < 4; i++)
        Store(base, camera + kRotation + 4 * i, saved_q[i]);
    Store(base, projection + kTanX, tan_x);
    Store(base, projection + kTanY, tan_y);

    if (main && g_checks < 2)
    {
        // The rotation's forward column, and the world-to-clip matrix's w row (view depth).
        const float x = q[0], y = q[1], z = q[2], w = q[3];
        const float forward[3] = {2 * (x * z + w * y), 2 * (y * z - w * x), 1 - 2 * (x * x + y * y)};
        float row[3], length = 0;
        for (int i = 0; i < 3; i++)
        {
            row[i] = Load(base, context + kWorldToClip + 48 + 4 * i);
            length += row[i] * row[i];
        }
        length = std::sqrt(length);
        const float agree = length > 0 ? (row[0] * forward[0] + row[1] * forward[1] + row[2] * forward[2]) / length : 0.0f;
        const float turned = g_first_forward[0] * forward[0] + g_first_forward[1] * forward[1] + g_first_forward[2] * forward[2];
        if (g_checks == 0 || turned < 0.94f) // about 20 degrees
        {
            LOG_PATCH(INFO, "Photo Mode: view %d built along the free camera's forward axis (%.3f, %.3f, %.3f): agreement %.5f",
                      g_checks + 1, forward[0], forward[1], forward[2], agree);
            if (g_checks == 0)
                for (int i = 0; i < 3; i++)
                    g_first_forward[i] = forward[i];
            g_checks++;
        }
    }
}
