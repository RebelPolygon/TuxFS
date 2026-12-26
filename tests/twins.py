#!/usr/bin/env python3
"""Two TuxFS at the same time, as the GTK and the Qt version are: one list of vaults, one set of
settings, and a vault is open in only one of them. Usage: twins.py BUILD-FOLDER"""
import os, shutil, subprocess, sys, tempfile, time

build = os.path.abspath(sys.argv[1])
home = tempfile.mkdtemp(prefix="twins-")
env = os.environ | {"HOME": home, "XDG_RUNTIME_DIR": home + "/run", "PASS": "test"}
for name in ("XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_STATE_HOME", "TUXFS_HOME", "ANSWER"):
    env.pop(name, None)
os.makedirs(home + "/run"); os.chmod(home + "/run", 0o700)
bad = 0


class Twin:
    def __init__(self, name):
        self.p = subprocess.Popen([build + "/twintool", name], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, env=env)
        self.answer()

    def answer(self):
        lines = []
        for line in iter(self.p.stdout.readline, ""):
            if line == ".\n":
                return lines
            lines.append(line.rstrip("\n"))
        raise SystemExit("twintool has ended")

    def do(self, *words):
        self.p.stdin.write(" ".join(map(str, words)) + "\n"); self.p.stdin.flush()
        return self.answer()

    def has(self, want, *words, check=lambda got: got):     # soon
        end = time.time() + 10
        while (got := check(self.do(*words))) != want and time.time() < end:
            time.sleep(0.05)
        return got

    def stop(self, kill=False):
        if kill:
            self.p.kill()
        self.p.stdin.close(); self.p.wait()


def check(what, got, want):
    global bad
    print("%-72s %s" % (what, "ok" if got == want else "FAILED\n    got: %.300r" % (got,)))
    bad |= got != want


def fresh(*words):                      # what one says that starts now
    t = Twin("Three"); got = t.do(*words); t.stop()
    return got


for name in ("A", "B", "C", "D", "E"):
    os.makedirs(f"{home}/{name}")
    subprocess.run([build + "/vaulttool", "create", f"{home}/{name}", "--type", "gocryptfs", "--logn", "10", "--fast"], check=True, env=env)
os.makedirs(home + "/.config/tuxfs")
with open(home + "/.config/tuxfs/settings.ini", "w") as f:      # of a version that asked after each import
    f.write("[tuxfs]\noffer_wipe=true\nvolume=70\nsomething_new=5\n")
one, two = Twin("One"), Twin("Two")

print("== the list")
for name in "ABC":
    one.do("add", f"{home}/{name}")
check("what one adds, the other one has", two.has(["A", "B", "C"], "list"), ["A", "B", "C"])
two.do("rename", "B", "Better")
check("a new name", one.has(["A", "Better", "C"], "list"), ["A", "Better", "C"])
two.do("move", 2, 0)
check("another order is kept", fresh("list"), ["C", "A", "Better"])
one.do("rename", "A", "Alpha")
check("  also if the other one writes after that", fresh("list"), ["C", "Alpha", "Better"])
two.has(["C", "Alpha", "Better"], "list")
one.p.stdin.write(f"add {home}/D\n"); two.p.stdin.write(f"add {home}/E\n")
one.p.stdin.flush(); two.p.stdin.flush(); one.answer(); two.answer()
check("both add one at the same moment", sorted(fresh("list")), ["Alpha", "Better", "C", "D", "E"])
check("  and each has both", [t.has(True, "list", check=lambda got: len(got) == 5) for t in (one, two)], [True] * 2)
one.do("remove", "D")
check("one that is removed", two.has(True, "list", check=lambda got: "D" not in got), True)

print("== open vaults")
check("open in one of them", one.do("unlock", "C"), ["done"])
got = two.do("unlock", "C")
check("  not in the other", (two.do("state", "C"), got[-1:] != ["done"]), (["locked"], True)); print("   ", got[-1:])
two.do("remove", "C"); time.sleep(0.5)
check("  removed there: it stays where it is open", (one.do("state", "C"), "C" in one.do("list")), (["open"], True))
check("locked there", one.do("lock", "C"), ["done"])
check("  another one: open here", two.do("unlock", "E"), ["done"])
two.stop(kill=True)
check("  the program is killed: nothing stays closed", one.do("unlock", "E"), ["done"])
one.do("lock", "E")

print("== settings")
two = Twin("Two")
check("the old question about the originals does not come back", two.do("get", "ask_to_wipe"), ["0"])
one.do("set", "allow_export", 0)
check("a rule applies in the other one at once", two.has(["0"], "get", "allow_export"), ["0"])
one.do("set", "sort_key", 2); two.do("set", "volume", 30); one.do("set", "idle_minutes", 5)
check("each only writes what it changed", [fresh("get", k) for k in ("sort_key", "volume", "idle_minutes", "allow_export")], [["2"], ["30"], ["5"], ["0"]])
with open(home + "/.config/tuxfs/settings.ini") as f:
    check("  and keeps what it does not know", "something_new=5" in f.read(), True)
one.stop(); two.stop()
shutil.rmtree(home)
sys.exit(bad)
