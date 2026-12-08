// Windows display queries for the D3D12 backend that need wingdi.h (DisplayConfig), kept out of
// d3d12_device.cpp, which builds with NOGDI (wingdi.h's ERROR collides with LogSeverity::ERROR).

#include "d3d12_backend.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <cwchar>
#include <vector>

namespace Rhi
{
    // The "SDR content brightness" Windows uses for SDR apps on an HDR display (Settings >
    // Display > HDR), in nits, for the display whose GDI name is gdi_name (DXGI_OUTPUT_DESC1::
    // DeviceName, e.g. \\.\DISPLAY1). 0 if it cannot be read.
    float SdrWhiteLevelNits(const wchar_t* gdi_name)
    {
        UINT32 path_count = 0, mode_count = 0;
        if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count) != ERROR_SUCCESS)
            return 0.0f;
        std::vector<DISPLAYCONFIG_PATH_INFO> paths(path_count);
        std::vector<DISPLAYCONFIG_MODE_INFO> modes(mode_count);
        if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths.data(), &mode_count, modes.data(), nullptr) != ERROR_SUCCESS)
            return 0.0f;
        for (UINT32 i = 0; i < path_count; i++)
        {
            DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
            source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
            source.header.size = sizeof(source);
            source.header.adapterId = paths[i].sourceInfo.adapterId;
            source.header.id = paths[i].sourceInfo.id;
            if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS || wcscmp(source.viewGdiDeviceName, gdi_name) != 0)
                continue;
            DISPLAYCONFIG_SDR_WHITE_LEVEL white{};
            white.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL;
            white.header.size = sizeof(white);
            white.header.adapterId = paths[i].targetInfo.adapterId;
            white.header.id = paths[i].targetInfo.id;
            if (DisplayConfigGetDeviceInfo(&white.header) != ERROR_SUCCESS)
                return 0.0f;
            return float(white.SDRWhiteLevel) * 80.0f / 1000.0f; // documented unit: 1000 = 80 nits
        }
        return 0.0f;
    }
}
