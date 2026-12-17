@echo off
rem Configure + build the LMMS VST3 fork (MSVC x64, Qt 6.8, vcpkg, Ninja).
rem Usage: build_fork.bat [configure-only]
setlocal EnableDelayedExpansion
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvarsall.bat" x64 >nul 2>&1
set "PATH=C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;C:\Program Files\CMake\bin;%PATH%"
cd /d "%~dp0"
cmake -S . -B build -G Ninja ^
  -DCMAKE_TOOLCHAIN_FILE=C:/Users/Akyra/vcpkg/scripts/buildsystems/vcpkg.cmake ^
  -DVCPKG_TARGET_TRIPLET=x64-windows ^
  -DVCPKG_HOST_TRIPLET=x64-windows ^
  -DWANT_QT6=ON ^
  -DCMAKE_BUILD_TYPE=RelWithDebInfo ^
  -DTARGET_UARCH=official ^
  -DCMAKE_PREFIX_PATH=C:/Qt/6.8.3/msvc2022_64 ^
  -DCMAKE_MAKE_PROGRAM="C:/Program Files/Microsoft Visual Studio/2022/Community/Common7/IDE/CommonExtensions/Microsoft/CMake/Ninja/ninja.exe" || exit /b 1
if /i "%~1"=="configure-only" exit /b 0
cmake --build build -j 16 || exit /b 1
rem Refresh the standalone dist\ runtime copy (best-effort).
%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0sync_dist.ps1" || echo sync_dist FAILED - dist may be stale
echo BUILD_OK
endlocal
