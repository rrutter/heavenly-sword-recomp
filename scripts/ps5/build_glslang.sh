#!/usr/bin/env bash
# build_glslang.sh linux|ps5 : glslang WITH the HLSL front end (the port's guest
# shaders are HLSL; RPCS3's copy is built with ENABLE_HLSL OFF), static, no
# SPIRV-Tools, installed to $HOME/hs-<target>/glslang-install
# (include/glslang/..., lib/*.a). Source: the RPCS3 fork's 3rdparty checkout.
set -euo pipefail
target=${1:?linux or ps5}
SRC=$HOME/ps5-rpcs3/PS5_RPCS3/3rdparty/glslang/glslang
OUT=$HOME/hs-$target/glslang-build
INST=$HOME/hs-$target/glslang-install
common=(-G Ninja -DCMAKE_MAKE_PROGRAM=/usr/bin/ninja -DCMAKE_BUILD_TYPE=Release
        -DBUILD_SHARED_LIBS=OFF -DENABLE_HLSL=ON -DENABLE_OPT=OFF
        -DENABLE_GLSLANG_BINARIES=OFF -DBUILD_TESTING=OFF -DGLSLANG_TESTS=OFF
        -DENABLE_SPVREMAPPER=OFF -DBUILD_EXTERNAL=OFF -DCMAKE_POSITION_INDEPENDENT_CODE=ON
        -DCMAKE_INSTALL_PREFIX=$INST)
if [[ $target == ps5 ]]; then
    SDK=$HOME/ps5-rpcs3/PS5_RPCS3Title/.deps/native/ps5-payload-sdk
    export PS5_PAYLOAD_SDK=$SDK PS5_CLANG=clang-20
    extra=(-DCMAKE_TOOLCHAIN_FILE=$SDK/toolchain/prospero.cmake
           "-DCMAKE_C_FLAGS=-march=znver2" "-DCMAKE_CXX_FLAGS=-march=znver2")
else
    extra=(-DCMAKE_C_COMPILER=clang-20 -DCMAKE_CXX_COMPILER=clang++-20)
fi
rm -rf "$OUT"
cmake -S "$SRC" -B "$OUT" "${common[@]}" "${extra[@]}" > "$OUT.configure.log" 2>&1 || { tail -30 "$OUT.configure.log"; exit 1; }
/usr/bin/ninja -C "$OUT" install > "$OUT.build.log" 2>&1 || { grep -m20 error "$OUT.build.log"; exit 1; }
echo "glslang ($target) installed:"
ls "$INST/lib"
nm -C "$INST"/lib/libglslang.a 2>/dev/null | grep -c HlslParseContext | sed 's/^/HlslParseContext symbols: /'
