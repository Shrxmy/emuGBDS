<div align="center">

<img src="assets/branding/crystalarm-icon.svg" width="88" alt="">

# emuGBDS

*From one screen to two.*

A Game Boy Advance and Nintendo DS emulator for Windows x64, written from scratch in C++17.

**[Download for Windows](https://github.com/Shrxmy/emuGBDS/releases/latest)** · [What's new](CHANGELOG.md) · [Documentation](docs/README.md)

</div>

<p align="center">
  <img src="docs/images/gba-fire-emblem.png" width="40%" alt="Fire Emblem on Game Boy Advance">
  <img src="docs/images/ds-fire-emblem-shadow-dragon.png" width="18%" alt="Fire Emblem: Shadow Dragon on Nintendo DS">
  <img src="docs/images/ds-devil-survivor.png" width="18%" alt="Devil Survivor on Nintendo DS">
</p>

## Play a game

1. Extract the Windows ZIP to a folder you can write to. Keep `SDL2.dll` beside `emugbds.exe`.
2. Launch `emugbds.exe` and drop a `.gba` or `.nds` file onto the window, or press `Ctrl+O`.

You can start most games directly. Some games need a BIOS dump, and the original DS menu
requires DS BIOS and firmware dumps. Use your own games and system files. None are included.

Press `Ctrl+,` to open **Settings**. Choose **This game** to give a game its own controls,
sound, window size or DS screen layout.

## Quick reference

<details>
<summary><strong>Controls and shortcuts</strong></summary>

| Action | Default |
| --- | --- |
| Move | Arrow keys |
| A / B | `Z` / `X` |
| X / Y on DS | `D` / `C` |
| L / R | `A` / `S` |
| Start / Select | `Enter` / `Right Shift` |
| DS touchscreen / microphone | Click the touch screen / hold `V` to blow |
| Pause / step one frame | `P` / `N` while paused |
| Fast-forward | Hold `Tab` or the right trigger |
| Save / load slot 1 | `F5` / `F7` |
| All 12 save slots | `F6` |
| Swap DS screens | `F8` |
| Fullscreen / screenshot | `F11` / `F12` |
| Mute / show speed | `M` / `F3` |
| Restart | `Ctrl+R` |

Change keyboard and gamepad bindings in **Settings → Controls**. To use a real microphone,
open **Settings → Nintendo DS**.

</details>

<details>
<summary><strong>In-game saves, backups and save states</strong></summary>

In-game saves live beside the ROM. For example, `Game.nds` writes to `Game.sav`.
The first time a game saves in each session, Save Vault backs up the previous file
in `Game.sav.vault`. It keeps five copies by default.

Open **Game → Save backups** to restore or export a copy. Restoring keeps the current
save as a backup and restarts the game. If a save fails, check `rescued-saves` beside
the executable.

Save states live in `states` beside the executable. Loading one leaves the in-game save
alone.

**Going back to v0.5.x:** it cannot load states saved by v0.6.0, so copy your `states` folder
before you upgrade. It also lets `Game.nds` and `Game.gba` write to the same `Game.sav`.
Give one of them a different name first, and keep a copy of the save.

</details>

<details>
<summary><strong>BIOS files and the DS menu</strong></summary>

Select your dumps in **Settings → BIOS files**. For GBA, use `gba_bios.bin`. For the
original DS menu, use `biosnds7.bin`, `biosnds9.bin` and `dsfirmware.bin`.

Open **File → Cartridge slots** to put a DS card, a GBA cartridge or both into the DS. Play the
DS game with the cartridge beside it, or select **Start DS menu** and pick there. The GBA cartridge
is remembered for that DS game and goes back in whenever you open it, until you eject it.
A running game keeps its cartridges until the next start.

`Game.nds` and `Game.gba` in one folder would share `Game.sav`, so they cannot go in together.
Opening either alone keeps progress in memory only. Before playing, give one ROM a different
name and rename its save to match if you know which game it belongs to. [What was tested](docs/DUAL_SLOT.md)

</details>

<details>
<summary><strong>DS local wireless on one PC</strong></summary>

Open one window per player. Use separately named ROM copies such as `Game.nds` and
`Game 2.nds` so each player has a separate save. A second window using the same save
keeps its changes in memory only.

Start both games normally and use their wireless menus. Loading a save state can
disconnect the session. Local play has been tested with PictoChat and Pokémon Black
battles and trades. Online play and connections between PCs are unsupported.

[See a Pokémon Black session](docs/images/ds-local-wireless-pokemon-black.png)

</details>

Something wrong? **Tools → Diagnostic report** writes a text file for a bug report. You see all of it
first, it leaves out file names and folders, and nothing is sent.

## Build from source

Use Visual Studio 2022 with C++ support and CMake. For the desktop app, install SDL2
or follow the [Windows build setup](.github/workflows/ci.yml) to supply the x64 library and DLL.

```powershell
cmake --preset msvc-release
cmake --build --preset build-msvc-release
ctest --test-dir build -C Release --output-on-failure
```

The executable is `build\Release\emugbds.exe`. Run it with `--help` for command-line options.

[Architecture](docs/ARCHITECTURE.md) · [Contributing](CONTRIBUTING.md) · [Clean-room policy](CLEAN_ROOM_POLICY.md)

## License

emuGBDS is [MIT licensed](LICENSE). SDL2 and Dear ImGui retain their
[original licenses](THIRD_PARTY_NOTICES.md).
