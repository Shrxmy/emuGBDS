# Architecture

emuGBDS is organized in layers so emulator-specific behavior does not leak into
runtime orchestration.

## Layers

```text
main.cpp
  -> frontend (App window, Session, Settings)
  -> RuntimeKernel
      -> IEmuCore adapters
          -> in-house GBA core (ingba)
          -> in-house DS core (inds)
```

- `host/src/main.cpp`: CLI parsing, headless runs, and debug-stats reports.
- `host/src/frontend/`: the interactive app. `Session` owns one run: both core
  adapters, the kernel, and the locks that keep other windows off its saves. `Settings` reads
  and writes `emugbds.ini`. `App` (`AppWindow.h`) is the SDL3 window with Dear ImGui on top, one
  file per job: `App.cpp` (window, frames, look), `AppSession.cpp` (starting and ending games),
  `AppGameplay.cpp` (pacing, sound, picture), `AppInput.cpp`, `AppStart.cpp` (start page),
  `AppSaves.cpp` (save states), `AppVault.cpp` (save backups), `AppInfo.cpp` (game
  properties, diagnostic report, BIOS status), `AppSettings.cpp` and `AppUi.cpp`
  (menus, questions, panels). It is built only when SDL3 is found.
  `AppThreads.cpp` has two helper threads: one asks SDL about gamepads, and one runs the console while
  Windows or the graphics driver keeps the window's thread. That thread owns everything in `App` and holds
  `game_mutex_`, except inside an `Away` block (`AppWindow.h`) around calls that may not return for a while.
  `App::Render` asks the graphics card (fences) whether the last two pictures are drawn, and leaves one out
  instead of waiting for them inside the driver.
  `SaveSlots` reads and writes the save-state files: the core's state, then the
  picture, name, time and time played for the gallery, in one file.
- `host/third_party/imgui/`: vendored Dear ImGui (see `VERSION.txt`).
- `host/src/core/`: what both cores share: `SaveFile` (replacing a file in one step, battery
  saves, locks between windows), `SaveVault` (previous saves), `RomImage`.
- `host/src/runtime/`: frame loop, input forwarding, and output polling.
- `host/src/cores/`: adapters implementing the common core interface.
- `host/src/arm/`: shared ARM CPU interpreter, used by the GBA core and the
  DS ARM7/ARM9.
- `host/src/ingba/`: GBA implementation.
- `host/src/inds/`: DS implementation (both CPUs, 2D and 3D video, sound, cartridge, firmware).
- `host/src/boot/`, `host/src/gba/`, and `host/src/nds/`: boot policy and
  cartridge metadata, independent of CPU execution.

## Shared ARM CPU (`arm`)

| Module | Owns |
| --- | --- |
| `ArmCpu.cpp` | instruction dispatch, CPU modes, banked registers, CPSR/SPSR, exception entry, diagnostics counters |
| `ArmExecute.cpp` | ARM instruction families |
| `ThumbExecute.cpp` | Thumb instruction families |

`ArmCpu` reaches memory only through `arm::IBus` and asks its system for
SWI handling and coprocessor transfers (MRC/MCR) through `arm::ICpuHost`.
Interrupt delivery is the system's job: it decides when an IRQ is taken and
calls `ArmCpu::EnterException`. Keep system-specific behavior (memory maps,
BIOS emulation, IRQ registers, CP15 state) out of this module.

Each CPU is built for one `arm::ArmArchitecture`: `V4T` (ARM7TDMI: GBA, DS
ARM7) or `V5TE` (ARM946E-S: DS ARM9). V5TE adds BLX, CLZ, the Q-saturating
ALU ops, signed halfword multiplies, LDRD/STRD, PLD, MRC/MCR, and the ARMv5
rules for loads into PC (interworking) and for LDM/STM with the base in the
register list. Every ARMv5 behavior is gated on the architecture, so ARMv4
decoding is unaffected.

## In-house GBA module boundaries

