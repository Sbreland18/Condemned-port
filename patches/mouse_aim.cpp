// Direct (1:1) mouse aim through the title's own mouse path.
//
// The title still has the PC mouse look of its engine. The player look update sub_8295A730
// starts by reading two axis commands from the bind manager (getter sub_8292D758, r3 = bind
// manager from sub_8292DA58, r4 = command id, value in f1):
//     0x8295A75C  li r4,12 ; bl 0x8292D758 ; fmr f30,f1     command 12 "Yaw"
//     0x8295A768  li r4,11 ; bl 0x8292D758 ; fmr f29,f1     command 11 "Pitch"
// (command names and ids from the registration in sub_829816D0: "Pitch" 11, "Yaw" 12,
// "PitchAccel" 22, "YawAccel" 23 with type 2 = axis.) The gamepad's right stick arrives later in
// the same function as YawAccel/PitchAccel, through a dead zone and an edge-acceleration curve.
// Yaw/Pitch are added to that result unscaled (zoom factor aside) and taken as the turn for
// this frame in radians: a constant Yaw of 0.01 gave exactly 0.01 in the per-frame yaw delta
// (player object +496; +492 is pitch), the per-frame value that the camera smoothing then
// integrates (an exponential filter, so the total turn equals the sum of the inputs). Positive
// Yaw turns right and positive Pitch looks down (checked in the first level: mouse right turned
// the view right, and mouse up looked down until the pitch sign was flipped below). The
// console has no mouse, so nothing binds these commands and they read 0.
//
// The hook gives them the mouse motion since the previous look update, so each mouse count
// turns the camera by a fixed angle: no dead zone, no acceleration. Only reads made from inside
// sub_8295A730 are changed, so any other reader of the commands sees the title's own values.
// Gyro aim (host_input.cpp) adds its turn through the same path. Without an input provider, or
// with MouseAim = stick and GyroAim = off (bindings.ini), nothing changes.
//
// Camera focus pull. sub_82995128 turns the camera toward the aim-assist target (CameraFocus
// cvars: CameraFocusRangeSqr 0x8320EA0C, CameraFocusScaleMin/Max 0x8320EA18/EA24) only while
// the player is not turning: it reads YawAccel (23) through sub_8292D758 and pulls when
// |YawAccel| <= 0.02. The mouse turns through Yaw, so YawAccel stayed 0 and the pull kept
// slerping the camera (camera+28..+40) back onto the target against the mouse: with a gun out
// the view, and the centred crosshair with it, stuck to an enemy. While that function runs,
// a YawAccel read after a look update that had direct mouse or gyro turn is raised to
// kTurningYawAccel (sign kept), so the title sees the player turning, as it would with the
// stick. A still mouse leaves the pull as the title has it.

#include "input_provider.h"

#include <ppc_recomp_shared.h>

#include <atomic>
#include <cmath>

extern "C" void __imp__sub_8295A730(PPCContext& ctx, uint8_t* base);
extern "C" void __imp__sub_8292D758(PPCContext& ctx, uint8_t* base);
extern "C" void __imp__sub_82995128(PPCContext& ctx, uint8_t* base);

namespace
{
    constexpr uint32_t kCommandPitch = 11;
    constexpr uint32_t kCommandYaw = 12;
    constexpr uint32_t kCommandYawAccel = 23;
    // Just above the focus pull's 0.02 "stick at rest" threshold.
    constexpr double kTurningYawAccel = 0.05;
    constexpr double kRadiansPerDegree = 3.14159265358979323846 / 180.0;

    // Set while the look update runs on this thread: this frame's mouse turn, in radians.
    thread_local bool t_in_look = false;
    thread_local double t_yaw = 0, t_pitch = 0;

    // Direct turn of the latest look update (radians; 0 when the mouse and gyro were still).
    std::atomic<double> g_last_turn_yaw{0.0};
    std::atomic<bool> g_last_turned{false};
    // Set while the camera focus pull runs on this thread.
    thread_local bool t_in_focus_pull = false;
}

// Player look update.
PPC_FUNC(sub_8295A730)
{
    float yaw_degrees = 0, pitch_degrees = 0;
    const bool direct = Kernel::TakeLookDelta(yaw_degrees, pitch_degrees);
    t_in_look = direct;
    t_yaw = yaw_degrees * kRadiansPerDegree;
    t_pitch = -pitch_degrees * kRadiansPerDegree; // provider: + looks up; Pitch: + looks down
    g_last_turn_yaw.store(direct ? t_yaw : 0.0, std::memory_order_relaxed);
    g_last_turned.store(direct && (yaw_degrees != 0.0f || pitch_degrees != 0.0f), std::memory_order_relaxed);
    __imp__sub_8295A730(ctx, base);
    t_in_look = false;
}

// Bind manager: value of a command (the binding with the largest magnitude).
PPC_FUNC(sub_8292D758)
{
    const uint32_t command = ctx.r4.u32;
    __imp__sub_8292D758(ctx, base);
    if (t_in_focus_pull && command == kCommandYawAccel && g_last_turned.load(std::memory_order_relaxed) &&
        std::fabs(ctx.f1.f64) < kTurningYawAccel)
    {
        ctx.f1.f64 = g_last_turn_yaw.load(std::memory_order_relaxed) < 0.0 ? -kTurningYawAccel : kTurningYawAccel;
        return;
    }
    if (!t_in_look)
        return;
    if (command == kCommandYaw)
        ctx.f1.f64 += t_yaw;
    else if (command == kCommandPitch)
        ctx.f1.f64 += t_pitch;
}

// Camera focus pull toward the aim-assist target (see the top of the file).
PPC_FUNC(sub_82995128)
{
    t_in_focus_pull = true;
    __imp__sub_82995128(ctx, base);
    t_in_focus_pull = false;
}
