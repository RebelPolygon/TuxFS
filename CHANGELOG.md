# Changes

## 1.3.3

**Changed**

- Closing the window while a vault is unlocked now minimizes TuxFS to the system tray, without having to switch that on.
  If all vaults are locked, it ends TuxFS.
- Quitting asks first if vaults are unlocked or mounted, and then unmounts and locks them. Closing the window does the
  same where there is no tray, or if you switch off minimizing.

**Fixed**

- If TuxFS is ended by force, the empty folder of a mounted vault does not stay behind any more. And if a dead mount is
  left, because everything was killed at once, the next start of TuxFS takes it away. Before, this only happened when the
  same vault was mounted again.
- On some systems without systemd, TuxFS did not notice that something was already mounted in a folder.

## 1.3.2

**Changed**

- The icon in the system tray is there from the start, in one colour that follows the panel. *Settings → System tray*
  has others, or none. If you have already chosen one, it stays.
- The switch for closing is now called *Closing the window minimizes it to the tray*. It also brings the icon, if you
  have none. Before, it could not be switched on without the icon, which was easy to miss.
- GTK version: the menu at the top right also leads to the settings and the keyboard shortcuts.

**Fixed**

- With that switch, closing the window ended TuxFS and locked the vaults if the panel had not shown the icon yet.
- Qt version: short messages, such as the one about a wrong path, could hardly be seen with dark colours.
- Qt version: a path that is not there stays in the location bar, so that you can correct it.

## 1.3.1

**Changed**

- Closing the window now locks vaults that are mounted as a folder, too. Before, TuxFS went on for them without a
  window. If you want that, switch on *Settings → Locking → Keep running for mounted vaults*, or let closing only hide
  the window in the system tray.
- If other programs still work with files of a vault, TuxFS asks before its window goes. It also notices editors that
  have read a file and do not keep it open. Once the files are closed there, the question goes by itself.

## 1.3.0

**New**

- An icon in the system tray, if you want one: *Settings → System tray*. It can be in colour, in one colour that follows
  the panel, white, or black. Its lock is open while a vault is, and its menu locks and unlocks vaults.
- With the icon, closing the window can leave TuxFS in the tray, with the vaults open. That is a switch of its own.
  Without it, closing the window locks the vaults as before.
- TuxFS can start with the session without showing its window: only the icon appears.

## 1.2.0

**New**

- The GTK and the Qt version can be open at the same time. What is changed in one of them applies in the other at once,
  as far as it is about the list of vaults, locking, or what may leave the app. Each vault is open in only one of them:
  the other one asks whether to lock it there and open it here.
- *Open with other program…* no longer mounts the whole vault. The other program sees only this one file and, with a
  film, its subtitles. It starts at once, can jump to any place, and no decrypted copy is made. Shortly after the program
  is closed, the file is gone from there. This works without mounting vaults being allowed: it has a switch of its own.
- Large transfers show the file, how much is done, the speed and the time that is left, below the list of vaults. The
  percentage is also in the title of the window and, where the desktop can show it, on the icon in the task bar. If you
  do something else meanwhile, a notification tells when it is done.
- When a vault is dropped among the files of an open one, TuxFS asks whether to open it or to put it in there. Vaults can
  also be dropped on the page for unlocking and on the one that greets.
- *Settings → Other → Entry in the applications menu*, for the AppImages.

**Changed**

- TuxFS no longer asks after each import whether to wipe the originals. The settings have a switch for that question.
- TuxFS Qt has more space, clear edges between its parts and an *Add* button. Where the desktop's style is not available
  to it, as in the AppImage, it has a look of its own in the colours of the desktop.
- TuxFS Qt opens a file in the tab of its folder. Going back, `Escape` and a click on the location lead to the folder in
  the same tab. The middle button, `Ctrl+Return` and *Open in new tab* give a file a tab of its own.
- TuxFS Qt uses the file dialog of the desktop, also as an AppImage.

**Fixed**

- Closing the window locks all vaults without showing their pages for unlocking for a moment.
- Going back from a picture or another file shows the folder at once, without an empty moment.
- On a slow drive such as a USB stick, the progress was far ahead of what had really arrived there, and an export
  counted as done before it was. Now both are right.
- AppImage and portable version: on KDE Plasma with Wayland, the windows have the icon of TuxFS.
- TuxFS Qt: in dark colours, example texts could hardly be read, and check boxes and fields had no visible edges.
- TuxFS Qt: on Plasma 6, a double click on a folder could also open the file that then was below the pointer.
- TuxFS Qt: with some sizes of the icons, those of folders were tiny.
- When quitting, the repair data of the vault that was locked last was not brought up to date.
- If settings or the list of vaults cannot be saved, because the disk is full for example, TuxFS says so and tries again.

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
