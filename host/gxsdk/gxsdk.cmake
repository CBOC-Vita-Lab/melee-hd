# Included by host/CMakeLists.txt for -DMELEE_HOST_GX=sdk: defines target melee_host_gx = the retail Dolphin GX SDK (sdk-gx `gxsdk`)
# + the vgx front end/back end (`vgxcore`) + the glue (`gxglue`) + this directory's host side (host_gx_sdk.cpp, host_gx_os.c, the
# generated GX call-count wrappers). Variables from the parent: ROOT, H.
if (NOT MELEE_HOST_GX_BACKEND)
    if (CMAKE_SIZEOF_VOID_P EQUAL 8)
        set(MELEE_HOST_GX_BACKEND gl)
    else ()
        set(MELEE_HOST_GX_BACKEND null)
    endif ()
endif ()
if (NOT MELEE_HOST_GX_BACKEND STREQUAL "gl" AND NOT MELEE_HOST_GX_BACKEND STREQUAL "null")
    message(FATAL_ERROR "MELEE_HOST_GX_BACKEND must be gl or null")
endif ()
message(STATUS "melee_host_gx: retail GX SDK -> vgx, back end ${MELEE_HOST_GX_BACKEND}")

set(SDKGX_BACKEND ${MELEE_HOST_GX_BACKEND} CACHE STRING "" FORCE)
set(SDKGX_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory(${ROOT}/sdk-gx ${CMAKE_CURRENT_BINARY_DIR}/sdk-gx EXCLUDE_FROM_ALL)

# GX call counting: the game's calls to the SDK go through generated __wrap_ functions (linker --wrap), see tools/gen_stubs.py --wrap.
set(GXW ${H}/gxsdk/gx_wrap_symbols.txt)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${GXW})
file(STRINGS ${GXW} GX_WRAP_SYMS REGEX "^GX")
set(GX_WRAP_CPP ${CMAKE_CURRENT_BINARY_DIR}/gx_wrap_gen.cpp)
add_custom_command(OUTPUT ${GX_WRAP_CPP}
    COMMAND python3 ${H}/tools/gen_stubs.py --out ${GX_WRAP_CPP} --roots ${ROOT}/extern/aurora/include/dolphin --include dolphin/gx.h
            --symbols ${GXW} --wrap --count-id --table host_gx_wrap_names --hook GXBegin=host_gx_note_draw --hook GXCopyDisp=host_gx_note_copy
    DEPENDS ${H}/tools/gen_stubs.py ${GXW}
    COMMENT "generating GX call-count wrappers")

add_library(melee_host_gx STATIC ${H}/gxsdk/host_gx_sdk.cpp ${H}/gxsdk/host_gx_os.c ${H}/gxsdk/host_keys.cpp ${GX_WRAP_CPP})
target_include_directories(melee_host_gx PRIVATE ${ROOT}/sdk-gx/include ${ROOT}/vgx/include)
# The SDK / vgx libraries are linked PRIVATE: their include directories (the SDK's dolphin headers) must not reach the game's.
target_link_libraries(melee_host_gx PRIVATE gxglue gxsdk vgxcore pthread m dl stdc++)
if (MELEE_HOST_GX_BACKEND STREQUAL "gl")
    target_link_libraries(vgxcore PUBLIC EGL GLESv2)   # after vgxcore on the link line
endif ()
# --wrap is a link option of the final executable (applied through the INTERFACE of this library).
foreach (sym ${GX_WRAP_SYMS})
    target_link_options(melee_host_gx INTERFACE "LINKER:--wrap=${sym}")
endforeach ()
# The shader harvest sees every shader key through these two (host_keys.cpp).
set_source_files_properties(${H}/gxsdk/host_keys.cpp PROPERTIES INCLUDE_DIRECTORIES "${ROOT}/vgx/vgx/src;${ROOT}/vgx/include")
target_link_options(melee_host_gx INTERFACE "LINKER:--wrap=_ZN3vgx22GenerateFragmentShaderERKNS_5FsKeyERNS_12ShaderSourceE"
    "LINKER:--wrap=_ZN3vgx20GenerateVertexShaderERKNS_5VsKeyERNS_12ShaderSourceE" "LINKER:-u,host_close_keys")
# The SDK needs OS services (interrupts, thread queues, contexts) from host_pc / host_os, which come before this library on the link
# line: declare the (link-only, no include directories) cyclic static dependency so CMake repeats them after the SDK.
target_link_libraries(gxsdk PUBLIC $<LINK_ONLY:melee_host_gx> $<LINK_ONLY:host_pc> $<LINK_ONLY:host_os> $<LINK_ONLY:host_mtx>)
