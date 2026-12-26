#!/bin/bash
# Opening and closing vaults that are kept in one file: packed.sh TYPE
cd "$(dirname "$0")/.." || exit 1
TYPE=${1:-gocryptfs} BUILD=${BUILD:-build}
TOOL=$PWD/$BUILD/vaulttool PT=$PWD/$BUILD/packedtool
WORK=$(mktemp -d); trap 'mountpoint -q "$WORK/small" && umount "$WORK/small"; chmod -R u+w "$WORK"; rm -rf "$WORK"' EXIT; cd "$WORK" || exit 1
unset XDG_CONFIG_HOME XDG_STATE_HOME XDG_CACHE_HOME TUXFS_HOME; export XDG_DATA_HOME=$WORK/data HOME=$WORK
# A state of its own for each call: CryFS would mind the versions going apart.
C=$XDG_DATA_HOME/tuxfs/unpacked bad=0
ok() { printf '%-64s ok\n' "$1"; }
is() { if [[ $2 == $3 ]]; then ok "$1"; else printf '%-64s FAILED\n    got: %s\n' "$1" "${2:0:400}"; bad=1; fi; }
names() { rm -rf look; "$TOOL" unpack "$1" look && "$TOOL" tree look --state "st$RANDOM$RANDOM" 2>&1 | awk '{print $NF}' | xargs; }
new() { "$TOOL" store "$C/id" "$1" "content of $1" --state "st$RANDOM$RANDOM"; }
left() { ls "$C" 2>/dev/null | xargs; }

mkdir v; "$TOOL" create v --type "$TYPE" --fast --logn 10 --state "st$RANDOM$RANDOM"; "$TOOL" store v /first "one" --state "st$RANDOM$RANDOM"; "$TOOL" pack v f.tuxvault 10
is "a wrong password is noticed before unpacking" "$(PASS=nope "$PT" prepare f.tuxvault id)" "ERROR Wrong password*"; is "... and leaves nothing" "$(left)" "id.lock"
"$PT" prepare f.tuxvault id; is "unpacked" "$(left | sed 's/ id.ini.part//')" "id id.ini id.lock"; s=$(stat -c '%i %Y' f.tuxvault); "$PT" finish f.tuxvault id 10; is "without changes, the file is not written" "$(stat -c '%i %Y' f.tuxvault) $(left)" "$s id.lock"
"$PT" prepare f.tuxvault id; new /second; is "changes are noticed" "$("$PT" waiting x id) $("$PT" waiting x id "$TYPE")" "waiting $([ "$TYPE" = cryfs ] && echo unfinished || echo waiting)"
"$PT" closed x id; is "... and that the vault was locked properly" "$("$PT" waiting x id "$TYPE")" waiting
"$PT" finish f.tuxvault id 10; is "changes are in the file" "$(names f.tuxvault)" "/first /second"; is "... and only there" "$(left)" "id.lock"; is "... with repair data" "$("$TOOL" pack-info f.tuxvault)" "* 10"

"$PT" prepare f.tuxvault id; new /third     # and now the program crashes
is "after a crash, the changes are still there" "$("$PT" prepare f.tuxvault id)" "NOTICE There were changes*"; "$PT" finish f.tuxvault id 10; is "... and get into the file" "$(names f.tuxvault)" "/first /second /third"

cp f.tuxvault before.tuxvault; "$PT" prepare f.tuxvault id; new /mine
"$TOOL" unpack before.tuxvault other; "$TOOL" store other /theirs "x" --state "st$RANDOM$RANDOM"; "$TOOL" pack other f.tuxvault
is "a file changed by somebody else is kept" "$("$PT" finish f.tuxvault id 10)" "NOTICE *next to it*"; is "... as it is" "$(names f.tuxvault)" "/first /second /theirs /third"
is "... and so are our changes" "$(names 'f (changes from this computer).tuxvault')" "/first /mine /second /third"; is "... nothing left" "$(left) $(ls -A | grep -c part)" "id.lock 0"
"$PT" prepare f.tuxvault id; new /mine2; "$TOOL" store other /theirs2 "x" --state "st$RANDOM$RANDOM"; "$TOOL" pack other f.tuxvault     # crash, and changed elsewhere
is "the same after a crash" "$("$PT" prepare f.tuxvault id)" "NOTICE *next to it*"; is "... opens theirs" "$("$TOOL" tree "$C/id" --state "st$RANDOM$RANDOM" 2>&1 | awk '{print $NF}' | xargs)" "/first /second /theirs /theirs2 /third"; is "... and keeps ours" "$(names 'f (changes from this computer 2).tuxvault')" "/first /mine2 /second /theirs /third"; "$PT" finish f.tuxvault id

