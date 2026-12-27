#!/bin/bash
# Serial-vs-parallel / shortcuts-on-vs-off per-frame simulation hash matrix (host build).
#   run_matrix.sh <melee_host64 binary> <GALE01 disc> <outdir> [frames] [jobs]
# Every combo (stage x fighter group, plus scripted human-input runs) runs in four configs:
#   ref  = Core 3 split off, sim shortcuts off  (the decomp / GameCube path)
#   c3   = Core 3 split on,  shortcuts off
#   sc   = Core 3 split off, shortcuts on
#   both = Core 3 split on,  shortcuts on       (the shipping offline default)
# with MELEE_HOST_SIMHASH (host/src/host_state.c) writing one hash per fight frame. compare.py prints the table.
# Extra configs: SIMHASH_EXTRA="name:ENV=V,ENV2=V2 ..." (e.g. per-bit isolation "m20:MELEE_SIM_SHORTCUTS=0x20").
set -u
BIN=$1; DISC=$2; OUT=$3; FRAMES=${4:-3600}; JOBS=${5:-3}
mkdir -p "$OUT"
# StKind: 2 FoD, 3 PStadium, 6 Brinstar, 7 Corneria, 10 Mute City, 11 Rainbow Cruise, 13 Great Bay, 23 Poke Floats, 24 Big Blue,
# 25 Icicle Mountain, 31 Battlefield, 32 FD
STAGES=${SIMHASH_STAGES:-"2 3 6 7 10 11 13 23 24 25 31 32"}
# fighter groups (4 consecutive CharacterKinds, wrapping): 0 Falcon/DK/Fox/G&W, 4 Kirby/Bowser/Link/Luigi, 8 Mario/Marth/Mewtwo/Ness,
# 12 Peach/Pikachu/ICs/Puff, 16 Samus/Yoshi/Zelda/Sheik, 20 Falco/YLink/Doc/Roy, 24 Pichu/Ganon/Falcon/DK
FGROUPS=(${SIMHASH_GROUPS:-0 4 8 12 16 20 24})
# each stage runs SIMHASH_GROUPS_PER_STAGE groups (default 3), rotated so every group meets several stages
PER=${SIMHASH_GROUPS_PER_STAGE:-3}
CONFIGS="ref:MELEE_CORE3_ANIM=0,MELEE_SIM_SHORTCUTS=0 ${SIMHASH_BASE_CONFIGS-c3:MELEE_CORE3_ANIM=1,MELEE_SIM_SHORTCUTS=0 sc:MELEE_CORE3_ANIM=0,MELEE_SIM_SHORTCUTS=1 both:MELEE_CORE3_ANIM=1,MELEE_SIM_SHORTCUTS=1} ${SIMHASH_EXTRA:-}"
# Scripted human input on port 1 (Link vs CPU Mario): walk, jab, grabs + throws, shield, specials, jumps, smash, in a 120-frame cycle.
script() {
  local f=120 s=""
  while [ $f -lt $FRAMES ]; do
    s+="$((f))-$((f+20)):SX=1,$((f+22)):Z,$((f+30)):SX=1,$((f+40)):A,$((f+48)):Z,$((f+56)):SY=-1,$((f+64)):B,$((f+70)):X,$((f+76))-$((f+90)):R,$((f+92)):SX=-1|A,$((f+100)):Z,$((f+106)):SY=1,$((f+112)):CX=1,"
    f=$((f+120))
  done
  echo "${s%,}"
}
INPUT=$(script)
: > "$OUT/jobs.txt"
si=0
# SIMHASH_COMBOS="<stage>:<group> ..." replaces the stage x group rotation (bisecting divergent combos)
if [ -n "${SIMHASH_COMBOS:-}" ]; then
  for sg in $SIMHASH_COMBOS; do
    for c in $CONFIGS; do echo "cpu4 ${sg%%:*} ${sg#*:} ${c%%:*} ${c#*:}" >> "$OUT/jobs.txt"; done
  done
  STAGES=""
fi
for st in $STAGES; do
  for ((k = 0; k < PER && k < ${#FGROUPS[@]}; k++)); do
    g=${FGROUPS[$(( (si + 2 * k) % ${#FGROUPS[@]} ))]}
    for c in $CONFIGS; do echo "cpu4 $st $g ${c%%:*} ${c#*:}" >> "$OUT/jobs.txt"; done
  done
  si=$((si + 1))
done
INPUT_STAGES=${SIMHASH_INPUT_STAGES:-"31 32 23 2"}
for st in $INPUT_STAGES; do
  for c in $CONFIGS; do echo "human $st - ${c%%:*} ${c#*:}" >> "$OUT/jobs.txt"; done
done
run1() {
  local mode=$1 st=$2 g=$3 cfg=$4 envs=$5 tag
  tag="$mode-s$st-g$g-$cfg"
  local -a e=(MELEE_HOST_SIMHASH="$OUT/$tag.hash" MELEE_DEBUG_VS_ITEMS="${SIMHASH_ITEMS:-2}")
  IFS=',' read -ra kv <<< "$envs"; e+=("${kv[@]}")
  if [ "$mode" = cpu4 ]; then
    e+=(MELEE_HOST_FIGHTER_BASE="$g")
    env "${e[@]}" timeout 900 "$BIN" "$DISC" --vs cpu4 --stage "$st" --frames "$FRAMES" > "$OUT/$tag.log" 2>&1
  else
    env "${e[@]}" timeout 900 "$BIN" "$DISC" --vs cpu --stage "$st" --frames "$FRAMES" --input "$INPUT" > "$OUT/$tag.log" 2>&1
  fi
  local rc=$?
  echo "$tag rc=$rc lines=$(grep -c '^f' "$OUT/$tag.hash" 2>/dev/null)"
  grep -m3 "^\[sim\]\|CORE3_ANIM" "$OUT/$tag.log" > "$OUT/$tag.sim" 2>/dev/null
  # keep only the tail of the log
  tail -c 4000 "$OUT/$tag.log" > "$OUT/$tag.log.t" && mv "$OUT/$tag.log.t" "$OUT/$tag.log"
}
export -f run1; export BIN DISC OUT FRAMES INPUT
xargs -P "$JOBS" -L 1 bash -c 'run1 "$@"' _ < "$OUT/jobs.txt" > "$OUT/runs.txt"
python3 "$(dirname "$0")/compare.py" "$OUT"
