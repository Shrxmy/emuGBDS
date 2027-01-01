# DSi Milestone 3c: FIFO sequencing and live Launcher investigation

## January 2, 2027: DSi Camera, Copy to SD Card and the PictoChat race

Sources consulted: [GBATEK](https://problemkaputt.de/gbatek.htm) (DSi Cameras,
Aptina MT9V113 registers and MCU variables, I2C bus, SD/MMC and NDMA
registers, BIOS CpuFastSet, DS memory timings), dsibrew's CAM_CNT page, and
read-only runtime observation of the supplied firmware and NAND. No emulator
source was read. Copied code: **none**.

### Copy to SD Card

System Settings arms its NDMA channel first, then writes block 0 of a CMD25
with the CPU, then sends the command and leaves the later blocks to the NDMA.
The DATA32 FIFO also requested DMA between commands, so the waiting channel
ran early and its blocks no longer matched the command. The FIFO now requests
DMA only while a command still has blocks to move.

### DSi Camera

The black screen had several causes, each hiding the next:

- CAM_CNT's bits were in the wrong places (overrun, flush, interrupt enables,
  RGB conversion, trimming).
- The app waits for a few camera V-syncs before it starts a transfer. IRQ 25
  only came during one. It now follows the sensor, which has to be awake with
  its parallel output on.
- NDMA mode 11 started with any word in the FIFO. It now waits for a block of
  the line count in CAM_CNT bits 0-3. An unread FIFO sets the overrun flag.
- The I2C addresses A0h/E0h (cameras of another make) answered, so software
  set those up. They now NACK and read FFh, like on a console with the
  Aptina pair.
- The sequencer state (2104h) never reached "capture", and the picture size
  did not follow the sensor's preview and capture contexts. A photo is
  640x480.

Limits: both sensors show the same picture, the frame rate is fixed at 30 Hz
whatever the sensor's clocks say, and gain, exposure and effects are ignored.

### PictoChat: cause found, not fixed

The ARM9 loop at 02326EACh is not a font-slot search, as the older section
below calls it. It walks a ring of 1024 entries at 021150F8h until it finds
one with another ID. Three entries were written, then zeroed, so it never ends.

1. ARM7 sets 02FFF884h to 3 and clears 02000000h-0229FFFFh with CpuFastSet, in
   14 blocks of 30000h bytes with one V-blank wait each, then writes 2.
2. ARM9 never waits for that 2. Five frames after the start it creates its
   heap inside the same range, and its ring entries a few frames later.
3. Here one block takes about 1.1 frames, mostly the word-by-word three
   quarters GBATEK describes, so each pass costs two frames and the whole
   clear 27. The block with the ring is cleared after ARM9 has filled it.

