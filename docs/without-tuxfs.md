# Getting your files out without TuxFS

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
