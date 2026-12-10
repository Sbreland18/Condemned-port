# Runtime (hand-written): kernel shim library, headless boot runner (Phase 1) and the
# windowed runner with the SDL3 window and D3D12 renderer (Phase 2).

if(NOT TARGET CondemnedRecomp)
    message(WARNING "CondemnedRecomp is not available: skipping runtime targets.")
    return()
endif()

# FFmpeg (XMA decoding), see thirdparty/ffmpeg_build/CMakeLists.txt.
add_subdirectory(thirdparty/ffmpeg_build)

# zlib (submodule runtime/thirdparty/zlib, release v1.4): inflate only, for reading the
# title's archives on the host (kernel/game_archive.h). Built from its sources here rather than
# with its own CMake project, which edits zconf.h in the source tree.
set(ZLIB_DIR "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/zlib")
add_library(CondemnedZlib STATIC
    "${ZLIB_DIR}/adler32.c" "${ZLIB_DIR}/crc32.c" "${ZLIB_DIR}/inffast.c" "${ZLIB_DIR}/inflate.c"
    "${ZLIB_DIR}/inftrees.c" "${ZLIB_DIR}/uncompr.c" "${ZLIB_DIR}/zutil.c")
target_include_directories(CondemnedZlib SYSTEM PUBLIC "${ZLIB_DIR}")
target_compile_options(CondemnedZlib PRIVATE -w) # third-party code: its warnings are not ours

