#!/bin/bash
# Kills a process that is busy changing a vault, over and over. Afterwards all
# folders must be readable, no file damaged and nothing lost.
# Usage: crash.sh TYPE ROUNDS [create options]
cd "$(dirname "$0")/.." || exit 1
TOOL=${TOOL:-$PWD/build/vaulttool}; type=$1 rounds=$2; shift 2
WORK=$(mktemp -d -p /dev/shm); trap 'rm -rf "$WORK"' EXIT
mkdir "$WORK/v"; "$TOOL" create "$WORK/v" --type "$type" --fast --logn 10 "$@" || exit 1
replays=0
for i in $(seq "$rounds"); do
    coproc CH { exec "$TOOL" churn "$WORK/v" --state "$WORK/state" --seed "$i" 2>&1; }
    pid=$CH_PID; read -r line <&"${CH[0]}"
    [ "$line" = ready ] || { echo "round $i: $line"; kill -9 "$pid"; exit 1; }
    sleep "0.$(printf %03d $((RANDOM % 250)))"
    kill -9 "$pid"; wait "$pid" 2>/dev/null
    compgen -G "$WORK/state/cryfs/*/journal-*" > /dev/null && replays=$((replays+1))
    out=$("$TOOL" verify "$WORK/v" --state "$WORK/state" 2>&1) || { echo "round $i: $out"; exit 1; }
done 2>/dev/null
echo "crash $type $*: $rounds kills survived, $replays flushes completed from the journal; now $out"
