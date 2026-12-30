# DSi Milestone 3c: FIFO sequencing and live Launcher investigation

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
