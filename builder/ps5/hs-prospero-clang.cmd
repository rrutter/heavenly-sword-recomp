@echo off
rem PS5 C compiler for the builder on Windows: the payload SDK's Linux prospero-clang, flag for flag
rem (compile only; the title link is done by the builder). HS_PS5_SDK, HS_PS5_CLANG set by the caller.
set "SCE_PROSPERO_SDK_DIR=%HS_PS5_SDK%"
"%HS_PS5_CLANG%\clang.exe" --start-no-unused-arguments -target x86_64-sie-ps5 -fvisibility-nodllstorageclass=default -isysroot "%HS_PS5_SDK%" -isystem "%HS_PS5_SDK%/target/include" -fno-stack-protector -fno-plt -femulated-tls -fdenormal-fp-math=ieee --end-no-unused-arguments %* --start-no-unused-arguments --sysroot "%HS_PS5_SDK%" --end-no-unused-arguments
