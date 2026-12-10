cmake_minimum_required(VERSION 3.25)

project(CondemnedPort LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(WARNING "This project is developed with clang; other compilers are untested.")
endif()

option(CONDEMNED_BUILD_TOOLS "Build XenonRecomp / XenonAnalyse from tools/XenonRecomp" OFF)
# D3D12 is Windows-only; Vulkan is the backend elsewhere (Linux, Steam Deck; Phase 6). The
# Vulkan backend is always built (with its headers fetched by tools/fetch_sdks.py; without them
# only its entry point, which says so).
if(WIN32)
    set(CONDEMNED_D3D12_DEFAULT ON)
else()
    set(CONDEMNED_D3D12_DEFAULT OFF)
endif()
option(CONDEMNED_RHI_D3D12 "Build the D3D12 RHI backend (primary, Windows)" ${CONDEMNED_D3D12_DEFAULT})
if(CONDEMNED_RHI_D3D12 AND NOT WIN32)
    message(FATAL_ERROR "CONDEMNED_RHI_D3D12 needs Windows: configure with -DCONDEMNED_RHI_D3D12=OFF")
endif()
# Host-only: the runtime libraries, the renderer and the unit tests without the recompiled game
# code (recomp/generated is local, translated game code, never committed). On when that code is
# not there; can be forced on to check the path where it is.
option(CONDEMNED_HOST_ONLY "Build without the recompiled game code (runtime libraries and unit tests only)" OFF)

if(CONDEMNED_BUILD_TOOLS)
    add_subdirectory(tools/XenonRecomp)
endif()

enable_testing()

# Recompiled game code (recomp/generated, local only) -> CondemnedRecomp static library
if(NOT CONDEMNED_HOST_ONLY)
    add_subdirectory(recomp)
endif()

# Runtime: kernel shims + headless runner (phase 1). gpu/rt/audio/input come in later phases.
add_subdirectory(runtime)
