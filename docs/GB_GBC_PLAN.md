# v0.7.0 Plan: Game Boy and Game Boy Color Core (`ingb`)

Design plan for adding a clean-room, in-house Game Boy (DMG), Game Boy Pocket (MGB), and
Game Boy Color (CGB) core to emuGBDS after v0.6.0 ships.

## Goals

- One in-house C++17 core (`ingb`) supporting DMG, MGB, and CGB modes cleanly alongside `ingba` and `inds`.
- Optional user-supplied boot ROMs (`dmg_rom.bin`, `mgb_boot.bin`, `cgb_boot.bin`, `cgb0_boot.bin`) for original
  boot animations, plus direct hardware-accurate post-boot startup when no boot ROM is supplied.
- Full save protection via the existing `SaveFile`, `SaveVault`, `SaveLocks`, and `SettableClock` infrastructure,
  extended to detect shared `.sav` collisions across `.gb`, `.gbc`, `.gba`, and `.nds`.
- Zero regressions on GBA and DS accuracy, performance, or save-state compatibility.

## Architecture & Module Boundaries

Keep GB/GBC self-contained under `host/include/emugbds/ingb/` and `host/src/ingb/`, mirroring `ingba` and `inds`
(nothing leaks into `arm/`, `ingba/`, or `inds/`):

```text
main.cpp / frontend (App, Session, Settings)
  -> RuntimeKernel
      -> IEmuCore adapters
          -> InHouseGbCoreAdapter  -> ingb  (SM83: DMG / MGB / CGB)
          -> InHouseGbaCoreAdapter -> ingba (ARM7TDMI)
          -> InHouseDsCoreAdapter  -> inds  (ARM946E-S + ARM7TDMI)
```

### Planned `ingb` Modules

| Module | Owns |
| --- | --- |
| `Sm83Cpu.{h,cpp}` | Sharp SM83 interpreter (all 256 base + 256 `CB` opcodes), M-cycle-accurate stepping, `HALT` / `HALT` bug, `STOP` (including CGB speed switch), `IME` delayed enable (`EI`), interrupt dispatch |
| `MemoryBus.{h,cpp}` | 16-bit address space (`0000h-FFFFh`), boot ROM overlay (`FF50h`), WRAM banks 0-7 (CGB `SVBK`), HRAM, OAM DMA (`FF46h`), CGB HDMA/GDMA (`FF51h-FF55h`), `IE`/`IF`, joypad (`FF00h`), serial (`FF01h-FF02h` disconnected behavior) |
| `Cartridge.{h,cpp}` | ROM header parser (`.gb`/`.gbc`, CGB flag `0143h`, cartridge type `0147h`, ROM/RAM sizes, logo/header checksums), mappers: ROM-only, MBC1 (including multicart quirks), MBC2 (512×4-bit built-in RAM), MBC3 (+ latched RTC via `core::SettableClock` saved to `<rom>.rtc`), MBC5 (+ rumble flag), battery `.sav` via `core::BatteryFile` |
| `Timers.{h,cpp}` | System 16-bit internal counter (`DIV`), `TIMA`/`TMA`/`TAC` falling-edge clocking, overflow reload delay, and write-during-reload edge cases |
| `Ppu.{h,cpp}` | 160×144 scanline/mode state machine (OAM scan, pixel transfer, H-Blank, V-Blank), BG/Window/OBJ fetching, DMG 4-shade palette + CGB 8×4 BG/OBJ palettes, VRAM banking (`VBK`), CGB priority rules, `STAT` IRQ blocking |
| `Apu.{h,cpp}` | 4 channels (Pulse 1 + sweep, Pulse 2, Wave + wave RAM quirks, Noise), frame sequencer (512 Hz length/envelope/sweep), stereo panning (`NR50`/`NR51`/`NR52`), resampled to 32768 Hz stereo to match `RuntimeKernel` |
| `Core.{h,cpp}` | Reset, model selection (Auto/DMG/MGB/CGB), boot ROM vs post-boot register initialization, frame stepping (70,224 T-cycles/frame, double-speed CGB handling), deterministic `StateStream` save states (including embedded cartridge RAM & RTC) |

Build ownership: add `EMUGBDS_INHOUSE_GB_SOURCES` to root `CMakeLists.txt` and link into `emugbds_core`, matching `EMUGBDS_INHOUSE_GBA_SOURCES` and `EMUGBDS_INHOUSE_DS_SOURCES`.

