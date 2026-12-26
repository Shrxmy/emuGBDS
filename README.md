<div align="center">

<img src="assets/branding/crystalarm-icon.svg" width="128" alt="emuGBDS icon">

# emuGBDS

**A clean-room Game Boy Advance and Nintendo DS emulator, written from scratch in C++17.**

[![Release](https://img.shields.io/github/v/release/Shrxmy/emuGBDS?label=release)](https://github.com/Shrxmy/emuGBDS/releases/latest)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
![Platform: Windows x64](https://img.shields.io/badge/platform-Windows%20x64-lightgrey.svg)

<img src="docs/images/gba-fire-emblem.png" height="256" alt="Fire Emblem (GBA)">&nbsp;
<img src="docs/images/ds-fire-emblem-shadow-dragon.png" height="256" alt="Fire Emblem: Shadow Dragon (DS)">&nbsp;
<img src="docs/images/ds-devil-survivor.png" height="256" alt="Shin Megami Tensei: Devil Survivor (DS, 3D engine)">

<sub>Fire Emblem (GBA) · Fire Emblem: Shadow Dragon (DS) · Devil Survivor (DS, 3D engine)</sub>

</div>

Both cores are in-house: every piece of hardware is written from documentation
([GBATEK](https://problemkaputt.de/gbatek.htm)) and observed behaviour, never from
another emulator's source. See [`CLEAN_ROOM_POLICY.md`](CLEAN_ROOM_POLICY.md).

## Features

**Game Boy Advance**
- ARM7TDMI with real instruction timings (memory waitstates, WAITCNT, multiplies, branches).
- Video drawn line by line (all BG modes, sprites, windows, mosaic, blending), sound (Direct Sound and the four PSG channels), timers, DMA.
- Cartridge saves (SRAM/FRAM, FLASH 64K/128K, EEPROM) and the real-time clock.
- Runs with or without a GBA BIOS file.

**Nintendo DS**
- ARM9 and ARM7 with cycle timing (including the ARM9 caches), CP15, the math unit, IPC, timers, DMA and the RTC.
- Both 2D engines, display capture, and the **3D engine**: geometry, lighting, clipping,
  textures in every format, toon/highlight shading, translucency, edge marking, fog,
  anti-aliasing and shadow polygons.
- All 16 sound channels with capture; touchscreen; microphone (PC mic or a "blow" key); save chips.
- Boots the **real DS menu** from your BIOS and firmware, with a card in Slot-1 and a GBA
  cartridge in Slot-2 (it can start either, as on hardware). Games can also boot directly.
- **Local wireless** between emulator windows on one PC (nothing leaves the PC): Pictochat,
  and Pokémon Black/White's Union Room with battles and trades.

**App**
- Open a ROM from the start page or the menu, or drop it on the window. Recent games can be pinned or
  removed, and show how long you played. Dark and light themes, or the one Windows uses.
- Pause, frame step, fast-forward, whole-number scaling, DS screen layouts with swap and gap,
  fullscreen with nothing but the game (and its speed, if you like).
- Keyboard and gamepad (hot-plug), game buttons and shortcuts all rebindable; volume and mute.
- 12 save-state slots per game with pictures, times and names (`F6`); `F5` / `F7` for the first one.
- Backups of each game's own save, to restore or export in the app.
- Window size, DS layout, sound and controls can be set per game.
- Debug panels: live CPU/IO state, layer toggles, screenshots, memory dumps.

**Not yet:** online play (Nintendo Wi-Fi Connection); wireless between different PCs.

## Getting started

1. Download `emuGBDS-<version>-windows-x64.zip` from
   [Releases](https://github.com/Shrxmy/emuGBDS/releases) and unzip it anywhere. No
   installer or Visual C++ runtime is needed.
2. Optional for DS games started with **File > Open ROM**: emuGBDS includes built-in DS BIOS
   and firmware replacements (slightly less accurate than real dumps). Your own dumps are still
   needed for the real DS menu and starting GBA games from it (none are included). Either set
   them in **File > Settings > BIOS files**, or place them next to `emugbds.exe`:

   ```
   emugbds.exe
   bios\
     gb-bios\gba_bios.bin        GBA BIOS
     nds-bios\biosnds7.bin       DS ARM7 BIOS (optional for direct boot; needed for the DS menu)
     nds-bios\biosnds9.bin       DS ARM9 BIOS (optional for direct boot; needed for the DS menu)
     nds-bios\dsfirmware.bin     DS firmware (optional for direct boot; needed for the DS menu)
   ```

   The `bios\` folder is also found in the working folder or up to two folders above the exe.
3. Run `emugbds.exe` and pick a game with **File > Open ROM** (`Ctrl+O`), or drag a `.gba`
   or `.nds` file onto the window.

### The DS menu and both slots

**File > Slot-1 card** and **File > Slot-2 cartridge** choose the cartridges, and
**File > Start DS menu** boots the real menu, which can start the DS game or the GBA game.
A DS game also sees the Slot-2 cartridge and its save, as Pokémon Diamond/Pearl/Platinum
need for Pal Park.

### Local wireless

Open one window per player, each with **its own ROM file and `.sav`**: copy the ROM under another
name (`Game.nds` and `Game 2.nds`), since a save goes with the ROM's name. A second window on the
same ROM file can play, but it says so and does not keep its in-game saves. Then use the game's
wireless features as usual. **Settings > Nintendo DS > Local wireless** turns it off.

<img src="docs/images/ds-local-wireless-pokemon-black.png" width="528" alt="Pokémon Black in two windows: one player proposes a battle in the Union Room, the other is asked to accept it">

Tested with Pictochat and Pokémon Black (Union Room, battles, trades); other games may not work
yet. Two things to know:

- Use in-game saves and fresh starts when linking, not save states. Loading a state during a
  session ends it with the game's communication error, and two states made while running alone
  can share one wifi address, so the windows cannot see each other.
- Two windows need about twice the CPU, so demanding scenes can drop below 60 fps on a laptop. A
  window that stops for seconds (paused, or the PC busy) can end the session.
- Save protection covers the Slot-1 card, the Slot-2 cartridge and the DS firmware save
  (`dsfirmware.sav`): a second window still loads them, says which ones are in memory, and never
  writes them.
  GBA games are guarded the same way.

### Where things are saved

| What | Where |
|---|---|
| Game saves | `<rom>.sav` next to each ROM |
| Save backups (Save Vault) | The previous in-game saves, five unless you change it, in `<rom>.sav.vault\` beside the save |
| Exported backups | `exports\` next to the exe |
| Saves that could not be written | `rescued-saves\` next to the exe |
| What went wrong and when | `emugbds.log` next to the exe; it never leaves the PC |
| DS firmware settings (name, birthday, language, touch calibration) | `dsfirmware.sav` next to your firmware dump; the dump itself is never modified |
| App settings, also the ones per game | `emugbds.ini` next to the exe |
| Screenshots (BMP) and memory dumps | `screenshots\` and `dumps\` next to the exe |
| Save states | `states\<game>-<id>.state` (slot 1) and `...-slot2.state` to `-slot12.state` next to the exe, each with its picture and name inside; they hold everything except your save files, which a load never rolls back |

### Recover an earlier in-game save

The first time a game writes to disk after you open it, emuGBDS copies the existing
`.sav` into its backups. Later autosaves in the same session leave that copy alone.
A brand-new game has no previous save to copy. These are the saves you make inside a
game; save states (`F5`, `F6`) are something else and stay separate.

1. Open **Game > Save backups**, or right-click the game on the start page.
2. Pick one by its date and choose **Restore**. The current save becomes the newest
   backup, so a restore can be undone. A running game starts again with the restored save.

Damaged backups are marked and cannot be restored, only exported. A game open in another
window has to be closed there first. **Settings > Saves** sets how many backups to keep (1-20).
If the status bar says **Saved without backup**, the game saved normally but the copy could not
be made: check free space and write access. The files are plain copies, so they also work by
hand: with every window closed, copy `previous-1.sav` (the newest) over the `.sav`.

If a save cannot be written at all, emuGBDS says so before closing the game and puts it in
`rescued-saves\`.

## Controls

| Console | Keyboard | Gamepad |
|---|---|---|
| A / B | `Z` / `X` | right / bottom face button |
| X / Y (DS) | `D` / `C` | top / left face button |
| L / R | `A` / `S` | shoulders |
| Start / Select | `Enter` / `Right Shift` | Start / Back |
| D-pad | arrow keys | D-pad or left stick |
| Touchscreen (DS) | left mouse button on the bottom screen | — |
| Blow into the microphone (DS) | hold `V` | left stick click |

Face buttons go by position, as on a Nintendo pad. Keys and buttons can be changed in
**Settings > Controls**, or for one game in **Settings > This game**. For games that listen to the
microphone, **Settings > Nintendo DS > Use the PC microphone** passes your real microphone through.
**Game > Close the DS lid** puts most games to sleep until it opens again.

| Hotkey | Action |
|---|---|
| `Ctrl+O` / `Ctrl+R` / `Ctrl+,` | open ROM / restart the game / settings |
| `F8` / `F3` | swap the DS screens / show the speed over the picture |
| `P` / `N` | pause / step one frame while paused |
| hold `Tab` (or right trigger) | fast-forward |
| `M` | mute |
| `F1` | CPU/IO panel |
| `F5` / `F7` / `F6` | save state / load state / all save states |
| `F11` / `F12` | fullscreen / screenshot |
| `Esc` | close what is open, then leave fullscreen, then quit (asks first while a game runs) |

All of them but `Esc` can be changed in **Settings > Controls**.

## Command line

```powershell
emugbds.exe game.gba                                   # start a game
emugbds.exe game.nds --slot2 game.gba                  # DS game with a GBA cartridge in Slot-2
emugbds.exe --ds-menu --nds game.nds --slot2 game.gba  # the real DS menu with both slots
emugbds.exe --mode ds --slot2 game.gba --interactive   # DS menu with only the GBA cartridge
emugbds.exe game.gba --frames 600 --debug-stats        # run headless and print state
```

`--frames N` runs headless for N frames (add `--interactive` to keep the window), and
`--load-state <file>` starts that run from a save state; `--uncapped` removes the speed limit. BIOS paths can be given with `--bios-gba`, `--bios-nds7`,
`--bios-nds9` and `--firmware-nds`. Without the DS BIOS and firmware, the DS menu boot is
simulated and switches straight to the Slot-2 game. `emugbds.exe --help` lists every option.

## Building from source

Requires Windows, Visual Studio 2022 (MSVC) and CMake 3.20 or newer. SDL2 is vendored in `sdl/`.

```powershell
cmake --preset msvc-release
cmake --build --preset build-msvc-release
ctest --test-dir .\build -C Release --output-on-failure
```

The app is `build\Release\emugbds.exe`. To make the release zip, run `cpack -G ZIP -C Release`
inside `build\`.

New to the code? Start with [`docs/README.md`](docs/README.md), then
[`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md). Contributions: [`CONTRIBUTING.md`](CONTRIBUTING.md).
Changes per version: [`CHANGELOG.md`](CHANGELOG.md).

## License

emuGBDS is released under the [MIT License](LICENSE). Bundled third-party code (SDL2,
Dear ImGui) keeps its own license; see [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md).

No BIOS, firmware or game files are included or distributed; use dumps of hardware and games
you own. `bios/` and `roms/` are git-ignored for local files. Game names and screenshots are
shown only to illustrate compatibility; they belong to their respective owners.
