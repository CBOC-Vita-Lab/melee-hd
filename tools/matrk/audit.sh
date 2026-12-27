#!/bin/bash
# Material write tracking: the completeness check.
#   tools/matrk/audit.sh <outdir> [jobs] [mat|jmtx]
# Compiles (syntax only) every game C file that names a material / texture / image / palette / pixel-engine type with
# -DHSD_MATRK_AUDIT, which makes every field the native material cache depends on const (forward.h). GCC then reports every place
# that writes such a field, takes a writable pointer to it or casts the const away: <outdir>/ALL, one "file:line: text" per site.
# jmtx: the same for HSD_JObj.mtx (draw_prep.h), over every file that names a joint.
set -u
OUT=$1; JOBS=${2:-1}; WHAT=${3:-mat}
case $WHAT in
mat)  DEF=HSD_MATRK_AUDIT; PAT="mobj|tobj|imagedesc|image_desc|tlut|pedesc|material|->mat" ;;
jmtx) DEF=HSD_JMTRK_AUDIT; PAT="jobj" ;;
*) echo "mat or jmtx"; exit 2 ;;
esac
cd "$(dirname "$0")/../.." || exit 2
mkdir -p "$OUT"; rm -f "$OUT"/*.txt
# (not -w: it would silence the qualifier warnings, i.e. every write through a function argument)
F="-DGXSetArray=host_aurora_GXSetArray -DMELEE_HOST32=1 -DMELEE_HOST_GXSDK=1 -DMELEE_PC=1 -DTARGET_PC=1 -Iextern/aurora/include -Isrc -Isrc/sdk_include -Isdk-gx/include -Ivgx/include -std=gnu11 -fpermissive -Wno-all -Wno-extra -Wno-scalar-storage-order -Werror=discarded-qualifiers -Werror=discarded-array-qualifiers -Werror=incompatible-pointer-types -Werror=cast-qual -fmax-errors=0 -fno-strict-aliasing -fsigned-char -fexec-charset=CP932 -include src/pc/compat.h -ftrack-macro-expansion=0 -fsyntax-only"
export F OUT DEF
# (left out: net_*, slp*: need libraries that are not here, and touch no game object of these types)
grep -rliE -e "$PAT" src/melee src/sysdolphin src/pc --include=*.c | grep -vE "src/pc/(net_|slp)" > "$OUT/files.lst"
one() {
    local n; n=$(echo "$1" | tr / _)
    gcc -D$DEF $F "$1" 2>&1 | grep -E "error:|fatal" | sort -u > "$OUT/$n.txt"
    if grep -qv "read-only" "$OUT/$n.txt"; then   # drop the reports that have nothing to do with these fields
        gcc $F "$1" 2>&1 | grep -E "error:|fatal" | sort -u > "$OUT/$n.base"
        comm -23 "$OUT/$n.txt" "$OUT/$n.base" > "$OUT/$n.t"; mv "$OUT/$n.t" "$OUT/$n.txt"; rm -f "$OUT/$n.base"
    fi
    [ -s "$OUT/$n.txt" ] || rm -f "$OUT/$n.txt"
}
export -f one
xargs -P "$JOBS" -n 1 bash -c 'one "$0"' < "$OUT/files.lst"
cat "$OUT"/*.txt 2>/dev/null | sort -u > "$OUT/ALL"
echo "$WHAT audit: $(wc -l < "$OUT/files.lst") files, $(wc -l < "$OUT/ALL") writer sites"
[ "$WHAT" = mat ] && python3 -I tools/matrk/check.py "$OUT/ALL"
