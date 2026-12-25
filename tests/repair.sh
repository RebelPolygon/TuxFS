#!/bin/bash
# Damages vaults in many ways and repairs them: repair.sh TYPE [SEED]
cd "$(dirname "$0")/.." || exit 1
TYPE=${1:-gocryptfs} SEED=${2:-1}
TOOL=${TOOL:-$PWD/build/vaulttool} T=$PWD/tests
WORK=$(mktemp -d); trap 'chmod -R u+w "$WORK"; rm -rf "$WORK"' EXIT; cd "$WORK" || exit 1
bad=0; export SAME_CTIME=1
ok() { printf '%-64s ok\n' "$1"; }
no() { printf '%-64s FAILED\n    %s\n' "$1" "${2:0:600}"; bad=1; }
is() { [[ $2 == $3 ]] && ok "$1" || no "$1" "got: $2"; }
list() { python3 -I "$T/damage.py" list "$1"; }
hurt() { python3 -I "$T/damage.py" "$@"; }
reset() { chmod -R u+w v v.repair 2>/dev/null; rm -rf v v.repair; cp -a clean v; [ -d keep ] && cp -a keep v.repair; }
same() { if cmp -s <(list v) clean.list; then ok "$1"; else no "$1" "$(diff <(list v) clean.list | head -5)"; fi; }

mkdir clean src; "$TOOL" create clean --type "$TYPE" --fast --logn 10 --state s
python3 - "$SEED" <<'PY'
import os, random, sys
r = random.Random(int(sys.argv[1]))
for i in range(250):
    d = f"src/dir{i % 13}/sub{i % 5}"; os.makedirs(d, exist_ok=True)
    open(f"{d}/file{i}", "wb").write(r.randbytes(int(r.paretovariate(0.6) * 500) % 600000))
open("src/large", "wb").write(r.randbytes(30_000_000)); open("src/empty", "w"); os.symlink("large", "src/link")
PY
"$TOOL" import clean src --state s
reset; list v > clean.list; n=$(wc -l < clean.list)
"$TOOL" repair-update v || no "making repair data" ""
size=$(du -sb v.repair | cut -f1) all=$(du -sb v | cut -f1)
[ $((size * 100 / all)) -le 14 ] && ok "$n files, repair data is $((size * 100 / all)) % on top" || no "repair data too large" "$size of $all"
is "nothing wrong at first" "$("$TOOL" repair v)" "$n files, 0 damaged, 0 missing, 0 fixed, 0 hopeless, 0 changed, 0 added, 0 bad*"
cp -a v.repair keep
before=$(ls -i v.repair); "$TOOL" repair-update v; is "nothing to do, nothing rewritten" "$(ls -i v.repair)" "$before"

run() {     # what, damage args..., -- expected numbers
    local what=$1 c; shift; reset; c=$(hurt "$1" v "$SEED" "$2")
    is "$what: found" "$("$TOOL" repair v)" "$n files, ${3//N/$c} 0 fixed, 0 hopeless*"
    "$TOOL" repair v fix back > out; is "$what: repaired" "$(cat out)" "*, $c fixed, 0 hopeless*"; same "$what: exactly as before"
}
run "flipped bits in 25 files" flip 25 "N damaged, 0 missing,"
run "a stretch of 6 % overwritten" zero 6 "1 damaged, 0 missing,"
run "files with 4 % of the data gone" lose 4 "0 damaged, N missing,"
run "8 files cut short" cut 8 "N damaged, 0 missing,"
run "garbage after 8 files" grow 8 "N damaged, 0 missing,"

reset; hurt lose v "$SEED" 3 > /dev/null; hurt flip v "$SEED" 20 > /dev/null; hurt mid v.repair "$SEED" 3 > /dev/null
# (Its index is there twice, at both ends. The next line destroys the first one.)
for f in v.repair/*.rep; do dd if=/dev/zero of="$f" bs=4096 count=3 conv=notrunc status=none; dd if=/dev/zero of="$f" bs=4096 count=40 seek=200 conv=notrunc status=none; done
"$TOOL" repair v fix back > out; same "everything at once, with damaged repair data"
"$TOOL" repair-update v; is "damaged repair data made anew" "$("$TOOL" repair v)" "$n files, 0 damaged, 0 missing, 0 fixed, 0 hopeless, 0 changed, 0 added, 0 bad*"

reset; c=$(hurt lose v "$SEED" 45); "$TOOL" repair v fix back > out; h=$(sed 's/.* \([0-9]*\) hopeless.*/\1/' out)
is "too much damage is said to be so" "$(cat out)" "*, 0 damaged, $c missing, $((c - h)) fixed, $h hopeless*"
[ "$h" -gt 0 ] && [ -z "$(comm -23 <(list v | sort) <(sort clean.list))" ] && [ "$(list v | wc -l)" = $((n - h)) ] && ok "... and what is there is right" || no "... and what is there is right" "$h hopeless of $c, $(list v | wc -l) of $n files are there"
reset; hurt flip v "$SEED" 5 > /dev/null; echo new > v/zzz; is "repair data never adopts damage" "$("$TOOL" repair-update v 2>&1)" "*are damaged*"
rm v/zzz; "$TOOL" repair v fix > out; same "... and still repairs it"

