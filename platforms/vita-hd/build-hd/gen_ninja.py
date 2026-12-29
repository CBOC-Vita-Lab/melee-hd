#!/usr/bin/env python3
"""Generate build.ninja for the Melee HD Vita link (runs inside the Vita build container, build-hd/run-hd.sh).
usage: gen_ninja.py <src> <out> <vitasdk> <vdeps>
Groups: game (VitaSDK GCC), sdkgx/mtx/libm/pcsup/platform (GCC), vgx + glue + host (clang, Galaxy flags), link (GCC)."""
import sys, os, glob, shlex, re
from pathlib import Path
src, out, sdk, vdeps = [Path(a) for a in sys.argv[1:5]]
sdkb = sdk / "bin"
vsys = sdk / "arm-vita-eabi"
GCC, GXX, AR = str(sdkb / "arm-vita-eabi-gcc"), str(sdkb / "arm-vita-eabi-g++"), str(sdkb / ("arm-vita-eabi-gcc-ar" if os.environ.get("TC_LTO") == "1" else "arm-vita-eabi-ar"))
extra_cfg = os.environ.get("HD_EXTRA", "")
# ---- toolchain knobs (hd/toolchain). Defaults = the shipped flags; the recommended set is in toolchain.patch / p1-toolchain.md ----
TC = lambda k, d="": os.environ.get(k, d)
HD_BACKEND = TC("HD_BACKEND", "gxm")
assert HD_BACKEND in ("gxm", "gl"), f"invalid HD_BACKEND={HD_BACKEND!r} (expected 'gxm' or 'gl')"
TC_RELEASE = TC("TC_RELEASE", "1") == "1"         # -DNDEBUG on the GCC groups
TC_PLAYER = TC("TC_PLAYER") == "1"           # + -DMELEE_VITA_RELEASE=1 (platform: logging compiled out) and, in vgx, PORT_RUNTIME_DIAGNOSTICS=0 PORT_LOGGING=0
TC_NOTRAP = TC("TC_NOTRAP", "1") == "1"           # -fno-trapping-math on the GCC groups
TC_NOTS = TC("TC_NOTS", "1") in ("1", "all")      # -fno-threadsafe-statics on the C++ TUs below (all = every C++ TU: experiment only)
TC_NOTS_ALL = TC("TC_NOTS", "1") == "all"
# Only the back end / front end hot paths whose function-local statics are env-switch caches (idempotent init, audited in p1-toolchain.md); the TUs that start
# threads or hold std::string / registration statics (vgx_fesplit, vgx_texcomp, vgx_autoq, gx_glue, version.cpp) keep the guards.
NOTS_TUS = {"vgx_backend_gl.cpp", "vgx_backend_gxm.cpp", "gxm_draw.cpp", "gxm_efb.cpp", "gxm_tex.cpp",
            "vgx_draw.cpp", "vgx_shadergen.cpp", "vgx_texcache.cpp", "vgx_dlcache.cpp", "vgx_state.cpp",
            "vgx_hsdnative.cpp",
            "vgx_twocore_b_draw.cpp", "vgx_twocore_b_shadergen.cpp", "vgx_twocore_b_state.cpp", "vgx_twocore_b_dlcache.cpp"}