| Module | Owns |
| --- | --- |
| `Core.cpp` | reset, frame stepping, IRQ/HALT orchestration, driving the shared `ArmCpu` |
| `Swi.cpp` | BIOS/SWI behavior (the `ICpuHost` implementation) |
| `SoundDriver.cpp` | the BIOS sound driver (SWI 1Ah-1Eh, 28h, 29h) for playing without a BIOS file |
| `MemoryBus.cpp` | address map, MMIO, timers, the console's clock and its events, routing to the save chip |
| `Serial.cpp` | the serial port: Multi-Player transfers with other windows (`MultiplayerLink`, carried by `UdpWifiLink`), and with nothing plugged in what its registers read in each mode, and transfers with the GBA's own clock |
| `Dma.cpp` | the four DMA channels: triggers, priorities, one unit at a time |
| `VideoMemory.cpp` | when the LCD circuit reads VRAM, OAM and the palette, and how long the CPU and DMA wait for it |
| `Backup.cpp` | cartridge save chip picked from the ROM ID string: SRAM/FRAM, FLASH 64K/128K, EEPROM over DMA3; `<rom>.sav` files |
| `CartRtc.cpp` | cartridge real-time clock on the ROM GPIO port (80000C4h); `core::SettableClock` follows the host clock from what the game set; `<rom>.rtc` |
| `MotionSensors.h` | the gyro on the GPIO pins and the tilt sensor in the save chip's area; the motion comes in with the buttons |
| `SolarSensor.h` | light sensor of the Boktai cartridges, on the same GPIO pins; the light comes in with the buttons |
| `Video.cpp` | LCD timing and video composition |
| `Apu.cpp` | PSG channels 1-4 (square + sweep, square, wave RAM, noise; length/envelope/sweep sequencer), Direct Sound FIFOs, and 32768 Hz stereo mixing |
| `*Constants.h` | focused internal constants/helpers; not public API |

New behavior should be placed in the narrowest owning module. `Core.cpp` should
coordinate modules rather than grow new device implementations.

`MemoryBus` keeps the time in cycles. The CPU counts what its accesses cost and hands it over (`Elapse`) before any access whose
moment matters; LCD steps, timer overflows, DMA and interrupts then run in their order.

## In-house DS module boundaries

| Module | Owns |
| --- | --- |
| `Core.cpp` | ARM9/ARM7 `ArmCpu` instances and their hosts (BIOS SWI vectors, CP15), the 2:1 scheduler (time slices end at the next LCD, timer, cartridge or SPI event), IRQ delivery and halt/wake, LCD line timing, direct boot, the HALTCNT GBA-mode transition |
| `MemoryBus.cpp` | ARM9/ARM7 bus views, RAM/TCM/WRAM mapping, DMA access (no TCM), routing I/O to `Io`, the unmapped-access log |
| `Io.cpp` | per-CPU I/O registers: IME/IE/IF, DISPSTAT/VCOUNT, DMA, keypad, POSTFLG, HALTCNT, POWCNT, EXMEMCNT, VRAMCNT/WRAMCNT |
| `Ipc.cpp` | IPCSYNC and the two IPC FIFOs with their edge-triggered IRQs |
| `Timers.cpp` | one CPU's four 33.51 MHz timers with cascade and overflow IRQs |
| `GameCard.cpp` | Slot-1 card bus: the KEY1 stage of a menu boot (secure area), then ROM commands (B7h data, chip ID, header) after KEY2 decoding, card DMA, transfer IRQ |
| `Key1.cpp` | KEY1 Blowfish: key table from the ARM7 BIOS, secure-area encryption |
| `Backup.cpp` | cartridge save chip on AUXSPI (EEPROM 0.5K/8K/64K, FLASH), type from the save file, or from the first read and write, `<rom>.sav` |
| `Wifi.cpp` | ARM7 wifi chip: registers, Wifi RAM, transmit/receive, multiplay, radio channels; `UdpWifiLink.cpp` carries frames between windows, and between PCs whose addresses are given |
| `Sound.cpp` | 16 sound channels (PCM8/PCM16/IMA-ADPCM, PSG, noise) read from memory, mixer with SOUNDCNT routing, master volume and SOUNDBIAS, and both capture units; 32768 Hz stereo |
| `Spi.cpp` | ARM7 SPI bus: firmware flash (in-memory copy), power management, touchscreen X/Y conversions |
| `VideoMemory.cpp` | VRAM banks A-I and VRAMCNT mapping, palettes, OAM, extended palette slots |
| `Engine2d.cpp` | one 2D engine: registers and a scanline renderer (BGs, OBJs, windows, blending, brightness), the 3D picture as engine A BG0, display capture |
| `Gpu3d.cpp` | 3D geometry engine: command FIFO and geometry DMA, matrices and stacks, lighting, vertices, clipping, culling, box/position/vector tests, SWAP_BUFFERS at V-Blank |
| `Gpu3dRender.cpp` | 3D renderer: rear plane, opaque then translucent polygons, depth buffer, textures in all formats and their replacements (`docs/TEXTURE_PACKS.md`; `frontend/TexturePack.cpp` has the files), shading, blending and edge anti-aliasing |
| `Rtc.cpp` | ARM7 bit-banged Seiko RTC on 4000138h, its alarms and other interrupts through RCNT's SI line; `core::SettableClock` as in GBA cartridges, `<firmware>.rtc` |
| `MathUnit.cpp` | ARM9 divider and square root |
| `Cp15.cpp` | ARM9 CP15: ID and control registers, TCM regions, wait for interrupt |

