#!/bin/bash
# JPEG files as JPEG XL and back: nothing may get lost. Usage: convert.sh TYPE
# Needs libjxl, and Python's Pillow to make the pictures; without them, there is nothing to do.
cd "$(dirname "$0")/.." || exit 1
type=${1:-gocryptfs} B=$PWD/${BUILD:-build} T=$PWD/tests bad=0 n=0
WORK=$(mktemp -d); trap 'rm -rf "$WORK"' EXIT; cd "$WORK" || exit 1
unset XDG_CONFIG_HOME XDG_DATA_HOME XDG_STATE_HOME XDG_CACHE_HOME TUXFS_HOME; export HOME=$WORK STATE=$WORK/state
is() { if [[ $2 == $3 ]]; then printf '%-10s %-60s ok\n' "$type" "$1"; else printf '%-10s %-60s FAILED\n    got: %s\n' "$type" "$1" "${2:0:900}"; bad=1; fi; }
python3 -I "$T/make-jpegs.py" src 2> err || { echo "convert.sh: no Pillow, left out"; exit 0; }
new() { n=$((n + 1)); v=v$n; mkdir $v; "$B/vaulttool" create $v --type "$type" --logn 10 --fast --state "$STATE"
        for f in "$@"; do "$B/vaulttool" ops $v import skip / "$WORK/src/$f" --state "$STATE" > /dev/null; done; }
tree() { "$B/vaulttool" tree $v --times --state "$STATE"; }
size() { "$B/vaulttool" tree $v --state "$STATE" | awk '{ s += $3 } END { print s }'; }
convert() { "$B/converttool" $v "$1" 2>&1; }
mapfile -t good < <(ls src/good); mapfile -t odd < <(ls src/odd)

new "${good[@]/#/good/}"
[ "$(convert jxl | head -1)" = "menu: -" ] && { echo "convert.sh: no libjxl, left out"; exit 0; }
tree > before; s=$(size)
is "asked, and answered with Cancel: nothing happens" "$(ANSWER=0 convert jxl > out; tail -1 out; tree | cmp - before && echo same)" "*same"
out=$(ANSWER=1 convert jxl); is "${#good[@]} pictures become JPEG XL" "$out" "menu: Convert to JPEG XL…*instead of*"
is "  each of them" "$(tree | grep -ci '[.]jxl$') $(tree | grep -cvi '[.]jxl$')" "${#good[@]} 0"
is "  they take less space" "$(($(size) * 100 / s)) %" "[678]? %"
is "  with the old times" "$(diff <(cut -d' ' -f4 before | sort) <(tree | cut -d' ' -f4 | sort) && echo same)" same
out=$(ANSWER=1 convert jpeg); is "and JPEG files again" "$out" "menu: Convert back to JPEG…*are JPEG files again*"
is "  every byte is the same as before" "$(diff <(sed 's/odd-size.jpeg/odd-size.jpg/' before | sort) <(tree | sort) && echo same)" same

new "${odd[@]/#/odd/}" good/sub420.jpg
tree > before; out=$(ANSWER=1 CHECKED=1 convert jxl)
is "what cannot be converted is told in advance" "$out" "*Convert the picture to JPEG XL[?]*${#odd[@]} of the selected files are damaged, too large, or*they stay as they are*"
is "  and left alone" "$(tree | grep -v '[.]jxl$' | cmp - before && echo same) $(tree | grep -c '[.]jxl$')" "same 1"
out=$(ANSWER=1 CHECKED=1 convert jpeg); is "keeping the old files: another name, if that is in use" "$(tree)" "*/sub420 (2).jpg*/sub420.jpg*/sub420.jxl*"

new "odd/${odd[0]}"; is "nothing suitable: not even offered" "$(convert jpeg)" "menu: -"
new broken/damaged.jpg good/gray.jpg; tree > before; out=$(ANSWER=1 convert jxl)
is "a damaged file: told, and left alone" "$out $(grep damaged.jpg before | cmp - <(tree | grep damaged) && echo same)" "*damaged.jpg: *damaged* same"

new good/gray.jpg; ANSWER=1 convert jxl > out; "$B/vaulttool" cat $v /gray.jxl --state "$STATE" > gray.jxl
{ head -c -32 gray.jxl; head -c 32 /dev/zero; } > src/other-sum.jxl
new other-sum.jxl; is "not exactly the file of the checksum: told, and left alone" "$(ANSWER=1 convert jpeg) $(tree)" "*other-sum.jxl: It is not possible to get back exactly the old*/other-sum.jxl*"
# Made by cjxl 0.13. Older versions of the library make a slightly different JPEG file of it.
cp "$T/smoothed.jxl" src; new smoothed.jxl; out=$(ANSWER=1 convert jpeg)
if [[ $(tree) == *smoothed.jpg* ]]; then
    is "a smoothed picture: exactly the old file" "$("$B/vaulttool" cat $v /smoothed.jpg --state "$STATE" | sha256sum)" "cdd0d9078edefc96da90871b932b99290e3e45f0cca15d11386f9491b0a73478*"
else
    is "a smoothed picture, but an old library: said in advance" "$out" "*Nothing can be converted*version 0.13 or newer*stays as it is*"
fi

if command -v cjxl > /dev/null; then
    cjxl --quiet -q 90 --lossless_jpeg=0 src/good/sub444.jpg src/lossy.jxl 2> /dev/null; cjxl --quiet --lossless_jpeg=1 src/good/sub444.jpg src/exact.jxl 2> /dev/null
    new lossy.jxl; is "a JPEG XL file that never was a JPEG file: not offered" "$(convert jpeg)" "menu: -"
    head -c 9000 src/exact.jxl > src/cut.jxl
    new lossy.jxl exact.jxl cut.jxl; out=$(ANSWER=1 convert jpeg)
    is "with one that was, and a cut one: said in advance" "$out" "*Convert the picture back*2 of the selected files are damaged, or not made from a JPEG file*"
    is "  only the good one is converted" "$(tree)" "*/cut.jxl*/exact.jpg*/lossy.jxl*"
    is "  and is what cjxl made it from" "$("$B/vaulttool" cat $v /exact.jpg --state "$STATE" | cmp - src/good/sub444.jpg && echo same)" same
fi
exit $bad
