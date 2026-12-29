# Releases and Updates

Installed copies update themselves from the GitHub releases of `Shrxmy/emuGBDS`. They trust one thing: the keys in
`host/update-key.txt`, which are compiled into the program. GitHub, the network and the file names only have to deliver.
[UPDATE_SECURITY.md](UPDATE_SECURITY.md) says what that protects from, and what not.

## Once: the Signing Keys

A release needs signatures from **two of three keys**. Each key has its own holder and its own PC, and no step ever asks for two.
Without exactly three public keys, builds never update themselves and nothing can be packaged or signed. The previous
single-key package must stay unpublished.

Do this yourself. No tool, CI job, chat or AI assistant should see a private key or a passphrase.

1. **Make the keys.** Each holder runs this on their own PC, best an offline one, with PowerShell 7.4 or later, and sends only the public line:

   ```powershell
   .\tools\new-update-key.ps1 -KeyFile E:\keys\mine.pem
   ```

   Use a different passphrase for each. The third key is the spare: it is stored offline, away from the two that are used. Give each
   key a backup copy in another place, with its passphrase kept separately. Only count a key that exists already if you know where it has been.
2. **Trust them.** Put exactly the three public lines into `host/update-key.txt`, and the same three into `host/update-key-history.txt`:
   `trusted 0.6.0 <key> <key> <key>`. Compare the lines with the holders by phone or in person: a key swapped on the way would be trusted as well.
3. **Prove them.** This shows that every private key exists and opens, without bringing them together:

   ```powershell
   .\tools\prove-update-keys.ps1 -Ask -Folder F:\proof                              # anywhere
   .\tools\prove-update-keys.ps1 -Answer -Folder F:\proof -KeyFile E:\keys\mine.pem  # each holder, the spare too
   .\tools\prove-update-keys.ps1 -Check -Folder F:\proof                            # anywhere
   ```

   Then once more in a new folder with the **backup copies**. Repeat it once a year and after every key change.

One person can hold all three keys on separate PCs or offline media. That still protects from one infected PC. It does not
protect from that person's own mistakes: for that, somebody else has to hold a key.

## When a Key Changes

Copies that are installed trust the keys they were built with until they are updated. A new release therefore has to be signed for the
old keys and for the new ones. A signature line can have up to eight signatures, and each copy counts only the keys it knows. TUF
replaces its root keys the same way. `sign-release.ps1` counts for every `trusted` line of the history and stops if one of them comes up short.

| What happened | What to do |
| --- | --- |
| One key lost or stolen (B of A, B, C) | New key D. `update-key.txt`: A, C, D. In the history add `trusted <new version> A C D` and `retired B`. Sign with A and C: old and new copies accept that |
| Later another change (A, D, E) | Add the line and `retired C`. Sign with A, C **and** D. A retired key that is safe still signs for old copies, so keep it until its line is gone |
| Two keys lost | Old copies cannot be updated any more. Make new keys, remove the `trusted` lines that nobody can sign for, and ask players to download the new version by hand |
| Two keys stolen | Whoever has them can sign updates for old copies, and nothing can call that back. Say so publicly, take the release down, check the GitHub account, and publish a version with three new keys to download by hand |

A stolen key is replaced at once, not at the next convenient release: until then one more is enough. After any change, run
`prove-update-keys.ps1` again. A retired key never comes back; the script refuses it.

## Each Release

1. Set the version in `CMakeLists.txt`. In `CHANGELOG.md`, rename `## Unreleased` to `## <version>`: this section becomes
   the text in the notification.
2. Run the checks in [WORKFLOW.md](WORKFLOW.md), including `python tools/update-test.py`. Commit everything.
3. Build, test, package and prepare the update information:

   ```powershell
   .\tools\build-release.ps1
   ```

   It only starts from a clean checkout, with no changed and no new files, and with the `SDL2.dll` and `SDL2.lib` of the archive that CI uses.
   It writes `emugbds-update.unsigned.txt` next to the zip and prints the commit and the zip's SHA-256. Nothing is signed yet, and no key is on this PC.
   Running `cpack` by hand also makes a zip with a release's name. That is **not a release**: it may come from changed files, without the profile
   and without the tests. Never sign or publish one.
   To prepare a zip again: `.\tools\sign-release.ps1 -Prepare -Package <zip>`. It is good for 180 days (`-ValidDays`, at most 365).
