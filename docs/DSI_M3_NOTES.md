# DSi Milestone 3: boot foundations and observed blockers

Milestone 3 is **not complete**: the supplied retail NAND does not reach
Stage-2, and the supplied Pokemon Black image does not produce visible TWL
frames. This change implements a plaintext diagnostic Stage-1 handoff,
extended cartridge loading, and peripheral register foundations. Neither
black-screen execution nor a successful smoke process is a successful boot.

## Specification and provenance

Sources consulted: [GBATEK](https://problemkaputt.de/gbatek.htm), specifically
DSi SD/MMC boot sectors and bootloader, initial BIOS RAM content, cartridge
header and modcrypt, SCFG, shared WRAM, GPIO, microphone/SoundExt, camera,
Teak status, and TMIO; the existing project M1/M2 interfaces and notes;
read-only inspection of the supplied system/ROM files; and the local
`emugbds_dsi_smoke` register and memory observations. Capstone was used only
to decode the supplied cartridge's ARM startup instructions in scratch space.
No upstream emulator source was consulted.

Copied emulator code: **none**. All new project code and synthetic ARM
programs were written from scratch. License impact: none; project-owned MIT
code. No BIOS contents, replacement ROMs, recovered boot keys, or commercial
binary data were added to the repository.

Relevant specification distinctions:

- NAND sector 1 is a plaintext boot-info structure. Its ARM9/ARM7 payloads
  are AES-CTR encrypted on retail hardware. The partition/NAND key derived
  from ConsoleID and CID is a different key from the Stage-2 bootcode key.
- The bootcode AES KeyY is inside the boot-info RSA block. GBATEK identifies
  its RSA key as nondumpable DSi boot-ROM material. Post-boot runtime BIOS
  dumps do not supply that material. This implementation does not invent a
  key or treat encrypted bootcode as executable plaintext.
- MBK1..5 and MBK9 are global; MBK6..8 have separate CPU views. Loading both
  binaries at 037B8000h requires separate physical WRAM banks.
- DSi flags are at header 01Ch. Application flags at 1BFh are separate.
  ARM9i/ARM7i have load addresses but no independent header entrypoints;
  normal ARM9/ARM7 startup transfers control as appropriate.
- 02FFD800h is a title list created later in boot, not firmware user settings.
  Documented initial Stage-1 state and later Launcher handoff state must not
  be confused.

## Implemented behavior

`MemoryBus::HasBlankDsiStage1` requires both 64 KiB DSi BIOS files, reset
branches reaching 8000h, and 32 zero bytes at that target. Nonblank Stage-1
continues through both real reset vectors. Other synthetic/runtime BIOS
entrypoints retain their prior behavior.

The HLE handoff currently supports **unsigned plaintext diagnostic NANDs
only** (zero boot-info RSA area). It bounds-checks both binary ranges and
sector padding, loads them through read-only `DsiNand::ReadSectors`, maps
WRAM-B to ARM9 and WRAM-C to ARM7 at 037B8000h independently, leaves usable
shared/private stacks, enables 16 MiB RAM and the ARM9 fast clock, locks only
the upper BIOS halves, seeds AES slot 3's normal NAND key from the NAND
identity, and starts both CPUs in System mode. HLE NAND reads are included
in smoke counters. It does not implement retail RSA boot-info processing,
encrypted Stage-2 loading, the complete Stage-1 key/ITCM/boot-info setup, or
Stage-2 LZSS/IPC load modes. The mapping is a diagnostic handoff rather than
a claim of exact retail Stage-1 register defaults.

DSi-only peripheral additions:

- GPIO data/direction, edge selection, interrupt enables, fixed idle inputs,
  headphone-absent state, and WIFI mode storage. Selected output transitions
  generate the corresponding IF2 request.
- SNDEXCNT ratio/enable/mute state, including the frequency-write restriction
  while enabled. MIC_CNT stores controls and reports an empty silent FIFO.
- Camera module/control storage and empty pixel reads; a stopped DSP with
  an empty write FIFO, no transfer/reset busy state, and no updated replies.
- A separate TMIO instance for absent SDIO, producing command timeouts and
  IF2 bit 9 instead of pretending Atheros firmware initialized.
- Save/load coverage for the new DSi registers. AES starts and I2C byte
  transactions have diagnostic counters. These are stubs, not Teak execution,
  camera frames, microphone capture, or an Atheros network implementation.

Extended cartridge inspection retains ARM9i/ARM7i locations and sizes, both
CPUs' MBK views, WRAMCNT, flags, modcrypt areas, and the full title ID for
unit codes 2 and 3. Short images remain inspectable for existing frontend
warnings; TWL direct boot rejects an incomplete extended header.

DSi-mode cartridge boot loads all four binaries, applies per-CPU MBK
configuration, uses 16 MiB RAM and the fast clock, copies the full header to
02FFE000h and its working buffer at 02FFC000h, seeds documented cartridge
boot fields, and handles plaintext or debug/retail-key AES-CTR modcrypt
intersections. Counter advancement handles payloads starting inside an
area, and overlapping areas apply both transforms. Source ROM bytes remain
read-only. Synthetic coverage proves debug-key modcrypt loading and execution
through both ARM9i/ARM7i extensions; retail-game compatibility is not proven.

## Retail NAND observation

The final command requested 600 frames and `nand.ppm`, using all four original
system paths under `D:\Emulators\Nintendo DS\Firmware`. Initialization
stopped explicitly with exit **2**, before CPU execution:

```text
DSi HLE Stage-1: encrypted Stage-2 requires boot RSA/AES material absent from the supplied post-boot BIOS dumps; stopped before CPU execution
frame=0 ARM9=0xffff0000 ARM7=0x0
SCFG_A9ROM=0x0 SCFG_A7ROM=0x0 SCFG_CLK=0x180
SCFG_EXT9=0x8307f100 SCFG_EXT7=0x93fffb06
NAND sectors read=1 AES ops=0 I2C transfers=0
boot-ROM locked: ARM9=0 ARM7=0; Stage-2 candidate: ARM9=0 ARM7=0
distinct frame colors=1
ARM9/ARM7 unmapped reads/writes: none
```

The PPM captures the initial black frame. **600 executed frames were not
possible on this path.** Stage-2 NAND traffic, Launcher peripheral traffic,
and visible system-menu output were not observed. No speculative peripheral
changes can resolve this earlier missing boot-material dependency.

The reset traces still match M2: ARM9 FFFF0000h -> FFFF00C0h -> FFFF8000h;
ARM7 00000000h -> 00000020h -> 00008000h. Both final targets start with 32 zero
bytes. One correction to the task's premise: the entire upper BIOS halves
are not zero; read-only counts found 4,341 nonzero upper-half bytes in ARM7
and 5,294 in ARM9. The loader tests the actual reset destination, not whether
all upper-half data is absent.

## Disposable cartridge observation

Only `C:\emugbds-v070-dsi-m3\Pokemon_Black_Version.nds`, copied from the
original before testing, was passed to `--nds`. Both in-memory save switches
were set before Configure and before loading the cartridge.

The final command ran **900 frames**, exit **0**, and wrote `twl.ppm`.
That exit means interpreter execution/diagnostics succeeded; the game did
not boot successfully. The final image has **one color**.

```text
TWL unit=2 ARM9i load=0x02400000 size=0x12f24
ARM7i load=0x02e80000 size=0x470f8
frame=900 ARM9=0x01ff8004 ARM7=0x02380524
SCFG_A9ROM=1 SCFG_A7ROM=1 SCFG_CLK7=0
SCFG_EXT9=0x8307b100 SCFG_EXT7=0
IF9=IE9=IF7=IE7=IF2=IE2=0
NAND sectors read=0 AES MMIO ops=0 I2C transfers=0
```

Host-side modcrypt uses `DsiCrypto` directly and does not increment the guest
AES MMIO counter. ARM9 is polling the boot handshake at 02FFFC28h, with R1=4
and R2=1. ARM7 is in its startup copy loop, LR=02380324h, IP=02EC70F0h,
R2=20076818h, R3=55076D89h, with an invalid destination. Its init-table cursor
is inside the loaded ARM7i image, near the end of that image. This is the
concrete remaining cartridge blocker; the proper extension initialization
handoff still needs validation. These observations do not prove that the
original cartridge image is bad or that retail modcrypt is correct.

Top unmapped I/O at the end: ARM9 reads/writes none; ARM7 writes none;
ARM7 reads 04000000h, 04000008h, 0400000Ch, 04000010h, 04000014h, 04000018h,
0400001Ch, 04000020h, 04000024h, 04000028h, 0400002Ch, 04000030h, once each.
These are consequences of the invalid startup copy, not evidence of missing
ARM7 display hardware. No invented success flags or game-specific patches
were added to advance it.

## Regression and integrity checks

DS remains the default. New peripheral objects/counters are inside the
existing DSi-only allocation; the legacy DS execution and state serialization
branches are unchanged. DS/GBA/GB test suites and the real-window workflows
are part of the full verification. The development DSi state layout changed;
intermediate M1/M2 DSi states are not compatible. `CMakeLists.txt` retains
version **0.6.1**.

Final Release build: passed with Visual Studio 2022 / MSVC 19.44 in
`C:\emugbds-v070-dsi-m3`. The exact full command was
`ctest --test-dir C:\emugbds-v070-dsi-m3 -C Release --output-on-failure -j 4`:
**23/23 suites passed**, total **41.38 seconds**, including real-window
`ui_workflows` (**41.04 seconds**). `unit_dsi` now contains **16 tests**,
including the three added M3 tests. Nonblank synthetic Stage-1 boot, encrypted
NAND rejection, upper-only BIOS locks, independent WRAM, slot-3 AES output,
GPIO edges, sound frequency gating, absent SDIO, DSi state round trips,
extended parsing, and TWL extension execution are covered.

Before/after SHA-256 values of the four system files and original ROM match:

| Original input | SHA-256 |
| --- | --- |
| biosdsi7.bin | `2946281E730E71F7CAFDB125F5CB60FED944CA5D610EE1E082C441B602B5F4E2` |
| biosdsi9.bin | `47538922A8E8A8E79B922FF1203863EF5C40D9C54656A8D2C89C56ECE52029CE` |
| dsifirmware.bin | `A52E281C4DFC8F2DA61E7A193D0F40E15EFF6F6142BA80BF48FFE755624E2017` |
| dsinand.bin | `EB8960711BB99C11D1C92DE195C29C8E1BF927E8E1A5D134155FD69A9A11134E` |
| Pokemon_Black_Version.nds | `2E40416B8E8183D936084C7BE0ADEAAB4FA3F786A68F90D7291AB77D340F0C1D` |

The firmware directory's seven filenames are unchanged, with no `.sav` or
`.rtc` created. The original Pokemon save was not used by the smoke harness;
its modification time remains 2026-11-20 00:44:18. Its hash before/after the
final smoke is `DDAF1A7830317A68869EE716AF9C5AD4A76A767036ED5E14057C08A15248E7C2`.
No writes targeted `roms/`, `bios/`, the original firmware/ROM directories,
or the existing `build/Release/`.

`git diff --check` passed. The entire scratch directory, copied cartridge,
downloaded hardware-spec reference, build output, logs, and both PPMs were
removed after recording these results. Changes remain uncommitted on
`feature/v0.7.0`, based on `82467c3`, for orchestrator review.

## Next work

Retail NAND HLE needs an explicit, lawful source of the missing boot material
and a specified Stage-1 contract; full original Stage-1 ROM execution remains
an alternative when supplied. It still needs complete initial key/ITCM/eMMC
boot information, retail payload transforms, and actual Stage-2 tracing.
Cartridge work needs to resolve the ARM7i initialization-table handoff and
independently validate retail modcrypt against usable known plaintext.

Milestone 4 frontend/CLI/settings wiring should expose these paths as
experimental, present the missing-boot-material diagnostic clearly, retain
the DS default, and keep read-only NAND/in-memory testing protections. It
should not advertise Launcher or commercial TWL compatibility yet.
