# Changelog

## 0.9.1

Fixes
- **Real-ROM DS Slot-2 accessory fixes:**
  - **Taito Paddle (*Arkanoid DS*):** now returns the proper `EFFFh` (`0Fh`) pak ID across Slot-2 ROM space so *Arkanoid DS* detects the paddle and moves the Vaus with mouse drag, wheel, or Q/E.
  - **Slide Controller (*Slide Adventure - Mag Kid*):** fixed the `FEFFh`/`FEFEh` (`1Eh`) pak ID, fixed the off-by-one ADNS-2030 read bit shift on the first falling clock edge, and fixed inverted vertical mouse movement.
  - **Easy Piano (*Easy Piano*):** verified directly against the real game — returns `E7FFh` (`07h`) across ROM space and maps all 13 active-low keys at `09FFFFFEh` (bits `0..10` for C–A#, bits `13..14` for B–high C).
  - **Memory Expansion Pak (*Nintendo DS Browser*):** fixed `08240002h` status read (`0000h`) so *Nintendo DS Browser* no longer freezes after detecting the pak and reaches the Opera UI.
- **GBA rumble latching (*WarioWare: Twisted!*):** sub-frame GPIO motor pulses are now latched for the frame so short haptic ticks aren't missed.
- **DS closed-lid pacing:** sleeping DS frames (0 audio samples) now pace at normal 60 Hz instead of running unthrottled at ~270 fps.
- **GB / GBC live save flushing:** battery saves now flush to disk automatically ~1 second after writes stop (matching GBA and DS) instead of waiting until window close, preventing save loss or trade desync on unexpected exit.
- **DS WFC DNS routing (error 52100):** DHCP now advertises the virtual gateway (`10.64.0.1`) as DNS and forwards queries to the configured numeric DNS server, fixing error 52100 with local `127.0.0.1` DNS servers, and Settings > General now warns when WFC is enabled with an empty DNS field.
- **GBA Wireless Adapter (AGB-015) fixes:** wake-up now tolerates repeated `80A2` writes, only attaches when Wireless Adapter mode is selected (never interfering with Link Cable mode), matches hardware SI/SO inversion, and rejects `9966` commands before login.
- **Start page icons:** supports local `.png`/`.bmp` icon overrides under `icons/` next to `emugbds.exe` plus iconic color-coded cartridge shells for GB, GBC, and GBA games.
- **Linux and macOS releases:** automated GitHub Releases now build, test, checksum, and ship standalone `linux-x64` and `macos-arm64` zips alongside `windows-x64` (with static SDL3, Linux ALSA/PulseAudio/PipeWire audio and udev gamepad support, native system UI font fallback, and a macOS OpenGL 3.2 Core Profile / GLSL 150 fix).
- **CI & warnings:** promoted `macos-latest` to a required CI check and silenced the GCC `-Wformat-security` warning in `AppUi.cpp`.

## 0.9.0

Windows and frontend
- Windows Explorer now shows the executable's version and product information. Release builds omit local build paths.
- LCD Grid now shows a pixel border starting at 2× scale on OpenGL, Vulkan, and Software.
- F12 screenshots include the active screen layout, gap, swap, rotation, widescreen aspect, and video filter.
- Controls warns when keyboard keys or gamepad buttons are shared by multiple actions, including Select and the Backspace rewind shortcut. Rebinding preserves other assignments.
- The active renderer text wraps in Video settings.

Linux and macOS (source builds only, no downloads)
- The emulator, its window and its tests now build on **Linux** and run there, see [docs/WORKFLOW.md](docs/WORKFLOW.md). Saves are locked
  against a second window as on Windows. Multiplayer, the system file dialog and the performance monitor's numbers are still Windows only.
- macOS has a build in the automatic checks, but nobody has played on it yet.

Cheats
- GB and GBC accept six- and nine-digit **Game Genie** codes. Compare codes check the original ROM byte in the selected bank. Turning
  a code off restores regular ROM reads on the next frame.
- GBA accepts standard-key **Action Replay / GameShark v3** codes for RAM writes, conditionals and slides. Untagged pairs that match existing
  raw RAM or CodeBreaker forms keep their previous meaning, including eight-digit values at `02xxxxxx` and `03xxxxxx`.
  Start an entry with `AR3` to force encrypted v3 or `AR3RAW` for decrypted v3 pairs.
- DSi NAND titles use their own `cheats/DSi-<title-id>.cht` files. The Home Menu uses `cheats/DSi menu.cht`.

Multiplayer
- GBA **Normal 8-bit and 32-bit** links and **UART** now exchange data between windows through the existing local/LAN transport.
  Normal transfers support either clock master; UART includes receive/transmit flags, FIFOs, CTS and serial interrupts.
- **Settings > General > GBA link mode** can select an experimental **GBA Wireless Adapter (AGB-015)**. The default remains Link Cable;
  the documented GPIO wake sequence also detects the adapter when multiplayer is enabled. RFU login, command framing and an experimental
  two-player discovery/connect/data subset use the same GBA ports (7080–7083). Pokémon Union Room and other retail RFU games are **not yet
  verified**; GBATEK does not fully specify their command payloads. Loading a state disconnects the current link session; v22/v23 states still load.
- Added **LAN / direct-IP multiplayer** for the GB and GBA link cables, DS wireless and DS infrared: **Settings > General** takes the IPv4
  addresses of the other PCs and a player slot. Without an address everything stays on this PC as before. Host names are refused and never
  looked up, and packets from addresses you did not enter are dropped. Not yet checked with a game between two PCs; a slow network slows the game down.
- Multiplayer is now **off by default**. Settings saved by an older version keep what they had.

Nintendo DS
- Added opt-in **DS Online Wi-Fi (WFC indirect AP)** in **Settings > General**: a virtual open **emuGBDS** AP on channel 1,
  with ARP, DHCP, gateway ping and outbound IPv4 UDP/TCP proxying. Off by default; no host sockets or AP traffic while disabled.
  A numeric WFC DNS override can be advertised to the DS for custom WFC services. WFC works with multiplayer off and takes
  precedence over DS local wireless when both are enabled. Automated forwarding tests use loopback only; retail WFC game
  compatibility is not yet verified. See [setup and protocol limits](docs/DS_WFC.md).
- DS homebrew with DLDI support can use the virtual SD card, including the temporary FAT32 card and optional image write-back.
- Turn the Taito Paddle Controller with the mouse wheel, horizontal drag, or Q/E. Move the mouse to use the Slide Controller.
  Both accessories are in **Settings > Nintendo DS**.
- Version 23 save states include DLDI SD writes and Slot-2 controller state. Older states still load.

Nintendo DSi
- **DSi Camera** works: the live picture, the lenses, taking photos, the album and leaving the app. Without a webcam it shows the
  built-in test pattern. Photos can go to the virtual SD card.
- **System Settings > Data Management** finishes copying software to the SD card. It used to stay at "Copying to SD Card" forever.
- A camera app running in a save state older than version 22 may have to be restarted.
- PictoChat still does not start from the DSi Menu. The cause is now known (see [docs/DSI_M3C_NOTES.md](docs/DSI_M3C_NOTES.md)).

## 0.8.0

Game Boy and Game Boy Color
- Added the **link cable** between two emulator windows on the same PC, including the CGB's fast serial clock. It shares one switch with
  DS local wireless, which moved to **Settings > General**.
- Added **Super Game Boy** support for `.gb` games made for it: palettes, per-tile colors, screen masking, joypad numbers, and the game's own
  256x224 border around the picture (**Settings > Video > Super Game Boy borders & palettes**, on by default). SNES sound, programs and
  sprites are not emulated, and only player one has a gamepad.
- Save states are now version 21. Older ones still load; a state made before this version goes on without Super Game Boy features until the game is reset.

- Games on MBC5 cartridges with a motor now rumble the gamepad.

Game Boy Advance
- Added the **link cable** for two to four emulator windows on the same PC, for games that use Multi-Player mode. It shares the switch in
  **Settings > General**. The other link modes (Normal, UART, JOY bus, so also single-cartridge play and the wireless adapter) still act as
  if nothing were plugged in.
- Cartridges with a motor (Drill Dozer, WarioWare: Twisted!) now rumble the gamepad.

Nintendo DS
- Improved **3D anti-aliasing**: edges flatter than 45 degrees are now blended by how much of each pixel they cover, at 1x and at every HD scale.
  Before, only their row ends were.
- Added **custom 3D texture packs** (PNG or BMP, any size) and a switch that dumps a game's own textures to start from, both under
  **Settings > Video** and off by default. See [docs/TEXTURE_PACKS.md](docs/TEXTURE_PACKS.md).
- The start page shows the DS games' own icons.
- Added an opt-in switch that **keeps DSi SD card writes** in the chosen image file when a game closes, and a button that makes a blank 64 MiB
  card, both under **Settings > Nintendo DS**. Off by default; the NAND is still never written. See [docs/DSI_SD_CARD.md](docs/DSI_SD_CARD.md).
- Added the **Easy Piano** as a Slot-2 accessory (**Settings > Nintendo DS**), played with `A` to `K`. No public hardware document describes
  its registers or an ID, so the key layout is an assumption that has not been checked against a game or the real pak.
- **Boktai cartridges in Slot-2** now show DS games their solar sensor, set with **Game > Sunlight**. Their clock chip is not connected.
- DS cards with an **infrared** port (Pokemon HeartGold/SoulSilver, Black/White and their sequels) now exchange packets between two windows on
  the same PC. It shares the switch in **Settings > General**. Checked with test programs, not yet with a game.
- A changed SD card setting now takes effect on **Restart**, not only after closing the game.

App
- Added named **controller profiles** under **Settings > Controls**.
- The start page can show the recent games of one system, or search them by name.
- **Rewind** keeps to its 128 MiB limit and records DSi games less often, so they no longer stutter.
- **Malformed cheat lines** are refused instead of half applied, and cut-off Action Replay patch blocks are skipped whole. GameShark codes can
  now also change cartridge RAM.
- `--load-state` now also works with the window, and ends with an error if the state cannot be loaded.
- `Esc` in the **CPU / IO** panel closes only the panel. Rotated DS screens get the right filter strength in OpenGL and Vulkan, a game's own LCD
  ghosting setting settles when paused, Settings scrolls sideways in small windows, and a large window size no longer exceeds the screen.

## 0.7.0

Graphics, filters, and performance
- Migrated the frontend from SDL2 to **static SDL3 3.4.22**, producing a single standalone `emugbds.exe` with zero adjacent DLLs and a minimal release ZIP.
- Added **OpenGL 3.3**, dynamically loaded **Vulkan** (with automatic dedicated-GPU selection and adapter picker), and **Software** rendering backends under **Settings > Video**.
- Added seven real-time video filters (**Nearest**, **Bilinear**, **Sharp Bilinear**, **LCD Grid**, **Subpixel LCD**, **CRT Scanlines**, and **Edge Smooth / xBR**) with adjustable filter intensity, handheld color correction, LCD ghosting (frame blend), and live **VSync** (`Off`, `On`, `Adaptive`).
- Added **HD 3D internal resolution scaling** (`1x`–`4x`), **3D texture smoothing**, **16:9 widescreen 3D** (experimental, preserving orthographic 2D-on-3D UI, screen-wide backdrops, and touch-screen alignment), **Hybrid** & **Single** DS layouts, **0° / 90° / 180° / 270°** Book Mode rotation, and per-game overrides for the filter, color correction, ghosting, and DS 3D, layout and rotation options (not for the backend, GPU, VSync or filter intensity).
- Added masked ARM9 BIOS code-page caching (~30% faster DSi launch burst), 32-bit AES T-tables with cached key schedules, 64 KiB NAND read-ahead, and mild-dip audio smoothing.

Gameplay features & peripherals
- Added lossless XOR-RLE **Rewind** (hold `Backspace` by default; configurable 5–60s buffer under **Settings > General**).
- Added a built-in **Cheat Engine** (**Game > Cheats...**) supporting Action Replay DS, GBA CodeBreaker/raw RAM, and GB/GBC GameShark/raw RAM codes with per-game persistence.
- Added DS **Slot-2 accessories** under **Settings > Nintendo DS**: **Rumble Pak** (gamepad haptics), **8 MiB Memory Expansion Pak**, **Guitar Grip** (keys 1–4), **Taito Paddle Controller** (mouse), and **DS Motion Pak**.

Nintendo DSi (experimental)
- Added read-only Nintendo DSi system support using user-supplied DSi BIOS, firmware, and NAND dumps (never modifies original NAND files), including **DSi Home Menu** boot (**File > Start DSi menu**), **TSC2117** paged touchscreen, **Atheros SDIO Wi-Fi** initialization, warmboot title launching (`BPTWL` + `TLNC`), `EXMEMCNT.15` main-RAM arbitration, progressive HLE `CpuFastSet`, **virtual DSi SD card** (sparse 64 MiB FAT32 or optional `.img`), and **DSi Camera** capture (built-in color-bar test pattern + opt-in PC webcam feed via SDL3).
- Verified 18/21 DSi Home Menu system apps booting cleanly (System Settings, Camera, Sound, Download Play, Paper Airplane Chase, etc.); DSi Shop and PictoChat remain known limitations (see [docs/DSI_M3C_NOTES.md](docs/DSI_M3C_NOTES.md)).

UI & licensing
- Enabled multi-viewport pop-out OS windows for both **Vulkan** and **OpenGL**, polished the dark/light theme with rounded controls, oversampled Segoe UI text, and decluttered Settings pages with hover tooltips.
- Fixed dialog collapse-strip glitches, multi-viewport focus/Esc/file-picker ownership, Vulkan minimize and lost-device safety, and Game Boy memory viewer HRAM display.
- Switched project license from MIT to **GNU GPLv3**.

## 0.6.1

Game Boy and Game Boy Color
- Added an in-house Game Boy and Game Boy Color core (`ingb`) with full SM83 CPU execution, cycle-accurate
  timers, OAM DMA, DMG and CGB 160x144 PPU rendering (including CGB color palettes, DMG-on-CGB compatibility
  palettes, VRAM/WRAM banking, GDMA/H-Blank HDMA, and double-speed mode), and a 4-channel 32,768 Hz stereo APU.
- Added cartridge support for ROM-only, MBC1, MBC2, MBC3 with real-time clock, and MBC5 (including rumble flag).
- Added native support for 44- and 48-byte MBC3 RTC trailers appended to `.sav` files (mGBA, SameBoy, VBA, BGB),
  advancing offline elapsed clock time on load and preserving the footer format on save without creating an extra `.rtc` file.
- Added optional user-supplied DMG/MGB and CGB boot ROM support in **Settings > BIOS files** (`--gb-boot`, `--gbc-boot`,
  `--no-bios-gb`), with automatic model selection for `.gb` and `.gbc` files.
- Integrated `.gb` and `.gbc` games across the start page, Save Vault, save states, per-game settings, memory viewer,
  input scripts, and four-way same-name save collision checks (`.gb`, `.gbc`, `.gba`, `.nds`).
- Not yet implemented: Super Game Boy enhancements, GB link cable, infrared/camera/printer accessories, and full
  Blargg / Acid2 hardware test-suite certification.

App
- Windows builds now launch without an attached console window by default. Added **Show debug console** under
  **Settings > General** and a `--console` CLI flag for debugging; command-line runs continue to attach to a parent console.
- Replaced the built-in file picker on Windows with the native Windows Explorer file dialog for opening ROMs,
  cartridge slots, and BIOS/firmware files, remembering the last visited ROM and BIOS folders across sessions.

## 0.6.0

DS and GBA together
- File > Cartridge slots shows the DS card and the GBA cartridge side by side: insert, change, eject, then play
  either game or start the DS menu. It replaces the two slot menus. A DS game's GBA cartridge is still remembered.
- Changing a cartridge no longer restarts the running DS; it goes in at the next start.
- A cartridge that is missing, damaged, for the other slot, or beside a save that does not fit it is named before
  anything starts. A remembered one with such a problem is left out, and the DS game starts without it.
- Game.nds and Game.gba in one folder share Game.sav. They cannot start together. Opening either alone
  shows a warning and keeps in-game saves in memory until you close the game.
- A GBA game picked in the DS menu now uses its own settings, name, playing time and save states, the same as when
  opened directly. States saved that way in earlier versions are still in the states folder, as "DS menu-....state".
- The DS menu starts with both slots empty, for PictoChat and the console's settings.

GBA accuracy
- Display registers written while a line is drawn now take effect at that pixel instead of on the whole line:
  scrolling, affine positions, windows, blending, brightness, mode and layer switches.
- Playing without a BIOS file covers more of the BIOS: ArcTan, ArcTan2, ObjAffineSet, BitUnPack, HuffUnComp, the
  Diff filters, SoftReset, HardReset, Stop, SoundBias, MidiKey2Freq and CustomHalt.
  Pokemon Emerald's GAME FREAK logo now appears without one.
- The sound driver of the BIOS works without a BIOS file too. Only the rarely used music player calls (SWI 20h-24h) still need one.
- STOP mode ends only with the keypad, cartridge or serial interrupt, and stops the display, timers and sound too.
- Code, jumps, memory accesses, DMA and interrupts take as long as on the console, with the cartridge's prefetch buffer and the waits
  for video memory. Every GBA game now runs at a slightly different pace, and games that draw their random
  numbers from the console's timing can take another course.
- A background turned on, or the picture after a blank, appears two lines later, BG2X/BG2Y written while a line is drawn count from the
  next one, object mosaic runs across neighbouring objects, and green swap works, all as in nba-emu's hardware tests.
- Cartridge clocks can be set, and give their interrupt every minute. A clock you set in a game stays set: it is kept
  in `Game.rtc`, beside the save. Loading a state writes a newly set clock to that file first, like the save.
- Waiting for an interrupt without a BIOS file takes as long as with one. Timers read after it were up to 45 cycles off.
- Without a BIOS file, ArcTan2 takes coordinates beyond 16 bits, and division and the arctangents leave r1 and r3 as the BIOS does.
- LDM and STM reach the byte of the cartridge's save memory that the address names.
- The sensors of gyro and tilt cartridges (WarioWare: Twisted!, Yoshi Topsy-Turvy, Koro Koro Puzzle): use the right stick,
  or hold the mouse button on the picture and move away from the middle. Written from the documents and not yet tried
  with these games. WarioWare's rumble is not passed on.
- Without a BIOS file, division, square root, the arctangents, CpuSet, CpuFastSet and Halt take as long as in the console's BIOS, to the
  cycle. A square root of a large number was up to 715 cycles off.
- The serial port reads as it does on a console with nothing plugged in, and a transfer with the GBA's own clock ends and gives its
  interrupt. It never did, and a program could wait for it forever.
- DMA started by H-Blank begins one cycle later, and BG2X/BG2Y written during a line are taken over one cycle later, as in
  nba-emu's and mGBA's hardware tests.
- Multiplications leave the carry flag that an ARM7 does, and MOSAIC reads as the write-only register it is.
- Sound samples get the FIFO byte of their exact time. Channel 1's sweep and the noise channel's highest shifts
  follow the hardware.
- Timer 0 ignores its count-up bit, and changing a running timer's prescaler keeps its phase in range.
- While two affine backgrounds are drawn (mode 2), the CPU and DMA wait for H-Blank to reach background memory, as on
  the console. Madden NFL 07 showed stripes instead of its coin toss, play-calling and pause screens.
- Without a BIOS file, copying and unpacking through the BIOS take about as long as on the console, and interrupts come in
  between. It used to take no time: Madden NFL 07 lost its picture after choosing sides, and Grand Theft Auto Advance stayed black.
  A BIOS call in an interrupt handler no longer ends the wait for V-Blank it came in.
- The light sensor of the Boktai cartridges works, next to their clock. Game > Sunlight sets the light while such a game
  runs (also in Settings > Controls). It starts at Dark, which the game asks for first; turn it up to play.

DS accuracy
- H-Blank starts 1606 cycles into a line, 70 later than before. Games that draw their random numbers from
  the console's timing can take another course: in Pokemon Black's first battle, the hits differ.
- 3D: polygons that share a strip share their vertices in polygon memory, clipped and hidden ones take none, and
  the "memory full" flag works. One-dot polygons far away can be hidden, and decal textures blend in 6-bit steps.
- New games on cards with FLASH saves get the right save chip from the start: Golden Sun: Dark Dawn and Metroid Prime
  Hunters stopped with a save error. A save file that an earlier version made too small for them grows when the
  game writes to it; the old file goes to the save backups.
- 3D: highlight shading keeps the texture's light and dark (Dark Dawn's title logo was a black shape, as were the people
  in Pokemon Black's intro), and solid 3D over a 2D background is no longer mixed with it (Prime Hunters' menus,
  Pokemon Black's starter case).
- Capturing into the VRAM bank on display shows the old picture, not the one being captured.
- Playing without BIOS files: the sound volume table is right for quiet sounds (they came out up to 16 times too quiet), and
  the ARM9's IntrWait waits for an interrupt as the console's does.
- The microphone is silent while its amplifier is off. The touchscreen reports a lifted pen as the hardware does,
  and the power chip keeps only the bits it has.
- Interrupts, timers and the LCD keep their exact cycle. They used to be looked at every 32 ARM7 cycles.
- Cartridge reads, the firmware's memory and the SPI devices take their time, so games load as slowly as on a DS:
  Shadow Dragon's first screens come 0.7 seconds later.
- The console's clock can be set, in the DS menu or by a game. It is kept in a small `.rtc` file beside the firmware.
- The cartridge's save chip shows that it is busy for as long as a write takes, and ignores other commands until then.
- The clock's alarms work, as do its interrupts every minute or up to 32,768 times a second. An alarm wakes a sleeping console.
  A console reset keeps them, as the clock's battery does. Closing the game still forgets them, and no game has been
  checked with them yet, only test programs.
- Waiting for the cartridge costs the PC much less: about 40% less work while The World Ends with You loads.
- DMA at the start of the display, windows that reach into V-Blank, VRAM banks mapped over each other, touch pressure and the
  microphone's gain follow the hardware.
- Loading a state no longer leaves local wireless silent or makes it send in a burst.

App
- Game > Properties (also in the menu of a recent game) shows what the ROM's header says, its save chip and
  save file, backups, playing time and folder.
- Save-state slots show how long the game had been played, under the picture and the date. Slots from
  earlier versions say that the time is not known.
- Tools > Diagnostic report replaces "Copy diagnostics". It shows the whole report before you save or copy it. File
  names, folders and game data are never in it, and the game's title and code only if you tick the box.
- Settings > BIOS files says for each file whether it is used, and what the DS menu still lacks. Blank dumps and
  dumps of another console are named, a game only warns about the files it uses, and a game that calls a BIOS
  function missing without a BIOS file says so. DSi-only games are named too.
- All connected gamepads work: press a button on one to play with it. The game pauses when the one in use
  disconnects, and goes on when it is back or you press a button on another.
- View > Frame times and sound gaps adds the average and longest frame of the last second, and the gaps in the
  sound, to the speed display. The speed is no longer hidden behind the picture in fullscreen.
- emuGBDS never goes online. Tools > About has a button that opens the release page in your browser. Releases come with a SHA-256
  checksum of the zip.
- When Windows wakes the emulator late between two frames, the game and its sound go on. That used to leave a gap in the sound.
  They also go on while Windows is slow to answer the look-up of its theme and scale, once a second.
- When the PC cannot hold 60 frames a second (such as under battery power saver), sound stretching now tracks sustained
  slowdowns down to about 17 frames a second and refills a low queue faster instead of falling into repeated sound gaps.
- On Windows 11, a minimized or covered game with no sound device keeps its full speed. It ran at about 54 frames a second.
- F1 opens the CPU / IO panel, where the optional performance monitor shows CPU, memory and battery readings.
  Tools > Memory viewer lets you inspect GBA and DS memory without changing it.
- Files that are far too large to be a ROM, BIOS file, save or state are refused before they are read.
- `--script-out` creates the folder if it is missing.

Save states
- New states preserve CPU fetch timing and pending instructions. The emulator still reads states
  from 0.4 and 0.5. Keep a copy of older states if you plan to go back, since older builds cannot
  read the new format.
- States now include the in-game save. Loading a state older than the last save and saving again could hang Pokemon Black
  and damage its save, or lose Shadow Dragon's suspended game. Your save file stays as it is until the game saves
  again, and then goes to the save backups first; without a backup it is not replaced. A state is refused while the
  game's last save cannot be written. States from earlier versions still load, without an in-game save.
- The same play gives the same state file, to the byte. DS states had leftovers of other memory in them; that never
  changed a game. States from earlier versions still load, and are clean when saved again.
- A state made inside a BIOS function names the BIOS file it needs. With another file, or none, it is refused instead of going on
  in the wrong code. Older states are checked by where the CPU was. The microphone's timing is in DS states.
- Loading a state without the in-game save with `--load-state` prints a warning.
- A state from an older version, which has no in-game save, still says so after it was loaded and saved again.
- States with impossible values are refused, and the game goes on. Some could make the program read outside its memory or stop responding.

## 0.5.1

- Controller detection runs in the background. During brief window or graphics
  stalls, emulation and sound can continue for up to a third of a second.
- On supported graphics drivers, the emulator skips a picture when the GPU
  is still busy. Sound can stay in sync even when the display stutters.
- Faster DS background rendering and less work on GBA frames that won't be shown.
- The pacing test now records CPU clock estimates, background load and gaps
  between displayed pictures.

Battery tests on one Windows laptop showed similar average frame rates to
0.5.0. Heavy CPU or GPU load can still cause stutter and audio gaps.
The save-state format is unchanged from 0.5.0.

## 0.5.0

App
- Save Vault keeps the previous in-game saves next to each GBA or DS save (five; 1 to 20 in Settings >
  Saves). The first write per session backs up the previous file. Game > Save backups shows them with
  date and size, exports them, and restores one after asking. The current save is kept first, damaged
  backups are refused, and so is a game that is open in another window.
- GBA games opened in two windows no longer overwrite each other's save, as DS games already did.
- A save that cannot be written stops the game from closing and is put in `rescued-saves`.
- Archives, cut-short ROMs and wrong BIOS files are recognized and named, and a game that cannot start
  leaves the running one alone. A damaged settings file is set aside instead of silently replaced.
- What went wrong is also written to `emugbds.log`, on this PC only.
- Frames follow the clock instead of the sound queue alone, so they come more evenly, and a game at
  normal speed goes before other busy programs. Sound fades at
  pause and volume changes, and moves on when a device is unplugged.
- New look: neutral dark and light themes with violet accents, or the one Windows uses, and the Windows
  interface font. Text and bars follow the screen's scaling (125%, 150%, ...).
  Four short menus (File, Game, View, Tools), and one Settings window (`Ctrl+,`) in place of the
  separate dialogs.
- The start page pairs the crystal logo with pixel cartridges, a rotating greeting,
  drag-and-drop hints and recent games, which can be pinned or removed and show the time played.
  Missing files are marked. Idle and paused windows wait for input.
- DS screens can be swapped (`F8`) and kept apart as by the real hinge, scaling can keep to whole
  numbers, `F3` shows the speed over the picture, fast-forward can be switched instead of held, and
  the window opens where it was closed.
- Shortcuts can be changed in Settings > Controls. `Esc` asks before leaving a running game.
- On supported internal Windows SSDs, the app maps large ROMs read-only, so only
  the pages in use need to stay in memory. Other drives retain the buffered loader.
- A status bar with the system, speed, frame rate and what happened to the battery save. It can be
  turned off in the View menu.
- Fullscreen shows only the game. The menu appears when the mouse is at the top edge, and the
  pointer hides when it is still.
- 12 save-state slots per game (`F6`, or Game > All save states) with a picture, the time and a
  name you can give. `F5` and `F7` still use the first slot. Replacing or deleting a state asks
  first, and loading one still never touches the game's own save file.
- Settings per game: window size, DS screen layout, sound and controls can each be the game's own
  or follow the settings for all games (Settings > This game).
- Game > Close the DS lid.
- Settings from 0.4.0 carry over, and save states from 0.4.0 load. 0.4.0 cannot load states made
  by this version.

GBA accuracy
- The picture is drawn line by line with the registers, palette, VRAM and OBJs as they are at that
  line, so effects that change windows, the display mode, colours or OBJs mid-screen now show.
  Also the affine reference points, mosaic, OBJ window and semi-transparent OBJs.
- Unused memory and write-only registers read back what is left on the bus.
- Without a BIOS file: interrupts run through a small built-in BIOS, so protected BIOS reads give
  the right value (jsmolka's BIOS test 003), and CpuFastSet copied eight times too much. Pokemon
  Emerald and Fire Emblem stayed black without a BIOS file before; both now run.
- DMA takes bus time, with its real address limits and video capture mode; H-Blank and V-Blank
  flags change at the right cycle; SOUNDBIAS sets the output level and resolution.
- Keypad interrupts, which did not exist before.

DS accuracy
- The ARM9's instruction and data caches are timed: what is already cached is fast, and the rest
  pays for main memory.
- The 3D command FIFO has its real size and speed. A full FIFO stops the ARM9 until there is room.
- Timer reads are exact inside a CPU time slice, and DMA takes time from its CPU.
- Closing the lid raises its interrupt, and sleep mode really stops the machine until the lid (or
  another enabled interrupt) wakes it.
- Sound: channel addition, the two hardware capture bugs, and the hold flag.
- The keypad interrupt fires when its button combination is completed, not on every key change.

Speed
- The slowest game in the all-core benchmark exceeded 300 fps on the test PC.
  See `docs/PERFORMANCE.md` for the measurements and hardware details.
- When the PC cannot keep up, every other picture at most is left out while the game and its sound go
  on, and sound slows down with the game (its pitch drops a little) instead of stopping in between.
  A PC that keeps up shows every picture and plays the sound untouched, as before.
- A 3D picture whose polygons, textures and settings did not change is not drawn again, and both DS CPUs
  waiting at once costs less.

Development
- `emugbds_ui_tests` clicks through the real app in a hidden window: start page, save states, save
  backups, broken files, shortcuts, screen scaling, per-game settings, themes, migration from 0.4.0.
- The unit tests are split by subsystem and run side by side (`ctest -j`).
- `tools/bench.py --max-loss` fails when a build got slower, and `--json` writes a report.
  `tools/endurance-test.py` and `-DEMUGBDS_LONG_TESTS=ON` watch memory over an hour.
- `tools/compare-frames.py` compares every game's frames between two builds;
  `tools/accuracy-test.py --no-bios` runs the test ROMs without a BIOS.

Known issues
- On battery, Windows Power saver can cause stutter and audio gaps. The final build
  has been tested on AC and under simulated CPU load. A battery retest is pending.
- GBA: the picture is drawn a line at a time, so changes in the middle of a line show from the next
  one. Without a BIOS file, BIOS functions for less common data formats (Huffman, bit unpacking,
  difference filters) and maths (ArcTan, ObjAffineSet) are missing, so some games need your BIOS.
- DS: the caches only affect timing. A program that forgets to flush a line still sees fresh data,
  and cache lockdown and a full write buffer cost nothing.
- DS: waking from sleep starts at the top of the picture, and the lid opens and closes only from the menu.
- Dialogs show Latin, Greek and Cyrillic letters; other scripts in file names appear as `?`.
- DS wireless: DS Download Play and Nintendo Wi-Fi Connection are not supported.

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
