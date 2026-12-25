#!/bin/bash
# Random operations on a vault, mirrored on a plain directory; every result,
# size and byte has to agree. Usage: fuzz.sh TYPE SEEDS STEPS [create options]
cd "$(dirname "$0")/.." || exit 1
TOOL=${TOOL:-$PWD/build/vaulttool}; T=$PWD/tests
type=$1 seeds=$2 steps=$3; shift 3
WORK=$(mktemp -d); trap 'rm -rf "$WORK"' EXIT
one() {
    local s=$1 d=$WORK/$1; shift; mkdir -p "$d"/{v,m}
    "$TOOL" create "$d/v" --type "$type" --logn 10 --fast --state "$d/state" "$@" &&
    "$TOOL" fuzz "$d/v" "$d/m" --state "$d/state" --seed "$s" --steps "$steps" &&
    python3 "$T/hosttree.py" "$d/m" > "$d/want" &&
    "$TOOL" tree "$d/v" --state "$d/state" > "$d/got" &&
    diff "$d/want" "$d/got" > "$d/diff" && echo ok > "$d/ok"
}
for s in $(seq 1 "$seeds"); do
    one "$s" "$@" > "$WORK/$s.log" 2>&1 &
    while [ "$(jobs -r | wc -l)" -ge "$(nproc)" ]; do wait -n; done
done
wait
good=0
for s in $(seq 1 "$seeds"); do
    if [ -e "$WORK/$s/ok" ]; then good=$((good+1))
    else echo "seed $s FAILED"; grep -vE "^$|^=+$" "$WORK/$s.log" | head -12 | cut -c1-700; head -5 "$WORK/$s/diff" 2>/dev/null | cut -c1-200; fi
done
echo "fuzz $type $*: $good of $seeds seeds ok, $steps steps each"
[ "$good" = "$seeds" ]
