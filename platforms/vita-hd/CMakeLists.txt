# SPDX-License-Identifier: GPL-3.0-or-later
# Melee HD, PS Vita platform layer (platforms/vita-hd).  Builds libmelee_vita_platform.a, the OS/DVD/PAD/CARD/VI/AX/THP services, and (when the game
# and the renderer are provided) the VPK.  This file has NOT been run against a real VitaSDK: the container it was written in has none.
# Syntax of every source was checked with tests/syntax_check.sh; logic with tests/run_tests.sh.
#
# Configure (VitaSDK GCC):
#   cmake -S platforms/vita-hd -B build-vita -DCMAKE_TOOLCHAIN_FILE=$VITASDK/share/vita.toolchain.cmake -DCMAKE_BUILD_TYPE=Release
# Configure (clang, the way Galaxy builds):
#   cmake -S platforms/vita-hd -B build-vita -DCMAKE_TOOLCHAIN_FILE=platforms/vita-hd/cmake/clang-vita-toolchain.cmake -DVITASDK=$VITASDK
# With the game + renderer (the integration step):
#   -DMELEE_HD_GAME_LIB=<path to libmelee_game.a>  -DMELEE_HD_RENDERER_LIBS="<libvgx_host.a;libvitaGL.a;...>"
cmake_minimum_required(VERSION 3.16)

if(NOT CMAKE_TOOLCHAIN_FILE AND DEFINED ENV{VITASDK})
  set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "VitaSDK toolchain")
endif()

project(melee_hd_vita LANGUAGES C CXX ASM)

set(MELEE_HD_REPO "${CMAKE_CURRENT_LIST_DIR}/../.." CACHE PATH "melee-hd repository root")
option(MELEE_HD_GAME_COMPAT "build compat.c (Exception_*/hsd_* stubs) -- turn off when sdk/dolphin already provides them" ON)
option(MELEE_HD_TURBOJPEG "link libturbojpeg as the software fallback of jpeg_hw.c" OFF)
set(MELEE_HD_GAME_LIB "" CACHE FILEPATH "the decomp game archive (src/melee, src/sysdolphin, sdk/dolphin without the services replaced here)")
set(MELEE_HD_RENDERER_LIBS "" CACHE STRING "link point: the vgx host + vitaGL (from the gx-glue library); must define the symbols in src/vita_renderer_link.h")
set(MELEE_HD_TITLE_ID "MLHD00001" CACHE STRING "Vita title id (9 characters)")
# One version source: the repository's VERSION file (vMAJOR.MINOR.PATCH, as the root CMakeLists.txt; MELEE_VERSION in the environment wins).
# Bubble APP_VER: MAJOR.MINOR PATCH -> "MM.mp" (v1.0.0 -> 01.00, v1.2.3 -> 01.23), the same rule as build-hd/hd-link.sh.
file(STRINGS "${MELEE_HD_REPO}/VERSION" _mlh_version LIMIT_COUNT 1)
if(DEFINED ENV{MELEE_VERSION} AND NOT "$ENV{MELEE_VERSION}" STREQUAL "")
  set(_mlh_version "$ENV{MELEE_VERSION}")
endif()
if(NOT _mlh_version MATCHES "^v?([0-9]+)\\.([0-9]+)\\.([0-9]+)")
  message(FATAL_ERROR "VERSION: '${_mlh_version}' is not vMAJOR.MINOR.PATCH")
endif()
set(_mlh_dotted "${CMAKE_MATCH_1}.${CMAKE_MATCH_2}.${CMAKE_MATCH_3}")
if(CMAKE_MATCH_2 LESS 10 AND CMAKE_MATCH_3 LESS 10)
  math(EXPR _mlh_major "${CMAKE_MATCH_1}")
  if(_mlh_major LESS 10)
    set(_mlh_appver "0${_mlh_major}.${CMAKE_MATCH_2}${CMAKE_MATCH_3}")
  else()
    set(_mlh_appver "${_mlh_major}.${CMAKE_MATCH_2}${CMAKE_MATCH_3}")
  endif()
else()
  message(FATAL_ERROR "VERSION: minor and patch must be 0-9 for the bubble's APP_VER")
endif()
set(MELEE_HD_VERSION "${_mlh_appver}" CACHE STRING "version shown in the bubble (from VERSION)")

# The ABI the decomp's data needs (32-bit enums, signed char), as Galaxy and melee-Vita both build it.
set(MELEE_ABI_FLAGS -fsigned-char -fno-short-enums -fwrapv -fno-strict-aliasing)

