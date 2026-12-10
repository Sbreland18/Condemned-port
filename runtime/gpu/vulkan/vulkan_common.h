#pragma once
// Vulkan headers for the Vulkan RHI backend (Phase 6, docs/phase6-vulkan.md). Only files in
// runtime/gpu/vulkan/ include this (CLAUDE.md §2, RHI boundary).
//
// volk loads Vulkan's functions at run time from the driver's loader (vulkan-1.dll), so the game
// starts on systems without Vulkan; Vulkan Memory Allocator takes its functions from volk.
// Both are compiled once, in vulkan_libs.cpp.

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define NOGDI // wingdi.h defines ERROR, which collides with LogSeverity::ERROR
#include <windows.h>
#define VK_USE_PLATFORM_WIN32_KHR
#endif

#include <volk.h>

#define VMA_STATIC_VULKAN_FUNCTIONS 0
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 1
#include <vk_mem_alloc.h>

#include <cstdint>
#include <string>
#include <vector>

namespace Rhi::Vulkan
{
    // HLSL (XenosRecomp output with xenos_shader_common.h, or the backend's own shaders) to
    // SPIR-V with the DirectX Shader Compiler next to the executable (vulkan_shader_compiler.cpp).
    // profile: "vs_6_0", "ps_6_0", "cs_6_5" ... Thread-safe. False with the compiler's messages.
    bool CompileSpirv(const std::string& hlsl, const wchar_t* profile, std::vector<uint8_t>& spirv, std::string& error);
}
