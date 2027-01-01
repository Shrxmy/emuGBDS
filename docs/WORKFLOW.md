# Workflow Guide

## Standard Dev Loop

Keep generated files under `build/`. The preset writes to `build/Release/`.
For experiments, use `cmake -S . -B build/<name>` with a fresh directory.
The release script uses `build/pgo/` by default and accepts `-BuildDir build/<name>`.
Treat moved CMake trees in `build/archive/` as snapshots. Their caches contain
absolute paths, so configure a fresh directory before rebuilding.

1. Build:

```powershell
cmake --preset msvc-release
cmake --build --preset build-msvc-release
```

2. Run tests:

```powershell
ctest --test-dir .\build -C Release --output-on-failure -j 8
```

   One group only: `ctest --test-dir .\build -C Release -R unit_ds`.

3. Run a focused emulator command for manual verification.

## Linux and macOS

For development only: releases are made for Windows. CMake finds an installed SDL3 (3.4 or later is what gets tested); without one it
builds the command line and the unit tests, but no window.

```bash
cmake -S . -B build/linux -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=<where SDL3 is installed>
cmake --build build/linux -j
xvfb-run -a -s "-screen 0 1920x1440x24" ctest --test-dir build/linux --output-on-failure
```

Without a screen, `SDL_VIDEODRIVER=dummy ctest ...` runs the same checks with the Software renderer only.
[ci.yml](../.github/workflows/ci.yml) has the packages to install and how SDL3 is built.

## Checks Before a Release

All of them work on temporary copies; `roms/` and `bios/` are only read.

```powershell
python tools/smoke-test.py                                       # every game in roms/ starts
python tools/accuracy-test.py                                    # test ROMs, with your GBA BIOS
python tools/accuracy-test.py --no-bios                          # and without
python tools/compare-frames.py --ref old\emugbds.exe --exe new\emugbds.exe  # the games' pictures are the same
python tools/play-test.py                                        # plays the recorded scripts, see TESTING.md
python tools/bench.py --exe old\emugbds.exe --exe new\emugbds.exe --max-loss 5 --json build/report.json
python tools/resource-test.py old\emugbds.exe new\emugbds.exe    # CPU and memory of real windows
```

Save states between builds and long scripted runs: [TESTING.md](TESTING.md).

The unit tests under AddressSanitizer, after changes to anything that reads a file (its DLL is next to `cl.exe`; run this in a
"x64 Native Tools" prompt so that it is found):

```powershell
cmake -S . -B build/asan "-DCMAKE_CXX_FLAGS=/DWIN32 /D_WINDOWS /EHsc /fsanitize=address"
cmake --build build/asan --config RelWithDebInfo --target emugbds_tests
ctest --test-dir build/asan -C RelWithDebInfo -R unit_ --output-on-failure -j 8
```

The long ones are off by default (about an hour, real windows, `pip install psutil`):

```powershell
cmake --preset msvc-release -DEMUGBDS_LONG_TESTS=ON
ctest --test-dir .\build -C Release -L long --output-on-failure
```

An old or busy PC, in under a minute: one CPU shared with another program. The line under the
table is the frame pacing: average, slowest 1%, longest frame and audible sound gaps.

```powershell
python tools/endurance-test.py --exe new\emugbds.exe --minutes 0.75 --every 5 --cores 1 --busy 1 --state roms/Game.nds
```

Use `--stall 250` to hold the window for 250 ms about every two seconds. This test moves the pointer.
In `slowest_frames`, `events` includes event processing and `swap` measures the graphics buffer swap.
`on_cpu` estimates the time the window thread spent on the CPU. `covered_frames` counts frames
the emulator ran in the background during stalls.

Check `longest_picture_gap_ms` and `picture_gaps_over_50_ms` alongside FPS to spot visible freezes.
`pictures_not_ready` counts updates skipped while the GPU was busy.

```powershell
python tools/pacing-test.py --exe old/emugbds.exe --exe new/emugbds.exe --rom roms/Pokemon_Emerald.gba --stall 250 --json build/stalls.json
```