## Runtime, Boot Policy & Frontend Integration

1. **Core & Runtime enums (`host/include/emugbds/core/Types.h`, `RuntimeKernel`)**
   - Extend `EmuMode` and `ModeHint` with `GB` (with DMG/MGB/CGB hardware variant inside `BootRequest` / `GbModel` setting: `Auto`, `DMG`, `MGB`, `CGB`).
   - Add `gb_core_` to `RuntimeKernel` and `InHouseGbCoreAdapter` in `host/src/cores/`.
   - Keep GBA/DS Slot-2 transition flow completely untouched.

2. **Boot ROM detection & validation (`host/include/emugbds/boot/BootPolicy.h`)**
   - Extend `DetectDefault*` and `SystemFile` for optional boot ROMs under `bios/gb-bios/`:
     - `dmg_rom.bin` (256 B)
     - `mgb_boot.bin` (256 B)
     - `cgb_boot.bin` / `cgb0_boot.bin` (2,304 B)
   - Never bundle or commit any boot ROMs; validate sizes & non-blank dumps in `CheckSystemFile` and surface status in **Settings → BIOS files**.
   - Auto model policy: `.gbc` or header CGB-only (`0xC0`) / CGB-enhanced (`0x80`) defaults to CGB; plain `.gb` defaults to DMG (overridable per-game to DMG/MGB/CGB, including DMG-on-CGB palettes).

3. **Save Vault & cross-system collision protection (`BootPolicy`, `SaveFile`, `Session`)**
   - Generalize `SharedSaveWarning` beyond `.nds`/`.gba` pairs to check all four extensions (`.gb`, `.gbc`, `.gba`, `.nds`) sharing a filename stem (`Game.sav`).
   - Reuse `core::BatteryFile`, `core::SaveVault`, `core::SaveLocks`, and `core::SettableClock` (`Game.rtc` for MBC3 RTC games like *Pokémon Gold/Silver/Crystal*).
   - Embed cartridge RAM (and MBC3 RTC state) inside GB/GBC save states from day one, using the same safe restore-and-backup flow as v0.6.0.

4. **Frontend (`App`, `Settings`, CLI)**
   - Accept `.gb` and `.gbc` in file open, drag-and-drop, recent games, `Game → Properties`, and CLI (`--mode gb --gb <rom>`).
   - Output 160×144 ABGR frames with integer/aspect-preserving scaling (10:9) and optional DMG palette presets (classic green, pocket gray, neutral).
   - Map GB buttons (`A`, `B`, `Start`, `Select`, D-pad) directly onto existing gamepad/keyboard bindings with per-game overrides.

## Staged Implementation Milestones

1. **Milestone 1 — SM83 CPU, Timers & Cartridge Basics**
   - Implement `Sm83Cpu`, `Timers`, `MemoryBus`, ROM-only + MBC1, and unit tests (`unit_gb-cpu`).
   - Gate: pass Blargg `cpu_instrs` (all 11 sub-tests) and `instr_timing`.
2. **Milestone 2 — DMG PPU, Joypad, Boot ROMs & MBC2/3/5**
   - Implement scanline/mode PPU, OAM DMA, DMG/MGB boot ROM support, MBC2/MBC3(+RTC)/MBC5, and `.sav`/`.rtc` persistence.
   - Gate: pass `dmg-acid2`, Blargg `mem_timing`, Mooneye timer/MBC/boot tests, and boot commercial DMG titles (*Tetris*, *Pokémon Red/Blue*, *Link's Awakening*).
3. **Milestone 3 — GBC Mode & APU**
   - Implement CGB double speed, VRAM/WRAM banking, HDMA/GDMA, CGB palettes & priority, `cgb_boot.bin` / `cgb0_boot.bin`, and full 4-channel APU.
   - Gate: pass `cgb-acid2`, Blargg `dmg_sound` / `cgb_sound`, and boot commercial GBC titles (*Pokémon Crystal* with RTC, *Zelda: Oracle of Ages/Seasons*, *Shantae*).
4. **Milestone 4 — Frontend, Save States & Regression Matrix**
   - Wire `RuntimeKernel`, `App` UI, `Settings → BIOS files`, cross-system `SharedSaveWarning`, deterministic save states, and `tools/accuracy-test.py` + `tools/play-test.py` records.
   - Gate: zero regressions across existing GBA & DS tests (`ctest`, 30/30 GBA/DS accuracy checks, 26/26 gameplay replays).