TC_LTO = TC("TC_LTO") == "1"                 # GCC -flto=auto on the GCC groups (link flag is added by hd-link_tc.sh)
TC_VGX_THINLTO = TC("TC_VGX_THINLTO", "1") == "1"  # Clang ThinLTO (-flto=thin + ld.lld -r --lto-O3) across vgx + glue
TC_VGX_NDEBUG = TC("TC_VGX_NDEBUG", "1") == "1"    # -DNDEBUG on vgx + glue when TC_RELEASE=1 (zero runtime asserts in vgx/)
TC_NEON_MEMOPS = TC("TC_NEON_MEMOPS", "1") != "0"  # NEON memcpy/memmove/memset wrappers (pk_neon_memops.c; =0 for A/B)
TC_OPT = TC("TC_OPT", "-O2")                 # optimisation level for the game group
TC_O3_GROUPS = [g for g in TC("TC_O3_GROUPS", "mtx,libm,sdkgx").split(",") if g]   # whole GCC groups built -O3 (mtx, libm, sdkgx, platform, pcsup)
VGX_SLIM_MELEE = TC("VGX_SLIM_MELEE", "1") == "1"  # compile out dead Galaxy-only VGX subsystems (-770..920 KB .text)
TC_PGO = TC("TC_PGO")                        # "" | gen | use
TC_PGO_DIR = TC("TC_PGO_DIR", "/profile/gcc") # use: where unpack_gcov.py extracted work/hd/obj/<group>/*.gcda
TC_PGO_GROUPS = [g for g in TC("TC_PGO_GROUPS", "game,sdkgx,mtx,libm,pcsup,platform").split(",") if g]
TC_VGX_PGO = TC("TC_VGX_PGO")                # "" | gen | use
TC_VGX_PROFDATA = TC("TC_VGX_PROFDATA", "/profile/vgx.profdata")
assert TC_PGO in ("", "gen", "use"), f"invalid TC_PGO={TC_PGO!r}"
assert TC_VGX_PGO in ("", "gen", "use"), f"invalid TC_VGX_PGO={TC_VGX_PGO!r}"
TC_XFLAGS = TC("TC_XFLAGS")                  # extra flags for every GCC group (experiments)
TC_CXXFLAGS = TC("TC_CXXFLAGS")              # extra flags for clang C++ groups
# TC_WARN (H10, default 0): the platform / vgx / sdk-gx sources (never the decomp game code) without -w. GCC's -w also silences warnings that
# -Werror= promotes, so the "-w -Werror=implicit-function-declaration" of the game group is only enforced by GCC 14+'s own permerror.
#   1: -w dropped, -Werror=implicit-function-declaration -Werror=return-type (the default warnings are printed, not fatal)
#   2: as 1 plus -Wall -Werror=format (a full report)
TC_WARN = TC("TC_WARN", "0")
assert TC_WARN in ("0", "1", "2"), f"invalid TC_WARN={TC_WARN!r}"
WARN_DIRS = ("platforms/vita-hd/", "vgx/", "sdk-gx/")
# Version: one source, the tree's VERSION file (vMAJOR.MINOR.PATCH; MELEE_VERSION in the environment wins, as in the root CMakeLists.txt).
_ver_file = src / "VERSION"
MELEE_VERSION = (TC("MELEE_VERSION") or (_ver_file.read_text().splitlines()[0].strip() if _ver_file.exists() else "v1.0.0"))
assert re.match(r"^v?[0-9]+\.[0-9]+\.[0-9]+(-[A-Za-z0-9.-]+)?$", MELEE_VERSION), f"invalid MELEE_VERSION={MELEE_VERSION!r}"
MELEE_VERSION_DOTTED = re.match(r"^v?([0-9]+\.[0-9]+\.[0-9]+)", MELEE_VERSION).group(1)   # "1.0.0": the online service's X-Msc-App

