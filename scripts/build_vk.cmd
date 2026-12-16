@echo off
REM Vulkan build in its own directory (port\build_vk): the D3D12 build in
REM port\build stays as it is. Needs the LunarG Vulkan SDK (VULKAN_SDK), which
REM also provides glslang for the guest shaders (HLSL -> SPIR-V).
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" -arch=x64 >nul
set "PATH=C:\Program Files\Microsoft Visual Studio\18\Community\VC\Tools\Llvm\x64\bin;C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;%PATH%"
for %%I in ("%~dp0..") do set "ROOT=%%~fI"
set "ROOTF=%ROOT:\=/%"
cd /d "%ROOT%\port"
if not exist build_vk\build.ninja cmake -B build_vk -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl -DPS3RECOMP_DIR=%ROOTF%/ps3recomp "-DPORT_SPU_INPUTS=%ROOTF%/game/EBOOT.elf" -DPS3RECOMP_RSX_VULKAN=ON "-DCMAKE_PREFIX_PATH=%VULKAN_SDK%" "-Dglslang_DIR=%VULKAN_SDK%/Lib/cmake/glslang/glslang" || exit /b 1
cmake -B build_vk "-DCMAKE_PREFIX_PATH=%VULKAN_SDK%" "-Dglslang_DIR=%VULKAN_SDK%/Lib/cmake/glslang/glslang" "-DCMAKE_MAP_IMPORTED_CONFIG_RELEASE=RelWithDebInfo;Release" "-DPORT_EXTENSIONS=%ROOTF%/port/cmake/hs_spu_extra.cmake" || exit /b 1
cmake --build build_vk