set(MELEE_VITA_PLATFORM_SOURCES
  src/main.c src/os.c src/pace.c src/vi.c src/dvd.c src/disc.c src/disc_cache.c src/file_cache_hooks.c src/heap.c
  src/audio.c src/pad.c src/card.c src/thp.c src/jpeg_hw.c src/opening_movie.c src/opening_audio.c src/widescreen.c
  src/options.c src/vita_log.c src/pc_stubs.c src/renderer_link_stub.c src/skin_worker_vita.c src/core3_anim.c src/exit_trace.c src/watchdog.c src/bootui.c src/bootui_ctl.c src/bootui_vita.c)
# title art (src/title_art.cpp, title_art_core.h): the game makes its own bubble/LiveArea/loading pictures from the player's own title screen
set(MELEE_VITA_TITLEART_SOURCES src/title_art.cpp)
if(MELEE_HD_GAME_COMPAT)
  list(APPEND MELEE_VITA_PLATFORM_SOURCES src/compat.c)
endif()

# kubridge_guard.cpp: every kubridge call (this port's and vitaGL's) checks that the import is linked (an older kubridge = jump to address 0);
# stdio_guard.cpp: one lock around fopen/freopen/fclose, a seek on a dead handle fails;
# vgl_alloc_wrap.cpp: isolates GXV_ASYNC_SHADERS worker allocations strictly to newlib's C heap. All work through the link wraps below.
add_library(melee_vita_platform STATIC ${MELEE_VITA_PLATFORM_SOURCES} src/vita_cores.cpp src/kubridge_guard.cpp src/stdio_guard.cpp src/vgl_alloc_wrap.cpp ${MELEE_VITA_TITLEART_SOURCES})
set_source_files_properties(src/vgl_alloc_wrap.cpp PROPERTIES INCLUDE_DIRECTORIES "${MELEE_HD_REPO}/vgx/vgx/src")
target_include_directories(melee_vita_platform PUBLIC src
  ${MELEE_HD_REPO}/src/sysdolphin/baselib  # skin_worker_ops.h (the skin worker's thread seam; no game types)
  ${MELEE_HD_REPO}/vgx/include        # port/core_layout.h (the core policy)
  ${MELEE_HD_REPO}/extern/aurora/include ${MELEE_HD_REPO}/src ${MELEE_HD_REPO}/src/sdk_include)
target_compile_definitions(melee_vita_platform PUBLIC TARGET_PC TARGET_VITA)
# np_app_version.h: the online service's app version, from VERSION
target_compile_definitions(melee_vita_platform PRIVATE "NP_ONLINE_APP_VERSION=\"${_mlh_dotted}\"")
target_compile_options(melee_vita_platform PRIVATE ${MELEE_ABI_FLAGS} -Wall -Wextra -Wno-unused-parameter
  $<$<COMPILE_LANGUAGE:C>:-std=gnu11> $<$<COMPILE_LANGUAGE:CXX>:-std=gnu++17;-fno-exceptions;-fno-rtti>)
# Every game translation unit includes this (pc/disc.h shim + the few libc/psp2 glue declarations the decomp expects).
target_compile_options(melee_vita_platform PUBLIC "SHELL:-include ${CMAKE_CURRENT_LIST_DIR}/game_compat/vita_compat.h")

set(MELEE_VITA_SYSTEM_LIBS
  SceCtrl_stub SceTouch_stub SceDisplay_stub SceAudio_stub SceIofilemgr_stub SceSysmem_stub
  SceProcessmgr_stub SceThreadmgr_stub SceJpeg_stub SceSysmodule_stub SceLibKernel_stub SceKernelModulemgr_stub
  SceAppMgr_stub SceAppUtil_stub SceCommonDialog_stub SceIme_stub SceNet_stub SceNetCtl_stub ScePspnetAdhoc_stub
  ScePower_stub pthread m)
if(MELEE_HD_TURBOJPEG)
  target_compile_definitions(melee_vita_platform PRIVATE MELEE_HD_TURBOJPEG=1)
  list(APPEND MELEE_VITA_SYSTEM_LIBS turbojpeg)
