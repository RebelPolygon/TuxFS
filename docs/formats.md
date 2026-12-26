# File formats

TuxFS has two formats of its own, for vaults in one file and for repair data. Both are optional, and both only wrap
what is encrypted already: neither contains keys, names or contents in the clear. This is what other programs need to
know to read them. If you only want your files, [the guide](guide.md#getting-your-files-out-without-tuxfs) has the few
commands it takes. Besides, there is [a checksum](#the-checksum-in-jpeg-xl-files) in some pictures inside of a vault.

The formats of the vaults themselves are those of
[gocryptfs](https://nuetzlich.net/gocryptfs/forward_mode_crypto/) (version 2) and
[CryFS](https://www.cryfs.org/howitworks) (0.10 and 0.11). TuxFS adds nothing to them.

## A vault in one file: `.tuxvault`

It is a POSIX tar archive (ustar, with pax extended headers) of the vault's folder, encrypted as it is.

- Everything is below one folder that has the name of the vault.
- `gocryptfs.conf` or `cryfs.config` comes first, right after that folder, so a password can be checked without
  reading the rest.
- Files, folders, symbolic links and hard links are stored with their modes and times. Owners are left out: user and
  group are 0, without names.
- pax headers are used for paths longer than 100 bytes, files larger than 8 GiB, times with fractions of a second, and
  the `user.*` attributes that gocryptfs makes (as `SCHILY.xattr.user.*`).
- Two empty records end the archive, as usual.
- If there is repair data, zeros fill up the file to the next multiple of 4096 bytes, and the repair data follows.
  `tar` does not look beyond the two empty records, so `tar xf NAME.tuxvault` gets the vault out in any case.

Programs that only read such a file can ignore the repair data. A program that changes the archive has to drop or renew
it.

## Repair data

Repair data brings back damaged parts of files, with a Reed-Solomon code. It is made from the encrypted files and does
not know or care what is in them. There are two ways to store it:

| | Where | What it protects |
|---|---|---|
| for a folder | `NAME.repair` next to the vault `NAME`, with one or more files `*.rep`, each of which is one volume | all files and symbolic links in the vault |
| for one file | at its end, one or more volumes and a last page | everything before it |

### Volumes

All numbers are unsigned and little endian unless something else is said. Everything is made of *blocks* and *pages* of
4096 bytes.

A volume protects a number of *parts*: whole files, or stretches of large ones. TuxFS puts up to 256 MiB into one
volume. Each part is cut into blocks, the last one filled up with zeros, and all blocks of all parts are numbered from
0 in the order of the parts. An empty file has no block. For a symbolic link, its target is what counts as its
contents.

Blocks are spread over *groups*: block `b` is in group `b % groups` and is number `c = b / groups` there, so
neighbours are in different groups. Every group gets `rows` repair blocks.

A volume has these parts, one after the other:

| | Pages |
|---|---|
| head | 1 |
| index | `index_pages` |
| repair blocks | `groups * rows` |
| index, once more | `index_pages` |
| head, once more | 1 |

Repair block `r` of group `g` is page `r * groups + g` of the third part.

**Checksums.** The last 8 bytes of a head or index page are its checksum: XXH64 (seed 0) of the 4088 bytes before,
plus `n * 0x9E3779B97F4A7C15` modulo 2^64, where `n` is 0 for a head and `i + 1` for page `i` of the index. As there
are two copies, each page can be taken from the one that is still good.

**Head:**

| Offset | Bytes | |
|---|---|---|
| 0 | 8 | `TuxFSrep` |
| 8 | 4 | version: 1 or 2 |
| 12 | 4 | `percent`: how much repair data was asked for |
| 16 | 8 | number of blocks |
| 24 | 4 | `groups` |
| 28 | 4 | `rows` |
| 32 | 4 | number of parts |
| 36 | 4 | `index_pages` |
| 40 | 8 | length of the index in bytes |
| 48 | 8 | when it was made (seconds since 1970) |

The rest is zero up to the checksum.

**Index.** Each of its pages holds 4088 bytes of it. First come the parts:

| Bytes | |
|---|---|
| 2 | length of the path |
| | path of the file, relative to the vault, with `/` between names; empty for one file |
| 8 | size of the whole file |
| 8 | time of its last change in nanoseconds since 1970, signed; -1 if it could not be read completely, so nothing can be said about damage |
| 8 | only in version 2: its `ctime` in the same way, 0 if it is not known |
| 4 | mode, as in `st_mode` |
| 8 | where in the file this part begins, a multiple of 4096 |
| 8 | length of the part |

Then follows the XXH64 (seed 0) of every block, and of every repair block, 8 bytes each.

**Reed-Solomon.** Bytes are elements of GF(2^8) with the polynomial `0x11d`; adding is XOR. With `d[c]` for block number
`c` of a group and `p[r]` for repair block `r`, byte by byte:

```
p[r] = sum over all c of  d[c] / ((255 - r) XOR c)
```

This is a Cauchy matrix, so any `rows` blocks of a group can be calculated from the others. A group has at most 255
blocks altogether. Checksums tell which ones are damaged.

TuxFS chooses `groups = ceil(blocks / floor(25500 / (100 + percent)))`, at least 1, and
`rows = ceil(k * percent / 100)`, where `k` is the size of the largest group, at least 2. A program that reads repair
data only has to go by the numbers in the head.

### One file with repair data

The volumes begin at the next multiple of 4096 after the end of what they protect. The last page of the file is:

| Offset | Bytes | |
|---|---|---|
| 0 | 8 | `TuxFSend` |
| 8 | 8 | length of what is protected |
| 16 | 4 | number of volumes |
| 20 | 8 each | where in the file each volume begins |

It ends with a checksum like that of a head. If this page is missing or damaged, the volumes can still be found by
looking for pages that begin with `TuxFSrep` and have a good checksum.

### What counts as damage

A block is only damaged if its checksum is wrong *and* nobody has changed the file on purpose: its size and time still
have to be those in the index. If the time is the same, but the `ctime` is newer, something has written to the file and
put its time back. That can be damage or a program that does so, therefore TuxFS asks before it undoes such a change.

## The checksum in JPEG XL files

A JPEG file that TuxFS packs as JPEG XL is an ordinary JPEG XL file, with all that `djxl` needs to make the JPEG file
again. TuxFS adds one box at its end, which other programs skip:

| Offset | Size | Meaning |
|---|---|---|
| 0 | 4 | length of the box, 56, big endian |
| 4 | 4 | `uuid` |
| 8 | 16 | `e1206a1d-87ee-4cda-8467-270270aa22b7` |
| 24 | 32 | SHA-256 of the JPEG file |

With it, everybody can check whether they really got the old file back.
