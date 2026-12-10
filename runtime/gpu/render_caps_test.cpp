// Unit test for the rendering-tier choice (render_caps.h). No GPU needed.
#include "render_caps.h"

#include <cstdio>
#include <cstdlib>

namespace
{
    int g_failures = 0;
    void Expect(bool ok, const char* what)
    {
        if (!ok)
        {
            printf("FAILED: %s\n", what);
            g_failures++;
        }
    }

    Rhi::RenderCaps Gpu(const char* name, Rhi::GpuVendor vendor, bool rt, bool dlss)
    {
        Rhi::RenderCaps c;
        c.api = "D3D12";
        c.adapter = name;
        c.vendor = vendor;
        c.ray_tracing = rt;
        c.dlss = dlss;
        return c;
    }
} // namespace

int main()
{
    using Rhi::RenderTier;
    using Rhi::TierRequest;
    using V = Rhi::GpuVendor;
    const auto rtx5090 = Gpu("NVIDIA GeForce RTX 5090", V::Nvidia, true, true);
    const auto rtx5070l = Gpu("NVIDIA GeForce RTX 5070 Ti Laptop GPU", V::Nvidia, true, true);
    const auto pro = Gpu("NVIDIA RTX PRO 6000 Blackwell Workstation Edition", V::Nvidia, true, true);
    const auto rtx3080 = Gpu("NVIDIA GeForce RTX 3080 Ti", V::Nvidia, true, true);
    const auto rtx500 = Gpu("NVIDIA RTX 500 Ada Generation Laptop GPU", V::Nvidia, true, true);
    const auto rx9070 = Gpu("AMD Radeon RX 9070 XT", V::Amd, true, false);
    const auto gtx1060 = Gpu("NVIDIA GeForce GTX 1060 6GB", V::Nvidia, false, false);
    const auto amd5090 = Gpu("AMD something RTX 5090", V::Amd, true, false);

    Expect(rtx5090.Rtx50() && rtx5070l.Rtx50() && pro.Rtx50(), "RTX 50 names recognised");
    Expect(!rtx3080.Rtx50() && !rtx500.Rtx50() && !amd5090.Rtx50(), "not RTX 50");
    Expect(ChooseTier(rtx5090, TierRequest::Auto) == RenderTier::Full, "5090 -> full");
    auto no_dlss = rtx5090;
    no_dlss.dlss = false;
    Expect(ChooseTier(no_dlss, TierRequest::Auto) == RenderTier::RayTraced, "5090 without DLSS -> ray traced");
    Expect(ChooseTier(rtx3080, TierRequest::Auto) == RenderTier::RayTraced, "3080 Ti -> ray traced");
    Expect(ChooseTier(rx9070, TierRequest::Auto) == RenderTier::RayTraced, "RX 9070 -> ray traced");
    Expect(ChooseTier(gtx1060, TierRequest::Auto) == RenderTier::Raster, "no DXR -> raster");
    Expect(ChooseTier(rtx3080, TierRequest::Full) == RenderTier::RayTraced, "full requested on a 3080 falls back");
    Expect(ChooseTier(gtx1060, TierRequest::Full) == RenderTier::Raster, "full requested without DXR falls back to raster");
    Expect(ChooseTier(rtx5090, TierRequest::RayTraced) == RenderTier::RayTraced, "cap to ray traced");
    Expect(ChooseTier(rtx5090, TierRequest::Raster) == RenderTier::Raster, "cap to raster");

    auto neural = rtx3080;
    Expect(!neural.Neural(), "no LinAlg by default");
    neural.shader_model = 0x6A;
    Expect(!neural.Neural(), "SM 6.10 without a LinAlg tier is not neural");
    neural.linalg_tier = 0x10;
    Expect(neural.Neural(), "SM 6.10 + LinAlg 1.0 is neural");
    Expect(!Rhi::DescribeCaps(neural, RenderTier::RayTraced, TierRequest::Auto).empty(), "description");

    if (g_failures != 0)
        return EXIT_FAILURE;
    printf("render_caps: all checks passed\n");
    return EXIT_SUCCESS;
}
