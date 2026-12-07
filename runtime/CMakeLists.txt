# Runtime (hand-written): kernel shim library, headless boot runner (Phase 1) and the
# windowed runner with the SDL3 window and D3D12 renderer (Phase 2).

if(NOT TARGET CondemnedRecomp)
    message(WARNING "CondemnedRecomp is not available: skipping runtime targets.")
    return()
endif()

add_library(CondemnedKernel STATIC
    kernel/log.cpp
    kernel/guest_memory.cpp
    kernel/imports.cpp
    kernel/kernel_core.cpp
    kernel/kernel_io.cpp
    kernel/kernel_objects.cpp
    kernel/kernel_video.cpp
    kernel/runner.cpp
    kernel/vfs.cpp
)
target_include_directories(CondemnedKernel PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/kernel")
target_link_libraries(CondemnedKernel PUBLIC CondemnedRecomp)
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

    # D3D12 RHI backend: the only target that includes D3D12/DXGI headers or links their
    # libraries (CLAUDE.md §2, RHI boundary). A Vulkan backend would be a sibling target.
    add_library(CondemnedGpuD3D12 STATIC
        gpu/d3d12/d3d12_device.cpp
    )
    target_include_directories(CondemnedGpuD3D12 PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/gpu")
    target_link_libraries(CondemnedGpuD3D12 PRIVATE CondemnedKernel d3d12 dxgi dxguid)

    # API-neutral renderer: RHI backend selection, command processor, presenter.
    add_library(CondemnedGpu STATIC
        gpu/command_processor.cpp
        gpu/presenter.cpp
        gpu/rhi.cpp
    )
    target_include_directories(CondemnedGpu PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/gpu")
    target_link_libraries(CondemnedGpu PUBLIC CondemnedKernel SDL3::SDL3-static PRIVATE CondemnedGpuD3D12)

    add_executable(Condemned condemned_main.cpp)
    target_link_libraries(Condemned PRIVATE CondemnedGpu)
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
# The front end runs: after the intro movies its attract mode opens AttractVideo.wmv (the
# front-end config's AttractVideoScene, read in sub_828EA8D0), about 20 s after the last intro.
add_test(NAME boot_reaches_front_end
    COMMAND CondemnedHeadless "${CONDEMNED_XEX}" --game-dir "${CONDEMNED_GAME_DIR}"
            --save-dir "${CONDEMNED_TEST_SAVE_DIR}" --log "${CMAKE_CURRENT_BINARY_DIR}/test_boot_front_end.log"
            --timeout 60 --exit-on-open AttractVideo.wmv)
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
                --timeout 40 --exit-after-swaps 120)
    set_tests_properties(windowed_presents_swaps PROPERTIES
        SKIP_RETURN_CODE 77
        TIMEOUT 120
        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
endif()
