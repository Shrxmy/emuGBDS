# DSi Milestone 3c: FIFO sequencing and live Launcher investigation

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
