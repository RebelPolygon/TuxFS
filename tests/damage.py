#!/usr/bin/env python3
"""Damages the files of a folder like failing hardware would, or lists it exactly.

damage.py list DIR                  every file with time, mode and hash
damage.py flip DIR SEED FILES       one bit in each of so many files
damage.py mid  DIR SEED FILES       the same, but not at the end of the file
damage.py zero DIR SEED PERCENT     one stretch of the largest file
damage.py lose DIR SEED PERCENT     files with so much of the data in total
damage.py cut  DIR SEED FILES       shortens files by up to 100 kB, but keeps their time
damage.py grow DIR SEED FILES       appends garbage, but keeps their time
"""
import hashlib, os, random, sys

how, top = sys.argv[1:3]
files = []
for d, _, names in os.walk(top):
    for n in names:
        files.append(os.path.join(d, n))
files.sort()

if how == "list":
    for f in files:
        st = os.lstat(f)
        data = os.readlink(f).encode() if os.path.islink(f) else open(f, "rb").read()
        # the modes of links and their times cannot be brought back everywhere
        when = "link" if os.path.islink(f) else f"{st.st_mtime_ns} {st.st_mode:o}"
        print(os.path.relpath(f, top), when, hashlib.sha1(data).hexdigest())
    sys.exit()

rnd, amount = random.Random(int(sys.argv[3])), float(sys.argv[4])
plain = [f for f in files if not os.path.islink(f) and os.path.getsize(f)]
total = sum(map(os.path.getsize, plain))

def change(path, func):
    st = os.lstat(path)
    os.chmod(path, 0o600)
    with open(path, "r+b") as f:
        func(f, st.st_size)
    os.chmod(path, st.st_mode & 0o7777)
    os.utime(path, ns=(st.st_atime_ns, st.st_mtime_ns))

def flip(f, size):
    at = rnd.randrange(size if how == "flip" else size * 8 // 10)
    f.seek(at); b = f.read(1)[0]
    f.seek(at); f.write(bytes([b ^ 1 << rnd.randrange(8)]))

done = 0
if how in ("flip", "mid", "cut", "grow"):
    for p in rnd.sample(plain, min(int(amount), len(plain))):
        change(p, {"flip": flip, "mid": flip, "cut": lambda f, n: f.truncate(n - 1 - rnd.randrange(min(n, 100_000))),
                   "grow": lambda f, n: (f.seek(n), f.write(b"garbage" * rnd.randrange(1, 2000)))}[how])
        done += 1
elif how == "zero":
    p = max(plain, key=os.path.getsize)
    n = int(total * amount / 100)
    def zero(f, size):
        at = rnd.randrange(max(1, size - n))
        f.seek(at); f.write(bytes(min(n, size - at)))
    change(p, zero)
    done = 1
elif how == "lose":
    left = total * amount / 100
    rnd.shuffle(plain)
    if amount >= 40:        # only the largest one makes it that much
        plain.sort(key=os.path.getsize, reverse=True)
        left = total
        plain = plain[:1] + plain[1::2]
    for p in plain:
        if os.path.getsize(p) <= left:
            left -= os.path.getsize(p)
            os.unlink(p)
            done += 1
print(done)
