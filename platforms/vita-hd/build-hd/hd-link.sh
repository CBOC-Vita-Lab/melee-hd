#!/usr/bin/env bash
# Runs INSIDE the Vita build container after `ninja` built the archives.  usage: hd-link.sh <outdir-name e.g. hd-link-01>
# Link with the VitaSDK GCC, then eboot.bin (vita-elf-create + vita-make-fself) and the VPK (vita-mksfoex + vita-pack-vpk).
#
# Container layout (run-hd.sh mounts these): /src = the melee-hd tree (read-only), /work = build volume, /vdeps = prebuilt deps (lib/),
# /build = this folder (scripts, art/, release/), /out = results, /tls = mbedTLS, /profile = PGO data.
#
# TC_PLAYER=1 is the release build: title "Melee HD", APP_VER from /src/VERSION (v1.0.0 -> 01.00, v1.2.3 -> 01.23), the shader pack
# (HD_SHADERPACK, default /build/release/melee-hd.vsp) packed as app0:shaderpack/melee-hd.vsp, the exit-trace link wraps dropped (exit_trace.c
# compiles them out in release), tools/check_release_elf.py run on the shipped ELF.  A missing pack or a failed check stops the build
# (HD_RELEASE=0 turns both into warnings for a test link).
# The kubridge guard (BL8): when the tree has platforms/vita-hd/src/kubridge_guard.cpp, every kuKernelFlushCaches / kuPowerGetSysClockFrequency
# reference (the port's and vitaGL's) is wrapped to __wrap_* (older kubridge = unlinked import = jump to address 0 otherwise).
# The stdio guard: when the tree has platforms/vita-hd/src/stdio_guard.cpp, fopen/freopen/fdopen/tmpfile/fclose/remove/_lseek_r/__sfp*/pthread_create are wrapped (HD_STDIO_GUARD=0: not).
# NEON memops: when the tree has platforms/vita-hd/src/pk_neon_memops.c, memcpy/memmove/memset are wrapped with Cortex-A9 NEON (TC_NEON_MEMOPS=0: not).
# Hot-code ordering: HD_HOT_ORDER=<file> (or /profile/hot_order.ld when auto; HD_HOT_ORDER=0: off) passes GNU ld --section-ordering-file (make_hot_order.py).
# HD_KU_VERIFY=1 (always on in release) lists every relocation against a ku* symbol by function, to show that only the guard calls kubridge.
set -uo pipefail
export VITASDK=/opt/vitasdk PATH=/opt/vitasdk/bin:$PATH
W=/work/hd; VD=/vdeps/lib; N=${1:-hd-link-01}; ST=$W/pkg; mkdir -p $ST
HD_BACKEND=${HD_BACKEND:-gxm}
if [ "$HD_BACKEND" = "gxm" ]; then
  VGL=""
else
  VGL=${HD_VGL_LIB:-$VD/libvitaGL.a}   # HD_VGL_LIB: another libvitaGL.a (container path), e.g. a rebuilt one under /vdeps-L/lib
