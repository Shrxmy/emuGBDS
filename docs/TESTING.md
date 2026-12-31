# Scripted Play and Compatibility

A script holds buttons on numbered frames, so a game plays the same way every time. Runs are headless and
silent. They start from an empty save and a fixed clock (2026-01-01 12:00). ROMs, saves and BIOS files are copied.

```powershell
python tools/play-test.py                    # play every script you have the ROM for, compare the pictures
python tools/play-test.py --only emerald     # one of them
```

`--exe` picks the build (default `build/Release`), `--out` the picture folder (default `build/play-test`).
The expected pictures were recorded with GBA and DS BIOS files.

## Script Format

`tests/gameplay/<id>.txt`, one instruction per line, `#` starts a comment. Frame 1 is the first frame.

| Line | Meaning |
| --- | --- |
| `120 a` | hold A for frame 120 |
| `120-140 right b` | hold both, both ends included |
| `120+4 start` | hold for 4 frames |
| `300-900/60 a` | a 4-frame tap every 60 frames |
| `300+6 touch 128 96` | the pen on the DS bottom screen |
| `300-900 tilt 60 -20` | turn or tilt a motion cartridge: x and y, -100 to 100 |
| `300-900 sun 60` | 60 % light on a Boktai cartridge's sensor; dark otherwise |
| `500 shot title` | the picture after frame 500, as `title.ppm` |
| `500 save map` | a save state after frame 500, as `map.state` |
| `501 load map` | load it before frame 501 |
| `900 reset` | switch the console off and on; the game's own save stays |
| `1000 loop 600` | repeat the input of frames 1000 to 1599 from there on (needs `--frames`) |

Keys: `a b x y l r start select up down left right mic`. Hold a button for 4 frames or more: some games do not
look at the keys every frame.

The emulator runs a script by itself too, which helps while writing one:

```powershell
emugbds.exe Game.gba --script play.txt --script-out shots
emugbds.exe Game.gba --script play.txt --script-out shots --load-state shots/map.state --script-from 5801
```

`--script-out` is created if it is missing.

For per-frame CPU-side emulation timings, add `--frame-stats timings.json` to a scripted run.
The JSON contains `first_frame` and an `emulate_ms` array in frame order. Each sample measures input
injection and the emulation tick; saving states, screenshots and host presentation are outside the sample.
Use the same script, frame range and build settings for comparisons, and run without competing workloads.

ROMs are looked for in `roms/`, `tests/roms/` and every `--roms FOLDER`, by their hash.

## Save States Between Builds

Do this before and after a change to the cores or the state format:

```powershell
python tools/play-test.py --exe old.exe --keep build/states      # play, and keep states and pictures
python tools/play-test.py --exe new.exe --states build/states    # play on from them, compare the rest
python tools/compare-frames.py --ref old.exe --exe new.exe --states build/states
```

The last one also takes builds without `--script`, such as 0.5.1. It presses nothing, and compares the pictures
1, 60 and 300 frames after the state. A new state format cannot go to an old build; only old to new has to work.

## Long Runs

```powershell
python tools/play-test.py --soak 30          # minutes of game time; needs `pip install psutil`
```

It repeats each script's loop, twice from power-on and once from a state in the middle. It fails when the pictures or
the final states differ in a single byte, the picture hardly changes, memory grows by more than 8 MiB, or the emulator stops. Windows, sound devices and
frame pacing are the job of `tools/endurance-test.py`.

For a pacing check, run one game at a time on a quiet PC. Add `--strict-pacing` to fail
on an audio underrun or a picture gap over 50 ms. The default run checks resource growth
and process health even when other work is slowing the PC down. Builds that support
`--frame-stats` must produce a report for each window in both modes. With
`--csv run.csv`, the first window's full report goes to `run.0.frames.json`, the next
to `run.1.frames.json`, and so on in the order of the `--state` arguments.
Each entry in `seconds` includes the cumulative `audio_underruns_total` at its last frame.
Compare successive counts to find intervals with sound gaps. Check `worst_ms` in the same
and preceding intervals, since the audio queue may run dry just after a slow frame.

`average_fps` counts only the frames of the window's own thread. While that thread is late the game plays on without
it; those are the `covered_frames`, and `game_fps` counts both. Covered here has nothing to do with other windows on top.
`window` says whether an interval was `focused`, in the `background` (perhaps under other windows) or `minimized`, and
the test sums up each. `sound` is SDL's driver: Windows 11 treats a program that plays sound differently from one
without (`dummy`, `none`), so compare only runs with the same one.

## Timing

`ingba_code_timing` in `tests/GbaCpuTests.cpp` builds a small ROM for each of its code snippets, runs it from the cartridge, EWRAM and IWRAM, and compares
the cycles a timer counted. The last ROM stays in the test's temporary folder as `ingba-programs/code-timing.gba` and runs in other emulators too.
For more, run nba-emu's [hw-test](https://codeberg.org/nba-emu/hw-test) and mGBA's [suite](https://github.com/mgba-emu/suite);
`docs/ROADMAP.md` says what they still find.

## Compatibility Records

Use `--jobs 1` with `tools/play-test.py` or `tools/accuracy-test.py` to run one game at a time.
On Windows, the test runners put their child processes in a job that ends with the runner.
If Windows shuts down abruptly, temporary copies may remain in `%TEMP%`.

`tests/compatibility.json` holds the records and `docs/COMPATIBILITY.md` is made from it. ctest checks both.

1. Write the script and look at its pictures.
2. Add a record: ROM hash (of the file you have: call a patched one patched), status, build, date, evidence, and what was not checked.
3. `python tools/play-test.py --update --only <id>`, then `python tools/compatibility.py`.

A script can prove **In-game** at most. **Playable** and **Verified** games need a `played` line: who, how far, for how
long. Run `--update` after an emulation change only when you have looked at the new pictures.

## What This Does Not Show

- Sound is not compared.
- A picture is one frame. A glitch between two shots goes unseen.
- DS state bytes are counted, not judged. GBA states must match byte for byte, on a second run and after a load. States
  from 0.4 and 0.5 lack whether the next opcode fetch is sequential, so a game loaded from one can be a few cycles off.
- A state from 0.6.0 on has the cartridge's save chip in it, but loading one does not write the save file. Earlier states leave the
  chip out. `--keep` therefore puts the save of that moment next to the state (`map.sav`), and `--states` starts with it: Pokemon
  Black formats its chip at the first start. Folders kept before 0.6.0 lack these files.
  To test a restart, put the state checkpoint before the in-game save so the resumed script saves again before the reset.
