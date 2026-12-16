@echo off
REM Clean-slate build: upstream template + fresh lift, clang-cl + Ninja, no patches.
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" -arch=x64 >nul
set "PATH=C:\Program Files\Microsoft Visual Studio\18\Community\VC\Tools\Llvm\x64\bin;C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;%PATH%"
for %%I in ("%~dp0..") do set "ROOT=%%~fI"
set "ROOTF=%ROOT:\=/%"
cd /d "%ROOT%\port"
if not exist build\build.ninja cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl -DPS3RECOMP_DIR=%ROOTF%/ps3recomp "-DPORT_SPU_INPUTS=%ROOTF%/game/EBOOT.elf" || exit /b 1
REM Hand-extracted SPU images (scripts/lift_pm.py) join the build through this extension.
cmake -B build "-DPORT_EXTENSIONS=%ROOTF%/port/cmake/hs_spu_extra.cmake" >nul || exit /b 1
cmake --build build
