#pragma once
// Denoiser for the ray-traced global illumination (Phase 5, docs/phase5-rt.md "Denoising
// (RtNrd)"): NVIDIA NRD's ReBLUR (diffuse), its compute shaders run through the RHI's
// fixed-binding pipelines (Rhi::FixedComputeDesc), so nothing here is D3D12-specific. NRD
// (runtime/thirdparty/nrd, tools/fetch_sdks.py) is optional at build time: without it Create
// fails with a reason.
//
// One instance denoises one rectangle of the screen of a fixed size, keeping its own history
// (RtScene keeps one per tile of the frame: the game's predicated tiling traces and applies
// each tile in turn, so a whole-frame denoise would come too late for the first tiles).

#include "rhi.h"

#include <memory>
#include <string>

class NrdDiffuse
{
public:
    // NRD's inputs, made at the instance's size and written by the caller each frame (encoded
    // with NRD's front-end functions, NRD.hlsli, from the generated nrd_hlsl.h):
    struct Inputs
    {
        Rhi::Texture* motion = nullptr;           // RG16F: the previous frame's uv less this one's (uv: 0-1 over the size)
        Rhi::Texture* normal_roughness = nullptr; // R10G10B10A2: NRD_FrontEnd_PackNormalAndRoughness, world normal
        Rhi::Texture* view_z = nullptr;           // R32F: linear view depth (positive), kOutside where nothing to denoise
        Rhi::Texture* radiance = nullptr;         // RGBA16F: REBLUR_FrontEnd_PackRadianceAndNormHitDist
    };
    // Matrices as NRD takes them: column-major, column vectors, not jittered; the world space is
    // the caller's (the same for this frame's and the previous frame's).
    struct Frame
    {
        float view_to_clip[16] = {}, view_to_clip_prev[16] = {};
        float world_to_view[16] = {}, world_to_view_prev[16] = {};
        bool reset = false; // the previous frame's inputs do not continue into this one's
    };
    // REBLUR_FrontEnd_GetNormHitDist's parameters (hit distances are normalised by
    // A + B * viewZ, in world units; ReblurHitDistanceParameters), the view depth beyond which
    // nothing is denoised, and the depth that marks a pixel with nothing there.
    static constexpr float kHitDistanceA = 100.0f, kHitDistanceB = 0.1f, kHitDistanceC = 20.0f;
    static constexpr float kRange = 100000.0f, kOutside = 1.0e7f;

    // nullptr (error set) without NRD in the build or if its pipelines do not build.
    static std::unique_ptr<NrdDiffuse> Create(Rhi::Device& device, uint32_t width, uint32_t height, std::string& error);
    ~NrdDiffuse();
    NrdDiffuse(const NrdDiffuse&) = delete;
    NrdDiffuse& operator=(const NrdDiffuse&) = delete;

    uint32_t Width() const;
    uint32_t Height() const;
    const Inputs& GetInputs() const;
    // Records the denoiser's dispatches (PIX markers per pass); the denoised radiance and
    // normalised hit distance (REBLUR_BackEnd_UnpackRadianceAndNormHitDist), or nullptr if it
    // could not run (logged once).
    Rhi::Texture* Denoise(const Frame& frame);

    struct Impl;

private:
    explicit NrdDiffuse(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> m_impl;
};
