#!/bin/bash
# Vaults written by gocryptfs must read the same in TuxFS, and the other way
# round. Needs gocryptfs, /dev/fuse and permission to mount.
# Usage: interop-gocryptfs.sh [variant...]
cd "$(dirname "$0")/.." || exit 1
TOOL=$PWD/build/vaulttool; T=$PWD/tests
WORK=$(mktemp -d); export PASS='correct horse ünï'; printf '%s' "$PASS" > "$WORK/pass"
trap 'for m in "$WORK"/*/mnt; do fusermount3 -uz "$m" 2>/dev/null; done; rm -rf "$WORK"' EXIT

run() {     # name | options for gocryptfs -init | options for vaulttool create | longest name
    local init=$2 create=$3 longest=$4 d=$WORK/$1; mkdir -p "$d"/{a,b,mnt}
    local gc="gocryptfs -q -nosyslog -passfile $WORK/pass"
    {
    python3 "$T/make-tree.py" "$d/src" 7 "$longest"
    python3 "$T/hosttree.py" "$d/src" --times > "$d/want"

    # written by gocryptfs, read by us
    $gc -init -scryptn 10 $init "$d/a" || return 1
    $gc "$d/a" "$d/mnt" || return 1
    cp -a "$d/src/." "$d/mnt/" || return 1
    fusermount3 -u "$d/mnt" || return 1
    "$TOOL" tree "$d/a" --times --ro > "$d/got" || return 1
    diff "$d/want" "$d/got" > "$d/diff" || { echo "gocryptfs -> TuxFS differs"; head -5 "$d/diff"; return 1; }

    # written by us, read by gocryptfs
    if [ "$create" != - ]; then
        "$TOOL" create "$d/b" --logn 10 $create || return 1
        "$TOOL" import "$d/b" "$d/src" || return 1
        $gc "$d/b" "$d/mnt" || return 1
        python3 "$T/hosttree.py" "$d/mnt" --times > "$d/got"; diff "$d/want" "$d/got" > "$d/diff" \
            || { echo "TuxFS -> gocryptfs differs"; head -5 "$d/diff"; return 1; }
        # gocryptfs changes what we wrote, we read that back
        printf 'tail' >> "$d/mnt/sizes/4096.bin"; truncate -s 5000 "$d/mnt/sizes/131073.bin"
        mv "$d/mnt/names" "$d/mnt/renamed"; rm -r "$d/mnt/many"
        python3 "$T/hosttree.py" "$d/mnt" > "$d/want2"
        fusermount3 -u "$d/mnt"
        "$TOOL" tree "$d/b" > "$d/got" || return 1
        diff "$d/want2" "$d/got" > "$d/diff" || { echo "after changes by gocryptfs differs"; head -5 "$d/diff"; return 1; }
        gocryptfs -q -fsck -passfile "$WORK/pass" "$d/b" || { echo "gocryptfs -fsck complains"; return 1; }
    fi

    # password change by us, opened by gocryptfs; recovery key agrees
    "$TOOL" passwd "$d/a" 'neues pw' || return 1
    printf 'neues pw' > "$d/pw2"
    gocryptfs -q -nosyslog -passfile "$d/pw2" "$d/a" "$d/mnt" || { echo "password change"; return 1; }
    fusermount3 -u "$d/mnt"
    PASS=$PASS "$TOOL" tree "$d/a" > /dev/null 2>&1 && { echo "old password still works"; return 1; }
    local key; key=$(PASS='neues pw' "$TOOL" recovery-key "$d/a")
    gocryptfs -q -nosyslog -masterkey "$key" "$d/a" "$d/mnt" || { echo "recovery key"; return 1; }
    fusermount3 -u "$d/mnt"
    "$TOOL" reset "$d/a" "$key" third || return 1
    PASS=third "$TOOL" tree "$d/a" --times > "$d/got" || return 1
    diff -q "$d/want" "$d/got" || return 1
    "$TOOL" reset "$d/a" "${key//[0-4]/7}" x 2>/dev/null && { echo "accepted a wrong recovery key"; return 1; }
    return 0
    } > "$d/log" 2>&1
}

variants=(
    "default||"
    "xchacha|-xchacha|--cipher XChaCha20-Poly1305"
    "aessiv|-aessiv|--aessiv"
    "plaintextnames|-plaintextnames|--plaintextnames"
    "plain-xchacha|-plaintextnames -xchacha|--plaintextnames --cipher XChaCha20-Poly1305"
    "deterministic|-deterministic-names|--deterministic"
    "longnamemax100|-longnamemax 100|--longnamemax 100"
    "nohkdf|-hkdf=false|-"
    "padded64|-raw64=false|-"
    "old-style|-hkdf=false -raw64=false -aessiv|-"
    "nolongnames|-longnames=false|-|175"
)
declare -A pid
for v in "${variants[@]}"; do
    IFS='|' read -r n i c l <<< "$v"
    [ $# -gt 0 ] && [[ " $* " != *" $n "* ]] && continue
    run "$n" "$i" "$c" "${l:-255}" & pid[$n]=$!
done
bad=0
for v in "${variants[@]}"; do
    n=${v%%|*}; [ -n "${pid[$n]}" ] || continue
    if wait "${pid[$n]}"; then printf 'gocryptfs %-16s ok\n' "$n"
    else printf 'gocryptfs %-16s FAILED\n' "$n"; cut -c1-150 "$WORK/$n/log" | sed 's/^/    /' ; bad=1; fi
done
exit $bad
