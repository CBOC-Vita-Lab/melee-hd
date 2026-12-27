cmake_minimum_required(VERSION 3.25)
project(melee_host32 LANGUAGES C CXX)
set(ROOT ${CMAKE_CURRENT_SOURCE_DIR}/..)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 20)
if (NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif ()
set(MELEE_AUTOINIT "-ftrivial-auto-var-init=zero" CACHE STRING "auto var init mode for the game TUs (experiments: uninitialized | pattern)")
set(MELEE_HOST_OPT "-O2" CACHE STRING "optimisation flags for Release (determinism experiments: -O3)")
set(CMAKE_C_FLAGS_RELEASE "${MELEE_HOST_OPT} -DNDEBUG")
set(CMAKE_CXX_FLAGS_RELEASE "${MELEE_HOST_OPT} -DNDEBUG")

# ---- GX boundary selection (see "GX boundary" in host/README.md) ---------------------------------------------------------
# "stub" (counting no-op library, default), "sdk" (the retail GX SDK driving vgx: host/gxsdk) or "external" (a real GX path; the
# include file must define a target `melee_host_gx` exporting the same GX symbols plus the host_gx_* hooks listed in gx/gx_stub.cpp).
set(MELEE_HOST_GX "stub" CACHE STRING "GX backend: stub | sdk | external")
set(MELEE_HOST_GX_CMAKE "" CACHE FILEPATH "CMake file defining target melee_host_gx (MELEE_HOST_GX=external)")
# sdk = external with host/gxsdk/gxsdk.cmake: the retail GX SDK (sdk-gx) drives vgx. MELEE_HOST_GX_BACKEND picks vgx's back end:
# gl (GLES2 on EGL; x86-64 + Mesa) or null (no GPU: counts the SDK + front-end cost; the armhf/qemu variant).
set(MELEE_HOST_GX_BACKEND "" CACHE STRING "sdk only: gl | null (default: gl on a 64-bit host, null on a 32-bit one)")
if (MELEE_HOST_GX STREQUAL "sdk")
    set(MELEE_HOST_GX external)
    set(MELEE_HOST_GX_CMAKE ${CMAKE_CURRENT_SOURCE_DIR}/gxsdk/gxsdk.cmake)
    set(MELEE_HOST_GXSDK ON)
endif ()


# Reuse the game source list (checked against the manifest by the root build).
set(CMAKE_CURRENT_SOURCE_DIR_SAVE ${CMAKE_CURRENT_SOURCE_DIR})
file(GLOB_RECURSE GAME_SOURCES CONFIGURE_DEPENDS ${ROOT}/src/melee/*.c ${ROOT}/src/sysdolphin/*.c)
list(APPEND GAME_SOURCES ${ROOT}/src/pc/vtxarray.c ${ROOT}/src/pc/widescreen.c)
list(FILTER GAME_SOURCES EXCLUDE REGEX "baselib/debugconsole_main\\.c$")

set(MELEE_HOST_FPX "" CACHE STRING "extra FP flags, placed AFTER -fno-fast-math (which resets -fno-math-errno)")
separate_arguments(MELEE_HOST_FPX_LIST UNIX_COMMAND "${MELEE_HOST_FPX}")
set(MELEE_FP_FLAGS -ffp-contract=off -fno-fast-math ${MELEE_HOST_FPX_LIST})
add_library(melee_game STATIC ${GAME_SOURCES})
target_include_directories(melee_game PUBLIC ${ROOT}/extern/aurora/include ${ROOT}/src ${ROOT}/src/sdk_include ${ROOT}/sdk-gx/include
    ${ROOT}/vgx/include)   # port/melee_ab.h
target_compile_definitions(melee_game PUBLIC TARGET_PC=1 MELEE_PC=1 MELEE_HOST32=1)
if (MELEE_HOST_GXSDK)
    # The retail SDK's 3-argument GXSetArray must not be reachable from the game's 5-argument GXSETARRAY (aurora header):
    # rename the aurora identifier; host_aurora_GXSetArray (gxsdk/host_gx_sdk.cpp) forwards and records the byte order.
    target_compile_definitions(melee_game PUBLIC MELEE_HOST_GXSDK=1 GXSetArray=host_aurora_GXSetArray)
endif ()
target_compile_options(melee_game PRIVATE
        -fpermissive -Wno-all -Wno-extra
        -Werror=int-conversion -Werror=implicit-function-declaration -Werror=incompatible-pointer-types
        -fno-strict-aliasing -fwrapv ${MELEE_FP_FLAGS}
        -fno-builtin-sinf -fno-builtin-cosf -fno-builtin-tanf -fno-builtin-atanf
        ${MELEE_AUTOINIT} -fsigned-char
        -fexec-charset=CP932 -Wno-scalar-storage-order -fPIC
        -include ${ROOT}/src/pc/compat.h)

option(MELEE_HOST_PAD_NOP "define MELEE_PAD_STACK_NOP=1 for the game TUs (as the Vita build does)" OFF)
if (MELEE_HOST_PAD_NOP)
    target_compile_definitions(melee_game PRIVATE MELEE_PAD_STACK_NOP=1)
endif ()
set(MELEE_NOINIT_TUS "" CACHE STRING "semicolon list of game source path suffixes built with -ftrivial-auto-var-init=uninitialized")
set(MELEE_O3_TUS "" CACHE STRING "semicolon list of game source path suffixes built with -O3 -fno-trapping-math")
string(REPLACE "," ";" MELEE_O3_TUS "${MELEE_O3_TUS}")
string(REPLACE "," ";" MELEE_NOINIT_TUS "${MELEE_NOINIT_TUS}")
foreach (t ${MELEE_O3_TUS})
    set_source_files_properties(${ROOT}/${t} TARGET_DIRECTORY melee_game PROPERTIES COMPILE_OPTIONS "-O3;-fno-trapping-math")
endforeach ()
set(MELEE_NOINIT_MODE "uninitialized" CACHE STRING "auto-var-init mode for MELEE_NOINIT_TUS (uninitialized | pattern | zero)")
foreach (t ${MELEE_NOINIT_TUS})
    set_source_files_properties(${ROOT}/${t} TARGET_DIRECTORY melee_game PROPERTIES COMPILE_OPTIONS -ftrivial-auto-var-init=${MELEE_NOINIT_MODE})
endforeach ()

# ---- host services -----------------------------------------------------------------------------
set(H ${CMAKE_CURRENT_SOURCE_DIR})
if (MELEE_HOST_GX STREQUAL "stub")
    add_library(melee_host_gx STATIC ${H}/gx/gx_stub.cpp ${H}/gx/gx_stub_gen.cpp)
elseif (MELEE_HOST_GX STREQUAL "external")
    if (NOT MELEE_HOST_GX_CMAKE)
        message(FATAL_ERROR "MELEE_HOST_GX=external needs -DMELEE_HOST_GX_CMAKE=<file defining melee_host_gx>")
    endif ()
    include(${MELEE_HOST_GX_CMAKE})
else ()
    message(FATAL_ERROR "MELEE_HOST_GX must be stub, sdk or external")
endif ()
target_include_directories(melee_host_gx PUBLIC ${ROOT}/extern/aurora/include ${ROOT}/src)
target_compile_definitions(melee_host_gx PUBLIC TARGET_PC=1 MELEE_PC=1 MELEE_HOST32=1)

# aurora's matrix library (plain C, no dependencies), with melee-pc's trig routing.
set(AUR ${ROOT}/extern/aurora/lib/dolphin)
add_library(host_mtx STATIC ${AUR}/mtx/mtx.c ${AUR}/mtx/mtxstack.c ${AUR}/mtx/mtxvec.c
        ${AUR}/mtx/mtx44.c ${AUR}/mtx/vec.c ${AUR}/mtx/quat.c)
target_include_directories(host_mtx PUBLIC ${ROOT}/extern/aurora/include)
target_compile_definitions(host_mtx PUBLIC TARGET_PC=1 MELEE_PC=1)
target_compile_options(host_mtx PRIVATE ${MELEE_FP_FLAGS} -fsigned-char
        -fno-builtin-sinf -fno-builtin-cosf -fno-builtin-tanf -fno-builtin-atanf
        -include ${ROOT}/src/pc/libm/pc_trig.h)

# melee-pc platform files that have no aurora/SDL dependency beyond what host/shim covers.
set(PC ${ROOT}/src/pc)
add_library(host_pc STATIC
        ${PC}/net_sfx.c ${PC}/os.c ${PC}/audio.c ${PC}/misc.c ${PC}/region.c ${PC}/discfont.c
        ${PC}/stb_vorbis.c ${PC}/version.cpp
        ${PC}/libm/pc_atanf.c ${PC}/libm/pc_cosdf.c ${PC}/libm/pc_cosf.c ${PC}/libm/pc_perturb.c
        ${PC}/libm/pc_rem_pio2_large.c ${PC}/libm/pc_rem_pio2f.c ${PC}/libm/pc_sindf.c
        ${PC}/libm/pc_sinf.c ${PC}/libm/pc_tandf.c ${PC}/libm/pc_tanf.c)
if (NOT MELEE_HOST_GXSDK)
    # aurora's missing-GX shims (GXSetDrawSync, GXAbortFrame, ...): the retail SDK defines the real ones.
    target_sources(host_pc PRIVATE ${PC}/gx.c)
endif ()
set_source_files_properties(${PC}/version.cpp PROPERTIES COMPILE_DEFINITIONS MELEE_APP_VERSION="host32")
target_include_directories(host_pc PUBLIC ${H}/shim ${ROOT}/extern/aurora/include ${ROOT}/src ${ROOT}/src/sdk_include)
target_compile_definitions(host_pc PUBLIC TARGET_PC=1 MELEE_PC=1 MELEE_HOST32=1 _GNU_SOURCE)
if (MELEE_HOST_GXSDK)
    target_compile_definitions(host_pc PUBLIC MELEE_HOST_GXSDK=1)
endif ()
target_compile_options(host_pc PRIVATE -fpermissive -Wno-all -Wno-extra ${MELEE_FP_FLAGS} -fsigned-char
        -fno-builtin-sinf -fno-builtin-cosf -fno-builtin-tanf -fno-builtin-atanf
        -Wno-scalar-storage-order -fexec-charset=CP932 -include ${ROOT}/src/pc/compat.h)

add_library(host_os STATIC ${H}/os/OSAlloc.cpp)
# Sanitizer builds: cmake -DMELEE_HOST_ASAN=ON -DMELEE_HOST_OPT="-O1 -g -fsanitize=address,undefined ..."
# -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined". Adds heap / object-pool poisoning.
if (MELEE_HOST_ASAN)
    target_compile_definitions(melee_game PRIVATE MELEE_HOST_ASAN=1)
    target_compile_definitions(host_os PRIVATE MELEE_HOST_ASAN=1)
    set_source_files_properties(${H}/os/OSAlloc.cpp PROPERTIES COMPILE_OPTIONS -fno-sanitize=address)
endif ()
target_include_directories(host_os PRIVATE ${H}/os)
target_link_libraries(host_os PUBLIC host_pc)

# Executable name: melee_host32 on a 32-bit target, melee_host64 on a 64-bit one (native x86-64); the GX SDK variant appends _gx.
set(HOST_EXE melee_host32)
if (CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(HOST_EXE melee_host64)
endif ()
if (MELEE_HOST_GXSDK)
    set(HOST_EXE ${HOST_EXE}_gx)
endif ()
# Online netplay (platforms/vita-hd/net): the vendored VLink / NpNet stack, the hub (session driver + pc_lan_*), the service client (oc_*, hdsvc_*).
# The host build uses the plain-HTTP client and POSIX UDP (no mbedtls, no ad hoc radio); the Vita build compiles the same files through
# platforms/vita-hd/src/hdnet_*_unit.cpp and hdnet_net_*.cpp wrappers.
set(NETD ${ROOT}/platforms/vita-hd/net)
set(HDNET_ONLINE_SOURCES
        ${NETD}/hdnet_hub.cpp ${NETD}/hdnet_tx_vlink.cpp ${NETD}/hdnet_auth.cpp ${NETD}/hdsvc.cpp ${NETD}/hdnet_port_log.cpp
        ${NETD}/vlink/vlink.cpp ${NETD}/vlink/vlink_udp.cpp ${NETD}/vlink/vlink_online.cpp ${NETD}/vlink/np_glue.cpp
        ${NETD}/vlink/np_https.cpp ${NETD}/vlink/np_https_sys.cpp ${NETD}/vlink/np_keyboard_host.cpp
        ${NETD}/vlink/online/np_net.cpp ${NETD}/vlink/online/np_crypto.cpp ${NETD}/vlink/online/np_hash.cpp ${NETD}/vlink/online/np_turn.cpp
        ${NETD}/vlink/online/np_stun.cpp ${NETD}/vlink/online/np_peer.cpp ${NETD}/vlink/online/np_online.cpp ${NETD}/vlink/online/np_fault.cpp
        ${NETD}/vlink/online/np_signal_fake.cpp ${NETD}/vlink/online/np_signal_http.cpp ${NETD}/vlink/online/np_http.cpp
        ${NETD}/vlink/online/np_http_plain.cpp ${NETD}/vlink/online/np_udp_posix.cpp ${NETD}/vlink/online/np_upnp.cpp ${NETD}/vlink/online/np_natpmp.cpp)
set_source_files_properties(${NETD}/vlink/online/third_party/monocypher/monocypher.c PROPERTIES LANGUAGE C)
list(APPEND HDNET_ONLINE_SOURCES ${NETD}/vlink/online/third_party/monocypher/monocypher.c)
add_executable(${HOST_EXE}
        ${H}/src/host_main.c ${H}/src/host_os.cpp ${H}/src/host_dvd.c ${H}/src/host_vi.c
        ${H}/src/host_pad.c ${H}/src/host_card.c ${H}/src/host_misc.c ${H}/src/host_state.c
        ${H}/src/host_card_gen.cpp ${H}/src/host_pc_gen.cpp ${H}/src/host_phase.c ${H}/src/host_tour.c
        ${H}/src/host_bootui.c ${ROOT}/platforms/vita-hd/src/bootui.c
        ${H}/src/host_options_glue.c ${ROOT}/platforms/vita-hd/src/options.c ${ROOT}/platforms/vita-hd/src/hdset.c
        ${ROOT}/platforms/vita-hd/src/core3_anim.c
        ${ROOT}/platforms/vita-hd/net/hdnet_core.cpp ${ROOT}/platforms/vita-hd/net/hdnet_tx_udp.cpp ${ROOT}/platforms/vita-hd/net/hdnet_game.c
        ${HDNET_ONLINE_SOURCES})
target_include_directories(${HOST_EXE} PRIVATE ${ROOT}/platforms/vita-hd/src ${ROOT}/platforms/vita-hd/net ${ROOT}/platforms/vita-hd/net/vlink ${ROOT}/platforms/vita-hd/net/vlink/online)
# HD Settings: the platform's own option store and bridge, built for the host (settings.bin under MELEE_HD_ROOT, in the container)
set_source_files_properties(${ROOT}/platforms/vita-hd/src/options.c ${ROOT}/platforms/vita-hd/src/hdset.c ${H}/src/host_options_glue.c
        PROPERTIES INCLUDE_DIRECTORIES "${ROOT}/platforms/vita-hd/src;${ROOT}/vgx/include;${ROOT}/src"
                   COMPILE_DEFINITIONS "MELEE_HD_ROOT=\"/tmp/melee-hd-host\"")
target_compile_definitions(${HOST_EXE} PRIVATE _GNU_SOURCE)
if (MELEE_HOST_GXSDK)
    target_compile_definitions(${HOST_EXE} PRIVATE MELEE_HOST_GXSDK=1)
endif ()
target_include_directories(${HOST_EXE} PRIVATE ${ROOT}/extern/aurora/include ${ROOT}/src ${ROOT}/src/sdk_include ${H}/src ${H}/shim ${ROOT}/platforms/vita-hd/src)
target_compile_options(${HOST_EXE} PRIVATE -fpermissive -Wno-all ${MELEE_FP_FLAGS} -fsigned-char)
target_link_libraries(${HOST_EXE} PRIVATE melee_game host_os host_pc host_mtx melee_host_gx m pthread)
# MEM1 is mapped below 4 GB at run time; the image itself is non-PIE like the desktop build.
target_link_options(${HOST_EXE} PRIVATE -no-pie -Wl,--gc-sections -Wl,--wrap=HSD_GObj_RunProcs -Wl,--wrap=HSD_GObj_80390FC0
        -Wl,--wrap=pc_os_yield -Wl,--wrap=pc_boot_scene -Wl,--wrap=gm_801A4B88 -Wl,--wrap=gm_801B0730 -Wl,--wrap=gm_LoadAnnouncer -Wl,--wrap=db_GetCurrentlySelectedPokemon
        -Wl,-T,${ROOT}/src/pc/melee_state.ld)

# Self-test of the host services (no game, no disc).
add_executable(melee_host32_selftest tests/host_selftest.c
        ${H}/src/host_os.cpp ${H}/src/host_dvd.c ${H}/src/host_vi.c ${H}/src/host_pad.c
        ${H}/src/host_card.c ${H}/src/host_card_gen.cpp ${H}/src/host_pc_gen.cpp ${H}/src/host_lan_stub.cpp)
target_include_directories(melee_host32_selftest PRIVATE ${H}/src ${H}/shim ${ROOT}/extern/aurora/include ${ROOT}/src)
target_compile_definitions(melee_host32_selftest PRIVATE _GNU_SOURCE TARGET_PC=1 MELEE_PC=1 MELEE_HOST32=1)
target_compile_options(melee_host32_selftest PRIVATE -fsigned-char)
target_link_libraries(melee_host32_selftest PRIVATE host_os host_pc melee_host_gx m pthread)
target_link_options(melee_host32_selftest PRIVATE -no-pie)

# SDK variant only: the sdk-gx synthetic scene driven through the game's (aurora-header) ABI and the host OS layer.
if (MELEE_HOST_GXSDK)
    add_executable(melee_host_gx_scene tests/host_gx_scene.c
            ${H}/src/host_os.cpp ${H}/src/host_dvd.c ${H}/src/host_vi.c ${H}/src/host_pad.c
            ${H}/src/host_card.c ${H}/src/host_card_gen.cpp ${H}/src/host_pc_gen.cpp ${H}/src/host_lan_stub.cpp)
    target_include_directories(melee_host_gx_scene PRIVATE ${H}/src ${H}/shim ${ROOT}/extern/aurora/include ${ROOT}/src ${ROOT}/sdk-gx/include)
    target_compile_definitions(melee_host_gx_scene PRIVATE _GNU_SOURCE TARGET_PC=1 MELEE_PC=1 MELEE_HOST32=1 MELEE_HOST_GXSDK=1 GXSetArray=host_aurora_GXSetArray)
    target_compile_options(melee_host_gx_scene PRIVATE -fsigned-char -fpermissive -w)
    target_link_libraries(melee_host_gx_scene PRIVATE host_os host_pc host_mtx melee_host_gx m pthread)
    target_link_options(melee_host_gx_scene PRIVATE -no-pie)
endif ()
