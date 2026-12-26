<p align="center">
  <img src="data/org.tuxfs.TuxFS.svg" width="104" alt="">
</p>
<h1 align="center">TuxFS</h1>
<p align="center">
  Encrypted vaults for the Linux desktop, and everything you need to look inside.
</p>
<p align="center">
  <a href="../../actions/workflows/ci.yml"><img src="../../actions/workflows/ci.yml/badge.svg" alt="Tests"></a>
  <a href="COPYING"><img src="https://img.shields.io/badge/licence-AGPL--3.0--or--later-2f855a" alt="Licence: AGPL 3 or later"></a>
</p>

> [!IMPORTANT]
> **TuxFS began as a personal experiment, and it still is one.** I'm sharing it because others might find it useful, not
> because it's a finished, audited product. Both vault formats were written from scratch with the help of an AI, and no
> one has independently reviewed the code. It's tested heavily against the official programs, but keep backups of
> anything you can't afford to lose. You're never locked in: `gocryptfs` and `cryfs` open the same vaults.
>
> [How to open a `.tuxvault` without TuxFS](docs/without-tuxfs.md)

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/images/files-dark.png">
  <img src="docs/images/files-light.png" alt="A vault with pictures, films and documents, shown as tiles with previews">
</picture>

TuxFS opens, creates and mounts vaults in the formats of [gocryptfs](https://nuetzlich.net/gocryptfs/) and
[CryFS](https://www.cryfs.org/). You can browse a vault right in the app and look at pictures, films, music, PDF files
and texts without a decrypted copy ever touching the disk, or mount it as a normal folder for all your programs.

It brings the ideas of [DroidFS](https://github.com/hardcore-sushi/DroidFS), an
[excellent vault app for Android](#thanks-to-droidfs), to the desktop. The code is new, in plain C with C++ for the Qt
window, and needs nothing but the toolkit of your desktop and OpenSSL's libcrypto.

## Two versions, one for each kind of desktop

<table>
  <tr>
    <th width="50%">TuxFS, with GTK 4</th>
    <th width="50%">TuxFS Qt, with Qt 6</th>
  </tr>
  <tr>
    <td><picture><source media="(prefers-color-scheme: dark)" srcset="docs/images/gtk-dark.png"><img src="docs/images/gtk-light.png" alt="The GTK version: a list of vaults, and the files of one of them"></picture></td>
    <td><picture><source media="(prefers-color-scheme: dark)" srcset="docs/images/qt-dark.png"><img src="docs/images/qt-light.png" alt="The Qt version, with tabs and a location bar like in Dolphin"></picture></td>
  </tr>
  <tr>
    <td align="center">for GNOME, Cinnamon, Xfce and others</td>
    <td align="center">for KDE Plasma, LXQt and others</td>
  </tr>
</table>

Both do the same, share their vaults and settings, and can be open side by side. TuxFS Qt works like Dolphin, with tabs
and a location bar, and takes the colours and icons of your desktop.

## Download

**[Latest release](../../releases/latest)**

| System | GTK | Qt |
|---|---|---|
| Ubuntu 24.04+, Debian 13+, Mint 22+ | `tuxfs_*_amd64.deb` | `tuxfs-qt_*_amd64.deb` |
| Arch and relatives | `tuxfs-*-x86_64.pkg.tar.zst` | `tuxfs-qt-*-x86_64.pkg.tar.zst` |
| Any other, older ones too | `TuxFS-*-x86_64.AppImage` | `TuxFS-Qt-*-x86_64.AppImage` |
| On a USB stick, nothing to install | `tuxfs-*-portable.tar.xz` | `tuxfs-qt-*-portable.tar.xz` |

There are packages for ARM64 as well, and a .deb for RISC-V. The tests pass on real ARM64 processors, but the windows
have only been tried in an emulator so far.
[How to install them, and what else is useful](docs/guide.md#installing)

## What it does

- **Vaults in both formats:** create, open, change the password, recover with a key.
- **Files:** list and tiles with previews, sizes below the names, search, drag and drop, import and export, copying
  between two vaults.
- **Viewers:** pictures with slide show, films and music with subtitles and several audio tracks, PDF files, and a text
  editor.
- **Smaller photos:** JPEG files can be packed as JPEG XL inside of the vault, about 20 % smaller without any loss, and
  back again byte for byte.
- **For other programs:** open a single file with one of them, which then sees nothing else of the vault. Or mount all
  of it as a normal folder.
- **Locks by itself** when the screen is locked, before the computer sleeps, or after some time without use, and takes
  care of what was not saved.
- **In the system tray:** an icon in the colour of your panel shows whether a vault is open, and its menu locks them.
  If you close the window while one is open, TuxFS stays there.
- **Repair data**, if you want it: for about 10 % more space, damaged files can be brought back.
- **A vault in one file**, if you want it: easy to send or to take along. It is an ordinary `tar` archive, and
  [its format is open](docs/formats.md).

Everything risky (mounting, exporting, other programs, keys in the keyring) can be switched off.
[The guide](docs/guide.md) explains the details.

<table>
  <tr>
    <td width="63%"><picture><source media="(prefers-color-scheme: dark)" srcset="docs/images/film-dark.png"><img src="docs/images/film-light.png" alt="Playing a film from a vault"></picture></td>
    <td width="37%"><picture><source media="(prefers-color-scheme: dark)" srcset="docs/images/create-dark.png"><img src="docs/images/create-light.png" alt="Creating a vault"></picture></td>
  </tr>
</table>

## Where it fits

TuxFS brings to the Linux desktop what DroidFS does on Android: open a vault, look at what is inside, and close it
again, without mounting anything. Being on a desktop, it adds a mounted folder when you want one, repair data, vaults in
one file, and photos that take less space without losing anything. Both use the same formats, so your DroidFS vaults
[open here as well](docs/guide.md#coming-from-droidfs).

It is not meant to replace Cryptomator or VeraCrypt. Both are proven programs, each with its own strengths:

<table>
  <tr>
    <th width="154"></th>
    <th width="232">TuxFS</th>
    <th width="232"><a href="https://cryptomator.org">Cryptomator</a></th>
    <th width="232"><a href="https://veracrypt.io">VeraCrypt</a></th>
  </tr>
  <tr>
    <td><b>Best for</b></td>
    <td align="center">quick access on Linux</td>
    <td align="center">one vault on all devices</td>
    <td align="center">drives, hidden volumes</td>
  </tr>
  <tr>
    <td><b>Runs on</b></td>
    <td align="center">Linux</td>
    <td align="center">Linux, Windows, macOS, Android, iOS</td>
    <td align="center">Linux, Windows, macOS, FreeBSD, OpenBSD</td>
  </tr>
  <tr>
    <td><b>Encrypts</b></td>
    <td align="center">file by file, or in blocks</td>
    <td align="center">file by file</td>
    <td align="center">a container, or a drive</td>
  </tr>
  <tr>
    <td><b>On the desktop</b></td>
    <td align="center">in the app, or mounted</td>
    <td align="center">mounted as a drive</td>
    <td align="center">mounted as a drive</td>
  </tr>
  <tr>
    <td><b>Format</b></td>
    <td align="center">gocryptfs or CryFS</td>
    <td align="center">its own, documented</td>
    <td align="center">its own, documented</td>
  </tr>
  <tr>
    <td><b>Audited</b></td>
    <td align="center">not yet</td>
    <td align="center"><a href="https://cryptomator.org/audits/2017-11-27%20crypto%20cure53.pdf">2017</a></td>
    <td align="center"><a href="https://blog.quarkslab.com/security-assessment-of-veracrypt-fixes-and-evolutions-from-truecrypt.html">2016</a>, <a href="https://www.bsi.bund.de/SharedDocs/Downloads/EN/BSI/Publications/Studies/Veracrypt/Veracrypt.html">2020</a></td>
  </tr>
</table>

Cryptomator's audit was about its cryptographic libraries. The design of gocryptfs was
[audited in 2017](https://defuse.ca/audits/gocryptfs.htm), too, but not the code of TuxFS.

## How safe is it?

A vault protects your files while it is locked: on a lost laptop, a stolen disk, or in a cloud folder. While it is
open, programs that run under your name can read a mounted folder, as with every program of this kind.

- Viewers read from the vault right into memory, and previews are never stored.
- Keys are kept out of swap space as far as the system allows, core dumps are switched off, and TuxFS removes the
  traces that other programs leave of a mounted vault.
- TuxFS never uses the network.
- With gocryptfs, others can see how many files there are and how large they are. CryFS hides that, but is
  slower.

[SECURITY.md](SECURITY.md) has more, and tells how to report a problem.

## Building

First, install what it takes. In the second line of each command, there is one package for the GTK version and one for
the Qt version; leave out what you do not need.

**Debian, Ubuntu, Mint**

```bash
sudo apt install build-essential pkg-config libssl-dev libglib2.0-dev python3 \
    libgtk-4-dev qt6-base-dev
```

**Fedora**

```bash
sudo dnf install gcc-c++ make pkgconf openssl-devel glib2-devel python3 \
    gtk4-devel qt6-qtbase-devel
```

**Arch and relatives**

```bash
sudo pacman -S --needed base-devel openssl glib2-devel python \
    gtk4 qt6-base
```

**openSUSE**

```bash
sudo zypper install gcc-c++ make pkgconf libopenssl-devel glib2-devel python3 \
    gtk4-devel qt6-base-devel
```

**Alpine**

```bash
doas apk add build-base bash openssl-dev glib-dev python3 \
    gtk4.0-dev qt6-qtbase-dev
```

On any other Linux, look for packages like these: a C compiler (for Qt also C++), `make`, `pkg-config`, Python 3,
GLib, OpenSSL 3 or newer, and GTK 4.10 or Qt 6.4 or newer.

Then, in the folder with the source, build and install TuxFS:

```bash
make && sudo make install
```

Or TuxFS Qt:

```bash
make qt && sudo make install-qt
```

Both go to `/usr/local`, and `sudo make uninstall` removes them again. Films, PDF files and some kinds of pictures need
[a few more packages](docs/guide.md#what-else-is-useful) while TuxFS runs, but not for building it.
[CONTRIBUTING.md](CONTRIBUTING.md) tells how the code is organised and tested, how to make packages, and how to help.

## Thanks to DroidFS

[DroidFS](https://github.com/hardcore-sushi/DroidFS) by Cipherd is a great piece of software, and it's what kick-started
this project. The idea, most of the features and many of the careful choices about safety come from there.

If you want to support TuxFS, [support DroidFS](https://github.com/hardcore-sushi/DroidFS/blob/master/DONATE.txt).

## Licence

TuxFS is free software under the [GNU AGPL 3 or later](COPYING).

- **Vault formats:** written from the documentation and source code of
  [gocryptfs](https://github.com/rfjakob/gocryptfs) (MIT) and [CryFS](https://github.com/cryfs/cryfs) (LGPL).
- **Cipher tables:** `src/core/blockcipher_tables.h` comes from [Crypto++](https://github.com/weidai11/cryptopp) and is
  in the public domain.