"$TOOL" pack-repair f.tuxvault 20; printf 'damage' | dd of=f.tuxvault bs=1 seek=700 conv=notrunc status=none
is "a damaged config is repaired on opening" "$("$PT" prepare f.tuxvault id)" "NOTICE The file was damaged*everything back*"; "$PT" finish f.tuxvault id 20
is "... and is in order after locking" "$("$TOOL" repair-file f.tuxvault)" "1 files, 0 damaged*0 bad*"
printf 'damage' | dd of=f.tuxvault bs=1 seek=$(($(stat -c %s f.tuxvault) - 9000)) conv=notrunc status=none; cp f.tuxvault hurt.tuxvault
is "damaged repair data is made anew" "$("$PT" prepare f.tuxvault id)" "NOTICE The repair data in the file was damaged and was made anew*"; "$PT" finish f.tuxvault id 20
is "... and is in order then" "$("$TOOL" repair-file hurt.tuxvault; "$TOOL" repair-file f.tuxvault)" "*1 bad volumes*0 damaged*0 bad volumes*"
truncate -s -5000 f.tuxvault; "$PT" prepare f.tuxvault id > out; "$PT" finish f.tuxvault id 20
is "a file whose end was cut off is made whole" "$(cat out) $("$TOOL" pack-info f.tuxvault) $("$TOOL" repair-file f.tuxvault)" "NOTICE*made anew* 20 1 files, 0 damaged*0 bad*"
mkdir small && mount -t tmpfs -o size=1m tmpfs small 2>/dev/null && {
    "$TOOL" pack v small/f.tuxvault; "$PT" prepare small/f.tuxvault id; head -c 3000000 /dev/urandom > big; mkdir src; mv big src; "$TOOL" import "$C/id" src --state "st$RANDOM$RANDOM"
    is "a full disk" "$("$PT" finish small/f.tuxvault id)" "ERROR *No space left*"; is "... leaves the old file alone" "$(names small/f.tuxvault) $(ls small)" "/first f.tuxvault"; is "... and keeps the changes for later" "$("$PT" waiting x id)" waiting
    umount small; is "a drive that is gone" "$("$PT" finish small/f.tuxvault id)" ""; is "the file is made again" "$(names small/f.tuxvault)" "/big /first"; }

# Two sessions of the same user, a crash while writing, and a link in place of the file.
"$PT" finish f.tuxvault id; "$TOOL" pack v f.tuxvault; coproc OTHER { STAY=1 "$PT" prepare f.tuxvault id; }; read -r _ <&"${OTHER[0]}"
is "a second session cannot open it" "$("$PT" prepare f.tuxvault id) $("$PT" finish f.tuxvault id)" "ERROR This vault is open in another session*ERROR *"; eval "exec ${OTHER[1]}>&-"; wait "$OTHER_PID" 2> /dev/null
is "... but once that has ended" "$("$PT" prepare f.tuxvault id)" ""; new /more; touch .f.tuxvault.abcdef.part f.tuxvault.part; (flock 9; "$PT" finish f.tuxvault id; ls -A | grep '[.]part$' | xargs > parts) 9> .f.tuxvault.ghijkl.part
is "leftovers of a crash go, what is being written stays" "$(cat parts)" ".f.tuxvault.ghijkl.part f.tuxvault.part"; rm -f .f.tuxvault.ghijkl.part f.tuxvault.part
mkdir far; mv f.tuxvault far/; ln -s far/f.tuxvault f.tuxvault; "$PT" prepare f.tuxvault id; new /linked; "$PT" finish f.tuxvault id
is "if the file is a link, it stays one" "$(readlink f.tuxvault) $(names far/f.tuxvault) $(ls far)" "far/f.tuxvault *linked* f.tuxvault"

