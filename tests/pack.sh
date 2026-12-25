#!/bin/bash
# Vaults in a single file: pack.sh TYPE [SEED]
cd "$(dirname "$0")/.." || exit 1
TYPE=${1:-gocryptfs} SEED=${2:-1}
TOOL=${TOOL:-$PWD/build/vaulttool} T=$PWD/tests
WORK=$(mktemp -d); trap 'cd /; mountpoint -q "$WORK/small" && umount "$WORK/small"; chmod -R u+w "$WORK"; rm -rf "$WORK"' EXIT; cd "$WORK" || exit 1
bad=0
ok() { printf '%-64s ok\n' "$1"; }
no() { printf '%-64s FAILED\n    %s\n' "$1" "${2:0:600}"; bad=1; }
is() { [[ $2 == $3 ]] && ok "$1" || no "$1" "got: $2"; }
# The times of CryFS's block files mean nothing, so only seconds are kept.
list() { (python3 -I "$T/damage.py" list "$1"; cd "$1" && find . -type d -printf '%P %T@ %m\n' | sort) | if [ "$TYPE" = cryfs ]; then sed -E 's/ ([0-9]{10})\.?[0-9]{9,10} / \1 /'; else cat; fi; }
same() { if diff <(list "$2") <(list Personal) > d; then ok "$1"; else no "$1" "$(head -5 d)"; fi; }
fresh() { chmod -R u+w out 2>/dev/null; rm -rf out; }

mkdir Personal src; "$TOOL" create Personal --type "$TYPE" --fast --logn 10 --state s
long=$(printf 'a-rather-long-name-%.0s' {1..9})
mkdir -p "src/$long/$long/ümläut" src/dir; head -c 3000000 /dev/urandom > src/dir/big; for i in {1..60}; do head -c $((i * 137)) /dev/urandom > "src/$long/$long/ümläut/$i"; done
ln -s "../$long/$long/ümläut/7" src/dir/link; ln -s "$long/$long/$long" src/long-link; touch src/empty
"$TOOL" import Personal src --state s; "$TOOL" tree Personal --state s > tree
if [ "$TYPE" = gocryptfs ]; then f=$(find Personal -type f -size +1M); python3 -c 'import os, sys; os.setxattr(sys.argv[2], "user.test", sys.argv[1].encode())' "some value" "$f"; ln "$f" "$f.x"; touch -d "2001-02-03 04:05:06.789012345" "$f"; fi

"$TOOL" pack Personal v.tuxvault; is "recognised" "$("$TOOL" pack-info v.tuxvault)" "$([ "$TYPE" = cryfs ] && echo CryFS || echo gocryptfs) 0"
"$TOOL" unpack v.tuxvault out; same "unpacked as it was" out
mkdir t; tar -C t -xpf v.tuxvault 2> err; same "tar unpacks the same" t/Personal; [ -s err ] && no "tar has something to say" "$(cat err)"
is "the config comes first" "$(tar tf v.tuxvault | sed -n 2p)" "Personal/*conf*"
"$TOOL" tree t/Personal --state s2 > tree2; cmp -s tree tree2 && ok "the vault still opens" || no "the vault still opens" "$(diff tree tree2 | head -3)"
if [ "$TYPE" = gocryptfs ]; then
    f2=$(find out -type f -size +1M | head -1); is "attributes, several names of one file" "$(python3 -c 'import os, sys; print(os.getxattr(sys.argv[1], "user.test").decode())' "$f2" 2>/dev/null) $(stat -c %h "$f2")" "some value 2"
fi
is "does not tell who packed it" "$(tar tvf v.tuxvault | awk '{print $2}' | sort -u)" "0/0"

for how in "tar --format=gnu" "tar --format=pax" "tar --format=posix --xattrs" bsdtar; do
    command -v ${how%% *} > /dev/null || continue
    $how -cf other.tuxvault Personal; fresh; "$TOOL" unpack other.tuxvault out > err 2>&1; [[ $how =~ pax|posix ]] && same "made with $how" out || { "$TOOL" tree out --state s3 > tree2; cmp -s tree tree2 && ok "made with $how" || no "made with $how" "$(cat err)"; }