ARCH = "-mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard"
FP = "-ffp-contract=off -fno-fast-math -fno-math-errno" + (" -fno-trapping-math" if TC_NOTRAP else "")  # -fno-math-errno must come after -fno-fast-math (flags report)
NOUNW = "-fno-unwind-tables -fno-asynchronous-unwind-tables"
# Render-only baselib TUs that skip -ftrivial-auto-var-init=zero (flags report, tier 1). Only applied when the tree has the
# explicit inits from hd/flags (placeholder.h defines MELEE_NOINIT), so older worktrees keep zero-init.
# Re-enabled by hd/cpufast (15 Dec): the 14 Dec console regression (HUD stock icons: wrong texture) came from HSD_TObjSetup's uninitialised GXTlutObj
# (GXInitTlutObj never writes loadTlut0 bits 21-23); hd/cpufast zero-initialises that one declaration. With it, building these 13 TUs on the host with
# -ftrivial-auto-var-init=pattern (0xFE fill) gives pictures AND gameplay state hashes identical to the zero-init build on stages 2/3/31/32, menu and css.
# MELEE_NOINIT_OFF=1 in the environment turns it off again (A/B on the console).
NOINIT_TUS = [] if os.environ.get("MELEE_NOINIT_OFF") == "1" else ["sysdolphin/baselib/" + n + ".c" for n in "tobj pobj psdisp displayfunc cobj texp skin_worker tev mobj dobj lobj state fog draw_prep".split()]
# -O3 -fno-trapping-math for chosen game TUs (comma list of path suffixes, e.g. sysdolphin/baselib/fobj.c). Host proof: the 18 baselib render/math TUs
# fobj spline mtx jobj pobj tobj displayfunc dobj mobj cobj lobj psdisp tev state fog texp aobj robj give identical pictures and state hashes, but +8% text
# is the flags report's number for -O3 everywhere, so it is off by default (toolchain agent decides after a Vita A/B).
_DEFAULT_O3_TUS = (
    "sysdolphin/baselib/fobj.c,sysdolphin/baselib/spline.c,sysdolphin/baselib/mtx.c,sysdolphin/baselib/jobj.c,"
    "sysdolphin/baselib/pobj.c,sysdolphin/baselib/tobj.c,sysdolphin/baselib/displayfunc.c,sysdolphin/baselib/dobj.c,"
    "sysdolphin/baselib/mobj.c,sysdolphin/baselib/cobj.c,sysdolphin/baselib/lobj.c,sysdolphin/baselib/psdisp.c,"
    "sysdolphin/baselib/tev.c,sysdolphin/baselib/state.c,sysdolphin/baselib/fog.c,sysdolphin/baselib/texp.c,"
    "sysdolphin/baselib/aobj.c,sysdolphin/baselib/robj.c,sysdolphin/baselib/draw_prep.c,"
    "src/melee/ft/ftcoll.c,src/melee/mp/mpcoll.c,src/melee/lb/lbcollision.c,src/melee/lb/lb_00F9.c,"
    "src/melee/ft/ftparts.c,src/melee/ft/fighter.c,src/melee/gr/grstaticbake.c,"
    "src/melee/ft/ftmaterial.c,src/melee/ft/ftdrawcommon.c,src/melee/ft/ftanim.c,src/melee/ft/ftdynamics.c,"
    "src/melee/mp/mplib.c,src/melee/lb/lbvector.c,src/melee/lb/lbtrigf.c,"
    "src/melee/it/item.c,src/melee/it/itcoll.c,src/melee/it/itmaterial.c,src/melee/it/it_26B1.c,src/melee/it/it_2725.c,"
    "src/melee/ef/eflib.c,src/melee/ef/efsync.c,src/melee/ef/efasync.c,"
    "src/melee/gr/ground.c,src/melee/gr/grmaterial.c,src/melee/gr/grizumi.c,src/melee/gr/granime.c,"
    "src/sysdolphin/baselib/gobjproc.c,src/sysdolphin/baselib/gobjplink.c,src/sysdolphin/baselib/particle.c,"
    "src/sysdolphin/baselib/generator.c,src/sysdolphin/baselib/psappsrt.c,src/sysdolphin/baselib/psdisptev.c,"
    "src/sysdolphin/baselib/shadow.c,"
    "src/sysdolphin/baselib/gobj.c,src/sysdolphin/baselib/gobjobject.c,src/sysdolphin/baselib/objalloc.c,"
    "src/sysdolphin/baselib/memory.c,src/sysdolphin/baselib/list.c,src/sysdolphin/baselib/wobj.c,"
    "platforms/vita-hd/src/audio.c,platforms/vita-hd/src/os.c,platforms/vita-hd/src/skin_worker_vita.c,"
    "platforms/vita-hd/src/core3_anim.c"
)
O3_TUS = [t for t in os.environ.get("MELEE_O3_TUS", _DEFAULT_O3_TUS).split(",") if t]
TRIG = "-fno-builtin-sinf -fno-builtin-cosf -fno-builtin-tanf -fno-builtin-atanf"
GAME_INC = [src / "platforms/vita-hd/game_include", src / "extern/aurora/include", src / "src", src / "src/sdk_include", src / "sdk-gx/include"]
INC_AFTER = [src / "vgx/include"]
def inc(l): return " ".join(f"-I{p}" for p in l)

game_c = (f"{GCC} -std=gnu11 {TC_OPT} {NOUNW} {ARCH} -ffunction-sections -fdata-sections -fsigned-char -fno-short-enums -fwrapv -fno-strict-aliasing {FP} {TRIG} "
          f"-ftrivial-auto-var-init=zero -fexec-charset=CP932 -Wno-scalar-storage-order -w "
          f"-Werror=int-conversion -Werror=implicit-function-declaration -Werror=incompatible-pointer-types "
          f"-DTARGET_PC=1 -DTARGET_VITA=1 -DMELEE_PC=1 -DMELEE_PAD_STACK_NOP=1 -DPORT_GX=1 -D__assert=hd_game_assert {extra_cfg} {inc(GAME_INC)} -idirafter {INC_AFTER[0]} "
          f"-include {src}/platforms/vita-hd/game_compat/vita_compat.h -include {src}/src/pc/libm/pc_trig.h")

