#!/bin/bash
# Many threads on one vault: files deleted while open, folders renamed while
# others look into them. Usage: stress.sh TYPE [ROUNDS] [create options]
# Runs in $TMPDIR or build/, not in /dev/shm: it takes a file system that hands
# out inode numbers again.
cd "$(dirname "$0")/.." || exit 1
TOOL=${TOOL:-$PWD/build/vaulttool}; type=$1 rounds=${2:-400}; shift; shift
WORK=$(mktemp -d -p "${TMPDIR:-$PWD/build}"); trap 'rm -rf "$WORK"' EXIT
mkdir "$WORK/v"; "$TOOL" create "$WORK/v" --type "$type" --logn 10 --fast "$@" || exit 1
out=$("$TOOL" stress "$WORK/v" --state "$WORK/state" --steps "$rounds" 2>&1); r=$?
[ $r = 0 ] && left=$("$TOOL" tree "$WORK/v" --state "$WORK/state" | wc -l) && [ "$left" -le 1 ] || { r=1; out="$out; $left items left"; }
if [ $r = 0 ]; then printf '%-10s %-48s ok\n' "$type" "$out"; else printf '%-10s %-48s FAILED\n' "$type" "stress"; echo "$out" | tail -4; fi
exit $r
