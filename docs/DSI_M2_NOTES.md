# DSi peripherals and boot trace (Milestone 2)

## Specification notes

The DSi AES control word has mode bits 28–29 (0 CCM decrypt, 1 CCM encrypt,
2/3 CTR), key apply at bit 24 and key slot at bits 26–27. Bits 22–23 are
unused. CBC, ECB and configurable byte/word order are not DSi hardware;
GBATEK explicitly says CBC needs software on DSi. Registers and FIFOs are
little-endian 128-bit values. CCM uses a 12-byte nonce, a 3-byte length,
and associated blocks without a length prefix. MACs occupy the most
significant bytes of a zero-padded 128-bit value.

I2C addresses include the direction bit (BPTWL write address 4Ah). Start
latches the device, subsequent writes latch the index then data; repeated
start preserves the index for reads. Completion IRQ is IF2 bit 13.

TMIO responses discard CID/CSD CRC/end bits (120 bits stored in 128 bits).
Port 1 is eMMC, port 0 is empty. Status acknowledgement is write-zero-clear;
mask bits disable interrupts. IRQ is IF2 bit 8; AES IRQ is IF2 bit 12.
NAND sectors stay raw/encrypted at the controller boundary. Only the guest
AES engine transforms guest data. Base NAND writes have no writable handle.

## Provenance

Sources consulted: GBATEK DSi AES I/O ports and CCM description, I2C/BPTWL,
SD/MMC protocol and I/O ports, Console IDs, SCFG and NDMA; existing project
Milestone 1 interfaces. https://problemkaputt.de/gbatek.htm

Copied emulator code: none. Implementation written from hardware specifications
and local test observations. License impact: none; project-owned MIT code.

## Validation and boot observations

Release was configured and built with Visual Studio 2022 in
`C:\emugbds-v070-dsi-m2`; the project version stays 0.6.1. Full CTest includes
all 23 suites, including the real-window `ui_workflows`. Unit coverage includes
CTR and CCM independent known answers, key selection/scrambling, MAC failures,
MAC FIFO/register sources and truncation, NDMA modes 8/10/11, I2C repeated
starts, eMMC CID/EXT_CSD, 16/32-bit multi-block reads, overlay-only writes,
DATA32 prefill and IRQ edges, ConsoleID locks, partial transfer state, and
whole-Core reset/save/load with original synthetic BIOS code.

DS remains the default. Device objects and NAND state live inside existing
DSi-only allocations, and every new state section is gated on DSi mode. DS
serialization fields, section order and state version are unchanged. NAND
state includes the volatile overlay and checks the attached image identity.

Peripheral operations are synchronous, like Milestone 1 NDMA. Cycle-accurate
AES/I2C/SD bus timing, FIFO arbitration, the AES associated-data forwarding
pipeline delay, and full camera/MCU power behavior remain outside this model.
The NAND data path accepts ordinary 512-byte sectors; smaller guest memory
block lengths fail safely rather than writing partial backing sectors.
DSi state sections were expanded during development; interim M1-only DSi
states are not compatible with this development layout.

### Real system files and boot blocker

The smoke harness uses both in-memory save switches before Configure, reads
system files directly, and writes its optional PPM only to the scratch build.
The base NAND handler still opens only an `ifstream` in binary input mode.

Both supplied BIOS files are 64 KiB, but their reset destinations are blank:

- ARM9: `FFFF0000 -> FFFF00C0 -> FFFF8000`; the first 32 bytes at
  `FFFF8000` are zero, and offsets C000..FFFF are entirely zero.
- ARM7: `00000000 -> 00000020 -> 00008000`; the first 32 bytes at 8000 are
  zero. After running through missing code it lands at the existing BIOS
  self-loop at 016C.

The 300- and 600-frame runs read **zero NAND sectors**, leave both boot-ROM
locks clear, and produce one frame color. Stage-1 initialization and a
Stage-2 handoff were **not observed**. The ARM9 PC eventually passing through
RAM is execution drift, not a Stage-2 transfer. The harness flags empty reset
code and requires NAND read evidence before reporting a Stage-2 candidate.
Complete user-provided Stage-1 ROM contents are needed to validate a real
NAND -> AES -> Stage-2 handoff. No replacement ROM or recovered keys were
introduced, and no system-file content was patched.

