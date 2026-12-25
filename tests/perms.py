#!/usr/bin/env python3
"""Does the same things with all kinds of permissions and prints what happens.
Run as a normal user (root may do anything) in a plain folder and in a mounted vault;
the output has to be the same. Usage: perms.py DIR [--no-links]"""
import errno, os, stat, sys

top = sys.argv[1]
os.umask(0)

def show(what, func):
    try:
        r = func()
        print(what, "ok" if r is None else r)
    except OSError as e:
        print(what, errno.errorcode[e.errno])

def make(name, mode, *inside):
    d = os.path.join(top, name)
    os.mkdir(d)
    for i in inside:
        with open(os.path.join(d, i), "w") as f:
            f.write(i)
    os.chmod(d, mode)
    return d

def mode_of(p):
    return oct(stat.S_IMODE(os.lstat(p).st_mode))

def free(d):
    if os.path.lexists(d) and not os.path.islink(d):
        os.chmod(d, 0o700)

long = "a long name " * 18
for m in (0o755, 0o700, 0o555, 0o500, 0o300, 0o100, 0o400, 0o200, 0o000, 0o1777, 0o2755):
    t = f"{m:04o}"
    d = make("empty" + t, m); show(t + " mode after mkdir and chmod", lambda: mode_of(d))
    show(t + " remove the empty folder", lambda: os.rmdir(d)); show(t + "   gone", lambda: os.path.exists(d)); free(d)
    d = make("full" + t, m, "one", long)
    if m & 0o100 or not m & 0o400:      # names alone, without anything else, are of no use
        show(t + " list", lambda: sorted(os.listdir(d)))
    show(t + " stat inside", lambda: os.stat(d + "/one").st_size)
    show(t + " create inside", lambda: open(d + "/new", "w").close())
    show(t + " create a long name", lambda: open(d + "/new " + long, "w").close())
    show(t + " folder inside", lambda: os.mkdir(d + "/sub"))
    show(t + " link inside", lambda: os.symlink("one", d + "/link"))
    show(t + " write", lambda: open(d + "/one", "a").close())
    show(t + " rename inside", lambda: os.rename(d + "/one", d + "/uno"))
    show(t + " delete inside", lambda: os.unlink(d + "/uno"))
    show(t + " remove while not empty", lambda: os.rmdir(d))
    show(t + " rename the folder", lambda: os.rename(d, d + "x"))
    d = d + "x" if os.path.lexists(d + "x") else d
    os.path.isdir(top + "/other") or os.mkdir(top + "/other")
    show(t + " move the folder", lambda: os.rename(d, top + "/other/" + t))
    d = top + "/other/" + t if os.path.lexists(top + "/other/" + t) else d
    show(t + " mode at the end", lambda: mode_of(d)); free(d)
    a, b = make("over-a" + t, m), make("over-b" + t, m)
    show(t + " rename over an empty folder", lambda: os.rename(a, b)); free(a); free(b)
    d = os.path.join(top, "direct" + t)
    show(t + " mkdir with this mode", lambda: os.mkdir(d, m)); show(t + "   gives", lambda: mode_of(d)); free(d)

for m in (0o644, 0o600, 0o444, 0o400, 0o200, 0o000, 0o755, 0o4755):
    t = f"{m:04o}"; p = os.path.join(top, "file" + t)
    def write(p=p, m=m):
        fd = os.open(p, os.O_CREAT | os.O_EXCL | os.O_WRONLY, m); os.write(fd, b"content"); os.close(fd)
    show(t + " create a file with this mode", write); show(t + "   gives", lambda: mode_of(p))
    show(t + " size", lambda: os.stat(p).st_size)
    show(t + " read", lambda: open(p, "rb").read()); show(t + " append", lambda: open(p, "ab").close())
    show(t + " open for both", lambda: os.close(os.open(p, os.O_RDWR)))
    show(t + " open to write only", lambda: os.close(os.open(p, os.O_WRONLY)))
    show(t + " truncate", lambda: os.truncate(p, 3)); show(t + "   size", lambda: os.stat(p).st_size)
    show(t + " set times", lambda: os.utime(p, (1e9, 1e9))); show(t + "   gives", lambda: int(os.stat(p).st_mtime))
    if "--no-links" not in sys.argv:    # CryFS has none
        show(t + " hard link", lambda: os.link(p, p + " link"))
    show(t + " rename", lambda: os.rename(p, p + "x"))
    show(t + " overwrite by rename", lambda: os.replace(p + "x", p + " link")); show(t + " delete", lambda: os.unlink(p + " link"))
    show(t + " give away", lambda: os.chown(top, 0, 0))
show("access r", lambda: os.access(top, os.R_OK))
for p in ("no/such/file", "x" * 256, "y" * 255):
    show(f"stat {p[:12]}", lambda: os.stat(os.path.join(top, p)))
show("name of 255 characters", lambda: open(os.path.join(top, "y" * 255), "w").close())
show("name of 256 characters", lambda: open(os.path.join(top, "y" * 256), "w").close())
