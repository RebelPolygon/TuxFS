# Using TuxFS

- [Which version?](#which-version)
- [Installing](#installing)
- [First steps](#first-steps)
- [Opening a file with another program](#opening-a-file-with-another-program)
- [Mounting a vault as a folder](#mounting-a-vault-as-a-folder)
- [Locking, and what happens to open work](#locking-and-what-happens-to-open-work)
- [In the system tray](#in-the-system-tray)
- [Unlocking without a password](#unlocking-without-a-password)
- [Repair data](#repair-data)
- [A vault in one file](#a-vault-in-one-file)
- [Getting your files out without TuxFS](#getting-your-files-out-without-tuxfs)
- [What it can show](#what-it-can-show)
- [Smaller photos: JPEG XL](#smaller-photos-jpeg-xl)
- [Options and folders](#options-and-folders)
- [If something does not work](#if-something-does-not-work)
- [Coming from DroidFS](#coming-from-droidfs)

## Which version?

There are two, which can do the same and share everything but the window:

- **TuxFS** is made with GTK 4 and has one page for each vault. It fits GNOME, Cinnamon, Xfce and similar desktops.
- **TuxFS Qt** is made with Qt 6 and looks like the file manager of KDE Plasma, with tabs, a location bar and the
  colours and icons of the desktop. It fits Plasma, LXQt and other desktops with Qt.

Both can be installed and used at the same time. They have the same list of vaults and the same settings. Each vault is
open in only one of them: the other one asks whether to lock it there and open it here.

## Installing

Take the file for your system from the [latest release](../../../releases/latest). The names of the Qt version begin
with `tuxfs-qt` or `TuxFS-Qt`.

**Ubuntu 24.04, Debian 13, Mint 22 and newer**

```bash
sudo apt install ./tuxfs_1.3.3-1_amd64.deb
```

**Arch and relatives**

```bash
sudo pacman -U tuxfs-1.3.3-1-x86_64.pkg.tar.zst
```

**Any other system, such as Fedora or openSUSE: the AppImage**

```bash
chmod +x TuxFS-1.3.3-x86_64.AppImage
```

```bash
./TuxFS-1.3.3-x86_64.AppImage
```

With *Settings → Other → Entry in the applications menu*, it is among your other programs afterwards, and opens vault
files. If you move the AppImage, start it once from its new place.

**From a USB stick:** unpack `tuxfs-1.3.3-x86_64-portable.tar.xz` there and start `tuxfs` in the folder. It keeps its
settings in that folder, and finds vaults on the same stick again on other computers.

The AppImage and the portable folder bring everything along, down to the C library and the video decoders. Only
mounting needs something from the system, the package `fuse3`.

TuxFS can also be [built from its source](../README.md#building).

### What else is useful

The other packages, and a TuxFS that you have built yourself, look for a few things when they are needed. `apt`
installs them along with TuxFS; without them, all the rest still works:

| For | Debian, Ubuntu | Fedora | Arch |
|---|---|---|---|
| mounting vaults as folders | `fuse3` | `fuse3` | `fuse3` |
| films and music | `gstreamer1.0-plugins-base`, `-good`, `gstreamer1.0-libav` | `gstreamer1-plugins-good`, `gstreamer1-plugin-libav`, `ffmpeg-libs`* | `gst-plugins-good`, `gst-libav` |
| AV1 and WMV films, recordings from cameras and TV | `gstreamer1.0-plugins-bad`, `-ugly` | `gstreamer1-plugins-bad-free`, `-ugly-free` | `gst-plugins-bad`, `gst-plugins-ugly` |
| PDF files | `libpoppler-glib8t64` | `poppler-glib` | `poppler-glib` |
| HEIC pictures from phones, AVIF | `libheif1`, `libheif-plugin-libde265`, `libheif-plugin-dav1d` | `libheif`, `libheif-freeworld`* | `libheif` |
| JPEG XL pictures, and converting to them | `libjxl0.7`, on newer systems with a higher number | `libjxl` | `libjxl` |
| WebP and TIFF pictures | GTK: `webp-pixbuf-loader`, Qt: `qt6-image-formats-plugins` | Qt: `qt6-qtimageformats` | `webp-pixbuf-loader`, `qt6-imageformats` |

\* Fedora itself leaves out the decoders for H.264 and H.265, which most films and all HEIC pictures need. They are in
[RPM Fusion](https://rpmfusion.org/Configuration). When you have switched that on:

```bash
sudo dnf install --allowerasing ffmpeg-libs libheif-freeworld
```

## First steps

**Create a vault** with `Ctrl+N`: a name, a place, a format, a password.

- *gocryptfs* is fast. Somebody who gets hold of the vault can see how many files there are, how large they are, and
  how folders are nested, but neither names nor contents.
- *CryFS* hides all of that, too, and notices when somebody puts old files back. It is slower, and a CryFS vault can
  only be opened for writing once at a time.

For a gocryptfs vault, TuxFS shows a **recovery key**. It opens the vault if the password is forgotten or
`gocryptfs.conf` is lost. Write it down and keep it away from the computer.

**Add a vault you have** with `Ctrl+O`, or drop its folder on the list. It stays where it is, and the program it was
made with can go on using it. If you drop a vault among the files of an open one, TuxFS asks whether to open it or to
put it in there.

Files get into a vault by dropping them on it, or with `Ctrl+I`. While something large is on its way, you can see the
speed and the time that is left below the list of vaults. Once TuxFS says that it is done, everything has arrived on
the drive, on a slow USB stick as well.

The unencrypted originals stay where they are. If you want to get rid of them, switch on *Offer to wipe imported
originals* in the settings: then TuxFS asks after each import, and overwrites and deletes exactly what it has imported.
On SSDs and on Btrfs, old data may survive elsewhere on the disk.

All keyboard shortcuts are listed in the program with `F1`.

## Opening a file with another program

*Open with other program…* in the menu of a file lets you choose a program, and gives it this one file. With a film,
that includes the subtitles that belong to it. The program sees nothing else of the vault.

- No decrypted copy is made. The program reads from a folder like `~/Vaults/NAME (opened)`, and TuxFS decrypts what it
  reads. So even a large film starts at once, and you can jump to any place in it.
- What the program saves there is in the vault.
- About 20 seconds after the program was closed, the file is gone from that folder. You can also end it yourself, with
  *End now* above the files.
- It does not matter whether the whole vault is mounted as well, or gets mounted or unmounted meanwhile.
- Flatpak programs get the file by way of the desktop, so TuxFS cannot tell when they have ended. The file then stays
  available until the vault is locked or you end it.

## Mounting a vault as a folder

*Mount as a folder* in the vault's menu makes a normal folder out of an unlocked vault, by default `~/Vaults/NAME`.
Every program you run can use it until the vault is locked. TuxFS does not need the official `gocryptfs` or `cryfs`
for that.

Closing the window leaves the folder usable: TuxFS then goes on [in the system tray](#in-the-system-tray). Where there is
no tray, *Settings → Locking → Keep running for mounted vaults* does the same, and a notification says that they are
still open.

Quitting unmounts and locks everything, and asks before that. If other programs still work with files of a vault, TuxFS
names them, and goes on by itself when the files are closed there. Should TuxFS be ended by force, the folder is
unmounted right away, or at the latest when TuxFS starts the next time. The vault is locked then, and can be unlocked as
usual. As with any disk, what was written in the last moments may be missing: with CryFS, that is about a second.

Other programs may leave traces of what they open: preview pictures in `~/.cache/thumbnails` and names in the list of
recently used files. TuxFS removes both for its mounted folders when a vault is locked, but it cannot know about
temporary copies or histories that a program keeps to itself.

## Locking, and what happens to open work

`Ctrl+L` locks a vault. It also gets locked when the screen is locked, before the computer sleeps, or after some time
without use, as the settings say.

- If a text has unsaved changes, TuxFS asks. When it locks by itself, nobody is there to answer: then your version is
  stored in the vault as `NAME (recovered).txt`, next to the original.
- If files are being copied, automatic locking waits until that is done.
- If another program still uses the mounted folder or a file you opened with it, the vault stays open, and a
  notification names that program. It is locked as soon as that is possible.
- If changes cannot be written, because the disk is full for example, the vault stays open so that nothing gets lost.

## In the system tray

TuxFS has an icon in the panel. Its lock is open while a vault is open, and when the pointer rests on it, it tells how
many are. It is in one colour that follows the panel. *Settings → System tray* also has it in colour, white, or black, or
none at all.

- A click shows TuxFS or hides it. In GNOME, a double click does that, and a single one opens the menu.
- The menu locks and unlocks each vault, or locks all of them.
- If you close the window while a vault is unlocked, TuxFS stays in the tray. The vaults stay open, and texts that are
  not saved stay as they are. If all vaults are locked, closing the window ends TuxFS.
- *Quit* in the menu or `Ctrl+Q` locks everything and ends TuxFS. It asks first if a vault is unlocked.
- If you switch off *Closing the window minimizes it to the tray* in the settings, closing does the same as *Quit*.
- Vaults still get locked with the screen, before the computer sleeps, or when they are not used, as the settings say.
- If TuxFS starts when you log in, only the icon appears, unless a vault needs its password.

KDE Plasma, Xfce, Cinnamon, LXQt and others have a place for such icons. GNOME gets one with the extension
[AppIndicator and KStatusNotifierItem Support](https://extensions.gnome.org/extension/615/appindicator-support/), which
Ubuntu already has. Where there is no such place, closing the window does the same as *Quit*.

## Unlocking without a password

*Save the key in the keyring* stores a key derived from the password, not the password itself, in the keyring of your
desktop (GNOME Keyring, KWallet, KeePassXC and others). Whoever can unlock your session can open the vault then.

A vault can also be opened when TuxFS starts, and TuxFS when you log in. Both together mount a vault without a window.
If you show the window later, closing it locks the vault, unless you have chosen one of the two ways
[to keep using it](#mounting-a-vault-as-a-folder).

## Repair data

A vault can get repair data, as RAR archives or PAR2 files have it. For about 10 % more space, damaged or missing files
can be found and brought back, for both formats. It is kept next to the vault in `NAME.repair`, or inside of a vault
file, and works on the encrypted files, so there is nothing secret in it.

- With 10 %, a damaged stretch may be almost 10 % long. If the damage is scattered all over, 4 to 5 % can be made good.
- It is brought up to date when the vault is locked. Only what has changed is done again.
- Files that you have changed on purpose are never set back without asking.
- A vault file is checked and repaired whenever it is opened, even if its end is missing after an interrupted copy.

This helps against bad sectors, broken transfers and accidental deletion. **It is no backup.**

## A vault in one file

*Save as one file…* packs a vault into `NAME.tuxvault`, which is easy to copy or send. TuxFS opens it directly, and
*Unpack into a folder…* turns it back. You can also create a vault as one file from the start.

Inside is the encrypted folder as it is, in a plain tar archive, so it can also be
[opened without TuxFS](#getting-your-files-out-without-tuxfs).

While it is open, TuxFS works on an unpacked copy in `~/.local/share/tuxfs`, which is still encrypted, and writes the
file anew when the vault is locked. For large vaults this takes time and space, so a folder is the better choice for
daily use. If the computer crashes, the changes are still there and get into the file later. If the file was changed on
another computer at the same time, both versions are kept.

## Getting your files out without TuxFS

You never need TuxFS to get at your files. The vaults are ordinary gocryptfs and CryFS vaults, so the official programs
[gocryptfs](https://nuetzlich.net/gocryptfs/) and [CryFS](https://www.cryfs.org/) open them with the same password.

1. If the vault is a single file, unpack it first. `NAME.tuxvault` is a tar archive, and any program for those will do.
   If yours does not know the ending, rename the file to `NAME.tar`.

   ```bash
   tar -xf NAME.tuxvault
   ```

2. You now have the folder `NAME`. If there is a `gocryptfs.conf` in it, it is a gocryptfs vault; with `cryfs.config`, it
   is one of CryFS. Make an empty folder:

   ```bash
   mkdir files
   ```

   Open the vault there, if it is a gocryptfs vault:

   ```bash
   gocryptfs -ro NAME files
   ```

   Or if it is one of CryFS:

   ```bash
   cryfs NAME files
   ```

3. Copy what you need out of `files`, and close the vault again:

   ```bash
   fusermount3 -u files
   ```

- **Password forgotten?** A gocryptfs vault also opens with its recovery key: `gocryptfs -masterkey KEY -ro NAME files`.
  Without either of them, nobody can open it, and TuxFS cannot help with that.
- **Repair data** can be ignored. It is at the end of the single file, where tar does not look, or in a folder
  `NAME.repair` next to the vault.
- **Pictures packed as JPEG XL** are ordinary `.jxl` files. `djxl PICTURE.jxl PICTURE.jpg` makes the old JPEG file again.
- **After a crash**, the last changes to a vault in one file may only be in its unpacked copy in
  `~/.local/share/tuxfs`, which is an encrypted vault folder as well.

[formats.md](formats.md) describes everything that TuxFS adds, byte by byte, so that others can write their own tools
for it.

## What it can show

| | |
|---|---|
| Pictures | JPEG, PNG, GIF, SVG, WebP, TIFF, BMP, HEIC, AVIF, JPEG XL and whatever else the desktop can decode. Zoom, slide show, turning; JPEG and PNG files can be saved turned without any loss |
| Films, music | nearly everything, thanks to FFmpeg. Subtitles inside the film or next to it (SRT, VTT, ASS), several audio tracks, speed. A film with a damaged spot plays on after it |
| PDF files | continuous pages, finding and copying text, files with a password |
| Texts | an editor that keeps the encoding and the line ends of a file. Up to 16 MB |

All of this happens in memory. For everything else there is
[*Open with other program…*](#opening-a-file-with-another-program).

Films and pictures never get TuxFS to contact anybody: a file that is only a list of addresses on the network is not
followed.

## Smaller photos: JPEG XL

A JPEG file can be packed anew as JPEG XL. That is not another compression of the picture: it stays exactly the same,
but usually takes about 20 % less space. The original file can be made again from it at any time, byte for byte, with
its date, camera data and whatever else it contained.

*Convert to JPEG XL…* is in the menu of the selected files if there is something to convert.

- For each file, TuxFS first makes the original again from the new one and compares them. Only if they are identical,
  the JPEG file is replaced.
- TuxFS looks at the files first and tells you before anything happens if some of them cannot be converted. These stay
  as they are: pictures with CMYK colours, damaged ones, those above 134 megapixels, and photos with a film of more than
  4 MB attached, as some phones make them.
- *Convert back to JPEG…* is only offered for JPEG XL files that were made from a JPEG file, by TuxFS or by another
  program such as `cjxl`. TuxFS can see that in the file. It never makes a JPEG file with a loss: a checksum of the old
  file is kept with the picture, and the new one has to match it.
- Many pictures that other programs made with version 0.13 of the library `libjxl` cannot be turned back exactly with
  an older version. TuxFS notices that as well, tells you, and leaves them as they are.
- All of this happens in memory, inside of the vault.

Not every program can show JPEG XL yet, which matters if you mount the vault or export the files.

## Options and folders

| | |
|---|---|
| `tuxfs VAULT...` | adds vaults to the list and shows them. If TuxFS is running, its window is used |
| `tuxfs --create` | opens the form for a new vault |
| `tuxfs --background` | shows the window only if a vault needs a password |
| `TUXFS_SAFE=1` | for the AppImage and the portable folder: draws without the graphics driver |

| | |
|---|---|
| `~/.config/tuxfs` | settings and the list of vaults, neither passwords nor keys |
| `~/.local/share/tuxfs` | what is remembered to notice old files in CryFS vaults, and working copies of vault files |
| `~/Vaults` | where vaults are mounted, and files opened with other programs. Another place can be chosen in the settings |

## If something does not work

- **The window stays empty** with the AppImage or the portable folder: the graphics driver may not get along with it.
  Start it with `TUXFS_SAFE=1` in front:

  ```bash
  TUXFS_SAFE=1 ./TuxFS-1.3.3-x86_64.AppImage
  ```

- **Films do not play:** the settings list at the end which parts are missing and what their packages are called.
- **“This vault belongs to one computer”**, **“is older than last time”:** CryFS vaults notice such things on purpose.
  After restoring a backup, that is expected, and *Open anyway* is right. Otherwise somebody may have changed the vault.
- **Something is damaged:** *Check for damage…* in the vault's menu reads everything and lists what is wrong.

Please report what is wrong with TuxFS itself, see [CONTRIBUTING.md](../CONTRIBUTING.md).

## Coming from DroidFS

| DroidFS | TuxFS |
|---|---|
| gocryptfs and CryFS volumes | the same, and the official programs can open them |
| file explorer, sorting, search, previews | the same, and drag and drop |
| importing from another volume | copying and moving between vaults |
| image, video, audio, PDF and text viewers | the same |
| unlocking with a fingerprint | the key in the desktop's keyring |
| closing volumes in the background | locking with the screen, before sleep, or when unused |
| exposing volumes to other apps | mounting with FUSE |
| opening and sharing files with other apps | *Open with other program…* |
| importing and wiping the originals | the same; the question about the originals has to be switched on in the settings |
| the built-in camera | left out: a desktop has little use for it |
| hidden volumes, in the app's private storage | left out: Linux has no storage that is private to one app |
| translations | not yet, the app is in English |
| | new: repair data, vaults in one file, and photos as JPEG XL |
