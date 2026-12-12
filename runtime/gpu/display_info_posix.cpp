// Display queries (display_info.h) where there is no Windows display API (Linux, Steam Deck).
// Not implemented there yet: the window's display is reported as not found, so the Vulkan
// backend logs that and presents SDR when HDR is requested, and the SDR white level as
// unknown (0), as on Windows when it cannot be read.

#include "display_info.h"
#include "log.h"

#include <atomic>

Rhi::DisplayHdrInfo Rhi::QueryWindowDisplay(void* window)
{
    (void)window;
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true))
        LOG_GPU(INFO, "Display HDR query: not implemented on this system (Windows only so far); HDR output stays SDR");
    return {};
}

uint64_t Rhi::WindowDisplayKey(void* window)
{
    (void)window;
    return 0; // VERIFIED_NOOP: no display query here (QueryWindowDisplay above), so nothing to re-check
}

float Rhi::SdrWhiteLevelNits(const wchar_t* gdi_name)
{
    (void)gdi_name;
    return 0.0f; // VERIFIED_NOOP: no OS SDR brightness setting outside Windows; callers treat 0 as unknown
}
