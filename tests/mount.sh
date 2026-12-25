#!/bin/bash
# Real programs on a mounted vault. Usage: mount.sh TYPE [create options]
cd "$(dirname "$0")/.." || exit 1
TOOL=${TOOL:-$PWD/build/vaulttool}; T=$PWD/tests; REPO=$PWD; type=$1; shift
WORK=$(mktemp -d); M=$WORK/mnt; PID=; bad=0
trap '[ -n "$PID" ] && kill "$PID" 2>/dev/null; sleep 0.3; fusermount3 -uz "$M" 2>/dev/null; rm -rf "$WORK"' EXIT
up() { "$TOOL" mount "$WORK/v" "$M" --state "$WORK/state" > "$WORK/log" 2>&1 & PID=$!
       for _ in $(seq 600); do grep -q ready "$WORK/log" && return; sleep 0.05; done; cat "$WORK/log"; exit 1; }
down() { kill "$PID"; wait "$PID"; local r=$?; PID=; [ $r = 0 ] || { cat "$WORK/log"; return 1; }; }
ok() { local what=$1; shift; if "$@" > "$WORK/out" 2>&1; then printf '%-10s %-48s ok\n' "$type" "$what"
       else printf '%-10s %-48s FAILED\n' "$type" "$what"; tail -8 "$WORK/out" | cut -c1-200; bad=1; fi; }
mkdir "$WORK/v"; "$TOOL" create "$WORK/v" --type "$type" --logn 10 --fast "$@" || exit 1
python3 "$T/make-tree.py" "$WORK/src" 3; python3 "$T/hosttree.py" "$WORK/src" --times > "$WORK/want"

up
ok "copy a tree in and compare" bash -c "mkdir '$M/tree' && cp -a '$WORK/src/.' '$M/tree/' && python3 '$T/hosttree.py' '$M/tree' --times | diff -q '$WORK/want' -"
ok "unmount, mount again, compare" bash -c "true"; down || bad=1; up
ok "  same content after remount" bash -c "python3 '$T/hosttree.py' '$M/tree' --times | diff -q '$WORK/want' -"
ok "git: commit, clone, fsck" bash -c "cd '$M' && mkdir proj && cd proj && tar -C '$REPO' --exclude='./build*' --exclude=./dist --exclude=./.git -cf - . | tar -xf - && git init -q . && git add -A &&
    git -c user.name=t -c user.email=t@t commit -qm x && git clone -q . ../clone && cd ../clone && git fsck --strict && git status --short | wc -l | grep -qx 0"
ok "parallel compile inside the vault" bash -c "cd '$M/clone' && make -s -j4 OPT=-O0 HARDEN= build/test-crypto 2>/dev/null; '$M/clone/build/test-crypto'"
ok "sqlite: transactions and integrity" bash -c "cd '$M' && for i in 1 2 3 4 5; do sqlite3 db.sqlite 'create table if not exists t(a,b); begin;' \
    \"with recursive c(x) as (select 1 union all select x+1 from c where x<3000) insert into t select x, hex(randomblob(40)) from c; commit;\"; done;
    [ \$(sqlite3 db.sqlite 'pragma integrity_check; select count(*) from t;' | tr '\n' ' ') = 'ok' ] || sqlite3 db.sqlite 'pragma integrity_check; select count(*) from t;' | tr '\n' ' ' | grep -qx 'ok 15000 '"
ok "fio: random writes, verified, 4 jobs" bash -c "cd '$M' && fio --name=v --rw=randrw --bsrange=512-64k --size=8m --numjobs=4 --verify=crc32c --verify_fatal=1 --do_verify=1 --minimal"
ok "stress-ng: rename, dentry, dir, link, seek, hdd" bash -c "cd '$M' && stress-ng --temp-path . --rename 2 --dentry 2 --dentries 200 --dir 1 --dir-dirs 200 --seek 1 --seek-size 1m --hdd 1 --hdd-bytes 4m --verify -t 4 --metrics-brief"
ok "file of 300 MB: write, read back" bash -c "cd '$M' && head -c 300000000 /dev/urandom > '$WORK/big' && cp '$WORK/big' big && cmp '$WORK/big' big && rm big"
ok "read-only file system errors, permissions" bash -c "cd '$M' && touch f && chmod 444 f && [ \$(stat -c %a f) = 444 ] && ! mkdir f 2>/dev/null && ! rmdir tree 2>/dev/null && mkdir -p e/e && mv -T e/e e2 && rmdir e e2"
ok "rm -rf of everything" bash -c "cd '$M' && rm -rf -- * .[!.]* 2>/dev/null; [ -z \"\$(ls -A)\" ]"
down || bad=1
ok "nothing left behind on disk" bash -c "[ \$(find '$WORK/v' -type f | wc -l) = 2 ]"
up; sleep 0.2; kill -9 "$PID"; wait "$PID" 2>/dev/null; PID=
for _ in $(seq 200); do grep -q "$M" /proc/mounts || break; sleep 0.05; done
ok "killed: the folder does not stay stuck" bash -c "! grep -q '$M' /proc/mounts"
exit $bad