add_library(CondemnedKernel STATIC
    kernel/log.cpp
    kernel/guest_memory.cpp
    kernel/imports.cpp
    kernel/kernel_audio.cpp
    kernel/kernel_core.cpp
    kernel/kernel_crypto.cpp
    kernel/kernel_input.cpp
    kernel/kernel_io.cpp
    kernel/kernel_objects.cpp
    kernel/kernel_rtl.cpp
    kernel/kernel_strings.cpp
    kernel/kernel_video.cpp
    kernel/kernel_video_info.cpp
    kernel/kernel_xam_content.cpp
    kernel/kernel_xam_misc.cpp
    kernel/kernel_xam_user.cpp
    kernel/kernel_xma.cpp
    kernel/port_config.cpp
    kernel/game_pause.cpp
    kernel/photo_mode.cpp
    kernel/game_archive.cpp
    audio/xma_codec.cpp
    kernel/runner.cpp
    kernel/vfs.cpp
)
target_include_directories(CondemnedKernel PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/kernel")
target_include_directories(CondemnedKernel PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/audio")
target_link_libraries(CondemnedKernel PUBLIC CondemnedRecomp PRIVATE CondemnedFFmpeg CondemnedZlib)
if(MSVC) # clang-cl
    # ppc_context.h uses AVX intrinsics through simde; match the recomp library's flags.
    target_compile_options(CondemnedKernel PUBLIC /arch:AVX)
else()
    target_compile_options(CondemnedKernel PUBLIC -march=sandybridge)
endif()

add_executable(CondemnedHeadless kernel/headless_main.cpp)
target_link_libraries(CondemnedHeadless PRIVATE CondemnedKernel)

# Windowed runner: SDL3 (submodule runtime/thirdparty/SDL, static) + the D3D12 RHI backend.
if(CONDEMNED_RHI_D3D12)
    set(SDL_SHARED OFF CACHE BOOL "" FORCE)
    set(SDL_STATIC ON CACHE BOOL "" FORCE)
    set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
    set(SDL_TESTS OFF CACHE BOOL "" FORCE)
    set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
    add_subdirectory(thirdparty/SDL EXCLUDE_FROM_ALL)

    # Shader translator: the XenosRecomp fork's recompiler (submodule tools/XenosRecomp,
    # branch condemned), built from its sources as a third-party library (its own warning
    # settings are not ours: -w). Its precompiled header pch.h pulls in fmt and the headers
    # of its other dependencies; only fmt is linked.
    set(XENOS_RECOMP_DIR "${PROJECT_SOURCE_DIR}/tools/XenosRecomp")
    if(NOT TARGET fmt::fmt)
        add_subdirectory("${XENOS_RECOMP_DIR}/thirdparty/fmt" "${CMAKE_BINARY_DIR}/thirdparty/fmt" EXCLUDE_FROM_ALL)
    endif()
    add_library(CondemnedXenosRecomp STATIC
        "${XENOS_RECOMP_DIR}/XenosRecomp/microcode_container.cpp"
        "${XENOS_RECOMP_DIR}/XenosRecomp/shader_recompiler.cpp"
    )
    target_include_directories(CondemnedXenosRecomp SYSTEM PUBLIC
        "${XENOS_RECOMP_DIR}/XenosRecomp"
        "${XENOS_RECOMP_DIR}/thirdparty/dxc-bin/inc"
        "${XENOS_RECOMP_DIR}/thirdparty/smol-v/source"
        "${XENOS_RECOMP_DIR}/thirdparty/xxHash"
        "${XENOS_RECOMP_DIR}/thirdparty/zstd/lib")
    target_link_libraries(CondemnedXenosRecomp PUBLIC fmt::fmt)
    target_compile_definitions(CondemnedXenosRecomp PUBLIC _CRT_SECURE_NO_WARNINGS NOMINMAX)
    target_precompile_headers(CondemnedXenosRecomp PRIVATE "${XENOS_RECOMP_DIR}/XenosRecomp/pch.h")
    target_compile_options(CondemnedXenosRecomp PRIVATE -w)
    if(TARGET fmt)
        target_compile_options(fmt PRIVATE -w)
    endif()

    # Dear ImGui (runtime/thirdparty/imgui, submodule pinned to a release; MIT, see
    # docs/third-party-licenses.md): the core, API-neutral, for the performance overlay; its
    # D3D12 backend is compiled into CondemnedGpuD3D12's helper below. Third-party code: -w.
    set(IMGUI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/imgui")
    add_library(CondemnedImGui STATIC
        "${IMGUI_DIR}/imgui.cpp"
        "${IMGUI_DIR}/imgui_draw.cpp"
        "${IMGUI_DIR}/imgui_tables.cpp"
        "${IMGUI_DIR}/imgui_widgets.cpp"
    )
    target_include_directories(CondemnedImGui SYSTEM PUBLIC "${IMGUI_DIR}")
    target_compile_options(CondemnedImGui PRIVATE -w)
    add_library(CondemnedImGuiD3D12 STATIC "${IMGUI_DIR}/backends/imgui_impl_dx12.cpp")
    target_include_directories(CondemnedImGuiD3D12 SYSTEM PUBLIC "${IMGUI_DIR}/backends")
    target_link_libraries(CondemnedImGuiD3D12 PUBLIC CondemnedImGui PRIVATE d3d12 dxgi)
    target_compile_options(CondemnedImGuiD3D12 PRIVATE -w)

    # Windows display queries both backends use (gpu/display_info.h): the HDR state of the
    # window's display through DXGI's outputs, and the SDR content brightness (DisplayConfig).
    # OS display state, not graphics API calls.
    add_library(CondemnedDisplayInfo STATIC gpu/display_info_win32.cpp)
    target_include_directories(CondemnedDisplayInfo PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/gpu")
    target_link_libraries(CondemnedDisplayInfo PRIVATE dxgi)

    # D3D12 RHI backend: the only target that includes D3D12 headers or links D3D12 (CLAUDE.md
    # §2, RHI boundary); the Vulkan backend is its sibling below.
    add_library(CondemnedGpuD3D12 STATIC
        gpu/d3d12/d3d12_device.cpp
        gpu/d3d12/d3d12_shader_compiler.cpp
        gpu/d3d12/d3d12_upscaler_fsr.cpp
        gpu/d3d12/d3d12_ray_regeneration.cpp
        gpu/d3d12/d3d12_upscaler_xess.cpp
        gpu/d3d12/d3d12_streamline.cpp
        gpu/d3d12/d3d12_antilag.cpp
        gpu/d3d12/d3d12_direct_storage.cpp
    )
    target_include_directories(CondemnedGpuD3D12 PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/gpu")
    # Upscaler SDKs (tools/fetch_sdks.py fetches the pinned files into git-ignored folders;
    # docs/third-party-licenses.md). Each is compiled in only when its files are present.
    set(FSR_SDK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/fidelityfx")
    if(EXISTS "${FSR_SDK_DIR}/upscalers/include/ffx_upscale.h" AND EXISTS "${FSR_SDK_DIR}/signedbin/amd_fidelityfx_loader_dx12.dll")
        set(CONDEMNED_HAS_FSR ON)
        target_compile_definitions(CondemnedGpuD3D12 PRIVATE CONDEMNED_HAS_FSR=1)
        target_include_directories(CondemnedGpuD3D12 SYSTEM PRIVATE "${FSR_SDK_DIR}/api/include" "${FSR_SDK_DIR}/upscalers/include")
        message(STATUS "AMD FSR SDK: found (${FSR_SDK_DIR})")
        # FSR Ray Regeneration (the SDK's denoiser), from the same release.
        if(EXISTS "${FSR_SDK_DIR}/denoisers/include/ffx_denoiser.h" AND EXISTS "${FSR_SDK_DIR}/signedbin/amd_fidelityfx_denoiser_dx12.dll")
            set(CONDEMNED_HAS_FSR_DENOISER ON)
            target_compile_definitions(CondemnedGpuD3D12 PRIVATE CONDEMNED_HAS_FSR_DENOISER=1)
            target_include_directories(CondemnedGpuD3D12 SYSTEM PRIVATE "${FSR_SDK_DIR}/denoisers/include")
            message(STATUS "AMD FSR Ray Regeneration: found")
        else()
            set(CONDEMNED_HAS_FSR_DENOISER OFF)
            message(STATUS "AMD FSR Ray Regeneration: not found, left out (run tools/fetch_sdks.py)")
        endif()
    else()
        set(CONDEMNED_HAS_FSR OFF)
        message(STATUS "AMD FSR SDK: not found, FSR is left out (run tools/fetch_sdks.py)")
    endif()
    set(XESS_SDK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/xess")
    if(EXISTS "${XESS_SDK_DIR}/inc/xess/xess_d3d12.h" AND EXISTS "${XESS_SDK_DIR}/bin/libxess.dll")
        set(CONDEMNED_HAS_XESS ON)
        target_compile_definitions(CondemnedGpuD3D12 PRIVATE CONDEMNED_HAS_XESS=1)
        target_include_directories(CondemnedGpuD3D12 SYSTEM PRIVATE "${XESS_SDK_DIR}/inc")
        message(STATUS "Intel XeSS SDK: found (${XESS_SDK_DIR})")
    else()
        set(CONDEMNED_HAS_XESS OFF)
        message(STATUS "Intel XeSS SDK: not found, XeSS is left out (run tools/fetch_sdks.py)")
    endif()
    # Microsoft DirectStorage 1.4.0: the header, and its two DLLs next to the executable (loaded
    # at run time).
    set(DIRECTSTORAGE_SDK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/directstorage/native")
    if(EXISTS "${DIRECTSTORAGE_SDK_DIR}/include/dstorage.h" AND EXISTS "${DIRECTSTORAGE_SDK_DIR}/bin/x64/dstorage.dll")
        set(CONDEMNED_HAS_DIRECTSTORAGE ON)
        target_compile_definitions(CondemnedGpuD3D12 PRIVATE CONDEMNED_HAS_DIRECTSTORAGE=1)
        target_include_directories(CondemnedGpuD3D12 SYSTEM PRIVATE "${DIRECTSTORAGE_SDK_DIR}/include")
        message(STATUS "Microsoft DirectStorage: found (${DIRECTSTORAGE_SDK_DIR})")
    else()
        set(CONDEMNED_HAS_DIRECTSTORAGE OFF)
        message(STATUS "Microsoft DirectStorage: not found, /mods/ files are read directly (run tools/fetch_sdks.py)")
    endif()
    # AMD Anti-Lag 2 SDK: one header; the driver does the work.
    set(ANTILAG2_SDK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/antilag2")
    if(EXISTS "${ANTILAG2_SDK_DIR}/ffx_antilag2_dx12.h")
        target_compile_definitions(CondemnedGpuD3D12 PRIVATE CONDEMNED_HAS_ANTILAG2=1)
        target_include_directories(CondemnedGpuD3D12 SYSTEM PRIVATE "${ANTILAG2_SDK_DIR}")
        message(STATUS "AMD Anti-Lag 2 SDK: found (${ANTILAG2_SDK_DIR})")
    else()
        message(STATUS "AMD Anti-Lag 2 SDK: not found, Anti-Lag 2 is left out (run tools/fetch_sdks.py)")
    endif()
    set(STREAMLINE_SDK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/streamline")
    set(STREAMLINE_DLLS sl.interposer.dll sl.common.dll sl.dlss.dll nvngx_dlss.dll sl.dlss_d.dll nvngx_dlssd.dll sl.reflex.dll sl.pcl.dll)
    if(EXISTS "${STREAMLINE_SDK_DIR}/include/sl.h" AND EXISTS "${STREAMLINE_SDK_DIR}/bin/x64/sl.interposer.dll")
        set(CONDEMNED_HAS_STREAMLINE ON)
        target_compile_definitions(CondemnedGpuD3D12 PRIVATE CONDEMNED_HAS_STREAMLINE=1)
        target_include_directories(CondemnedGpuD3D12 SYSTEM PRIVATE "${STREAMLINE_SDK_DIR}/include")
        # Streamline's signature check, defined once for both backends (streamline_signature.h).
        add_library(CondemnedStreamlineSignature STATIC gpu/streamline_signature.cpp)
        target_include_directories(CondemnedStreamlineSignature PUBLIC gpu)
        target_include_directories(CondemnedStreamlineSignature SYSTEM PRIVATE "${STREAMLINE_SDK_DIR}/include")
        target_link_libraries(CondemnedStreamlineSignature PRIVATE wintrust crypt32)
        target_link_libraries(CondemnedGpuD3D12 PRIVATE CondemnedStreamlineSignature)
        message(STATUS "NVIDIA Streamline SDK: found (${STREAMLINE_SDK_DIR})")
    else()
        set(CONDEMNED_HAS_STREAMLINE OFF)
        message(STATUS "NVIDIA Streamline SDK: not found, DLSS is left out (run tools/fetch_sdks.py)")
    endif()
    target_include_directories(CondemnedGpuD3D12 SYSTEM PRIVATE "${XENOS_RECOMP_DIR}/thirdparty/dxc-bin/inc"
                                                        "${XENOS_RECOMP_DIR}/thirdparty/xxHash")
    target_link_libraries(CondemnedGpuD3D12 PRIVATE CondemnedKernel CondemnedImGuiD3D12 CondemnedDisplayInfo d3d12 dxgi dxguid)

    # Vulkan RHI backend (Phase 6, docs/phase6-vulkan.md): the only target that will include
    # Vulkan headers. The loader (vulkan-1.dll) comes with the GPU driver and is loaded at run time.
    # Vulkan-Headers, volk and Vulkan Memory Allocator are fetched by tools/fetch_sdks.py into
    # thirdparty/vulkan; without them the backend is only the entry point, which says so.
    set(VULKAN_SDK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/vulkan")
    if(EXISTS "${VULKAN_SDK_DIR}/headers/include/vulkan/vulkan_core.h" AND EXISTS "${VULKAN_SDK_DIR}/volk/volk.h"
       AND EXISTS "${VULKAN_SDK_DIR}/vma/include/vk_mem_alloc.h")
        add_library(CondemnedGpuVulkan STATIC gpu/vulkan/vulkan_device.cpp gpu/vulkan/vulkan_libs.cpp
                                              gpu/vulkan/vulkan_shader_compiler.cpp gpu/vulkan/vulkan_upscaler_fsr.cpp
                                              gpu/vulkan/vulkan_upscaler_xess.cpp gpu/vulkan/vulkan_streamline.cpp)
        target_include_directories(CondemnedGpuVulkan SYSTEM PRIVATE "${VULKAN_SDK_DIR}/headers/include" "${VULKAN_SDK_DIR}/volk"
                                                               "${VULKAN_SDK_DIR}/vma/include"
                                                               "${XENOS_RECOMP_DIR}/thirdparty/dxc-bin/inc"
                                                               "${XENOS_RECOMP_DIR}/thirdparty/xxHash")
        # Dear ImGui's Vulkan backend (the overlay), with its functions from volk.
        add_library(CondemnedImGuiVulkan STATIC "${IMGUI_DIR}/backends/imgui_impl_vulkan.cpp")
        target_include_directories(CondemnedImGuiVulkan SYSTEM PUBLIC "${IMGUI_DIR}/backends" "${VULKAN_SDK_DIR}/headers/include"
                                                                 "${VULKAN_SDK_DIR}/volk")
        target_compile_definitions(CondemnedImGuiVulkan PUBLIC IMGUI_IMPL_VULKAN_USE_VOLK)
        target_link_libraries(CondemnedImGuiVulkan PUBLIC CondemnedImGui)
        target_compile_options(CondemnedImGuiVulkan PRIVATE -w)
        target_link_libraries(CondemnedGpuVulkan PRIVATE CondemnedImGuiVulkan CondemnedDisplayInfo)
        message(STATUS "Vulkan backend: Vulkan-Headers, volk and VMA found")
        # The upscaler SDKs' Vulkan parts (milestone 5), from the same pinned releases as D3D12's.
        if(CONDEMNED_HAS_FSR AND EXISTS "${FSR_SDK_DIR}/api/include/vk/ffx_api_vk.h"
           AND EXISTS "${FSR_SDK_DIR}/signedbin/amd_fidelityfx_loader_vk.dll")
            set(CONDEMNED_HAS_FSR_VK ON)
            target_compile_definitions(CondemnedGpuVulkan PRIVATE CONDEMNED_HAS_FSR_VK=1)
            target_include_directories(CondemnedGpuVulkan SYSTEM PRIVATE "${FSR_SDK_DIR}/api/include" "${FSR_SDK_DIR}/upscalers/include")
            message(STATUS "AMD FSR SDK for Vulkan: found")
        else()
            set(CONDEMNED_HAS_FSR_VK OFF)
            message(STATUS "AMD FSR SDK for Vulkan: not found, left out (run tools/fetch_sdks.py)")
        endif()
        if(CONDEMNED_HAS_XESS AND EXISTS "${XESS_SDK_DIR}/inc/xess/xess_vk.h")
            target_compile_definitions(CondemnedGpuVulkan PRIVATE CONDEMNED_HAS_XESS_VK=1)
            target_include_directories(CondemnedGpuVulkan SYSTEM PRIVATE "${XESS_SDK_DIR}/inc")
            message(STATUS "Intel XeSS SDK for Vulkan: found")
        else()
            message(STATUS "Intel XeSS SDK for Vulkan: not found, left out (run tools/fetch_sdks.py)")
        endif()
        if(CONDEMNED_HAS_STREAMLINE AND EXISTS "${STREAMLINE_SDK_DIR}/include/sl_helpers_vk.h")
            target_compile_definitions(CondemnedGpuVulkan PRIVATE CONDEMNED_HAS_STREAMLINE_VK=1)
            target_include_directories(CondemnedGpuVulkan SYSTEM PRIVATE "${STREAMLINE_SDK_DIR}/include")
            target_link_libraries(CondemnedGpuVulkan PRIVATE CondemnedStreamlineSignature)
            message(STATUS "NVIDIA Streamline SDK for Vulkan: found")
        else()
            message(STATUS "NVIDIA Streamline SDK for Vulkan: not found, DLSS is left out on Vulkan (run tools/fetch_sdks.py)")
        endif()
    else()
        add_library(CondemnedGpuVulkan STATIC gpu/vulkan/vulkan_missing.cpp)
        message(STATUS "Vulkan backend: Vulkan-Headers, volk or VMA not found, left out (run tools/fetch_sdks.py)")
    endif()
    target_include_directories(CondemnedGpuVulkan PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/gpu")
    target_link_libraries(CondemnedGpuVulkan PRIVATE CondemnedKernel)

    # API-neutral renderer: RHI backend selection, command processor, presenter.
    add_library(CondemnedGpu STATIC
        gpu/command_processor.cpp
        gpu/command_processor_draw.cpp
        gpu/material_overrides.cpp
        gpu/perf_overlay.cpp
        gpu/presenter.cpp
        gpu/scene_buffers.cpp
        gpu/rhi.cpp
        gpu/object_motion_shader.cpp
        gpu/xenos_shader.cpp
        gpu/shader_prebuild.cpp
        gpu/worker_pool.cpp
    )
    target_include_directories(CondemnedGpu PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/gpu")
    target_include_directories(CondemnedGpu SYSTEM PRIVATE "${XENOS_RECOMP_DIR}/thirdparty/xxHash")
    target_link_libraries(CondemnedGpu PUBLIC CondemnedKernel CondemnedXenosRecomp SDL3::SDL3-static PRIVATE CondemnedGpuD3D12 CondemnedGpuVulkan CondemnedImGui)

    # Ray tracing / path tracing (Phase 5): uses the renderer only through the RHI and the scene
    # capture interface (gpu/scene_capture.h); the renderer does not depend on it.
    add_library(CondemnedRt STATIC rt/rt_scene.cpp rt/rt_denoiser.cpp)
    target_include_directories(CondemnedRt PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/rt")
    target_link_libraries(CondemnedRt PUBLIC CondemnedGpu)

    # NVIDIA NRD v4.18.0 (runtime/thirdparty/nrd and its build's helpers in nrd-deps, fetched by
    # tools/fetch_sdks.py; docs/third-party-licenses.md): ReBLUR denoises the ray-traced GI
    # (rt/rt_denoiser.cpp). Built here as a static library with its shaders as DXIL and SPIR-V, NRI off,
    # nothing downloaded at build time; without the files the denoiser option reports itself
    # unavailable.
    set(NRD_DIR "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/nrd")
    set(NRD_DEPS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/nrd-deps")
    if(EXISTS "${NRD_DIR}/Include/NRD.h" AND EXISTS "${NRD_DEPS_DIR}/shadermake/CMakeLists.txt" AND EXISTS "${NRD_DEPS_DIR}/mathlib/ml.h")
        # The newest Windows SDK's DXC compiles NRD's shaders (XenosRecomp's, older, otherwise).
        file(GLOB NRD_SDK_DXC "$ENV{ProgramFiles\(x86\)}/Windows Kits/10/bin/10.*/x64/dxc.exe")
        list(SORT NRD_SDK_DXC COMPARE NATURAL)
        list(POP_BACK NRD_SDK_DXC NRD_DXC)
        if(NOT NRD_DXC)
            set(NRD_DXC "${XENOS_RECOMP_DIR}/thirdparty/dxc-bin/bin/x64/dxc.exe")
        endif()
        set(NRD_STATIC_LIBRARY ON CACHE BOOL "" FORCE)
        set(NRD_NRI OFF CACHE BOOL "" FORCE)
        # SPIR-V too, for the Vulkan backend (Phase 6), with XenosRecomp's DXC: the Windows SDK's
        # has no SPIR-V code generator.
        set(NRD_EMBEDS_SPIRV_SHADERS ON CACHE BOOL "" FORCE)
        set(NRD_EMBEDS_DXBC_SHADERS OFF CACHE BOOL "" FORCE)
        set(NRD_SHADERS_PATH "${CMAKE_BINARY_DIR}/nrd/shaders" CACHE STRING "" FORCE)
        set(FETCHCONTENT_SOURCE_DIR_SHADERMAKE "${NRD_DEPS_DIR}/shadermake" CACHE PATH "" FORCE)
        set(FETCHCONTENT_SOURCE_DIR_MATHLIB "${NRD_DEPS_DIR}/mathlib" CACHE PATH "" FORCE)
        set(SHADERMAKE_FIND_DXC OFF CACHE BOOL "" FORCE)
        set(SHADERMAKE_FIND_DXC_VK OFF CACHE BOOL "" FORCE)
        set(SHADERMAKE_FIND_FXC OFF CACHE BOOL "" FORCE)
        set(SHADERMAKE_DXC_PATH "${NRD_DXC}" CACHE FILEPATH "" FORCE)
        set(SHADERMAKE_DXC_VK_PATH "${XENOS_RECOMP_DIR}/thirdparty/dxc-bin/bin/x64/dxc.exe" CACHE FILEPATH "" FORCE)
        add_subdirectory("${NRD_DIR}" "${CMAKE_BINARY_DIR}/nrd" EXCLUDE_FROM_ALL)
        target_compile_options(NRD PRIVATE /arch:AVX) # MathLib's SSE3/SSSE3 paths; the port requires AVX
        # NRD's front-end HLSL (NRD.hlsli with its configuration inlined), for the shaders that
        # pack its inputs and unpack its output.
        file(READ "${NRD_DIR}/Shaders/NRD.hlsli" NRD_HLSLI)
        file(READ "${NRD_DIR}/Shaders/NRDConfig.hlsli" NRD_CONFIG_HLSLI)
        string(REPLACE "#include \"NRDConfig.hlsli\"" "${NRD_CONFIG_HLSLI}" NRD_HLSLI "${NRD_HLSLI}")
        file(WRITE "${CMAKE_BINARY_DIR}/generated/nrd_hlsl.h.tmp"
             "// Generated by runtime/CMakeLists.txt from runtime/thirdparty/nrd/Shaders/NRD.hlsli.
#pragma once
"
             "constexpr char kNrdHlsl[] = R\"NRDHLSL(${NRD_HLSLI})NRDHLSL\";
")
        configure_file("${CMAKE_BINARY_DIR}/generated/nrd_hlsl.h.tmp" "${CMAKE_BINARY_DIR}/generated/nrd_hlsl.h" COPYONLY)
        target_include_directories(CondemnedRt PRIVATE "${CMAKE_BINARY_DIR}/generated")
        target_compile_definitions(CondemnedRt PRIVATE CONDEMNED_HAS_NRD=1)
        target_link_libraries(CondemnedRt PRIVATE NRD)
        message(STATUS "NVIDIA NRD: found (${NRD_DIR}), shaders compiled with ${NRD_DXC}")
    else()
        message(STATUS "NVIDIA NRD: not found (py tools/fetch_sdks.py); the RT denoiser is unavailable")
    endif()

    # Host input (SDL3): gamepads, keyboard and mouse behind Kernel::InputProvider.
    add_library(CondemnedInput STATIC input/bindings.cpp input/host_input.cpp)
    target_include_directories(CondemnedInput PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/input")
    target_link_libraries(CondemnedInput PUBLIC CondemnedKernel PRIVATE SDL3::SDL3-static)

    # Host audio output (spatial audio or XAudio2, Windows) behind Kernel::AudioSink.
    add_library(CondemnedAudio STATIC audio/xaudio2_output.cpp audio/spatial_output.cpp audio/host_audio.cpp
        audio/audio_settings.cpp audio/dynamic_range.cpp)
    target_include_directories(CondemnedAudio PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/audio")
    target_compile_definitions(CondemnedAudio PRIVATE _WIN32_WINNT=0x0A00)
    target_link_libraries(CondemnedAudio PUBLIC CondemnedKernel PRIVATE xaudio2 ole32)

    # Game patches (/patches): PPC_FUNC overrides of recompiled functions. An object library, so
    # every patch is linked and replaces the recompiled function's weak definition.
    add_library(CondemnedPatches OBJECT "${CMAKE_CURRENT_SOURCE_DIR}/../patches/mouse_aim.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/../patches/mods_archive.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/../patches/frame_rate.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/../patches/focus_pause.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/../patches/photo_mode.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/../patches/post_fx.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/../patches/scene_camera.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/../patches/scene_lights.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/../patches/xui_center.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/../patches/xui_menu_input.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/../patches/xui_pc_settings.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/../patches/xui_schema_dump.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/../patches/widescreen.cpp")
    target_link_libraries(CondemnedPatches PRIVATE CondemnedKernel winmm)

    add_executable(Condemned condemned_main.cpp)
    target_link_libraries(Condemned PRIVATE CondemnedGpu CondemnedRt CondemnedInput CondemnedAudio CondemnedPatches)
    # The DirectX Shader Compiler (Microsoft-signed binaries from the XenosRecomp submodule)
    # is loaded at run time from the executable's folder.
    add_custom_command(TARGET Condemned POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${XENOS_RECOMP_DIR}/thirdparty/dxc-bin/bin/x64/dxcompiler.dll"
            "${XENOS_RECOMP_DIR}/thirdparty/dxc-bin/bin/x64/dxil.dll"
            "$<TARGET_FILE_DIR:Condemned>")
    if(CONDEMNED_HAS_DIRECTSTORAGE)
        # Microsoft's DirectStorage DLLs (redistributable), loaded at run time.
        add_custom_command(TARGET Condemned POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "${DIRECTSTORAGE_SDK_DIR}/bin/x64/dstorage.dll"
                "${DIRECTSTORAGE_SDK_DIR}/bin/x64/dstoragecore.dll"
                "$<TARGET_FILE_DIR:Condemned>")
    endif()
    if(CONDEMNED_HAS_FSR)
        # AMD-signed FSR DLLs, loaded at run time from the executable's folder.
        add_custom_command(TARGET Condemned POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "${FSR_SDK_DIR}/signedbin/amd_fidelityfx_loader_dx12.dll"
                "${FSR_SDK_DIR}/signedbin/amd_fidelityfx_upscaler_dx12.dll"
                "$<TARGET_FILE_DIR:Condemned>")
    endif()
    if(CONDEMNED_HAS_FSR_VK)
        add_custom_command(TARGET Condemned POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "${FSR_SDK_DIR}/signedbin/amd_fidelityfx_loader_vk.dll"
                "${FSR_SDK_DIR}/signedbin/amd_fidelityfx_upscaler_vk.dll" "$<TARGET_FILE_DIR:Condemned>")
    endif()
    if(CONDEMNED_HAS_FSR_DENOISER)
        add_custom_command(TARGET Condemned POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "${FSR_SDK_DIR}/signedbin/amd_fidelityfx_denoiser_dx12.dll" "$<TARGET_FILE_DIR:Condemned>")
    endif()
    if(CONDEMNED_HAS_XESS)
        # Intel-signed XeSS DLL, loaded at run time from the executable's folder.
        add_custom_command(TARGET Condemned POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${XESS_SDK_DIR}/bin/libxess.dll" "$<TARGET_FILE_DIR:Condemned>")
    endif()
    if(CONDEMNED_HAS_STREAMLINE)
        # NVIDIA-signed Streamline interposer, plugins and DLSS, loaded from the executable's folder.
        list(TRANSFORM STREAMLINE_DLLS PREPEND "${STREAMLINE_SDK_DIR}/bin/x64/" OUTPUT_VARIABLE STREAMLINE_DLL_PATHS)
        add_custom_command(TARGET Condemned POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${STREAMLINE_DLL_PATHS} "$<TARGET_FILE_DIR:Condemned>")
    endif()

    # Present-pass shaders (SDR and HDR10) compile, to DXIL and SPIR-V; uses the dxcompiler.dll copied above.
    add_executable(PresentShaderTest gpu/present_shader_test.cpp)
    target_link_libraries(PresentShaderTest PRIVATE CondemnedGpuD3D12 CondemnedGpuVulkan CondemnedKernel)
    target_include_directories(PresentShaderTest PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/gpu")
    add_dependencies(PresentShaderTest Condemned)
    add_test(NAME present_shaders COMMAND PresentShaderTest WORKING_DIRECTORY "$<TARGET_FILE_DIR:Condemned>")

    # Material overrides (gpu/material_overrides.h): DDS files, material text, texture identities.
    add_executable(MaterialOverridesTest gpu/material_overrides_test.cpp)
    target_link_libraries(MaterialOverridesTest PRIVATE CondemnedGpu)
    add_test(NAME material_overrides COMMAND MaterialOverridesTest)

    # The PC Settings page in the game's Options (patches/xui_pc_settings.cpp) is a menu scene
    # added to the player's own copy of the menu package: tools/xui_mod.py reads it from
    # source/extracted/Layer0.Arch00 and writes the edited package to the mods folder next to
    # the executable (build output, never committed). Without the game data or Python the
    # game runs with its original Options page.
    find_package(Python3 COMPONENTS Interpreter)
    set(CONDEMNED_LAYER0 "${PROJECT_SOURCE_DIR}/source/extracted/Layer0.Arch00")
    if(Python3_Interpreter_FOUND AND EXISTS "${CONDEMNED_LAYER0}")
        set(CONDEMNED_MENU_PACKAGE "${CMAKE_CURRENT_BINARY_DIR}/mods/global/ui/XUI/assets.xzp")
        add_custom_command(OUTPUT "${CONDEMNED_MENU_PACKAGE}"
            COMMAND Python3::Interpreter -I "${PROJECT_SOURCE_DIR}/tools/xui_mod.py" build
                    "${CONDEMNED_LAYER0}" "${CMAKE_CURRENT_BINARY_DIR}/mods"
            DEPENDS "${PROJECT_SOURCE_DIR}/tools/xui_mod.py" "${PROJECT_SOURCE_DIR}/tools/xui_schema.json" "${CONDEMNED_LAYER0}"
            COMMENT "Adding the PC Settings page to the menu package (mods folder)"
            VERBATIM)
        add_custom_target(CondemnedMenuPackage ALL DEPENDS "${CONDEMNED_MENU_PACKAGE}")
        # The scene reader / writer rebuilds every menu scene and the package byte for byte.
        add_test(NAME xui_roundtrip
            COMMAND Python3::Interpreter -I "${PROJECT_SOURCE_DIR}/tools/xui_mod.py" roundtrip "${CONDEMNED_LAYER0}")
    else()
        message(STATUS "PC Settings page: no Python 3 or no source/extracted/Layer0.Arch00; the menu package is not built")
    endif()
endif()

# Boot tests (Phase 1 definition of done). They run the real title, so they need the local
# game data (source/default_unpacked.xex and source/extracted, never committed); without it
# the runner exits with 77 and ctest reports the tests as skipped.
set(CONDEMNED_XEX "${PROJECT_SOURCE_DIR}/source/default_unpacked.xex")
set(CONDEMNED_GAME_DIR "${PROJECT_SOURCE_DIR}/source/extracted")
set(CONDEMNED_TEST_SAVE_DIR "${CMAKE_CURRENT_BINARY_DIR}/test_save")

# The title reaches its per-frame main loop (0x82179B14) and presents 300 frames.
add_test(NAME boot_reaches_main_loop
    COMMAND CondemnedHeadless "${CONDEMNED_XEX}" --game-dir "${CONDEMNED_GAME_DIR}"
            --save-dir "${CONDEMNED_TEST_SAVE_DIR}" --log "${CMAKE_CURRENT_BINARY_DIR}/test_boot_main_loop.log"
            --timeout 40 --exit-after-swaps 300)
# The front end runs: after the intro movies (segalogo, wblogo, monolithbumper: about 24 s)
# its attract mode opens AttractVideo.wmv (the front-end config's AttractVideoScene, read in
# sub_828EA8D0), about 20 s after the last intro: about 45 s in.
add_test(NAME boot_reaches_front_end
    COMMAND CondemnedHeadless "${CONDEMNED_XEX}" --game-dir "${CONDEMNED_GAME_DIR}"
            --save-dir "${CONDEMNED_TEST_SAVE_DIR}" --log "${CMAKE_CURRENT_BINARY_DIR}/test_boot_front_end.log"
            --timeout 90 --exit-on-open AttractVideo.wmv)
set_tests_properties(boot_reaches_main_loop boot_reaches_front_end PROPERTIES
    SKIP_RETURN_CODE 77
    TIMEOUT 120
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")

if(TARGET Condemned)
    # Windowed runner: SDL3 window + D3D12 device come up and the title's swaps are presented
    # (needs a D3D12 feature level 12.0 GPU and a desktop session).
    add_test(NAME windowed_presents_swaps
        COMMAND Condemned "${CONDEMNED_XEX}" --game-dir "${CONDEMNED_GAME_DIR}"
                --save-dir "${CONDEMNED_TEST_SAVE_DIR}" --log "${CMAKE_CURRENT_BINARY_DIR}/test_windowed.log"
                --timeout 40 --exit-after-swaps 120 --mute --no-pause-unfocused)
    # The title screen renders: the frame presented at VdSwap 1000 (about 34 s in; the
    # "Press START" screen fades in after the intro movies end, about swap 720) is read back
    # and must have at least 5000 distinct colours and 20% lit pixels (about 45000 and 53%
    # when it passes; CheckFrame in condemned_main.cpp).
    add_test(NAME title_screen_renders
        COMMAND Condemned "${CONDEMNED_XEX}" --game-dir "${CONDEMNED_GAME_DIR}"
                --save-dir "${CONDEMNED_TEST_SAVE_DIR}" --log "${CMAKE_CURRENT_BINARY_DIR}/test_title_screen.log"
                --timeout 60 --check-frame 1000 --mute --no-pause-unfocused)
    set_tests_properties(windowed_presents_swaps title_screen_renders PROPERTIES
        SKIP_RETURN_CODE 77
        TIMEOUT 120
        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
endif()

# Dynamic-range presets (audio/dynamic_range.h): portable, no game data needed.
add_executable(DynamicRangeTest audio/dynamic_range_test.cpp audio/dynamic_range.cpp)
add_test(NAME audio_dynamic_range COMMAND DynamicRangeTest)

# Pause on focus loss (kernel/game_pause.h): the title's clocks stand still while paused.
add_executable(GamePauseTest kernel/game_pause_test.cpp kernel/game_pause.cpp kernel/log.cpp)
target_include_directories(GamePauseTest PRIVATE kernel)
add_test(NAME game_pause_clocks COMMAND GamePauseTest)
