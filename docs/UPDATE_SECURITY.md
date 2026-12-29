# Update Security

What the updater protects a player from, measured against the goals of [The Update Framework](https://theupdateframework.io/)
(TUF), and what it does not. How to make a release is in [RELEASING.md](RELEASING.md).

## What We Assume

- At most one of the three signing keys, or one of the PCs that sign, is in the wrong hands. Everything else rests on this.
- What is signed was built from the published source. The signers check which zip it is, not what the compiler put into it (see below).
- The first copy came from the right place. A player who installs a fake emuGBDS by hand has a fake updater too.
- Windows is intact: its certificate store, CNG (hashes and signatures), WinHTTP and `tar.exe`.
- The PC's clock is right to within two days. A wrong clock can reject a current update or make expired signed information appear current.
- Whoever can already write to the program's folder can replace the program. No updater check changes that.
- GitHub, the network, the release list and the file names may all be wrong or hostile.

## Against TUF's Goals

| Attack | What stops it | What is left |
| --- | --- | --- |
| Arbitrary software | ECDSA P-256 signature on `emugbds-update.txt`, then size and SHA-256 of the zip and of every file | Two stolen keys, or a build PC that slips something into the zip before anybody hashes it |
| Rollback | Only a higher version is installed. The date of the newest `latest` information is remembered (`update_seen`), and older is refused | That memory is in `emugbds.ini` and goes with it. It does not cover prereleases |
| Freeze (hiding new versions) | Signed information expires, after 180 days unless signed otherwise. Information that was there once and is gone is an error, not "no update" | Until the date runs out, or on a PC that never saw any, a freeze looks like no news |
| Endless data | Limits: information 64 KB, list 8 MB, zip as signed and at most 64 MB, unpacked 256 MB, 64 files. Free space is checked first | |
| Slow retrieval | Timeouts per step, and 8 KB/s on average after half a minute. Opening a game cancels automatic downloads. A download requested by the player can continue | |
| Mix and match | One signature covers the version, the zip and all files. The version has to match its tag | |
| Wrong software | The information names product and platform; `AllowedPath` lets it touch the program's own files only | |
| Key compromise | Two signatures from three keys, made on separate PCs. One stolen key signs nothing, and is replaced with the next version | Copies that are not updated keep trusting it. Two stolen keys cannot be called back |

A failed or interrupted update puts the old files back from a backup (RELEASING.md, "What Happens on the PC"). Neither installing nor
undoing touches saves, states, settings, ROMs or BIOS files. Settings and states written by a new version are not converted back:
an older version ignores settings it does not know, and refuses states from a newer one with a message.

## Why Not a TUF Client

The [implementations TUF lists](https://theupdateframework.io/implementations) are in Python, Go, JavaScript, Rust and PHP. The C++ one we found,
[Uptane's aktualizr](https://github.com/uptane/aktualizr), is a client for cars and embedded Linux with its own dependencies, not a library for a
Windows program. Using any of them means shipping a second runtime or language toolchain to replace a handful of files, plus an online timestamp role that
somebody has to run. Writing our own TUF client would be a new, unreviewed security protocol, which is worse than either.

So 0.6.0 keeps one signed file, checked by Windows' own cryptography, and takes from TUF what fits in it: expiry, memory
of what was seen, limits, and more than one trusted key. This is **not** TUF, and these differences matter:

- **Signing apart, not a TUF repository.** `sign-release.ps1` takes one key at a time. Each signer works the information out from the zip again, with
  their own checkout, and compares it byte by byte. A separate step puts the signatures together. Nothing can stop a person
  from taking all keys to one PC, though: that is a matter of custody, not of code.
- **Keys change only with the program.** The keys are compiled in, so there is no separate signed key list to fetch. A change follows TUF's rule for its
  root: enough of the old keys and enough of the new ones sign the same file. A copy that has not updated yet goes on trusting a stolen key, which alone
  signs nothing.
- **No online role.** Expiry is in months, not in a day, because the maintainer signs by hand.

Use TUF properly (tough or rust-tuf behind a small C interface, or go-tuf in the helper) once there is more than one maintainer to hold keys,
or somewhere to run the timestamp role.

## Before a Release

The tools enforce the key and package checks below. People still need to verify key custody and the build machine.

1. There are three distinct public keys, and the last line of `update-key-history.txt` has the same.
2. The program in the zip has exactly these keys and this version, and is not a test build.
3. **Custody.** `prove-update-keys.ps1` shows that the three private keys work. It cannot see who holds them, whether two are in one place, or
   whether there are other copies.
4. **The build.** Build from a clean checkout and compare the signed commit ID with the release tag. Production signing
   requires the same clean commit, checks the SDL2 DLL against its pinned hash and compares packaged text and licenses
   with the checkout. The build also checks the SDL2 import library. Preparing an older ZIP can still associate it with
   the current commit. These checks cannot prove which sources produced the executable. The build PC must be trusted.
5. **Somebody else's eyes.** Nobody from outside the project has reviewed the updater or the signing scripts yet.
6. The GitHub account has two-factor login. Leave GitHub's immutable releases off: `emugbds-update.txt` has to be replaced when it is signed again.
7. There is a date in your calendar before the signature expires. After it, players get no updates and only hear about it when they ask.

## Files the Emulator Opens

ROMs, BIOS files, saves and states may come from anywhere. Sizes are checked before anything is read, and a state's checksum, tags and
ranges while it loads; a refused one leaves the game as it was. None of this runs during a frame. The checksum only finds
accidents: anyone can compute it. Treat states from strangers like any other file from strangers.

The program is built with Control Flow Guard, CET shadow stacks, ASLR and DEP, and finds the DLLs it is linked to only in its own folder and in
System32. It does not forbid code made at run time or DLLs from other vendors, because graphics drivers, overlays and input methods need both.
`SDL2.dll` is the SDL project's own build. Nothing is signed with Authenticode.