fi
S=/src; B=/build
cd $W
TITLE_ID=${TITLE_ID:-MLHD00001}
REL=0; [ "${TC_PLAYER:-0}" = "1" ] && REL=1
STRICT=${HD_RELEASE:-$REL}   # in-repo recipe: every TC_PLAYER=1 link is a release (HD_RELEASE=0 relaxes the checks for a test)
# ---- version (one source: the tree's VERSION file, vMAJOR.MINOR.PATCH) ----
VER=$(head -n1 "$S/VERSION" 2>/dev/null | tr -d '\r\n ')
APP_VER_REL=$(python3 -I -c '
import re,sys
m = re.match(r"^v?(\d+)\.(\d+)\.(\d+)", sys.argv[1])
if not m: print("01.00"); sys.exit()
a, b, c = map(int, m.groups())
print("%02d.%d%d" % (a, b, c) if b < 10 and c < 10 else "%02d.%02d" % (a, min(b, 99)))' "${VER:-v1.0.0}")
if [ $REL = 1 ]; then
  APP="Melee HD"; APP_VER=$APP_VER_REL
else
  APP="Melee HD (test)"; APP_VER=00.01
fi
echo "== package: \"$APP\" $TITLE_ID APP_VER=$APP_VER (backend=$HD_BACKEND, tree VERSION ${VER:-?}, TC_PLAYER=${TC_PLAYER:-0}, HD_RELEASE=$STRICT)"
rfail() { if [ "$STRICT" = "1" ]; then echo "RELEASE ERROR: $*"; exit 3; else echo "RELEASE WARNING: $*"; fi; }
printf 'int melee_hd_anchor;\n' > anchor.c; arm-vita-eabi-gcc -c anchor.c -o anchor.o
LIBS=""; for l in platform game sdkgx mtx libm pcsup; do LIBS="$LIBS $W/lib$l.a"; done
if [ "${TC_VGX_THINLTO:-1}" = "1" ] && [ -f "$W/vgx_glue_thinlto.o" ]; then
  LIBS="$LIBS $W/vgx_glue_thinlto.o"
else
  LIBS="$LIBS $W/libglue.a $W/libvgx.a"
fi
[ -f "$W/libshaderc.a" ] && LIBS="$LIBS $W/libshaderc.a"
[ -f "$W/libpgo.a" ] && LIBS="$LIBS $W/libpgo.a"
[ -f /tls/lib/libmbedtls.a ] && LIBS="$LIBS /tls/lib/libmbedtls.a /tls/lib/libmbedx509.a /tls/lib/libmbedcrypto.a"
SYS="-pthread -lSceGxm_stub -lSceDisplay_stub -lSceCtrl_stub -lSceMotion_stub -lSceTouch_stub -lSceAudio_stub -lSceKernelThreadMgr_stub -lSceSysmem_stub \
 -lSceIofilemgr_stub -lSceProcessmgr_stub -lSceShaccCg_stub -lSceCommonDialog_stub -lSceKernelDmacMgr_stub -lSceAppUtil_stub -lSceAppMgr_stub -lSceLibKernel_stub \
 -lSceKernelModulemgr_stub -lSceRtc_stub -lScePower_stub -lSceJpeg_stub -lSceSysmodule_stub -lSceNet_stub -lSceNetCtl_stub -lScePspnetAdhoc_stub_weak -lSceIme_stub -lm"
# Direct GXM backend never links vitaGL, so drop any -Wl,--wrap=vglSwapBuffers passed by older caller scripts.
if [ "$HD_BACKEND" = "gxm" ]; then
  _drop_vgl() { local o="" t; for t in $1; do case "$t" in
    -Wl,--wrap=vglSwapBuffers) echo "gxm: dropped $t" >&2 ;;
    *) o="$o $t" ;; esac; done; echo "$o"; }
  HD_LDEXTRA=$(_drop_vgl "${HD_LDEXTRA:-}"); TC_LDFLAGS=$(_drop_vgl "${TC_LDFLAGS:-}")
fi
# Release: exit_trace.c / watchdog.c compile their __wrap_* out (MELEE_VITA_RELEASE), so the test-build wraps would only break the link.
if [ $REL = 1 ] && [ "${TC_PGO:-}" != "gen" ] && [ "${TC_VGX_PGO:-}" != "gen" ]; then
  case " ${HD_EXTRA:-} ${TC_XFLAGS:-} " in
    *MELEE_VITA_RENDER_TRACE*) ;;
    *)
      _filt() { local o="" t; for t in $1; do case "$t" in
        -Wl,--wrap=sceKernelExitProcess|-Wl,--wrap=abort|-Wl,--wrap=__assert_func|-Wl,--wrap=exit|-Wl,--wrap=vglSwapBuffers) echo "release: dropped $t" >&2 ;;
        *) o="$o $t" ;; esac; done; echo "$o"; }
      HD_LDEXTRA=$(_filt "${HD_LDEXTRA:-}"); TC_LDFLAGS=$(_filt "${TC_LDFLAGS:-}") ;;
  esac
fi
PGO_LINK=""
PGO_LIBS=""
if [ "${TC_PGO:-}" = "gen" ]; then
  PGO_LINK="-Wl,-T,$B/gcov_info.ld"
  PGO_LIBS="-lgcov"