4. **Two holders sign, each on their own PC.** Each needs PowerShell 7.4 and their own checkout of the release commit (not the one from the build PC),
   the zip and the unsigned file, on a stick. The commit and the SHA-256 have to come another way: by phone, or read off the build PC's screen.

   ```powershell
   .\tools\sign-release.ps1 -Sign -Package F:\emuGBDS-0.6.1-windows-x64.zip -Sha256 <64 digits> -KeyFile E:\keys\mine.pem
   ```

   The script works out the update information from the zip by itself. It stops if

   - the signer's checkout is not clean, or not at the commit in the unsigned file, or one byte of that file differs;
   - the program is another version, a test build or has other keys;
   - `SDL2.dll` is not the SDL project's own, or a text or license is not the one of the checkout;
   - there is a file the updater would not install, an empty one, or more than its limits: 64 files, 64 MB for the zip and for each file, 256 MB unpacked.

   Nothing can compare `emugbds.exe` with the source: the commit is what the build PC says it built. The script shows what will be signed and asks for the
   version. Before typing it, look at the commit, and start the zip on another PC. The result is a small `.sig` file: only that goes back.
5. **Combine.** Put the `.sig` files next to the zip on any PC with a clean checkout of the release commit, no key needed:

   ```powershell
   .\tools\sign-release.ps1 -Combine -Package <zip>
   ```

   It writes `emugbds-update.txt` only if two different keys signed exactly this zip, for every key set in use.
6. Create a **draft** release with the tag `v<version>`. Upload both files, unchanged:
   `emuGBDS-<version>-windows-x64.zip` and `emugbds-update.txt`.
7. Download both files from the draft into an empty folder and check them, from the same checkout and online:

   ```powershell
   .\tools\sign-release.ps1 -Verify -Package <zip>
   ```

   It also downloads the `emugbds-update.txt` of the latest release. Installed copies refuse a stable one that was issued earlier than one they have
   seen, so the script does too. If there has never been one, which is only so for the first stable release with updates, add `-FirstRelease`. If it was taken
   down, add `-Published <the copy you kept>`. Do this right before publishing: what is published may have changed since.
8. Publish it as the latest release. From then on it is offered. Without `emugbds-update.txt` it is not.
9. Start the version before it, choose Check Now in Settings > General, and update.

**The first live update.** The first release with an updater has no earlier version that could update to it, so step 9 begins with the release after it.
Copies do not see drafts, so trying it on GitHub means publishing to every player. Do that only when the maintainer has said so for that very release, not as part of
testing. Until then `tools/update-test.py`, which never leaves this PC, is the rehearsal, and updating from GitHub itself counts as untested.

A prerelease: `build-release.ps1 -Prerelease beta.1` makes `0.7.0-beta.1`. Its changelog section is `## 0.7.0-beta.1`, its tag
`v0.7.0-beta.1`. Tick "Set as a pre-release" on GitHub. Only people with Include prereleases see it, and the
final `0.7.0` counts as newer.

**While a release is the latest**, have its zip signed again (steps 3 to 7, starting with `-Prepare`) before the signature expires, and replace `emugbds-update.txt`. Do this from a
clean checkout of its tag, since the scripts compare the commit, the keys and the texts. Nothing else changes, and nobody is offered anything new.

## Withdrawing a Release

1. **Keep a copy** of its `emugbds-update.txt`: `-Verify` needs its date later.
2. **Delete `emugbds-update.txt` from the withdrawn release**, whatever else you do. Making another release the latest is not enough: copies with
   Include prereleases look for the highest version in the list, and would go on installing the withdrawn one from there. This holds for stable
   releases and prereleases. From now on nobody is offered it. If it was the latest, Check Now reports an error until step 3 is done.
3. **Better: publish a fixed version with a higher number**, signed as usual. Only that reaches everybody. Copies that have installed the withdrawn release
   never go back to a lower version. Run `-Verify` with `-Published <the copy>`.
