cmake_minimum_required(VERSION 3.20)
project(MyGameRecomp
    VERSION 0.1.0
    LANGUAGES C CXX
    DESCRIPTION "Recompiled PS3 game project (ps3recomp)"
)
# MinGW (llvm-mingw, the player builder's compiler): the Windows 10 API, as the MSVC SDK default.
if(MINGW)
    add_compile_definitions(_WIN32_WINNT=0x0A00 WINVER=0x0A00)
    # clang-cl (the gold build) has no errno from math functions, so sqrtf and friends
    # stay single instructions; the GNU target's default would turn them into calls.
    add_compile_options(-fno-math-errno)
    # MinGW ignores __declspec(thread): the variable is silently shared by all threads. Use __thread
    # there; an ignored attribute stops the build.
    if(CMAKE_C_COMPILER_ID MATCHES "Clang")
        add_compile_options(-Werror=unknown-attributes)
    endif()
    # one self-contained exe: the C++ runtime and libunwind linked in, no DLLs beside it
    add_link_options(-static)
endif()

# ---------------------------------------------------------------------------
# Standards
# ---------------------------------------------------------------------------
set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Prefer Ninja if available
if(NOT CMAKE_GENERATOR MATCHES "Ninja" AND NOT DEFINED ENV{CMAKE_GENERATOR})
    message(STATUS "Tip: use -G Ninja for faster builds")
endif()

