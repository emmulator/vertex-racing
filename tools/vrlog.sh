#!/bin/bash
# vrlog.sh [FILE] - print the cart's log text, waiting for a game to appear.
#
# `uvmc2.py log` exits with an error when no game is running.  This starts it
# again every half second until one is, and again after the game stops, so it
# can be left running across several launches.  Ctrl-C ends it.  With FILE,
# the text is also appended there (keep it under local/: logs stay out of git).
here=$(cd "$(dirname "$0")/.." && pwd)
tool="$here/third_party/uvmc2-sdk/tools/uvmc2.py"
out=${1:-/dev/null}
trap 'echo; exit 0' INT
waiting=0
while :; do
    if [ $waiting = 0 ]; then
        echo "vrlog: waiting for a game on USB (Ctrl-C to stop)" >&2
        waiting=1
    fi
    python3 "$tool" log 2>/dev/null | { first=1; while IFS= read -r l; do
        [ $first = 1 ] && { echo "vrlog: ---- connected $(date +%H:%M:%S) ----" | tee -a "$out" >&2; first=0; }
        printf '%s\n' "$l" | tee -a "$out"
    done; [ $first = 0 ]; } && waiting=0
    sleep 0.5
done
