#!/bin/sh
# Syntax-check (and warn on) every source of the platform layer with the repo's own Dolphin headers and the psp2 stub headers in tests/stubs.
# NOT a build: VitaSDK is not needed.  Compiler: CC / CXX, else the armhf cross compiler (32-bit ARM, signed char, 32-bit enums: the Vita data
# model) when installed, else the host gcc / g++ (64-bit: a type that differs only on a 64-bit host, e.g. uint64_t vs unsigned long long, is
# reported too).  vgx_*.cpp are skipped: they are the renderer glue, built with clang against vitaGL / GLES2 (not stubbed here).
# Exit status: 1 when any file has an error (STRICT=1: any diagnostic at all).
cd "$(dirname "$0")/.." || exit 1
REPO=../..   # relative: the include list below is word-split, and the checkout path may hold spaces
if [ -z "${CC:-}" ]; then
    if command -v arm-linux-gnueabihf-gcc >/dev/null 2>&1; then CC=arm-linux-gnueabihf-gcc; CXX=${CXX:-arm-linux-gnueabihf-g++}
    else CC=gcc; CXX=${CXX:-g++}; echo "syntax check: no armhf cross compiler, using the host's $CC / $CXX"; fi
fi
CXX=${CXX:-g++}
INC="-Itests/stubs -Isrc -I$REPO/vgx/include -I$REPO/sdk-gx/include -I$REPO/extern/aurora/include -I$REPO/src -I$REPO/src/sdk_include -I$REPO/src/sysdolphin/baselib"
fail=0
check() {   # <file> <output>
    [ -n "$2" ] || return 0
    echo "== $1"; echo "$2" | head -30
    if [ "${STRICT:-0}" = 1 ] || echo "$2" | grep -q "error:"; then fail=1; fi
}
for f in src/*.c; do
    out=$($CC -fsigned-char -fno-short-enums -fsyntax-only -std=gnu11 -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -Wno-sign-compare \
        -include stdint.h -include stddef.h -include game_compat/vita_compat.h -D_GNU_SOURCE -D__vita__ -DTARGET_PC -DTARGET_VITA -DMELEE_VITA_RELEASE_CHECK \
        $INC "$@" "$f" 2>&1)
    check "$f" "$out"
done
for f in src/*.cpp; do
    case "$f" in src/vgx_*.cpp) continue ;; esac
    extra=""
    [ "$f" = src/title_art.cpp ] && extra="-Itests/stubs_titleart"   # the worker uses more of psp2 than the shared stubs declare
    out=$($CXX $extra -fsigned-char -fno-short-enums -fsyntax-only -std=gnu++17 -Wall -Wextra -Wno-unused-parameter -D_GNU_SOURCE -DTARGET_PC -DTARGET_VITA \
        $INC "$@" "$f" 2>&1)
    check "$f" "$out"
done
[ $fail = 0 ] && echo "syntax check: no errors"
exit $fail