backend_def = "-DMELEE_HD_BACKEND_GXM=1" if HD_BACKEND == "gxm" else ""
plat_inc = [src / "platforms/vita-hd/src", src / "sdk-gx/include", src / "vgx/include", src / "extern/aurora/include", src / "src", src / "src/sdk_include", src / "src/sysdolphin/baselib"]  # last: skin_worker_ops.h, as in platforms/vita-hd/CMakeLists.txt
if HD_BACKEND == "gxm":
    plat_inc.insert(1, src / "platforms/vita-hd/gxm")
plat_c = (f"{GCC} -DMELEE_HD_SDK_GX=1 -DPORT_RUNTIME_DIAGNOSTICS=0 {backend_def} -std=gnu11 -O2 {NOUNW} {ARCH} -ffunction-sections -fdata-sections -fsigned-char -fno-short-enums -fwrapv -fno-strict-aliasing {FP} "
          f"-fexec-charset=CP932 -w -D_GNU_SOURCE -DTARGET_PC=1 -DTARGET_VITA=1 -DMELEE_PC=1 {extra_cfg} {inc(plat_inc)} "
          f"-include {src}/platforms/vita-hd/game_compat/vita_compat.h")
plat_cxx = (f"{GXX} -std=gnu++17 -DPORT_RUNTIME_DIAGNOSTICS=0 {backend_def} -O2 {NOUNW} {ARCH} -ffunction-sections -fdata-sections -fsigned-char -fno-short-enums -fwrapv -fno-strict-aliasing {FP} "
            f"-fno-exceptions -fno-rtti -w -D_GNU_SOURCE -DTARGET_PC=1 -DTARGET_VITA=1 -DMELEE_PC=1 {extra_cfg} {inc(plat_inc)}")

sdk_inc = [src / "sdk-gx/include", src / "sdk/dolphin/include", src / "sdk/dolphin/src/dolphin/gx", src / "sdk/dolphin/src"]
sdkgx_c = (f"{GCC} -std=gnu11 -O2 {NOUNW} -fno-math-errno {'-fno-trapping-math ' if TC_NOTRAP else ''}{ARCH} -ffunction-sections -fdata-sections -fsigned-char -fno-short-enums -fno-strict-aliasing -fms-extensions -w "
           f"-DPORT_GX=1 {inc(sdk_inc)} -idirafter {INC_AFTER[0]} -include {src}/sdk-gx/port/gx_prelude.h")

mtx_c = (f"{GCC} -std=gnu11 -O2 {NOUNW} {ARCH} -ffunction-sections -fdata-sections -fsigned-char {FP} {TRIG} -w -DNDEBUG -DTARGET_PC=1 -DMELEE_PC=1 "
         f"-I{src}/extern/aurora/include -include {src}/src/pc/libm/pc_trig.h")
libm_c = (f"{GCC} -std=gnu11 -O2 {NOUNW} {ARCH} -ffunction-sections -fdata-sections -fsigned-char {FP} {TRIG} -w -DTARGET_PC=1 -DMELEE_PC=1 -I{src}/src -I{src}/extern/aurora/include")
pcsup_c = (f"{GCC} -std=gnu11 -O2 {NOUNW} {ARCH} -ffunction-sections -fdata-sections -fsigned-char -fno-short-enums -fwrapv -fno-strict-aliasing {FP} {TRIG} "
           f"-fexec-charset=CP932 -w -D_GNU_SOURCE -DTARGET_PC=1 -DTARGET_VITA=1 -DMELEE_PC=1 {extra_cfg} {inc(GAME_INC)} -idirafter {INC_AFTER[0]} "
           f"-include {src}/platforms/vita-hd/game_compat/vita_compat.h -include {src}/src/pc/libm/pc_trig.h")

# ---- clang (Galaxy 3.1.2 flags) ----
GXXV = "15.2.0"
vita_flags = (f"--target=arm-vita-eabi --sysroot={vsys} -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -mthumb -fsigned-char -fno-short-enums -femulated-tls -fno-pic "
              f"-munaligned-access -D__vita__ -D__USES_INITFINI__ -U_GNU_SOURCE -Wno-builtin-macro-redefined -U__WINT_TYPE__ -D'__WINT_TYPE__=unsigned int' "
              f"-U__INT_FAST8_TYPE__ -D__INT_FAST8_TYPE__=int -U__INT_FAST16_TYPE__ -D__INT_FAST16_TYPE__=int -U__UINT_FAST8_TYPE__ -D'__UINT_FAST8_TYPE__=unsigned int' "
              f"-U__UINT_FAST16_TYPE__ -D'__UINT_FAST16_TYPE__=unsigned int' -nostdlibinc")
