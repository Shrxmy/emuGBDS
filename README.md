<div align="center">

<img src="assets/branding/crystalarm-icon.svg" width="88" alt="emuGBDS icon">

# emuGBDS

*Generations in one.*

A lightweight Game Boy, Game Boy Color, Game Boy Advance, Nintendo DS and experimental Nintendo DSi emulator for Windows, Linux and macOS, built from scratch in C++17.

**[Download Latest Release](https://github.com/Shrxmy/emuGBDS/releases/latest)** (Windows x64 · Linux x64 · macOS Apple Silicon) · [Changelog](CHANGELOG.md) · [Docs](docs/README.md)

</div>

<p align="center">
  <img src="docs/images/ui-start.png" width="49%" alt="emuGBDS start screen with recent games">
  <img src="docs/images/ui-gba.png" width="49%" alt="Pokemon Emerald running in emuGBDS">
</p>
<p align="center">
  <img src="docs/images/ui-ds.png" width="66%" alt="Pokemon Black running side by side in emuGBDS">
  <img src="docs/images/ui-gbc.png" width="32%" alt="Pokemon Crystal running in emuGBDS">
</p>

## Getting started

1. Unzip the release for your platform (`windows-x64`, `linux-x64`, or `macos-arm64`) into a folder you can write to (`emugbds.exe` / `emugbds` is a single standalone executable with SDL3 linked statically).
2. Open `emugbds.exe` (or `./emugbds` on Linux/macOS) and drag a `.gb`, `.gbc`, `.gba` or `.nds` file onto the window, or hit `Ctrl+O`.

Most games boot right away without extra files. If you want authentic boot animations, the original DS menu, or experimental Nintendo DSi mode, point **Settings → BIOS files** at your own dumps (no games or BIOS files are bundled; DSi NAND images are always opened read-only).

emuGBDS never connects to the internet by itself ([multiplayer](PRIVACY.md) with another PC is opt-in). To update, close the app, unzip the new release and drop its files over your old ones: your settings, saves and save states stay put. Every release ships with a `.sha256` file so you can check your download with `Get-FileHash` on Windows or `sha256sum -c` / `shasum -a 256 -c` on Linux and macOS.

> **Unsigned builds (SmartScreen / Gatekeeper):** releases are not code-signed yet, so Windows may show SmartScreen (**More info → Run anyway**) and macOS may show a Gatekeeper warning (run `xattr -d com.apple.quarantine ./emugbds` or allow it in **System Settings → Privacy & Security**).
> Before you do, check that the zip's SHA-256 matches the `.sha256` file on the release page.

Hit `Ctrl+,` anytime for **Settings** (graphics backend, GPU selection, filters, HD 3D, rewind, Slot-2 peripherals, and more), or pick **This game** to give an individual game its own controls, volume, video filter, HD 3D, layout, or rotation.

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
| Fast-forward / rewind | Hold `Tab` (or right trigger) / hold `Backspace` |
| Save / load slot 1 | `F5` / `F7` |
| All 12 save slots | `F6` |
| Swap DS screens | `F8` |
| Fullscreen / screenshot | `F11` / `F12` |
| Mute / speed / CPU & IO | `M` / `F3` / `F1` |
| Restart | `Ctrl+R` |
| Gyro and tilt cartridges | Right stick, or hold mouse button on the screen and drag from the center |
| Boktai sunlight sensor | **Game → Sunlight** (starts at Dark, just like the game asks), also for a DS game with Boktai in Slot-2 |
| Easy Piano (Slot-2 accessory) | `A S D F G H J K`, black keys `W E T Y U` |

Rebind keyboard and gamepad inputs under **Settings → Controls**. Real PC microphone support lives under **Settings → Nintendo DS**.

</details>

<details>
<summary><strong>Saves, Save Vault and save states</strong></summary>

In-game saves sit right next to your ROM (`Game.nds` writes `Game.sav`). The first time a game overwrites an existing save in a session, **Save Vault** automatically backs up the previous copy into `Game.sav.vault` (5 backups kept by default).

- Cartridge clocks: GBA and GB/GBC clock games keep their time in `Game.rtc`, or preserve the standard 44/48-byte MBC3 RTC trailer when loading existing saves from mGBA, SameBoy, VBA or BGB. The DS system clock is saved the same way next to your firmware file.
- Restoring backups: open **Game → Save backups** to roll back or export any snapshot. If a write ever fails, check `rescued-saves` next to the exe.
- Save states: stored in `states` next to the exe and include your in-game save at that moment. Loading an older state leaves `Game.sav` untouched until you save in-game again, at which point the previous save is backed up first.
- Older states (formats 6 to 8 from early builds): do not contain cartridge save data. emuGBDS asks before loading them so you don't accidentally overwrite newer in-game progress.
- BIOS matching: states saved inside a BIOS call need the same BIOS file to resume. DS states made with BIOS files always require them.
- Downgrading to v0.5.x: older builds cannot read v0.6.x states, so back up your `states` folder first if you plan to roll back.

</details>

<details>
<summary><strong>BIOS files and dual-slot DS mode</strong></summary>

Point **Settings → BIOS files** at your own dumps:

- GB and GBC boot animations: `dmg_rom.bin` (or `mgb_boot.bin`) and `cgb_boot.bin`
- GBA: `gba_bios.bin`
- Original DS menu: `biosnds7.bin`, `biosnds9.bin` and `dsfirmware.bin`

Open **File → Cartridge slots** to load a DS card, a GBA cartridge or both into the DS. Your GBA cartridge stays paired with that DS game automatically until you eject it, and you can also boot into the DS menu with **Start DS menu**.

Same-name collision check: if `Game.nds` and `Game.gba` (or `.gb`/`.gbc`) sit in the same folder, they would share `Game.sav`. emuGBDS blocks launching them together and keeps saves in memory if you open one alone until you rename one ROM and its save. [Dual-slot testing notes](docs/DUAL_SLOT.md)

</details>

<details>
<summary><strong>Link cable and DS local wireless, on one PC or over LAN</strong></summary>

Turn on **Settings → General → Multiplayer** first; it is off by default. Then open two windows with separately named ROM copies (like `Game.nds` and `Game 2.nds`) so each player gets their own save. Start both normally and use the in-game wireless menus. Tested with PictoChat and Pokemon Black battles and trades; online play through Nintendo's servers isn't supported.

Game Boy and Game Boy Color games use a link cable between two windows the same way, and Game Boy Advance games between two to four. On the GBA each player needs the game (no single-cartridge play), and the window opened first is player 1. DS cards with an infrared port (Pokemon HeartGold/SoulSilver, Black/White) can also exchange infrared packets between two windows; this hasn't been checked in a game yet.

**Two PCs on a LAN:** on each PC, enter the other one's IPv4 address (like `192.168.1.42`) under **Peer IP**, and set **Player slot** to Player 1 on one and Player 2 on the other. Restart the game, and allow emuGBDS on private networks if Windows Firewall asks. With more PCs, enter all the other addresses, separated by commas. The consoles wait for each other thousands of times per second, so use a cable rather than Wi-Fi: every bit of network delay slows the game down. This is new and hasn't been checked in a game between two PCs yet.

[See a Pokemon Black wireless session](docs/images/ds-local-wireless-pokemon-black.png)

</details>

<details>
<summary><strong>DS texture packs</strong></summary>

**Settings → Video → Custom 3D texture packs** shows your own PNG or BMP pictures in place of a DS game's 3D textures. **Dump 3D textures** next to it writes the game's own, already named, for you to repaint. [How to make a pack](docs/TEXTURE_PACKS.md)

</details>

Hit a bug? **Tools → Diagnostic report** generates a clean report with no file paths or personal data, and nothing is ever sent online. [Privacy](PRIVACY.md)

## Building from source

Needs Visual Studio 2022 (C++ desktop workload), CMake and x64 SDL3 (static `SDL3-static.lib` under `sdl3/`; see [ci.yml](.github/workflows/ci.yml)).

```powershell
cmake --preset msvc-release
cmake --build --preset build-msvc-release
ctest --test-dir build -C Release --output-on-failure
```

The built binary lands at `build\Release\emugbds.exe`. Run `--help` for CLI options.

[Architecture](docs/ARCHITECTURE.md) · [Contributing](CONTRIBUTING.md) · [Clean-room policy](CLEAN_ROOM_POLICY.md)

## Credits and acknowledgements

emuGBDS is written from scratch under a [clean-room policy](CLEAN_ROOM_POLICY.md) using public hardware docs and community test suites. Big thanks to everyone behind these projects:

- **Libraries**
  - [SDL3](https://github.com/libsdl-org/SDL): windowing, input, gamepads and audio (zlib License)
  - [Dear ImGui](https://github.com/ocornut/imgui): user interface and debug panels (MIT License)
- **Hardware documentation**
  - [GBATEK](https://problemkaputt.de/gbatek.htm) by Martin Korth (nocash): GBA and Nintendo DS hardware reference
  - [Pan Docs](https://gbdev.io/pandocs/) by the gbdev community: Game Boy and Game Boy Color hardware reference
  - ARMv4T / ARMv5TE Architecture Reference Manuals: ARM7TDMI and ARM946E-S instruction sets
- **Hardware test suites**
  - [jsmolka's gba-tests](https://github.com/jsmolka/gba-tests): GBA CPU, memory, PPU, BIOS and save verification
  - `armwrestler-gba` and `rockwrestler`: GBA and DS ARM/Thumb/CP15/hardware checks
  - [nba-emu hardware tests](https://github.com/nba-emu/hw-test) and the [mGBA test suite](https://github.com/mgba-emu/suite): cycle-level GBA timing checks

Full third-party license details live in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## License

emuGBDS is licensed under the [GNU General Public License v3.0](LICENSE). SDL3 and Dear ImGui keep their [original licenses](THIRD_PARTY_NOTICES.md).

Game Boy, Game Boy Color, Game Boy Advance, Nintendo DS and all featured games are trademarks of Nintendo Co., Ltd. and their respective owners. emuGBDS is an independent project and is not affiliated with or endorsed by Nintendo.
