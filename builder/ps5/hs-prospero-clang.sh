#!/bin/sh
# The PS5 C compiler (Linux host): the payload SDK's prospero-clang flags, HS_PS5_SDK / HS_PS5_CLANG from the builder.
export SCE_PROSPERO_SDK_DIR="$HS_PS5_SDK"
exec "$HS_PS5_CLANG/clang" --start-no-unused-arguments -target x86_64-sie-ps5 -fvisibility-nodllstorageclass=default \
  -isysroot "$HS_PS5_SDK" -isystem "$HS_PS5_SDK/target/include" -fno-stack-protector -fno-plt -femulated-tls \
  -fdenormal-fp-math=ieee --end-no-unused-arguments "$@" --start-no-unused-arguments --sysroot "$HS_PS5_SDK" --end-no-unused-arguments
