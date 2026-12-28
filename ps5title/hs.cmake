# Heavenly Sword (recompiled) for the PS5 -- the title's program (included by
# ps5/CMakeLists.txt in place of the template's samples / RPCS3).
#
# The entry, hs/title_main.cpp, joins the title's objects; the link takes the
# port's two archives as ~/hs-ps5/build leaves them
# (HS-clean/scripts/ps5/build_port.sh): libMyGameRecomp.a (main.cpp as
# hs_port_main, the lifted PPU and SPU code, the port's extensions) and
# libps3recomp_runtime.a, as one group (they refer to each other both ways).
# hs_paths.cmake (written by scripts/ps5/title_setup.sh): HS_REPO, HS_PS5_BUILD.
include(${CMAKE_CURRENT_LIST_DIR}/hs_paths.cmake)
target_sources(samples PRIVATE ${ROOT}/hs/title_main.cpp)
target_compile_definitions(samples PRIVATE PS5_TITLE_MAIN)
if(HS_BUILD_STAMP)
	set_source_files_properties(${ROOT}/hs/title_main.cpp PROPERTIES COMPILE_DEFINITIONS "HS_BUILD_STAMP=\"${HS_BUILD_STAMP}\"")
endif()
# stb_image comes once, from the port (whole-archive); the template's glTF loader uses it
target_compile_definitions(samples PRIVATE PS5_STB_IMAGE_ELSEWHERE)
target_include_directories(samples PRIVATE ${HS_REPO}/ps3recomp/include)

# hs_paths.cmake may name the port build, glslang and the link order itself (the player builder);
# otherwise they sit where the WSL scripts put them
if(NOT DEFINED HS_PORT_BUILD)
	set(HS_PORT_BUILD ${HS_PS5_BUILD}/build)
endif()
if(NOT DEFINED HS_GLSLANG_DIR)
	set(HS_GLSLANG_DIR ${HS_PS5_BUILD}/glslang-install)
endif()
set(hs_build ${HS_PORT_BUILD})
# glslang with the HLSL front end (scripts/ps5/build_glslang.sh ps5): the
# runtime translates the game's shaders with it; an archive carries no link deps
set(hs_glslang_libs)
foreach(l glslang SPIRV glslang-default-resource-limits MachineIndependent OSDependent GenericCodeGen)
	list(APPEND hs_glslang_libs ${HS_GLSLANG_DIR}/lib/lib${l}.a)
endforeach()
set(hs_archives ${hs_build}/libMyGameRecomp.a ${hs_build}/ps3recomp_sdk/libps3recomp_runtime.a)
foreach(a ${hs_archives})
	if(NOT EXISTS ${a})
		message(FATAL_ERROR "the port is not built for the PS5: ${a} (run HS-clean/scripts/ps5/build_port.sh)")
	endif()
endforeach()

# libc names the console lacks, bound to the platform layer's ps5_<name>
# (as rpcs3/rpcs3.cmake does); grown from the native tool's complaints.
#   sbrk: ppu_loader's guest-pointer trap asks sbrk(0); tmpfile: ppu_fs's container copy
#   isatty: stdio's line buffering check
#   pathconf: glslang (libc++ std::filesystem)
set(HS_PS5_LIBC_BIND sbrk tmpfile isatty pathconf)
set(hs_libc_bindings)
foreach(name ${HS_PS5_LIBC_BIND})
	list(APPEND hs_libc_bindings --defsym=${name}=ps5_${name})
endforeach()
# Weak references nothing defines (thread_local init functions and the like):
# address 0, as rpcs3.cmake does.
set(hs_weak_undefined)
foreach(name ${HS_PS5_WEAK_ZERO})
	list(APPEND hs_weak_undefined --defsym=${name}=0)
endforeach()
set(hs_local_map ${CMAKE_BINARY_DIR}/hs-local.map)
set(hs_local_names)
foreach(flag ${hs_libc_bindings} ${hs_weak_undefined})
	string(REGEX REPLACE "^--defsym=([^=]+)=.*$" "\\1" name "${flag}")
	string(APPEND hs_local_names "        ${name};\n")
