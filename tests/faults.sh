#!/bin/bash
# What can go wrong around a vault: a full disk, a device that vanishes, a program that is
# killed at the worst moment, backups put back, planted pipes. Usage: faults.sh TYPE
cd "$(dirname "$0")/.." || exit 1
TOOL=${TOOL:-$PWD/build/vaulttool} type=$1 bad=0 SELF=$PWD/tests/faults.sh
export TOOL PASS=test
if [ "$2" != inside ]; then
    WORK=$(mktemp -d); trap 'chmod -R u+rwX "$WORK"; rm -rf "$WORK"' EXIT
else
    WORK=$3
fi
cd "$WORK" || exit 1
is() { if [[ $2 == $3 ]]; then printf '%-10s %-60s ok\n' "$type" "$1"; else printf '%-10s %-60s FAILED\n    got: %s\n' "$type" "$1" "${2:0:500}"; bad=1; fi; }
v() { local cmd=$1 dir=$2; shift 2; "$TOOL" "$cmd" "$dir" "$@" --state "${STATE:-st}" 2>&1; }
tree() { v tree "$1" "${@:2}" | sort -k6; }
imp() { "$TOOL" ops "$1" import skip+merge / "$WORK/$2" --state "${STATE:-st}" 2>&1; }
files() { local i; mkdir -p "$1"; for ((i = $2; i < $3; i++)); do head -c "${4:-300}" /dev/zero | tr '\0' "$(printf "\\x$(printf %02x $((97 + i % 26)))")" > "$1/picture of a long summer day at the sea, number $i"; done; }

if [ "$2" = inside ]; then              # on a filesystem of 24 MB
    mount -t tmpfs -o size=24m none small || exit 5
    files old 0 40 9000; mkdir small/v; v create small/v --type "$type" --logn 10 --fast; imp small/v old > /dev/null
    tree small/v /old > old.want
    files many 0 60 1000000; imp small/v many > log
    is "full disk: an import says so" "$(grep -c "No space left" log)" "[1-9]*"
    got=$(tree small/v /many | grep -c '1000000 ') said=$(($(sed -n 's/^\([0-9]*\) of .*items.*/\1/p' log) - 1))
    is "  and what it reports is there afterwards ($said files)" "$got" "$said"
    mkdir a; v create a --logn 10; files more 0 30 1000000; imp a more > /dev/null
    v ops small/v delete skip - /many > /dev/null; is "  deleting makes room again" "$(($(df --output=avail -k small | tail -1) > 15000))" 1
    paths=(); for ((i = 0; i < 30; i++)); do paths+=("/more/picture of a long summer day at the sea, number $i"); done
    v ops a move skip / "${paths[@]}" --to small/v > log
    here=$(tree a /more | grep -c '1000000 ') there=$(tree small/v / | grep -c '1000000 ')
    is "moving to a full disk loses nothing ($here + $there)" "$((here + there)) $((there > 5))" "30 1"
    head -c 40000000 /dev/zero > film; imp small/v film > log; is "a file larger than the disk" "$(cat log)" "*No space left*"
    is "  leaves nothing behind" "$(tree small/v / | grep -c "film\|part")" 0
    tree small/v /old > old.got; is "  old files are as they were" "$(cmp old.want old.got && echo same)" same
    umount small; exit $bad
fi

