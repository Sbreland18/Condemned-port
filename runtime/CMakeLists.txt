# Runtime (hand-written). Phase 1: kernel shim library + headless boot runner.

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