4. **Until then**, if the withdrawn release was the latest, you can make the one before it the latest again. That only stops the error; it repairs nobody's copy.
   It needs new signatures, because copies that saw the withdrawn one refuse older information:
   - Check out its tag, download its zip, and go through steps 3 to 7, starting with `-Prepare`. Verify with `-Published <the copy>`, then replace its `emugbds-update.txt`
     and make it the latest.
   - The signatures have to do for **every key set in the current history**, not only for those the old tag knows. Copies on the withdrawn release
     have its keys. The scripts of the old tag cannot check that. After one key change, sign with the two keys that are in both sets (A and C in the table above).
     If no two keys are in all sets, this way is closed: publish the higher version.
   - A release from before there were updates (0.5.1 and older) cannot be signed this way. Then, too, only the higher version helps.

## emugbds-update.txt

UTF-8 lines. Two to eight signatures, all ECDSA P-256 with SHA-256 over every byte before their line, r then s in hex. At least two of the three
keys a copy trusts have to be among them. Signatures of keys it does not know count for nothing.

```text
emugbds-update 1
platform=windows-x64
version=0.6.1
issued=<when it was signed, seconds since 1970>
expires=<until when it is believed, at most 366 days later>
size=<bytes of the zip>
sha256=<of the zip>
commit=<40 hex digits: what it was built from, for the signers>
file=<sha256> <bytes> emugbds.exe
note=<a line of the changelog>
signature=<128 hex digits> <128 hex digits> ...
```

Unknown keys are ignored, so later versions can add some. `AllowedPath` (`host/src/update/Manifest.cpp`) limits `file` to
`emugbds.exe`, `*.dll`, the five text files including PRIVACY.md and `licenses/*.txt`. A release that needs another kind of file has to widen that rule
one version ahead. `sign-release.ps1` only lets through the files it can compare with the checkout, so any new one needs a line there as well. For another
SDL2, change the archive in `.github/workflows/ci.yml` and the hashes in `tools/update-signing.psm1` together.

## What Happens on the PC

1. **Looking.** On the start page, if the last successful look is a day (week, month) old. Stable:
   `releases/latest/download/emugbds-update.txt`. With prereleases: GitHub's API for the list, then the file of the highest
   version if it is newer, else the stable one. Expired information, and stable information older than what this PC has seen, is refused. The request carries the user agent `emuGBDS` and nothing else. Offline is not reported. A game that is opened stops it.
2. **Downloading.** Into `emugbds-update/` next to the program: the zip is compared with size and hash, unpacked, and every file
   compared again.
3. **Installing**, after Download & Restart or Install & Restart. A copy of the old program waits until the window is closed, checks
   the signature, its date, the version and the files once more, copies the old files to `backup/`, writes `journal`, and replaces one
   file at a time, `emugbds.exe` last. Then the new one has to say its version.
4. **Starting.** The new version deletes the journal and the backup once its window has drawn.

If the PC goes off in step 3, or the new version ends before step 4 is done, the next start puts the old files back and says so.
A version that did not start is then only offered when asked for. The journal and backup are read by the other version, so their form must stay.

Files that a new version no longer has are left where they are. The program is not signed with Authenticode, so Windows may
still warn about a zip that was downloaded with a browser.

## Testing

`tool_signing` (`tests/SigningTest.ps1`) goes through the steps above with keys made for the run: tampered packages and information, one key
used twice, key changes and the proof. It does a real release as well, in a repository made for the run, where only the prompts and the download are stand-ins: changed
checkouts, other commits, foreign files and what is published already. `unit_update` covers versions, signatures, distinct signers, dates, paths, cut-short installations and refusals. `ui_workflows` covers the settings and the
notification. `tools/update-test.py` builds a 0.6.0 and a 0.6.1 that trust three keys made for that run, signs them the same way, and starts a server on `127.0.0.1`,
and updates real windows with damaged, forged, expired, replayed, endless and interrupted updates in between, and a change of two keys. Such builds are called
`UPDATE TEST` in their title and `--version`. They only talk to this PC, and `sign-release.ps1` refuses them for a real release.
With `-PublicKeyFile`, which is how they are signed, it skips what they cannot meet: the clean checkout and its commit, the comparison of texts and `SDL2.dll`, and the download
of what is published. The limits hold for them too.