# changes made on purpose, by a program that sets the time back
reset; (unset SAME_CTIME; "$TOOL" repair-update v 20); f=$(find v -type f -size +8k | sort | head -1); m=$(stat -c %y "$f"); sleep 0.02; printf 'new title' | dd of="$f" bs=1 seek=5000 conv=notrunc status=none; touch -d "$m" "$f"; now=$(sha256sum "$f")
is "content differs, although the time is the same: doubtful" "$(unset SAME_CTIME; "$TOOL" repair v)" "$n files, 0 damaged, 0 missing, 0 fixed*, 1 doubtful"
(unset SAME_CTIME; "$TOOL" repair v fix back > out); is "... and left alone" "$(sha256sum "$f") $(cat out)" "$now *0 fixed*1 doubtful"
cp -a v v2; cp -a v.repair v2.repair; is "... unless the user knows better" "$(unset SAME_CTIME; "$TOOL" repair v fix doubt)" "*, 1 fixed*"; same "... which brings back what was"
rm -rf v; mv v2 v; rm -rf v.repair; mv v2.repair v.repair; is "an update takes it over" "$(unset SAME_CTIME; "$TOOL" repair-update v 20 2>&1; "$TOOL" repair v)" "$n files, 0 damaged, *"
printf 'longer' >> "$f"; touch -d "$m" "$f"; is "the same with another size" "$(unset SAME_CTIME; "$TOOL" repair v)" "*, 0 damaged, *1 doubtful"

# a file that is written to while the vault is being repaired
reset; "$TOOL" repair-update v; hurt flip v "$SEED" 250 > /dev/null; f=$(find v -type f -size +8k | sort | sed -n 5p)
MEANWHILE="sleep 0.02; echo newer > '$f'" "$TOOL" repair v fix > out; is "written to during the repair: the newer one stays" "$(cat "$f") $(cut -d, -f2,4 out)" "newer *damaged*fixed"

# repair data must not reach out of the vault
reset; d=$(cd v && find . -mindepth 1 -type d | sort | head -1); [ -n "$d" ] && { mv "v/$d" outside; ln -s "$PWD/outside" "v/$d"; f=$(find outside -type f | head -1); find outside -type f > before; rm "$f"; grep -vxF "$f" before > expected
"$TOOL" repair v fix back > out; cmp -s <(find outside -type f) expected && ok "a folder that is a link now: nothing is written there" || no "a folder that is a link" "$(find outside -type f | grep -vxFf expected | head)"; rm -rf outside; }

# changes made on purpose
reset; "$TOOL" store v /new "a new file" --state s; "$TOOL" store v /large "now a small one" --state s; list v > changed.list
is "changed files are not taken for damaged" "$("$TOOL" repair v)" "*, 0 damaged, *"
"$TOOL" repair-update v; m=$(wc -l < changed.list); is "after an update" "$("$TOOL" repair v)" "$m files, 0 damaged, 0 missing, 0 fixed, 0 hopeless, 0 changed, 0 added, 0 bad*"
hurt flip v "$SEED" 9 > /dev/null; "$TOOL" repair v fix > out; cmp -s <(list v) changed.list && ok "... and damage since then" || no "... and damage since then" "$(cat out)"

# one single file that carries its repair data
cat clean.list src/large > one; cp one one.clean; "$TOOL" repair-append one
is "a single file: fine" "$("$TOOL" repair-file one)" "1 files, 0 damaged*"
python3 - "$SEED" <<'PY'
import os, random, sys
r = random.Random(int(sys.argv[1])); n = os.path.getsize("one.clean")
with open("one", "r+b") as f:
    for _ in range(30): f.seek(r.randrange(n)); f.write(b"!")
    f.seek(r.randrange(n * 9 // 10)); f.write(bytes(n // 20)); f.seek(-4000, 2); f.write(bytes(4000))
PY
"$TOOL" repair-file one fix > out; cmp -s <(head -c "$(stat -c %s one.clean)" one) one.clean && ok "... repaired, its last page included" || no "single file" "$(cat out)"

# A program that knows no more than what docs/formats.md says.
mkdir tiny tinysrc; head -c 2500000 /dev/urandom > tinysrc/a; touch tinysrc/none; ln -s a tinysrc/link
"$TOOL" create tiny --type "$TYPE" --fast --logn 10 --state s; "$TOOL" import tiny tinysrc --state s
"$TOOL" repair-update tiny; "$TOOL" pack tiny tiny.tuxvault 10
is "another program can repair with it, too" "$(python3 -I "$T/repair-format.py" tiny 2>&1; python3 -I "$T/repair-format.py" tiny.tuxvault 2>&1)" "restored [1-9]*restored [1-9]*"
exit $bad