endif()
target_link_libraries(melee_vita_platform PUBLIC ${MELEE_VITA_SYSTEM_LIBS})
# Ensure weak sceImeDialog* references resolve to SceIme_stub on Vita links (matching build/hd/hd-link.sh).
target_link_options(melee_vita_platform PUBLIC
  -Wl,--require-defined=sceImeDialogInit -Wl,--require-defined=sceImeDialogGetStatus
  -Wl,--require-defined=sceImeDialogGetResult -Wl,--require-defined=sceImeDialogTerm
  -Wl,--require-defined=sceImeDialogAbort
  -Wl,--wrap=kuKernelFlushCaches -Wl,--wrap=kuPowerGetSysClockFrequency
  -Wl,-u,__wrap_kuKernelFlushCaches -Wl,-u,__wrap_kuPowerGetSysClockFrequency
  -Wl,--require-defined=kuKernelFlushCaches -Wl,--require-defined=kuPowerGetSysClockFrequency
  -Wl,--wrap=fopen -Wl,--wrap=freopen -Wl,--wrap=fdopen -Wl,--wrap=tmpfile -Wl,--wrap=fclose -Wl,--wrap=remove -Wl,--wrap=_lseek_r
  -Wl,--wrap=__sfp -Wl,--wrap=__sfp_lock_acquire -Wl,--wrap=__sfp_lock_release -Wl,--wrap=pthread_create -Wl,--wrap=pte_osSemaphoreCancellablePend
  -Wl,-u,__wrap_fopen -Wl,-u,__wrap_freopen -Wl,-u,__wrap_fdopen -Wl,-u,__wrap_tmpfile -Wl,-u,__wrap_fclose -Wl,-u,__wrap_remove -Wl,-u,__wrap__lseek_r
  -Wl,-u,__wrap___sfp -Wl,-u,__wrap___sfp_lock_acquire -Wl,-u,__wrap___sfp_lock_release -Wl,-u,__wrap_pthread_create -Wl,-u,__wrap_pte_osSemaphoreCancellablePend
  -Wl,--wrap=vglMalloc -Wl,--wrap=vglCalloc -Wl,--wrap=vglMemalign -Wl,--wrap=vglRealloc
  -Wl,-u,__wrap_vglMalloc -Wl,-u,__wrap_vglCalloc -Wl,-u,__wrap_vglMemalign -Wl,-u,__wrap_vglRealloc)
# Test builds log every exit path (src/exit_trace.c): vitaGL, vitaShaRK and newlib can end the process without a crash dump.
if(NOT MELEE_VITA_RELEASE)
  target_link_options(melee_vita_platform PUBLIC -Wl,--wrap=sceKernelExitProcess -Wl,--wrap=abort -Wl,--wrap=__assert_func -Wl,--wrap=exit -Wl,--wrap=vglSwapBuffers)
endif()

# ---- the VPK: only when the game archive and the renderer are given ---------------------------------------------------------------------
if(MELEE_HD_GAME_LIB AND MELEE_HD_RENDERER_LIBS)
  # main() lives in the platform archive (src/main.c); the executable needs one translation unit of its own to anchor the link.
  file(WRITE ${CMAKE_BINARY_DIR}/melee_hd_anchor.c "/* generated: link anchor */\nint melee_hd_anchor;\n")
  add_executable(melee_hd ${CMAKE_BINARY_DIR}/melee_hd_anchor.c)
  target_link_options(melee_hd PRIVATE LINKER:-u,main)
  # The renderer's strong definitions must replace renderer_link_stub.c's weak ones: --require-defined is Galaxy's way of failing the link
  # instead of shipping a game that draws nothing.
  target_link_options(melee_hd PRIVATE
    LINKER:--require-defined=melee_hd_renderer_init LINKER:--require-defined=melee_hd_renderer_shutdown
    LINKER:--require-defined=melee_hd_renderer_textures_dirty LINKER:--require-defined=melee_hd_video_image_create
    LINKER:--require-defined=melee_hd_video_image_destroy LINKER:--require-defined=melee_hd_video_overlay_show
    LINKER:--require-defined=melee_hd_video_wait_idle)
  target_link_libraries(melee_hd PRIVATE -Wl,--start-group melee_vita_platform ${MELEE_HD_GAME_LIB} ${MELEE_HD_RENDERER_LIBS} -Wl,--end-group)
  if(COMMAND vita_create_self)
    vita_create_self(melee_hd.self melee_hd UNSAFE)
    vita_create_vpk(melee_hd.vpk ${MELEE_HD_TITLE_ID} melee_hd.self
      VERSION ${MELEE_HD_VERSION} NAME "Melee HD"
      FILE ${CMAKE_CURRENT_LIST_DIR}/livearea/ sce_sys)
  endif()
endif()