fi
if [ "${TC_PGO:-}" = "gen" ] || [ "${TC_VGX_PGO:-}" = "gen" ]; then
  for _w in sceKernelExitProcess exit abort; do
    case " ${HD_LDEXTRA:-} ${TC_LDFLAGS:-} ${PGO_LINK} " in
      *"--wrap=$_w"*) ;;
      *) PGO_LINK="$PGO_LINK -Wl,--wrap=$_w" ;;
    esac
  done
fi
FAST_TLS_WRAPS="-Wl,--wrap=__getreent -Wl,--wrap=pte_osTlsGetValue -Wl,--wrap=__emutls_get_address -Wl,-u,__wrap___getreent -Wl,-u,__wrap_pte_osTlsGetValue -Wl,-u,__wrap___emutls_get_address"
ENV_WRAPS="-Wl,--wrap=getenv -Wl,--wrap=setenv -Wl,--wrap=unsetenv -Wl,--wrap=putenv"
KU_WRAPS=""
if [ -f "$S/platforms/vita-hd/src/kubridge_guard.cpp" ]; then
  # -u: pull kubridge_guard.o out of libplatform.a even if only vitaGL (weak references, after the group) needed it; a weak reference
  # never extracts an archive member, and vitaGL would then see a null __wrap_* and silently take its no-kubridge path.
  KU_WRAPS="-Wl,--wrap=kuKernelFlushCaches -Wl,--wrap=kuPowerGetSysClockFrequency -Wl,-u,__wrap_kuKernelFlushCaches -Wl,-u,__wrap_kuPowerGetSysClockFrequency \
 -Wl,--require-defined=__wrap_kuKernelFlushCaches -Wl,--require-defined=__wrap_kuPowerGetSysClockFrequency"
  echo "== kubridge guard: ku* calls wrapped"
fi
STDIO_WRAPS=""
if [ -f "$S/platforms/vita-hd/src/stdio_guard.cpp" ] && [ "${HD_STDIO_GUARD:-1}" != "0" ]; then
  # stdio_guard.cpp: bounded 3 s recursive LwMutex around fopen/freopen/fdopen/tmpfile/fclose/__sfp/__sfp_lock_*,
  # safe _lseek_r on closed descriptors (with layout self-test), remove() rmdir fallback, 128 KiB pthread_create stack floor,
  # and direct-blocking pte_osSemaphoreCancellablePend (kills VitaSDK's 0.5-10 ms cancel polling loop).
  STDIO_WRAPS="-Wl,--wrap=fopen -Wl,--wrap=freopen -Wl,--wrap=fdopen -Wl,--wrap=tmpfile -Wl,--wrap=fclose -Wl,--wrap=remove -Wl,--wrap=_lseek_r \
 -Wl,--wrap=__sfp -Wl,--wrap=__sfp_lock_acquire -Wl,--wrap=__sfp_lock_release -Wl,--wrap=pthread_create -Wl,--wrap=pte_osSemaphoreCancellablePend \
 -Wl,-u,__wrap_fopen -Wl,-u,__wrap_freopen -Wl,-u,__wrap_fdopen -Wl,-u,__wrap_tmpfile -Wl,-u,__wrap_fclose -Wl,-u,__wrap_remove -Wl,-u,__wrap__lseek_r \
 -Wl,-u,__wrap___sfp -Wl,-u,__wrap___sfp_lock_acquire -Wl,-u,__wrap___sfp_lock_release -Wl,-u,__wrap_pthread_create -Wl,-u,__wrap_pte_osSemaphoreCancellablePend"
  echo "== stdio guard: fopen/freopen/fdopen/tmpfile/fclose/remove/_lseek_r/__sfp*/pthread_create/pte_osSemaphoreCancellablePend wrapped (HD_STDIO_GUARD=0: off)"
fi
VGL_ALLOC_WRAPS=""
if [ "$HD_BACKEND" = "gl" ] && [ -f "$S/platforms/vita-hd/src/vgl_alloc_wrap.cpp" ]; then
  # vgl_alloc_wrap.cpp: isolate GXV_ASYNC_SHADERS worker allocations strictly to newlib's thread-safe C heap (never vitaGL's unlocked pools).
  VGL_ALLOC_WRAPS="-Wl,--wrap=vglMalloc -Wl,--wrap=vglCalloc -Wl,--wrap=vglMemalign -Wl,--wrap=vglRealloc \
 -Wl,-u,__wrap_vglMalloc -Wl,-u,__wrap_vglCalloc -Wl,-u,__wrap_vglMemalign -Wl,-u,__wrap_vglRealloc"
  echo "== vgl alloc wrap: vglMalloc/vglCalloc/vglMemalign/vglRealloc wrapped for async shader worker"
