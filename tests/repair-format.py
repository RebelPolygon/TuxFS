#!/usr/bin/env python3
# TuxFS - reads repair data by nothing but what docs/formats.md says, and repairs with it.
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# This is a second implementation on purpose: it shows that the description is complete, and
# that the program does what it says. Usage: repair-format.py VAULT_FOLDER_OR_FILE
import os
import random
import struct
import sys

PAGE = 4096
ALL = 2**64 - 1

# ---- XXH64 ----------------------------------------------------------------------------

P1, P2, P3, P4, P5 = (0x9E3779B185EBCA87, 0xC2B2AE3D27D4EB4F, 0x165667B19E3779F9,
                      0x85EBCA77C2B2AE63, 0x27D4EB2F165667C5)


def turn(x, n):
    return (x << n | x >> (64 - n)) & ALL


def mix(a, x):
    return turn((a + x * P2) & ALL, 31) * P1 & ALL


def xxh64(d):
    at = 0
    if len(d) >= 32:
        v = [(P1 + P2) & ALL, P2, 0, -P1 & ALL]
        while at + 32 <= len(d):
            v = [mix(a, x) for a, x in zip(v, struct.unpack_from("<4Q", d, at))]
            at += 32
        h = (turn(v[0], 1) + turn(v[1], 7) + turn(v[2], 12) + turn(v[3], 18)) & ALL
        for x in v:
            h = ((h ^ mix(0, x)) * P1 + P4) & ALL
    else:
        h = P5
    h = (h + len(d)) & ALL
    while at + 8 <= len(d):
        h = (turn(h ^ mix(0, struct.unpack_from("<Q", d, at)[0]), 27) * P1 + P4) & ALL
        at += 8
    if at + 4 <= len(d):
        h = (turn(h ^ struct.unpack_from("<I", d, at)[0] * P1 & ALL, 23) * P2 + P3) & ALL
        at += 4
    for b in d[at:]:
        h = turn(h ^ b * P5 & ALL, 11) * P1 & ALL
    h = (h ^ h >> 33) * P2 & ALL
    h = (h ^ h >> 29) * P3 & ALL
    return h ^ h >> 32


# ---- GF(2^8) with the polynomial 0x11d ------------------------------------------------------

EXP, LOG = [0] * 512, [0] * 256
value = 1
for i in range(255):
    EXP[i] = EXP[i + 255] = value
    LOG[value] = i
    value = value << 1 ^ (0x11d if value & 128 else 0)


def times(a, b):
    return EXP[LOG[a] + LOG[b]] if a and b else 0


def inverse(a):
    return EXP[255 - LOG[a]]


def coefficient(row, column):
    return inverse(255 - row ^ column)


def scaled(block, factor):
    return block.translate(bytes(times(factor, v) for v in range(256)))


def added(a, b):
    return (int.from_bytes(a, "big") ^ int.from_bytes(b, "big")).to_bytes(len(a), "big")


# ---- volumes --------------------------------------------------------------------------------

def is_good(page, number):
    want = (xxh64(page[:-8]) + number * 0x9E3779B97F4A7C15) & ALL
    return struct.unpack("<Q", page[-8:])[0] == want


