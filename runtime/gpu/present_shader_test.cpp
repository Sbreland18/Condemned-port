// present_shaders test: the D3D12 present pass's shaders (SDR blit and the HDR10 expansion /
// ST.2084 encode, d3d12_device.cpp) compile with dxcompiler.dll. The HDR path only runs when
// the display is in HDR mode, so this keeps it from breaking unseen. No GPU or game data needed.

#include "d3d12/d3d12_backend.h"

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
    std::printf("present shaders (SDR, HDR10) compiled\n");
    return 0;
}