# Somebody else writes to the file while we do.
mkdir large; head -c 3000000 /dev/urandom > large/data; cp far/f.tuxvault theirs; "$PT" prepare f.tuxvault id; "$TOOL" import "$C/id" large --state "st$RANDOM$RANDOM"
MEANWHILE="ls -A far | grep -q part && touch theirs && mv theirs far/f.tuxvault" "$PT" finish f.tuxvault id > out
is "a file that changes while ours is written is kept, too" "$(cat out) $(ls far | wc -l) $(names far/f.tuxvault)" "NOTICE *next to it* 2 *linked*"; rm -rf large far/f\ *

# Changes that leave no other trace, files nobody may read, and files that vanish.
"$PT" prepare f.tuxvault id; x=$(find "$C/id" -type f -size +40c ! -name '*conf*' | tail -1); m=$(stat -c %y "$x"); printf X | dd of="$x" bs=1 seek=50 conv=notrunc status=none; touch -d "$m" "$x"
is "a change is noticed although size and time are the same" "$("$PT" waiting x id)" waiting; "$PT" finish f.tuxvault id
"$PT" prepare f.tuxvault id; x=$(find "$C/id" -type f -size +40c ! -name '*conf*' | tail -1); mkdir "$C/id/closed"; echo inside > "$C/id/closed/file"; chmod 000 "$x"; chmod 500 "$C/id/closed"; x=${x#"$C/id/"}
is "a file that nobody may read is packed as well" "$("$PT" finish f.tuxvault id) $(left)" " id.lock"; chmod -R u+rwX look; rm -rf look; "$TOOL" unpack f.tuxvault look; is "... with its mode, and so are folders" "$(stat -c %a "look/$x" look/closed | xargs) $(cat look/closed/file)" "0 500 inside"; chmod -R u+rwX look

# Damage that cannot be repaired: open for reading only, and never written over the file.
mkdir more; head -c 200000 /dev/urandom > more/large; "$TOOL" import v more --state "st$RANDOM$RANDOM"
"$TOOL" pack v f.tuxvault; cp f.tuxvault whole.tuxvault; truncate -s -70000 f.tuxvault; s=$(sha256sum < f.tuxvault)
is "a file whose end is missing" "$("$PT" prepare f.tuxvault id)" "DAMAGED*NOTICE This file is damaged*reading only*"; new /new; is "... is never written over" "$("$PT" waiting x id) $("$PT" finish f.tuxvault id 10)$(sha256sum < f.tuxvault)" "nothing $s"
cp whole.tuxvault f.tuxvault; printf 'broken header' | dd of=f.tuxvault bs=512 seek=$(($(stat -c %s f.tuxvault) / 1024)) conv=notrunc status=none; is "... nor one with a broken part" "$("$PT" prepare f.tuxvault id)" "DAMAGED*"; "$PT" finish f.tuxvault id

# The computer went off before the working copy was on the disk.
cp whole.tuxvault f.tuxvault; SETTLE="$C/id.ini" "$PT" prepare f.tuxvault id; is "a working copy settles on the disk" "$(grep boot "$C/id.ini")" "boot="
new /kept; sed -i 's/^boot=.*/boot=another-start/' "$C/id.ini"; is "if the power went before that, it is not used" "$("$PT" waiting x id; "$PT" prepare f.tuxvault id)" "nothing*NOTICE The computer went off*"; is "... but the file" "$("$TOOL" tree "$C/id" --state "st$RANDOM$RANDOM" 2>&1 | awk '{print $NF}' | xargs)" "/first /large"; "$PT" finish f.tuxvault id
exit $bad
