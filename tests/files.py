#!/usr/bin/env python3
"""Single files of a vault for other programs: these get to see them, and nothing else that is in
the vault. Usage: files.py TOOL TYPE FOLDER, where a new folder is made in FOLDER."""
import os, subprocess, sys, tempfile, time

tool, kind = sys.argv[1:3]
work = tempfile.mkdtemp(prefix="files-", dir=os.path.abspath(sys.argv[3]))
folder, m, src = work + "/vault", work + "/m/", work + "/src"
os.makedirs(folder); os.makedirs(m); os.makedirs(src + "/Trip/Deep")
subprocess.run([tool, "create", folder, "--type", kind, "--logn", "10", "--fast"], check=True)
film = os.urandom(300000)
for name, data in {"Trip/film.mp4": film, "Trip/film.srt": b"words", "Trip/secret.txt": b"secret", "Trip/Deep/x": b"x", "top.txt": b"top"}.items():
    with open(f"{src}/{name}", "wb") as f:
        f.write(data)
state = ["--state", work + "/state"]
subprocess.run([tool, "ops", folder, "import", "replace", "/", src + "/Trip", src + "/top.txt", *state], check=True, stdout=subprocess.DEVNULL)
bad = 0


def mount(files):
    p = subprocess.Popen([tool, "mount", folder, work + "/m", *state], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True,
                         env=os.environ | {"COMMANDS": "1"} | ({"FILES": files, "IN": "/Trip"} if files else {}))
    assert p.stdout.readline() == "ready\n"
    return p


def ask(*a):
    p.stdin.write(" ".join(a) + "\n"); p.stdin.flush()
    return p.stdout.readline().strip()


def use():
    return ask("use")


def check(what, got, want):
    global bad
    print("%-10s %-62s %s" % (kind, what, "ok" if got == want else "FAILED\n    got: %.300r" % (got,)))
    bad |= got != want


def attempt(f, *a):
    try:
        return f(*a)
    except OSError as e:
        return e.strerror


def read(name):
    with open(m + name, "rb") as f:
        return f.read()


def write(name, data):
    with open(m + name, "wb") as f:
        f.write(data)


def in_vault(path):
    return subprocess.run([tool, "cat", folder, path, *state], stdout=subprocess.PIPE).stdout


p = mount("film.mp4\nfilm.srt")
check("only these are in the folder", sorted(os.listdir(m)), ["film.mp4", "film.srt"])
check("nobody has used them yet", use(), "unused")
check("they can be read", (read("film.mp4") == film, read("film.srt")), (True, b"words"))
gone = "No such file or directory"
check("the others are not there: reading", [attempt(read, n) for n in ("secret.txt", "Deep/x", "top.txt")], [gone] * 3)
check("  looking", [attempt(os.stat, m + n) for n in ("secret.txt", "Deep")], [gone] * 2)
check("  deleting", [attempt(os.unlink, m + "secret.txt"), attempt(os.rmdir, m + "Deep")], [gone] * 2)
print("    a new file with the name of one that is hidden:", attempt(write, "secret.txt", b"lost"),
      "- renamed to it:", attempt(os.rename, m + "film.srt", m + "secret.txt"), "- a folder:", attempt(os.mkdir, m + "Deep"))
check("where they come from is told of these, not of the folder with all else", [ask("inner", n) for n in ("/film.mp4", "/secret.txt", "/")],
      ["/Trip/film.mp4", "nothing", "nothing"])
write("film.srt.new", b"other words"); os.rename(m + "film.srt.new", m + "film.srt")
check("saving as editors do it: a new file takes the place of the old one", (sorted(os.listdir(m)), read("film.srt")), (["film.mp4", "film.srt"], b"other words"))
write("notes.txt", b"new")
check("what programs add can be seen", (sorted(os.listdir(m)), read("notes.txt")), (["film.mp4", "film.srt", "notes.txt"], b"new"))
player = subprocess.Popen([sys.executable, "-c", f"import sys; f = open({m + 'film.mp4'!r}, 'rb'); f.read(10); print(); sys.stdout.flush(); sys.stdin.read()"],
                          stdin=subprocess.PIPE, stdout=subprocess.PIPE)
player.stdout.readline()
check("a program has one open", use(), "in use")
player.stdin.close(); player.wait()
end = time.time() + 5               # this script has used some as well, and goes on
while use() != "in use" and time.time() < end:
    time.sleep(0.05)
check("  it has ended, but this one has not", use(), "in use")
p.terminate(); p.wait()
check("in the vault: what was hidden is as it was", (in_vault("/Trip/secret.txt"), in_vault("/Trip/Deep/x")), (b"secret", b"x"))
check("  and what was written is there", (in_vault("/Trip/film.srt"), in_vault("/Trip/notes.txt")), (b"other words", b"new"))
p = mount("film.mp4")
code = f"open({m + 'film.mp4'!r}, 'rb').read(10)"
subprocess.run([sys.executable, "-c", code], check=True)
end = time.time() + 5
while use() != "done" and time.time() < end:
    time.sleep(0.05)
check("the only program that had it open has ended", use(), "done")
p.terminate(); p.wait()

# killed together with what cleans up after it, as when the whole session is
env = os.environ | {"HOME": work, "XDG_RUNTIME_DIR": work + "/run"}
for name in ("XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_STATE_HOME", "XDG_CACHE_HOME", "TUXFS_HOME"):
    env.pop(name, None)
os.makedirs(work + "/run"); os.makedirs(work + "/Vaults")
p = subprocess.Popen([tool, "mount", folder, work + "/Vaults/A", *state], stdout=subprocess.PIPE, text=True)
p.stdout.readline()
for pid in subprocess.run(["pgrep", "-P", str(p.pid)], stdout=subprocess.PIPE, text=True).stdout.split() + [str(p.pid)]:
    os.kill(int(pid), 9)
p.wait()
twin = subprocess.run([os.path.dirname(os.path.abspath(tool)) + "/twintool", "One"], input="place A\n", stdout=subprocess.PIPE, text=True, env=env)
check("a dead folder is no reason to take another one", twin.stdout.splitlines()[1:2], [work + "/Vaults/A"])
subprocess.run(["fusermount3", "-uz", work + "/Vaults/A"])
subprocess.run(["rm", "-r", work])
sys.exit(bad)
