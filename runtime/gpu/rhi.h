#pragma once
// Thin render hardware interface. Every graphics-API call of runtime/gpu goes through it, so
// the D3D12 backend (primary) and the Phase 6 Vulkan backend are interchangeable. API-specific
// code lives only in the backend folders (runtime/gpu/d3d12/, later runtime/gpu/vulkan/;
// CLAUDE.md §2 "Respect the RHI boundary"); this header and its users stay API-neutral. Phase 2 milestone 1 needs only a swap chain: clear the back buffer
// and present; the interface grows with the command processor.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Rhi
{
    struct NativeWindow
    {
        void* hwnd = nullptr; // Win32 HWND
    };

    class Device
    {
    public:
        virtual ~Device() = default;

        virtual std::string AdapterName() const = 0;

        // One frame: BeginFrame waits for the next back buffer to be free and opens command
        // recording into it; EndFrame submits the commands and presents. Calls between them
        // record into the frame. All frame calls come from one thread at a time.
        virtual bool BeginFrame() = 0;
        virtual void ClearBackBuffer(const float rgba[4]) = 0;
        virtual bool EndFrame(uint32_t sync_interval) = 0;

        // Debug markers around passes (PIX / RenderDoc / Nsight, CLAUDE.md §8).
        virtual void PushMarker(const char* name) = 0;
        virtual void PopMarker() = 0;

        // Resize the back buffers (outside BeginFrame/EndFrame). False on failure (logged).
        virtual bool Resize(uint32_t width, uint32_t height) = 0;

        // Compile HLSL (XenosRecomp output with xenos_shader_common.h) to this backend's
        // bytecode. Thread-safe. False with the compiler's messages in error.
        virtual bool CompileShader(const std::string& hlsl, bool pixel, std::vector<uint8_t>& bytecode,
                                   std::string& error) = 0;
    };

    // RAII debug marker: the RHI-level PIXScopedEvent.
    class ScopedMarker
    {
    public:
        ScopedMarker(Device& device, const char* name) : m_device(device) { m_device.PushMarker(name); }
        ~ScopedMarker() { m_device.PopMarker(); }
        ScopedMarker(const ScopedMarker&) = delete;
        ScopedMarker& operator=(const ScopedMarker&) = delete;

    private:
        Device& m_device;
    };

    enum class Backend
    {
        D3D12, // primary (Windows)
    };

    struct DeviceDesc
    {
        NativeWindow window;
        uint32_t width = 0, height = 0;
        bool validation = false; // backend debug/validation layer (D3D12 debug layer)
    };

    // Create a device of the given backend (rhi.cpp). Returns nullptr on failure (logged).
    std::unique_ptr<Device> CreateDevice(Backend backend, const DeviceDesc& desc);
}