class Volume:
    def __init__(self, f, base=0):
        def page(n):
            f.seek(base + n * PAGE)
            return f.read(PAGE)

        head = page(0)
        assert head[:8] == b"TuxFSrep" and is_good(head, 0), "head"
        (self.version, self.percent, self.blocks, self.groups, self.rows, parts, pages, length,
         self.made) = struct.unpack_from("<IIQIIIIQQ", head, 8)
        repair = self.groups * self.rows
        assert page(1 + 2 * pages + repair) == head, "second head"
        index = b""
        for i in range(pages):
            p = page(1 + i)
            assert is_good(p, i + 1), "index"
            assert p == page(1 + pages + repair + i), "second index"
            index += p[:-8]
        self.read_index(index[:length], parts, repair)
        self.repair = [page(1 + pages + i) for i in range(repair)]
        for i, p in enumerate(self.repair):
            assert xxh64(p) == self.sums[self.blocks + i], "repair block"

    def read_index(self, index, parts, repair):
        fields = "<QqqIQQ" if self.version == 2 else "<QqIQQ"
        self.parts, at = [], 0
        for _ in range(parts):
            n, = struct.unpack_from("<H", index, at)
            size, mtime, *_, mode, begin, length = struct.unpack_from(fields, index, at + 2 + n)
            self.parts.append((index[at + 2:at + 2 + n], size, mtime, mode, begin, length))
            at += 2 + n + struct.calcsize(fields)
        assert len(index) - at == 8 * (self.blocks + repair), "length of the index"
        self.sums = struct.unpack_from(f"<{self.blocks + repair}Q", index, at)

    # What is None in the list of blocks is calculated from the others.
    def restore(self, blocks):
        for g in range(self.groups):
            numbers = range(g, self.blocks, self.groups)
            lost = [c for c, b in enumerate(numbers) if blocks[b] is None]
            rows = random.sample(range(self.rows), len(lost))
            right = [self.repair[r * self.groups + g] for r in rows]
            for c, b in enumerate(numbers):
                if blocks[b] is not None:
                    right = [added(p, scaled(blocks[b], coefficient(r, c)))
                             for r, p in zip(rows, right)]
            for c, block in zip(lost, solve([[coefficient(r, c) for c in lost] for r in rows],
                                            right)):
                blocks[numbers[c]] = block


def solve(m, right):
    for i in range(len(m)):
        p = next(k for k in range(i, len(m)) if m[k][i])
        m[i], m[p], right[i], right[p] = m[p], m[i], right[p], right[i]
        f = inverse(m[i][i])
        m[i], right[i] = [times(f, v) for v in m[i]], scaled(right[i], f)
        for k in range(len(m)):
            f = m[k][i]
            if k != i and f:
                m[k] = [a ^ times(f, b) for a, b in zip(m[k], m[i])]
                right[k] = added(right[k], scaled(right[i], f))
    return right


# Compares the checksums, then loses as many blocks as possible and brings them back.
def check(volume, contents):
    blocks = []
    for part in volume.parts:
        data = contents(*part)
        assert len(data) == part[5], "length of a part"
        blocks += [data[i:i + PAGE].ljust(PAGE, b"\0") for i in range(0, len(data), PAGE)]
    assert len(blocks) == volume.blocks, "number of blocks"
    assert all(xxh64(b) == s for b, s in zip(blocks, volume.sums)), "checksums"
    hurt = list(blocks)
    for g in range(volume.groups):
        numbers = range(g, volume.blocks, volume.groups)
        for b in random.sample(numbers, min(volume.rows, len(numbers))):
            hurt[b] = None
    lost = hurt.count(None)
    volume.restore(hurt)
    assert hurt == blocks, "restored blocks"
    return lost


def folder(vault):
    def contents(path, size, mtime, mode, begin, length):
        path = os.path.join(os.fsencode(vault), path)
        if os.path.islink(path):
            return os.readlink(path)
        with open(path, "rb") as f:
            st = os.fstat(f.fileno())
            assert (st.st_size, st.st_mtime_ns, st.st_mode) == (size, mtime, mode), "file"
            f.seek(begin)
            return f.read(length)

    for name in os.listdir(vault + ".repair"):
        if name.endswith(".rep"):
            with open(os.path.join(vault + ".repair", name), "rb") as f:
                yield check(Volume(f), contents)


def one_file(path):
    with open(path, "rb") as f:
        f.seek(-PAGE, os.SEEK_END)
        last = f.read()
        assert last[:8] == b"TuxFSend" and is_good(last, 0), "last page"
        protected, n = struct.unpack_from("<QI", last, 8)

        def contents(name, size, mtime, mode, begin, length):
            assert name == b"" and size == protected, "part"
            f.seek(begin)
            return f.read(length)

        for base in struct.unpack_from(f"<{n}Q", last, 20):
            yield check(Volume(f, base), contents)


what = sys.argv[1].rstrip("/")
print("restored", sum(folder(what) if os.path.isdir(what) else one_file(what)))
