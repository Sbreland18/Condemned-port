# FFmpeg (LGPL 2.1+), submodule runtime/thirdparty/FFmpeg pinned to release n9.1.
#
# Only libavutil + libavcodec with the XMA1/XMA2/WMA Pro decoders are built, as Xenia does
# for its XMA decoder. FFmpeg's own build is configure + make; instead, configure was run
# once (configure.cmd here) and its outputs are kept in config/: config.h,
# config_components.h, libavutil/avconfig.h, libavcodec/{codec,parser,bsf}_list.c, plus
# libavutil/ffversion.h. sources.cmake is the object list FFmpeg's Makefiles select for that
# configuration, written by gen_sources.py. Re-run both after moving the submodule.
#
# Linked statically and unmodified, as the LGPL allows; see docs/third-party-licenses.md.

set(FFMPEG_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../FFmpeg")
include("${CMAKE_CURRENT_SOURCE_DIR}/sources.cmake")

list(TRANSFORM FFMPEG_LIBAVUTIL_SOURCES PREPEND "${FFMPEG_DIR}/")
list(TRANSFORM FFMPEG_LIBAVCODEC_SOURCES PREPEND "${FFMPEG_DIR}/")

add_library(CondemnedFFmpeg STATIC ${FFMPEG_LIBAVUTIL_SOURCES} ${FFMPEG_LIBAVCODEC_SOURCES})
# config/ first: it supplies config.h and the generated files FFmpeg's sources include.
target_include_directories(CondemnedFFmpeg BEFORE PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/config"
    "${FFMPEG_DIR}"
    "${FFMPEG_DIR}/compat/stdbit")
target_include_directories(CondemnedFFmpeg SYSTEM INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/config"
    "${FFMPEG_DIR}")
# The CPPFLAGS configure chose (ffbuild/config.mak), plus HAVE_AV_CONFIG_H as FFmpeg's
# Makefiles pass it to every library source.
target_compile_definitions(CondemnedFFmpeg PRIVATE
    HAVE_AV_CONFIG_H _ISOC11_SOURCE _FILE_OFFSET_BITS=64 _LARGEFILE_SOURCE WIN32_LEAN_AND_MEAN
    _USE_MATH_DEFINES _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS PIC)
# Third-party code: built with FFmpeg's own language level and without our warning set.
set_target_properties(CondemnedFFmpeg PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON)
target_compile_options(CondemnedFFmpeg PRIVATE -w /utf-8)
target_link_libraries(CondemnedFFmpeg PUBLIC bcrypt user32 ole32)
