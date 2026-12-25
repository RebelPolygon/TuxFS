TuxFS @VERSION@, portable

Start "@PROGRAM@" in this folder. Nothing has to be installed, and nothing is written
outside this folder unless you ask for it.

Settings and the list of vaults are kept in the folder "settings". Delete that folder
if you would rather have them in ~/.config/tuxfs. A vault next to this folder, on the
same USB stick for example, is found again on other computers too.

A few things have to come from the computer:
  - Mounting a vault as a folder needs the package "fuse3".
  - A stick formatted as FAT32 cannot hold programs for Linux. exFAT and ext4 can.

If the window stays empty or looks broken, the graphics driver may not get along
with this version. This starts TuxFS without it:

    TUXFS_SAFE=1 ./@PROGRAM@

What is in "lib" comes from Ubuntu 24.04, GStreamer and FFmpeg, see "share/doc".