fi
NEON_MEMOPS_WRAPS=""
if [ -f "$S/platforms/vita-hd/src/pk_neon_memops.c" ] && [ "${TC_NEON_MEMOPS:-1}" != "0" ]; then
  NEON_MEMOPS_WRAPS="-Wl,--wrap=memcpy -Wl,--wrap=memmove -Wl,--wrap=memset \
 -Wl,--wrap=__aeabi_memmove -Wl,--wrap=__aeabi_memmove4 -Wl,--wrap=__aeabi_memmove8 \
 -Wl,--wrap=__aeabi_memclr -Wl,--wrap=__aeabi_memclr4 -Wl,--wrap=__aeabi_memclr8 \
 -Wl,--wrap=__aeabi_memset -Wl,--wrap=__aeabi_memset4 -Wl,--wrap=__aeabi_memset8 \
 -Wl,-u,__wrap_memcpy -Wl,-u,__wrap_memmove -Wl,-u,__wrap_memset \
 -Wl,-u,__wrap___aeabi_memmove -Wl,-u,__wrap___aeabi_memmove4 -Wl,-u,__wrap___aeabi_memmove8 \
 -Wl,-u,__wrap___aeabi_memclr -Wl,-u,__wrap___aeabi_memclr4 -Wl,-u,__wrap___aeabi_memclr8 \
 -Wl,-u,__wrap___aeabi_memset -Wl,-u,__wrap___aeabi_memset4 -Wl,-u,__wrap___aeabi_memset8"
  echo "== neon memops: memcpy/memmove/memset + __aeabi_mem{move,clr,set}{,4,8} wrapped (TC_NEON_MEMOPS=0: off)"
fi
HOT_ORDER=""
HOT_ORDER_FILE=""
if [ "${HD_HOT_ORDER:-auto}" != "0" ]; then
  if [ "${HD_HOT_ORDER:-auto}" = "auto" ]; then
    [ -f /profile/hot_order.ld ] && HOT_ORDER_FILE="/profile/hot_order.ld"
  elif [ -f "$HD_HOT_ORDER" ]; then
    HOT_ORDER_FILE="$HD_HOT_ORDER"
  else
    echo "== hot order: WARNING: HD_HOT_ORDER=$HD_HOT_ORDER not found; linking without section ordering" >&2
  fi
  if [ -n "$HOT_ORDER_FILE" ]; then
    HOT_ORDER="-Wl,--section-ordering-file,$HOT_ORDER_FILE"
    echo "== hot order: GNU ld --section-ordering-file $HOT_ORDER_FILE (HD_HOT_ORDER=0: off)"
  fi
fi
SWAP_WRAP=""
if [ "$HD_BACKEND" = "gl" ] && [ "${TC_PLAYER:-0}" != "1" ]; then
  case " ${HD_LDEXTRA:-} ${TC_LDFLAGS:-} " in
    *"--wrap=vglSwapBuffers"*) ;;
    *) SWAP_WRAP="-Wl,--wrap=vglSwapBuffers" ;;
  esac
fi
WAITSTATS_WRAPS=""
if [ $REL = 0 ]; then
  WAITSTATS_WRAPS="-Wl,--wrap=sceGxmEndScene -Wl,--wrap=sceGxmDisplayQueueAddEntry -Wl,--wrap=sceGxmReserveVertexDefaultUniformBuffer -Wl,--wrap=sceGxmReserveFragmentDefaultUniformBuffer -Wl,--wrap=sceGxmTransferFinish -Wl,--wrap=sceGxmDraw -Wl,--wrap=sceKernelWaitSema -Wl,--wrap=sceKernelDelayThread -Wl,--wrap=sceGxmFinish -Wl,--wrap=sceGxmBeginScene -Wl,--wrap=sceGxmNotificationWait"