At frame 600 ARM9 PC is `0076D214`, ARM7 PC is `0000016C`. Throughout the
run SCFG_A9ROM/A7ROM are 0, SCFG_CLK7 is 0180,
SCFG_EXT9/EXT7 are 8307F100/93FFFB06, and IF/IE/IF2/IE2 are all zero.

Top unmapped I/O reads at frame 600 are ARM9
`04000070, 04000074, 04000078, 0400007C, 04000080, 04000084,
04000088, 0400008C, 04000090, 04000094, 04000098, 0400009C`, each counted
**2** times. There are no unmapped ARM9 writes or ARM7 I/O reads/writes.
These reads result from the PC drifting through the I/O region, and are
not evidence of Stage-2 peripheral requirements. No authentic Milestone 3
register trace can be inferred from this run. Planned M3 work remains GPIO
(04004C00), sound/DSP (04004300), camera (04004200), SDIO (04004A00), and TWL
GameCard bring-up, pending a working Stage-1 boot.


### Input integrity

SHA-256 before the first smoke run and after the final 600-frame run matched
for all four original files. The entire firmware-folder filename list was
unchanged; no `.sav` or `.rtc` files were created. `roms/`, `bios/`, and the
existing `build/Release/` were not modified.

| Input | SHA-256 before = after |
| --- | --- |
| biosdsi7.bin | `2946281E730E71F7CAFDB125F5CB60FED944CA5D610EE1E082C441B602B5F4E2` |
| biosdsi9.bin | `47538922A8E8A8E79B922FF1203863EF5C40D9C54656A8D2C89C56ECE52029CE` |
| dsifirmware.bin | `A52E281C4DFC8F2DA61E7A193D0F40E15EFF6F6142BA80BF48FFE755624E2017` |
| dsinand.bin | `EB8960711BB99C11D1C92DE195C29C8E1BF927E8E1A5D134155FD69A9A11134E` |

### Files changed

Added:

- `host/include/emugbds/inds/DsiAes.h`
- `host/src/inds/DsiAes.cpp`
- `host/include/emugbds/inds/DsiI2c.h`
- `host/src/inds/DsiI2c.cpp`
- `host/include/emugbds/inds/DsiSdMmc.h`
- `host/src/inds/DsiSdMmc.cpp`
- `tests/DsiSmoke.cpp`
- `docs/DSI_M2_NOTES.md`

Edited:

- `CMakeLists.txt`
- `host/include/emugbds/inds/Core.h`
- `host/src/inds/Core.cpp`
- `host/include/emugbds/inds/MemoryBus.h`
- `host/src/inds/MemoryBus.cpp`
- `host/include/emugbds/inds/Io.h`
- `host/src/inds/Io.cpp`
- `host/include/emugbds/inds/DsiNand.h`
- `host/src/inds/DsiNand.cpp`
- `tests/DsiTests.cpp`

### Complete final smoke output

Command: `emugbds_dsi_smoke --bios9 biosdsi9.bin --bios7 biosdsi7.bin
--firmware dsifirmware.bin --nand dsinand.bin --frames 600
--dump-frame C:\emugbds-v070-dsi-m2\dsi-final.ppm` (input paths resolved to
`D:\Emulators\Nintendo DS\Firmware`).

