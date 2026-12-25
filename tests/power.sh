#!/bin/bash
# The power fails, or a stick is pulled, right after a vault was locked, or while it is in
# use: what was reported as done has to be there. As root, for the disk images.
# Usage: power.sh TYPE
cd "$(dirname "$0")/.." || exit 1
[ "$(id -u)" = 0 ] || { echo "power.sh: needs root for its disk images"; exit 0; }
TOOL=${TOOL:-$PWD/build/vaulttool} type=$1 bad=0; export PASS=test
WORK=$(mktemp -d); cd "$WORK" || exit 1
trap 'for m in disk cut mnt; do mountpoint -q "$WORK/$m" && umount -l "$WORK/$m"; done; rm -rf "$WORK"' EXIT
is() { if [[ $2 == $3 ]]; then printf '%-10s %-60s ok\n' "$type" "$1"; else printf '%-10s %-60s FAILED\n    got: %s\n' "$type" "$1" "${2:0:500}"; bad=1; fi; }
files() { local i; mkdir -p "$1"; for ((i = $2; i < $3; i++)); do head -c 5000 /dev/zero | tr '\0' x > "$1/picture of a long summer day at the sea, number $i"; done; }
# An image taken while the disk is in use is what a power cut leaves.
look() {        # image: how many files, and how many of them cannot be read
    mount -o loop "$1" cut 2> /dev/null || { echo "no filesystem"; return; }
    "$TOOL" tree cut/v --state cut/st > list 2>&1; umount cut
    echo "$(grep -c '5000 .*number' list) files, $(grep -c 'error\|damaged\|missing\|wrong' list) damaged"
}
mkdir disk cut mnt; dd if=/dev/zero of=image bs=1M count=120 status=none; mkfs.ext4 -q image; mount -o loop image disk
files photos 0 300; files more/photos 300 400; mkdir disk/v
"$TOOL" create disk/v --type "$type" --logn 10 --fast; "$TOOL" ops disk/v import skip / "$WORK/photos" --state disk/st > /dev/null; sync -f disk; sleep 1
"$TOOL" ops disk/v import skip+merge / "$WORK/more/photos" --state disk/st > /dev/null
cp --sparse=always image image0; sleep 2; cp --sparse=always image image2; sleep 4; cp --sparse=always image image6
for t in 0 2 6; do is "power cut $t s after locking" "$(look image$t)" "400 files, 0 damaged"; done

# While it is mounted: programs that ask for it (fsync) can rely on it. The rest may be missing,
# but must not take older files along.
"$TOOL" mount disk/v "$WORK/mnt" --state disk/st > log 2>&1 & pid=$!; for _ in $(seq 600); do grep -q ready log && break; sleep 0.05; done
for i in $(seq 400 430); do cp "photos/picture of a long summer day at the sea, number 1" "mnt/photos/late number $i"; done
sync "mnt/photos/late number 430"; cp --sparse=always image image7
for i in $(seq 431 460); do cp "photos/picture of a long summer day at the sea, number 1" "mnt/photos/late number $i"; done
sleep 1.7; cp --sparse=always image image8; sleep 3; cp --sparse=always image image9; kill $pid; wait $pid
for t in 8 9; do got=$(look image$t); is "power cut while mounted ($got)" "$(sed 's/.* files, //' <<< "$got") $((${got%% *} >= 401))" "* 1"; done
[ "$type" = cryfs ] && is "  all of what was synced" "$(look image7)" "431 files, 0 damaged"
exit $bad
