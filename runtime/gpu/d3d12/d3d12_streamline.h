#pragma once
// NVIDIA Streamline inside the D3D12 backend (d3d12_streamline.cpp): DLSS Super Resolution
// now, Reflex next. Streamline SDK v2.14.16, pinned and fetched by tools/fetch_sdks.py into
// runtime/thirdparty/streamline/ (docs/third-party-licenses.md); built only when CMake finds it
// (CONDEMNED_HAS_STREAMLINE).
//
// Manual hooking (Streamline's ProgrammingGuideManualHooking.md): the backend keeps native
// D3D12 / DXGI objects everywhere except where Streamline must see the call. The command queue
// is created through Streamline's proxy of the device, and the swap chain through its proxy of
// the factory, so presents, buffer fetches and resizes go through Streamline's swap chain proxy.
// Over-the-air updates are off: only the pinned, NVIDIA-signed DLLs next to the executable run.

#include "d3d12_upscalers.h"

#include <cstdint>
#include <memory>

struct ID3D12Device;
struct _LUID;

namespace Rhi::D3D12
{
    class Streamline
    {
    public:
        // On an NVIDIA adapter: checks sl.interposer.dll's signature next to the executable, loads
        // it and initialises Streamline for the device. nullptr when this build has no
        // Streamline, the GPU is not NVIDIA, or anything fails (logged); the backend then runs
        // without it.
        static std::unique_ptr<Streamline> Create(ID3D12Device* device, uint32_t vendor_id, const _LUID& adapter);
        // slShutdown. Release every proxy (swap chain, factory, device) first.
        ~Streamline();

        // Replaces *object (an owned reference to an IDXGIFactory or ID3D12Device) with
        // Streamline's proxy of it, which takes over that reference. False (and *object
        // unchanged) on failure.
        bool Upgrade(void** object);

        bool DlssSupported() const { return m_dlss; }

        struct State;

    private:
        Streamline() = default;
        std::unique_ptr<State> m_state;
        bool m_dlss = false;

        friend std::unique_ptr<UpscalerBackend> CreateDlssUpscaler(Streamline* streamline, const UpscalerDesc& desc);
    };

    // DLSS Super Resolution through Streamline (DLAA when render and display sizes are equal).
    // nullptr without Streamline or DLSS support (logged).
    std::unique_ptr<UpscalerBackend> CreateDlssUpscaler(Streamline* streamline, const UpscalerDesc& desc);
}
