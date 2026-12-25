#!/usr/bin/env python3
"""Open files in a mounted vault, while names change: also from outside of the mount.
Usage: mounted.py TOOL TYPE FOLDER, where a new folder is made in FOLDER."""
import ctypes, os, resource, signal, subprocess, sys, tempfile, time

tool, kind = sys.argv[1:3]
work = tempfile.mkdtemp(prefix="mounted-", dir=os.path.abspath(sys.argv[3]))
folder, m = work + "/vault", work + "/m/"
os.makedirs(folder); os.makedirs(m)
subprocess.run([tool, "create", folder, "--type", kind, "--logn", "10", "--fast"], check=True)


def mount():
    p = subprocess.Popen([tool, "mount", folder, work + "/m", "--state", work + "/state"], stdin=subprocess.PIPE,
                         stdout=subprocess.PIPE, text=True, env=os.environ | {"COMMANDS": "1"})
    assert p.stdout.readline() == "ready\n"
    return p


p, bad = mount(), 0


def app(*a):                    # what TuxFS's own window does
    p.stdin.write(" ".join(a) + "\n"); p.stdin.flush()
    assert p.stdout.readline() == "done\n", a


def check(what, got, want):
    global bad
    print("%-10s %-60s %s" % (kind, what, "ok" if got == want else "FAILED\n    got: %.300r" % (got,)))
    bad |= got != want


def attempt(f):
    try:
        return f()
    except OSError as e:
        return e.strerror


def size(f): return attempt(lambda: os.fstat(f.fileno()).st_size)
def data(name): return attempt(lambda: open(m + name, "rb").read())


os.mkdir(m + "d")
film = open(m + "d/film", "w+b"); film.write(b"0123456789" * 1000); film.flush()
app("mv", "/d", "/e"); time.sleep(1.1)
check("a folder is renamed: a file open in it goes on", (size(film), film.seek(0), len(film.read())), (10000, 0, 10000))
check("  and is found under its new path", len(data("e/film")), 10000)

log = open(m + "log", "a+b", buffering=0); log.write(b"line 1\n" * 100)
app("mv", "/log", "/old"); app("store", "/log", "short")
check("a log is renamed, a new one stored: the old one's size", size(log), 700)
log.write(b"line 2\n"); time.sleep(1.1); log.write(b"line 3\n")
check("  what is appended lands at its end", data("old"), b"line 1\n" * 100 + b"line 2\nline 3\n")
check("  and the new one is untouched", data("log"), b"short")

gone = open(m + "gone", "w+b", buffering=0); gone.write(b"h" * 50); app("rm", "/gone"); time.sleep(1.1)
check("a file is deleted, but still open", (size(gone), gone.seek(0), gone.read(5),
                                             attempt(lambda: os.ftruncate(gone.fileno(), 10)), size(gone)), (50, 0, b"hhhhh", None, 10))
app("store", "/gone", "another")
check("  another one takes its name", (data("gone"), size(gone)), (b"another", 10))
for f in film, log, gone:
    f.close()

if kind == "gocryptfs":
    open(m + "a", "w").write("0\n"); os.link(m + "a", m + "b")
    for i in range(1, 9):
        open(m + "ab"[i % 2], "a").write("%d\n" % i)
    check("hard links: writing through both names by turns", (data("a"), data("b")), (b"0\n1\n2\n3\n4\n5\n6\n7\n8\n",) * 2)
    os.unlink(m + "a")
    check("  one goes, the other one stays", (data("b")[:4], os.stat(m + "b").st_nlink), (b"0\n1\n", 1))
    long = "x" * 200
    open(m + long, "w").write("long"); os.link(m + long, m + long + "2"); os.rename(m + long, m + long + "2")
    check("  renaming one long name to the other", sorted(len(n) for n in os.listdir(m) if n[0] == "x"), [200, 201])
    libc = ctypes.CDLL(None, use_errno=True)
    for n in "one", "two":
        open(m + n, "w").write(n)
    r = libc.renameat2(-100, (m + "one").encode(), -100, (m + "two").encode(), 2)
    check("two names are exchanged", (r, data("one"), data("two")), (0, b"two", b"one"))

soft, hard = resource.getrlimit(resource.RLIMIT_NOFILE)
many = 2500
if hard >= many + 100:
    resource.setrlimit(resource.RLIMIT_NOFILE, (many + 100, hard)); os.mkdir(m + "many")
    fs = attempt(lambda: [open(m + "many/%d" % i, "w") for i in range(many)])
    check("%d files open at once" % many, (fs if isinstance(fs, str) else len(fs), len(os.listdir(m + "many"))), (many, many))
    if not isinstance(fs, str):
        for f in fs:
            f.close()

keep = open(m + "keep", "w+b", buffering=0); keep.write(b"x")
subprocess.run(["fusermount3", "-u", "-z", work + "/m"], check=True)     # by somebody else, and a file is open
p.send_signal(signal.SIGTERM)
try:
    p.wait(15)
except subprocess.TimeoutExpired:
    p.kill()
check("detached by somebody else, with a file open: locks", p.returncode, 0)
attempt(keep.close)             # its folder is gone
p = mount()
check("  and mounts again", data("log"), b"short")
p.send_signal(signal.SIGTERM); p.wait()
sys.exit(bad)
