#!/usr/bin/env bash
# Melee HD shader harvest: takes the host harness (GX SDK -> vgx -> GL) through the whole game and dumps every shader text it makes (GXV_SHADER_DUMP).
# Runs INSIDE the melee-host-arm64 container (docs/SHADERPACK.md has the one command for the whole procedure).
#   harvest.sh <melee_host64_gx> <disc> <outdir> <leg>[,<leg>...] [jobs]
#   legs (in the order `all` runs them):
#     stages    every VS stage, four CPUs, items on; again with four random pads and every item falling (2 x 29 runs)
#     chars     all 26 characters, random pads (every special, smash, throw, taunt), no items, two stages, other costumes; again as CPUs
#     items     every item and every Pokemon, on six stages, five cycles
#     hats      Kirby with each of the copy abilities, random pads
#     forms     all characters metal / invisible / both, small and giant
#     results   the victory of each character (results screen)
#     classic adventure allstar   every state of the 1P modes: splash screens, fights, bonus stages, cut-scenes, game over
#     events targets stadium      Event 1-51, Target Test x 26, Home-Run Contest and the Multi-Man modes
#     special   Special Melee modes, camera mode, training, sudden death, tournament
#     movies    opening, How to Play, cut-scenes, credits, endings, trophy fall, challenger, prizes
#     trophies  gallery, collection, lottery with every trophy owned
#     menus     every menu page with random pads, title, character and stage select
#     online    the online hub / lobby screens as far as they work without a server
#     safe      menus and stages with Safe Start's switches
#     options   a short tour again under each graphics option that changes a shader text (docs/SHADERPACK.md has the list)
#     cross     every character on every stage; cross1p: other characters in every 1P fight (materials x lights x fog)
#     levels    the Adventure levels from end to end; Event 1-51 with other characters
#     long      long random runs with other seeds: how much is left to find
# env: NULLGL=<nullgl.so> (tools/shaderpack/nullgl.c: seconds a run; without it llvmpipe draws every picture and a run takes minutes), HARVEST_ENV="K=V ..." extra switches (none are
#      needed: the harness takes the console's own defaults from the tree), HARVEST_X=<n> run length in percent (default 100), HARVEST_OPT=<MELEE_HOST_OPT list>
# Every run writes <outdir>/<leg>.<name>.mhs and .log; <outdir>/runs.txt has the exit codes (124 = cut by the time limit, 134/139 = the harness crashed: what it
# had dumped is kept). A run is a few seconds long, so nothing is shared or resumed: delete a .mhs to run it again.
set -u
EXE=$1; DISC=$2; OUT=$3; LEGS=$4; JOBS=${5:-3}
X=${HARVEST_X:-100}
mkdir -p "$OUT/keys"
export EGL_PLATFORM=surfaceless LIBGL_ALWAYS_SOFTWARE=1 MELEE_HOST_GX_RENDER=960x544 MELEE_HOST_GX_HASH=0 MELEE_HOST_HUD_MODE=1 MELEE_HOST_BOOT_LOG=0
export MELEE_HOST_OPT="${HARVEST_OPT:-unlock_all=1}"
export MELEE_STAGE_BAKE=${MELEE_STAGE_BAKE:-0}   # stages as the game draws them; the stages leg's CPU runs are made with the baked meshes too
[ -n "${NULLGL:-}" ] && export LD_PRELOAD_HARNESS="$NULLGL"
for kv in ${HARVEST_ENV:-}; do export "$kv"; done
LEG=
run() {   # run <name> <frames> [VAR=val ...] [-- <host args...>]
    local name=$LEG.$1 fr=$(($2 * X / 100)); shift 2
    [ -s "$OUT/$name.mhs" ] && grep -q "^$name rc=0$" "$OUT/runs.txt" 2>/dev/null && return
    local envs=()
    while [ $# -gt 0 ] && [ "$1" != "--" ]; do envs+=("$1"); shift; done
    [ $# -gt 0 ] && shift
    while [ "$(jobs -rp | wc -l)" -ge "$JOBS" ]; do wait -n 2>/dev/null || sleep 0.2; done
    (   env "${envs[@]}" ${LD_PRELOAD_HARNESS:+LD_PRELOAD="$LD_PRELOAD_HARNESS"} GXV_SHADER_DUMP="$OUT/$name.mhs" MELEE_HOST_KEY_DUMP="$OUT/keys/$name.keys" \
            timeout -k 5 "${HARVEST_TIMEOUT:-240}" "$EXE" "$DISC" --wide --frames "$fr" "$@" > "$OUT/$name.log" 2>&1
        rc=$?; echo "$name rc=$rc" >> "$OUT/runs.txt"
        [ "$(stat -c %s "$OUT/$name.log")" -gt 400000 ] && { head -c 100000 "$OUT/$name.log"; echo; echo ...; tail -c 100000 "$OUT/$name.log"; } > "$OUT/$name.log.t" && mv "$OUT/$name.log.t" "$OUT/$name.log" ) &
}
MODE_CLASSIC=3 MODE_ADVENTURE=4 MODE_ALLSTAR=5
VS="MELEE_HOST_VS=cpu4"
MK="MELEE_HOST_PORTS=4 MELEE_HOST_VS_HUMANS=15"
STAGES=${HARVEST_STAGES:-2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 22 23 24 25 27 28 29 30 31 32}

leg_stages() { local st; for st in $STAGES; do
    run cpu-$st 7200 $VS MELEE_DEBUG_VS_ITEMS=3 -- --stage $st
    run baked-$st 2400 $VS MELEE_STAGE_BAKE=1 -- --stage $st
    run mk-$st 7200 $VS $MK MELEE_HOST_MONKEY=$st MELEE_HOST_FIGHTER_BASE=$((st * 4 % 26)) MELEE_HOST_TOUR_ITEMS=97 -- --stage $st; done; }
leg_chars() { local b c=0; for b in 0 4 8 12 16 20 24; do for st in 31 3 12; do c=$((c + 1))
    run mk-$b-$st 10800 $VS $MK MELEE_HOST_MONKEY=$((c + 100)) MELEE_HOST_FIGHTER_BASE=$b MELEE_HOST_VS_COLOR=$((c % 4)) -- --stage $st
    run cpu-$b-$st 5400 $VS MELEE_DEBUG_VS_ITEMS=1 MELEE_HOST_FIGHTER_BASE=$b MELEE_HOST_VS_COLOR=$(((c + 1) % 4)) MELEE_SEED=$c -- --stage $st; done; done; }
leg_items() { local i=0 st; for st in 31 2 32 7 16 28; do i=$((i + 1))
    run items-$st 10800 $VS $MK MELEE_HOST_MONKEY=$((i + 200)) MELEE_HOST_FIGHTER_BASE=$((i * 4)) MELEE_HOST_TOUR_ITEMS=53 -- --stage $st
    run itemscpu-$st 10800 $VS MELEE_HOST_FIGHTER_BASE=$((i * 4 + 2)) MELEE_HOST_TOUR_ITEMS=41 MELEE_DEBUG_VS_ITEMS=4 -- --stage $st
    run pokemon-$st 10800 $VS $MK MELEE_HOST_MONKEY=$((i + 300)) MELEE_HOST_FIGHTER_BASE=$((i * 4 + 1)) MELEE_HOST_TOUR_POKEMON=170 MELEE_DEBUG_VS_PLAYERS=3 -- --stage $st; done; }
leg_hats() { local i; for i in 1 2 3 4 5 6; do
    run k$i 10800 $VS $MK MELEE_HOST_MONKEY=$((i + 400)) MELEE_HOST_VS_KINDS=4,4,4,$((i * 4)) MELEE_HOST_VS_COLOR=$((i % 6)) MELEE_HOST_TOUR_HATS=$((290 + i)) -- --stage $((i % 2 ? 31 : 3)); done; }
leg_forms() { local b f; for b in 0 4 8 12 16 20 24; do for f in 1 2 3; do
    run f$f-$b 5400 $VS $MK MELEE_HOST_MONKEY=$((b + f + 500)) MELEE_HOST_FIGHTER_BASE=$b MELEE_HOST_VS_FLAGS=$f MELEE_HOST_TOUR_ITEMS=211 -- --stage $((f == 1 ? 31 : f == 2 ? 2 : 32)); done
    run small-$b 3600 $VS $MK MELEE_HOST_MONKEY=$((b + 550)) MELEE_HOST_FIGHTER_BASE=$b MELEE_HOST_VS_SCALE=0.4 -- --stage 31
    run giant-$b 3600 $VS $MK MELEE_HOST_MONKEY=$((b + 560)) MELEE_HOST_FIGHTER_BASE=$b MELEE_HOST_VS_SCALE=1.8 -- --stage 4; done
    run bosses 7200 $VS $MK MELEE_HOST_MONKEY=570 MELEE_HOST_VS_KINDS=0,26,29,30 -- --stage 32
    run wire 5400 $VS $MK MELEE_HOST_MONKEY=571 MELEE_HOST_VS_KINDS=27,28,29,31 -- --stage 31; }
leg_results() { local k; for k in $(seq 0 25); do
    run win-$k 3600 $VS MELEE_DEBUG_VS_STOCKS=1 MELEE_HOST_TOUR_KO=100 MELEE_HOST_MONKEY=$k MELEE_HOST_MONKEY_KIND=menu MELEE_HOST_VS_HUMANS=1 MELEE_HOST_VS_KINDS=$k,$(((k + 7) % 26)),$(((k + 13) % 26)),$(((k + 19) % 26)) MELEE_HOST_VS_COLOR=$((k % 4)) -- --stage 31; done
    run team 5400 $VS MELEE_DEBUG_VS_STOCKS=1 MELEE_HOST_MONKEY=77 MELEE_DEBUG_VS_ITEMS=2 -- --stage 32; }
one_p() {   # one_p <mode> <state> <seed> <ckind> <frames>
    run s$2-$3 $5 MELEE_HOST_BOOT_MODE=$1 MELEE_HOST_BOOT_STATE=$2 MELEE_HOST_BOOT_CSS=1 MELEE_HOST_CSS_SKIP=60 MELEE_HOST_BOOT_CKIND=$4 MELEE_SEED=$3 MELEE_HOST_MONKEY=$3 MELEE_HOST_TOUR_KO=700; }
leg_classic() { local s i=0; for s in 0 8 16 24 32 40 48 56 64 72 80 105; do for i in 1 2 3; do one_p 3 $s $i $(((s / 8 + i * 9) % 26)) 5400; done; done; }
leg_adventure() { local s i=0; for s in 0 1 2 3 8 9 10 16 17 18 24 25 26 27 28 32 33 34 35 36 37 40 41 42 43 48 49 56 57 58 59 64 65 72 73 80 81 82 83 88 89 90 91 92 93 105; do for i in 1 2; do one_p 4 $s $i $(((s + i * 9) % 26)) 5400; done; done; }
leg_allstar() { local s i=0; for s in 0 1 8 9 16 17 24 25 32 33 40 41 48 49 56 57 64 65 72 73 80 81 88 89 96 105; do for i in 1 2; do one_p 5 $s $i $(((s + i * 5) % 26)) 4000; done; done; }
leg_events() { local e; for e in $(seq 0 50); do
    run e$e 5400 MELEE_HOST_BOOT_MODE=43 MELEE_HOST_BOOT_EVENT=$e MELEE_HOST_BOOT_CKIND=$((e % 26)) MELEE_HOST_CSS_SKIP=60 MELEE_HOST_MONKEY=$e MELEE_HOST_TOUR_KO=900; done; }
leg_targets() { local k; for k in $(seq 0 25); do
    run t$k 3600 MELEE_HOST_BOOT_MODE=15 MELEE_HOST_BOOT_CKIND=$k MELEE_HOST_CSS_SKIP=60 MELEE_HOST_MONKEY=$k; done; }
leg_stadium() { local k m; for k in 2 8 13 22; do run homerun-$k 3600 MELEE_HOST_BOOT_MODE=32 MELEE_HOST_BOOT_CKIND=$k MELEE_HOST_CSS_SKIP=60 MELEE_HOST_MONKEY=$k; done
    for m in 33 34 35 36 37 38; do run multi-$m 5400 MELEE_HOST_BOOT_MODE=$m MELEE_HOST_BOOT_CKIND=$((m % 26)) MELEE_HOST_CSS_SKIP=60 MELEE_HOST_MONKEY=$m MELEE_HOST_TOUR_KO=200; done; }
leg_special() { local m s; for m in 2 16 17 18 19 29 30 31 42 44; do for s in 1 2 3; do   # through the character select, the stage select by the monkey
    run m$m-$s 10800 MELEE_HOST_BOOT_MODE=$m MELEE_HOST_CSS_SKIP=90 MELEE_HOST_CSS_VS=1 MELEE_HOST_BOOT_CKIND=$(((m + s * 7) % 26)) MELEE_HOST_MONKEY=$((m * 4 + s)) MELEE_HOST_TOUR_ITEMS=113; done
    run m$m-css 5400 MELEE_HOST_BOOT_MODE=$m MELEE_HOST_BOOT_STATE=0 MELEE_HOST_PORTS=4 MELEE_HOST_MONKEY=$((m + 900)) MELEE_HOST_SCENE_MAX=1800; done
    for s in 0 1 2 3; do run camera-$s 3600 MELEE_HOST_BOOT_MODE=10 MELEE_HOST_BOOT_STATE=$s MELEE_HOST_MONKEY=$((s + 950)) MELEE_HOST_SCENE_MAX=1800; done
    for s in 1 2 3 4 5 6; do run training-$s 7200 MELEE_BOOT_SCENE=training MELEE_HOST_MONKEY=$((s + 960)) MELEE_HOST_MONKEY_KIND=$([ $((s % 2)) = 0 ] && echo menu || echo fight); done
    for s in 0 1 2 3 4 5 6; do run tournament-$s 5400 MELEE_HOST_BOOT_MODE=27 MELEE_HOST_BOOT_STATE=$s MELEE_HOST_PORTS=4 MELEE_HOST_MONKEY=$((s + 970)); done; }
leg_movies() { local s k; for s in 0 1 2 3 4 5; do run opening-$s 7200 MELEE_HOST_BOOT_MODE=24 MELEE_HOST_BOOT_STATE=$s; done
    for s in 0 1 2 3 4 5 6 7 8 9 10 11; do run cut-$s 2400 MELEE_HOST_BOOT_MODE=25 MELEE_HOST_BOOT_STATE=$s; done
    for k in $(seq 0 25); do run gover-$k 4000 MELEE_HOST_BOOT_MODE=$((21 + k % 3)) MELEE_HOST_BOOT_CKIND=$k MELEE_SEED=$k MELEE_HOST_SCENE_MAX=1300; done
    for s in 0 1 2 3; do run gover-s$s 5400 MELEE_HOST_BOOT_MODE=21 MELEE_HOST_BOOT_STATE=$s MELEE_HOST_MONKEY=$s; run goverdbg-$s 2400 MELEE_HOST_BOOT_MODE=26 MELEE_HOST_BOOT_STATE=$((s % 2)) MELEE_SEED=$s; done
    for k in 3 7 9 10 15 20 21 22 23 24 25; do run approach-$k 5400 MELEE_HOST_BOOT_MODE=20 MELEE_HOST_APPROACH=$k MELEE_HOST_MONKEY=$k MELEE_HOST_TOUR_KO=300; done
    for s in 1 2 3; do run attract-$s 14400 MELEE_BOOT_SCENE=title MELEE_HOST_ATTRACT=1 MELEE_SEED=$s; done
    run boot 5400 MELEE_HOST_MONKEY=5 MELEE_HOST_MONKEY_KIND=mash; run memcard 1800 MELEE_HOST_BOOT_MODE=41 MELEE_HOST_MONKEY=6; run progressive 1200 MELEE_HOST_BOOT_MODE=39 MELEE_HOST_MONKEY=7; }
leg_trophies() { local m i; for m in 11 12 13; do for i in 1 2 3 4; do
    run m$m-$i 14400 MELEE_HOST_BOOT_MODE=$m MELEE_HOST_TOUR_TROPHIES=1 MELEE_HOST_MONKEY=$((m * 10 + i)) MELEE_HOST_MONKEY_KIND=menu; done; done; }
leg_menus() { local k n i=0 e;   # the pages a scene can open on (MENU_KIND main 1P VS trophies options data regular stadium special records multi-man), then into each entry of each
    for k in 0:5 1:5 2:6 3:4 4:6 5:5 6:3 9:3 12:10 28:3 33:6; do n=${k#*:}; k=${k%:*}
        run p$k-1 7200 MELEE_BOOT_SCENE=menu MELEE_HOST_MENU_KIND=$k MELEE_HOST_MONKEY=$((k * 3 + 1)) MELEE_HOST_OPT="unlock_all=0"
        run p$k-2 14400 MELEE_BOOT_SCENE=menu MELEE_HOST_MENU_KIND=$k MELEE_HOST_MONKEY=$((k * 3 + 2)) MELEE_HOST_TOUR_TROPHIES=1
        for e in $(seq 0 $((n - 1))); do i=$((i + 1))
            run p$k.$e-1 5400 MELEE_BOOT_SCENE=menu MELEE_HOST_MENU_KIND=$k MELEE_HOST_MENU_SEL=$e MELEE_HOST_INPUT="40:A" MELEE_HOST_MONKEY=$((i + 740)) MELEE_HOST_MONKEY_KIND=page MELEE_HOST_TOUR_TROPHIES=1
            run p$k.$e-2 5400 MELEE_BOOT_SCENE=menu MELEE_HOST_MENU_KIND=$k MELEE_HOST_MENU_SEL=$e MELEE_HOST_INPUT="40:A" MELEE_HOST_MONKEY=$((i + 1740)) MELEE_HOST_MONKEY_KIND=page MELEE_HOST_OPT="unlock_all=0"; done; done
    for i in 1 2 3 4 5 6; do run title-$i 10800 MELEE_BOOT_SCENE=title MELEE_HOST_MONKEY=$((i + 700)) MELEE_HOST_OPT="unlock_all=$((i % 2))"
    run css-$i 7200 MELEE_HOST_BOOT_MODE=2 MELEE_HOST_BOOT_STATE=0 MELEE_HOST_PORTS=4 MELEE_HOST_MONKEY=$((i + 710)) MELEE_HOST_CSS_SKIP=3600 MELEE_HOST_OPT="unlock_all=$((i % 2))"
    run sss-$i 3600 MELEE_HOST_BOOT_MODE=2 MELEE_HOST_BOOT_STATE=1 MELEE_HOST_MONKEY=$((i + 720)) MELEE_HOST_OPT="unlock_all=$((i % 2))"; done; }
leg_online() { local s i; for s in hub unranked direct ranked; do for i in 1 2 3; do run $s-$i 7200 MELEE_BOOT_SCENE=$s MELEE_HOST_MONKEY=$((i + 800)); done; done
    for s in quick search rooms create lobby direct friends ranked strike boards profile conntest settings after spectate call hub; do
        run scr-$s 2400 MELEE_BOOT_SCENE=hub MELEE_ONLINEUI_SCREEN=$s MELEE_OC_FAST=1; run scrmk-$s 3600 MELEE_BOOT_SCENE=hub MELEE_ONLINEUI_SCREEN=$s MELEE_OC_FAST=1 MELEE_HOST_MONKEY=$((${#s} + 840)); done
    run chat 3600 $VS MELEE_NETCHAT_DEMO=1 -- --stage 31
    for s in 0 1 2 3 4 5 6 7; do run state-$s 3600 MELEE_HOST_BOOT_MODE=45 MELEE_HOST_BOOT_STATE=$s MELEE_HOST_MONKEY=$((s + 820)); done; }
leg_options() {   # the options that change a shader text or which keys are drawn
    local o n; for o in msaa=0 msaa=2 edge_aa=0 msaa=0,edge_aa=0 performance_mode=1 performance_mode=2 hud_native=1 widescreen=0 widescreen=1 frame_rate=2 aniso=0 edge_str=10; do n=${o//[=,]/}
        run $n-vs1 5400 $VS $MK MELEE_HOST_OPT="unlock_all=1,$o" MELEE_HOST_MONKEY=1 MELEE_HOST_TOUR_ITEMS=97 -- --stage 2
        run $n-vs2 5400 $VS MELEE_HOST_OPT="unlock_all=1,$o" MELEE_DEBUG_VS_ITEMS=4 MELEE_HOST_FIGHTER_BASE=12 -- --stage 3
        run $n-menu 5400 MELEE_BOOT_SCENE=title MELEE_HOST_OPT="unlock_all=1,$o" MELEE_HOST_MONKEY=701; done; }
leg_cross() { local st b i=0; for st in $STAGES; do for b in 0 4 8 12 16 20 24; do i=$((i + 1))   # every character under every stage's lights and fog
    run s$st-$b 3600 $VS $MK MELEE_HOST_MONKEY=$((i + 2000)) MELEE_HOST_FIGHTER_BASE=$b MELEE_HOST_TOUR_ITEMS=83 MELEE_HOST_TOUR_POKEMON=331 MELEE_HOST_VS_COLOR=$((i % 4)) MELEE_HOST_VS_FLAGS=$((i % 5 == 0)) -- --stage $st; done; done; }
leg_levels() { local s i; for i in $(seq 5 24); do   # the maze: other rooms, enemies and lights with each seed; no other level kept bringing new texts
        run l17-$i 7200 MELEE_HOST_BOOT_MODE=4 MELEE_HOST_BOOT_STATE=17 MELEE_HOST_BOOT_CSS=1 MELEE_HOST_CSS_SKIP=60 MELEE_HOST_BOOT_CKIND=$(((17 + i * 7) % 26)) MELEE_SEED=$((i + 60)) MELEE_HOST_MONKEY=$((i + 60)) MELEE_HOST_MONKEY_PAUSE=0 MELEE_HOST_TOUR_WALK=$((40 + i % 5 * 9)); done
    for i in 1 2 3 4; do   # the Adventure levels from end to end, the Event matches with other characters
    for s in 1 17 27 58 73; do run l$s-$i 7200 MELEE_HOST_BOOT_MODE=4 MELEE_HOST_BOOT_STATE=$s MELEE_HOST_BOOT_CSS=1 MELEE_HOST_CSS_SKIP=60 MELEE_HOST_BOOT_CKIND=$(((s + i * 7) % 26)) MELEE_SEED=$((i + 60)) MELEE_HOST_MONKEY=$((i + 60)) MELEE_HOST_MONKEY_PAUSE=0 MELEE_HOST_TOUR_WALK=$((40 + i * 9)); done; done
    for s in $(seq 0 50); do for i in 1 2 3; do run e$s-$i 3600 MELEE_HOST_BOOT_MODE=43 MELEE_HOST_BOOT_EVENT=$s MELEE_HOST_BOOT_CKIND=$(((s * 5 + i * 8) % 26)) MELEE_HOST_CSS_SKIP=60 MELEE_HOST_MONKEY=$((s + i * 60)) MELEE_SEED=$((i + 70)) MELEE_HOST_TOUR_ITEMS=$((i == 2 ? 90 : 0)) MELEE_HOST_TOUR_KO=$((i == 3 ? 500 : 0)); done; done; }
leg_cross1p() { local s i; for i in 1 2 3 4 5 6; do   # the 1P fights with other characters (Classic from the splash screen: a fight entered directly finds no room in ARAM)
    for s in 0 8 16 24 32 40 48 56 64 72 80; do run c$s-$i 3000 MELEE_HOST_BOOT_MODE=3 MELEE_HOST_BOOT_STATE=$s MELEE_HOST_BOOT_CSS=1 MELEE_HOST_CSS_SKIP=60 MELEE_HOST_BOOT_CKIND=$(((s / 8 * 3 + i * 4) % 26)) MELEE_SEED=$((i + 40)) MELEE_HOST_MONKEY=$((i + 40)) MELEE_HOST_TOUR_ITEMS=67; done
    for s in 1 3 9 10 17 18 25 27 33 35 37 41 43 49 58 59 65 73 81 83 89 92; do run a$s-$i 2400 MELEE_HOST_BOOT_MODE=4 MELEE_HOST_BOOT_STATE=$s MELEE_HOST_BOOT_CSS=1 MELEE_HOST_CSS_SKIP=60 MELEE_HOST_BOOT_CKIND=$(((s * 3 + i * 4) % 26)) MELEE_SEED=$((i + 40)) MELEE_HOST_MONKEY=$((i + 40)) MELEE_HOST_TOUR_ITEMS=67; done
    for s in 0 1 9 17 25 33 41 49 57 65 73 81 89 96; do run l$s-$i 2400 MELEE_HOST_BOOT_MODE=5 MELEE_HOST_BOOT_STATE=$s MELEE_HOST_BOOT_CSS=1 MELEE_HOST_CSS_SKIP=60 MELEE_HOST_BOOT_CKIND=$(((s * 3 + i * 4) % 26)) MELEE_SEED=$((i + 40)) MELEE_HOST_MONKEY=$((i + 40)) MELEE_HOST_TOUR_ITEMS=67; done; done; }
leg_long() { local i; for i in 1 2 3 4 5 6 7 8 9; do
    run vs-$i 36000 $VS $MK MELEE_HOST_MONKEY=$((i + 1000)) MELEE_HOST_FIGHTER_BASE=$((i * 3)) MELEE_HOST_TOUR_ITEMS=131 MELEE_HOST_TOUR_POKEMON=509 MELEE_HOST_VS_COLOR=$((i % 4)) -- --stage $(echo $STAGES | cut -d' ' -f$((i * 3)))
    run menu-$i 36000 MELEE_BOOT_SCENE=title MELEE_HOST_MONKEY=$((i + 1100)); done; }
leg_safe() {   # Safe Start (platforms/vita-hd/src/launch_guard.c, k_safe): the menus' fog is cut another way there, which makes a few texts of its own
    local k i st s="GXV_FOGCUT=1 GXV_BE_PREP=0 MELEE_DPREP=0 MELEE_MATRK=0 GXV_PREWARM=0 GXV_SPLIT=0 GXV_HDTEX=0 GXV_ASYNC_SHADERS=0 GXV_MISS_STANDIN=0"
    for k in 0 1 2 3 4 5 6 9 12 28 33; do for i in 1 2; do run p$k-$i 10800 $s MELEE_BOOT_SCENE=menu MELEE_HOST_MENU_KIND=$k MELEE_HOST_MONKEY=$((k * 3 + i)) MELEE_HOST_OPT="unlock_all=$((i - 1))"; done; done
    for k in 0:5 1:5 2:6 3:4 4:6 5:5 6:3 9:3 12:10 28:3 33:6; do for i in $(seq 0 $((${k#*:} - 1))); do   # each entry of each page
        run e${k%:*}.$i 5400 $s MELEE_BOOT_SCENE=menu MELEE_HOST_MENU_KIND=${k%:*} MELEE_HOST_MENU_SEL=$i MELEE_HOST_INPUT="40:A" MELEE_HOST_MONKEY=$((${k%:*} * 10 + i + 3000)) MELEE_HOST_MONKEY_KIND=page MELEE_HOST_TOUR_TROPHIES=1; done; done
    for i in 1 2 3 4; do run title-$i 10800 $s MELEE_BOOT_SCENE=title MELEE_HOST_MONKEY=$((i + 700)) MELEE_HOST_OPT="unlock_all=$((i % 2))"
        run css-$i 7200 $s MELEE_HOST_BOOT_MODE=2 MELEE_HOST_BOOT_STATE=0 MELEE_HOST_PORTS=4 MELEE_HOST_MONKEY=$((i + 710)) MELEE_HOST_CSS_SKIP=3600; done
    for st in $STAGES; do run s$st 2400 $s $VS MELEE_DEBUG_VS_ITEMS=2 -- --stage $st; done; }
ALL="stages chars items hats forms results classic adventure allstar events targets stadium special movies trophies menus online safe options cross cross1p levels long"
[ "$LEGS" = all ] && LEGS=$ALL
for LEG in ${LEGS//,/ }; do
    case " $ALL " in *" $LEG "*) t0=$SECONDS; leg_$LEG; wait; echo "leg $LEG: $(ls "$OUT/$LEG".*.mhs 2>/dev/null | wc -l) dumps, $((SECONDS - t0)) s, not rc=0: $(grep "^$LEG\." "$OUT/runs.txt" | grep -vc 'rc=0$')" ;; *) echo "unknown leg $LEG"; exit 2 ;; esac
done
