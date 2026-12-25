# Changelog

## 0.4.0

DS wireless
- Local wireless between emulator windows on one PC: the wifi chip is emulated (beacons, transmit
  and receive, multiplay, radio channels) and frames travel over 127.0.0.1, so nothing leaves the
  PC. Pictochat works, and Pokemon Black's Union Room with battles and trades. Settings > Local
  wireless between windows (DS) turns it off. See the README for how to set up two players.
- Two windows on the same DS ROM no longer overwrite each other's save: the second one says so
  and keeps its in-game saves in memory. The same goes for the DS firmware save and a Slot-2
  cartridge used in two windows.

DS graphics and sound
- 3D: edge marking (cel-shaded outlines), fog, anti-aliasing, and shadow polygons, with no dark
  speckles along the seams of anti-aliased models.
- 3D renders on a second thread alongside the CPUs (same result), and hidden pixels skip shading.
- 2D: mosaic for BGs and OBJs, and main memory display mode (bitmaps streamed from main RAM by
  DMA, e.g. for video), also as display capture source B.
- Microphone: hold V (or click the left stick) to blow into it, or turn on Settings > Use PC
  microphone (DS) to pass your real microphone through.

DS games
- Built-in DS BIOS and firmware: games opened with File > Open ROM run without `biosnds7.bin`,
  `biosnds9.bin` or `dsfirmware.bin` (your own dumps are still needed for the real DS menu and
  for starting GBA games from it). The DS menu now says which files are missing.
- Cartridges with an infrared port (Pokemon HeartGold/SoulSilver, Black/White, Black 2/White 2)
  can reach their save; they no longer say the save data could not be accessed.
- Direct boot (File > Open ROM) sets the post-boot flag as the BIOS does; Pokemon Black/White no
  longer stop on a white screen when opened directly.

GBA and DS
- Save states: Emulation > Save state / Load state, or F5 / F7. One state per game in `states\`
  next to the exe; loading one never rolls back the game's save file.
- `--load-state <file>` starts a headless run from a state.
- Settings and other dialogs are separate windows you can drag outside the emulator window (the
  app now draws with OpenGL).
- Release builds use profile-guided optimization: about 15-25% faster in the scenes measured.
- `tools/smoke-test.py` boots every game in `roms/` headless (on copies) and checks it draws; CI
  builds and tests every push on Windows.

Speed
- About 1.7 to 1.8 times as fast in Pokemon Black and Shadow Dragon, 2.3 to 2.4 times in Devil
  Survivor's 3D intro, and about 3 to 4 times in the GBA games measured, with the same picture.
  The CPUs, both 2D engines, the GBA screen and the DS 3D renderer were all reworked; the 3D renderer
  also uses a third thread on PCs with 4 or more logical CPUs. Numbers: `docs/PERFORMANCE.md`.
- `tools/bench.py` measures every game in `roms/`, and `tools/sampleprof/` shows where the time goes.

GBA accuracy
- Games start in the state the GBA BIOS leaves behind, also without a BIOS file; some programs
  crashed at once before.
- ARM and Thumb corner cases (misaligned loads, empty register lists, PC as an operand, flag-only
  compares with PC as destination), and the CPU's prefetch pipeline.
- Reads past the end of the ROM return the address on the bus, as on hardware, instead of
  repeating the ROM. Classic NES Series cartridges still see their ROM mirrored.
- All 10 jsmolka test ROMs that report a result pass (with a GBA BIOS). `tools/accuracy-test.py`
  runs the test ROMs you put in `tests/roms/` and compares their screens.

Known issues
- GBA: window positions, the display mode, palette and OBJs are read once per frame, so effects
  that change them in the middle of the screen are missing (scrolling, affine and blend changes
  per line work). Reads of unused memory and write-only registers do not return open-bus values.
- GBA without a BIOS file: BIOS reads during an interrupt return the wrong protected value
  (jsmolka's BIOS test 003).
- DS: CPU caches are not modelled (cached memory counts as always hit), the 3D command FIFO never
  stalls the CPU, and hardware sleep behaves like halt.
- DS wireless: DS Download Play and Nintendo Wi-Fi Connection are not supported.

## 0.3.0

DS
- 3D engine: geometry commands and geometry DMA, matrices, lighting, clipping, textures in all
  formats, toon/highlight shading, translucency, and the rear plane, shown as BG0 and usable by
  display capture. Games that draw with 3D (e.g. Devil Survivor) now show their graphics. Not
  yet: fog, edge marking, anti-aliasing, and shadow polygons.
- Display capture: games that swap screens every frame to fill both screens no longer strobe.
- The real DS menu with both slots: File > Slot-1 card and Slot-2 cartridge pick the
  cartridges, and File > Start DS menu boots the menu, which starts either one (the card goes
  through the cartridge's KEY1 encryption stage, as on hardware). Also `--ds-menu`. An empty
  Slot-2 now reads as empty instead of as a DS Option Pak.
- A GBA cartridge can sit in Slot-2 and keeps its save; firmware settings are saved to
  `<firmware>.sav`.
- Fixed a crash when the DS menu starts the Slot-2 GBA game.

GBA and DS
- CPU timing: instructions take their real cycle counts (memory waitstates, WAITCNT, multiplies,
  branches) instead of one cycle each.
- Faster: DS 2D rendering and the CPUs' memory access; on CPUs with performance and efficiency
  cores the emulator stays on the performance cores. Busy DS menu transitions no longer stall.
- Lower memory use: exact-size ROM loads, and each core is allocated only when used.

App
- Application icon (`assets/branding`).

## 0.2.0

First public build. Windows x64; no BIOS, firmware, or game files are included.

GBA
- Cartridge saves: SRAM/FRAM, FLASH 64K/128K, and EEPROM, picked from the ROM and
  written to `<rom>.sav` next to the ROM (Fire Emblem can now save).
- Cartridge real-time clock: Pokemon Ruby/Sapphire/Emerald no longer report a
  dead battery; the clock follows the PC's time.
- Full sound: the four PSG channels (square, wave, noise) join Direct Sound.

DS
- Sound: all 16 channels (PCM8/PCM16/IMA-ADPCM, square, noise), mixer, and capture.
- About 3x faster 2D rendering; games run above full speed on typical PCs.
- 3D is not emulated yet: games that draw with it (e.g. Devil Survivor) show blank
  layers.

App
- Gamepad support (hot-plug, rebindable), volume slider and mute (`M`).
- `Esc` leaves fullscreen before it quits; optional pause when unfocused.
- BIOS files are also found in `bios\` next to the executable.

Project
- Licensed under MIT.

## 0.1.0

- In-house GBA core with video, Direct Sound audio, and input.
- In-house DS core: both CPUs, 2D video, input, cartridge and save chip, and the
  real BIOS/firmware handoff to GBA mode.
- SDL2 + Dear ImGui app: ROM picker and drag-and-drop, pause/step/fast-forward,
  window scale and DS layout, settings, and debug panels.
