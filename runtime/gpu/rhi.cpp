// RHI backend selection. The only place outside the backend folders that names a backend.

#include "rhi.h"
#include "d3d12/d3d12_backend.h"
#include "log.h"

std::unique_ptr<Rhi::Device> Rhi::CreateDevice(Backend backend, const DeviceDesc& desc)
{
    switch (backend)
    {
    case Backend::D3D12:
        return CreateD3D12Device(desc);
    }
    LOG_GPU(ERROR, "RHI: unknown backend %d", int(backend));
    return nullptr;
}