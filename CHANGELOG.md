# Changes

## 1.3.3

**New**

- **System tray:** an icon shows whether a vault is open, and its menu locks and unlocks vaults. It has one colour that
  follows the panel. *Settings → System tray* has others, or none.
- **Closing to the tray:** if you close the window while a vault is unlocked, TuxFS stays in the tray and the vaults stay
  usable. If all are locked, it ends. The settings have a switch for this.
- **A question before quitting:** TuxFS names the vaults that are still unlocked or mounted, and then unmounts and locks
  them. It also tells which programs still use files of a vault.
- **GTK and Qt side by side:** both versions can be open at the same time and share vaults and settings. Each vault is
  open in one of them, and the other one offers to take it over.
- **Single files for other programs:** *Open with other program…* no longer mounts the whole vault. The program sees only
  that file, without a decrypted copy on the disk. Films start at once, with their subtitles.
- **Progress of large transfers:** with speed and time left, below the list of vaults, and a notification at the end.
- **Dropping a vault among files:** TuxFS asks whether to open it or to put it into the open vault.
- **Starting with the session:** only the tray icon appears, unless a vault needs its password.
- **AppImage:** *Settings → Other* can add TuxFS to the applications menu.

**Changed**

- **Importing:** TuxFS no longer asks each time whether to wipe the originals. The settings have a switch for that.
- **TuxFS Qt, look:** more space, clear edges and an *Add* button, in the colours of the desktop also as an AppImage.
- **TuxFS Qt, tabs:** a file opens in the tab of its folder, and going back leads there. The middle button or
  `Ctrl+Return` gives it a tab of its own.
- **TuxFS Qt, file dialogs:** they are those of the desktop, also as an AppImage.
- **TuxFS with GTK:** the menu at the top right also has the settings and the keyboard shortcuts.

**Fixed**

- **Forced end:** if TuxFS is killed, no dead folder of a mounted vault stays behind.
- **Slow drives:** the progress ran far ahead, and exports to a USB stick counted as done too early.
- **Repair data:** when quitting, that of the vault that was locked last was not brought up to date.
- **Full disk:** if settings or the list of vaults cannot be saved, TuxFS says so and tries again.
- **Mounting:** on some systems without systemd, TuxFS did not notice that a folder was already in use.
- **No more flicker:** when quitting, and when going back from a file to its folder.
- **Icon:** the AppImage and the portable version have the icon of TuxFS on KDE Plasma with Wayland.
- **TuxFS Qt, dark colours:** messages, example texts, check boxes and fields could hardly be seen.
- **TuxFS Qt, location bar:** a path that is not there stays in it, so that you can correct it.
- **TuxFS Qt, folders:** a double click could also open a file below the pointer, and some icon sizes were tiny.

## 1.1.2

The first version on GitHub.

- Hints about missing decoders now name the right packages on Fedora, Arch and their relatives as well. A HEIC picture is
  no longer called broken if only the decoder for it is missing.
- `make install` tells the desktop about vault files, and `make uninstall` removes TuxFS again.
- Instructions for building on Debian, Fedora, Arch, openSUSE and Alpine, each tried on a clean system.

## 1.1.1

- Some pictures that were converted to JPEG XL with version 0.13 of the library `libjxl`, which Arch Linux has, came
  back as a slightly different JPEG file with older versions of it. TuxFS now writes files that every version turns back
  exactly, and keeps a checksum to be sure of it. Files of this kind from other programs are recognised.
- Before the question, TuxFS now also finds JPEG files that are damaged, too large, sampled in an unusual way or carry a
  long film with them, and JPEG XL files that are cut off. Until now, these only failed in the middle of the work.
- Several pictures are converted at the same time, which is almost twice as fast.
- A manipulated JPEG file could take up all of the memory while it was converted.
- The size of the window is now also kept if TuxFS is ended with `Ctrl+Q` or by the system. TuxFS Qt keeps the width of
  its list of vaults, too.

## 1.1.0

Several bugs of 1.0.0 could destroy data in rare situations. Please do not use 1.0.0 any more.

**New**

- TuxFS Qt, a second version for KDE Plasma, LXQt and other desktops with Qt, with tabs and a location bar.
- HEIC, AVIF and JPEG XL pictures.
- JPEG files can be converted to JPEG XL, which takes about 20 % less space without any loss, and back again byte for
  byte.
- PDF files: finding, selecting and copying text.
- `tuxfs --background`, and starting with the desktop: mounts vaults without a window.
- The list of vaults can be hidden (`F9`) and sorted by dragging. On narrow windows, the list and the files take turns.
- Files can be dropped on the name of a vault.
- An overview of all keyboard shortcuts (`F1`), `Ctrl+L` locks, vaults can be renamed.
- When files collide, size and time of both are shown.
- Preview pictures and recently used names that other programs store about mounted vaults are removed when locking.
- `docs/formats.md` describes the format of vault files and repair data.

**Fixed: losing data**

- Wiping the originals after an import also destroyed files that had not been imported, for example skipped ones.
- CryFS: with a full disk, files that seemed to be written could be missing afterwards. After a power cut shortly after
  locking, folders could be unreadable. A single damaged folder kept later changes from being written.
- gocryptfs: adding to a file on a full disk could damage the end of what was there. Very long file names could get
  lost when many files were changed at once.
- Texts that were not saved got lost when quitting or logging out, or when a vault locked by itself.
- The slide show went on behind the question whether to delete a picture, and then the wrong one was deleted.
- Repairing could undo changes that were made on purpose.
- Vault files: one that was damaged could be overwritten with what was left of it, and a newer version from another
  computer could be replaced.
- Changes that cannot be written, because the disk is full or gone, now keep a vault open instead of being dropped.

**Fixed: privacy and security**

- A film or a picture that is really a list of network addresses made TuxFS contact them, even for its preview.
- Titles of music were passed on to the sound server, and names of files were in the titles of windows.
- Copied texts and recovery keys stayed on the clipboard for good.
- Repair data made by somebody else could write to places outside of the vault.
- If automatic locking was not possible at once, it was given up without a word. Now it is tried again, and you are
  told why a vault is still open.

**Fixed: everything else**

- A very quick double click on a folder could make TuxFS crash, and so did a wrong password for a protected PDF file.
  The causes are mistakes in GTK and Poppler, which TuxFS now avoids.
- Very long lines froze the text editor. Windows texts showed wrong quotation marks and dashes.
- Searching found no names with accents if they came from a Mac, and kept the text of the last search.
- Going back in the history did not select the folder one came from.
- With two gocryptfs vaults open, changes from outside were only noticed in one of them.
- Mounted vaults: hard links, more than 1000 open files, and changes made in the window at the same time.
- A PNG picture that was saved turned lost its notes, and animated ones their movement.
- A sound server that does not respond no longer freezes the window.
- Many small things in keyboard control, small windows and texts that are read from right to left.

## 1.0.0

First release: gocryptfs and CryFS vaults, viewers for pictures, films, music, PDF files and texts, mounting, repair
data, vaults in one file.