cxx_sys = (f"-nostdinc++ -isystem {vsys}/include/c++/{GXXV} -isystem {vsys}/include/c++/{GXXV}/arm-vita-eabi -isystem {vsys}/include/c++/{GXXV}/backward -isystem {vsys}/include")
clang_common = ("-O3 -fomit-frame-pointer -fsigned-char -fno-strict-aliasing -fwrapv -ffp-contract=on -ffunction-sections -fdata-sections "
                "-fno-unwind-tables -fno-asynchronous-unwind-tables -fno-fast-math -fno-math-errno -fno-trapping-math -fms-extensions -ferror-limit=0 "
                "-Xclang -no-enable-noundef-analysis -w")
# HD_VGL_LIB (HD_BACKEND=gl only: link another libvitaGL.a, e.g. /vdeps-L/lib/libvitaGL.a): its own include/ comes first.
_vgl_lib = TC("HD_VGL_LIB") if HD_BACKEND == "gl" else ""
_vgl_inc = [Path(_vgl_lib).parent.parent / "include"] if _vgl_lib and (Path(_vgl_lib).parent.parent / "include").is_dir() else []
_gxm_inc = [src / "platforms/vita-hd/gxm", src / "platforms/vita-hd/gxm/shaderc", src / "platforms/vita-hd/gxm_extras"] if HD_BACKEND == "gxm" else []
vgx_inc = _gxm_inc + [src / "vgx/vgx/vita/include"] + _vgl_inc + [vdeps / "include", src / "vgx/vgx/src", src / "vgx/vgx/third_party", src / "vgx/vgx/vita", src / "vgx/include"]
vgx_cxx = (f"clang++ {vita_flags} {cxx_sys} -std=gnu++20 {clang_common} -fno-exceptions -fno-rtti -DNOMINMAX -D__VGX_VITA__ -DVGX_VITA_NO_GL_ROUTING {backend_def} "
           f"-DGXV_ABSIDX_DEFAULT=0 -DGXV_STRICT_DRAW_PROFILE=1 -DPORT_RUNTIME_DIAGNOSTICS=0 {'-DVGX_SLIM_MELEE=1 ' if VGX_SLIM_MELEE else ''}{extra_cfg} {inc(vgx_inc)}")
glue_inc = vgx_inc + [src / "sdk-gx/include", src / "platforms/vita-hd/src"]
glue_cxx = vgx_cxx + " " + inc([src / "sdk-gx/include", src / "platforms/vita-hd/src"])
shaderc_inc = [src / "platforms/vita-hd/gxm/shaderc", src / "platforms/vita-hd/gxm/shaderc/preprocessor"]
shaderc_c = (f"{GCC} -std=gnu11 -O3 {NOUNW} {ARCH} -ffunction-sections -fdata-sections -fsigned-char -fno-short-enums -fno-strict-aliasing {FP} -w {inc(shaderc_inc)}")
# preprocessor.cpp / expression.cpp throw std::string on malformed GLSL directives: keep C++ exceptions & unwind tables enabled.
shaderc_cxx = (f"{GXX} -std=gnu++17 -O3 {ARCH} -ffunction-sections -fdata-sections -fsigned-char -fno-short-enums -fno-strict-aliasing {FP} -fexceptions -w {inc(shaderc_inc)}")
# GXV_FE_TWOCORE (vgx's second front-end instance, vgx_twocore_b*.cpp, each file #defines VGX_CLONE_B and compiles the front end again into namespace vgxb):
# they are globbed into libvgx.a below like Galaxy's, but the player's side only references them weakly, so nothing pulled them out of the archive and the
# console logged "fetwo: this build has no second instance". gx_glue.cpp (always linked) holds strong references when MELEE_FETWO is defined.
# MELEE_FETWO=0 in the environment builds without (the glue then has no reference; the objects stay in the archive, unused).
FETWO = os.environ.get("MELEE_FETWO", "0") != "0"
if FETWO: glue_cxx += " -DMELEE_FETWO=1"

lines = ["ninja_required_version = 1.10", "rule cc", "  command = $cmd -MD -MF $out.d -o $out -c $in > $out.log 2>&1 || { rm -f $out; cat $out.log; exit 1; }",
         "  description = CC $in", "  depfile = $out.d", "  deps = gcc", "rule ar", f"  command = rm -f $out && {AR} rcs $out $in", "  description = AR $out",
         "rule thinlto", "  command = ld.lld -r --lto-O3 --lto-CGO3 -m armelf -mllvm -emulated-tls -mllvm -function-sections -mllvm -data-sections -o $out $in > $out.log 2>&1 || { rm -f $out; cat $out.log; exit 1; }",
         "  description = THINLTO $out", ""]
