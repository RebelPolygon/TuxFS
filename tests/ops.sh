#!/bin/bash
# Import, export, copy, move, delete, wipe and check. Usage: ops.sh TYPE
cd "$(dirname "$0")/.." || exit 1
TOOL=${TOOL:-$PWD/build/vaulttool}; T=$PWD/tests; type=$1
WORK=$(mktemp -d); trap 'chmod -R u+w "$WORK"; rm -rf "$WORK"' EXIT; cd "$WORK" || exit 1; bad=0
op() { "$TOOL" ops v "$@" --state st 2>&1 | tr -d '\0'; }
tree() { "$TOOL" tree v "$@" --state st; }
# "4 of 4 items, 5 of 5 bytes, first at /" -> "complete, first at /"
complete() { awk '$2 == "of" && $4 ~ /^items/ && $1 == $3 && $5 == $7 { sub(/^.* bytes/, "complete") } { print }' <<< "$1"; }
expect() { local what=$1 want=$2 got=$3; if [[ $got =~ $want ]]; then printf '%-10s %-52s ok\n' "$type" "$what"
           else printf '%-10s %-52s FAILED\n    got: %s\n' "$type" "$what" "${got:0:400}"; bad=1; fi; }
mkdir v; "$TOOL" create v --type "$type" --logn 10 --fast
python3 "$T/make-tree.py" src 5; python3 "$T/hosttree.py" src --times > want

out=$(op import skip / "$WORK/src"); tree /src --times | sed 's# /src/# /#' > got
expect "import a tree" "^complete.*, first at /src" "$(complete "$out")"
expect "  content, modes and times arrive" "^same" "$(diff want got | head -3; cmp -s want got && echo same)"
out=$(op export skip "$WORK/out" /src); mkdir -p out; op export skip "$WORK/out" /src > /dev/null
python3 "$T/hosttree.py" out/src --times > got; expect "export it again" "^same" "$(diff want got | head -3; cmp -s want got && echo same)"

echo one > a.txt; mkdir -p d1/sub d2/sub; echo 1 > d1/x; echo 2 > d2/x; echo 3 > d2/y; echo s1 > d1/sub/p; echo s2 > d2/sub/q
op import skip / "$WORK/a.txt" > /dev/null; echo two > a.txt
expect "conflict: skip" "asked: a.txt.*" "$(op import skip / "$WORK/a.txt")"
expect "  keeps the old file" "^one" "$("$TOOL" cat v /a.txt --state st)"
expect "conflict: keep both" "first at /a \(2\).txt" "$(op import both / "$WORK/a.txt")"
expect "conflict: replace" "first at /a.txt" "$(op import replace / "$WORK/a.txt")"
expect "  has the new content" "^two" "$("$TOOL" cat v /a.txt --state st)"
expect "copy into the same folder numbers it" "first at /a \(3\).txt" "$(op copy skip / /a.txt)"

mkdir -p t1/d t2/d; cp -r d1/. t1/d/; cp -r d2/. t2/d/
op import skip / "$WORK/t1" > /dev/null; mkdir m; op import skip / "$WORK/t2/d" > /dev/null
expect "move a folder onto another: merge, files kept apart" "asked: d \(folders\).*asked: x.*" "$(op move both+merge / /t1/d | tr '\n' ' ')"
expect "  result has everything" "/d/sub/p.*/d/sub/q.*/d/x( \(2\))?.*/d/x( \(2\))?.*/d/y" "$(tree /d | tr '\n' ' ')"
expect "  source folder is gone" "^$" "$(tree /t1)"
expect "move with skip leaves the skipped file" "/d1/x" "$(op import skip / "$WORK/d1" > /dev/null; op import skip /t1 "$WORK/d1" > /dev/null; op move replace-all /t1 /d1 > /dev/null; op import skip / "$WORK/d1" >/dev/null; op move skip-all /t1 /d1 >/dev/null; tree /d1)"
expect "a folder does not go into itself" "cannot be put inside itself" "$(op move skip /d/sub /d)"
expect "a folder cannot replace a file" "asked: a.txt \(cannot replace\)" "$(mkdir -p z/a.txt; op import replace / "$WORK/z/a.txt")"
expect "import of something missing" "error: .*No such file" "$(op import skip / "$WORK/nope")"
ln -s a.txt picked; expect "a picked link brings its file" "two" "$(op import skip / "$WORK/picked" > /dev/null; "$TOOL" cat v /picked --state st)"

head -c 60000000 /dev/urandom > big
expect "cancel an import" "cancelled, first at -" "$(CANCEL_AT=3000000 op import skip / "$WORK/big")"
expect "  leaves nothing behind" "^$" "$(tree / | grep -E "big|part")"
op delete skip - /src /d /d1 /t1 /big > /dev/null; expect "delete" "^$" "$(tree / | grep -E "/(src|d|d1|t1)(/|$)")"

