# Releases

A release publishes standalone zips and matching `.sha256` checksums on GitHub for Windows, Linux, and macOS:

- `emuGBDS-<version>-windows-x64.zip` (+ `.sha256`)
- `emuGBDS-<version>-linux-x64.zip` (+ `.sha256`)
- `emuGBDS-<version>-macos-arm64.zip` (+ `.sha256`)

emuGBDS never looks for new versions and does not install them. Players download the zip for their platform themselves.

## By Pushing a Tag

Pushing a tag `v<version>` runs [release.yml](../.github/workflows/release.yml): it builds, tests, packages, and checks all three
platforms (`windows-2022`, `ubuntu-latest`, and `macos-latest`) in parallel, then **publishes** the release once every platform passes,
with the `## <version>` section of `CHANGELOG.md` as its notes. The version in `CMakeLists.txt` has to match the tag; `v0.9.1-beta.1`
makes a prerelease. Run again for the same tag, it replaces the notes and all six release files.

GitHub has no games to train a PGO profile with, so the CI Windows build is slower than one made locally with `build-release.ps1`. To
offer a PGO Windows build instead, wait until the workflow finishes, then replace **both** Windows files on the release page.

## By Hand

1. Set the version in `CMakeLists.txt`, and give `CHANGELOG.md` a section `## <version>`.
2. Run the checks in [WORKFLOW.md](WORKFLOW.md). Commit everything.
3. Build, test and package:

   ```powershell
   .\tools\setup-sdl3.ps1
   .\tools\build-release.ps1
   ```

   It needs PowerShell 7.4 or later, and games in `roms\` to train the profile with. It only starts from a clean checkout, with no changed
   and no new files, and with static SDL3 3.4.22 built from the source archive pinned in `tools/release.psm1`. It stops if the checkout is at another commit
   when it is done. The zip and its `.sha256` are then in `build\pgo`. Write down the commit it prints.

   Running `cpack` by hand also makes a zip with a release's name. That is **not a release**: it may come from changed files,
   without the profile and without the tests. It has no `.sha256`. (The workflow does use `cpack`, on a fresh checkout and after the tests.)
4. Unpack the zip on another PC, or at least in an empty folder, and play a GBA and a DS game.
5. Create a **draft** release on GitHub with the tag `v<version>` on the commit from step 3. Upload both files, unchanged.
6. Download both from the draft into an empty folder and check them, from a clean checkout of the same commit:

   ```powershell
   .\tools\check-package.ps1 -Package <zip>
   ```

7. Publish it as the latest release.

A prerelease: `build-release.ps1 -Prerelease beta.1` makes `0.7.0-beta.1`. Its changelog section is `## 0.7.0-beta.1`, its tag
`v0.7.0-beta.1`. Tick "Set as a pre-release" on GitHub.

To withdraw a release, make the one before it the latest again and say why in the notes of the withdrawn one. Better, publish a fixed
version with a higher number. No copy learns of either by itself.

## Windows code signing

The [SignPath Foundation](https://signpath.org/) offers free Authenticode signing to qualifying open-source projects. Review the
[eligibility and signing requirements](https://signpath.org/terms) before applying. Once approved, submit the Release executable from
GitHub Actions for signing, verify it with `Get-AuthenticodeSignature`, then package the signed executable and generate the zip checksum.
Signing identifies the publisher and can reduce SmartScreen warnings as the release gains reputation. Windows may still warn about new
downloads. See [Microsoft's Windows code signing guidance](https://learn.microsoft.com/en-us/windows/apps/package-and-deploy/code-signing-options).

## What check-package.ps1 Checks

- The file's name (`emuGBDS-<version>-<platform>.zip`), and that its version matches the checkout and the binary inside (`MZ` PE on Windows, ELF on Linux, Mach-O on macOS).
- The exact five files: `emugbds.exe` (or `emugbds` on Linux/macOS), `LICENSE`, `THIRD_PARTY_NOTICES.md`, `licenses/imgui-LICENSE.txt`, and
  `licenses/SDL3-LICENSE.txt`. SDL3 is linked statically on every platform; runtime DLLs and loose shader files are excluded. Anything else, missing, empty, twice or outside the package's folder is refused. A new file needs a line in the script.
- Every text and license against the checkout.
- At most 64 MB for the zip and for each file, and 256 MB unpacked.
- The `.sha256`: one line, `<hash>  <file name>`, as `sha256sum -c` reads it.

It cannot tell what `emugbds.exe` was built from: for that, trust the PC that built it. The checksum finds damaged downloads. It is no
proof of who made them, because whoever can replace the zip on GitHub can replace the checksum too. Keep two-factor login on for the GitHub account.

For another SDL3, update its source version and archive hash in `tools/release.psm1`, rebuild with `tools/setup-sdl3.ps1`, and update the checked-in SDL3 headers and license.
`tool_package` (`tests/PackageTest.ps1`) tries all of this on made-up packages and in a repository of its own.