The pacing report records estimated performance-core frequency, background CPU load and battery
power when available. See `host.samples` for the readings and `host.with_frames` for matching frame
timings. Compare runs at similar clock speeds and background loads. Treat `mcycles_per_frame` as
an estimate because other processes contribute to the clock reading and memory speed can vary
independently. To check which counters your PC supports, run the sampler.

```powershell
python tools/cpu-sampler.py
```

Restoring a real save, on a copy: `emugbds_ui_tests --recover roms\Game.nds`. Memory after opening
two games in turn many times: `emugbds_ui_tests --switch 200 roms\A.gba roms\B.nds`.

`tools\build-release.ps1` makes the release zip and checks it with `tools\check-package.ps1`. Publishing it: [RELEASING.md](RELEASING.md).

## Common Run Commands

GBA headless smoke:

```powershell
.\build\Release\emugbds.exe --mode gba --gba .\roms\Fire_Emblem.gba --gba-core internal --frames 300
```

GBA interactive:

```powershell
.\build\Release\emugbds.exe --mode gba --gba .\roms\Fire_Emblem.gba --gba-core internal --interactive
```

GBA interactive uncapped:

```powershell
.\build\Release\emugbds.exe --mode gba --gba .\roms\Fire_Emblem.gba --gba-core internal --interactive --uncapped
```

GBA no BIOS (direct ROM reset vector):

```powershell
.\build\Release\emugbds.exe --mode gba --gba .\roms\Fire_Emblem.gba --gba-core internal --no-bios-gba --frames 600 --debug-stats
```

DS with NDS ROM:

```powershell
.\build\Release\emugbds.exe --mode ds --nds .\roms\SomeGame.nds --frames 300
```

DS firmware Slot-2 transition (the real firmware needs input, so use `--interactive`;
without the NDS BIOS/firmware files this simulates the pick and switches after two frames):

```powershell
.\build\Release\emugbds.exe --mode ds --slot2 .\roms\Fire_Emblem.gba --boot-mode ds-firmware --trace-transition --frames 300
```

The same with the real firmware, headless: a script taps "Start GBA game".

```text
420+8 touch 128 144
900 shot gba
```

```powershell
.\build\Release\emugbds.exe --mode ds --ds-menu --slot2 Game.gba --script pick.txt --script-out shots
```

## How to Debug Black Screen Quickly

Run with:

```powershell
.\build\Release\emugbds.exe --mode gba --gba .\roms\Fire_Emblem.gba --gba-core internal --frames 1200 --debug-stats
```

Check:

- `unsupported stats`
  - If non-zero and increasing fast, decoder/handler gaps exist.
- `DISPCNT` and `DISPCNT_WRITES`
  - If still `0`, the game probably never reached display init.
- `PC/SP/LR/CPSR`
  - Stable looping PC can indicate startup/IRQ/SWI flow issue.

Then inspect:

- Frame stepping, IRQ delivery, and HALT in `host/src/ingba/Core.cpp`
- ARM/Thumb execution in `host/src/arm/ArmExecute.cpp` and `ThumbExecute.cpp`
- SWI behavior in `host/src/ingba/Swi.cpp`
- CPU state and exception banking in `host/src/arm/ArmCpu.cpp`
- DMA and IO in `host/src/ingba/MemoryBus.cpp`
- Video state and composition in `host/src/ingba/Video.cpp`

## Input Mapping (Interactive)

- `Z` = A
- `X` = B
- `Enter` = Start
- `Right Shift` = Select
- Arrow keys = D-pad
- `A` = L
- `S` = R
- `D` = X, `C` = Y (DS)
- Left mouse button on the bottom screen = DS touchscreen
- `F3` = speed over the picture, `F8` = swap the DS screens
- `Esc` = close what is open, leave fullscreen, or quit

Shortcuts and buttons can be changed in Settings > Controls. What went wrong is in `emugbds.log`
next to the exe.

## SDL3 Runtime Note

SDL3 is linked statically (`tools/setup-sdl3.ps1` prepares it), so `build/Release/emugbds.exe` runs by itself and needs no `SDL3.dll`.