The ARM9's CP15 is owned by the memory object because its TCM settings decide
the ARM9 memory map. I/O is dispatched per 32-bit register word with a byte-lane
mask, so side effects (FIFO pops) happen once per access. A cartridge is direct-booted
unless the DS menu is requested; the menu (and ds-firmware boot without a card)
runs the real BIOS and firmware, which needs all three images (without a card and
without them, the Slot-2 pick is simulated). Both engines render each visible line at H-Blank start into a
256x384 frame (top screen above bottom, routed by POWCNT1); the 3D engine renders
the next frame at line 214. When the ARM7 writes
HALTCNT power-down mode 1 (GBA mode), the DS core raises the DS -> GBA
transition, the same event the runtime uses for Slot-2 boot.

Programs spend much of a loading screen in a small loop that waits for the next cartridge word. `Io::SkipCardPolls` recognizes
the loop (it reads ROMCTRL, tests bits and branches back, nothing else) and lets one read take as long as all the rounds that
could not see a change. The program gets every word at the same cycle as without it; `inds_card_wait` checks that.

## How a battery save stays safe

A save chip marks its `core::BatteryFile` dirty; the core writes it a moment later through
`WriteFileReplacing` (temporary file, flush, rename), after `ArchivePreviousSave` copied the old
file once per session. `Session` holds a lock per save (`core::SaveLocks`); without it the game
plays with the save in memory only. Before a game ends, `App::KeepSaves` flushes and, if that
fails, keeps a copy in `rescued-saves`. Restoring a backup ends the session first but keeps the
lock, so nothing can write the old save over the restored one. Two cartridges with one `.sav`
(`core::SameSave`) are refused by the app; `Session` would keep the GBA one in memory.

## Build ownership

`EMUGBDS_ARM_CPU_SOURCES`, `EMUGBDS_INHOUSE_GBA_SOURCES`, and
`EMUGBDS_INHOUSE_DS_SOURCES` in the root `CMakeLists.txt` are the single source
of truth for CPU, GBA, and DS implementation units. They are compiled once, as the
`emugbds_core` object library, which the application and both test programs link.

## Workspace policy

The following are intentionally local and ignored:

- `build*` and other generated build trees
- `bios/` and `roms/`
- `basis/` for local hardware documentation (GBATEK)
- IDE metadata and compiler output

Only project-owned source, headers, tests, documentation, and build metadata
belong in version control. Empty placeholder directories are not retained;
create a directory when it has an owning module or a real file to put there.

## Files the Emulator Opens

ROMs, BIOS files, saves and states may come from anywhere. Sizes are checked before anything is read, and a state's checksum, tags and
ranges while it loads; a refused one leaves the game as it was. None of this runs during a frame. The checksum only finds
accidents: anyone can compute it. Treat states from strangers like any other file from strangers.

The program is built with Control Flow Guard, CET shadow stacks, ASLR and DEP, and finds the DLLs it is linked to only in its own folder and in
System32. It does not forbid code made at run time or DLLs from other vendors, because graphics drivers, overlays and input methods need both.
SDL3 is linked into the exe, so a release has no DLLs of its own. Nothing is signed with Authenticode, so Windows may warn about a downloaded zip.
