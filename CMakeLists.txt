cmake_minimum_required(VERSION 3.25)

project(CondemnedPort LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(WARNING "This project is developed with clang; other compilers are untested.")
endif()

option(CONDEMNED_BUILD_TOOLS "Build XenonRecomp / XenonAnalyse from tools/XenonRecomp" OFF)
option(CONDEMNED_RHI_D3D12 "Build the D3D12 RHI backend (primary)" ON)
option(CONDEMNED_RHI_VULKAN "Build the Vulkan RHI backend (optional, later)" OFF)

if(CONDEMNED_BUILD_TOOLS)
    add_subdirectory(tools/XenonRecomp)
endif()

# TODO(phase 1): runtime libraries
# add_subdirectory(runtime)   # kernel, gpu (RHI: D3D12 first), rt, audio, input
# TODO(phase 1): recompiled game code
# add_subdirectory(recomp)    # compiles recomp/generated/*.cpp (local only)
