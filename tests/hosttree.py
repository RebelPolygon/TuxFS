#!/usr/bin/env python3
"""Prints a directory the way "vaulttool tree" prints a vault."""
import hashlib, os, stat, sys

root = os.fsencode(sys.argv[1].rstrip("/"))
times = "--times" in sys.argv
out = sys.stdout.buffer

def walk(rel):
    for name in sorted(os.listdir(root + rel or b"/")):
        p = rel + b"/" + name
        st = os.lstat(root + p)
        mode, size, extra = st.st_mode & 0o7777, 0, b"-"
        kind = b"d"
        if stat.S_ISLNK(st.st_mode):
            kind, mode, extra = b"l", 0o777, os.readlink(root + p)
        elif stat.S_ISREG(st.st_mode):
            kind, size = b"f", st.st_size
            h = hashlib.sha256()
            with open(root + p, "rb") as f:
                while chunk := f.read(1 << 20):
                    h.update(chunk)
            extra = h.hexdigest().encode()
        out.write(b"%s %04o %d %d %s %s\n" % (kind, mode, size, int(st.st_mtime) if times else 0, extra, p))
        if kind == b"d":
            walk(p)

walk(b"")
