#!/bin/bash
# Changes made behind TuxFS's back have to be noticed, never returned as data.
cd "$(dirname "$0")/.." || exit 1
TOOL=${TOOL:-$PWD/build/vaulttool}
WORK=$(mktemp -d); trap 'rm -rf "$WORK"' EXIT; cd "$WORK" || exit 1
bad=0
t() { "$TOOL" "$@" --state "$WORK/state"; }
expect() {      # description | pattern in the output of the command
    local what=$1 want=$2 out; shift 2; out=$("$@" 2>&1 | tr -d '\0'); if [[ $out =~ $want ]]; then printf '%-62s ok\n' "$what"
    else printf '%-62s FAILED\n    got: %s\n' "$what" "${out:0:300}"; bad=1; fi
}
flip() { printf "\\x$(printf %02x $(( $(od -An -tu1 -j "$2" -N1 "$1") ^ 1 )))" | dd of="$1" bs=1 seek="$2" conv=notrunc status=none; }
fresh() { chmod -R u+w v 2>/dev/null; rm -rf v; cp -a clean v; }

echo "-- gocryptfs"
mkdir clean; t create clean --logn 10
mkdir src; head -c 20000 /dev/zero | tr '\0' A > src/one; head -c 20000 /dev/zero | tr '\0' B > src/two; mkdir src/dir; echo x > src/dir/three
t import clean src
f=$(find clean -type f -size +10k | head -1); g=$(find clean -type f -size +10k | tail -1)
fresh; expect "untouched vault reads fine" '/two' t tree v
fresh; flip "v/${f#clean/}" 9000; expect "flipped byte in a file" '(Input/output|I/O) error' t tree v
fresh; flip "v/${f#clean/}" 5; expect "flipped byte in a file header" '(Input/output|I/O) error' t tree v
fresh; dd if="v/${f#clean/}" of="v/${f#clean/}" bs=1 skip=18 seek=4146 count=4128 conv=notrunc status=none
expect "block copied to another place in the file" '(Input/output|I/O) error' t tree v
fresh; dd if="v/${f#clean/}" of="v/${g#clean/}" bs=1 skip=18 seek=18 count=4128 conv=notrunc status=none
expect "block copied into another file" '(Input/output|I/O) error' t tree v
fresh; mv "v/${f#clean/}" "v/AAAAAAAAAAAAAAAAAAAAAA"; expect "renamed encrypted file" 'cannot be decrypted' t tree v
fresh; d=$(find v -mindepth 1 -type d); rm -f "$d/gocryptfs.diriv"; expect "deleted folder IV" '(Input/output|I/O) error' t tree v
fresh; ln -s /etc v/link; expect "planted symlink does not lead anywhere" 'cannot be decrypted|(Input/output|I/O) error' t tree v
fresh; sed -i 's/"N": 1024/"N": 512/' v/gocryptfs.conf; expect "weakened key derivation" 'out of range' t tree v
fresh; echo '{"Version": 2' > garbage; chmod u+w v/gocryptfs.conf; cp garbage v/gocryptfs.conf; expect "broken config" 'not valid JSON' t tree v
fresh; expect "wrong password" 'Wrong password' env PASS=nope "$TOOL" tree v

echo "-- CryFS"
chmod -R u+w clean; rm -rf clean v state; mkdir clean; t create clean --type cryfs --fast; t import clean src; cp -a clean older
t store clean /one "version two of this file"; t store clean /new "another file"
blocks=$(find clean -mindepth 2 -type f -printf '%P\n')
renew() { rm -rf v state; cp -a clean v; cp -a state.good state; rm -rf vault; mv v vault; }
# the state is tied to the folder's path, so always use the same one
cp -a clean vault; t tree vault > /dev/null; cp -a state state.good
renew; expect "untouched volume reads fine" '/new' t tree vault
b=$(find vault -mindepth 2 -type f | head -1)
for b in $blocks; do renew; flip "vault/$b" 5000; "$TOOL" tree vault --state state > out 2>&1 && { echo "    flipped byte in $b went unnoticed"; bad=1; }; done
printf '%-62s ok\n' "flipped byte in each of $(wc -w <<< "$blocks") blocks"
set -- $blocks
renew; cp "vault/$1" "vault/$2"; expect "block file replaced by another one" 'exchanged|(Input/output|I/O) error' t tree vault
renew; rm "vault/$1"; expect "deleted block" 'is missing|(Input/output|I/O) error' t tree vault
# put back older copies of all blocks that changed
renew; n=0; for b in $blocks; do [ -e "older/$b" ] && ! cmp -s "older/$b" "vault/$b" && { cp "older/$b" "vault/$b"; n=$((n+1)); }; done
expect "rollback of $n changed block(s)" 'older state than' t tree vault
expect "... opens when that is confirmed" '/one' t tree vault --accept-older
expect "... and is remembered" '/one' t tree vault
renew; rm -rf vault other; mkdir other; "$TOOL" create other --type cryfs --fast; mv other vault
expect "volume exchanged for a different one" 'not the CryFS volume that was' t tree vault
expect "... opens when that is confirmed" '^$' t tree vault --accept-replaced
renew; expect "wrong password" 'Wrong password' env PASS=nope "$TOOL" tree vault --state state
renew; flip vault/cryfs.config 100; expect "flipped byte in the config" 'Wrong password|damaged' t tree vault
exit $bad
