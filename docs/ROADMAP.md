# Development Roadmap

## Release plans

Finish 0.6.0 stabilization before starting the next core.

### 0.6.1 — Game Boy and Game Boy Color (Done)

- Implemented the clean-room `ingb` core with separate Game Boy (DMG) and Game Boy Color (CGB) modes:
  SM83 CPU, timers, OAM DMA, 160x144 DMG/CGB PPU, CGB banking/GDMA/HDMA/double speed, and 4-channel 32,768 Hz stereo APU.
- Implemented ROM-only, MBC1, MBC2, MBC3 with RTC (both `.rtc` sidecar and 44/48-byte mGBA/SameBoy/VBA `.sav` trailers),
  and MBC5 (with rumble flag), plus optional DMG/MGB/CGB boot ROMs.
- Integrated `.gb` and `.gbc` into the unified frontend, CLI, Save Vault, and four-way same-name save collision checks,
  alongside a hidden-by-default console setting and native Windows Explorer file dialogs.
- Still open for follow-up polish: full Blargg / Acid2 conformance sweeps.
- Added for 0.8.0: Super Game Boy palettes and borders, and the link cable between two windows on one PC (two to four for the GBA's Multi-Player mode).

### 0.7.0 — Nintendo DSi

Target `0.7.0` for DSi bring-up and boot exploration. Check the BIOS pair, firmware and
NAND for consistency. Use a disposable NAND copy and verify the original stays
unchanged. Test regular DS mode separately. Decide the scope of playable DSi
support after measuring what boots and which hardware features are missing.

Keep all user-supplied system files out of source control and release packages.

## GBA and DS development history and open issues

## Phase 1: Stabilize In-House GBA Core

Goal: reliable boot + correct video init on more commercial ROMs.

1. CPU state model hardening
   - Implement proper ARM banked registers and mode switching semantics.
   - Validate exception entry/return paths.
2. Interrupt model
   - Correct IRQ trigger/ack timing and IF/IE/IME interaction.
   - Add deterministic tests for IRQ flow.
3. BIOS/SWI coverage
   - Expand SWI behavior accuracy for titles that still stall at startup.
4. Timer + DMA timing
   - Improve non-immediate DMA triggers and timer coupling.
5. More rendering paths
   - Beyond basic mode3/mode4 smoke, expand to BG/sprite paths incrementally.

Status in 0.5.0: windows, display mode, palette and OBJs per scanline, open bus, DMA bus time and
keypad interrupts are done. All 10 jsmolka suites that report a result pass with a GBA BIOS, and
BIOS test 003 also without one. Pokemon Emerald and Fire Emblem run without a BIOS file.
Since 0.5.1: display registers written within a scanline split it at that pixel, the math, affine,
unpacking and reset BIOS functions work without a BIOS file, and save states resume to the cycle.
In 0.6.0: opcode fetches with the cartridge prefetcher, waits for video memory, DMA one unit at a time, the interrupt delay,
settable cartridge clocks, the BIOS sound driver, and gyro and tilt sensors.
Still missing or simplified:
- Palette, OAM and VRAM writes within a line show from the next register write or line on. Backgrounds and
  objects are not fetched ahead of the pixel, as the hardware does; only the waits of the CPU and DMA for them are counted.
- A few cycles against nba-emu's hardware tests: a copy or timer read right after HALT is 1-2 off, DMA3 counting down over a 128 KiB
  cartridge boundary 2, and an interrupt taken back by IE after exactly 3 instructions still comes on a console. The archived
  exact-timing also disagrees by one sample (2 cycles) on the H-Blank interrupt and DMA, and by 3 cycles on video capture DMA.
  Starting that DMA a cycle later would mend the first two, but breaks its VCOUNT value and the newer status-irq-dma, which passes.
- mGBA's test suite passes with and without a BIOS file, but for 6 values of "H-blank bit start". The suite's downloadable ROM
  cannot give its own reference values: its loops go round every 8 cycles, and 87h is not on that grid. Its second timer read
  also comes three one-cycle instructions later after HALT than the first, so H-Blanks 1232 cycles apart read as 4D3h, as they
  do here, and not 4D0h. They must be from another build of it. The multi-player transfers count as skipped there: they need a
  second console.
- The link cable carries Multi-Player mode only, checked with test programs and not yet with a game. In the other modes the serial port
  answers as with nothing plugged in, and UART mode sends nothing.
- Without a BIOS file, CpuSet and CpuFastSet run as ARM code of our own in the built-in BIOS, and unpacking moves the data at
  once and then waits as long as a BIOS does (it does not wait for the picture when it unpacks to VRAM). Div, DivArm, Sqrt, ArcTan,
  ArcTan2, CpuSet, CpuFastSet, Halt and IntrWait take as long to the cycle as with a BIOS file, in 1,100 calls compared.
  RegisterRamReset takes no time.
  The music player functions (SWI 20h-24h) need a BIOS file: nothing describes them. MultiBoot reports that no console answered.
- STOP freezes the LCD, timers and sound with the CPU, to the end of the frame it began in. The picture stays; a console turns it off.
- The tilt and gyro sensors were checked through their registers only. No game that reads them was at hand (our WarioWare:
  Twisted! is patched to use buttons and does not react to its gyro), so which way is which, and how far, follows the documents.
- The light sensor responds in all three Boktai games. All three passed early gameplay tests,
  including saving and continuing. See [compatibility](COMPATIBILITY.md) for the editions and areas tested.

## Phase 2: GBA Audio Correctness

Goal: stable pitch and sync.

1. Establish APU clock/timer coupling baseline.
2. Add ring buffer with fixed sample rate output.
3. Sync audio production to frame pacing in runtime.
4. Add tests for sample count consistency and basic FIFO behavior.

## Phase 3: DS Core Bring-Up (In-House)

Goal: an in-house DS core that plays commercial games.

1. Done: shared ARM CPU (ARMv4T/ARMv5TE) running both DS CPUs.
2. Done: ARM9/ARM7 memory maps with TCM (CP15) and WRAMCNT; direct boot.
3. Done: interrupt controllers, IPC sync/FIFO, timers, DMA, LCD timing,
   HALTCNT GBA mode as the real DS -> GBA transition.
4. Done: the real BIOS and firmware boot (ds-firmware with all NDS images):
   empty cartridge slot, SPI (firmware flash, power management, touchscreen),
   RTC, math unit, VRAM banking, both 2D engines, buttons and touch. Picking
   "Start GBA game" makes the firmware write HALTCNT and the GBA core takes over.
5. Done: commercial DS games boot to their menus (cartridge reads, save chip
   with `.sav` files). Shadow Dragon plays its menus and story
   scenes.
6. Done: DS sound (all channel formats, mixer, capture), paced in real time
   through the audio queue.
7. Done: CPU cycle timing on both cores; the real DS menu with both slots
   (KEY1 card boot, Slot-2 GBA start); display capture; the 3D engine
   (Devil Survivor shows its graphics).
8. Done: the remaining 3D features (fog, edge marking, anti-aliasing, shadow
   polygons), 2D mosaic and the main-memory display FIFO, microphone, and save
   states.
9. Done: the wifi chip and local wireless between windows on one PC, with multiplay
   and radio channels. Pictochat and Pokemon Black's Union Room, battles and trades
   work.
10. Done: speed. Headless on two cores, every DS game measured runs at about 245 fps
    or more (`docs/PERFORMANCE.md`).
11. Done in 0.5.0: ARM9 cache timing, the 3D command FIFO's size and speed, exact
    timer reads, lid and sleep mode, and sound channel addition and capture bugs.
    Next: DS Download Play (`docs/DUAL_SLOT.md` says what is missing); ARM9 interpreter speed, the limit in every DS game
    measured; and a test ROM for what rockwrestler leaves out (its tests all pass, see `docs/COMPATIBILITY.md`).
12. In 0.6.0: H-Blank length, polygon memory and its overflow, capture to the bank on display, the BIOS volume table and ARM9
    IntrWait; interrupts, the LCD, timers, cartridge and SPI transfers at their exact cycle; the cartridge's and firmware's speed;
    DMA mode 3, windows that wrap into V-Blank, overlapping VRAM banks, touch pressure and microphone gain. Missing or simplified:
    - DMA mode 3 (start of display) keeps the pace measured on the GBA. No DS measurement of it was found.
    - The ARM7 waits for the ARM9's full 3D FIFO only while its code runs from main memory, not for single accesses there.
    - Writing overlapping VRAM banks just the value they gave together does not make them equal.
    - Touch pressure uses typical plate resistances, and headphones always count as plugged in.
    - The clock's alarms, minute and frequency interrupts work and wake a sleeping console. They were checked against the data sheet
      with test programs, not yet with a game. They outlast a console reset, but not closing the game (they
      are not in the `.rtc` file), and come on a grid of 1/128 s.
    - An 8K save chip may be FRAM, which is never busy, or EEPROM, and nothing in the save file tells which. It counts as FRAM from the
      moment a game does not wait for it.
    - Without BIOS files, calls a console does not know stop the game with an error. A console hangs there.

## Phase 4: Runtime and Tooling

Goal: better debugging speed and confidence.

0. Done: interactive app with menus, ROM picker and drag-and-drop, pause /
   frame step / fast-forward, window scale, DS layout, fullscreen, key
   rebinding, a settings file, a DS save-chip picker, and debug panels (live
   CPU/IO state, layer toggles, screenshots, memory dumps).
   0.5.0 adds the start page, themes, status bar, one Settings window, save-state
   slots with pictures, settings per game, and automatic save backups with a window to restore them.
   Later work includes rewind, input recording, an accuracy inspector, a
   multiplayer workspace, link cable, and wireless between PCs.
1. Add optional trace channels (`cpu`, `irq`, `dma`, `swi`, `video`).
2. Add per-frame debug snapshot dumps for reproducible bug reports.
3. Done in 0.5.0: tests split by subsystem, UI tests on the real app, optional endurance tests.
4. Done: scripted play from power-on with pictures and states, states checked across builds, long
   headless runs, and compatibility records (`docs/TESTING.md`).

## Definition of "Playable Enough" Milestone

For GBA:
- boots at least one target commercial game from intro to basic gameplay
- stable video output
- audio present with acceptable pitch and timing
- no rapid unsupported-instruction growth during first few minutes
