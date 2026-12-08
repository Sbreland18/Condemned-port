@echo off
rem Debug-only reference decoder for the intro movies (WMV3): FFmpeg's wmv3 decoder with a
rem probe at every P-frame macroblock. Never part of the game build. See README.md here.
rem Needs: VS 2022 Build Tools, LLVM, Git for Windows (bash), Python, Ninja, CMake.
setlocal
set HERE=%~dp0
set ROOT=%HERE%..\..
set OUT=%ROOT%\build\vc1ref
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
set PATH=C:\Program Files\LLVM\bin;%PATH%
if not exist "%OUT%\cfg" mkdir "%OUT%\cfg"
pushd "%OUT%\cfg"
if not exist config.h (
  "C:\Program Files\Git\usr\bin\bash.exe" -c "export PATH=/usr/bin:$PATH; ../../../runtime/thirdparty/FFmpeg/configure --toolchain=msvc --cc=clang-cl --cxx=clang-cl --ld=lld-link --ar=llvm-lib --target-os=win64 --arch=x86_64 --disable-everything --disable-programs --disable-doc --disable-network --disable-autodetect --disable-avdevice --disable-avformat --disable-swscale --disable-swresample --disable-avfilter --disable-x86asm --disable-inline-asm --disable-debug --enable-decoder=wmv3 --enable-static --disable-shared" > configure.log 2>&1 || (echo configure failed, see build\vc1ref\cfg\configure.log & popd & exit /b 1)
)
popd
py -I "%ROOT%\runtime\thirdparty\ffmpeg_build\gen_sources.py" "%ROOT%\runtime\thirdparty\FFmpeg" "%OUT%\cfg" "%OUT%\sources.cmake" || exit /b 1
py -I "%HERE%patch_probe.py" "%ROOT%\runtime\thirdparty\FFmpeg\libavcodec\vc1_block.c" "%OUT%\patched\vc1_block.c" || exit /b 1
cmake -S "%HERE%." -B "%OUT%\bin" -G Ninja -DCMAKE_C_COMPILER=clang-cl -DCMAKE_BUILD_TYPE=RelWithDebInfo -DVC1REF_OUT="%OUT%" || exit /b 1
cmake --build "%OUT%\bin" || exit /b 1