```text
ARM9 reset branch 0xffff0000 -> 0xffff00c0
ARM9 reset branch 0xffff00c0 -> 0xffff8000
ARM9 reset target contains 32 zero bytes; supplied ROM cannot execute Stage-1 here
ARM7 reset branch 0x0 -> 0x20
ARM7 reset branch 0x20 -> 0x8000
ARM7 reset target contains 32 zero bytes; supplied ROM cannot execute Stage-1 here
frame=0 ARM9=0xffff0000 ARM7=0x0 SCFG_A9ROM=0x0 SCFG_A7ROM=0x0 SCFG_CLK=0x180 SCFG_EXT9=0x8307f100 SCFG_EXT7=0x93fffb06 IF9=0x0 IE9=0x0 IF7=0x0 IE7=0x0 IF2=0x0 IE2=0x0 NAND sectors read=0
frame=1 ARM9=0x88410 ARM7=0x16c SCFG_A9ROM=0x0 SCFG_A7ROM=0x0 SCFG_CLK=0x180 SCFG_EXT9=0x8307f100 SCFG_EXT7=0x93fffb06 IF9=0x0 IE9=0x0 IF7=0x0 IE7=0x0 IF2=0x0 IE2=0x0 NAND sectors read=0
frame=2 ARM9=0x111050 ARM7=0x16c SCFG_A9ROM=0x0 SCFG_A7ROM=0x0 SCFG_CLK=0x180 SCFG_EXT9=0x8307f100 SCFG_EXT7=0x93fffb06 IF9=0x0 IE9=0x0 IF7=0x0 IE7=0x0 IF2=0x0 IE2=0x0 NAND sectors read=0
frame=3 ARM9=0x199c8c ARM7=0x16c SCFG_A9ROM=0x0 SCFG_A7ROM=0x0 SCFG_CLK=0x180 SCFG_EXT9=0x8307f100 SCFG_EXT7=0x93fffb06 IF9=0x0 IE9=0x0 IF7=0x0 IE7=0x0 IF2=0x0 IE2=0x0 NAND sectors read=0
frame=4 ARM9=0x2228cc ARM7=0x16c SCFG_A9ROM=0x0 SCFG_A7ROM=0x0 SCFG_CLK=0x180 SCFG_EXT9=0x8307f100 SCFG_EXT7=0x93fffb06 IF9=0x0 IE9=0x0 IF7=0x0 IE7=0x0 IF2=0x0 IE2=0x0 NAND sectors read=0
frame=5 ARM9=0x2ab508 ARM7=0x16c SCFG_A9ROM=0x0 SCFG_A7ROM=0x0 SCFG_CLK=0x180 SCFG_EXT9=0x8307f100 SCFG_EXT7=0x93fffb06 IF9=0x0 IE9=0x0 IF7=0x0 IE7=0x0 IF2=0x0 IE2=0x0 NAND sectors read=0
frame=6 ARM9=0x334148 ARM7=0x16c SCFG_A9ROM=0x0 SCFG_A7ROM=0x0 SCFG_CLK=0x180 SCFG_EXT9=0x8307f100 SCFG_EXT7=0x93fffb06 IF9=0x0 IE9=0x0 IF7=0x0 IE7=0x0 IF2=0x0 IE2=0x0 NAND sectors read=0
frame=7 ARM9=0x3bcd84 ARM7=0x16c SCFG_A9ROM=0x0 SCFG_A7ROM=0x0 SCFG_CLK=0x180 SCFG_EXT9=0x8307f100 SCFG_EXT7=0x93fffb06 IF9=0x0 IE9=0x0 IF7=0x0 IE7=0x0 IF2=0x0 IE2=0x0 NAND sectors read=0
frame=8 ARM9=0x4459c4 ARM7=0x16c SCFG_A9ROM=0x0 SCFG_A7ROM=0x0 SCFG_CLK=0x180 SCFG_EXT9=0x8307f100 SCFG_EXT7=0x93fffb06 IF9=0x0 IE9=0x0 IF7=0x0 IE7=0x0 IF2=0x0 IE2=0x0 NAND sectors read=0
frame=9 ARM9=0x4ce600 ARM7=0x16c SCFG_A9ROM=0x0 SCFG_A7ROM=0x0 SCFG_CLK=0x180 SCFG_EXT9=0x8307f100 SCFG_EXT7=0x93fffb06 IF9=0x0 IE9=0x0 IF7=0x0 IE7=0x0 IF2=0x0 IE2=0x0 NAND sectors read=0
frame=10 ARM9=0x557240 ARM7=0x16c SCFG_A9ROM=0x0 SCFG_A7ROM=0x0 SCFG_CLK=0x180 SCFG_EXT9=0x8307f100 SCFG_EXT7=0x93fffb06 IF9=0x0 IE9=0x0 IF7=0x0 IE7=0x0 IF2=0x0 IE2=0x0 NAND sectors read=0
frame=30 ARM9=0x1006718 ARM7=0x16c SCFG_A9ROM=0x0 SCFG_A7ROM=0x0 SCFG_CLK=0x180 SCFG_EXT9=0x8307f100 SCFG_EXT7=0x93fffb06 IF9=0x0 IE9=0x0 IF7=0x0 IE7=0x0 IF2=0x0 IE2=0x0 NAND sectors read=0
frame=60 ARM9=0x2005f44 ARM7=0x16c SCFG_A9ROM=0x0 SCFG_A7ROM=0x0 SCFG_CLK=0x180 SCFG_EXT9=0x8307f100 SCFG_EXT7=0x93fffb06 IF9=0x0 IE9=0x0 IF7=0x0 IE7=0x0 IF2=0x0 IE2=0x0 NAND sectors read=0
frame=90 ARM9=0x27257d4 ARM7=0x16c SCFG_A9ROM=0x0 SCFG_A7ROM=0x0 SCFG_CLK=0x180 SCFG_EXT9=0x8307f100 SCFG_EXT7=0x93fffb06 IF9=0x0 IE9=0x0 IF7=0x0 IE7=0x0 IF2=0x0 IE2=0x0 NAND sectors read=0
frame=120 ARM9=0x2e45064 ARM7=0x16c SCFG_A9ROM=0x0 SCFG_A7ROM=0x0 SCFG_CLK=0x180 SCFG_EXT9=0x8307f100 SCFG_EXT7=0x93fffb06 IF9=0x0 IE9=0x0 IF7=0x0 IE7=0x0 IF2=0x0 IE2=0x0 NAND sectors read=0
frame=150 ARM9=0x3c22428 ARM7=0x16c SCFG_A9ROM=0x0 SCFG_A7ROM=0x0 SCFG_CLK=0x180 SCFG_EXT9=0x8307f100 SCFG_EXT7=0x93fffb06 IF9=0x0 IE9=0x0 IF7=0x0 IE7=0x0 IF2=0x0 IE2=0x0 NAND sectors read=0
frame=180 ARM9=0x4c2936c ARM7=0x16c SCFG_A9ROM=0x0 SCFG_A7ROM=0x0 SCFG_CLK=0x180 SCFG_EXT9=0x8307f100 SCFG_EXT7=0x93fffb06 IF9=0x0 IE9=0x0 IF7=0x0 IE7=0x0 IF2=0x0 IE2=0x0 NAND sectors read=0
frame=210 ARM9=0x59c0224 ARM7=0x16c SCFG_A9ROM=0x0 SCFG_A7ROM=0x0 SCFG_CLK=0x180 SCFG_EXT9=0x8307f100 SCFG_EXT7=0x93fffb06 IF9=0x0 IE9=0x0 IF7=0x0 IE7=0x0 IF2=0x0 IE2=0x0 NAND sectors read=0
frame=240 ARM9=0x66927f4 ARM7=0x16c SCFG_A9ROM=0x0 SCFG_A7ROM=0x0 SCFG_CLK=0x180 SCFG_EXT9=0x8307f100 SCFG_EXT7=0x93fffb06 IF9=0x0 IE9=0x0 IF7=0x0 IE7=0x0 IF2=0x0 IE2=0x0 NAND sectors read=0
frame=270 ARM9=0x743e138 ARM7=0x16c SCFG_A9ROM=0x0 SCFG_A7ROM=0x0 SCFG_CLK=0x180 SCFG_EXT9=0x8307f100 SCFG_EXT7=0x93fffb06 IF9=0x0 IE9=0x0 IF7=0x0 IE7=0x0 IF2=0x0 IE2=0x0 NAND sectors read=0
frame=300 ARM9=0x3ba518 ARM7=0x16c SCFG_A9ROM=0x0 SCFG_A7ROM=0x0 SCFG_CLK=0x180 SCFG_EXT9=0x8307f100 SCFG_EXT7=0x93fffb06 IF9=0x0 IE9=0x0 IF7=0x0 IE7=0x0 IF2=0x0 IE2=0x0 NAND sectors read=0
frame=330 ARM9=0x13c145c ARM7=0x16c SCFG_A9ROM=0x0 SCFG_A7ROM=0x0 SCFG_CLK=0x180 SCFG_EXT9=0x8307f100 SCFG_EXT7=0x93fffb06 IF9=0x0 IE9=0x0 IF7=0x0 IE7=0x0 IF2=0x0 IE2=0x0 NAND sectors read=0
frame=360 ARM9=0x21ae52c ARM7=0x16c SCFG_A9ROM=0x0 SCFG_A7ROM=0x0 SCFG_CLK=0x180 SCFG_EXT9=0x8307f100 SCFG_EXT7=0x93fffb06 IF9=0x0 IE9=0x0 IF7=0x0 IE7=0x0 IF2=0x0 IE2=0x0 NAND sectors read=0
frame=390 ARM9=0x28cddbc ARM7=0x16c SCFG_A9ROM=0x0 SCFG_A7ROM=0x0 SCFG_CLK=0x180 SCFG_EXT9=0x8307f100 SCFG_EXT7=0x93fffb06 IF9=0x0 IE9=0x0 IF7=0x0 IE7=0x0 IF2=0x0 IE2=0x0 NAND sectors read=0
frame=420 ARM9=0x2fed64c ARM7=0x16c SCFG_A9ROM=0x0 SCFG_A7ROM=0x0 SCFG_CLK=0x180 SCFG_EXT9=0x8307f100 SCFG_EXT7=0x93fffb06 IF9=0x0 IE9=0x0 IF7=0x0 IE7=0x0 IF2=0x0 IE2=0x0 NAND sectors read=0
frame=450 ARM9=0x3fdd16c ARM7=0x16c SCFG_A9ROM=0x0 SCFG_A7ROM=0x0 SCFG_CLK=0x180 SCFG_EXT9=0x8307f100 SCFG_EXT7=0x93fffb06 IF9=0x0 IE9=0x0 IF7=0x0 IE7=0x0 IF2=0x0 IE2=0x0 NAND sectors read=0
frame=480 ARM9=0x4fe40b0 ARM7=0x16c SCFG_A9ROM=0x0 SCFG_A7ROM=0x0 SCFG_CLK=0x180 SCFG_EXT9=0x8307f100 SCFG_EXT7=0x93fffb06 IF9=0x0 IE9=0x0 IF7=0x0 IE7=0x0 IF2=0x0 IE2=0x0 NAND sectors read=0
frame=510 ARM9=0x5cbbff4 ARM7=0x16c SCFG_A9ROM=0x0 SCFG_A7ROM=0x0 SCFG_CLK=0x180 SCFG_EXT9=0x8307f100 SCFG_EXT7=0x93fffb06 IF9=0x0 IE9=0x0 IF7=0x0 IE7=0x0 IF2=0x0 IE2=0x0 NAND sectors read=0
frame=540 ARM9=0x698e5c4 ARM7=0x16c SCFG_A9ROM=0x0 SCFG_A7ROM=0x0 SCFG_CLK=0x180 SCFG_EXT9=0x8307f100 SCFG_EXT7=0x93fffb06 IF9=0x0 IE9=0x0 IF7=0x0 IE7=0x0 IF2=0x0 IE2=0x0 NAND sectors read=0
frame=570 ARM9=0x77f4ed4 ARM7=0x16c SCFG_A9ROM=0x0 SCFG_A7ROM=0x0 SCFG_CLK=0x180 SCFG_EXT9=0x8307f100 SCFG_EXT7=0x93fffb06 IF9=0x0 IE9=0x0 IF7=0x0 IE7=0x0 IF2=0x0 IE2=0x0 NAND sectors read=0
frame=600 ARM9=0x76d214 ARM7=0x16c SCFG_A9ROM=0x0 SCFG_A7ROM=0x0 SCFG_CLK=0x180 SCFG_EXT9=0x8307f100 SCFG_EXT7=0x93fffb06 IF9=0x0 IE9=0x0 IF7=0x0 IE7=0x0 IF2=0x0 IE2=0x0 NAND sectors read=0
boot-ROM locked: ARM9=0 ARM7=0; Stage-2 candidate: ARM9=0 ARM7=0
distinct frame colors=1
ARM9 unmapped reads: 0x4000070:2 0x4000074:2 0x4000078:2 0x400007c:2 0x4000080:2 0x4000084:2 0x4000088:2 0x400008c:2 0x4000090:2 0x4000094:2 0x4000098:2 0x400009c:2
ARM9 unmapped writes: none
ARM7 unmapped reads: none
ARM7 unmapped writes: none
```

### Final verification result

- Release build: passed (Visual Studio 2022 / MSVC 19.44).
- `ctest --test-dir C:\emugbds-v070-dsi-m2 -C Release --output-on-failure -j 4`:
  **23/23 passed**, no skipped suites, total **40.77 seconds**;
  `ui_workflows` passed in **40.45 seconds**. Expanded `unit_dsi` has 13 tests.
- Final real-file smoke: **600 frames**, process exit 0, optional PPM written
  successfully; this is execution/diagnostic success, not a successful DSi boot.
- All four before/after SHA-256 hashes match and the firmware folder file list
  is unchanged, with no new save or RTC sidecars.
- `git diff --check`: passed.
- Scratch build `C:\emugbds-v070-dsi-m2` removed after validation.
- Changes left uncommitted on `feature/v0.7.0`, starting at `dd06a97`.