# Wiping goes by what was imported and is still the same, never by what lies there by then.
iw() { "$TOOL" ops v import+wipe "$@" --state st 2>&1 | tr -d '\0'; }
cp -r d1 w; expect "wipe the originals" "^complete.* complete" "$(complete "$(iw skip / "$WORK/w")" | tr '\n' ' ')"; expect "  they are gone" "gone" "$([ -e w ] || echo gone)"
echo old > s1; op import skip / "$WORK/s1" > /dev/null; echo "only copy" > s1; echo x > s2; iw skip / "$WORK/s1" "$WORK/s2" > /dev/null
expect "wipe: a skipped file stays" "^only copy s1$" "$(cat s1 | tr '\n' ' ')$(ls s1 s2 2>/dev/null)"
mkdir -p t4/in; echo a > t4/in/a; echo b > t4/in/b; op import skip / "$WORK/t4" > /dev/null; echo "b only here" > t4/in/b; echo c > t4/in/c; iw skip-all+merge / "$WORK/t4" > /dev/null
expect "  also deep in a folder" "^t4/in/a t4/in/b b only here$" "$(find t4 -type f | sort | tr '\n' ' ')$(cat t4/in/b)"
echo 1 > ch; expect "wipe: a file changed since stays" "error: .*has changed since.* 1, later" "$(BETWEEN="echo 1, later > $WORK/ch" iw skip / "$WORK/ch" | tr '\n' ' ') $(cat ch 2>&1)"
mkdir nf; echo 1 > nf/a; BETWEEN="echo new > $WORK/nf/b" iw skip / "$WORK/nf" > /dev/null; expect "wipe: a file added since stays" "^b new$" "$(ls nf | tr '\n' ' ')$(cat nf/b)"
mkdir hl; echo "shared content" > hl/a; ln hl/a other-name; expect "wipe: another name keeps its content" "under another name.* shared content gone" "$(iw skip / "$WORK/hl" | tr '\n' ' ') $(cat other-name) $([ -e hl ] || echo gone)"
mkdir real; echo p > real/p; ln -s real picked2; iw skip / "$WORK/picked2" > /dev/null; expect "wipe: a picked link and what it leads to" "^$" "$(ls -d real picked2 2>/dev/null)"
echo target > lt; op import skip / "$WORK/lt" > /dev/null; mkdir ld; ln -s nowhere ld/lt; op import replace-all+merge /ld0 "$WORK/ld" > /dev/null; mkdir over; ln -s nowhere over/lt; op import skip / "$WORK/over" > /dev/null
expect "a link replaces a file, in one step" "first at /over" "$(rm over/lt; echo f > over/lt; op import replace+merge / "$WORK/over" | tail -1)"

# A vault is never taken along into itself, and nothing goes into its own folder.
mkdir home; echo doc > home/doc; mv v home/v; ln -s home/v v
expect "import what the vault lies in" "error: .*/home/v: this belongs to a vault that is open.*2 of 2 items" "$(op import skip / "$WORK/home" | tr '\n' ' ')"
expect "  brings the rest, but not the vault" "^/home/doc $" "$(tree /home | awk '{print $NF}' | tr '\n' ' ')"
expect "import from the vault's own folder" "error: .*belongs to a vault that is open" "$(op import skip / "$WORK/home/v/gocryptfs.conf" "$WORK/home/v/cryfs.config")"
expect "export into the vault's own folder" "error: .*this folder belongs to a vault" "$(op export skip "$WORK/home/v" /a.txt)"
rm v; mv home/v v

mkdir v2; "$TOOL" create v2 --type "$type" --logn 10 --fast --state st2; op import skip / "$WORK/d2" > /dev/null
"$TOOL" ops v move skip / /d2 /a.txt --to v2 --state st > moved.log 2>&1; expect "move to another vault" "^complete" "$(complete "$(cat moved.log)")"
expect "  arrived there, gone here" "^/a.txt /d2 /d2/sub /d2/sub/q /d2/x /d2/y $" "$("$TOOL" tree v2 --state st | awk '{print $NF}' | tr '\n' ' ')$(tree / | grep -E ' /(d2|a.txt)$')"
expect "check a healthy vault" "complete, first" "$(complete "$(op check skip - /)")"
op import skip / "$WORK/d1" > /dev/null; "$TOOL" chmod v 500 /d1/sub --state st; "$TOOL" chmod v 100 /d1 --state st
expect "delete a write-protected folder" "^$" "$(op delete skip - /d1 | grep error; tree / | grep /d1)"
f=$(find v -mindepth 1 -type f -size +0 ! -name '*.conf*' ! -name '*.config' ! -name '*.diriv' ! -name '*.name' | sort | tail -1)
chmod u+w "$f"; printf 'X' | dd of="$f" bs=1 seek=45 conv=notrunc status=none; expect "check finds a damaged one" "error: |root folder cannot be read" "$(op check skip - /)"
exit $bad
