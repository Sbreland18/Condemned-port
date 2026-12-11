#pragma once
// Launch-time shader build (CLAUDE.md §5.3): the title's pixel shaders are compiled to DXIL in
// the background before they are first drawn, so a first run on a machine does not stall on
// DXC (about 8 ms per shader) when a level shows them.
//
// The shaders come from the title's shader libraries (ShaderLibraries\*.ShaderLib00p inside
// the .Arch00 archives, or a loose file of that path in the mods folder). They hold the
// title's shaders in the older container layout of the D3D library
// (tools/XenosRecomp/XenosRecomp/legacy_container.cpp): flags 0x102A0E00 (pixel) or
// 0x102A0E01 (vertex), the header size, the microcode size, then the microcode after the header.
//
// Only pixel shaders are built. The command processor translates a pixel shader for the
// interpolator count of the draw (SQ_PROGRAM_CNTL: the vertex shader's exports and the pixel
// shader's registers), so each is built for every count from 1 to the count its container
// declares (shader description +0x10, (value >> 5) & 0x1F); at run time the count was the
// declared one or lower for every library pixel shader seen. Vertex shaders are not built:
// the D3D library patches each vertex shader's fetch instructions for the vertex declaration
// it is drawn with, so the microcode the GPU receives is never the one in the library.
//
// The DXIL goes into the backend's disk cache (Rhi::Device::PrecompileShader), which the
// command processor's compiles then read. Shaders already cached are skipped, so later
// launches only translate (tens of milliseconds, on worker threads).

#include <atomic>
#include <thread>
#include <vector>

namespace Rhi
{
    class Device;
}

class ShaderPrebuild
{
public:
    ShaderPrebuild() = default;
    ~ShaderPrebuild();
    ShaderPrebuild(const ShaderPrebuild&) = delete;
    ShaderPrebuild& operator=(const ShaderPrebuild&) = delete;

    // Starts the build on background threads (the game directory must be set: Runner::Load).
    // `device` must outlive this object.
    void Start(Rhi::Device& device);

    // Runs the build on this thread with every core but one, at normal priority, and logs
    // "Shader prebuild progress: N of M" every 5% (the launcher's shader step, through
    // Condemned --prebuild-shaders, follows these lines). Returns when it is done.
    void RunNow(Rhi::Device& device);

private:
    void Run(Rhi::Device& device);

    std::thread m_thread;
    std::atomic<bool> m_stop{false};
    bool m_now = false;
};
