<div align="center">

<img src="assets/branding/crystalarm-icon.svg" width="88" alt="">

# emuGBDS

*Generations in one.*

A Game Boy, Game Boy Color, Game Boy Advance and Nintendo DS emulator for Windows x64, written from scratch in C++17.

**[Download for Windows](https://github.com/Shrxmy/emuGBDS/releases/latest)** · [What's new](CHANGELOG.md) · [Documentation](docs/README.md)

</div>

<p align="center">
  <img src="docs/images/gb-pokemon-red.png" height="190" alt="Pokémon Red on Game Boy">
  <img src="docs/images/gbc-pokemon-crystal.png" height="190" alt="Pokémon Crystal on Game Boy Color">
  <img src="docs/images/gba-pokemon-emerald.png" height="190" alt="Pokémon Emerald on Game Boy Advance">
  <img src="docs/images/ds-pokemon-black.png" height="190" alt="Pokémon Black on Nintendo DS">
</p>

## Play a game

1. Extract the Windows ZIP to a folder you can write to. Keep `SDL2.dll` beside `emugbds.exe`.
2. Launch `emugbds.exe` and drop a `.gb`, `.gbc`, `.gba` or `.nds` file onto the window, or press `Ctrl+O`.

You can start most games directly. Some games need a BIOS or boot ROM dump, and the original DS menu
requires DS BIOS and firmware dumps. Use your own games and system files. None are included.

emuGBDS does not look for new versions. To update, close it, extract the new ZIP and copy the files
inside its folder over the old ones: your settings, saves and states stay. Each release has a `.sha256` file to compare the download with:
`Get-FileHash emuGBDS-0.6.1-windows-x64.zip`.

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
| Motion for gyro and tilt cartridges | right stick, or hold the mouse button on the picture and move away from the middle |
| Sunlight for the Boktai games | **Game → Sunlight** (Dark at first, as the game asks for) |

Change keyboard and gamepad bindings in **Settings → Controls**. To use a real microphone,
open **Settings → Nintendo DS**.

</details>

<details>
<summary><strong>In-game saves, backups and save states</strong></summary>

In-game saves live beside the ROM. For example, `Game.nds` writes to `Game.sav`.
The first time a game saves in each session, Save Vault backs up the previous file
in `Game.sav.vault`. It keeps five copies by default.
A GBA or GB/GBC game that sets its cartridge clock keeps it in `Game.rtc` beside the save, or
preserves the standard 44/48-byte MBC3 RTC trailer when opening an existing mGBA/SameBoy/VBA `.sav`.
The DS's own clock, if you set it, is kept the same way beside the firmware file.

Open **Game → Save backups** to restore or export a copy. Restoring keeps the current
save as a backup and restarts the game. If a save fails, check `rescued-saves` beside
the executable.

Save states live in `states` beside the executable. A state includes the in-game save as it
was then. Loading one does not change `Game.sav`: restart without saving and the later save is
still there. When the game saves after that, `Game.sav` first goes to the backups. If it cannot
be copied there, it is not replaced. Each return to an older state that ends in a save uses one
backup, so raise the number in **Settings → Saves** if you do this often.

Older states (formats 6–8, including early v0.6.0 development builds) lack cartridge save data.
The app asks before loading one. If you saved in the game since making the state, choose **Cancel**
and use the game's **Continue** option. Saving after loading an older state can hang or corrupt progress.
If this happens, check **Game → Save backups** before saving again.
The DS firmware's settings are not part of a state.

A game can be inside a BIOS function when you save a state. It can only go on in the same BIOS, so
keep the same BIOS files on both computers. DS states made with BIOS files always need them. If the one a state needs is missing or another dump,
emuGBDS says so and the running game goes on. Select the file in **Settings → BIOS files**, restart
the game and load the state again. States from before v0.6.0 don't name their BIOS. emuGBDS works it
out from where the CPU was and refuses one it cannot resume, except that it cannot always tell
for a DS state.

**Going back to v0.5.x:** it cannot load states saved by v0.6.0, so copy your `states` folder
before you upgrade. It also lets `Game.nds` and `Game.gba` write to the same `Game.sav`.
Give one of them a different name first, and keep a copy of the save.

</details>

<details>
<summary><strong>BIOS files and the DS menu</strong></summary>

Select your dumps in **Settings → BIOS files**. For GB/GBC boot animations, use `dmg_rom.bin`
(or `mgb_boot.bin`) and `cgb_boot.bin`. For GBA, use `gba_bios.bin`. For the original DS menu,
use `biosnds7.bin`, `biosnds9.bin` and `dsfirmware.bin`.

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
first, it leaves out file names and folders, and nothing is sent. [Privacy](PRIVACY.md)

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

## Credits and acknowledgements

emuGBDS is developed from scratch under a [clean-room policy](CLEAN_ROOM_POLICY.md) using public hardware documentation and community test suites.

- **Libraries**
  - [SDL2](https://github.com/libsdl-org/SDL) — windowing, input, gamepads and audio (zlib License)
  - [Dear ImGui](https://github.com/ocornut/imgui) — interface and debug panels (MIT License)
- **Hardware documentation**
  - [GBATEK](https://problemkaputt.de/gbatek.htm) by Martin Korth (nocash) — Game Boy Advance and Nintendo DS hardware specification
  - [Pan Docs](https://gbdev.io/pandocs/) by the gbdev community — Game Boy and Game Boy Color hardware specification
  - ARMv4T / ARMv5TE Architecture Reference Manuals — ARM7TDMI and ARM946E-S instruction sets
- **Hardware test suites used during verification**
  - [jsmolka's `gba-tests`](https://github.com/jsmolka/gba-tests), `armwrestler-gba`, `rockwrestler`, [nba-emu hardware tests](https://github.com/nba-emu/hw-test), and the [mGBA test suite](https://github.com/mgba-emu/suite)

See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) for full license attribution.

## License

emuGBDS is [MIT licensed](LICENSE). SDL2 and Dear ImGui retain their
[original licenses](THIRD_PARTY_NOTICES.md).

Game Boy, Game Boy Color, Game Boy Advance, Nintendo DS, and all games shown are trademarks of
Nintendo Co., Ltd. and their respective owners. emuGBDS is an independent project and is not
affiliated with or endorsed by Nintendo.
