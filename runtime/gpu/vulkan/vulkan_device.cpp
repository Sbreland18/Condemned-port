// Vulkan RHI backend (Phase 6, docs/phase6-vulkan.md): the sibling of runtime/gpu/d3d12/
// behind the same Rhi::Device interface. CondemnedGpuVulkan is the only target that will include
// Vulkan headers (CLAUDE.md §2, RHI boundary).
//
// Milestone 0 (this file so far): the entry point and the check for a Vulkan driver. The
// device itself waits for the third-party pieces in docs/phase6-vulkan.md ("Third-party
// pieces"), which are not fetched yet; until then CreateVulkanDevice says so and returns
// nullptr, and the presenter uses D3D12.

#include "vulkan_backend.h"
#include "log.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define NOGDI // wingdi.h defines ERROR, which collides with LogSeverity::ERROR
#include <windows.h>
#endif

namespace
{
    // The Vulkan loader ships with the GPU driver (System32 on Windows); it is loaded at run
    // time so the game starts without it.
    bool VulkanLoaderPresent()
    {
#ifdef _WIN32
        HMODULE loader = LoadLibraryExW(L"vulkan-1.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (loader == nullptr)
            return false;
        const bool entry = GetProcAddress(loader, "vkGetInstanceProcAddr") != nullptr;
        FreeLibrary(loader);
        return entry;
#else
        return false; // Linux and macOS come after the Windows backend (docs/phase6-vulkan.md)
#endif
    }
}

std::unique_ptr<Rhi::Device> Rhi::CreateVulkanDevice(const DeviceDesc& desc)
{
    (void)desc;
    if (!VulkanLoaderPresent())
    {
        LOG_GPU(ERROR, "Vulkan: no Vulkan driver (vulkan-1.dll with vkGetInstanceProcAddr) on this system");
        return nullptr;
    }
    LOG_GPU(ERROR, "Vulkan: a Vulkan driver is present, but the Vulkan backend is not built yet (Phase 6, milestone 0; "
                   "docs/phase6-vulkan.md)");
    return nullptr;
}