endforeach()
# the clock wrapper too: the converter refuses a title that exports anything
string(APPEND hs_local_names "        __wrap_clock_gettime;\n")
string(APPEND hs_local_names "        __wrap___emutls_get_address;\n")
string(APPEND hs_local_names "        ps3_log_drain;\n")
string(APPEND hs_local_names "        __wrap_memcmp;\n")
string(APPEND hs_local_names "        __wrap_sceVideoOutSubmitFlip;\n")
file(WRITE ${hs_local_map} "{\n    local:\n${hs_local_names}};\n")

# The port's archive whole: its extensions (hs_defaults.cpp's settings, the HLE
# NID table, the port_extension registrations) register themselves from static
# initialisers nothing references, and a plain archive link dropped them -- the
# first boot ran with no defaults (the legacy RSX path) and 30 unresolved NIDs.
set(PS5_TITLE_LINK_INPUTS --start-group --whole-archive ${hs_build}/libMyGameRecomp.a --no-whole-archive
	${hs_build}/ps3recomp_sdk/libps3recomp_runtime.a ${hs_glslang_libs} --end-group
	${hs_libc_bindings} ${hs_weak_undefined} --version-script ${hs_local_map}
	# every clock_gettime in the port and the SDK reaches title_main.cpp's
	# __wrap_clock_gettime (the cycle-counter clock, HS_TSC_CLOCK)
	--wrap=clock_gettime
	# every flip the graphics library hands to the display (hs_vblank.h, HS_PACE_LOG)
	--wrap=sceVideoOutSubmitFlip
	# every emulated-TLS access reaches title_main.cpp's census (flight 41, HS_TLSCOUNT)
	--wrap=__emutls_get_address
	# every memory compare of the program (HS_MEMCMP, ps3recomp/runtime/platform/fast_memcmp.c)
	--wrap=memcmp
	# every pthread object made or destroyed reaches title_main.cpp's census
	# (flight 62, HS_PTHREAD_WATCH): the PS5 ran out of thread-library memory
	--wrap=pthread_mutex_init
	--wrap=pthread_mutex_destroy
	--wrap=pthread_mutex_lock
	--wrap=pthread_mutex_trylock
	--wrap=pthread_cond_init
	--wrap=pthread_cond_destroy
	--wrap=pthread_cond_wait
	--wrap=pthread_cond_timedwait
	--wrap=pthread_cond_signal
	--wrap=pthread_cond_broadcast
	--wrap=pthread_rwlock_init
	--wrap=pthread_rwlock_destroy
	--wrap=pthread_rwlock_rdlock
	--wrap=pthread_rwlock_wrlock
	--wrap=pthread_attr_init
	--wrap=pthread_attr_destroy
	--wrap=pthread_mutexattr_init
	--wrap=pthread_mutexattr_destroy
	--wrap=pthread_condattr_init
	--wrap=pthread_condattr_destroy
	--wrap=pthread_key_create
	--wrap=pthread_key_delete)
# The hot functions first, packed together (flight 18): a link order from the
# PS5 sampling profiles (scripts/ps5/hot_order.py; the objects are built with
# -ffunction-sections). The list names lifted functions, so it lives in the
# git-ignored run/ folder; without it the link order is the default one.
if(NOT DEFINED HS_HOT_ORDER)
	set(HS_HOT_ORDER ${HS_REPO}/run/ps5-flights/hot-order.txt)
endif()
set(hs_hot_order ${HS_HOT_ORDER})
if(EXISTS ${hs_hot_order})
	list(APPEND PS5_TITLE_LINK_INPUTS --symbol-ordering-file=${hs_hot_order} --no-warn-symbol-ordering)
	message(STATUS "Heavenly Sword: link order ${hs_hot_order}")
endif()
set(PS5_TITLE_LINK_DEPENDS ${hs_archives})
message(STATUS "Heavenly Sword: linking ${hs_archives}")