# ---------------------------------------------------------------------------
# The two directories this project is built from
# ---------------------------------------------------------------------------
# PS3RECOMP_DIR is the toolkit checkout: include/, runtime/, libs/, tools/.
# RECOMP_DIR is where the lifter's output for THIS game lives. They are
# separate on purpose -- a port keeps its generated code in its own tree and
# points at whatever toolkit checkout it is building against:
#
#   cmake -B build -G Ninja \
#         -DPS3RECOMP_DIR=/path/to/ps3recomp \
#         -DRECOMP_DIR=/path/to/my_game/recompiled
#
if(NOT DEFINED PS3RECOMP_DIR)
    # Default: this project is still sitting inside ps3recomp/templates/project/
    get_filename_component(PS3RECOMP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../" ABSOLUTE)
endif()
get_filename_component(PS3RECOMP_DIR "${PS3RECOMP_DIR}" ABSOLUTE)

set(RECOMP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/recompiled" CACHE PATH
    "Directory holding the lifter's output: ppu_recomp.h and the lifted sources")
get_filename_component(RECOMP_DIR "${RECOMP_DIR}" ABSOLUTE)

message(STATUS "ps3recomp SDK:   ${PS3RECOMP_DIR}")
message(STATUS "Lifted output:   ${RECOMP_DIR}")

if(NOT EXISTS "${RECOMP_DIR}/ppu_recomp.h")
    message(FATAL_ERROR
        "No ppu_recomp.h in ${RECOMP_DIR}.\n"
        "That header and the lifted sources beside it are what "
        "tools/ppu_lifter.py writes. Run the lifter, drop its output there, "
        "or point -DRECOMP_DIR= at wherever it already is.")
endif()

# The lifted translation units. A game's lift is hundreds of generated files,
# so they are globbed rather than listed; re-run CMake after a fresh lift.
file(GLOB RECOMP_SOURCES CONFIGURE_DEPENDS
    "${RECOMP_DIR}/*.c"
    "${RECOMP_DIR}/*.cpp"
)
if(NOT RECOMP_SOURCES)
    message(FATAL_ERROR
        "${RECOMP_DIR} has a ppu_recomp.h but no .c or .cpp beside it. The "
        "lifted functions and the function table live in those; without them "
        "there is nothing to run.")
endif()
list(LENGTH RECOMP_SOURCES RECOMP_SOURCE_COUNT)
message(STATUS "Lifted sources:  ${RECOMP_SOURCE_COUNT} file(s)")
# scripts/guard_points.py writes hs_guard_points.cpp beside the lifted code: which optional features' places it found in this edition.
# Without it the program is built all the same and refuses both (port/ext/hs_points.h).
if(NOT EXISTS "${RECOMP_DIR}/hs_guard_points.cpp")
    message(WARNING "No hs_guard_points.cpp in ${RECOMP_DIR}: geometry in place and the later wait will be REFUSED (run scripts/guard_points.py)")
    set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/ext/hs_geo_guard.cpp" PROPERTIES COMPILE_DEFINITIONS HS_NO_GUARD_POINTS)
endif()
# the release builder's note for the log's first line about native main (port/ext/hs_native_note.h); a folder lifted by hand has none
if(NOT EXISTS "${RECOMP_DIR}/hs_native_note.cpp")
    set_property(SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/ext/hs_pn.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/ext/hs_pn_none.cpp" APPEND PROPERTY COMPILE_DEFINITIONS HS_NO_NATIVE_NOTE)
endif()

# ---------------------------------------------------------------------------
# ps3recomp runtime library
# ---------------------------------------------------------------------------
# Built from source as a subdirectory rather than imported as a prebuilt
# archive. A static library carries none of its own link requirements, so an
# imported one arrives without SDL2, pthreads, the Metal frameworks or the
# Winsock/XInput imports -- the link then fails on every platform for a
# different reason. add_subdirectory hands all of that over with the target.
add_subdirectory("${PS3RECOMP_DIR}" "${CMAKE_BINARY_DIR}/ps3recomp_sdk"
                 EXCLUDE_FROM_ALL)

# ---------------------------------------------------------------------------
# The HLE NID table
# ---------------------------------------------------------------------------
# Maps each firmware import NID onto the handler in the runtime that answers
# it. A port may keep a hand-curated one beside its lift; otherwise generate
# the canonical every-module table, which is what the toolkit's own boot
# harness uses.
if(EXISTS "${RECOMP_DIR}/ppu_hle_nids.cpp")
    set(HLE_NID_TABLE "${RECOMP_DIR}/ppu_hle_nids.cpp")
    message(STATUS "HLE NID table:   ${HLE_NID_TABLE}")
else()
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    set(HLE_NID_TABLE "${CMAKE_CURRENT_BINARY_DIR}/ppu_hle_nids.cpp")
    # The generator discovers handlers from library definitions. Rebuild when
    # an existing module changes, and reconfigure when a new module is added.
    file(GLOB_RECURSE HLE_NID_SOURCES CONFIGURE_DEPENDS
        "${PS3RECOMP_DIR}/libs/*.c")
    # A removed input cannot make the output older than a remaining dependency.
    # Track the list itself so deletions also remove stale handler references.
    set(HLE_NID_SOURCE_LIST "${CMAKE_CURRENT_BINARY_DIR}/hle_nid_sources.txt")
    file(GENERATE OUTPUT "${HLE_NID_SOURCE_LIST}" CONTENT "${HLE_NID_SOURCES}\n")
    add_custom_command(
        OUTPUT "${HLE_NID_TABLE}"
        COMMAND "${Python3_EXECUTABLE}" -X utf8
                "${PS3RECOMP_DIR}/tools/gen_hle_nids.py"
                --out "${HLE_NID_TABLE}" --all
        DEPENDS "${PS3RECOMP_DIR}/tools/gen_hle_nids.py"
                "${PS3RECOMP_DIR}/tools/nid_database.py"
                ${HLE_NID_SOURCES} "${HLE_NID_SOURCE_LIST}"
        COMMENT "Generating the HLE NID -> handler table")
    message(STATUS "HLE NID table:   generated (every module)")
endif()

# ---------------------------------------------------------------------------
# The game executable
# ---------------------------------------------------------------------------
# The PPU boot scaffold is compiled here rather than taken from the runtime
# library: every one of these files #includes the lifter's per-game
# ppu_recomp.h, so they can only be built against a particular lift.
set(PS3RECOMP_SCAFFOLD
    "${PS3RECOMP_DIR}/runtime/ppu/ppu_loader.cpp"
    "${PS3RECOMP_DIR}/runtime/ppu/ppu_hle.cpp"
    "${PS3RECOMP_DIR}/runtime/ppu/ppu_fs.cpp"
    "${PS3RECOMP_DIR}/runtime/ppu/ppu_sysprx.cpp"
)

# ---------------------------------------------------------------------------
# Lifted SPU images (optional)
# ---------------------------------------------------------------------------
# A title that runs SPU work gets its images lifted into <SPU_DIR>/<image>/ by
# tools/spu_lifter.py, with a registration TU generated by
# tools/build_spu_workloads.py. cellSpurs dispatches them by content
# fingerprint, so the generated table is keyed to the images THIS build ships:
# a table generated from another release registers signatures that can never
# match, which is worse than shipping none. Both the table and the job-module
# registry self-register from constructors and are therefore optional -- a tree
# that has not lifted its SPU images yet configures and links without them.
set(SPU_DIR "${CMAKE_CURRENT_SOURCE_DIR}/spu" CACHE PATH
    "Directory holding the lifted SPU images (<SPU_DIR>/<image>/spu_recomp.c)")
option(PORT_ENABLE_SPU "Compile and register the title's lifted SPU images" ON)

set(PORT_SPU_INPUTS "" CACHE STRING
    "Input files to scan for all embedded SPU ELF programs (semicolon-separated decrypted ELF/PRX/data paths)")
set(SPU_SOURCES "")
if(PORT_ENABLE_SPU AND PORT_SPU_INPUTS)
    include("${PS3RECOMP_DIR}/cmake/PS3RecompSPU.cmake")
    # A re-run of CMake lifts every SPU image again and re-applies the rewrites below: the same bytes
    # with new time stamps, so ninja recompiled all of it and whatever includes those headers (the PS5
    # tree: about 100 minutes for the physics call trees). scripts/keep_mtime.py records the files
    # here and, at the end of this file, puts the old time stamp back on each one that did not change.
    option(HS_KEEP_GEN_MTIME "Unchanged generated SPU sources keep their time stamp across CMake re-runs" ON)
    if(HS_KEEP_GEN_MTIME)
        find_package(Python3 COMPONENTS Interpreter REQUIRED)
        execute_process(COMMAND "${Python3_EXECUTABLE}" -X utf8 "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/keep_mtime.py" save
                                "${CMAKE_CURRENT_BINARY_DIR}/generated_spu" "${CMAKE_CURRENT_BINARY_DIR}/generated_spu_mtime.json"
                        OUTPUT_VARIABLE _km_out ERROR_VARIABLE _km_err)
        string(STRIP "${_km_out}${_km_err}" _km_out)
        message(STATUS "${_km_out}")
    endif()
    ps3recomp_generate_spu("${CMAKE_CURRENT_BINARY_DIR}/generated_spu" ${PORT_SPU_INPUTS})
    # HS_MEMSERV_FIX (before any promotion below, which rewrites the code it
    # patches): the Havok collide task's lost-wakeup fix (the PS5/RPCS3
    # freeze after thrown props, XP jars, chapter-end stats) -- see
    # scripts/spu_memserv_fix.py. Switch off at run time with HS_MEMSERV_FIX=0.
    # Only the US/European collide program (spu_71a901c9) has the bug: the Asian edition's rebuilt one
    # (spu_35282dbe) already asks again every time it wakes to an empty slot (the game's own fix).
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    set(_memserv_done OFF)
    foreach(src IN LISTS SPU_GENERATED_SOURCES)
        if(src MATCHES "/spu_71a901c9[0-9a-f]*/spu_recomp\\.c$")
            execute_process(COMMAND "${Python3_EXECUTABLE}" -X utf8 "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/spu_memserv_fix.py" "${src}"
                            RESULT_VARIABLE mrc OUTPUT_VARIABLE mout ERROR_VARIABLE merr)
            if(NOT mrc EQUAL 0)
                message(FATAL_ERROR "spu_memserv_fix.py failed on ${src}:\n${mout}\n${merr}")
            endif()
            string(STRIP "${mout}" mout)
            message(STATUS "HS_MEMSERV_FIX: ${mout}")
            set(_memserv_done ON)
        endif()
    endforeach()
    if(NOT _memserv_done)
        message(STATUS "HS_MEMSERV_FIX: not applied: no spu_71a901c9 collide program (the Asian edition's own code already re-asks)")
    endif()
    # HS_SPU_PROMOTE_TASKS: register promotion (scripts/spu_promote_regs.py --all)
    # for the generated SPURS task images too, as promote_hot_jobs.sh does for
    # the job modules. Generation reruns at configure time, so it is applied
    # here, after it. Heavenly Sword's Havok task (spu_71a901c9...) spent a
    # third of its time in a software-division loop on ctx->gpr in memory.
    option(HS_SPU_PROMOTE_TASKS "Register-promote the generated SPU task images (UNVERIFIED: the Havok task did far less work promoted -- prove equivalence before enabling)" OFF)
    # HS_SPU_PROMOTE_ONLY: promote just these functions (full lifted names,
    # comma- or semicolon-separated) -- a small set that can be checked by reading it.
    set(HS_SPU_PROMOTE_ONLY "" CACHE STRING "Register-promote only these lifted SPU task functions")
    if(HS_SPU_PROMOTE_ONLY)
        find_package(Python3 COMPONENTS Interpreter REQUIRED)
        foreach(src IN LISTS SPU_GENERATED_SOURCES)
            if(src MATCHES "/(spu_[0-9a-f]+)/spu_recomp\\.c$")
                set(img "${CMAKE_MATCH_1}")
                set(names "")
                string(REPLACE "," ";" _only "${HS_SPU_PROMOTE_ONLY}")   # commas too: cmd splits on ';'
                foreach(fn IN LISTS _only)
                    if(fn MATCHES "^${img}_spu_func_")
                        list(APPEND names "${fn}")
                    endif()
                endforeach()
                if(names)
                    execute_process(COMMAND "${Python3_EXECUTABLE}" -X utf8 "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/spu_promote_regs.py"
                                            "${src}" ${names}
                                    RESULT_VARIABLE prc OUTPUT_VARIABLE pout ERROR_VARIABLE perr)
                    if(NOT prc EQUAL 0)
                        message(FATAL_ERROR "spu_promote_regs.py failed on ${src}:\n${pout}\n${perr}")
                    endif()
                    string(STRIP "${pout}" pout)
                    message(STATUS "HS_SPU_PROMOTE_ONLY: ${pout}")
                endif()
            endif()
        endforeach()
    endif()
    # HS_SPU_PROMOTE_IMAGES: with HS_SPU_PROMOTE_TASKS, limit it to the images
    # whose directory name starts with one of these prefixes (e.g. spu_00cf582e).
    set(HS_SPU_PROMOTE_IMAGES "" CACHE STRING "Limit HS_SPU_PROMOTE_TASKS to these image prefixes")
    if(HS_SPU_PROMOTE_TASKS)
        find_package(Python3 COMPONENTS Interpreter REQUIRED)
        string(REPLACE "," ";" _imgs "${HS_SPU_PROMOTE_IMAGES}")
        foreach(src IN LISTS SPU_GENERATED_SOURCES)
            set(_take 1)
            if(_imgs)
                set(_take 0)
                foreach(pre IN LISTS _imgs)
                    if(src MATCHES "/${pre}[0-9a-f]*/spu_recomp\\.c$")
                        set(_take 1)
                    endif()
                endforeach()
            endif()
            if(_take AND src MATCHES "spu_recomp\\.c$")
                execute_process(COMMAND "${Python3_EXECUTABLE}" -X utf8 "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/spu_promote_regs.py"
                                        "${src}" --all
                                RESULT_VARIABLE prc OUTPUT_VARIABLE pout ERROR_VARIABLE perr)
                if(NOT prc EQUAL 0)
                    message(FATAL_ERROR "spu_promote_regs.py failed on ${src}:\n${pout}\n${perr}")
                endif()
                string(STRIP "${pout}" pout)
                message(STATUS "HS_SPU_PROMOTE_TASKS: ${pout}")
            endif()
        endforeach()
    endif()
    # HS_SPU_NATIVE_HOOKS: hooks at the top of hot lifted FMOD-mixer functions
    # (scripts/spu_native_hooks.py) so port/ext/hs_fmod_native.cpp can do their
    # work natively. Inert unless HS_FMOD_NATIVE is set at run time.
    option(HS_SPU_NATIVE_HOOKS "Hooks for native replacements of hot FMOD SPU functions" ON)
    if(HS_SPU_NATIVE_HOOKS)
        find_package(Python3 COMPONENTS Interpreter REQUIRED)
        foreach(src IN LISTS SPU_GENERATED_SOURCES)
            if(src MATCHES "/spu_33884ea3[0-9a-f]*/spu_recomp\\.c$")
                execute_process(COMMAND "${Python3_EXECUTABLE}" -X utf8 "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/spu_native_hooks.py"
                                        "${src}" F750=hs_native_fmod_synth FD0=hs_native_fmod_mix8 136C=hs_native_fmod_mix8_check 37F8=hs_native_fmod_resample EBD8=hs_native_fmod_dct64 13250=hs_native_fmod_dct36 10C78=hs_native_fmod_pow 1660=hs_native_fmod_dot 1FF4=hs_native_fmod_mono8 1E8C=hs_native_fmod_quadmix 2448=hs_native_fmod_copy16 25AC=hs_native_fmod_set16 2634=hs_native_fmod_set16b 3970=hs_fuse_interp 30D0=hs_fuse_resamp
                                RESULT_VARIABLE hrc OUTPUT_VARIABLE hout ERROR_VARIABLE herr)
                if(NOT hrc EQUAL 0)
                    message(FATAL_ERROR "spu_native_hooks.py failed on ${src}:\n${hout}\n${herr}")
                endif()
                string(STRIP "${hout}" hout)
                message(STATUS "HS_SPU_NATIVE_HOOKS: ${hout}")
                # hot loops fused into native C loops (scripts/spu_loop_fuse.py); generated
                # from the lifted code at configure time, never committed (it is game code)
                execute_process(COMMAND "${Python3_EXECUTABLE}" -X utf8 "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/spu_loop_fuse.py"
                                        "${src}" "${CMAKE_BINARY_DIR}/hs_fmod_fused.c"
                                        "copy16:2448:(int64_t)(r12._u32[0] >> 4)"
                                        "interp:3970:(int64_t)(int32_t)r9._u32[0] - (int32_t)r13._u32[0]"
                                        "resamp:30D0:(int64_t)(uint32_t)(r38._u32[0] - r32._u32[0])"
                                RESULT_VARIABLE frc OUTPUT_VARIABLE fout ERROR_VARIABLE ferr)
                if(NOT frc EQUAL 0)
                    message(FATAL_ERROR "spu_loop_fuse.py failed on ${src}:
${fout}
${ferr}")
                endif()
                string(STRIP "${fout}" fout)
                message(STATUS "HS_SPU_LOOP_FUSE: ${fout}")
                list(APPEND SPU_GENERATED_SOURCES "${CMAKE_BINARY_DIR}/hs_fmod_fused.c")
            endif()
        endforeach()
    endif()
    # HS_PHYS_VERIFY_HOOKS: a verify hook at the top of every called function of
    # these SPU images (name prefixes, e.g. spu_71a901c9,spu_00cf582e) --
    # scripts/spu_verify_hooks.py + port/ext/hs_phys_verify.c. At run time
    # HS_PHYS_VERIFY=N re-runs every Nth call of each pure function in the SPU
    # interpreter on a copy and compares registers + local store byte for byte.
    # Side builds only: it puts a test at every call.
    set(HS_PHYS_VERIFY_HOOKS "" CACHE STRING "SPU images (name prefixes) to put verify hooks in (side builds)")
    # HS_PHYS_NATIVE_TREES: with the hooks, compile the pure call trees of those
    # images to native C (scripts/spu_native_tree.py); HS_PHYS_NATIVE=1 runs them.
    option(HS_PHYS_NATIVE_TREES "Native call trees for the HS_PHYS_VERIFY_HOOKS images" OFF)
    # HS_PHYS_NATIVE_TREES_V2 (shelved 12-06, PC-verified, never flown): also indirect-call
    # targets as roots, jump-table cases inside trees, profile-fed cases
    # (scripts/hs_nt_cases.txt), channel-op hooks for the op-by-op checker. OFF = flight 96's trees.
    option(HS_PHYS_NATIVE_TREES_V2 "Wider native trees (scripts/spu_native_tree_v2.py)" OFF)
    if(HS_PHYS_NATIVE_TREES_V2)
        set(_nt_py spu_native_tree_v2.py)
        set(_vh_py spu_verify_hooks_v2.py)
        set(_nt_args --cases "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/hs_nt_cases.txt")
    else()
        set(_nt_py spu_native_tree.py)
        set(_vh_py spu_verify_hooks.py)
        set(_nt_args "")
    endif()
    set(HS_PHYS_NT_SPLIT 16 CACHE STRING "Parts per native-tree file (0 = one file)")
    # HS_PHYS_NT_IDLE: the trees that only HS_PHYS_NATIVE=2 runs in parts of their own (_i00.c ..), so that
    # HS_NO_SLP can name them and the ones that do run keep every optimizer step.
    option(HS_PHYS_NT_IDLE "Native trees the default mode does not run go into files of their own" OFF)
    set(_nt_idle "")
    if(HS_PHYS_NT_IDLE)
        set(_nt_idle --idle)
    endif()
    set(_pv_native_srcs "")
    if(HS_PHYS_VERIFY_HOOKS)
        find_package(Python3 COMPONENTS Interpreter REQUIRED)
        string(REPLACE "," ";" _pv_imgs "${HS_PHYS_VERIFY_HOOKS}")
        foreach(src IN LISTS SPU_GENERATED_SOURCES)
            foreach(pre IN LISTS _pv_imgs)
                if(src MATCHES "/${pre}[0-9a-f]*/spu_recomp\\.c$")
                    if(HS_PHYS_NATIVE_TREES)
                        # before the hooks: it reads the plain lift
                        execute_process(COMMAND "${Python3_EXECUTABLE}" -X utf8 "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/${_nt_py}" "${src}" "${CMAKE_BINARY_DIR}/hs_nt_${pre}.c" ${_nt_args}
                                        RESULT_VARIABLE nrc OUTPUT_VARIABLE nout ERROR_VARIABLE nerr)
                        if(NOT nrc EQUAL 0)
                            message(FATAL_ERROR "spu_native_tree.py failed on ${src}: ${nout} ${nerr}")
                        endif()
                        string(STRIP "${nout}" nout)
                        message(STATUS "HS_PHYS_NATIVE_TREES: ${nout}")
                        # Split into parts that compile in parallel (scripts/hs_nt_split.py):
                        # one 8 MB translation unit took clang over an hour. HS_PHYS_NT_SPLIT=0: whole.
                        if(HS_PHYS_NT_SPLIT GREATER 0)
                            execute_process(COMMAND "${Python3_EXECUTABLE}" -X utf8 "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/hs_nt_split.py" "${CMAKE_BINARY_DIR}/hs_nt_${pre}.c" ${HS_PHYS_NT_SPLIT} ${_nt_idle}
                                            RESULT_VARIABLE src_rc OUTPUT_VARIABLE sout ERROR_VARIABLE serr)
                            if(NOT src_rc EQUAL 0)
                                message(FATAL_ERROR "hs_nt_split.py failed: ${sout} ${serr}")
                            endif()
                            string(STRIP "${sout}" sout)
                            string(REPLACE "\n" ";" sout "${sout}")
                            list(APPEND _pv_native_srcs ${sout})
                        else()
                            list(APPEND _pv_native_srcs "${CMAKE_BINARY_DIR}/hs_nt_${pre}.c")
                        endif()
                    endif()
                    execute_process(COMMAND "${Python3_EXECUTABLE}" -X utf8 "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/${_vh_py}" "${src}"
                                    RESULT_VARIABLE vrc OUTPUT_VARIABLE vout ERROR_VARIABLE verr)
                    if(NOT vrc EQUAL 0)
                        message(FATAL_ERROR "spu_verify_hooks.py failed on ${src}:
${vout}
${verr}")
                    endif()
                    string(STRIP "${vout}" vout)
                    message(STATUS "HS_PHYS_VERIFY_HOOKS: ${vout}")
                endif()
            endforeach()
        endforeach()
        # Parts with a giant tree function that the optimizer crawls through (12-06: one
        # 12,000-line function in hs_nt_spu_71a901c9_p00.c took the PS5 clang 2+ hours at -O2):
        # HS_PHYS_NT_LIGHT=<part file names, comma-separated> builds those at -O1 (not MSVC).
        list(APPEND SPU_GENERATED_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/ext/hs_phys_verify.c" ${_pv_native_srcs})
    endif()
    list(APPEND SPU_GENERATED_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/ext/hs_memserv_fix.c")
    list(APPEND SPU_SOURCES ${SPU_GENERATED_SOURCES}
         "${PS3RECOMP_DIR}/runtime/spu/spu_dispatch_mt.c")
elseif(PORT_ENABLE_SPU)
    file(GLOB SPU_LIFTED CONFIGURE_DEPENDS "${SPU_DIR}/*/spu_recomp.c")
    if(SPU_LIFTED)
        list(LENGTH SPU_LIFTED SPU_IMAGE_COUNT)
        message(STATUS "Lifted SPU:      ${SPU_IMAGE_COUNT} image(s)")
        # The musttail indirect-branch fast path. Excluded from the runtime
        # library on purpose (see the SDK root CMakeLists): it must be built
        # here, by clang, or the tail call degrades to a plain call and a guest
        # loop that branches indirectly walks the thread stack off its guard
        # page a few thousand iterations in.
        list(APPEND SPU_SOURCES ${SPU_LIFTED}
             "${PS3RECOMP_DIR}/runtime/spu/spu_dispatch_mt.c")
        # Generated beside the lift; each is present only once its generator
        # has been run, so each is included only if it is actually here.
        foreach(gen IN ITEMS spu_workloads.c jobmods_register.c taskset_policy_bytes.c)
            if(EXISTS "${SPU_DIR}/${gen}")
                list(APPEND SPU_SOURCES "${SPU_DIR}/${gen}")
            else()
                message(STATUS "  (no ${gen} -- not registered)")
            endif()
        endforeach()
    else()
        message(STATUS "Lifted SPU:      none found in ${SPU_DIR}")
    endif()
endif()

# PORT_STATIC_LIBRARY: the port as a static library for a host program to link
# (the PS5 title: its title_main calls hs_port_main), main() renamed.
option(PORT_STATIC_LIBRARY "Build the port as a static library (main -> hs_port_main)" OFF)
if(PORT_STATIC_LIBRARY)
    add_library(${PROJECT_NAME} STATIC
        main.cpp
        stubs.cpp
        port_extension.cpp
        ${PS3RECOMP_SCAFFOLD}
        ${HLE_NID_TABLE}
        ${RECOMP_SOURCES}
        ${SPU_SOURCES}
    )
    set_source_files_properties(main.cpp PROPERTIES COMPILE_DEFINITIONS "main=hs_port_main")
else()
add_executable(${PROJECT_NAME}
    main.cpp
    stubs.cpp
    port_extension.cpp
    ${PS3RECOMP_SCAFFOLD}
    ${HLE_NID_TABLE}
    ${RECOMP_SOURCES}
    ${SPU_SOURCES}
)
endif()

# The lifted SPU sources use bare #include "spu_context.h". Scope that include
# directory (and their flags) to those TUs alone: adding it to the whole target
# changes the compile command of every lifted PPU TU, and those are large enough
# that the needless rebuild is measured in tens of minutes.
#   SPU_USE_DISPATCH_MT -- route SPU_IB_DISPATCH through the musttail path.
#   -O2                 -- the target-wide -O1 exists for the huge PPU TUs; the
#                          SPU sources are small and decode-hot, so they get
#                          full optimization. The last -O on the line wins.
if(SPU_SOURCES)
    set_source_files_properties(${SPU_SOURCES} PROPERTIES
        INCLUDE_DIRECTORIES "${PS3RECOMP_DIR}/runtime/spu"
        COMPILE_DEFINITIONS SPU_USE_DISPATCH_MT)
    if(NOT MSVC OR CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        set_source_files_properties(${SPU_SOURCES} PROPERTIES COMPILE_OPTIONS "-O2")
    endif()
    # Native-tree part options. Here, AFTER the SPU_SOURCES properties above set them wholesale
    # (set_source_files_properties replaces COMPILE_DEFINITIONS / COMPILE_OPTIONS: flight 104's
    # first build lost HS_NT_NO_EV that way).
    if(_pv_native_srcs)
        # OFF (the PS5): drop the op-by-op checker's per-op thread-local test from the trees
        option(HS_PHYS_EV_HOOKS "Native trees keep the op-by-op checker hooks (HS_PHYS_NATIVE=2 + HS_PHYS_VERIFY)" ON)
        if(NOT HS_PHYS_EV_HOOKS)
            set_property(SOURCE ${_pv_native_srcs} APPEND PROPERTY COMPILE_DEFINITIONS HS_NT_NO_EV)
        endif()
        set(HS_PHYS_NT_LIGHT "" CACHE STRING "Native-tree part files to build at -O1")
        if(HS_PHYS_NT_LIGHT AND NOT MSVC)
            string(REPLACE "," ";" _nt_light "${HS_PHYS_NT_LIGHT}")
            foreach(s IN LISTS _pv_native_srcs)
                get_filename_component(_n "${s}" NAME)
                if(_n IN_LIST _nt_light)
                    set_property(SOURCE "${s}" APPEND PROPERTY COMPILE_OPTIONS "-O1")
                    message(STATUS "HS_PHYS_NT_LIGHT: ${_n} at -O1")
                endif()
            endforeach()
        endif()
    endif()
    # HS_SPU_RZ_IMAGES: generated SPU images built with SPU_FLOAT_RZ_IMAGE, so they can run
    # their single-precision floats natively with the host in round-toward-zero mode
    # (runtime/spu/spu_float_rz_x86.h). Inert unless SPU_FLOAT_RZ_IMAGES lists the image's id
    # at run time (and the native call trees of an image, hs_nt_<image>.c). Default: the FMOD mixer.
    set(HS_SPU_RZ_IMAGES "spu_33884ea3" CACHE STRING "Generated SPU images built for the native RZ float path")
    string(REPLACE "," ";" _rzimgs "${HS_SPU_RZ_IMAGES}")
    foreach(src IN LISTS SPU_GENERATED_SOURCES)
        foreach(pre IN LISTS _rzimgs)
            if(pre AND (src MATCHES "/${pre}[0-9a-f]*/spu_recomp\.c$" OR src MATCHES "/hs_nt_${pre}(_p[0-9]+|_tab)?\.c$"))
                set_property(SOURCE "${src}" APPEND PROPERTY COMPILE_DEFINITIONS SPU_FLOAT_RZ_IMAGE)
                message(STATUS "HS_SPU_RZ_IMAGES: ${src}")
            endif()
        endforeach()
    endforeach()
    # HS_SPU_IMAGE_OPTS: extra compile options (comma-separated) for the generated
    # SPU images whose directory starts with a prefix in HS_SPU_IMAGE_OPTS_IMAGES
    # (e.g. spu_33884ea3 = the FMOD mixer). Code generation only.
    set(HS_SPU_IMAGE_OPTS "" CACHE STRING "Extra compile options for some generated SPU images")
    set(HS_SPU_IMAGE_OPTS_IMAGES "" CACHE STRING "Image prefixes HS_SPU_IMAGE_OPTS applies to")
    if(HS_SPU_IMAGE_OPTS AND HS_SPU_IMAGE_OPTS_IMAGES)
        string(REPLACE "," ";" _o "${HS_SPU_IMAGE_OPTS}")
        string(REPLACE "," ";" _imgs "${HS_SPU_IMAGE_OPTS_IMAGES}")
        foreach(src IN LISTS SPU_GENERATED_SOURCES)
            foreach(pre IN LISTS _imgs)
                if(src MATCHES "/${pre}[0-9a-f]*/spu_recomp\\.c$")
                    set_property(SOURCE "${src}" APPEND PROPERTY COMPILE_OPTIONS ${_o})
                    message(STATUS "HS_SPU_IMAGE_OPTS ${_o}: ${src}")
                endif()
            endforeach()
        endforeach()
    endif()
endif()

# app.rc carries the icon, the version block and the manifest, and needs a
# resource compiler. Listing it as a source on a host that has none is not a
# link error, it is a "no rule to make" for a file nothing can consume.
if(WIN32 AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/app.rc")
    target_sources(${PROJECT_NAME} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/app.rc")
endif()

# The player builder makes the program's name and icon from the player's own disc and hands over the compiled
# resource (builder/hsbuild/appicon.py). Empty: none.
set(HS_APP_RES "" CACHE FILEPATH "Compiled Windows resource to link in (icon as number 1, version block)")
if(WIN32 AND HS_APP_RES AND EXISTS "${HS_APP_RES}")
    target_sources(${PROJECT_NAME} PRIVATE "${HS_APP_RES}")
    set_source_files_properties("${HS_APP_RES}" PROPERTIES EXTERNAL_OBJECT TRUE)
endif()

target_include_directories(${PROJECT_NAME} PRIVATE
    "${RECOMP_DIR}"                            # the generated ppu_recomp.h
    "${PS3RECOMP_DIR}/include"
    "${PS3RECOMP_DIR}/runtime/ppu"
    "${PS3RECOMP_DIR}/runtime/spu"
    "${PS3RECOMP_DIR}/runtime/memory"
    "${PS3RECOMP_DIR}/runtime/syscalls"
    "${PS3RECOMP_DIR}/runtime/platform"        # win32_compat.h and friends
    "${PS3RECOMP_DIR}/libs/video"
    "${CMAKE_CURRENT_SOURCE_DIR}"
)

target_link_libraries(${PROJECT_NAME} PRIVATE
    ps3recomp_runtime
)

# The runtime is C++, and on Apple also Objective-C. Letting CMake infer the
# link language from the generated C would leave the C++ standard library out.
set_target_properties(${PROJECT_NAME} PROPERTIES LINKER_LANGUAGE CXX)

# Windows system import libraries. dbghelp symbolizes crash-handler addresses
# against the PDB, user32 and gdi32 are what the backend's window and its GDI
# present are made of, and winmm is timeBeginPeriod. None of the four names
# anything a POSIX linker can find; the D3D12 backend's own imports come in
# through the #pragma comment(lib) in libs/video/rsx_d3d12_backend.c.
if(WIN32)
    target_link_libraries(${PROJECT_NAME} PRIVATE
        dbghelp
        user32
        gdi32
        winmm
    )
endif()

# ---------------------------------------------------------------------------
# Compiler-specific flags
# ---------------------------------------------------------------------------
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(${PROJECT_NAME} PRIVATE
        -Wall -Wextra -Wno-unused-parameter
        -fno-strict-aliasing
        # The lift spells PPC arithmetic as signed C arithmetic, which must wrap;
        # without this, clang exploits overflow UB (e.g. folds "x*x < 0" to false).
        -fwrapv
        # The target-wide -O1 the SPU note above relies on, for a build whose
        # configuration sets no optimisation level (no CMAKE_BUILD_TYPE, or one
        # CMake has no defaults for). Without it every lifted PPU TU compiled at
        # -O0: each static inline helper (ppc_rlw64, vmx_w, vm_read32_inl) is a
        # real call that spills to the stack, and those calls were most of the
        # PPU thread's profile. -O1 keeps the huge TUs' build time sane. Debug
        # and the optimised configurations keep their own levels.
        $<$<NOT:$<CONFIG:Debug,Release,RelWithDebInfo,MinSizeRel>>:-O1>
    )
elseif(MSVC)
    target_compile_options(${PROJECT_NAME} PRIVATE
        /W3 /wd4100 /wd4244 /wd4267
        /Zc:__cplusplus         # report correct __cplusplus value
        # ppu_recomp.h defines PPU_FENCE, the lowering of the guest's
        # sync/lwsync/eieio/isync, and in C that is <stdatomic.h>. The lifter
        # writes C++ by default, but --single-file writes ppu_recomp.c, and a
        # port that took it would not compile without this. The runtime's own
        # build already carries the same flag for the same reason.
        /experimental:c11atomics
    )
    target_compile_definitions(${PROJECT_NAME} PRIVATE
        _CRT_SECURE_NO_WARNINGS
    )
endif()

# The lifted translation units are machine-generated and can run to hundreds of
# thousands of lines each, so they get their own flags:
#
#   - warnings off. They are about generated code and nobody will act on them,
#     and at this volume they bury the diagnostics that matter.
#   - no floating-point contraction. arm64 fuses a multiply and an add by
#     default; a PPC fmadd is spelt as one where the lifter means one.
#   - /bigobj on MSVC. A single lifted file routinely passes the 65,536-section
#     limit of the default object format.
#   - /GS- and /Zc:tlsGuards- on MSVC (HS_LIFTED_LEAN, default ON): no stack
#     cookie per function, and no TLS init guard on the g_trampoline_fn access
#     at every call site (~105k). The lifted files define no thread_local of
#     their own and no buffers a cookie would protect; the runtime keeps both.
#     Generated code identical in behaviour.
option(HS_LIFTED_LEAN "Lifted PPU files: /GS- /Zc:tlsGuards-" ON)
if(MSVC)
    if(HS_LIFTED_LEAN)
        set(_lift_lean ";/GS-;/Zc:tlsGuards-")
    else()
        set(_lift_lean "")
    endif()
    set_source_files_properties(${RECOMP_SOURCES} PROPERTIES
        COMPILE_OPTIONS "/w;/bigobj${_lift_lean}")
else()
    set_source_files_properties(${RECOMP_SOURCES} PROPERTIES
        COMPILE_OPTIONS "-w;-ffp-contract=off")
endif()
# PORT_RECOMP_OPT (e.g. -Os): extra compile options for the lifted sources only,
# after the build type's own (the last -O wins). The lifted code is ~228 MB of
# machine code on the PS5; this tests whether its size against the PS5's small
# caches is what makes it slow there.
set(PORT_RECOMP_OPT "" CACHE STRING "Extra compile options for the lifted sources")
if(PORT_RECOMP_OPT)
    separate_arguments(_recomp_opt UNIX_COMMAND "${PORT_RECOMP_OPT}")
    set_property(SOURCE ${RECOMP_SOURCES} APPEND PROPERTY COMPILE_OPTIONS ${_recomp_opt})
    message(STATUS "Lifted sources:  extra options ${PORT_RECOMP_OPT}")
endif()

# ---------------------------------------------------------------------------
# Build extensions (optional; see cmake/PortExtensions.cmake)
# ---------------------------------------------------------------------------
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PortExtensions.cmake")
port_apply_extensions(${PROJECT_NAME})

# ---------------------------------------------------------------------------
# Install
# ---------------------------------------------------------------------------
install(TARGETS ${PROJECT_NAME} RUNTIME DESTINATION bin)

# ---------------------------------------------------------------------------
# The window launcher (macOS)
# ---------------------------------------------------------------------------
# A title that replaces its executable (sys_game_process_exitspawn, done by a
# port as an exec) loses its window with the old process image. The launcher
# holds the window for the whole session instead: it runs the port with
# PS3RECOMP_HOST_SURFACES set, the Metal backend renders into IOSurfaces it
# shares (libs/video/rsx_host_surface.h), and the image an exec brings up
# attaches to the same window again. One Objective-C file and no runtime
# library, so it builds in seconds:
#
#   ./MyGameRecomp_window [--title T] [--size WxH] -- ./MyGameRecomp <args>
if(APPLE)
    enable_language(OBJC)
    add_executable(${PROJECT_NAME}_window "${PS3RECOMP_DIR}/tools/host_window/host_window.m")
    target_include_directories(${PROJECT_NAME}_window PRIVATE "${PS3RECOMP_DIR}/libs/video")
    target_compile_definitions(${PROJECT_NAME}_window PRIVATE HOST_WINDOW_TITLE="${PROJECT_NAME}")
    target_compile_options(${PROJECT_NAME}_window PRIVATE -fobjc-arc -Wall -Wextra -Wno-unused-parameter)
    target_link_libraries(${PROJECT_NAME}_window PRIVATE
        "-framework AppKit" "-framework Metal" "-framework QuartzCore" "-framework IOSurface")
    install(TARGETS ${PROJECT_NAME}_window RUNTIME DESTINATION bin)
endif()

# HS_NO_SLP: sources built without clang's SLP vectorizer, a ;-list of regular expressions on the source's path (without .c).
# The native SPU call trees are vector code already, and in their giant functions that one step takes nearly all of the
# compile time: hs_nt_spu_71a901c9_p00.c on the PS5's clang 6547 s with it, 147 s without (docs/ps5_build_time_2026-12-23.md).
# The same results, but not the same speed: on 2-2 the Havok trees that run took 6% longer without it (small hot ones up to
# 34%), the animation job's 5 to 7%. So name only trees that the build does not run (HS_PHYS_NT_IDLE, HS_ANIM_NT_IDLE).
# Empty = none (as before).
set(HS_NO_SLP "" CACHE STRING "Sources (regular expressions) built with -fno-slp-vectorize")
if(HS_NO_SLP AND NOT (MSVC AND NOT CMAKE_C_COMPILER_ID MATCHES "Clang"))
    get_target_property(_ns_srcs ${PROJECT_NAME} SOURCES)
    list(REMOVE_DUPLICATES _ns_srcs)
    set(_ns_n 0)
    foreach(_ns_s IN LISTS _ns_srcs)
        foreach(_ns_p IN LISTS HS_NO_SLP)
            if(_ns_s MATCHES "${_ns_p}\\.c$")
                if(MSVC)
                    set_property(SOURCE "${_ns_s}" APPEND PROPERTY COMPILE_OPTIONS "/clang:-fno-slp-vectorize")
                else()
                    set_property(SOURCE "${_ns_s}" APPEND PROPERTY COMPILE_OPTIONS "-fno-slp-vectorize")
                endif()
                math(EXPR _ns_n "${_ns_n} + 1")
                break()
            endif()
        endforeach()
    endforeach()
    message(STATUS "HS_NO_SLP: ${_ns_n} sources without the SLP vectorizer")
endif()

# scripts/keep_mtime.py, second half (see ps3recomp_generate_spu above): must stay the last thing here.
if(PORT_ENABLE_SPU AND PORT_SPU_INPUTS AND HS_KEEP_GEN_MTIME)
    execute_process(COMMAND "${Python3_EXECUTABLE}" -X utf8 "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/keep_mtime.py" restore
                            "${CMAKE_CURRENT_BINARY_DIR}/generated_spu" "${CMAKE_CURRENT_BINARY_DIR}/generated_spu_mtime.json"
                    OUTPUT_VARIABLE _km_out ERROR_VARIABLE _km_err)
    string(STRIP "${_km_out}${_km_err}" _km_out)
    message(STATUS "${_km_out}")
endif()
