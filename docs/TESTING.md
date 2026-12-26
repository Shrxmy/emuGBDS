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

It repeats each script's loop, twice from power-on and once from a state in the middle. It fails when the runs
differ, the picture hardly changes, memory grows by more than 8 MiB, or the emulator stops. Windows, sound devices and
frame pacing are the job of `tools/endurance-test.py`.

## Compatibility Records

`tests/compatibility.json` holds the records and `docs/COMPATIBILITY.md` is made from it. ctest checks both.

1. Write the script and look at its pictures.
2. Add a record: ROM hash, status, build, date, evidence, and what was not checked.
3. `python tools/play-test.py --update --only <id>`, then `python tools/compatibility.py`.

A script can prove **In-game** at most. **Playable** and **Verified** games need a `played` line: who, how far, for how
long. Run `--update` after an emulation change only when you have looked at the new pictures.

## What This Does Not Show

- Sound is not compared.
- A picture is one frame. A glitch between two shots goes unseen.
- DS state bytes are counted, not judged. GBA states must match byte for byte, on a second run and after a load. States
  from 0.4 and 0.5 lack whether the next opcode fetch is sequential, so a game loaded from one can be a few cycles off.
- A state leaves out the cartridge save. `--keep` therefore puts the save of that moment next to it (`map.sav`), and
  `--states` starts with it: Pokemon Black formats its chip at the first start. Folders kept before 0.6.0 lack these files.
  To test a restart, put the state checkpoint before the in-game save so the resumed script saves again before the reset.
