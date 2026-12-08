# Debug-only reference decoder (see README.md). Standalone project, built by build.cmd; the
# game build never includes it.
cmake_minimum_required(VERSION 3.20)
project(vc1ref C)

set(FFMPEG_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../runtime/thirdparty/FFmpeg")
include("${VC1REF_OUT}/sources.cmake")
list(TRANSFORM FFMPEG_LIBAVUTIL_SOURCES PREPEND "${FFMPEG_DIR}/")
list(TRANSFORM FFMPEG_LIBAVCODEC_SOURCES PREPEND "${FFMPEG_DIR}/")
# The probed copy of vc1_block.c replaces the original.
list(FILTER FFMPEG_LIBAVCODEC_SOURCES EXCLUDE REGEX "/libavcodec/vc1_block\\.c$")
list(APPEND FFMPEG_LIBAVCODEC_SOURCES "${VC1REF_OUT}/patched/vc1_block.c")
# libavcodec/file_open.c re-includes libavutil's copy for DLL builds; one executable needs one.
list(FILTER FFMPEG_LIBAVCODEC_SOURCES EXCLUDE REGEX "/libavcodec/file_open\\.c$")

add_executable(vc1ref vc1ref.c ${FFMPEG_LIBAVUTIL_SOURCES} ${FFMPEG_LIBAVCODEC_SOURCES})
# Configure's own outputs (config.h, codec_list.c, ...) come straight from its directory.
target_include_directories(vc1ref BEFORE PRIVATE
    "${VC1REF_OUT}/cfg"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../runtime/thirdparty/ffmpeg_build/config"
    "${FFMPEG_DIR}"
    "${FFMPEG_DIR}/libavcodec"
    "${FFMPEG_DIR}/compat/stdbit")
target_compile_definitions(vc1ref PRIVATE
    HAVE_AV_CONFIG_H _ISOC11_SOURCE _FILE_OFFSET_BITS=64 _LARGEFILE_SOURCE WIN32_LEAN_AND_MEAN
    _USE_MATH_DEFINES _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS PIC)
set_target_properties(vc1ref PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON)
target_compile_options(vc1ref PRIVATE -w /utf-8)
target_link_libraries(vc1ref PRIVATE bcrypt user32 ole32)
