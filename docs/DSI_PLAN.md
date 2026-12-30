# v0.7.0 — Nintendo DSi Plan

## Goal

Add clean-room Nintendo DSi (TWL) hardware support to `inds` while keeping existing
Nintendo DS (NTR), Game Boy Advance (`ingba`), and Game Boy / Game Boy Color (`ingb`)
modes regression-free and fast.

All DSi code follows `CLEAN_ROOM_POLICY.md` (implemented from scratch using GBATEK DSi
hardware specifications and observed runtime behavior, with zero copied emulator code).
User-supplied DSi system files (`biosdsi7.bin`, `biosdsi9.bin`, `dsifirmware.bin`,
`dsinand.bin`) are strictly read-only on disk unless explicitly opted into copy-on-write
overlay persistence; no system files ever enter source control or release packages.

## Milestones

### Milestone 1 — DSi System Files, Safe NAND, Memory Map, SCFG, MBK, IE2/IF2 & NDMA
- **DSi NAND image handler (`DsiNand.h/.cpp`)**:
  - Read-only file backing + in-memory sector write overlay so original `dsinand.bin` dumps
    are never modified.
  - Parse standard 64-byte NO$GBA footer (`"DSi eMMC CID/CPU"`, 16-byte CID + 8-byte ConsoleID).
  - Clean-room AES-128-CTR eMMC sector decryption helper (using the GBATEK DSi NAND normal-key
    derivation from `ConsoleID` + `CID` SHA-1) to verify MBR (`0x55AA`) and partition layout.
- **DSi mode switch in `inds` (`ConsoleModel::Ds` vs `ConsoleModel::Dsi`)**:
  - Default remains `ConsoleModel::Ds` with zero behavior or save-state change for DS mode.
  - 16 MiB Main RAM (`0x02000000..0x02FFFFFF`, size-selectable via `SCFG_EXT` bits 14-15).
  - 64 KiB ARM9 (`0xFFFF0000`) and ARM7 (`0x00000000`) DSi BIOS mapping with `SCFG_ROM` lock bits.
  - New WRAM (`WRAM-A` 256 KiB + `WRAM-B` 256 KiB + `WRAM-C` 256 KiB) controlled by `MBK1..MBK9`
    (`0x04004040..0x04004063`), mapped directly into the `MemoryBus` 16 KiB fast page tables.
  - `SCFG` register block (`0x04004000..0x04004024`: `SCFG_A9ROM`, `SCFG_A7ROM`, `SCFG_CLK`
    including ARM9 2x / 134 MHz clock switch, `SCFG_RST`, `SCFG_EXT`, `SCFG_MC`, `SCFG_WL`,
    `SCFG_OP`, `SCFG_JTAG`).
  - ARM7 extended interrupt controller (`IE2`/`IF2` at `0x04000218`/`0x0400021C`).
  - New DMA (`NDMA0..NDMA3` at `0x04004100..0x04004173` + `NDMAGCNT`) for ARM9 and ARM7.
- **Tests (`unit_dsi`)**:
  - NAND footer parsing, read-only write-overlay isolation, AES-128 / DSi key derivation & MBR
    verification, 16 MiB Main RAM, MBK slot mapping & write-protect, SCFG permissions/locks,
    IE2/IF2 delivery, and NDMA transfers.

### Milestone 2 — DSi Crypto (AES + SHA1), I2C (BPTWL), SD/MMC (eMMC) & Boot-ROM Trace
- **AES-128 Hardware Engine (`0x04004400`, ARM7)**: keyslots 0..3 (normal key / KeyX / KeyY),
  CCM/CTR/CBC/ECB modes, 16-word input/output FIFOs, NDMA triggers, and IRQ.
- **I2C Bus (`0x04004500`, ARM7)** + **BPTWL MCU (`0x4A`)**: warm-boot flag, power/LED/volume,
  battery status, camera power stubs (`0x78`/`0x7A`).
- **SD/MMC Controller (`0x04004800`, ARM7)**: eMMC port 1 backed by `DsiNand` (with real CID),
  16-bit & 32-bit DATA FIFOs, NDMA triggers, IRQs, and standard MMC/SD command state machine.
- **Headless DSi Boot Smoke (`emugbds_dsi_smoke`)**:
  - Boot real `biosdsi9.bin` + `biosdsi7.bin` + `dsifirmware.bin` + disposable `dsinand.bin` copy,
    trace Stage-1 → Stage-2 handoff and unmapped I/O, and report how far the DSi System Menu boots.

### Milestone 3 — DSi System Menu Bring-Up & DSi-Enhanced Cartridges (TWL Mode)
- Implement I/O peripherals needed past Stage-2 boot: `GPIO` (`0x04004C00`), `SNDEXCNT` / DSP
  stub (`0x04004300`), `CAM` stub (`0x04004200`), `SDIO/Wi-Fi` stub (`0x04004A00`), and
  TWL GameCard (`SCFG_MC`, extended `ROMCTRL`, MODCRYPT / ARM9i & ARM7i direct/firmware boot).
- Boot the DSi System Menu to interactive frames and verify DSi-enhanced titles (such as
  *Pokémon Black* / *Pokémon Black 2*) in DSi mode on disposable copies.

### Milestone 4 — Runtime, CLI, Frontend & Settings Integration + Full Verification
- Add DSi system file validation & defaults to `BootPolicy` (`biosdsi7.bin`, `biosdsi9.bin`,
  `dsifirmware.bin`, `dsinand.bin`) and **Settings → BIOS files**.
- Add `--dsi`, `--bios-dsi7`, `--bios-dsi9`, `--firmware-dsi`, `--nand-dsi` CLI options and
  DSi menu / mode selection in the UI.
- Full verification: all CTest suites, 30/30 GBA/DS accuracy tests, 7/7 DS/GBA gameplay replays,
  GB/GBC smoke tests, and DSi boot verification with zero mutation to original user files.