fi
MEM_WRAPS=""
if [ $REL = 0 ] && [ -f "$S/platforms/vita-hd/src/bigpages.c" ]; then
  # bigpages.c: how the C library's heap and vitaGL's pool are asked for (MELEE_HEAP_PAGES, default the plain call); pmu_stats.c: ScePerf, a weak import.
  MEM_WRAPS="-Wl,--wrap=sceKernelAllocMemBlock -Wl,-u,__wrap_sceKernelAllocMemBlock"
  for _p in Reset SelectEvent Start Stop GetCounterValue; do MEM_WRAPS="$MEM_WRAPS -Wl,-u,scePerfArmPmon$_p"; done
  SYS="$SYS -lScePerf_stub_weak"
  echo "== memory switches: sceKernelAllocMemBlock wrapped, ScePerf linked weakly (test build)"
fi
LINK_FLAGS="-fno-short-enums -Wl,-q -Wl,-z,nocopyreloc -Wl,--defsym=__sce_headroom=0x1000 -Wl,--gc-sections $HOT_ORDER -Wl,-Map,$W/melee_hd.map $FAST_TLS_WRAPS $ENV_WRAPS $KU_WRAPS $STDIO_WRAPS $VGL_ALLOC_WRAPS $NEON_MEMOPS_WRAPS $PGO_LINK $SWAP_WRAP $WAITSTATS_WRAPS $MEM_WRAPS ${HD_LDEXTRA:-} ${TC_LDFLAGS:-}"
# hd_ime_open: the online screens' keyboard (src/ime_vita.cpp). Every use of hd_ime_* is a weak reference, and a weak reference never pulls an object
# out of an archive: 1.2 and 1.3 shipped without the keyboard. --require-defined pulls it in, and stops the link if it is gone.
echo "== link $(date)"
arm-vita-eabi-g++ $LINK_FLAGS -Wl,-u,main anchor.o -Wl,--start-group $LIBS -Wl,--end-group \
  $VGL $VD/libvitashark.a $VD/libSceShaccCgExt.a $VD/libmathneon.a $VD/libtaihen_stub.a $VD/libkubridge_stub_weak.a $SYS $PGO_LIBS \
  -Wl,--require-defined=pthread_cancel -Wl,--require-defined=kuKernelFlushCaches -Wl,--require-defined=kuPowerGetSysClockFrequency \
  -Wl,--require-defined=hd_ime_open \
  -Wl,--require-defined=sceImeDialogInit -Wl,--require-defined=sceImeDialogGetStatus -Wl,--require-defined=sceImeDialogGetResult -Wl,--require-defined=sceImeDialogTerm -Wl,--require-defined=sceImeDialogAbort \
  -o melee_hd.elf > $W/link.log 2>&1
rc=$?
echo "link rc=$rc"
grep -c "undefined reference" $W/link.log
if [ $rc -ne 0 ]; then
  grep -o "undefined reference to \`[^']*'" $W/link.log | sort | uniq -c | sort -rn | head -${UNDEF_N:-150}
  grep -v "undefined reference" $W/link.log | head -40
  exit $rc
fi
ls -l melee_hd.elf
arm-vita-eabi-size melee_hd.elf
arm-vita-eabi-size -A melee_hd.elf | head -30
echo "== link sanity: pthread weak-undef & __env_lock"
_weak_pt=$(arm-vita-eabi-nm melee_hd.elf | grep -E ' w pthread_' || true)
if [ -n "$_weak_pt" ]; then
  echo "LINK ERROR: weak-undefined pthread_* symbols found:" >&2
  echo "$_weak_pt" >&2
  exit 3
