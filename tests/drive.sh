#!/bin/bash
# With a slow drive, like a USB stick: the progress must not get far ahead of it, and nothing may count as done
# before it is there. Usage: drive.sh TYPE
cd "$(dirname "$0")/.." || exit 1
type=${1:-gocryptfs} B=$PWD/${BUILD:-build} bad=0
WORK=$(mktemp -d); trap 'rm -rf "$WORK"' EXIT; cd "$WORK" || exit 1; mkdir stick disk home run; chmod 700 run
unset XDG_CONFIG_HOME XDG_DATA_HOME XDG_STATE_HOME XDG_CACHE_HOME TUXFS_HOME     # or two of them share one list of vaults
export HOME=$WORK/home XDG_RUNTIME_DIR=$WORK/run DRIVE=$WORK/stick MBS=30 LOG=$WORK/log WATCH=1 PASS=test
is() { if [[ $2 == $3 ]]; then printf '%-10s %-60s ok\n' "$type" "$1"; else printf '%-10s %-60s FAILED\n    got: %s\n' "$type" "$1" "${2:0:900}"; bad=1; fi; }
slow() { : > "$LOG"; ASAN_OPTIONS=${ASAN_OPTIONS:-}:verify_asan_link_order=0 LD_PRELOAD=$B/slowdrive.so "$@" 2>&1; }
v() { "$B/vaulttool" "$@" --state "$WORK/state"; }
ops() { slow "$B/vaulttool" ops "$@" --state "$WORK/state"; }
vault() { mkdir "$1"; v create "$1" --type "$type" --logn 10 --fast; }
# Whether the display was at 100 % early or late, how long it took in tenths of what the drive needs for so many
# megabytes, and whether all of it had piled up until the end.
tell() { awk -v need="$(($1 / MBS))" '/100 %/ { print ($4 > $8 * 0.4 ? "late," : "early,"), ($8 > need * 0.8 ? "whole time" : "too soon") } /error/'
         sort -n "$LOG" | awk -v all="$1" 'END { print ($1 < all * 0.85 ? "in parts" : $1 " MB at once") }'; }

head -c 90000000 /dev/urandom > disk/film; mkdir disk/photos; for i in $(seq 20); do head -c 3000000 /dev/urandom > "disk/photos/$i"; done
vault stick/v; vault disk/w
is "import of a film: the progress is that of the drive" "$(ops stick/v import skip / "$WORK/disk/film" | tell 90 | xargs)" "late, whole time in parts"
is "export: not done before it is on the drive" "$(ops stick/v export skip "$WORK/stick" /film | tell 90 | xargs)" "late, whole time in parts"
is "  and it is the same" "$(cmp stick/film disk/film && echo same)" same; rm -r stick/film stick/v disk/film; vault stick/x
v ops disk/w import skip / "$WORK/disk/photos" > /dev/null
is "from one vault to another" "$(ops disk/w copy skip / /photos --to stick/x | tell 60 | xargs)" "*, whole time in parts"
is "cancelled when all was written already: it is done" "$(CANCEL_LATE=1 ops stick/x export skip "$WORK/stick" /photos/1)" "1 of 1 items, 3000000 of 3000000 bytes, first at *"
out=$(CANCEL_LATE=1 ops disk/w move skip / /photos/2 --to stick/x)
is "a move that is cancelled then: in both places" "$out $(v tree disk/w | grep -c ' /photos/2$') $(v tree stick/x | grep -c ' /2$')" "*cancelled*1 1"

# A vault in one file, which is written anew when it gets locked.
if [ -x "$B/twintool" ]; then
    v pack disk/w stick/packed.tuxvault; : > "$LOG"
    coproc T { slow "$B/twintool" Drive; }
    say() { echo "$*" >&"${T[1]}"; heard; }
    heard() { while read -r l <&"${T[0]}" && [ "$l" != . ]; do echo "$l"; done; }
    heard; out=$(say add "$WORK/stick/packed.tuxvault"; say unlock packed; say store packed /note; say lock packed; say state packed)
    is "locking a vault in one file" "$out $(tell 60 < /dev/null)" $'done\ndone\ndone\nlocked in parts'
    eval "exec ${T[1]}>&-"; wait "$T_PID" 2> /dev/null
fi
exit $bad
