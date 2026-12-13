#!/usr/bin/env bash
# make_states.sh - the cart's race-start files for every choice, made on the PC.
#
#   tools/engine/make_states.sh VR_HOST_SND ROM OUTDIR [SVP_BATCH]
#
# Writes OUTDIR/<name>.STA and OUTDIR/<name>.SND for all 42 races: Virtua
# Racing on 3 courses x 2 gearboxes x 3 levels, Free Run on 3 courses x 2
# gearboxes x 4 lap counts.  The names are the cart's (state_path() in
# uvmc2/vracer/src/main.c): RACE/RAC2/RAC3, A or M, then E or H for the easy
# and hard levels, or F and the laps' index for Free Run.
#
# VR_HOST_SND is engine/build/host/vr_host_snd; SVP_BATCH must be the console
# build's VR_SVP_BATCH (32).  With these settings the files are the ones the
# cart writes itself the first time a race starts (checked byte for byte on
# 2026-12-12; only the FM chip's part of a .SND differs, as it does between
# two of the console's own runs).  The mode screen's MODESEL.STA is still
# made by the cart.
#
# The files hold the game's machine state: they are made from the ROM and
# must never be committed or shared.
set -euo pipefail

if [ $# -lt 3 ]; then
    echo "usage: $0 VR_HOST_SND ROM OUTDIR [SVP_BATCH]" >&2
    exit 2
fi
vh=$1 rom=$2 out=$3 batch=${4:-32}
mkdir -p "$out"

courses=(E 2 3)
boxes=(A M)
n=0
for c in 0 1 2; do
    for m in 0 1; do
        man=()
        [ "$m" = 1 ] && man=(--manual)
        base=RAC${courses[$c]}${boxes[$m]}
        # Virtua Racing: easy, normal, hard.
        for lv in 0 1 2; do
            suf=("E" "" "H")
            name=$base${suf[$lv]}
            "$vh" "$rom" --grid --svp-batch "$batch" --level "$lv" \
                --course "$c" "${man[@]}" \
                --save-state "$out/$name.STA" --save-sound "$out/$name.SND" \
                >/dev/null
            n=$((n + 1))
        done
        # Free Run: 5, 10, 15, 20 laps.  The cart's Free Run starts run with
        # the SVP's skips following the picture command from power-on.
        for l in 0 1 2 3; do
            name=${base}F$l
            "$vh" "$rom" --grid --boot-autoskip --svp-batch "$batch" \
                --free-run "$l" --course "$c" "${man[@]}" \
                --save-state "$out/$name.STA" --save-sound "$out/$name.SND" \
                >/dev/null
            n=$((n + 1))
        done
    done
done
echo "make_states: $n race-start files in $out"
