#pragma once
// Per-object motion vectors (docs/phase4-modern.md "Per-object motion vectors"): variants of the
// translated scene shaders that also give each pixel's motion. Host-side processing of
// XenosRecomp's HLSL (CLAUDE.md §8); nothing in /recomp/ or the translation itself changes.
//
// Vertex shader: the translated main becomes a function that runs twice, once with this
// frame's constants (b0) and once with the draw's previous-frame constants
// (g_PreviousConstants, b3 space4, Rhi::ConstantBlock::Previous). Both clip positions, after
// the viewport / jitter epilogue, go to two extra interpolants (TEXCOORD16, TEXCOORD17). Both
// carry the same jitter (this frame's NDC offset), so it cancels in their difference.
// Pixel shader: the translated main runs unchanged (alpha test included) and the wrapper also
// writes SV_Target1 = (previous - current position in pixels, +y down; 1 = has object motion;
// 0), or 0 where the draw has no previous constants (the camera motion is used there).
//
// The previous-constants block: float4 g_PreviousConstants[256] (c0-c255 of the previous
// frame, or this frame's when there is none) and float4 g_MotionParams (x: 1 if the previous
// constants are the draw's, y, z: viewport width and height in pixels).

#include <string>

namespace ObjectMotionShader
{
    constexpr unsigned kPreviousBlockFloat4s = 257;

    // False with a reason if the HLSL is not in the shape the variant relies on (then the draw
    // keeps the original shader and gets the camera's motion).
    bool MakeVariant(const std::string& hlsl, bool pixel, std::string& out, std::string& error);
}