groups = {}
HAVE_NOINIT = "MELEE_NOINIT" in (src / "src/placeholder.h").read_text(errors="replace") and not (Path(__file__).resolve().parent / "NOINIT_OFF").exists()  # (NOINIT_OFF next to this script: A/B)
GCC_GROUPS = {"game", "sdkgx", "mtx", "libm", "pcsup", "platform"}
VGX_PGO_GROUPS = {"vgx", "glue"}
def tc_tweak(group, source, cmd):
    gcc = group in GCC_GROUPS
    cxx = cmd.split()[0].endswith(("g++", "clang++"))
    if gcc:
        if group in TC_O3_GROUPS:
            cmd = cmd.replace(" -O2 ", " -O3 ", 1) if " -O2 " in cmd else cmd.replace(TC_OPT, "-O3", 1)
        if TC_LTO: cmd += " -flto=auto -fno-fat-lto-objects"
        if TC_PGO == "gen" and group in TC_PGO_GROUPS: cmd += " -fprofile-arcs -fprofile-info-section -fprofile-update=single -DMELEE_PGO_GEN=1"
        if TC_PGO == "use" and group in TC_PGO_GROUPS: cmd += f" -fprofile-use -fprofile-dir={TC_PGO_DIR} -fprofile-partial-training -Wno-missing-profile -Wno-coverage-mismatch -fprofile-correction"
        if TC_VGX_PGO == "gen" and group == "platform": cmd += " -DMELEE_VGX_PGO_GEN=1"
        if TC_XFLAGS: cmd += " " + TC_XFLAGS
    if TC_RELEASE and (gcc or TC_VGX_NDEBUG): cmd += " -DNDEBUG"
    if TC_PLAYER:   # the shipping build only: no log file, no exit trace, no watchdog log, no perf summaries (the console test rounds need those, so test builds leave it off)
        cmd += " -DMELEE_VITA_RELEASE=1" + ("" if gcc else " -DPORT_RUNTIME_DIAGNOSTICS=0 -DPORT_LOGGING=0")
    if TC_NOTS and cxx and (TC_NOTS_ALL or os.path.basename(source) in NOTS_TUS): cmd += " -fno-threadsafe-statics"
    if group in VGX_PGO_GROUPS and cxx and TC_VGX_THINLTO: cmd += " -flto=thin"
    if group in VGX_PGO_GROUPS and TC_VGX_PGO == "gen": cmd += " -fprofile-generate -DMELEE_VGX_PGO_GEN=1"
    if group in VGX_PGO_GROUPS and TC_VGX_PGO == "use": cmd += f" -fprofile-use={TC_VGX_PROFDATA} -Wno-profile-instr-out-of-date -Wno-profile-instr-unprofiled"
    if group in VGX_PGO_GROUPS and cxx and TC_CXXFLAGS: cmd += " " + TC_CXXFLAGS
    return cmd
def add(group, source, cmd):
    rel = str(Path(source).relative_to(src))
    obj = out / "obj" / group / (rel.replace("/", "__") + ".o")
    if TC_WARN != "0" and rel.startswith(WARN_DIRS):
        cmd = re.sub(r"(?<=\s)-w(?=\s|$)", "", cmd) + (" -Werror=implicit-function-declaration" if rel.endswith(".c") else "") + " -Werror=return-type"
        if TC_WARN == "2": cmd += " -Wall -Werror=format"
    # main.c logs MELEE_APP_VERSION in the first boot line; pass it from VERSION / MELEE_VERSION.
    if group == "platform" and rel == "platforms/vita-hd/src/main.c":
        cmd += f' -DMELEE_APP_VERSION=\\"{MELEE_VERSION}\\"'
    # np_app_version.h (online version string) gets the version from VERSION; only the TUs that include it, so no other command changes
    if group == "platform" and source.endswith(".cpp") and re.search(r"np_app_version|hdsvc\.cpp|vlink_online\.cpp|np_signal_http\.cpp", Path(source).read_text(errors="replace")):
        cmd += f' -DNP_ONLINE_APP_VERSION=\\"{MELEE_VERSION_DOTTED}\\"'
    if group in ("game", "platform") and any(str(source).endswith(t) for t in O3_TUS):
        cmd = cmd.replace(" -O2 ", " -O3 -fno-trapping-math ", 1)
    if group == "game" and HAVE_NOINIT and any(str(source).endswith(t) for t in NOINIT_TUS):
        cmd = cmd.replace("-ftrivial-auto-var-init=zero", "-ftrivial-auto-var-init=uninitialized")
    cmd = tc_tweak(group, str(source), cmd)
    lines.append(f"build {obj}: cc {source}")
    lines.append(f"  cmd = {cmd.replace('$', '$$')}")
    groups.setdefault(group, []).append(obj)

