#!/usr/bin/env python3
"""Fills a directory with files whose sizes and names sit on the awkward edges."""
import os, random, sys

root, seed = os.fsencode(sys.argv[1]), int(sys.argv[2]) if len(sys.argv) > 2 else 1
longest = int(sys.argv[3]) if len(sys.argv) > 3 else 255
rnd = random.Random(seed)
os.makedirs(root, exist_ok=True)

def put(name, data, mode=0o644):
    p = root + b"/" + name
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, "wb") as f:
        f.write(data)
    os.chmod(p, mode)
    t = rnd.randrange(1, 2_000_000_000)
    os.utime(p, (t, t))

for n in (0, 1, 15, 16, 17, 4095, 4096, 4097, 8191, 8192, 8193, 16270, 16271, 16272, 16289, 16290, 16291, 16298,
          32561, 32580, 65536, 131071, 131072, 131073, 262144, 1000007):
    put(b"sizes/%d.bin" % n, rnd.randbytes(n))
for n in (1, 15, 16, 17, 100, 175, 176, 191, 192, 254, 255):
    if n <= longest:
        put(b"names/" + b"n" * n, b"length %d" % n)
        os.makedirs(root + b"/longdirs/" + b"d" * n)
        put(b"longdirs/" + b"d" * n + b"/inside", b"x" * n)
for s in ("with space", "ünïcödé", "日本語.txt", "emoji 🐧🔐", "-dash", "'quotes\"", "new\nline", "tab\t", "semi;colon&", "*glob?[x]"):
    put(b"odd/" + s.encode(), s.encode())
put(b"odd/bytes-\xff\xfe\x80", b"not utf-8")
put(b"gocryptfs.diriv.txt", b"looks reserved, is not")
put(b"modes/private", b"x", 0o600)
put(b"modes/script", b"#!/bin/sh\n", 0o755)
put(b"modes/readonly", b"x", 0o444)
os.makedirs(root + b"/deep/" + b"/".join(b"level%d" % i for i in range(12)))
os.makedirs(root + b"/empty dir")
for name, target in ((b"short", b"a"), (b"relative", b"../sizes/17.bin"), (b"absolute", b"/etc/hostname"),
                     (b"long", b"t/" * 600), (b"dangling", b"nowhere at all")):
    os.makedirs(root + b"/links", exist_ok=True)
    os.symlink(target, root + b"/links/" + name)
with open(root + b"/sparse.bin", "wb") as f:       # holes at the start, middle and end
    f.seek(50_000); f.write(b"middle"); f.seek(300_000); f.write(b"late"); f.truncate(500_000)
for i in range(120):
    put(b"many/file-%03d.txt" % i, rnd.randbytes(rnd.randrange(0, 9000)))
