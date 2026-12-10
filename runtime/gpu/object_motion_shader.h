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
// arms), or (0, 0, 0, arms) where the draw has no previous constants (the camera motion is used
// there). arms: 1 where the draw's near plane (clip w - z) is not the scene camera's
// (g_MotionParams.w): the first-person arms' own camera (element_masks.h).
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

    // Geometry capture variant of a translated vertex shader (scene_capture.h): the shader runs
    // unchanged, then its position (after the viewport epilogue, which the capture draw sets
    // to the identity, so the guest's clip position) is multiplied by g_ClipToWorld (b3
    // space4, four float4 rows: clip to world relative to the eye, homogeneous) and divided by
    // w. SV_Position then holds the vertex's eye-relative world position (w = 1), which stream
    // output captures.
    bool MakeCaptureVariant(const std::string& hlsl, std::string& out, std::string& error);
}
