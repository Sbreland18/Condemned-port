// HLSL -> SPIR-V for the Vulkan backend, with the DirectX Shader Compiler that XenosRecomp ships
// (tools/XenosRecomp/thirdparty/dxc-bin, dxcompiler.dll copied next to the executable at build
// time; this build of it has the SPIR-V code generator, which the Windows SDK's does not).
//
// Register mapping: DXC's default, register(xN, spaceM) -> descriptor set M, binding N, so the
// D3D12 backend's spaces (xenos_shader_common.h: bindless textures t0 space0-2, samplers s0
// space3, constant blocks b0-b3 space4) become sets 0-4. Constant buffers keep D3D12's packing
// (-fvk-use-dx-layout), so the constant data the renderer writes is the same for both backends.

#include "vulkan_common.h"
#include "log.h"

#include <objidl.h> // IStream, excluded by WIN32_LEAN_AND_MEAN
#include <dxcapi.h>
#include <wrl/client.h>

#include <mutex>

using Microsoft::WRL::ComPtr;

namespace
{
    // One compiler per thread (an IDxcCompiler3 is not to be shared between threads).
    std::mutex g_mutex; // guards loading the DLL
    bool g_tried = false;
    DxcCreateInstanceProc g_create = nullptr;
    thread_local ComPtr<IDxcCompiler3> t_compiler;

    bool LoadCompiler()
    {
        if (t_compiler != nullptr)
            return true;
        {
            std::lock_guard lock(g_mutex);
            if (!g_tried)
            {
                g_tried = true;
                HMODULE module = LoadLibraryExW(L"dxcompiler.dll", nullptr, LOAD_LIBRARY_SEARCH_APPLICATION_DIR);
                if (module == nullptr)
                    LOG_GPU(ERROR, "Vulkan: dxcompiler.dll not found next to the executable: shaders cannot be compiled");
                else
                    g_create = reinterpret_cast<DxcCreateInstanceProc>(GetProcAddress(module, "DxcCreateInstance"));
            }
        }
        if (g_create == nullptr || FAILED(g_create(CLSID_DxcCompiler, IID_PPV_ARGS(&t_compiler))))
        {
            LOG_GPU(ERROR, "Vulkan: DxcCreateInstance failed: shaders cannot be compiled");
            t_compiler.Reset();
            return false;
        }
        return true;
    }
}

bool Rhi::Vulkan::CompileSpirv(const std::string& hlsl, const wchar_t* profile, std::vector<uint8_t>& spirv, std::string& error)
{
    spirv.clear();
    if (!LoadCompiler())
    {
        error = "no shader compiler";
        return false;
    }
    DxcBuffer source{};
    source.Ptr = hlsl.data();
    source.Size = hlsl.size();
    source.Encoding = DXC_CP_UTF8;
    const std::wstring target = std::wstring(L"-T ") + profile;
    const wchar_t* args[] = {
        target.c_str(),
        L"-HV 2021",
        L"-spirv",
        L"-fspv-target-env=vulkan1.3",
        L"-fvk-use-dx-layout",
        L"-Wno-ignored-attributes",
    }; // (-Qstrip_reflect and -Qstrip_debug are D3D-only: SPIR-V output carries no reflection blob)
    ComPtr<IDxcResult> result;
    if (FAILED(t_compiler->Compile(&source, args, UINT(std::size(args)), nullptr, IID_PPV_ARGS(&result))))
    {
        error = "IDxcCompiler3::Compile failed";
        return false;
    }
    HRESULT status = E_FAIL;
    result->GetStatus(&status);
    if (FAILED(status))
    {
        ComPtr<IDxcBlobUtf8> errors;
        if (SUCCEEDED(result->GetOutput(DXC_OUT_ERRORS, IID_PPV_ARGS(&errors), nullptr)) && errors != nullptr)
            error.assign(errors->GetStringPointer(), errors->GetStringLength());
        else
            error = "compilation failed";
        return false;
    }
    ComPtr<IDxcBlob> object;
    if (FAILED(result->GetOutput(DXC_OUT_OBJECT, IID_PPV_ARGS(&object), nullptr)) || object == nullptr)
    {
        error = "no SPIR-V output";
        return false;
    }
    const auto* p = static_cast<const uint8_t*>(object->GetBufferPointer());
    spirv.assign(p, p + object->GetBufferSize());
    return true;
}
