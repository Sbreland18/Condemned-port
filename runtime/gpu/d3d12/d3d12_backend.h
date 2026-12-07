#pragma once
// Entry points of the D3D12 RHI backend. Only rhi.cpp and the backend's own files include this.

#include "rhi.h"

#include <cstdint>
#include <string>
#include <vector>

namespace Rhi
{
    std::unique_ptr<Device> CreateD3D12Device(const DeviceDesc& desc);

    // HLSL -> signed DXIL with dxcompiler.dll (d3d12_shader_compiler.cpp).
    bool CompileD3D12Shader(const std::string& hlsl, bool pixel, std::vector<uint8_t>& bytecode, std::string& error);
}