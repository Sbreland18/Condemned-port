#pragma once
// Entry point of the D3D12 RHI backend (d3d12_device.cpp). Only rhi.cpp includes this.

#include "rhi.h"

namespace Rhi
{
    std::unique_ptr<Device> CreateD3D12Device(const DeviceDesc& desc);
}