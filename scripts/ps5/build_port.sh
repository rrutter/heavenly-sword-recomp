#!/usr/bin/env bash
# ps5_build.sh [target...]: configure (once) and build the HS port for the PS5
# (prospero toolchain, FreeBSD/Zen 2) in $HOME/hs-ps5/build.
# Logs: $HOME/hs-ps5/{configure,build}.log
set -u
SDK=$HOME/ps5-rpcs3/PS5_RPCS3Title/.deps/native/ps5-payload-sdk
export PS5_PAYLOAD_SDK=$SDK
export PS5_CLANG=clang-20
HS="$(cd "$(dirname "$0")/../.." && pwd)"
B=$HOME/hs-ps5/build
mkdir -p $HOME/hs-ps5
# Frame pointers cost a register in every lifted function (the PS5 target keeps
# them by default). Off since flight 38; HS_PS5_FP=1 keeps them for the stack-
# walking sampler. A change needs RECONF=1 (a full rebuild).
# HS_PS5_RECOMP_OPT=<flags> (e.g. -Os): extra flags for the lifted sources only
# (PORT_RECOMP_OPT); also needs RECONF=1.
if [[ ${HS_PS5_FP:-0} == 1 ]]; then FP=-fno-omit-frame-pointer; else FP=-fomit-frame-pointer; fi
cd $HOME/hs-ps5
if [[ ! -f $B/build.ninja || ${RECONF:-0} == 1 ]]; then
    cmake -S $HS/port -B $B -G Ninja -DCMAKE_MAKE_PROGRAM=/usr/bin/ninja \
        -DCMAKE_TOOLCHAIN_FILE=$SDK/toolchain/prospero.cmake \
        -DCMAKE_BUILD_TYPE=Release -DCMAKE_VERBOSE_MAKEFILE=OFF \
        "-DCMAKE_C_FLAGS=-march=znver2 -mno-avx2 $FP -ffunction-sections" \
        "-DCMAKE_CXX_FLAGS=-march=znver2 -mno-avx2 $FP -ffunction-sections" \
        "-DPORT_RECOMP_OPT=${HS_PS5_RECOMP_OPT:-}" \
        -DPS3RECOMP_DIR=$HS/ps3recomp \
        -DPORT_SPU_INPUTS=$HS/game/EBOOT.elf \
        -DPS3RECOMP_RSX_VULKAN=ON \
        -DPORT_EXTENSIONS=$HS/port/cmake/hs_spu_extra.cmake \
        -DPS3RECOMP_VULKAN_INCLUDE_DIR=$HOME/ps5-rpcs3/PS5_Vulkan/.deps/native/radv-release/include \
        -DPS3RECOMP_NULL_HOST_IO=ON -DPS3RECOMP_VK_DISPLAY=ON -DPS3RECOMP_VK_STATIC_ICD=ON \
        -DPORT_STATIC_LIBRARY=ON -DPS3RECOMP_GLSLANG_ROOT=$HOME/hs-ps5/glslang-install > configure.log 2>&1
    echo "configure rc=$?"
    grep -A6 "CMake Error" configure.log | head -30
fi
/usr/bin/ninja -C $B -k 0 "$@" > build.log 2>&1
echo "build rc=$?  errors: $(grep -c 'error:' build.log)  failed units: $(grep -c '^FAILED' build.log)"
grep "error:" build.log | sed -E "s|.*/HS-clean/||" | cut -c1-170 | sort | uniq -c | sort -rn | head -${SHOW:-40}
grep "^FAILED" build.log | sed -E "s|.*CMakeFiles/||" | head -30
