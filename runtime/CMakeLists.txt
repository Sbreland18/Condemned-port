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