fi
_env_sz_hex=$(arm-vita-eabi-nm -S melee_hd.elf | awk '$4 == "__env_lock" { print $2; exit }')
if [ -z "$_env_sz_hex" ] || [ $((16#${_env_sz_hex})) -le 8 ]; then
  echo "LINK ERROR: __env_lock missing or empty newlib stub (size=0x${_env_sz_hex:-0})" >&2
  exit 3
fi
echo "== link sanity ok: 0 weak-undef pthread_*; __env_lock size=0x${_env_sz_hex} ($((16#${_env_sz_hex})) bytes)"
if [ "$HD_BACKEND" = "gxm" ]; then
  _vgl_syms=$(arm-vita-eabi-nm melee_hd.elf | grep -iE ' [TtDdBbRrWwUu] .*vgl' || true)
  if [ -n "$_vgl_syms" ]; then
    echo "LINK ERROR: HD_BACKEND=gxm ELF still contains vitaGL symbols:" >&2
    echo "$_vgl_syms" | head -30 >&2
    exit 3
  fi
  echo "== direct-GXM sanity ok: 0 vitaGL symbols in melee_hd.elf"
fi
if [ -n "$HOT_ORDER_FILE" ] && [ -f "$B/make_hot_order.py" ]; then
  echo "== hot order check"
  python3 -I "$B/make_hot_order.py" check --order "$HOT_ORDER_FILE" --map "$W/melee_hd.map" || rfail "hot_order.ld check failed"
fi
if [ -f "$S/tools/check_weak_link.py" ]; then
  echo "== placeholders"
  arm-vita-eabi-nm -A $W/lib*.a 2>/dev/null | python3 -I "$S/tools/check_weak_link.py" "$W/melee_hd.map" || rfail "a placeholder was linked instead of the real function, or a function was left out (see above)"
fi
rm -f $W/ku_refs.txt
if [ -n "$KU_WRAPS" ] && { [ $REL = 1 ] || [ "${HD_KU_VERIFY:-0}" = "1" ]; }; then
  # Every relocation against a ku* symbol, by the function holding it (-Wl,-q keeps them): only kubridge_guard.cpp (__wrap_ku*, and its
  # StubOf, which reads the stubs) may name the plain stub symbols; everyone else must name __wrap_ku*.
  echo "== kubridge references (count, function: relocation -> symbol)"
  arm-vita-eabi-objdump -dr melee_hd.elf | awk '
    /^[0-9a-f]+ <.*>:$/ { fn = $2; gsub(/[<>:]/, "", fn); next }
    /R_ARM_/ && /(ku[A-Z][A-Za-z]*|__wrap_ku|__real_ku)/ { print fn ": " $2 " -> " $3 }' | sort | uniq -c | tee $W/ku_refs.txt
  if grep -vE "__wrap_ku|StubOf|Linked" $W/ku_refs.txt | grep -qE " -> ku(KernelFlushCaches|PowerGetSysClockFrequency)"; then
    rfail "a ku* call does not go through kubridge_guard (see the lines above)"
  fi
  arm-vita-eabi-nm melee_hd.elf | grep -E " (__wrap_ku[A-Za-z]*|ku(KernelFlushCaches|PowerGetSysClockFrequency))$"
fi
arm-vita-eabi-strip --strip-debug -o melee_hd_stripped.elf melee_hd.elf
if [ $REL = 1 ]; then
  if [ -f "$S/tools/check_release_elf.py" ]; then
    python3 -I "$S/tools/check_release_elf.py" melee_hd_stripped.elf || rfail "check_release_elf.py found test-only code or local paths in the release ELF"
  else
    rfail "this tree has no tools/check_release_elf.py: release ELF not checked"
  fi
fi
echo "== segment gap check (64 KiB LOAD[0]->LOAD[1] headroom for vita-elf-create)"
_seg_gap_rc=0
arm-vita-eabi-readelf -l -W melee_hd_stripped.elf | python3 -I -c '
import sys
loads = [l.split() for l in sys.stdin if l.split()[:1] == ["LOAD"]]
if len(loads) < 2:
    print("segment gap: <2 LOAD segments (skipped)")
    sys.exit(0)
seg0_end = int(loads[0][2], 16) + int(loads[0][5], 16)
seg1_vaddr = int(loads[1][2], 16)
gap = seg1_vaddr - seg0_end
print("segment gap: %d bytes (LOAD0 end 0x%x -> LOAD1 vaddr 0x%x)" % (gap, seg0_end, seg1_vaddr))
sys.exit(1 if 0 <= gap < 6144 else 0)' || _seg_gap_rc=$?
if [ "$_seg_gap_rc" -ne 0 ]; then
  echo "WARNING: LOAD[0]->LOAD[1] segment gap < 6144 bytes — vita-elf-create SCE data (~4-5 KiB) may overlap segment 1 (consider padding .rodata by 4 KiB)" >&2
  if [ "${HD_SEG_GAP_STRICT:-0}" = "1" ]; then
    rfail "segment gap < 6144 bytes before vita-elf-create"
  fi
fi
vita-elf-create melee_hd_stripped.elf melee_hd.velf || { echo "LINK ERROR: vita-elf-create failed (see segment gap above)" >&2; exit 3; }
vita-make-fself -c melee_hd.velf eboot.bin
vita-mksfoex -s TITLE_ID=$TITLE_ID -s APP_VER=$APP_VER -d ATTRIBUTE2=12 "$APP" param.sfo
mkdir -p $ST/sce_sys/livearea/contents
ART=$B/art
[ -f "$ART/icon0.png" ] || { python3 -I "$B/make_art.py" "$W/art" >/dev/null; ART=$W/art; }
cp $ART/icon0.png $ST/sce_sys/icon0.png; cp $ART/bg0.png $ST/sce_sys/livearea/contents/bg0.png; cp $ART/startup.png $ST/sce_sys/livearea/contents/startup.png; cp $ART/template.xml $ST/sce_sys/livearea/contents/template.xml
PACK_ARG=""
if [ "$HD_BACKEND" = "gxm" ]; then
  _PACK_DEF="$B/release/melee-hd.gxp"; _PACK_NAME="melee-hd.gxp"
else
  _PACK_DEF="$B/release/melee-hd.vsp"; _PACK_NAME="melee-hd.vsp"
fi
if [ $REL = 1 ] || { [ -n "${HD_SHADERPACK:-}" ] && [ -f "$HD_SHADERPACK" ]; }; then   # (a test build only when it is given one)
  PACK=${HD_SHADERPACK:-$_PACK_DEF}
  if [ -f "$PACK" ]; then
    cp -f "$PACK" "$ST/$_PACK_NAME"; PACK_ARG="-a $ST/$_PACK_NAME=shaderpack/$_PACK_NAME"
    echo "== shader pack: $PACK ($(wc -c < "$PACK") bytes, sha256 $(sha256sum "$PACK" | cut -c1-16))"
  else
    rfail "no shader pack at $PACK: the VPK has no app0:shaderpack/$_PACK_NAME (first start compiles every shader)"
  fi
fi
# Licence texts travel with the binary: an installer may hand the player the VPK alone.
LIC_ARGS=()
for f in "$S/LICENSE" "$S/THIRD_PARTY_NOTICES.md" "$S"/licenses/* "$S/vgx/vgx/third_party/LICENSE" "$S/src/pc/libm/LICENSE" "$S/extern/aurora/LICENSE"; do
  [ -f "$f" ] || continue
  n=${f#"$S"/}; n=${n#licenses/}
  LIC_ARGS+=(-a "$f=licenses/${n//\//_}")
done
[ ${#LIC_ARGS[@]} -gt 0 ] || rfail "no licence texts found to package"
vita-pack-vpk -s param.sfo -b eboot.bin \
  -a $ST/sce_sys/icon0.png=sce_sys/icon0.png -a $ST/sce_sys/livearea/contents/bg0.png=sce_sys/livearea/contents/bg0.png \
  -a $ST/sce_sys/livearea/contents/startup.png=sce_sys/livearea/contents/startup.png -a $ST/sce_sys/livearea/contents/template.xml=sce_sys/livearea/contents/template.xml \
  $PACK_ARG "${LIC_ARGS[@]}" MeleeHD-test.vpk
mkdir -p /out/$N
cp -f MeleeHD-test.vpk eboot.bin melee_hd.map /out/$N/; cp -f melee_hd.elf /out/$N/melee_hd.elf
SUMS="MeleeHD-test.vpk eboot.bin"
if [ $REL = 1 ]; then
  RV=Melee-HD-Vita.vpk   # the published release file name (docs)
  cp -f MeleeHD-test.vpk /out/$N/$RV; SUMS="$RV $SUMS"
fi
[ -f $W/ku_refs.txt ] && cp -f $W/ku_refs.txt /out/$N/
( cd /out/$N && sha256sum $SUMS > SHA256SUMS && cat SHA256SUMS && ls -l )