A scratch build that only changed the ARM7's cost of a nonsequential 32-bit
main RAM access (10 cycles, GBATEK's figure for reads) showed how narrow this
is: PictoChat reaches the chat room list with 5, 6 or 7 cycles and fails with
2, 4, 8, 9 and 10. GBATEK has no usable figure for **writes** ("Not yet tested
if writes are faster"). Any of the working values would have been picked to
suit this one app and would change the timing of every DS game, so nothing was
changed. Next step: time a loop of ARM7 STRs to main RAM on a real console,
with and without EXMEMCNT.15, and use what it measures.

### Verification

Release build, scratch copies of the firmware and NAND, sparse 64 MiB SD card:

- Camera: viewfinder, lens start, photo, album, exit to the DSi Menu. An
  earlier build with the same camera code put `DCIM/100NIN02/HNI_0001.JPG` on
  the card, a valid 640x480 JPEG, with both FATs equal.
- Data Management: AQUIA (91 blocks) ends with "Copied.", is listed on the SD
  card, and free blocks go from 495 to 405.
- A version 21 state made inside DSi Camera by the previous build loads, and the
  same camera steps work from there.
- No regressions seen in the DSi Menu, Paper Airplane Chase (gameplay), DSi
  Sound and DS Download Play.

## December 31 NTR handoff and full Home Menu compatibility pass

**Status: DS Download Play boots; PictoChat is still blocked.** The requested
PictoChat room-selection result has not been achieved. All 21 launchable app
tiles were exercised for 2,400 frames each. Eighteen reach usable title/menu
screens, Sudoku reaches a splash then an SD-card initialization failure, and
DSi Shop and PictoChat remain blank. These are boot checks, not full-game,
network, camera-capture or audio-recording compatibility claims.

### Hardware behavior and implementation

Sources consulted: [GBATEK](https://problemkaputt.de/gbatek.htm), SCFG_EXT9/7,
EXMEMCNT.15, DS memory timings, BIOS CpuFastSet and exception state; synthetic
programs; read-only runtime observations of the supplied firmware/NAND and
the existing NDS BIOS files. No upstream emulator implementation was read.
Copied code: **none**. The replacement BIOS instructions are original code
assembled from the documented behavior. License impact: none (MIT).

- SCFG_EXT9 bits 14–15 select the **shared** main-RAM limit. SCFG_EXT7 bits
  7 and 12–15 remain read-only mirrors; the ARM7 write mask stays 93FF0F07h.
  The temporary independent per-CPU RAM-limit workaround was removed. Modes
  0/1 map 4 MiB on both CPUs; mode 2 maps 16 MiB on both. Existing debugger-mode
  open-bus approximations were not expanded in this change.
- Launcher gives ARM7 main-memory priority through EXMEMCNT.15. Its cleanup
  at 03FFF75Ch can still be clearing 026C0000h–027FF000h while uncached ARM9
  code tries to reduce RAM to 4 MiB. Previously that change happened too early
  and the remaining ARM7 writes mirrored onto the NTR binary at 022C0000h.
  The scheduler now runs the priority owner first, records its main-RAM
  accesses, and holds uncached ARM9 instruction fetches while that owner uses
  RAM. Cache hits and ITCM execution remain available. This is a conservative
  **32-ARM7-cycle slice approximation**, not cycle-exact bus arbitration or a
  complete model of data-access/write-buffer contention.
- Replacement BIOS CpuFastSet now runs an original guest ARM routine instead
  of completing a large copy/fill atomically on the host. Transfers therefore
  interleave with the other CPU and interrupts, including the documented NDS
  behavior in which only the first quarter uses eight-word blocks. The exact
  requested word count and ARM7 BIOS-source protections are retained.
  Exception return state uses the small SVC stack; copy temporaries use the
  thread's system stack, avoiding overlap with the IRQ stack during nested
  SWIs. Caller registers and CPSR are restored.
- Save-state version **17** preserves in-progress DSi bus activity. Progressive
  copies naturally retain their remaining work in CPU registers and memory.
  Legacy states without BIOS IDs retain their original 204h replacement-BIOS
  detection boundary, so the larger replacement image does not misidentify
  old states made with real BIOS files.

Synthetic regressions verify ARM7's read-only RAM-limit bits and shared fast/
debug mappings, concurrent cleanup followed by a safe shared RAM-size change,
progressive fills across frames, nested IRQ/SWI register and CPSR restoration,
resuming an in-flight copy from a save state, block-plus-tail copies and exact
lengths, and rejected BIOS/wrapping source ranges.

### PictoChat remaining blocker

Superseded by the January 2, 2027 section at the top.

The earlier ITCM overwrite was downstream of ARM7 clearing an ARM9 heap free
block, not evidence of a bad BL relocation or a decompression table. ARM7's
routine at 037F821Ah calls CpuFastSet at 037FB7FCh to scrub main RAM in
30000h-byte chunks. The free block at 0211C0F8h can be cleared after ARM9
initializes it; failed allocations then pass a null destination to a guest
fill, erasing the IRQ/DMA code mirrored at 01FF8000h. Execution subsequently
falls through into a normal heap header ("HPEX") at 02004000h.

The progressive replacement avoids that early IRQ-handler crash in the final
observed runs, but PictoChat still stalls later in its font-slot search around
02326EACh/02326774h with zeroed slot contents. ARM7 remains alive and waits for
interrupts. A temporary read-only comparison using the existing NDS BIOSes
also reached this later stall. A speculative data-cache-content model did not
resolve it and was removed. No retail-PC patches, forced pointers, synthesized
ready flags, or hardcoded firmware paths remain. Further shared-bus timing/
memory-coherency investigation is needed; **PictoChat is not fixed**.

### Compatibility matrix and local evidence

Inputs are in `build/dsi-launch/compatibility-inputs/`; the reusable local
runner is `build/dsi-launch/run-compatibility.ps1`. It only reads system
images; DSi firmware/NAND guest writes remain in memory. Each case dismisses
Health & Safety, selects the named tile, launches at frame 1050, captures a
boot image at 1700, presses A at 1800, and captures another image at 2400.

| App | Observed result | Frame 2400 |
| --- | --- | --- |
| Nintendo DSi Shop | Blocked: white screens | [PNG](../build/dsi-launch/out/dsi-shop/later.png) |
| Paper Airplane Chase | Gameplay / game over | [PNG](../build/dsi-launch/out/paper-airplane-chase/later.png) |
| Bird & Beans | Gameplay | [PNG](../build/dsi-launch/out/bird-and-beans/later.png) |
| Aura-Aura Climber | Main menu | [PNG](../build/dsi-launch/out/aura-aura-climber/later.png) |
| Art Style: PiCTOBiTS | Main menu | [PNG](../build/dsi-launch/out/pictobits/later.png) |
| Art Style: BOXLIFE | Tutorial selection | [PNG](../build/dsi-launch/out/boxlife/later.png) |
| Art Style: AQUIA | Main menu | [PNG](../build/dsi-launch/out/aquia/later.png) |
| Petit Computer | Home menu | [PNG](../build/dsi-launch/out/petit-computer/later.png) |
| Mario vs. Donkey Kong: Minis March Again! | Owner/guest title menu | [PNG](../build/dsi-launch/out/minis-march-again/later.png) |
| A Kappa's Trail | Interactive manual | [PNG](../build/dsi-launch/out/a-kappas-trail/later.png) |
| Dark Void Zero | Title menu (earlier dust-off prompt also renders) | [PNG](../build/dsi-launch/out/dark-void-zero/later.png) |
| Zelda: Four Swords Anniversary Edition | Begin/help title menu | [PNG](../build/dsi-launch/out/zelda-four-swords/later.png) |
| Cave Story | Story/jukebox/help title menu | [PNG](../build/dsi-launch/out/cave-story/later.png) |
| Mighty Flip Champs! | Stage selection; blank earlier boot frame resolves | [PNG](../build/dsi-launch/out/mighty-flip-champs/later.png) |
| Shantae: Risky's Revenge | Touch-to-start title screen | [PNG](../build/dsi-launch/out/shantae-riskys-revenge/later.png) |
| EA Sudoku | Partial: splash, then SDMMC/card-initialization diagnostic | [PNG](../build/dsi-launch/out/sudoku/later.png) |
| Nintendo DSi Sound | Record / play-music menu | [PNG](../build/dsi-launch/out/dsi-sound/later.png) |
| Nintendo DSi Camera | Calendar / camera / album menu | [PNG](../build/dsi-launch/out/dsi-camera/later.png) |
| System Settings | Settings pages | [PNG](../build/dsi-launch/out/system-settings/later.png) |
| DS Download Play | Clock/calendar and wireless download search | [PNG](../build/dsi-launch/out/ds-download-play/later.png) |
| PictoChat | Blocked: white/gray screens, font-slot loop | [PNG](../build/dsi-launch/out/pictochat/later.png) |

The empty Game Card slot is excluded from the app count. Machine-readable
results, process exit codes, screenshots and the overview are available in
`build/dsi-launch/out/`: `compatibility.csv`, `compatibility.json`,
`run-results.json` and `compatibility-contact-sheet.png`. Exit code zero means
the frame run completed; it does not imply that the guest app booted.
The separate Paper Airplane script also still reaches actual gameplay at
frame 1450 and game over at 1650 (`paper-airplane-start.png` and
`paper-airplane-live.png`).

### Final verification

- Release application, unit-test and real-window UI-test executables rebuilt
  through `cmake --build --preset build-msvc-release`.
- `ctest --test-dir build -C Release --output-on-failure`: **23/23 suites
  passed in 60.60 seconds**, including `unit_dsi`, legacy save-state checks,
  real-window `ui_workflows`, packaging and privacy checks.
- All four DSi inputs match the SHA-256 hashes recorded below. The two NDS
  BIOS files used for the read-only comparison also match their pre-test
  hashes; all six results are in `build/dsi-launch/out/firmware-hashes.json`.
- Temporary trace code, raw retail-memory dumps and diagnostic BIOS switches
  were removed. Reproducible inputs and screenshot evidence remain under
  `build/dsi-launch/`. No remote push was performed.

## December 31 follow-up: Wi-Fi initialization and title launching

Sources consulted: GBATEK's DSi Atheros SDIO/BMI/HTC/WMI tables, BPTWL and
TLNC autoload layout, title-list RAM layout, initial BIOS-to-title handoff,
and NDMA interrupt assignments; runtime observations of the user's supplied
BIOS, firmware and NAND. Copied code: **none**. No upstream emulator source
was consulted. No secret retail keys or executable payloads are embedded;
the ES KeyY and boot tables are read from the supplied BIOS images. The
modcrypt prefix and console-dependent ES KeyX construction are public
hardware-format inputs documented by GBATEK. License impact: none (MIT).

The Atheros card model now provides function-zero CCCR/FBR/CIS, chip/board
identity, BMI memory and register transactions, board-data checksum/MAC,
HTC ready/service negotiation/credits, and WMI regulatory/ready startup.
DSi WMI_READY uses MAC, PHY, padding and version (12 bytes), rather than
the generic AR6K version/ABI/MAC layout. Card interrupts enabled through
TMIO must reach its controller interrupt (IF2.10); the raw DATA1 signal is
separate (IF2.11). Routing only to IF2.11 left the enabled IF2.10 handler
asleep, blocked the SDIO worker waiting for WMI_READY, and stalled WLFIRM.
The corrected route lets the guest complete initialization and write
BPTWL[30h]=13h, with WLFIRM's completion flag equal to one. There are no
guest-PC-specific patches or synthesized PXI replies.

Two additional boot-handoff omissions became visible after that fix:

- ES ticket reads need the console-specific KeyX state and the BIOS-supplied
  KeyY at 0380F010h, plus the documented BIOS table copies in ARM7 WRAM and
  ARM9 ITCM. The guest now authenticates the ES blocks through the existing
  AES implementation.
- Guest title loading needs the public modcrypt KeyX prefix in hardware.
  NDMA completion must raise IF.28–31, not legacy DMA's IF.8–11. The wrong
  bits stranded the ES routine before its final block; the corrected bits
  let it finish normally. Existing cryptographic checks remain in place.

BPTWL[11h]=01h now requests a reset which Core handles between CPU slices.
Warm reset preserves BPTWL registers and the 02000000h–020003FFh launch
parameters. The direct-title boot path checks BPTWL[70h], TLNC magic,
length, CRC16 and IsValid, resolves the requested installed title's TMD
boot-content index, resets hardware, and boots that executable. Invalid
autoload data selects Launcher; unsupported cartridge/landing autoload
types report an explicit error in direct-title mode. Firmware boot mode
re-enters the supplied bootloader with the parameters preserved. The
documented installed-title list and flags at 02FFD800h are now populated
from NAND metadata. State version 16 records SDIO transport and pending
reset state; older layouts initialize the new peripheral state on load.

Synthetic tests cover BMI/HTC/WMI, interrupt routing, deterministic SDIO
state restoration, BPTWL reset strobes, TLNC validation, BIOS table copying,
modcrypt boot state, title-list handoff and launching a second original
NAND executable through BPTWL/TLNC, including invalid-CRC return to Launcher.
Live verification boots Paper Airplane Chase from its Home Menu icon using
the guest's own loading path. This path starts the title without issuing a
BPTWL force-reset strobe; the BPTWL/TLNC path is verified separately with
synthetic executables. The Wi-Fi model covers control-plane initialization;
association, network scanning and multiplayer traffic are not implemented.

Clean Release verification:

- The headless input script in `build/dsi-launch/launch.txt` selects Paper
  Airplane Chase (`000300044b414d45`) in Home Menu and starts an Endless run.
  The cleaned `emugbds_dev.exe` completed **1,650 frames** without errors.
- PNG evidence in `build/dsi-launch/out/`: `home-menu-paper-selected.png`
  (frame 570), `paper-airplane-title.png` (frame 1200, 22 colors),
  `paper-airplane-start.png` (frame 1450, active gameplay, 28 colors), and
  `paper-airplane-live.png` (frame 1650, game over, 30 colors).
- `emugbds.exe`, `emugbds_tests.exe`, `emugbds_ui_tests.exe`, and
  `emugbds_dsi_smoke.exe` rebuilt successfully. The standard executable was
  unlocked. The temporary development executable and raw memory/trace dumps
  were deleted. `git diff --check` passes.
- All four protected firmware images still match the SHA-256 hashes in
  the original verification section below. Their files were only read.
- `ctest --test-dir build -C Release --output-on-failure`: **23/23 suites
  passed** in **101.80 seconds**, including `unit_dsi`, the real-window
  `ui_workflows`, packaging, privacy and compatibility checks.

## Provenance and behavior note

Sources consulted: [GBATEK](https://problemkaputt.de/gbatek.htm), DSi NDMA,
AES_CNT/AES_BLKCNT, SD_DATA32_IRQ/FIFO/block lengths, and DSi Main RAM boot
handoff tables; existing project interfaces, synthetic tests, and read-only
observations of the supplied Launcher in `emugbds_dsi_smoke`. No upstream
emulator implementation was consulted. Copied code: **none**. License impact:
none; new project-owned code remains MIT.

Behavior established before implementation: a peripheral DMA request is a
level and may precede channel enable. SD retains unread sector bytes across
smaller NDMA logical blocks. The full-FIFO RX32RDY interrupt is a separate
edge, automatically cleared when the FIFO ceases to be full; enabling an
already pending DATA32 IRQ does not synthesize an edge. AES DMA thresholds
express available input capacity and output occupancy. Transfers between
peripheral FIFOs must respect both endpoints' readiness. Direct NAND title
boot must provide the documented card identification and configuration
fields, including CSD read block length, before guest drivers reuse the
firmware's eMMC handle.

## Implementation

Hardware-triggered NDMA now services pending FIFO requests when software arms
the channel. SD DMA readiness remains asserted while a sector has unread
bytes, independently of RX32RDY's full-FIFO flag. NDMA checks readiness of
both FIFO endpoints to avoid draining SD into a backpressured AES engine.
The existing AES DMA size calculations match GBATEK and were retained.

The direct-title handoff now includes the same synthesized CSD returned by
CMD9, a ready byte-addressed OCR, and the documented dummy four-bit MMC SCR.
The CID handoff now uses the same 120-bit, CRC-omitted, zero-padded form as
TMIO responses. These changes are confined to DSi code paths.

Synthetic streaming coverage exercises three encrypted sectors through SD,
NDMA, AES and output NDMA into RAM, across all sixteen input/output DMA size
combinations, SD and AES input trigger modes, pending FIFO data before channel
enable, split halfword CNT writes, output backpressure, exact plaintext,
FIFO drainage, completion IRQs and hardware counters. Boot-handoff tests
compare the CSD with CMD9 and check CID layout, block length, OCR and SCR.

## Live investigation and verification

Verified on Release builds inside `build/` (`git diff --check` clean, temporary
instrumentation removed):

- **CTest**: 23/23 suites passed, including `unit_dsi` (`TestSdAesStreaming`
  covering all 16 SD/AES DMA threshold combinations plus CSD/CID/OCR/SCR and
  KeyY regeneration checks) and real-window `ui_workflows`.
- **Direct Launcher smoke (`emugbds_dsi_smoke --direct-launcher --frames 90`)**:
  - Discovered and booted USA Launcher `00030017484e4145`
    (`/title/00030017/484e4145/content/00000002.app`, 3,470 host FAT16 reads).
  - Guest eMMC/NDMA/AES pipeline completed **2,854 guest NAND sector reads**,
    **260 hardware AES operations**, and live I2C polling with **zero**
    unmapped ARM9/ARM7 I/O reads or writes.
  - Resolved two direct-boot handoff gaps discovered during retail bring-up
    (both clean-room per GBATEK, zero hardcoded keys):
    1. Copying the eight 128-byte RSA-1024 public keys from the user's supplied
       `biosdsi9.bin` (`0x87F4..0x8BF3`) into ARM9 ITCM (`0x01FFC400..0x01FFC7FF`)
       cleared the `HNCA` (`0003000f/484e4341` Wi-Fi firmware) verification
       failure (`RED FATAL 0000000000000040`).
    2. Writing `AppFileName` (`"nand:/title/00030017/484e4145/content/00000002.app"`)
       into the ARM7 Device List at `header[0x1D4] + 0x3C0` allowed Launcher to
       mount its own `rom:` NitroFS archive (`rom:/layout/cmn/logodemo.szs`).
  - `TWLCFG0.dat`/`TWLCFG1.dat` settings handoff (`0x02000400`) was also added
    to `DsiNandFs::ReadSystemSettings` and `Core::DirectBootTwlTitle`.
  - **Live result (`emugbds.exe --dsi-menu`)**: boots cleanly to the Nintendo
    DSi Health & Safety screen (`distinct frame colors=26`) and, after a
    touchscreen tap, enters the live retail Nintendo DSi Home Menu with all
    installed icons and UI rendered (`distinct frame colors=93`, zero unmapped
    I/O).
- **Pokemon Black disposable copy (`--nds`, 900 frames)**:
  - Stripped-TWL fallback ran 900 frames cleanly (`distinct frame colors=527`,
    zero unmapped I/O).
- **Protected file integrity**: all four files in
  `D:\Emulators\Nintendo DS\Firmware\` matched their before/after SHA-256
  hashes byte-for-byte:
  - `biosdsi7.bin`: `2946281E730E71F7CAFDB125F5CB60FED944CA5D610EE1E082C441B602B5F4E2`
  - `biosdsi9.bin`: `47538922A8E8A8E79B922FF1203863EF5C40D9C54656A8D2C89C56ECE52029CE`
  - `dsifirmware.bin`: `A52E281C4DFC8F2DA61E7A193D0F40E15EFF6F6142BA80BF48FFE755624E2017`
  - `dsinand.bin`: `EB8960711BB99C11D1C92DE195C29C8E1BF927E8E1A5D134155FD69A9A11134E`
