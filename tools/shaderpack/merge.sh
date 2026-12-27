#!/usr/bin/env bash
# merge.sh <mhs_tool> <dump folder of harvest.sh> <out.mhs> [older pack.vsp or list.mhs]   merges the dumps in the order of the legs and prints what each leg added.
# Two inputs that harvest.sh does not make are taken at the end when the folder has them: closure.*.mhs (predicted texts, melee_host64_gx --close-keys) and
# carry.*.mhs (texts of an older list that no run met).
set -u
TOOL=$1; D=$2; OUT=$3; OLD=${4:-}
IN=()
for leg in stages chars items hats forms results classic adventure allstar events targets stadium special movies trophies menus online safe options cross cross1p levels long closure carry; do
    while IFS= read -r f; do [ "$(stat -c %s "$f")" -ge 24 ] && IN+=("$f"); done < <(ls "$D/$leg".*.mhs 2>/dev/null | sort -V)
done
[ ${#IN[@]} -gt 0 ] || { echo "no dumps in $D"; exit 1; }
"$TOOL" merge "$OUT" "${IN[@]}" > "${OUT%.mhs}.merge.txt" || exit 1
tail -2 "${OUT%.mhs}.merge.txt"
"$TOOL" curve "${IN[@]}" | tee "${OUT%.mhs}.curve.txt"
[ -n "$OLD" ] && { "$TOOL" diff "$OUT" "$OLD" > "${OUT%.mhs}.diff.txt"; tail -1 "${OUT%.mhs}.diff.txt"; }
grep -v 'rc=0$' "$D/runs.txt" | sort | uniq | head -60
