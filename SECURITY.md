# Security

## Reporting a problem

Please report it in private: open the **Security** tab of this repository and choose **Report a vulnerability**. Tell
what you did, what happened, and which version it was. Please give us some time to fix a problem before you write about
it in public.

Only the latest release gets fixes.

## What TuxFS is meant to protect against

- Somebody who gets hold of a **locked vault**, on a disk, a USB stick or in cloud storage, learns no contents and no
  names. How much else can be seen depends on the format:

  | | gocryptfs | CryFS |
  |---|---|---|
  | contents, names | hidden | hidden |
  | number and size of files, folders | visible | hidden, only the total size can be seen |
  | changed files | noticed when they are read | noticed when they are read |
  | old versions put back | not noticed | noticed on a computer where the vault was open before |

- Somebody who **changes files of a vault** cannot make TuxFS show wrong contents, run code, or write anywhere else.
  Files in a vault and vault files are treated as untrusted, damaged ones are tested with random changes.
- Somebody who uses the **same computer under another name** cannot read an open vault or a mounted folder.

## What it cannot protect against

- **Programs that run under your name** while a vault is open. They can read a mounted folder, a file while it is open
  in another program, and the memory of TuxFS unless the system forbids it (`kernel.yama.ptrace_scope`, which most
  distributions set).
- **Weak passwords.** Both formats use scrypt, which makes guessing slow, but not impossible.
- **Files opened with other programs.** They see only that file, but what they store elsewhere is up to them. TuxFS
  removes preview pictures and recently used names that belong to its mounted folders.
- **Data that was on the disk before.** Wiping an original overwrites it, but SSDs and some file systems keep old data
  elsewhere.
- **Repair data** finds and repairs accidents. Against changes on purpose there is the encryption itself.

## What it is made of

- The formats are implemented in `src/core`, the ciphers of CryFS that OpenSSL lacks included. Everything else in terms
  of cryptography comes from OpenSSL's libcrypto. The code was written with the help of an AI. There was no external
  review so far; one would be very welcome.
- It is tested with published test vectors, in both directions against the official programs, with damaged and randomly
  changed vaults, with full disks and power cuts, and with memory and thread sanitizers.
- TuxFS does not use the network. The parts of GStreamer that would, for example for playlists, are switched off in it.
