#!/bin/bash
# Volumes written by CryFS must read the same in TuxFS, and the other way
# round, for every cipher. Needs cryfs, /dev/fuse and permission to mount.
# Usage: interop-cryfs.sh [cipher...]   ("official" = config made by CryFS)
cd "$(dirname "$0")/.." || exit 1
TOOL=$PWD/build/vaulttool; T=$PWD/tests
WORK=$(mktemp -d); export PASS='correct horse ünï'
export CRYFS_FRONTEND=noninteractive CRYFS_NO_UPDATE_CHECK=true
unmount() { for _ in $(seq 300); do umount "$1" 2>/dev/null && break; sleep 0.1; done
            for _ in $(seq 300); do pgrep -f "cryfs .*$1" >/dev/null || return 0; sleep 0.1; done; }
trap 'for m in "$WORK"/*/mnt; do umount -l "$m" 2>/dev/null; done; rm -rf "$WORK"' EXIT

cry() {     # base mount [options]: the official program
    local base=$1 mnt=$2; shift 2
    printf '%s' "$PASS" | CRYFS_LOCAL_STATE_DIR=$(dirname "$mnt")/cryfs-state cryfs "$@" "$base" "$mnt" || return 1
    mountpoint -q "$mnt"
}

run() {
    local cipher=$1 d=$WORK/$1; mkdir -p "$d"/{v,mnt}
    {
    python3 "$T/make-tree.py" "$d/src" 7
    python3 "$T/hosttree.py" "$d/src" --times > "$d/want"
    if [ "$cipher" = official ]; then
        cry "$d/v" "$d/mnt" || { echo "cryfs could not create a volume"; return 1; }
        cp -a "$d/src/." "$d/mnt/" || return 1
        unmount "$d/mnt"
        "$TOOL" tree "$d/v" --state "$d/state" --times > "$d/got" || return 1
        diff "$d/want" "$d/got" > "$d/diff" || { echo "CryFS -> TuxFS differs"; head -5 "$d/diff"; return 1; }
        "$TOOL" passwd "$d/v" 'neues pw' || return 1
        PASS='neues pw' cry "$d/v" "$d/mnt" || { echo "password change"; return 1; }
        python3 "$T/hosttree.py" "$d/mnt" --times > "$d/got"; unmount "$d/mnt"
        diff -q "$d/want" "$d/got"; return
    fi
    # written by us, read by CryFS
    "$TOOL" create "$d/v" --type cryfs --fast --cipher "$cipher" || return 1
    "$TOOL" import "$d/v" "$d/src" --state "$d/state" || return 1
    cry "$d/v" "$d/mnt" || { echo "cryfs refuses our volume"; return 1; }
    python3 "$T/hosttree.py" "$d/mnt" --times > "$d/got"
    diff "$d/want" "$d/got" > "$d/diff" || { echo "TuxFS -> CryFS differs"; head -5 "$d/diff"; return 1; }
    # CryFS grows, shrinks, moves, deletes and adds; we read that back
    head -c 700000 /dev/urandom > "$d/mnt/sizes/1.bin"; truncate -s 5000 "$d/mnt/sizes/1000007.bin"
    printf tail >> "$d/mnt/sizes/16271.bin"; truncate -s 400000 "$d/mnt/sizes/131073.bin"
    mv "$d/mnt/names" "$d/mnt/renamed"; mv "$d/mnt/many/file-001.txt" "$d/mnt/odd/"; rm -r "$d/mnt/longdirs"
    cp -a "$d/src/many" "$d/mnt/empty dir/"
    python3 "$T/hosttree.py" "$d/mnt" --times > "$d/want2"; unmount "$d/mnt"
    "$TOOL" tree "$d/v" --state "$d/state" --times > "$d/got" || return 1
    diff "$d/want2" "$d/got" > "$d/diff" || { echo "after changes by CryFS differs"; head -5 "$d/diff"; return 1; }
    # and we empty it again; CryFS must agree that nothing is left
    "$TOOL" clear "$d/v" --state "$d/state" || return 1
    cry "$d/v" "$d/mnt" || { echo "cryfs refuses the emptied volume"; return 1; }
    [ -z "$(ls -A "$d/mnt")" ] || { echo "not empty"; return 1; }
    unmount "$d/mnt"
    [ "$(find "$d/v" -type f | wc -l)" = 2 ] || { echo "left blocks behind: $(find "$d/v" -type f | wc -l)"; return 1; }
    } > "$d/log" 2>&1
}

all="official xchacha20-poly1305 aes-256-gcm aes-256-cfb aes-128-gcm aes-128-cfb twofish-256-gcm twofish-256-cfb
     twofish-128-gcm twofish-128-cfb serpent-256-gcm serpent-256-cfb serpent-128-gcm serpent-128-cfb cast-256-gcm
     cast-256-cfb mars-448-gcm mars-448-cfb mars-256-gcm mars-256-cfb mars-128-gcm mars-128-cfb"
declare -A pid; bad=0
for c in ${*:-$all}; do
    run "$c" & pid[$c]=$!
    while [ "$(jobs -r | wc -l)" -ge 6 ]; do wait -n; done
done
for c in ${*:-$all}; do
    if wait "${pid[$c]}"; then printf 'cryfs %-20s ok\n' "$c"
    else printf 'cryfs %-20s FAILED\n' "$c"; cut -c1-150 "$WORK/$c/log" | tail -12 | sed 's/^/    /'; bad=1; fi
done
exit $bad
