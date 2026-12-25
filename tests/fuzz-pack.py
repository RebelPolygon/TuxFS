#!/usr/bin/env python3
"""Damages a vault file in many ways and opens it. Nothing may crash or hang, and as long
as the damage is small enough, all has to be as before. fuzz-pack.py VAULTTOOL SEED ROUNDS"""
import os, random, shutil, subprocess, sys, tempfile

tool, seed, rounds = os.path.abspath(sys.argv[1]), int(sys.argv[2]), int(sys.argv[3])
r = random.Random(seed)
work = tempfile.mkdtemp(); os.chdir(work)
env = dict(os.environ, ASAN_OPTIONS="detect_leaks=0")

def run(*args):
    p = subprocess.run([tool, *args], capture_output=True, timeout=60, env=env)
    if p.returncode < 0 or b"AddressSanitizer" in p.stderr or b"runtime error" in p.stderr:
        sys.exit(f"{args}: {p.returncode}\n{p.stderr.decode(errors='replace')[:3000]}")
    return p

def contents(top):
    out = {}
    for d, _, names in os.walk(top):
        for n in names:
            with open(os.path.join(d, n), "rb") as f:
                out[os.path.relpath(os.path.join(d, n), top)] = f.read()
    return out

os.mkdir("v")
run("create", "v", "--type", r.choice(["gocryptfs", "cryfs"]), "--fast", "--logn", "10", "--state", "s")
for i in range(12):
    with open("f", "wb") as f:
        f.write(r.randbytes(int(r.paretovariate(0.7) * 900) % 300_000))
    os.makedirs(f"src/d{i % 3}", exist_ok=True); shutil.move("f", f"src/d{i % 3}/file{i}")
run("import", "v", "src", "--state", "s"); run("pack", "v", "good.tuxvault", "10")
want, good = contents("v"), open("good.tuxvault", "rb").read()
plain = open("good.tuxvault", "rb").read(); run("pack", "v", "plain.tuxvault"); plain = os.path.getsize("plain.tuxvault")
whole = 0
for i in range(rounds):
    b = bytearray(good); how = r.randrange(7); small = True
    if how == 0:                                    # the end is missing, but not of the vault
        del b[r.randrange(plain, len(b)):]
    elif how == 1:                                  # or of the vault as well
        del b[r.randrange(len(b)):]; small = False
    elif how == 2:                                  # single bytes, not in both heads
        for _ in range(r.randrange(1, 2 + plain // 4096 // 30)):
            b[r.randrange(plain)] ^= 1 << r.randrange(8)
    elif how == 3:                                  # zeros at the very end
        n = r.randrange(1, 9000); b[-n:] = bytes(n)
        small = n < 4096
    elif how == 4:                                  # a stretch of the vault
        n = max(1, plain // 40); at = r.randrange(plain - n); b[at:at + n] = r.randbytes(n)
    elif how == 5:                                  # anything
        for _ in range(r.randrange(1, 12)):
            at = r.randrange(len(b)); n = r.randrange(1, 5000); b[at:at + n] = r.randbytes(len(b[at:at + n]))
        small = False
    else:                                           # something appended
        b += r.randbytes(r.randrange(1, 9000))
    with open("x.tuxvault", "wb") as f:
        f.write(b)
    shutil.rmtree("out", ignore_errors=True)
    p = run("unpack", "x.tuxvault", "out")
    if small:
        if contents("out") != want:
            sys.exit(f"seed {seed}, round {i}, kind {how}: not as before\n{(p.stdout + p.stderr).decode(errors='replace')[:800]}")
        whole += 1
    if small and how != 3:
        q = run("repair-file", "x.tuxvault")
        # If all of the repair data was cut off, there is nothing left to work with.
        if how == 0 and b"There is no repair data" in q.stderr:
            continue
        if b" 0 damaged" not in q.stdout or b" 0 bad" not in q.stdout:
            sys.exit(f"seed {seed}, round {i}, kind {how}: the file is not sound again: {q.stdout.decode()}{q.stderr.decode()}")
shutil.rmtree(work)
print(f"{rounds} damaged vault files, {whole} of them made whole".ljust(64), "ok")