mkdir vault; v create vault --type "$type" --logn 10 --fast
if [ "$type" = cryfs ]; then
    # Killed after each of the steps of replacing blocks: either all or nothing of the change.
    files photos 0 250; files more/photos 250 400; imp vault photos > /dev/null; cp -a vault clean; cp -a st st.clean; all=0
    for n in 0 1 2 3 4 5 6; do
        chmod -R u+w vault; rm -rf vault st; cp -a clean vault; cp -a st.clean st
        RENAMES_LEFT=$n THEN_DIE=1 imp vault more/photos > /dev/null; code=$?
        [ $code = 77 ] || continue
        all=$((all + 1)); pending=$(compgen -G "st/cryfs/*/journal-*" | wc -l)
        tree vault / --ro | awk '{$4=""}1' > ro; tree vault / | awk '{$4=""}1' > rw
        cmp -s ro rw || { is "killed at step $n: read-only shows the same" different same; }
        is "killed at step $n: old files, or all" "$(grep -c number rw)" "@(250|400)"
        grep -q "error\|damaged\|missing" rw && is "killed at step $n" "$(grep "error\|damaged\|missing" rw)" "no damage"
        [ "$pending" = 1 ] && [ "$(compgen -G "st/cryfs/*/journal-*" | wc -l)" != 0 ] && is "killed at step $n: journal" "still there" "worked off"
    done
    is "killed at $all steps of writing: nothing half done" "$((all >= 3))" 1

    # A backup put back after that is not touched by the journal, which waits for the original.
    chmod -R u+w vault; rm -rf vault st; cp -a clean vault; cp -a st.clean st; tree clean > clean.want
    RENAMES_LEFT=2 THEN_DIE=1 imp vault more/photos > /dev/null; mv vault original; cp -a clean vault
    is "a backup put back stays as it is" "$(tree vault | diff - clean.want > /dev/null && echo same) $(compgen -G "st/cryfs/*/journal-*" | wc -l)" "same 1"
    chmod -R u+w vault; rm -rf vault; mv original vault
    is "  and the original is completed" "$(tree vault | grep -c "number") $(compgen -G "st/cryfs/*/journal-*" | wc -l)" "400 0"

    # The device vanishes in the middle: that is reported, and next time all is there.
    chmod -R u+w vault; rm -rf vault st; cp -a clean vault; cp -a st.clean st
    is "the device vanishes while writing" "$(RENAMES_LEFT=2 imp vault more/photos)" "*@(Input/output|I/O) error*"
    is "  next time, everything is there" "$(tree vault | grep -c "number")" 400

    coproc OPEN { "$TOOL" hold vault --state st 2>&1; }; read -r _ <&"${OPEN[0]}"
    is "open twice at the same time" "$("$TOOL" tree vault --state st 2>&1)" "*already open*"
    is "  for reading only, that works" "$("$TOOL" tree vault --state st --ro 2>&1 | grep -c number)" 400
    eval "exec ${OPEN[1]}>&-"; wait "$OPEN_PID" 2> /dev/null
    before=$(find vault -type f | wc -l); head -c 3000000 /dev/zero > film; imp vault film > /dev/null; v unlink-open vault /film
    is "deleted while open, then locked: no blocks stay" "$(find vault -type f | wc -l)" "$before"
    block=$(find vault -mindepth 2 -type f | head -1); rm "$block"; mkfifo "$block"
else
    files photos 0 30; imp vault photos > /dev/null; key=$(v recovery-key vault)
    f=$(find vault -mindepth 2 -type f -size +0 ! -name '*.diriv' ! -name '*.name' | head -5)
    chmod -R u+w vault; while read -r x; do printf X | dd of="$x" bs=1 seek=30 conv=notrunc status=none; done <<< "$f"
    is "recovery key although files are damaged" "$(v reset vault "$key" new 2>&1; echo $?)" "*0"
    is "  a wrong one is refused" "$(v reset vault "${key//[0-4]/7}" x)" "*another vault*"; export PASS=new
    is "two threads, one long name" "$(mkdir r; v create r --logn 10; v race r 700 | grep -c ok)" 3
    mkdir hl; v create hl --logn 10; long=$(printf 'l%.0s' {1..200}); v store hl "/$long" x
    d=$(find vault -mindepth 1 -type d | head -1); rm -f "$d/gocryptfs.diriv"; mkfifo "$d/gocryptfs.diriv"
fi
is "a pipe planted in the vault does not hang it" "$(timeout 20 "$TOOL" tree vault --state st > /dev/null 2>&1; [ $? = 124 ] && echo hangs || echo goes on)" "goes on"

mkdir small
if [ "$(id -u)" = 0 ]; then unshare -m bash "$SELF" "$type" inside "$WORK"; else unshare -Urm bash "$SELF" "$type" inside "$WORK"; fi 2> why; r=$?
if [ $r = 1 ] && grep -q "unshare failed\|not permitted" why || [ $r = 5 ]; then echo "$type: full disk not tested, as this system does not let a user mount a small one"; elif [ $r != 0 ]; then bad=1; cat why; fi
exit $bad
