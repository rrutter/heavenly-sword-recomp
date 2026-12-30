# clang-cl takes clang flags as /clang:-x; plain clang (Linux, the PS5 toolchain) as -x.
if(MSVC)
    set(HS_CLANG_FLAG "/clang:")
    set(HS_AVX2_FLAGS /arch:AVX2)
else()
    set(HS_CLANG_FLAG "")
    set(HS_AVX2_FLAGS -mavx2 -mfma)
endif()
# Hand-written fast versions of hot game functions ("kernels"): port/native in the public repo
# (the hs-native repo as a submodule), port/ext in the private tree. Every kernel is checked
# against the lifted code it replaces; the build needs them for now.
if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/../native/hs_bs_kernel.c")
    set(HS_NATIVE_DIR "${CMAKE_CURRENT_LIST_DIR}/../native")
elseif(EXISTS "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_bs_kernel.c")
    set(HS_NATIVE_DIR "${CMAKE_CURRENT_LIST_DIR}/../ext")
else()
    message(FATAL_ERROR "port/native (the hs-native kernels) is missing: run git submodule update --init")
endif()
target_include_directories(${PORT_TARGET} PRIVATE "${HS_NATIVE_DIR}")
# Heavenly Sword: SPU images the ELF auto-discovery cannot find (raw blobs in
# the EBOOT), lifted by scripts/lift_pm.py into port/spu_extra/. Included via
# PORT_EXTENSIONS (scripts/build.cmd passes it).
# Diagnostics kept in the port tree (each is inert unless its env var is set).
target_sources(${PORT_TARGET} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_memdump.cpp")
# Host setup the template's main.cpp lacks: 1 ms timer resolution.
target_sources(${PORT_TARGET} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_timer.cpp")
# Sampling profiler (HS_PROF=<s>); the link map resolves its runtime addresses.
target_sources(${PORT_TARGET} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_prof.cpp")
# Heap census (HS_MALLOC_WATCH=1): who allocates per frame, by thread.
target_sources(${PORT_TARGET} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_malloc_watch.cpp")
# Port defaults (SPU_FAST_FLOAT=1 unless set).
target_sources(${PORT_TARGET} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_defaults.cpp")
# Hooks on lifted PPU functions (scripts/hook_lifted.py): HS_JOBPROF, HS_JOBOBS.
target_sources(${PORT_TARGET} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_hooks.cpp")
target_sources(${PORT_TARGET} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_lua_longjmp.cpp")
# The game's vector memcpy (func_00B37824) with the bulk through the host memcpy (HS_VCOPY=1,
# check mode 2); needs the wrapper: scripts/hook_lifted.py port/recompiled --override 0x00B37824
target_sources(${PORT_TARGET} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_vcopy.cpp")
target_sources(${PORT_TARGET} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_hier.cpp")
target_sources(${PORT_TARGET} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_geo_guard.cpp")
target_sources(${PORT_TARGET} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_replay.cpp")
# Extra PPU-side Havok workers for the SPU collide jobs (HS_HK_HELPERS=1 with HS_HK_MODE=3);
# needs the wrapper: scripts/hook_lifted.py port/recompiled --override 0x009B603C
target_sources(${PORT_TARGET} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_hkhelp.cpp")
target_sources(${PORT_TARGET} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_animsplit.cpp")
# main's later wait for the soldiers' animation (HS_ANIM_LATE, off by default); the trace is called by test builds only
target_sources(${PORT_TARGET} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_anim_late.cpp" "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_late_trace.cpp")
target_sources(${PORT_TARGET} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_cloth_trace.cpp")
# r14-r31 call-preservation probes (scripts/nv_check.py; PPU_NV_CHECK builds).
target_sources(${PORT_TARGET} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_nv_check.cpp")
# Lifted vector code (ps3recomp/runtime/ppu/ppu_vmx.h; docs/perf_backlog.md 12-08): vperm /
# vsldoi / lvsl / lvsr as real shuffles, the vector float ops with the lean special-value
# test, dcbt as a prefetch. The lifted sources must carry the helper calls
# (scripts/vmx_moves.py and scripts/dcbt_prefetch.py convert an older lift).
#   HS_VMX_LEGACY=ON  the switch back: the former byte loops, the former test, no prefetch
#   HS_VMX_VERIFY=ON  a check build: every executed op computed both ways and compared
#                     ([vmx-verify] lines, port/ext/hs_vmx_verify.cpp). Slow; never a flight.
option(HS_VMX_LEGACY "Lifted vector code: the former byte-loop moves and special-value test, no prefetch" OFF)
option(HS_VMX_VERIFY "Lifted vector code: check build, fast forms against the references" OFF)
if(HS_VMX_VERIFY)       # only a check build needs (and compiles) the checker
    target_sources(${PORT_TARGET} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_vmx_verify.cpp")
endif()
if(HS_VMX_LEGACY AND HS_VMX_VERIFY)
    message(FATAL_ERROR "HS_VMX_LEGACY and HS_VMX_VERIFY exclude each other")
endif()
if(HS_VMX_LEGACY)
    target_compile_definitions(${PORT_TARGET} PRIVATE PPU_VMX_LEGACY=1)
    message(STATUS "lifted vector code: LEGACY shapes")
elseif(HS_VMX_VERIFY)
    target_compile_definitions(${PORT_TARGET} PRIVATE PPU_VMX_VERIFY=1)
    message(STATUS "lifted vector code: VERIFY build (slow)")
endif()
# HS_STORES_REPORT=ON: the lifted game code is compiled so that every store asks the table of watched memory, as the PS5
# builds have it through PORT_RECOMP_OPT (port/ext/hs_mm_exp.h, level 5). The software write watch
# (PS3RECOMP_ENG_RANGE_WATCH_SOFT, PS3RECOMP_ENG_TEX_WATCH) starts only in such a program.
# HS_LOADS_FRESH=ON, beside it: that form's short reads always read memory again, so that no wait for another thread can be
# folded by the compiler, and its short writes are always made, so that none can be dropped (HS_MM_LD_FRESH in hs_mm_exp.h).
option(HS_STORES_REPORT "Lifted stores report to the software write watch" OFF)
option(HS_LOADS_FRESH "With HS_STORES_REPORT: lifted loads and stores are never folded, dropped or moved out of a loop" OFF)
if(HS_STORES_REPORT)
    if(MSVC)
        set(_hs_sr "/FI${CMAKE_CURRENT_LIST_DIR}/../ext/hs_mm_exp.h" "/DHS_MM_EXP=5")
    else()
        set(_hs_sr "-include" "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_mm_exp.h" "-DHS_MM_EXP=5")
    endif()
    if(HS_LOADS_FRESH)
        list(APPEND _hs_sr "-DHS_MM_LD_FRESH=1")
    endif()
    if(EXISTS "${RECOMP_DIR}/pn_table.cpp")      # native main (below): its way in, after hs_mm_exp.h
        if(MSVC)
            list(APPEND _hs_sr "/FI${CMAKE_CURRENT_LIST_DIR}/../ext/hs_pn.h")
        else()
            list(APPEND _hs_sr "-include" "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_pn.h")
        endif()
    endif()
    set_property(SOURCE ${RECOMP_SOURCES} APPEND PROPERTY COMPILE_OPTIONS ${_hs_sr})
    message(STATUS "Lifted sources:  stores report to the software write watch")
endif()
# The game's 30/60 Hz frame pacing (HS_FPS_LOG, HS_FPS60).
target_sources(${PORT_TARGET} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_fps.cpp")
target_sources(${PORT_TARGET} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_drops.cpp")   # dropped accesses counted by place
target_sources(${PORT_TARGET} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_voicelog.cpp") # HS_VOICELOG: sound events started or refused
# SPU roles: labels for the job modules in the SDK's logs + the [spu-roles] table
# at startup (docs/spu_roles.md is the bookkeeping list).
target_sources(${PORT_TARGET} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_spu_roles.cpp")
# Native versions of the FMOD mixer's hottest SPU functions (HS_FMOD_NATIVE; hooks:
# scripts/spu_native_hooks.py via HS_SPU_NATIVE_HOOKS in port/CMakeLists.txt).
target_sources(${PORT_TARGET} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_fmod_native.cpp")
target_sources(${PORT_TARGET} PRIVATE "${HS_NATIVE_DIR}/hs_fmod_native_mix.c"
                                       "${HS_NATIVE_DIR}/hs_fmod_native_rs.c"
                                       "${HS_NATIVE_DIR}/hs_fmod_native_dct.c" "${HS_NATIVE_DIR}/hs_fmod_native_dct36.c" "${HS_NATIVE_DIR}/hs_fmod_native_pow.c"
                                       "${HS_NATIVE_DIR}/hs_fmod_native_dot.c"
                                      "${HS_NATIVE_DIR}/hs_fmod_native_mixloops.c"
                                      "${HS_NATIVE_DIR}/hs_fmod_native_copy.c")
set_source_files_properties("${HS_NATIVE_DIR}/hs_fmod_native_mix.c"
                            "${HS_NATIVE_DIR}/hs_fmod_native_rs.c"
                            "${HS_NATIVE_DIR}/hs_fmod_native_dct.c" "${HS_NATIVE_DIR}/hs_fmod_native_dct36.c" "${HS_NATIVE_DIR}/hs_fmod_native_pow.c"
                            "${HS_NATIVE_DIR}/hs_fmod_native_dot.c"
                                      "${HS_NATIVE_DIR}/hs_fmod_native_mixloops.c"
                                      "${HS_NATIVE_DIR}/hs_fmod_native_copy.c" PROPERTIES
    INCLUDE_DIRECTORIES "${PS3RECOMP_DIR}/runtime/spu" COMPILE_OPTIONS "-O2")
# hs_fmod_dct64.inc / hs_fmod_dct36.inc made from the player's own game (scripts/fmod_dct_gen.py, the builder)
if(HS_SPU_EXTRA_DIR AND EXISTS "${HS_SPU_EXTRA_DIR}/hs_fmod_dct64.inc")
    set_source_files_properties("${HS_NATIVE_DIR}/hs_fmod_native_dct.c" "${HS_NATIVE_DIR}/hs_fmod_native_dct36.c" PROPERTIES
        INCLUDE_DIRECTORIES "${PS3RECOMP_DIR}/runtime/spu;${HS_SPU_EXTRA_DIR}")
    message(STATUS "sound mixer: generated dct64 and dct36 from ${HS_SPU_EXTRA_DIR}")
endif()
if(MSVC)
    target_link_options(${PORT_TARGET} PRIVATE "/MAP:${CMAKE_BINARY_DIR}/MyGameRecomp.map")
else()
    target_link_options(${PORT_TARGET} PRIVATE "-Wl,-Map=${CMAKE_BINARY_DIR}/MyGameRecomp.map")
endif()

# HS_SPU_EXTRA_DIR: another copy of port/spu_extra for a side build (e.g. a job-module
# lift with different entries under test), so the builds that share port/spu_extra
# are not touched until the change is proven.
set(HS_SPU_EXTRA_DIR "" CACHE PATH "Directory to take the extra lifted SPU sources from (default: port/spu_extra)")
if(HS_SPU_EXTRA_DIR)
    set(_hs_extra "${HS_SPU_EXTRA_DIR}")
    message(STATUS "HS_SPU_EXTRA_DIR: ${_hs_extra}")
else()
    set(_hs_extra "${CMAKE_CURRENT_LIST_DIR}/../spu_extra")
endif()
# pm_*/        workload-0 job manager (scripts/lift_pm.py)
# jobmods/*/   the 12 SPURS job modules embedded in the EBOOT
#              (ps3recomp/tools/lift_jobmods.py --engine-elf, see scripts/lift_jobmods.sh)
file(GLOB _hs_extra_srcs CONFIGURE_DEPENDS
     "${_hs_extra}/*/spu_recomp.c" "${_hs_extra}/spu_extra_register.c"
     "${_hs_extra}/jobmods/*/spu_recomp.c" "${_hs_extra}/jobmods_register.c")
if(_hs_extra_srcs)
    target_sources(${PORT_TARGET} PRIVATE ${_hs_extra_srcs})
    # Same treatment the template gives its own lifted SPU sources, plus
    # SPU_FAST_FLOAT_ONLY: the native float path alone, no per-op gate
    # (spu_helpers.h). The SPURS workers set FTZ/DAZ when SPU_FAST_FLOAT=1, the
    # port default; -DHS_SPU_FAST_FLOAT_ONLY=OFF builds the gated helpers.
    option(HS_SPU_FAST_FLOAT_ONLY "Lifted SPU code: native floats only" ON)
    # HS_SPU_AVX2: AVX2 for the lifted SPU sources only (the SPU helpers' vector
    # fi/frest/frsqest/cflt/cflt paths need it; the whole-build AVX2 measured slower).
    option(HS_SPU_AVX2 "Lifted SPU code: AVX2 (measured SLOWER: b2bca 1.46 -> 2.39 ms a job)" OFF)
    set(_hs_spu_isa "")
    if(HS_SPU_AVX2)
        set(_hs_spu_isa "${HS_CLANG_FLAG}-mavx2")
    endif()
    # HS_SPU_MARCH=<cpu>: -march for the lifted SPU sources only. Windows (the
    # test PC, Zen 5) defaults to znver5: AVX-512's 32 vector registers for the SPU's 128
    # cut spills -- anim 1028 -> 949 us a job, updateskin 638 -> 582, main-thread
    # job wait 202 -> 183 ms/s (run/jy_*). Needs an AVX-512 CPU (hs_defaults.cpp
    # checks at startup); -DHS_SPU_MARCH= (empty) builds the baseline. The PS5
    # build is not MSVC and keeps its own flags. fp-contract off: no fused
    # multiply-adds the baseline would not make.
    if(MSVC)
        set(_hs_march_default "znver5")
    else()
        set(_hs_march_default "")
    endif()
    set(HS_SPU_MARCH "${_hs_march_default}" CACHE STRING "Lifted SPU code: -march=<cpu> (empty: baseline)")
    if(HS_SPU_MARCH)
        set(_hs_spu_isa "${HS_CLANG_FLAG}-march=${HS_SPU_MARCH};${HS_CLANG_FLAG}-ffp-contract=off")
        if(HS_SPU_MARCH STREQUAL "znver5")
            target_compile_definitions(${PORT_TARGET} PRIVATE HS_SPU_NEEDS_AVX512=1)
        endif()
    endif()
    # updateskin's main as native C (port/ext/hs_updateskin_native.c, HS_SKIN_NATIVE):
    # built with the job modules' own flags (below) so its floats round exactly as
    # theirs, and hooked at main's entry in the lifted module (spu_native_hooks.py is
    # idempotent).
    set(_hs_us_src "${_hs_extra}/jobmods/jobmod_1c523b916040_e1AD0/spu_recomp.c")
    if(EXISTS "${_hs_us_src}")
        find_package(Python3 COMPONENTS Interpreter REQUIRED)
        execute_process(COMMAND "${Python3_EXECUTABLE}" -X utf8 "${CMAKE_CURRENT_LIST_DIR}/../../scripts/spu_native_hooks.py"
                                "${_hs_us_src}" 45F8=hs_native_updateskin
                        RESULT_VARIABLE _usrc OUTPUT_VARIABLE _usout ERROR_VARIABLE _userr)
        if(NOT _usrc EQUAL 0)
            message(FATAL_ERROR "spu_native_hooks.py failed on ${_hs_us_src}:\n${_usout}\n${_userr}")
        endif()
        string(STRIP "${_usout}" _usout)
        message(STATUS "updateskin native hook: ${_usout}")
        set(_hs_us_native "${HS_NATIVE_DIR}/hs_updateskin_native.c")
        target_sources(${PORT_TARGET} PRIVATE "${_hs_us_native}")
        list(APPEND _hs_extra_srcs "${_hs_us_native}")
    endif()
    # The culling job's shadow-cascade setup (0x4088) with exact SPU floats when its ranges
    # are degenerate (port/ext/hs_clip_exact.c, HS_CLIP_EXACT; the Roach shell-rip cutscene:
    # a cascade of zero depth, NaN on the host's floats, the job's own assertion). Hooked at
    # the lifted function's entry; the native tree asks at its call site (--pre).
    set(_hs_ce_src "${_hs_extra}/jobmods/jobmod_aff836ee08f2_e3578/spu_recomp.c")
    if(EXISTS "${_hs_ce_src}")
        find_package(Python3 COMPONENTS Interpreter REQUIRED)
        execute_process(COMMAND "${Python3_EXECUTABLE}" -X utf8 "${CMAKE_CURRENT_LIST_DIR}/../../scripts/spu_native_hooks.py"
                                "${_hs_ce_src}" 4088=hs_clip_casc_hook
                        RESULT_VARIABLE _cerc OUTPUT_VARIABLE _ceout ERROR_VARIABLE _ceerr)
        if(NOT _cerc EQUAL 0)
            message(FATAL_ERROR "spu_native_hooks.py failed on ${_hs_ce_src}:\n${_ceout}\n${_ceerr}")
        endif()
        string(STRIP "${_ceout}" _ceout)
        message(STATUS "clipper exact cascade hook: ${_ceout}")
        set(_hs_ce_native "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_clip_exact.c")
        target_sources(${PORT_TARGET} PRIVATE "${_hs_ce_native}")
        list(APPEND _hs_extra_srcs "${_hs_ce_native}")
    endif()
    # The visibility-culling ("clipper") job's worker as ONE native call tree
    # (scripts/spu_native_tree_jm.py + port/ext/hs_jobnt.c; HS_CLIP_NATIVE=0|1|2 at run
    # time). The tree (nt_tree.c) is generated game code next to the module --
    # scripts/clip_native_gen.sh writes it from a plain lift -- and is built with the job
    # modules' own flags (below), so its floats are theirs. The lifted module needs a hook
    # at the worker's entry: this build compiles a hooked COPY in its own build directory
    # and leaves port/spu_extra alone, because other build trees share that directory.
    option(HS_CLIP_NATIVE_TREES "Visibility-culling job: build the native call tree (HS_CLIP_NATIVE)" OFF)
    set(HS_CLIP_NATIVE_DEFAULT "0" CACHE STRING "HS_CLIP_NATIVE when unset: 0 lifted, 1 native tree, 3 tree with the hand-written kernel")
    set(_hs_clip_dir "${_hs_extra}/jobmods/jobmod_aff836ee08f2_e3578")
    set(_hs_clip_native "")
    if(HS_CLIP_NATIVE_TREES)
        if(NOT EXISTS "${_hs_clip_dir}/nt_tree.c")
            message(FATAL_ERROR "HS_CLIP_NATIVE_TREES: ${_hs_clip_dir}/nt_tree.c is missing -- run scripts/clip_native_gen.sh")
        endif()
        find_package(Python3 COMPONENTS Interpreter REQUIRED)
        set(_hs_clip_gen "${CMAKE_BINARY_DIR}/hs_clip_native")
        file(MAKE_DIRECTORY "${_hs_clip_gen}")
        add_custom_command(OUTPUT "${_hs_clip_gen}/spu_recomp.c" "${_hs_clip_gen}/spu_recomp.h"
            COMMAND "${Python3_EXECUTABLE}" -X utf8 "${CMAKE_CURRENT_LIST_DIR}/../../scripts/spu_jobnt_hooks.py"
                    "${_hs_clip_dir}/spu_recomp.c" --out "${_hs_clip_gen}/spu_recomp.c" 57B8
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_hs_clip_dir}/spu_recomp.h" "${_hs_clip_gen}/spu_recomp.h"
            COMMAND "${CMAKE_COMMAND}" -E touch "${_hs_clip_gen}/spu_recomp.c"
            DEPENDS "${_hs_clip_dir}/spu_recomp.c" "${_hs_clip_dir}/spu_recomp.h"
                    "${CMAKE_CURRENT_LIST_DIR}/../../scripts/spu_jobnt_hooks.py"
            COMMENT "clipper job module: hooked copy for the native call tree" VERBATIM)
        # the copy replaces the module's own file in this build
        set_source_files_properties("${_hs_clip_dir}/spu_recomp.c" PROPERTIES HEADER_FILE_ONLY TRUE)
        set(_hs_clip_native "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_jobnt.c")
        target_sources(${PORT_TARGET} PRIVATE "${_hs_clip_native}" "${_hs_clip_dir}/nt_tree.c" "${_hs_clip_gen}/spu_recomp.c")
        list(APPEND _hs_extra_srcs "${_hs_clip_native}" "${_hs_clip_dir}/nt_tree.c" "${_hs_clip_gen}/spu_recomp.c")
        message(STATUS "clipper native tree: ON (HS_CLIP_NATIVE default ${HS_CLIP_NATIVE_DEFAULT})")
    endif()
    # The face-animation ("blendshape") job the same way (scripts/bs_native_gen.sh,
    # port/ext/hs_jobnt_bs.c; HS_BS_NATIVE=0|1|2 at run time). Roots: the two compute kernels 0x5530 and 0x4D50 (98% of a job, no DMA, so HS_BS_NATIVE=2 can run each twice).
    option(HS_BS_NATIVE_TREES "Face-animation job: build the native call tree (HS_BS_NATIVE)" OFF)
    set(HS_BS_NATIVE_DEFAULT "0" CACHE STRING "HS_BS_NATIVE when unset: 0 lifted, 1 native tree")
    set(_hs_bs_dir "${_hs_extra}/jobmods/jobmod_925bbb868be3_e25B0")
    set(_hs_bs_native "")
    if(HS_BS_NATIVE_TREES)
        if(NOT EXISTS "${_hs_bs_dir}/nt_tree.c")
            message(FATAL_ERROR "HS_BS_NATIVE_TREES: ${_hs_bs_dir}/nt_tree.c is missing -- run scripts/bs_native_gen.sh")
        endif()
        find_package(Python3 COMPONENTS Interpreter REQUIRED)
        set(_hs_bs_gen "${CMAKE_BINARY_DIR}/hs_bs_native")
        file(MAKE_DIRECTORY "${_hs_bs_gen}")
        add_custom_command(OUTPUT "${_hs_bs_gen}/spu_recomp.c" "${_hs_bs_gen}/spu_recomp.h"
            COMMAND "${Python3_EXECUTABLE}" -X utf8 "${CMAKE_CURRENT_LIST_DIR}/../../scripts/spu_jobnt_hooks.py"
                    "${_hs_bs_dir}/spu_recomp.c" --out "${_hs_bs_gen}/spu_recomp.c" --fn hs_jobnt_bs_hook 5530 4D50
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_hs_bs_dir}/spu_recomp.h" "${_hs_bs_gen}/spu_recomp.h"
            COMMAND "${CMAKE_COMMAND}" -E touch "${_hs_bs_gen}/spu_recomp.c"
            DEPENDS "${_hs_bs_dir}/spu_recomp.c" "${_hs_bs_dir}/spu_recomp.h"
                    "${CMAKE_CURRENT_LIST_DIR}/../../scripts/spu_jobnt_hooks.py"
            COMMENT "blendshape job module: hooked copy for the native call tree" VERBATIM)
        set_source_files_properties("${_hs_bs_dir}/spu_recomp.c" PROPERTIES HEADER_FILE_ONLY TRUE)
        set(_hs_bs_native "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_jobnt_bs.c")
        # hs_bs_kernel.c: the hand-written loop of 0x5530; built with the lifted code's own
        # flags (it uses the same float helpers, so the same bits)
        set(_hs_bs_kernel "${HS_NATIVE_DIR}/hs_bs_kernel.c")
        target_sources(${PORT_TARGET} PRIVATE "${_hs_bs_native}" "${_hs_bs_kernel}" "${_hs_bs_dir}/nt_tree.c" "${_hs_bs_gen}/spu_recomp.c")
        list(APPEND _hs_extra_srcs "${_hs_bs_native}" "${_hs_bs_kernel}" "${_hs_bs_dir}/nt_tree.c" "${_hs_bs_gen}/spu_recomp.c")
        message(STATUS "blendshape native tree: ON (HS_BS_NATIVE default ${HS_BS_NATIVE_DEFAULT})")
    endif()
    # The cloth ("flags") job the same way (scripts/flags_native_gen.sh, port/ext/hs_jobnt_flags.c;
    # HS_FLAGS_NATIVE=0|1|2 at run time). Root: the constraint relaxation 0x4138 (75-81% of a job,
    # a leaf with no DMA, so HS_FLAGS_NATIVE=2 can run it twice). hs_flags_kernel.c: its loop by hand.
    option(HS_FLAGS_NATIVE_TREES "Cloth (flags) job: build the native call tree (HS_FLAGS_NATIVE)" OFF)
    set(HS_FLAGS_NATIVE_DEFAULT "0" CACHE STRING "HS_FLAGS_NATIVE when unset: 0 lifted, 1 native tree")
    set(_hs_flags_dir "${_hs_extra}/jobmods/jobmod_56273c8e9287_e17E0")
    set(_hs_flags_native "")
    if(HS_FLAGS_NATIVE_TREES)
        if(NOT EXISTS "${_hs_flags_dir}/nt_tree.c")
            message(FATAL_ERROR "HS_FLAGS_NATIVE_TREES: ${_hs_flags_dir}/nt_tree.c is missing -- run scripts/flags_native_gen.sh")
        endif()
        find_package(Python3 COMPONENTS Interpreter REQUIRED)
        set(_hs_flags_gen "${CMAKE_BINARY_DIR}/hs_flags_native")
        file(MAKE_DIRECTORY "${_hs_flags_gen}")
        add_custom_command(OUTPUT "${_hs_flags_gen}/spu_recomp.c" "${_hs_flags_gen}/spu_recomp.h"
            COMMAND "${Python3_EXECUTABLE}" -X utf8 "${CMAKE_CURRENT_LIST_DIR}/../../scripts/spu_jobnt_hooks.py"
                    "${_hs_flags_dir}/spu_recomp.c" --out "${_hs_flags_gen}/spu_recomp.c" --fn hs_flags_hook 4138
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_hs_flags_dir}/spu_recomp.h" "${_hs_flags_gen}/spu_recomp.h"
            COMMAND "${CMAKE_COMMAND}" -E touch "${_hs_flags_gen}/spu_recomp.c"
            DEPENDS "${_hs_flags_dir}/spu_recomp.c" "${_hs_flags_dir}/spu_recomp.h"
                    "${CMAKE_CURRENT_LIST_DIR}/../../scripts/spu_jobnt_hooks.py"
            COMMENT "flags job module: hooked copy for the native call tree" VERBATIM)
        set_source_files_properties("${_hs_flags_dir}/spu_recomp.c" PROPERTIES HEADER_FILE_ONLY TRUE)
        set(_hs_flags_native "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_jobnt_flags.c")
        set(_hs_flags_kernel "${HS_NATIVE_DIR}/hs_flags_kernel.c")
        # hs_flags_x4.c: the whole solver by hand, one to four flags side by side; its hook wraps the dispatcher's
        set(_hs_flags_x4 "${HS_NATIVE_DIR}/hs_flags_x4.c")
        target_sources(${PORT_TARGET} PRIVATE "${_hs_flags_native}" "${_hs_flags_kernel}" "${_hs_flags_x4}" "${_hs_flags_dir}/nt_tree.c" "${_hs_flags_gen}/spu_recomp.c")
        list(APPEND _hs_extra_srcs "${_hs_flags_native}" "${_hs_flags_kernel}" "${_hs_flags_x4}" "${_hs_flags_dir}/nt_tree.c" "${_hs_flags_gen}/spu_recomp.c")
        message(STATUS "flags native tree: ON (HS_FLAGS_NATIVE default ${HS_FLAGS_NATIVE_DEFAULT})")
    endif()
    # The two heavy army jobs the same way (scripts/army_native_gen.sh, port/ext/hs_jobnt_army2.c and
    # hs_jobnt_army3.c; HS_ARMY2_NATIVE / HS_ARMY3_NATIVE = 0|1|2 at run time). Roots: army2 0x66C8 (the
    # function with the neighbour loop, 83% of a job; one put, its output); army3 0x4038 and 0x8BA8.
    # Lean exits (scripts/spu_lean_exits.py --ab hs_spu_lean, port/ext/hs_lean.c): both bodies of every promoted
    # function of the hot job modules, picked at run time (HS_SPU_LEAN, _AB turns, =2 side-by-side check).
    option(HS_SPU_LEAN_AB "Hot job modules: old and lean exits side by side, run-time switch HS_SPU_LEAN" ON)
    set(_hs_lean_script "${CMAKE_CURRENT_LIST_DIR}/../../scripts/spu_lean_exits.py")
    target_sources(${PORT_TARGET} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_lean.c")
    list(APPEND _hs_extra_srcs "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_lean.c")
    # Insertion masks in a register (port/ext/hs_spu_ctl.h force-included in the modules of HS_SPU_CTL_MODS,
    # run-time switch HS_SPU_CTL in hs_spu_ctl.c; applied to the sources further down, once they are known)
    target_sources(${PORT_TARGET} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_spu_ctl.c")
    list(APPEND _hs_extra_srcs "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_spu_ctl.c")
    set_property(SOURCE "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_spu_ctl.c" APPEND PROPERTY INCLUDE_DIRECTORIES "${CMAKE_CURRENT_LIST_DIR}/../ext")
    # A job program's start-up clear in one go (port/ext/hs_spu_fill.h, scripts/spu_fill_native.py on the lean
    # copies of HS_SPU_FILL_MODS further down; run-time switch HS_SPU_FILL in hs_spu_fill.c)
    target_sources(${PORT_TARGET} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_spu_fill.c")
    list(APPEND _hs_extra_srcs "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_spu_fill.c")
    set_property(SOURCE "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_spu_fill.c" APPEND PROPERTY INCLUDE_DIRECTORIES "${CMAKE_CURRENT_LIST_DIR}/../ext")
    set(HS_SPU_FILL_MODS "f5715cfdd695_e8068;3a8ceb08ce63_e7FD8" CACHE STRING "Lean job modules whose start-up clear loop asks hs_spu_fill16 first: batch render, renderer")
    set(_hs_fill_script "${CMAKE_CURRENT_LIST_DIR}/../../scripts/spu_fill_native.py")
    set(_hs_fill_header "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_spu_fill.h")
    set(HS_SPU_CTL_MODS "flags" CACHE STRING "Job modules whose insertion masks are computed in a register (hs_spu_ctl.h): flags")
    option(HS_ARMY_NATIVE_TREES "Army jobs (army2, army3): build the native call trees" OFF)
    set(HS_ARMY_NATIVE_DEFAULT "0" CACHE STRING "HS_ARMY2_NATIVE / HS_ARMY3_NATIVE when unset: 0 lifted, 1 native tree")
    set(_hs_army_natives "")
    if(HS_ARMY_NATIVE_TREES)
        find_package(Python3 COMPONENTS Interpreter REQUIRED)
        foreach(_a "army2|f1c0f81adb70_e8BD8|66C8" "army3|00ca79eb6add_e6840|4038 8BA8")
            string(REPLACE "|" ";" _al "${_a}")
            list(GET _al 0 _an)
            list(GET _al 1 _am)
            list(GET _al 2 _ar)
            separate_arguments(_ar)
            set(_ad "${_hs_extra}/jobmods/jobmod_${_am}")
            if(NOT EXISTS "${_ad}/nt_tree.c")
                message(FATAL_ERROR "HS_ARMY_NATIVE_TREES: ${_ad}/nt_tree.c is missing -- run scripts/army_native_gen.sh")
            endif()
            set(_ag "${CMAKE_BINARY_DIR}/hs_${_an}_native")
            file(MAKE_DIRECTORY "${_ag}")
            # army2's lifted divide loop 0x7A58 remembered per soldier (run-time switch hs_army2_memo, HS_ARMY2_MEMO),
            # worked out in one step (hs_army2_udiv) or, with its pass's conversions and reciprocal, made cheaper
            # statement by statement (hs_army2_fast, HS_ARMY2_FAST; port/ext/hs_army2_fast.h)
            set(_amemo "")
            if(_an STREQUAL "army2")
                set(_amemo COMMAND "${Python3_EXECUTABLE}" -X utf8 "${CMAKE_CURRENT_LIST_DIR}/../../scripts/spu_lift_memo.py"
                           "${_ag}/spu_recomp.c" --var hs_army2_memo
                           --udiv hs_army2_udiv "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_spu_udiv.h"
                           --fast hs_army2_fast "${HS_NATIVE_DIR}/hs_army2_fast.h" 7A58)
                # and its soldier scan gets the skip-ahead helper at 0x74B8 (hs_army2_skip, HS_ARMY2_SKIP)
                list(APPEND _amemo COMMAND "${Python3_EXECUTABLE}" -X utf8 "${CMAKE_CURRENT_LIST_DIR}/../../scripts/spu_lift_call.py"
                           "${_ag}/spu_recomp.c" 74B8
                           "@${CMAKE_CURRENT_LIST_DIR}/../ext/hs_army2_skip_call.inc")
            endif()
            if(HS_SPU_LEAN_AB)
                list(APPEND _amemo COMMAND "${Python3_EXECUTABLE}" -X utf8 "${_hs_lean_script}" "${_ag}/spu_recomp.c" --ab hs_spu_lean)
            endif()
            add_custom_command(OUTPUT "${_ag}/spu_recomp.c" "${_ag}/spu_recomp.h"
                COMMAND "${Python3_EXECUTABLE}" -X utf8 "${CMAKE_CURRENT_LIST_DIR}/../../scripts/spu_jobnt_hooks.py"
                        "${_ad}/spu_recomp.c" --out "${_ag}/spu_recomp.c" --fn hs_jobnt_${_an}_hook ${_ar}
                ${_amemo}
                COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_ad}/spu_recomp.h" "${_ag}/spu_recomp.h"
                COMMAND "${CMAKE_COMMAND}" -E touch "${_ag}/spu_recomp.c"
                DEPENDS "${_ad}/spu_recomp.c" "${_ad}/spu_recomp.h"
                        "${CMAKE_CURRENT_LIST_DIR}/../../scripts/spu_jobnt_hooks.py"
                        "${CMAKE_CURRENT_LIST_DIR}/../../scripts/spu_lift_memo.py"
                        "${CMAKE_CURRENT_LIST_DIR}/../../scripts/spu_lift_call.py"
                        "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_army2_skip_call.inc"
                        "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_spu_udiv.h"
                        "${HS_NATIVE_DIR}/hs_army2_fast.h"
                        "${_hs_lean_script}"
                COMMENT "${_an} job module: hooked copy for the native call tree" VERBATIM)
            set_source_files_properties("${_ad}/spu_recomp.c" PROPERTIES HEADER_FILE_ONLY TRUE)
            set(_aw "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_jobnt_${_an}.c")
            target_sources(${PORT_TARGET} PRIVATE "${_aw}" "${_ad}/nt_tree.c" "${_ag}/spu_recomp.c")
            list(APPEND _hs_extra_srcs "${_aw}" "${_ad}/nt_tree.c" "${_ag}/spu_recomp.c")
            list(APPEND _hs_army_natives "${_aw}")
        endforeach()
        message(STATUS "army native trees: ON (army2, army3; default ${HS_ARMY_NATIVE_DEFAULT})")
    endif()
    # The soldier animation ("anim") job the same way (scripts/anim_native_gen.sh,
    # port/ext/hs_jobnt_anim.c; HS_ANIM_NATIVE=0|1|2 at run time). Roots: HS_ANIM_ROOTS
    # (hex, as given to anim_native_gen.sh).
    option(HS_ANIM_NATIVE_TREES "Soldier animation job: build the native call tree (HS_ANIM_NATIVE)" OFF)
    set(HS_ANIM_NATIVE_DEFAULT "0" CACHE STRING "HS_ANIM_NATIVE when unset: 0 lifted, 1 native tree")
    set(_hs_anim_dir "${_hs_extra}/jobmods/jobmod_b2bca4270516_e0040")
    set(HS_ANIM_ROOTS "D7E0" CACHE STRING "Anim job: native-tree roots (hex)")
    set(_hs_anim_native "")
    if(HS_ANIM_NATIVE_TREES)
        if(NOT EXISTS "${_hs_anim_dir}/nt_tree.c")
            message(FATAL_ERROR "HS_ANIM_NATIVE_TREES: ${_hs_anim_dir}/nt_tree.c is missing -- run scripts/anim_native_gen.sh")
        endif()
        find_package(Python3 COMPONENTS Interpreter REQUIRED)
        string(REPLACE "\"" "" _hs_anim_roots "${HS_ANIM_ROOTS}")
        string(REPLACE " " ";" _hs_anim_roots "${_hs_anim_roots}")   # "D7E0 10EE8" works too (cmd.exe splits on ';')
        # HS_ANIM_LEAF_KERNELS: the job's leaf functions (blending, quaternions, matrices) as plain C kernels
        # (scripts/anim_leaf_gen.py -> hs_anim_leaf.c; HS_ANIM_LEAF=1 at run time, off by default)
        option(HS_ANIM_LEAF_KERNELS "Anim job: the leaf functions as kernels (HS_ANIM_LEAF)" OFF)
        if(HS_ANIM_LEAF_KERNELS)
            if(NOT EXISTS "${_hs_anim_dir}/hs_anim_leaf.c")
                message(FATAL_ERROR "HS_ANIM_LEAF_KERNELS: ${_hs_anim_dir}/hs_anim_leaf.c is missing -- run scripts/anim_leaf_gen.py")
            endif()
            list(APPEND _hs_anim_roots 4E00 4180 4C40 6CC0 65C0 5F40 60C0)
        endif()
        set(_hs_anim_gen "${CMAKE_BINARY_DIR}/hs_anim_native")
        set(_hs_anim_lean "")
        if(HS_SPU_LEAN_AB)
            set(_hs_anim_lean COMMAND "${Python3_EXECUTABLE}" -X utf8 "${_hs_lean_script}" "${_hs_anim_gen}/spu_recomp.c" --ab hs_spu_lean)
        endif()
        file(MAKE_DIRECTORY "${_hs_anim_gen}")
        add_custom_command(OUTPUT "${_hs_anim_gen}/spu_recomp.c" "${_hs_anim_gen}/spu_recomp.h"
            COMMAND "${Python3_EXECUTABLE}" -X utf8 "${CMAKE_CURRENT_LIST_DIR}/../../scripts/spu_jobnt_hooks.py"
                    "${_hs_anim_dir}/spu_recomp.c" --out "${_hs_anim_gen}/spu_recomp.c" --fn hs_jobnt_anim_hook ${_hs_anim_roots}
            ${_hs_anim_lean}
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_hs_anim_dir}/spu_recomp.h" "${_hs_anim_gen}/spu_recomp.h"
            COMMAND "${CMAKE_COMMAND}" -E touch "${_hs_anim_gen}/spu_recomp.c"
            DEPENDS "${_hs_anim_dir}/spu_recomp.c" "${_hs_anim_dir}/spu_recomp.h"
                    "${CMAKE_CURRENT_LIST_DIR}/../../scripts/spu_jobnt_hooks.py"
                    "${_hs_lean_script}"
            COMMENT "anim job module: hooked copy for the native call tree" VERBATIM)
        set_source_files_properties("${_hs_anim_dir}/spu_recomp.c" PROPERTIES HEADER_FILE_ONLY TRUE)
        set(_hs_anim_native "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_jobnt_anim.c")
        # HS_ANIM_NT_IDLE: tree roots this build keeps but does not run by default (the PS5 runs with
        # HS_ANIM_NATIVE_SKIP=D7E0), moved unchanged into a file of their own, so that HS_NO_SLP can name it:
        # D7E0 took the PS5's clang 2,814 of the 2,815 s of the tree's file.
        set(HS_ANIM_NT_IDLE "" CACHE STRING "Anim job: native-tree roots in a file of their own (hex)")
        set(_hs_anim_nt "${_hs_anim_dir}/nt_tree.c")
        if(HS_ANIM_NT_IDLE)
            string(REPLACE " " ";" _hs_anim_idle "${HS_ANIM_NT_IDLE}")
            set(_hs_anim_nt "${CMAKE_BINARY_DIR}/hs_anim_nt/nt_tree.c" "${CMAKE_BINARY_DIR}/hs_anim_nt/nt_idle.c")
            execute_process(COMMAND "${Python3_EXECUTABLE}" -X utf8 "${CMAKE_CURRENT_LIST_DIR}/../../scripts/hs_nt_take.py" "${_hs_anim_dir}/nt_tree.c" ${_hs_anim_nt} ${_hs_anim_idle}
                            RESULT_VARIABLE _airc OUTPUT_VARIABLE _aiout ERROR_VARIABLE _aierr)
            if(NOT _airc EQUAL 0)
                message(FATAL_ERROR "hs_nt_take.py failed: ${_aiout} ${_aierr}")
            endif()
            string(STRIP "${_aiout}" _aiout)
            message(STATUS "anim native tree: ${_aiout}")
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_hs_anim_dir}/nt_tree.c")
        endif()
        # HS_ANIM_PLACE_COPIES=n: n more copies of root 10EE8, each in a file of its own and 16 bytes further into its
        # 64-byte line than the one before, for the measurement HS_ANIM_PLACE=1 (port/ext/hs_anim_place.h).
        set(HS_ANIM_PLACE_COPIES "0" CACHE STRING "Anim job: further copies of root 10EE8 for HS_ANIM_PLACE")
        if(HS_ANIM_PLACE_COPIES GREATER 0)
            set(_hs_pl "${CMAKE_BINARY_DIR}/hs_anim_nt")
            execute_process(COMMAND "${Python3_EXECUTABLE}" -X utf8 "${CMAKE_CURRENT_LIST_DIR}/../../scripts/hs_nt_take.py" "${_hs_anim_dir}/nt_tree.c" "${_hs_pl}/unused_rest.c" "${_hs_pl}/root_10ee8.inc" 10EE8
                            RESULT_VARIABLE _airc OUTPUT_VARIABLE _aiout ERROR_VARIABLE _aierr)
            if(NOT _airc EQUAL 0)
                message(FATAL_ERROR "hs_nt_take.py failed: ${_aiout} ${_aierr}")
            endif()
            set(_hs_pl_list "")
            foreach(_k RANGE 1 ${HS_ANIM_PLACE_COPIES})
                file(CONFIGURE OUTPUT "${_hs_pl}/place_${_k}.c" CONTENT "/* generated: copy ${_k} of root 10EE8 (HS_ANIM_PLACE_COPIES) */
#if defined(__ELF__)
__asm__(\".pushsection .text.hs_anim_pad${_k},\\\"axR\\\",@progbits\\n.p2align 4\\n.skip 16, 0xCC\\n.popsection\");
#endif
#define nt_b2bca427_10EE8 nt_b2bca427_10EE8_P${_k}
#include \"root_10ee8.inc\"
")
                list(APPEND _hs_anim_nt "${_hs_pl}/place_${_k}.c")
                string(APPEND _hs_pl_list " X(${_k})")
            endforeach()
            file(CONFIGURE OUTPUT "${_hs_pl}/hs_anim_place_list.h" CONTENT "#define HS_ANIM_PLACE_LIST(X)${_hs_pl_list}\n")
            message(STATUS "anim native tree: ${HS_ANIM_PLACE_COPIES} more copies of 10EE8 (HS_ANIM_PLACE)")
        endif()
        if(HS_ANIM_LEAF_KERNELS)   # with the trees: every float setting of the job below reaches it through this list
            list(APPEND _hs_anim_nt "${_hs_anim_dir}/hs_anim_leaf.c")
            message(STATUS "anim leaf kernels: ON (HS_ANIM_LEAF, off at run time by default)")
        endif()
        target_sources(${PORT_TARGET} PRIVATE "${_hs_anim_native}" ${_hs_anim_nt} "${_hs_anim_gen}/spu_recomp.c")
        list(APPEND _hs_extra_srcs "${_hs_anim_native}" ${_hs_anim_nt} "${_hs_anim_gen}/spu_recomp.c")
        # the keyframe kernel + key cache of root 0x10EE8 (scripts/anim_kernel_gen.py), when generated
        if(EXISTS "${_hs_anim_dir}/hs_anim_k10ee8.c")
            target_sources(${PORT_TARGET} PRIVATE "${_hs_anim_dir}/hs_anim_k10ee8.c")
            list(APPEND _hs_extra_srcs "${_hs_anim_dir}/hs_anim_k10ee8.c")
            message(STATUS "anim keyframe kernel: ON")
        endif()
        # the hand-written key search of 0x6940 (port/ext/hs_anim_ksearch.c), when the tree calls it;
        # built with the lifted code's own flags (same float helpers, same bits)
        file(STRINGS "${_hs_anim_dir}/nt_tree.c" _hs_anim_ks REGEX "hs_anim_k6940" LIMIT_COUNT 1)
        if(_hs_anim_ks)
            set(_hs_anim_ksearch "${HS_NATIVE_DIR}/hs_anim_ksearch.c")
            target_sources(${PORT_TARGET} PRIVATE "${_hs_anim_ksearch}")
            list(APPEND _hs_extra_srcs "${_hs_anim_ksearch}")
            message(STATUS "anim key search kernel: ON")
        endif()
        message(STATUS "anim native tree: ON (roots ${HS_ANIM_ROOTS}) (HS_ANIM_NATIVE default ${HS_ANIM_NATIVE_DEFAULT})")
    endif()
    # The batch render job the same way (scripts/bren_native_gen.sh, port/ext/hs_jobnt_bren.c;
    # HS_BREN_NATIVE = 0|1|2 at run time). Root 0xA8E0, the job's worker. The hooked copy also gets what the
    # module's plain copy gets further down: lean exits and the start-up clear in one go.
    option(HS_BREN_NATIVE_TREES "Batch render job: build the native call tree (HS_BREN_NATIVE)" OFF)
    set(HS_BREN_NATIVE_DEFAULT "0" CACHE STRING "HS_BREN_NATIVE when unset: 0 lifted, 1 native tree")
    set(HS_BREN_ROOTS "A8E0" CACHE STRING "Batch render job: native-tree roots (hex)")
    set(_hs_bren_native "")
    set(_hs_bren_mod "f5715cfdd695_e8068")
    if(HS_BREN_NATIVE_TREES)
        find_package(Python3 COMPONENTS Interpreter REQUIRED)
        set(_bd "${_hs_extra}/jobmods/jobmod_${_hs_bren_mod}")
        if(NOT EXISTS "${_bd}/nt_tree.c")
            message(FATAL_ERROR "HS_BREN_NATIVE_TREES: ${_bd}/nt_tree.c is missing -- run scripts/bren_native_gen.sh")
        endif()
        string(REPLACE "\"" "" _hs_bren_roots "${HS_BREN_ROOTS}")
        string(REPLACE " " ";" _hs_bren_roots "${_hs_bren_roots}")
        set(_bg "${CMAKE_BINARY_DIR}/hs_bren_native")
        file(MAKE_DIRECTORY "${_bg}")
        set(_bextra "")
        set(_bdep "")
        if(HS_SPU_LEAN_AB)
            list(APPEND _bextra COMMAND "${Python3_EXECUTABLE}" -X utf8 "${_hs_lean_script}" "${_bg}/spu_recomp.c" --ab hs_spu_lean)
            list(APPEND _bdep "${_hs_lean_script}")
            if("${_hs_bren_mod}" IN_LIST HS_SPU_FILL_MODS)
                list(APPEND _bextra COMMAND "${Python3_EXECUTABLE}" -X utf8 "${_hs_fill_script}" "${_bg}/spu_recomp.c" --header "${_hs_fill_header}")
                list(APPEND _bdep "${_hs_fill_script}" "${_hs_fill_header}")
            endif()
        endif()
        add_custom_command(OUTPUT "${_bg}/spu_recomp.c" "${_bg}/spu_recomp.h"
            COMMAND "${Python3_EXECUTABLE}" -X utf8 "${CMAKE_CURRENT_LIST_DIR}/../../scripts/spu_jobnt_hooks.py"
                    "${_bd}/spu_recomp.c" --out "${_bg}/spu_recomp.c" --fn hs_jobnt_bren_hook ${_hs_bren_roots}
            ${_bextra}
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_bd}/spu_recomp.h" "${_bg}/spu_recomp.h"
            COMMAND "${CMAKE_COMMAND}" -E touch "${_bg}/spu_recomp.c"
            DEPENDS "${_bd}/spu_recomp.c" "${_bd}/spu_recomp.h"
                    "${CMAKE_CURRENT_LIST_DIR}/../../scripts/spu_jobnt_hooks.py" ${_bdep}
            COMMENT "batch render job module: hooked copy for the native call tree" VERBATIM)
        set_source_files_properties("${_bd}/spu_recomp.c" PROPERTIES HEADER_FILE_ONLY TRUE)
        set(_hs_bren_native "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_jobnt_bren.c")
        target_sources(${PORT_TARGET} PRIVATE "${_hs_bren_native}" "${_bd}/nt_tree.c" "${_bg}/spu_recomp.c")
        list(APPEND _hs_extra_srcs "${_hs_bren_native}" "${_bd}/nt_tree.c" "${_bg}/spu_recomp.c")
        message(STATUS "batch render native tree: ON (roots ${HS_BREN_ROOTS}) (HS_BREN_NATIVE default ${HS_BREN_NATIVE_DEFAULT})")
    endif()
    # The renderer job the same way (scripts/rend_native_gen.sh, port/ext/hs_jobnt_rend.c;
    # HS_REND_NATIVE = 0|1|2 at run time). Root 0xA968, the job's worker. The hooked copy also gets what the
    # module's plain copy gets further down: lean exits and the start-up clear in one go.
    option(HS_REND_NATIVE_TREES "Renderer job: build the native call tree (HS_REND_NATIVE)" OFF)
    set(HS_REND_NATIVE_DEFAULT "0" CACHE STRING "HS_REND_NATIVE when unset: 0 lifted, 1 native tree")
    set(HS_REND_ROOTS "A968" CACHE STRING "Renderer job: native-tree roots (hex)")
    set(_hs_rend_native "")
    set(_hs_rend_mod "3a8ceb08ce63_e7FD8")
    if(HS_REND_NATIVE_TREES)
        find_package(Python3 COMPONENTS Interpreter REQUIRED)
        set(_rd "${_hs_extra}/jobmods/jobmod_${_hs_rend_mod}")
        if(NOT EXISTS "${_rd}/nt_tree.c")
            message(FATAL_ERROR "HS_REND_NATIVE_TREES: ${_rd}/nt_tree.c is missing -- run scripts/rend_native_gen.sh")
        endif()
        string(REPLACE "\"" "" _hs_rend_roots "${HS_REND_ROOTS}")
        string(REPLACE " " ";" _hs_rend_roots "${_hs_rend_roots}")
        set(_rg "${CMAKE_BINARY_DIR}/hs_rend_native")
        file(MAKE_DIRECTORY "${_rg}")
        set(_rextra "")
        set(_rdep "")
        if(HS_SPU_LEAN_AB)
            list(APPEND _rextra COMMAND "${Python3_EXECUTABLE}" -X utf8 "${_hs_lean_script}" "${_rg}/spu_recomp.c" --ab hs_spu_lean)
            list(APPEND _rdep "${_hs_lean_script}")
            if("${_hs_rend_mod}" IN_LIST HS_SPU_FILL_MODS)
                list(APPEND _rextra COMMAND "${Python3_EXECUTABLE}" -X utf8 "${_hs_fill_script}" "${_rg}/spu_recomp.c" --header "${_hs_fill_header}")
                list(APPEND _rdep "${_hs_fill_script}" "${_hs_fill_header}")
            endif()
        endif()
        add_custom_command(OUTPUT "${_rg}/spu_recomp.c" "${_rg}/spu_recomp.h"
            COMMAND "${Python3_EXECUTABLE}" -X utf8 "${CMAKE_CURRENT_LIST_DIR}/../../scripts/spu_jobnt_hooks.py"
                    "${_rd}/spu_recomp.c" --out "${_rg}/spu_recomp.c" --fn hs_jobnt_rend_hook ${_hs_rend_roots}
            ${_rextra}
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_rd}/spu_recomp.h" "${_rg}/spu_recomp.h"
            COMMAND "${CMAKE_COMMAND}" -E touch "${_rg}/spu_recomp.c"
            DEPENDS "${_rd}/spu_recomp.c" "${_rd}/spu_recomp.h"
                    "${CMAKE_CURRENT_LIST_DIR}/../../scripts/spu_jobnt_hooks.py" ${_rdep}
            COMMENT "renderer job module: hooked copy for the native call tree" VERBATIM)
        set_source_files_properties("${_rd}/spu_recomp.c" PROPERTIES HEADER_FILE_ONLY TRUE)
        set(_hs_rend_native "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_jobnt_rend.c")
        target_sources(${PORT_TARGET} PRIVATE "${_hs_rend_native}" "${_rd}/nt_tree.c" "${_rg}/spu_recomp.c")
        list(APPEND _hs_extra_srcs "${_hs_rend_native}" "${_rd}/nt_tree.c" "${_rg}/spu_recomp.c")
        message(STATUS "renderer native tree: ON (roots ${HS_REND_ROOTS}) (HS_REND_NATIVE default ${HS_REND_NATIVE_DEFAULT})")
    endif()
    if(HS_SPU_LEAN_AB)
        find_package(Python3 COMPONENTS Interpreter REQUIRED)
        # the job modules without a hooked copy: batch renderer (unless its tree is built), renderer, army, hair
        set(_hs_lean_plain f5715cfdd695_e8068 3a8ceb08ce63_e7FD8 7e05bf1b10ed_eEA78 ff97d32a8bf5_e48E0)
        if(HS_BREN_NATIVE_TREES)
            list(REMOVE_ITEM _hs_lean_plain "${_hs_bren_mod}")
        endif()
        if(HS_REND_NATIVE_TREES)
            list(REMOVE_ITEM _hs_lean_plain "${_hs_rend_mod}")
        endif()
        foreach(_lm IN LISTS _hs_lean_plain)
            set(_ls "${_hs_extra}/jobmods/jobmod_${_lm}")
            set(_ld "${CMAKE_BINARY_DIR}/hs_lean/jobmod_${_lm}")
            if(EXISTS "${_ls}/spu_recomp.c")
                file(MAKE_DIRECTORY "${_ld}")
                set(_lfill)
                set(_lfilldep)
                if("${_lm}" IN_LIST HS_SPU_FILL_MODS)
                    set(_lfill COMMAND "${Python3_EXECUTABLE}" -X utf8 "${_hs_fill_script}" "${_ld}/spu_recomp.c" --header "${_hs_fill_header}")
                    set(_lfilldep "${_hs_fill_script}" "${_hs_fill_header}")
                endif()
                add_custom_command(OUTPUT "${_ld}/spu_recomp.c" "${_ld}/spu_recomp.h"
                    COMMAND "${Python3_EXECUTABLE}" -X utf8 "${_hs_lean_script}" "${_ls}/spu_recomp.c" --out "${_ld}/spu_recomp.c" --ab hs_spu_lean
                    ${_lfill}
                    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_ls}/spu_recomp.h" "${_ld}/spu_recomp.h"
                    COMMAND "${CMAKE_COMMAND}" -E touch "${_ld}/spu_recomp.c"
                    DEPENDS "${_ls}/spu_recomp.c" "${_ls}/spu_recomp.h" "${_hs_lean_script}" ${_lfilldep}
                    COMMENT "job module ${_lm}: old and lean exits side by side" VERBATIM)
                set_source_files_properties("${_ls}/spu_recomp.c" PROPERTIES HEADER_FILE_ONLY TRUE)
                target_sources(${PORT_TARGET} PRIVATE "${_ld}/spu_recomp.c")
                list(APPEND _hs_extra_srcs "${_ld}/spu_recomp.c")
            endif()
        endforeach()
        message(STATUS "lean exits: old and lean bodies side by side in army2, anim, batch renderer, renderer, army, hair (HS_SPU_LEAN)")
    endif()
    set(_hs_extra_defs SPU_USE_DISPATCH_MT)
    if(HS_SPU_FAST_FLOAT_ONLY)
        list(APPEND _hs_extra_defs SPU_FAST_FLOAT_ONLY)
    endif()
    set_source_files_properties(${_hs_extra_srcs} PROPERTIES
        INCLUDE_DIRECTORIES "${PS3RECOMP_DIR}/runtime/spu"
        COMPILE_DEFINITIONS "${_hs_extra_defs}"
        COMPILE_OPTIONS "-O2;${_hs_spu_isa}")
    if(_hs_anim_native AND (HS_ANIM_NT_IDLE OR HS_ANIM_PLACE_COPIES GREATER 0))   # the split tree sits in the build folder: the lift's header is not beside it
        set_property(SOURCE ${_hs_anim_nt} APPEND PROPERTY INCLUDE_DIRECTORIES "${_hs_anim_dir}")
    endif()
    if(_hs_anim_native AND HS_ANIM_PLACE_COPIES GREATER 0)
        set_property(SOURCE "${_hs_anim_native}" APPEND PROPERTY INCLUDE_DIRECTORIES "${CMAKE_BINARY_DIR}/hs_anim_nt")   # hs_anim_place_list.h
    endif()
    if(_hs_clip_native)
        # The tree a second time with exact SPU floats (no SPU_FAST_FLOAT_ONLY): what a job
        # with degenerate shadow cascades runs on (port/ext/hs_clip_exact.c, hs_jobnt.c).
        set(_hs_clip_xtree "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_clip_tree_exact.c")
        target_sources(${PORT_TARGET} PRIVATE "${_hs_clip_xtree}")
        set_source_files_properties("${_hs_clip_xtree}" PROPERTIES
            INCLUDE_DIRECTORIES "${PS3RECOMP_DIR}/runtime/spu;${_hs_clip_dir};${CMAKE_CURRENT_LIST_DIR}/../ext"
            COMPILE_DEFINITIONS "SPU_USE_DISPATCH_MT"
            COMPILE_OPTIONS "-O2;${_hs_spu_isa}"
            OBJECT_DEPENDS "${_hs_clip_dir}/nt_tree.c")
        set_property(SOURCE "${_hs_clip_native}" APPEND PROPERTY COMPILE_DEFINITIONS "HS_JOBNT_DEFAULT=${HS_CLIP_NATIVE_DEFAULT}")
        # the tree's hand-written kernel (port/ext/hs_clip_kernel.h, HS_CLIP_NATIVE=3|4)
        set_property(SOURCE "${_hs_clip_dir}/nt_tree.c" APPEND PROPERTY INCLUDE_DIRECTORIES "${CMAKE_CURRENT_LIST_DIR}/../ext")
    endif()
    # HS_CLIP_FI_FINITE: the reciprocal estimate of zero stays a large number in the culling job, as on the SPU
    # (port/ext/hs_clip_ffix.h; run time HS_CLIP_FI_FINITE=0 or _AB=n). Lifted job and fast tree, not the exact twin.
    option(HS_CLIP_FI_FINITE "Visibility-culling job: 1/0 stays a large number, as on the SPU" ON)
    if(HS_CLIP_FI_FINITE AND NOT HS_CLIP_FLOATS_EXACT)
        set(_lf "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_clip_ffix.h")
        if(HS_CLANG_FLAG)
            set(_lfopt "/FI${_lf}")
        else()
            set(_lfopt "--include=${_lf}")
        endif()
        foreach(_f "${_hs_clip_dir}/spu_recomp.c" "${_hs_clip_dir}/nt_tree.c" "${CMAKE_BINARY_DIR}/hs_clip_native/spu_recomp.c"
                   "${CMAKE_BINARY_DIR}/hs_lean/jobmod_aff836ee08f2_e3578/spu_recomp.c")
            set_property(SOURCE "${_f}" APPEND PROPERTY COMPILE_OPTIONS "${_lfopt}")
            set_property(SOURCE "${_f}" APPEND PROPERTY OBJECT_DEPENDS "${_lf}")
        endforeach()
        message(STATUS "culling job: the reciprocal estimate of zero stays a large number (HS_CLIP_FI_FINITE)")
    endif()
    # HS_CLIP_FLOATS_EXACT (a reference build for tests, never flown): the culling job's
    # lifted code and tree without SPU_FAST_FLOAT_ONLY, so with SPU_FAST_FLOAT=0 (the
    # default) every float operation of the job is the exact SPU one. What the fast build
    # with HS_CLIP_EXACT is compared against (run/scratch/roach-replay.ps1).
    option(HS_CLIP_FLOATS_EXACT "Visibility-culling job: exact SPU floats throughout (reference build)" OFF)
    if(HS_CLIP_FLOATS_EXACT)
        foreach(_f "${_hs_clip_dir}/spu_recomp.c" "${_hs_clip_dir}/nt_tree.c" "${CMAKE_BINARY_DIR}/hs_clip_native/spu_recomp.c")
            set_property(SOURCE "${_f}" PROPERTY COMPILE_DEFINITIONS SPU_USE_DISPATCH_MT)
        endforeach()
        message(STATUS "clipper job: exact SPU floats throughout (reference build)")
    endif()
    # HS_ANIM_FLOATS_EXACT (a reference build for tests, never flown): the soldier animation job's
    # lifted code, tree and kernels without SPU_FAST_FLOAT_ONLY, so with SPU_FAST_FLOAT=0 (the
    # default) every float operation of the job is the exact SPU one. For the question "what
    # would the PS3 compute here" (the not-a-number track of 2026-12-11).
    option(HS_ANIM_FLOATS_EXACT "Soldier animation job: exact SPU floats throughout (reference build)" OFF)
    if(HS_ANIM_FLOATS_EXACT AND _hs_anim_native)
        foreach(_f "${_hs_anim_dir}/spu_recomp.c" ${_hs_anim_nt} "${_hs_anim_gen}/spu_recomp.c"
                   "${_hs_anim_dir}/hs_anim_k10ee8.c" "${_hs_anim_ksearch}")
            if(_f)
                set_property(SOURCE "${_f}" PROPERTY COMPILE_DEFINITIONS SPU_USE_DISPATCH_MT)
            endif()
        endforeach()
        message(STATUS "anim job: exact SPU floats throughout (reference build)")
    endif()
    # The anim job's native tree on Linux clang: no SLP vectorizer. Clang 20 spends ~27 min (an hour or
    # more on a slower PC, GitHub issue 1 "hangs at 98.9%") in that pass on this one file; without it the
    # file builds in ~14 s (LLVM 22 clang-cl on Windows: 93 s with it). Same results: the pass only packs
    # scalar operations into vector ones, and the tree is off by default on the PC (HS_ANIM_NATIVE=0).
    # Windows (MSVC/clang-cl, llvm-mingw) and the PS5 (FreeBSD toolchain, flown code) keep their flags.
    if(_hs_anim_native AND NOT MSVC AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_C_COMPILER_ID MATCHES "Clang")
        set_property(SOURCE "${_hs_anim_dir}/nt_tree.c" APPEND PROPERTY COMPILE_OPTIONS "-fno-slp-vectorize")
        message(STATUS "anim native tree: built without the SLP vectorizer (Clang ${CMAKE_C_COMPILER_VERSION} compile time)")
    endif()
    # HS_HAIR_FLOATS_EXACT: the hair and chain job (hair_spu_ps3.mod, ff97d32a8bf5_e48E0) without
    # SPU_FAST_FLOAT_ONLY, so with SPU_FAST_FLOAT=0 (the default) every float operation of the job
    # is the exact SPU one. Why: in "To Kill a Fox" (chapter 4) the job works with not-a-number
    # values (PS5 logs 178 and 191, PC from run/saves-aside/ps5-ch4-20261211), which the SPU cannot
    # produce. The job is small (three a frame, about 0.1 ms each on the PC).
    # hs_spu_ctl.h on the modules of HS_SPU_CTL_MODS: here, AFTER the per-source COMPILE_OPTIONS above are set
    # (they are not appended there, so an option added earlier is lost: the first try of 12-12 compiled without it)
    if(HS_SPU_CTL_MODS MATCHES "flags")
        set(_hc "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_spu_ctl.h")
        if(HS_CLANG_FLAG)
            set(_hcopt "/FI${_hc}")
        else()
            set(_hcopt "--include=${_hc}")
        endif()
        if(HS_FLAGS_NATIVE_TREES)
            set(_hcsrc "${_hs_flags_gen}/spu_recomp.c")       # the hooked copy is the one that runs
        else()
            set(_hcsrc "${_hs_flags_dir}/spu_recomp.c")
        endif()
        set_property(SOURCE "${_hcsrc}" APPEND PROPERTY COMPILE_OPTIONS "${_hcopt}")
        set_property(SOURCE "${_hcsrc}" APPEND PROPERTY OBJECT_DEPENDS "${_hc}")
        message(STATUS "insertion masks in a register (hs_spu_ctl.h): cloth (flags) job")
    endif()
    option(HS_HAIR_FLOATS_EXACT "Hair and chain job: exact SPU floats throughout" OFF)
    if(HS_HAIR_FLOATS_EXACT)
        foreach(_f "${_hs_extra}/jobmods/jobmod_ff97d32a8bf5_e48E0/spu_recomp.c"
                   "${CMAKE_BINARY_DIR}/hs_lean/jobmod_ff97d32a8bf5_e48E0/spu_recomp.c")
            set_property(SOURCE "${_f}" PROPERTY COMPILE_DEFINITIONS SPU_USE_DISPATCH_MT)
        endforeach()
        message(STATUS "hair job: exact SPU floats throughout (HS_HAIR_FLOATS_EXACT)")
    endif()
    # HS_HAIR_FI_FINITE: the hair and chain job with the animation job's fix (port/ext/hs_anim_ffix.h):
    # the reciprocal estimate of zero stays a large ordinary number, as on the SPU. The cheap
    # candidate for the same not-a-number case; HS_HAIR_FLOATS_EXACT is the reference.
    option(HS_HAIR_FI_FINITE "Hair and chain job: 1/0 stays a large number, as on the SPU" OFF)
    if(HS_HAIR_FI_FINITE AND NOT HS_HAIR_FLOATS_EXACT)
        set(_hf "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_anim_ffix.h")
        if(HS_CLANG_FLAG)
            set(_hfopt "/FI${_hf}")
        else()
            set(_hfopt "--include=${_hf}")
        endif()
        foreach(_f "${_hs_extra}/jobmods/jobmod_ff97d32a8bf5_e48E0/spu_recomp.c"
                   "${CMAKE_BINARY_DIR}/hs_lean/jobmod_ff97d32a8bf5_e48E0/spu_recomp.c")
            set_property(SOURCE "${_f}" APPEND PROPERTY COMPILE_OPTIONS "${_hfopt}")
            set_property(SOURCE "${_f}" APPEND PROPERTY OBJECT_DEPENDS "${_hf}")
        endforeach()
        message(STATUS "hair job: the reciprocal estimate of zero stays a large number (HS_HAIR_FI_FINITE)")
    endif()
    # HS_HAIR_FLOATS_RZ: the hair and chain job built for the native round-toward-zero float path
    # (runtime/spu/spu_float_rz_x86.h, as the Havok images): bit-exact SPU floats at close to native
    # speed while the job runs with MXCSR at round toward zero, which the job runner does for the
    # modules named in WWSJOB_RZ_MODS (43069402 = this module). Without that setting these sources
    # follow SPU_FAST_FLOAT (0 = the exact emulation).
    # ON by default since 2026-12-12 (proof and cost: port/ext/hs_defaults.cpp, docs/perf_backlog.md);
    # OFF = the old native floats.
    option(HS_HAIR_FLOATS_RZ "Hair and chain job: built for the native round-toward-zero float path" ON)
    if(HS_HAIR_FLOATS_RZ AND NOT HS_HAIR_FLOATS_EXACT AND NOT HS_HAIR_FI_FINITE)
        foreach(_f "${_hs_extra}/jobmods/jobmod_ff97d32a8bf5_e48E0/spu_recomp.c"
                   "${CMAKE_BINARY_DIR}/hs_lean/jobmod_ff97d32a8bf5_e48E0/spu_recomp.c")
            set_property(SOURCE "${_f}" PROPERTY COMPILE_DEFINITIONS "SPU_USE_DISPATCH_MT;SPU_FLOAT_RZ_IMAGE;SPU_FLOAT_RZ_ALWAYS")
        endforeach()
        # hs_defaults.cpp then keeps the module in WWSJOB_RZ_MODS (hs_defaults_rz_mods)
        set_property(SOURCE "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_defaults.cpp" APPEND PROPERTY COMPILE_DEFINITIONS "HS_HAIR_RZ=1")
        message(STATUS "hair job: built for the native round-toward-zero float path (WWSJOB_RZ_MODS=43069402)")
    endif()
    # HS_ANIM_FLOATS_RZ: the soldier animation job built for the native round-toward-zero float
    # path (runtime/spu/spu_float_rz_x86.h, as the Havok images): bit-exact SPU floats at close to
    # native speed while the job runs with MXCSR at round toward zero, which the job runner does
    # for the modules named in WWSJOB_RZ_MODS (42D88E02 = this module). Without that setting
    # these sources follow SPU_FAST_FLOAT (0 = the exact emulation). Why: with the host's plain
    # floats a divide by zero ends as a not-a-number pattern where the SPU has a large number
    # (chapter 1-1: a joint's rotation track, every frame; 2026-12-11).
    option(HS_ANIM_FLOATS_RZ "Soldier animation job: built for the native round-toward-zero float path" OFF)
    if(HS_ANIM_FLOATS_RZ AND _hs_anim_native AND NOT HS_ANIM_FLOATS_EXACT)
        foreach(_f ${_hs_anim_nt} "${_hs_anim_gen}/spu_recomp.c"
                   "${_hs_anim_dir}/hs_anim_k10ee8.c" "${_hs_anim_ksearch}")
            if(_f)
                set_property(SOURCE "${_f}" PROPERTY COMPILE_DEFINITIONS "SPU_USE_DISPATCH_MT;SPU_FLOAT_RZ_IMAGE;SPU_FLOAT_RZ_ALWAYS")
            endif()
        endforeach()
        message(STATUS "anim job: built for the native round-toward-zero float path (WWSJOB_RZ_MODS=42D88E02)")
    endif()
    # HS_ANIM_FSPECIAL_DIAG (a test build, never flown): count where the animation job's native
    # floats meet infinities / not-a-number patterns (port/ext/hs_anim_fguard.h, "[anim-native]
    # float specials" in the report).
    option(HS_ANIM_FSPECIAL_DIAG "Soldier animation job: count float specials (test build)" OFF)
    if(HS_ANIM_FSPECIAL_DIAG AND _hs_anim_native)
        set(_fg "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_anim_fguard.h")
        if(HS_CLANG_FLAG)
            set(_fgopt "/FI${_fg}")
        else()
            set(_fgopt "--include=${_fg}")
        endif()
        foreach(_f ${_hs_anim_nt} "${_hs_anim_gen}/spu_recomp.c"
                   "${_hs_anim_dir}/hs_anim_k10ee8.c" "${_hs_anim_ksearch}")
            if(_f)
                set_property(SOURCE "${_f}" APPEND PROPERTY COMPILE_OPTIONS "${_fgopt}")
                set_property(SOURCE "${_f}" APPEND PROPERTY OBJECT_DEPENDS "${_fg}")
            endif()
        endforeach()
        set_property(SOURCE "${_hs_anim_native}" APPEND PROPERTY COMPILE_DEFINITIONS "HS_ANIM_FSPECIAL_DIAG=1")
        message(STATUS "anim job: float specials counted (test build)")
    endif()
    # HS_ANIM_FI_FINITE: in the animation job the reciprocal estimate of zero stays a large
    # ordinary number, as on the SPU, so that 0 * (1/0) is 0 and not a not-a-number
    # (port/ext/hs_anim_ffix.h). Not with HS_ANIM_FSPECIAL_DIAG (both wrap spu_fi).
    option(HS_ANIM_FI_FINITE "Soldier animation job: 1/0 stays a large number, as on the SPU" OFF)
    if(HS_ANIM_FI_FINITE AND _hs_anim_native AND NOT HS_ANIM_FSPECIAL_DIAG)
        set(_ff "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_anim_ffix.h")
        if(HS_CLANG_FLAG)
            set(_ffopt "/FI${_ff}")
        else()
            set(_ffopt "--include=${_ff}")
        endif()
        foreach(_f ${_hs_anim_nt} "${_hs_anim_gen}/spu_recomp.c"
                   "${_hs_anim_dir}/hs_anim_k10ee8.c" "${_hs_anim_ksearch}")
            if(_f)
                set_property(SOURCE "${_f}" APPEND PROPERTY COMPILE_OPTIONS "${_ffopt}")
                set_property(SOURCE "${_f}" APPEND PROPERTY OBJECT_DEPENDS "${_ff}")
            endif()
        endforeach()
        message(STATUS "anim job: the reciprocal estimate of zero stays a large number (HS_ANIM_FI_FINITE)")
    endif()
    if(_hs_anim_native)
        set_property(SOURCE "${_hs_anim_native}" APPEND PROPERTY COMPILE_DEFINITIONS "HS_ANIM_DEFAULT=${HS_ANIM_NATIVE_DEFAULT}")
        if(HS_ANIM_LEAF_KERNELS)
            set_property(SOURCE "${_hs_anim_native}" APPEND PROPERTY COMPILE_DEFINITIONS "HS_ANIM_LEAF_KERNELS=1")
        endif()
        if(_hs_anim_ksearch)   # root 0x6940 is native only while HS_ANIM_KSEARCH is on (hs_jobnt_anim.c)
            set_property(SOURCE "${_hs_anim_native}" APPEND PROPERTY COMPILE_DEFINITIONS "HS_ANIM_KSEARCH_ROOT=0x6940u")
        endif()
        set_property(SOURCE "${_hs_anim_native}" APPEND PROPERTY INCLUDE_DIRECTORIES "${CMAKE_CURRENT_LIST_DIR}/../ext")
    endif()
    # HS_FLAGS_FI_FINITE: the cloth job with the same fix (port/ext/hs_anim_ffix.h). Two points of a constraint in one
    # spot: distance 0, 1/0 = a large number on the SPU and 0 times it is 0, the points stay; the fast floats made every
    # point of the cloth a not-a-number, for good (found 2026-12-22: chapter 5 on foot, one cloth, 48 of its 50 points).
    # In every form of the solver: tree, hand loop, four side by side, translated.
    option(HS_FLAGS_FI_FINITE "Cloth (flags) job: 1/0 stays a large number, as on the SPU" ON)
    if(HS_FLAGS_FI_FINITE)
        set(_cf "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_anim_ffix.h")
        if(HS_CLANG_FLAG)
            set(_cfopt "/FI${_cf}")
        else()
            set(_cfopt "--include=${_cf}")
        endif()
        foreach(_f "${_hs_flags_dir}/nt_tree.c" "${_hs_flags_gen}/spu_recomp.c" "${_hs_flags_kernel}" "${_hs_flags_x4}"
                   "${_hs_flags_dir}/spu_recomp.c" "${CMAKE_BINARY_DIR}/hs_lean/jobmod_56273c8e9287_e17E0/spu_recomp.c")
            if(_f)
                set_property(SOURCE "${_f}" APPEND PROPERTY COMPILE_OPTIONS "${_cfopt}")
                set_property(SOURCE "${_f}" APPEND PROPERTY OBJECT_DEPENDS "${_cf}")
            endif()
        endforeach()
        message(STATUS "cloth job: the reciprocal estimate of zero stays a large number (HS_FLAGS_FI_FINITE)")
    endif()
    if(_hs_flags_native)
        set_property(SOURCE "${_hs_flags_native}" APPEND PROPERTY COMPILE_DEFINITIONS "HS_FLAGS_DEFAULT=${HS_FLAGS_NATIVE_DEFAULT}")
        set_property(SOURCE "${_hs_flags_native}" APPEND PROPERTY INCLUDE_DIRECTORIES "${CMAKE_CURRENT_LIST_DIR}/../ext")
    endif()
    foreach(_aw IN LISTS _hs_army_natives)
        set_property(SOURCE "${_aw}" APPEND PROPERTY COMPILE_DEFINITIONS "HS_ARMY2_DEFAULT=${HS_ARMY_NATIVE_DEFAULT};HS_ARMY3_DEFAULT=${HS_ARMY_NATIVE_DEFAULT}")
        set_property(SOURCE "${_aw}" APPEND PROPERTY INCLUDE_DIRECTORIES "${CMAKE_CURRENT_LIST_DIR}/../ext")
    endforeach()
    if(_hs_bren_native)
        set_property(SOURCE "${_hs_bren_native}" APPEND PROPERTY COMPILE_DEFINITIONS "HS_BREN_DEFAULT=${HS_BREN_NATIVE_DEFAULT}")
        set_property(SOURCE "${_hs_bren_native}" APPEND PROPERTY INCLUDE_DIRECTORIES "${CMAKE_CURRENT_LIST_DIR}/../ext")
        # the copy-loop helpers of the tree (hs_nt_loops.h)
        set_property(SOURCE "${_hs_extra}/jobmods/jobmod_${_hs_bren_mod}/nt_tree.c" APPEND PROPERTY INCLUDE_DIRECTORIES "${CMAKE_CURRENT_LIST_DIR}/../ext")
    endif()
    if(_hs_rend_native)
        set_property(SOURCE "${_hs_rend_native}" APPEND PROPERTY COMPILE_DEFINITIONS "HS_REND_DEFAULT=${HS_REND_NATIVE_DEFAULT}")
        set_property(SOURCE "${_hs_rend_native}" APPEND PROPERTY INCLUDE_DIRECTORIES "${CMAKE_CURRENT_LIST_DIR}/../ext")
    endif()
    if(_hs_bs_native)
        set_property(SOURCE "${_hs_bs_native}" APPEND PROPERTY COMPILE_DEFINITIONS "HS_BS_DEFAULT=${HS_BS_NATIVE_DEFAULT}")
        set_property(SOURCE "${_hs_bs_native}" APPEND PROPERTY INCLUDE_DIRECTORIES "${CMAKE_CURRENT_LIST_DIR}/../ext")
    endif()
    list(LENGTH _hs_extra_srcs _n)
    message(STATUS "HS extra SPU sources: ${_n}")
else()
    message(STATUS "HS extra SPU sources: none (run scripts/lift_pm.py)")
endif()

# AVX2 code generation (Haswell 2013+, and the PS5's Zen 2). The SPU helpers
# have AVX2 paths (spu_helpers.h, __AVX2__) that the SSE2 baseline never built.
# Measured SLOWER on Heavenly Sword (gameplay 22-25 -> 20-22 FPS, job waits
# 1.05 -> 1.24 ms), so it is off; -DHS_AVX2=ON to retry.
# HS_PPU_MARCH=<cpu>: -march for the port target (the lifted PPU code and the
# port's own sources; the runtime library keeps its flags). Windows default
# znver5 (test PC, Zen 5; movbe/BMI2 for the byte-swapped guest loads): prologue
# battle 70.7 -> 78.1 uncapped, 4+4 A/B (run/pb0_*, pb5_*). -DHS_PPU_MARCH=
# builds the baseline; the PS5 (not MSVC) keeps its own flags.
if(MSVC)
    set(_hs_ppu_march_default "znver5")
else()
    set(_hs_ppu_march_default "")
endif()
set(HS_PPU_MARCH "${_hs_ppu_march_default}" CACHE STRING "Port target: -march=<cpu> (empty: baseline)")
if(HS_PPU_MARCH)
    target_compile_options(${PORT_TARGET} PRIVATE "${HS_CLANG_FLAG}-march=${HS_PPU_MARCH}" "${HS_CLANG_FLAG}-ffp-contract=off")
    if(HS_PPU_MARCH STREQUAL "znver5")
        target_compile_definitions(${PORT_TARGET} PRIVATE HS_SPU_NEEDS_AVX512=1)
    endif()
endif()
# HS_PGO: profile-guided optimization of the port target (lifted PPU code, SPU
# job modules, port sources). "gen" builds the instrumented exe (it writes its
# counters to LLVM_PROFILE_FILE every 10 s, hs_defaults.cpp, since run.ps1 ends
# the game without an exit); a path to a merged .profdata builds with it.
# Empty (default): off. Code generation only -- the program's meaning is the
# same; the profile only steers inlining, layout and hot/cold placement.
set(HS_PGO "" CACHE STRING "PGO: empty = off, gen = instrumented, <file.profdata> = use")
if(MSVC AND HS_PGO)
    if(HS_PGO STREQUAL "gen")
        target_compile_options(${PORT_TARGET} PRIVATE "${HS_CLANG_FLAG}-fprofile-generate")
        target_compile_definitions(${PORT_TARGET} PRIVATE HS_PGO_GEN=1)
        get_filename_component(_hs_llvm_bin "${CMAKE_C_COMPILER}" DIRECTORY)
        file(GLOB _hs_prof_rt "${_hs_llvm_bin}/../lib/clang/*/lib/windows/clang_rt.profile-x86_64.lib")
        list(GET _hs_prof_rt 0 _hs_prof_rt)
        target_link_libraries(${PORT_TARGET} PRIVATE "${_hs_prof_rt}")
    else()
        target_compile_options(${PORT_TARGET} PRIVATE "-fprofile-use=${HS_PGO}"
            -Wno-profile-instr-unprofiled -Wno-profile-instr-out-of-date -Wno-profile-instr-missing
            -Wno-backend-plugin)
    endif()
endif()
option(HS_AVX2 "Build the port and the runtime with AVX2" OFF)
if(HS_AVX2)
    target_compile_options(${PORT_TARGET} PRIVATE ${HS_AVX2_FLAGS})
    if(TARGET ps3recomp_runtime)
        target_compile_options(ps3recomp_runtime PRIVATE ${HS_AVX2_FLAGS})
    endif()
endif()

# FMA3 code generation only (Haswell 2013+, Zen 2 in the PS5): fmaf and the
# lifted VMX vmaddfp/vnmsubfp become one instruction instead of a double-
# precision emulation. -DHS_FMA=OFF to build without.
option(HS_FMA "Build the port and the runtime with FMA3" ON)
if(HS_FMA)
    target_compile_options(${PORT_TARGET} PRIVATE ${HS_CLANG_FLAG}-mfma)
    if(TARGET ps3recomp_runtime)
        target_compile_options(ps3recomp_runtime PRIVATE ${HS_CLANG_FLAG}-mfma)
    endif()
    # A clear message on an older processor, before any FMA instruction can run: this file alone is built without them
    if(CMAKE_SYSTEM_NAME MATCHES "^(Windows|Linux)$" AND NOT MSVC)
        target_sources(${PORT_TARGET} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_cpu_check.c")
        set_source_files_properties("${CMAKE_CURRENT_LIST_DIR}/../ext/hs_cpu_check.c" PROPERTIES COMPILE_OPTIONS "-mno-fma;-mno-avx")
    endif()
endif()

# Native call trees for the game's PPU code (scripts/native/ppu_native.py, HS_PN): only with a source folder that has them
if(EXISTS "${RECOMP_DIR}/pn_table.cpp")
    # without these the lifted code never enters the native one, or the two store differently: stop here, not in the game
    # (the PC builds: HS_STORES_REPORT=ON and HS_LOADS_FRESH=ON put the same three in, above)
    if(HS_STORES_REPORT AND NOT HS_LOADS_FRESH)
        message(FATAL_ERROR "native main with HS_STORES_REPORT=ON needs HS_LOADS_FRESH=ON as well")
    endif()
    if(NOT HS_STORES_REPORT AND (NOT PORT_RECOMP_OPT MATCHES "ext/hs_pn\\.h" OR NOT PORT_RECOMP_OPT MATCHES "ext/hs_mm_exp\\.h" OR NOT PORT_RECOMP_OPT MATCHES "HS_MM_EXP=5( |$)"))
        message(FATAL_ERROR "native main needs ext/hs_mm_exp.h, HS_MM_EXP=5 and ext/hs_pn.h in PORT_RECOMP_OPT (or HS_STORES_REPORT=ON and HS_LOADS_FRESH=ON), it is: ${PORT_RECOMP_OPT}")
    endif()
    target_sources(${PORT_TARGET} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_pn.cpp")
    set(_pn_lab OFF)
    if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_trap.cpp")      # the public source has not got them
        set(_pn_lab ON)
    endif()
    option(HS_PN_LAB "Native main with the lab's tools: turns, timing, memory traps, long waits. The release builder turns it off" ${_pn_lab})
    if(HS_PN_LAB)
        target_compile_definitions(${PORT_TARGET} PRIVATE HS_PN_LAB)                            # hs_mm_exp.h: the slow stores ask the traps
        target_sources(${PORT_TARGET} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_trap.cpp")   # test flights: the memory traps, off without HS_TRAP
        target_sources(${PORT_TARGET} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_longwait.cpp")   # lab: names what main waited for in a very long frame, off without HS_LONGWAIT
        target_sources(${PORT_TARGET} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_fight.cpp")   # lab, PC: a fight recorded once and played back, off without HS_FIGHT_REC / HS_FIGHT_PLAY
        if(NOT HS_PHYS_VERIFY_HOOKS)      # no hs_phys_verify.c in this program: nothing to count there
            set_property(SOURCE "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_longwait.cpp" APPEND PROPERTY COMPILE_DEFINITIONS HS_NO_PHYS_NATIVE)
        endif()
    else()
        if(PORT_RECOMP_OPT MATCHES "HS_PN_(MEM)?CHECK")
            message(FATAL_ERROR "HS_PN_LAB=OFF is the release form: it has no check")
        endif()
        target_sources(${PORT_TARGET} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_pn_none.cpp")   # what the hooks ask of those two: nothing
        set_property(SOURCE "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_pn.cpp" APPEND PROPERTY COMPILE_DEFINITIONS HS_PN_RELEASE)
        set_property(SOURCE "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_pn_none.cpp" APPEND PROPERTY COMPILE_DEFINITIONS HS_PN_RELEASE)
    endif()
    # both native sets in one program, for timing one against the other (scripts/native/two_sets.py writes port/recompiled_qn)
    option(HS_PN_TWO "Native code with and without the cuts of 2026-12-25 in one program" OFF)
    if(HS_PN_TWO)
        file(GLOB _qn CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/../recompiled_qn/qn_[0-9]*.cpp")
        file(GLOB _pn "${RECOMP_DIR}/pn_[0-9]*.cpp")
        target_sources(${PORT_TARGET} PRIVATE ${_qn})
        list(GET _pn 0 _p0)
        get_source_file_property(_qopt "${_p0}" COMPILE_OPTIONS)      # the very options of the other set
        set_source_files_properties(${_qn} PROPERTIES COMPILE_OPTIONS "${_qopt}")
        set_property(SOURCE ${_pn} APPEND PROPERTY COMPILE_DEFINITIONS HS_PN_TWO)
    endif()
    if(PORT_RECOMP_OPT MATCHES "HS_PN_MEMCHECK")
        set_property(SOURCE "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_pn.cpp" APPEND PROPERTY COMPILE_DEFINITIONS HS_PN_MEMCHECK)
    endif()
    if(PORT_RECOMP_OPT MATCHES "HS_PN_CHECK")
        set_property(SOURCE "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_pn.cpp" APPEND PROPERTY COMPILE_DEFINITIONS HS_PN_CHECK)
        target_sources(${PORT_TARGET} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_pn_junk.cpp")
    endif()
else()
    target_sources(${PORT_TARGET} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../ext/hs_pn_none.cpp")   # the five things the hooks ask of native main and its test tools: nothing
endif()

# A PC test of HS_MEMCMP (runtime/platform/fast_memcmp.c) without the link's wrap: these C files call the switchable compare directly.
option(HS_MEMCMP_TEST_SITE "Runtime C files compare memory through ps3_memcmp_site (test builds)" OFF)
if(HS_MEMCMP_TEST_SITE)
    foreach(_f libs/video/rsx_draw_engine.c libs/video/rsx_vulkan_backend.c runtime/spu/spu_channels.c runtime/spu/spu_workload.c runtime/spu/wwsjob_native.c)
        set_property(SOURCE "${PS3RECOMP_DIR}/${_f}" TARGET_DIRECTORY ps3recomp_runtime APPEND PROPERTY COMPILE_DEFINITIONS memcmp=ps3_memcmp_site)
    endforeach()
    set_property(SOURCE "${PS3RECOMP_DIR}/runtime/platform/fast_memcmp.c" TARGET_DIRECTORY ps3recomp_runtime APPEND PROPERTY COMPILE_DEFINITIONS HS_MEMCMP_TEST_SITE)
    foreach(_f ${CMAKE_CURRENT_LIST_DIR}/../ext/hs_anim_ksearch.c)
        set_property(SOURCE "${_f}" APPEND PROPERTY COMPILE_DEFINITIONS memcmp=ps3_memcmp_site)
    endforeach()
endif()
