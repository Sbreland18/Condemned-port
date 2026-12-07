# CondemnedRecomp: static library built from XenonRecomp's output in recomp/generated/.
# The generated sources are git-ignored (translated game code). Produce them locally with
# tools/recomp.ps1 before configuring. Flags follow UnleashedRecompLib.

set(CONDEMNED_PPC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/generated")

file(GLOB CONDEMNED_PPC_SOURCES CONFIGURE_DEPENDS "${CONDEMNED_PPC_DIR}/ppc_recomp.*.cpp")

if(NOT CONDEMNED_PPC_SOURCES)
    message(WARNING "recomp/generated is empty: run tools/recomp.ps1 first. Skipping CondemnedRecomp.")
    return()
endif()

list(LENGTH CONDEMNED_PPC_SOURCES CONDEMNED_PPC_COUNT)
message(STATUS "CondemnedRecomp: ${CONDEMNED_PPC_COUNT} generated translation units")

add_library(CondemnedRecomp STATIC
    ${CONDEMNED_PPC_SOURCES}
    "${CONDEMNED_PPC_DIR}/ppc_func_mapping.cpp"
)

# simde is PUBLIC: ppc_context.h includes it, and the runtime includes ppc_context.h.
target_include_directories(CondemnedRecomp PUBLIC
    "${CONDEMNED_PPC_DIR}"
    "${PROJECT_SOURCE_DIR}/tools/XenonRecomp/thirdparty/simde")

target_compile_options(CondemnedRecomp PRIVATE -fno-strict-aliasing)
if(MSVC) # clang-cl
    target_compile_options(CondemnedRecomp PRIVATE /fp:strict /arch:AVX)
else()
    target_compile_options(CondemnedRecomp PRIVATE -ffp-model=strict -march=sandybridge)
endif()

target_precompile_headers(CondemnedRecomp PRIVATE "${CONDEMNED_PPC_DIR}/ppc_recomp_shared.h")
