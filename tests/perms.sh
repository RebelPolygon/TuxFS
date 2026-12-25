#!/bin/bash
# Compares permissions in mounted vaults with a plain folder. As a normal user only.
cd "$(dirname "$0")/.." || exit 1
[ "$(id -u)" != 0 ] || { echo "not as root"; exit 1; }
TOOL=${TOOL:-$PWD/build/vaulttool} T=$PWD/tests WORK=$(mktemp -d) bad=0
trap 'kill $PID 2>/dev/null; sleep 0.3; fusermount3 -uz "$WORK/m" 2>/dev/null; chmod -R u+rwX "$WORK"; rm -rf "$WORK"' EXIT
mkdir "$WORK/plain" "$WORK/plain2" "$WORK/m"
python3 "$T/perms.py" "$WORK/plain" > "$WORK/want.gocryptfs"; python3 "$T/perms.py" "$WORK/plain2" --no-links > "$WORK/want.cryfs"
for kind in gocryptfs "gocryptfs --plaintextnames" cryfs ${OFFICIAL:+official}; do
    mkdir "$WORK/v"; PID=
    if [ "$kind" = official ]; then
        echo test > "$WORK/pw"; gocryptfs -init -q -scryptn 10 -passfile "$WORK/pw" "$WORK/v" 2>/dev/null; gocryptfs -q -passfile "$WORK/pw" "$WORK/v" "$WORK/m" 2>/dev/null
    else
        # shellcheck disable=SC2086
        "$TOOL" create "$WORK/v" --logn 10 --fast --type $kind
        "$TOOL" mount "$WORK/v" "$WORK/m" --state "$WORK/state" > "$WORK/log" 2>&1 & PID=$!
        for _ in $(seq 600); do grep -q ready "$WORK/log" && break; sleep 0.05; done
    fi
    want=$WORK/want.gocryptfs links=; [ "$kind" = cryfs ] && want=$WORK/want.cryfs links=--no-links
    python3 "$T/perms.py" "$WORK/m" $links > "$WORK/got"
    if d=$(diff "$want" "$WORK/got"); then printf '%-28s %d operations as in a plain folder        ok\n' "$kind" "$(wc -l < "$want")"
    else printf '%-28s FAILED\n' "$kind"; echo "$d" | grep '^[<>]' | head -${LINES_SHOWN:-30}; [ "$kind" = official ] || bad=1; fi
    if [ -n "$PID" ]; then kill $PID; wait $PID; grep -v ready "$WORK/log"; else fusermount3 -u "$WORK/m"; fi
    chmod -R u+rwX "$WORK/v"; rm -rf "$WORK/v"
done
exit $bad
