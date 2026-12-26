# Contributing

Help is welcome: reports of what does not work, tests on systems we do not have (real ARM64 and RISC-V devices above
all), translations, code, and a review of the cryptography.

## Reporting a problem

[Open an issue](../../issues/new/choose) with the version (`tuxfs --version`), your distribution and desktop, what you
did and what happened. Messages that TuxFS prints when it is started in a terminal help a lot. Never attach a vault that
contains private files, or passwords. For security problems see [SECURITY.md](SECURITY.md).

## Building

The [README](README.md#building) lists the packages that this takes, for several distributions. TuxFS itself does not
have to be installed for working on it:

```bash
make -j4
```

```bash
make -j4 qt
```

The first one makes `build/tuxfs`, the second one `build/tuxfs-qt`. Both run right from there.

## How the code is organised

| | |
|---|---|
| `src/core` | the formats, mounting (it speaks the FUSE protocol itself), file operations, repair data and vault files. C, uses only GLib/GIO and libcrypto, and no display |
| `src/app` | everything about vaults that both versions share: the list of vaults, unlocking, locking by itself, folders and searching, the player, PDF files, settings. C, no toolkit |
| `src/gtk` | the GTK version. C |
| `src/qt` | the Qt version. C++ |
| `tests` | a command line tool for all of `src/core`, and scripts that use it |
| `packaging` | .deb, Arch package, AppImage and portable folder |

Several TuxFS can run at the same time, so nothing in `src/app` may rely on being alone: settings and the list of vaults
are merged when they are written, and `claim.c` makes sure that only one of them has a vault open.

`src/app/front.h` lists the few functions that a front end has to provide. Whatever is not about drawing belongs into
`src/app`, so that both versions get it. [docs/formats.md](docs/formats.md) describes the formats of our own.

A few habits:

- C11 with GNU extensions, C++17 in `src/qt`, lines up to about 100 characters, no warnings.
- No further libraries to link with. Whatever is only nice to have (GStreamer, Poppler) is loaded when it is needed.
- Nothing blocks the window: work goes into a thread with `run_async()`.
- Nothing that is decrypted is written to the disk, and no names of files into titles of windows, which other programs
  can read.
- Comments are short and say why.
- Whoever changes how vaults are written adds a test that fails without the change.

## Testing

Run the tests as a normal user, not as root.

```bash
make -j4 check
```

| | Needs | |
|---|---|---|
| `make check` | | test vectors for every cipher, tampered and randomly changed vaults, killing the program while it writes, many threads at once, failing disks, repairing, vault files, copying, two TuxFS at the same time, and, if Python has Pillow and `libjxl` is there, converting pictures |
| `make check-interop` | `gocryptfs`, `cryfs` | vaults made here and read by the official programs, and the other way round |
| `make check-mount` | `fuse3`, `git`, `sqlite3`, `fio`, `stress-ng` | a mounted vault under load, permissions as in a plain folder, single files for other programs |
| `sudo make check-power` | root | cuts the power on disk images and fills disks |
| `make asan`, `make tsan` | | builds that find memory errors and data races |

## Packages

| | |
|---|---|
| `packaging/build-deb.sh` | .deb packages of both versions |
| `packaging/arch/PKGBUILD` | Arch packages of both versions, with `makepkg -s` in that folder |
| `packaging/build-bundle.sh` | AppImage and portable folder |

*Run workflow* for "Packages" on the Actions page makes a draft of a release with all of them, see
`.github/workflows/release.yml`. The version comes from the `Makefile`, and what has changed from `CHANGELOG.md`.

## Licence

TuxFS is under the [GNU AGPL 3 or later](COPYING), and so is what you contribute.
