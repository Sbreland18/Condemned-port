#pragma once
// Entry point of the Vulkan RHI backend (Phase 6, docs/phase6-vulkan.md). Only rhi.cpp and the
// backend's own files include this.

#include "rhi.h"

#include <memory>

namespace Rhi
{
    // nullptr (logged) where Vulkan cannot start: no Vulkan driver, or the backend is not built
    // yet. The caller then uses D3D12 (presenter.cpp).
    std::unique_ptr<Device> CreateVulkanDevice(const DeviceDesc& desc);
}