done
(cd Personal && tar -cf ../flat.tuxvault ./*); is "a vault without its folder" "$("$TOOL" unpack flat.tuxvault nothing 2>&1)" "*not*vault*"

plain=$(stat -c %s v.tuxvault); "$TOOL" pack-repair v.tuxvault 10; is "repair data added" "$("$TOOL" pack-info v.tuxvault)" "* 10"; tar tf v.tuxvault > l1 2> err; [ -s err ] && no "tar minds the repair data" "$(cat err)" || ok "tar does not mind the repair data"
cp v.tuxvault good.tuxvault
python3 - "$SEED" <<'PY'
import os, random, sys
r = random.Random(int(sys.argv[1])); n = os.path.getsize("v.tuxvault")
with open("v.tuxvault", "r+b") as f:
    f.seek(0); f.write(b"x" * 9000)                 # the first headers and the config
    f.seek(r.randrange(n // 2)); f.write(bytes(n // 25))
    for _ in range(12): f.seek(r.randrange(n)); f.write(b"!!")
PY
fresh; is "damage is repaired while opening" "$("$TOOL" unpack v.tuxvault out)" "damaged 1, fixed 1, hopeless 0*"; same "... completely" out
cmp -s <(head -c "$plain" v.tuxvault) <(head -c "$plain" good.tuxvault) && ok "... in the file itself" || no "... in the file itself" ""
"$TOOL" pack-repair v.tuxvault 0; is "repair data removed" "$("$TOOL" pack-info v.tuxvault)" "* 0"; [ "$(stat -c %s v.tuxvault)" -lt "$(stat -c %s good.tuxvault)" ] || no "file did not shrink" ""
printf 'broken header' | dd of=v.tuxvault bs=512 seek=$(($(stat -c %s v.tuxvault) / 1024)) conv=notrunc status=none; fresh; "$TOOL" unpack v.tuxvault out > err 2>&1; [ -d out ] && ok "without repair data, the rest is still unpacked" || no "rest not unpacked" "$(cat err)"

# somebody else's file must not reach out of the folder
python3 - "$TYPE" <<'PY'
import io, sys, tarfile
conf = "cryfs.config" if sys.argv[1] == "cryfs" else "gocryptfs.conf"
t = tarfile.open("evil.tuxvault", "w")
def add(name, data=b"evil", **k):
    i = tarfile.TarInfo(name); i.size = len(data)
    for a, b in k.items(): setattr(i, a, b)
    if i.type != tarfile.REGTYPE: i.size = 0; data = b""
    t.addfile(i, io.BytesIO(data))
add("V/" + conf); add("V/../../escaped1"); add("/tmp/escaped2"); add("V//escaped3"); add("V/./escaped4")
add("V/out", type=tarfile.SYMTYPE, linkname="/tmp"); add("V/out/escaped5"); add("V/up", type=tarfile.SYMTYPE, linkname=".."); add("V/up/escaped6")
add("V/dev", type=tarfile.CHRTYPE, devmajor=1, devminor=3); add("V/hard", type=tarfile.LNKTYPE, linkname="V/../../../etc/passwd"); add("V/suid", mode=0o6755)
t.close()
PY
"$TOOL" unpack evil.tuxvault evil > err 2>&1; found=$(ls /escaped* /tmp/escaped* "$WORK"/escaped* "$WORK"/../escaped* 2>/dev/null; find evil* -name 'escaped*' -o -type c -o -perm /6000 2>/dev/null)
[ -z "$found" ] && ok "a hostile file does no harm" || no "a hostile file" "$found"

mkdir small && mount -t tmpfs -o size=2m tmpfs small 2>/dev/null && {
    is "a full disk is said to be so" "$("$TOOL" pack Personal small/v.tuxvault 2>&1)" "*No space left*"; is "... and nothing is left behind" "$(ls small)" ""
    is "... also when unpacking" "$("$TOOL" unpack good.tuxvault small/out 2>&1)" "*free space*"; is "... and nothing is left behind" "$(ls small)" ""; }
is "not a vault file" "$("$TOOL" unpack src/dir/big x 2>&1; ls -d x* 2>/dev/null)" "*not a vault*"
exit $bad