# game: src/melee, src/sysdolphin (all .c), + vtxarray
game = sorted(glob.glob(str(src / "src/melee/**/*.c"), recursive=True) + glob.glob(str(src / "src/sysdolphin/**/*.c"), recursive=True))
game = [g for g in game if not g.endswith("baselib/debugconsole_main.c")] + [str(src / "src/pc/vtxarray.c")]
for g in game: add("game", g, game_c)
# SDK GX
excl = ("GXFifo.c", "GXSave.c", "GXVert.c", "GXVerify.c", "GXVerifRAS.c", "GXVerifXF.c")
for g in sorted(glob.glob(str(src / "sdk/dolphin/src/dolphin/gx/*.c"))):
    if not g.endswith(excl): add("sdkgx", g, sdkgx_c)
add("sdkgx", str(src / "sdk-gx/port/gx_fifo_gc.c"), sdkgx_c)
# mtx (aurora, with melee-pc trig routing) and libm
for g in sorted(glob.glob(str(src / "extern/aurora/lib/dolphin/mtx/*.c"))): add("mtx", g, mtx_c)
for g in sorted(glob.glob(str(src / "src/pc/libm/*.c"))): add("libm", g, libm_c)
# pc support units (extern list lives in PCSUP env, comma separated, relative to src)
for rel in os.environ.get("PCSUP", "src/pc/misc.c,src/pc/region.c,src/pc/stb_vorbis.c,src/pc/net_sfx.c").split(","):
    if not rel: continue
    if rel.endswith("misc.c"):   # misc.c duplicates symbols the SDK (GX modes, GXSetCopyClamp) and the platform (sound mode, pad rate) now own
        ren = " ".join(f"-D{n}=pcmisc_{n}" for n in ("GXSetCopyClamp", "GXNtsc480Prog", "OSGetSoundMode", "OSSetSoundMode", "PADSetSamplingRate"))
        add("pcsup", str(src / rel), pcsup_c + " " + ren)
    else:
        add("pcsup", str(src / rel), pcsup_c)
add("pcsup", str(src / "src/pc/version.cpp"), plat_cxx + f' -DMELEE_APP_VERSION=\\"{MELEE_VERSION}\\"')
# platform layer
pdir = src / "platforms/vita-hd/src"
skip = set(os.environ.get("PLAT_SKIP", "").split(",")) | ({"renderer_link_stub.c"} if os.environ.get("HD_STUB") != "1" else set())
if not TC_NEON_MEMOPS:
    skip.add("pk_neon_memops.c")
for g in sorted(glob.glob(str(pdir / "*.c"))):
    name = Path(g).name
    if name in skip: continue
    if name == "pk_neon_memops.c":
        memops_c = plat_c.replace(" -O2 ", " -O3 -fno-tree-loop-distribute-patterns -fno-builtin-memcpy -fno-builtin-memmove -fno-builtin-memset ", 1)
        add("platform", g, memops_c)
    else:
        add("platform", g, plat_c)
for g in sorted(glob.glob(str(pdir / "*.cpp"))):
    name = Path(g).name
    if name in skip or name.startswith("vgx_"): continue
    if name == "vgl_alloc_wrap.cpp":
        if HD_BACKEND == "gxm": continue
        add("platform", g, plat_cxx + f" -I{src}/vgx/vgx/src")
    else:
        add("platform", g, plat_cxx)
# vgx core (clang) + direct-GXM engine (when HD_BACKEND=gxm) + glue + host
vs = sorted(glob.glob(str(src / "vgx/vgx/src/*.cpp")))
for g in vs:
    if g.endswith("vgx_backend_null.cpp"): continue
    if HD_BACKEND == "gxm" and g.endswith("vgx_backend_gl.cpp"): continue
    if not FETWO and Path(g).name.startswith("vgx_twocore_b"): continue
    add("vgx", g, vgx_cxx)
