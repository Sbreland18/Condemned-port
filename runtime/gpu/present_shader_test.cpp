// present_shaders test: the present pass's shaders (present_shaders.h: SDR blit, the HDR10
// expansion / ST.2084 encode, the overlay's blend) compile with dxcompiler.dll, to DXIL for the
// D3D12 backend and to SPIR-V for the Vulkan backend. The HDR path only runs when the display is
// in HDR mode, so this keeps it from breaking unseen. No GPU or game data needed.

#include "d3d12/d3d12_backend.h"
#include "vulkan/vulkan_backend.h"

#include <cstdio>
#include <string>

int main()
{
    std::string error;
    if (!Rhi::CompileD3D12PresentShaders(error))
    {
        std::fprintf(stderr, "present shaders failed to compile: %s\n", error.c_str());
        return 1;
    }
    std::printf("present shaders (SDR, HDR10) compiled to DXIL\n");
    bool built = false;
    if (!Rhi::CompileVulkanPresentShaders(error, built))
    {
        std::fprintf(stderr, "present shaders failed to compile to SPIR-V: %s\n", error.c_str());
        return 1;
    }
    std::printf(built ? "present shaders (SDR, HDR10, overlay) compiled to SPIR-V\n"
                      : "no Vulkan backend in this build: SPIR-V not checked\n");
    return 0;
}
