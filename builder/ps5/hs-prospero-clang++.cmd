@echo off
rem PS5 C++ compiler for the builder on Windows: the payload SDK's Linux prospero-clang++, flag for flag (compile only).
set "SCE_PROSPERO_SDK_DIR=%HS_PS5_SDK%/"
"%HS_PS5_CLANG%\clang++.exe" --start-no-unused-arguments -target x86_64-sie-ps5 -fvisibility-nodllstorageclass=default -isysroot "%HS_PS5_SDK%" -stdlib++-isystem "%HS_PS5_SDK%/target/include/c++/v1" -fno-stack-protector -fno-plt -femulated-tls -fdenormal-fp-math=ieee -frtti -fexceptions --end-no-unused-arguments %* --start-no-unused-arguments --sysroot "%HS_PS5_SDK%" --end-no-unused-arguments
