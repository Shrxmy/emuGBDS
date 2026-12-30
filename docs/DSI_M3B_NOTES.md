# DSi Milestone 3b: explicit title direct boot and read-only TWLN

## Scope and provenance

This implements a separate, explicit executable direct-boot path, analogous to
the existing DS cartridge direct boot. It is not a replacement for Stage-1 or
Stage-2, does not change `HleDsiStage1`, and does not implement RSA verification.
The original firmware boot path retains its existing missing-material diagnostic.

Sources consulted: [GBATEK](https://problemkaputt.de/gbatek.htm), DSi SD/MMC
Filesystem, DSi Cartridge Header, BIOS RAM Usage / DSi Main RAM, and SCFG;
[Microsoft FAT specification 1.03](https://www.pcjs.org/documents/papers/microsoft/MS_FAT_OVERVIEW_103-2000-12-06.pdf),
BPB, FAT type determination, directory entries and FAT16 cluster chains;
the existing project interfaces, synthetic tests, and read-only observations of
user-provided inputs. No upstream emulator implementation was consulted.
Copied code: **none**. License impact: none; new project code remains MIT.
No BIOS, commercial executable, console identity, or recovered secret is included.

Behavior note used for the original implementation: locate MBR partition zero,
validate its FAT16 BPB and metadata bounds, read short directory names and follow
bounded FAT chains. Locate Launcher under its title category and select the TMD
record whose content index matches the boot index. Pass that file in memory to
the same executable loader as Slot-1; add only documented installed-title handoff
fields. Cartridge filler detection occurs before modcrypt or extension loading.

## Implementation and limits

`DsiNandFs` uses only `ReadDecryptedSector`; no writable backing-file handle or
host extraction is introduced. It supports 512-byte NAND sectors, ASCII
case-insensitive 8.3 names, root and cluster directories, fragmented files,
deleted/LFN/volume-entry filtering, FAT16 cluster classification, reserved/bad
cluster checks, cycles and premature EOF. Files have a 64 MiB host resource limit; directory listings have a 65,536-entry limit.
Other logical sector sizes and long filenames are rejected/unsupported.
The first FAT is authoritative; this reader does not repair inconsistent media.

Launcher selection uses the big-endian TMD content count, record ID and boot
content index. If no TMD exists, a sorted `.app` candidate is used. A present but
malformed TMD or missing referenced boot content fails explicitly.
Both HWINFO files are optional. The executable stays in host memory only while
loading; its hash identifies NAND-title save states. No DS state bytes change.
DS remains the default and allocates no additional filesystem/title objects.

`Core::BootDsiMenuDirect` discovers Launcher; `LoadNandTitle(path)` chooses another
TWLN executable. Selection survives reset; loading a cartridge clears it.
`emugbds_dsi_smoke --direct-launcher` (also `--boot-nand-launcher`) selects this
path explicitly. The normal firmware boot path remains available without it.
Host FAT16 sector reads are printed separately from guest SD/MMC controller
traffic, so title loading cannot be mistaken for guest NAND driver activity.

The shared loader applies the existing modcrypt and MBK behavior, SCFG, BIOS
locks, full/short headers, settings, and both CPU entrypoints. Installed titles
may omit the optional ARM9i/ARM7i extensions, while Slot-1 TWL dumps require them.
For enhanced cartridges only, absent/out-of-range/zero/FF extensions or matching
32-byte extension prefixes select NTR loading and the 4 MiB mirror with the NTR
clock. DSi-only cartridges fail explicitly instead of falling back. NTR selection
sets the separate NTR BIOS mode in SCFG_ROM and uses the project's existing NTR
BIOS replacement; it must not execute the supplied TWL BIOS's incompatible
exception handlers. SCFG is locked in NTR mode. This applies only in DSi mode;
the existing DS loader and DS serialization branches are unchanged.

Two requested RAM locations conflict with GBATEK: `02FFFC00h` is the cartridge ID,
not the eMMC CID, which belongs at `02FFD7BCh`. `02FFF000h` is scratch/unknown RAM;
the documented HWINFO_N payload belongs at `02000600h`, while HWINFO_S entries
belong at `02FFFD68h`. The implementation follows these documented locations,
rather than overwriting unrelated fields. No speculative scratch-pointer values
or fabricated BIOS keys are installed.

## Verification

Scratch output is confined to `C:\emugbds-v070-dsi-m3b`; the project version
remains 0.6.1. `HleDsiStage1` was compared directly with HEAD and is byte-for-byte
unchanged as source text.

Synthetic coverage includes encrypted MBR/BPB/FAT16, fragmented file chains,
case-insensitive paths, TMD boot-index selection and fallback, malformed TMD,
cycle/bad/truncated chains, unsupported BPB, both HWINFO files, NAND title
execution on both CPUs, a legitimate zero-filled NAND extension, slot-3 normal
key functionality, 16 MiB/clock/SCFG handoff, selected eMMC transfer state and
save-state round trips. Six enhanced-cartridge damage variants exercise NTR
fallback with supplied sentinel TWL BIOSes and both CPU programs, and each
variant is also rejected as a DSi-only cartridge. LCD readiness and MMC/SD
probe distinctions have direct register coverage.

### Live observations and fixes

The supplied NAND contains Launcher title **00030017484e4145**, selected from
`/title/00030017/484e4145/content/00000002.app` by its TMD. Host FAT16 loading
consumed **3,470 sectors** (reported separately from guest controller traffic).
Its ARM9i descriptor points at 00135C00h with size 4; those four zero bytes are
legitimate installed-title data. ARM7i is at 00139C00h with size 000644E4h.
Cartridge filler detection must not reject this installed executable.
The executable starts at ARM9 02680A50h and ARM7 02280200h.

The first 600-frame executable run stalled ARM7 at 03758008h polling DISPSTAT
bit6 while ARM9 waited for startup synchronization. GBATEK explicitly documents
this as DSi LCD initialization readiness. Our LCD has no asynchronous startup
latency, so the DSi-only read now reports ready on both CPUs; writes cannot
change the flag, and DS continues to read zero. This advanced Launcher into
its SD/MMC and AES drivers.

The next 600-frame run reached one guest NAND sector read and one AES engine
start, with zero I2C traffic and no unmapped I/O. ARM7 eventually polled AES busy
at 037BADE4h while ARM9 waited in its runtime BIOS delay loop at FFFF0238h.
This is execution progress, not a successful system-menu boot.

Temporary register-write tracing then observed an explicit SD CMD8 probe
(`0408h`) incorrectly starting an MMC EXT_CSD data transfer, followed by an SD
APP_CMD/ACMD41 path on the eMMC backend. The backend now rejects that manual
SD probe and the unsupported SD prefix; normal MMC EXT_CSD remains supported.
Direct title boot also leaves the controller selected in transfer state with
RCA=1, matching its documented RAM boot handle. None of these changes forces
an interrupt, completes a guest transfer without data, or patches guest code.

At 180 frames the trace has SD_DATA32_IRQ=0B02h (full input FIFO with RX interrupt
enabled) and AES_CNT=A000C000h (busy, both AES FIFOs empty). The programmed
NDMA1 source/destination are 0400490Ch/04004408h, logical length 10h words,
control 10004800h with enable clear. Temporary tracing found its programmed
control write 10004810h and no NDMA execution before the stall. Resolving the
controller IRQ/driver sequencing and initial handoff data still needs work;
there is no evidence yet of a working NAND filesystem in guest software.
Temporary instrumentation was removed; smoke retains only final register
snapshots. No guessed completion flags, title-specific patches, or BIOS keys
were supplied.

### Final Release verification

Build commands (Visual Studio 2022 / MSVC 19.44):

```powershell
cmake -S . -B C:\emugbds-v070-dsi-m3b -G "Visual Studio 17 2022" -A x64
cmake --build C:\emugbds-v070-dsi-m3b --config Release --parallel 4
ctest --test-dir C:\emugbds-v070-dsi-m3b -C Release --output-on-failure -j 4
```

Release build passed. **23/23 CTest suites passed**, total **47.63 seconds**,
including real-window `ui_workflows` (**42.30 seconds**) and the expanded
18-test `unit_dsi` suite (**5.30 seconds**). Existing DS/GBA/GB suites passed.
No version or DS save-state layout change was made.

Both final smokes used the original read-only files under
`D:\Emulators\Nintendo DS\Firmware` with `--bios9 biosdsi9.bin`,
`--bios7 biosdsi7.bin`, `--firmware dsifirmware.bin`, and `--nand dsinand.bin`
(all arguments were absolute paths). Both in-memory save switches were set
before configuration and loading. Only the scratch copy of Pokemon Black was
passed to `--nds`.

| Final smoke | Executed frames | ARM9 PC | ARM7 PC | Guest NAND sectors | AES starts | I2C transfers | Distinct colors |
| --- | ---: | --- | --- | ---: | ---: | ---: | ---: |
| `--direct-launcher` | 1200 | `FFFF0238` | `037BADF0` | 1 | 1 | 0 | **1** |
| `--nds C:\emugbds-v070-dsi-m3b\Pokemon_Black_Version.nds` | 900 | `02083574` | `000000B0` | 0 | 0 | 0 | **527** |

Both returned exit 0: interpreter execution completed, not necessarily a
successful title boot. **Launcher remains black and is not interactive.**
Pokemon Black now reaches colorful nonblank output through NTR fallback;
this is a smoke result, not an assertion of complete gameplay compatibility.
All four unmapped-I/O summaries (each CPU's reads and writes) were **none**
for both final smokes. The first run also reported the exact title/path and
3,470 host FAT16 sector reads shown above.

At the final Launcher snapshot, AES_CNT remained `A000C000`, NDMA1 control
remained `10004800` (disabled), and DATA32_IRQ was `0802` after the software's
retry/reset activity. TMIO's last command was CMD13, its response `00000900`.
This differs from the earlier full-FIFO snapshot; it does not prove that a
sector was successfully decrypted or consumed by the guest filesystem.
SCFG_ROM was `0101`, SCFG_EXT9 `8307B100`, and SCFG_EXT7 `93FFBB06`.
The Pokemon run had selected NTR ROM modes (`SCFG_ROM=0703`) and hidden/locked
SCFG_EXT registers; both CPUs used the existing NTR BIOS replacement.

Both commands wrote 256x384 P6 PPM snapshots to the scratch directory
(`launcher-final.ppm` and `pokemon-final.ppm`, **294,927 bytes each**). They
were removed with the scratch build after recording these results, as required.
No commercial executable was extracted to disk.

### Input integrity and cleanup

SHA-256 was computed before any smoke and after all final runs. All five
comparisons were **byte-exact matches**:

| Original input | Before and after SHA-256 |
| --- | --- |
| `biosdsi7.bin` | `2946281E730E71F7CAFDB125F5CB60FED944CA5D610EE1E082C441B602B5F4E2` |
| `biosdsi9.bin` | `47538922A8E8A8E79B922FF1203863EF5C40D9C54656A8D2C89C56ECE52029CE` |
| `dsifirmware.bin` | `A52E281C4DFC8F2DA61E7A193D0F40E15EFF6F6142BA80BF48FFE755624E2017` |
| `dsinand.bin` | `EB8960711BB99C11D1C92DE195C29C8E1BF927E8E1A5D134155FD69A9A11134E` |
| `roms/Pokemon_Black_Version.nds` | `2E40416B8E8183D936084C7BE0ADEAAB4FA3F786A68F90D7291AB77D340F0C1D` |

The firmware directory retained exactly its original seven filenames; no
`.sav` or `.rtc` exists there. NAND backing access remains `std::ifstream`;
guest writes continue to use only the existing volatile sector overlay.
No writes targeted the protected ROM/BIOS/system-file directories or
`build\Release`. `git diff --check` passed. The scratch build directory
`C:\emugbds-v070-dsi-m3b` was deleted after verification. All source changes
remain **uncommitted** on `feature/v0.7.0`, based on `c94b904`.

## Milestone 4 follow-up

- Resolve the observed SD/MMC receive IRQ, FIFO and NDMA sequencing with
  synthetic reproductions and controller traces. Keep data-ready IRQ edge
  semantics accurate; simply forcing pending interrupts would hide the bug.
- Complete and validate the full installed-title boot handoff, including CSD,
  OCR/SCR fields and TWLCFG settings, against documented layouts and actual
  runtime accesses. The current structure does not supply BIOS secret tables
  or the full firmware initialization environment.
- Validate guest NAND decryption/file access before claiming System Menu
  compatibility. I2C, RTC, SPI, SDIO and sound bring-up still require real
  observations after this earlier blocker is cleared.
- Expose explicit title direct boot separately from original BIOS/firmware
  boot in frontend and CLI work. Preserve the existing Stage-1 diagnostic,
  DS default, read-only NAND backing and in-memory smoke saves.
- Keep Launcher compatibility labeled experimental. Verify sustained DS/GBA/GB
  gameplay and DSi save/reset behavior during the later integration milestone.