if HD_BACKEND == "gxm":
    gxmdir = src / "platforms/vita-hd/gxm"
    for g in sorted(glob.glob(str(gxmdir / "*.cpp"))):
        add("vgx", g, vgx_cxx)
    add("vgx", str(src / "platforms/vita-hd/gxm_extras/ml_gxm_postfx.cpp"), vgx_cxx)
    add("shaderc", str(gxmdir / "shaderc/glsl_utils.c"), shaderc_c)
    for g in sorted(glob.glob(str(gxmdir / "shaderc/preprocessor/*.cpp"))):
        add("shaderc", g, shaderc_cxx)
else:
    (out / "libshaderc.a").unlink(missing_ok=True)
if FETWO:
    _b = sorted(Path(g).name for g in vs if Path(g).name.startswith("vgx_twocore_b"))
    assert len(_b) >= 8 and "vgx_twocore_b.cpp" in _b, f"GXV_FE_TWOCORE: the second instance's files are missing: {_b}"
add("glue", str(src / "sdk-gx/port/gx_glue.cpp"), glue_cxx)
_gl_only_hosts = {"vgx_host_vita_hd.cpp", "vgx_shaderpack_hd.cpp", "vgx_be_prep_host.cpp"}
_gxm_only_hosts = {"vgx_host_gxm_hd.cpp"}
for g in sorted(glob.glob(str(pdir / "vgx_*.cpp"))):
    name = Path(g).name
    if HD_BACKEND == "gxm" and name in _gl_only_hosts: continue
    if HD_BACKEND == "gl" and name in _gxm_only_hosts: continue
    add("glue", g, glue_cxx)
# On-Vita PGO runtime (ONLY compiled when TC_PGO=gen and/or TC_VGX_PGO=gen; never instrumented itself)
pgo_dir = pdir / "pgo"
if TC_PGO == "gen":
    add("pgo", str(pgo_dir / "gcov_vita.c"), plat_c + " -DMELEE_PGO_GEN=1")
if TC_VGX_PGO == "gen":
    pgo_rt_inc = [pgo_dir, pgo_dir / "compiler-rt/include", pgo_dir / "compiler-rt/profile"]
    pgo_rt_c = (f"{GCC} -std=gnu11 -O2 {NOUNW} {ARCH} -ffunction-sections -fdata-sections -fsigned-char -fno-short-enums "
                f"-fvisibility=hidden -DCOMPILER_RT_HAS_ATOMICS=1 -w {inc(pgo_rt_inc)}")
    for c_rel in ("vita_pgo_core.c", "vita_pgo_platform.c",
                  "compiler-rt/profile/InstrProfiling.c", "compiler-rt/profile/InstrProfilingBuffer.c",
                  "compiler-rt/profile/InstrProfilingInternal.c", "compiler-rt/profile/InstrProfilingValue.c",
                  "compiler-rt/profile/InstrProfilingWriter.c"):
        add("pgo", str(pgo_dir / c_rel), pgo_rt_c)
    add("pgo", str(pgo_dir / "vita_pgo.cpp"), plat_cxx + f" -DMELEE_VGX_PGO_GEN=1 -I{pgo_dir}")
if "pgo" not in groups:
    (out / "libpgo.a").unlink(missing_ok=True)
if TC_VGX_THINLTO and "vgx" in groups and "glue" in groups:
    thin_out = out / "vgx_glue_thinlto.o"
    lines.append(f"build {thin_out}: thinlto " + " ".join(map(str, groups["vgx"] + groups["glue"])))
    lines.append(f"build {out}/libvgx.a: ar {thin_out}")
    lines.append(f"build {out}/libglue.a: ar")
    for g, objs in groups.items():
        if g in ("vgx", "glue"): continue
        lines.append(f"build {out}/lib{g}.a: ar " + " ".join(map(str, objs)))
else:
    (out / "vgx_glue_thinlto.o").unlink(missing_ok=True)
    for g, objs in groups.items():
        lines.append(f"build {out}/lib{g}.a: ar " + " ".join(map(str, objs)))
lines.append("default " + " ".join(f"{out}/lib{g}.a" for g in groups))
(out / "build.ninja").write_text("\n".join(lines) + "\n")
print({g: len(o) for g, o in groups.items()}, "backend", HD_BACKEND, "version", MELEE_VERSION, "TC_WARN", TC_WARN, "TC_NEON_MEMOPS", int(TC_NEON_MEMOPS))
