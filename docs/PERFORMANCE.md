# Performance Baseline and Hotspot Report

## 0.6.0 battery and audio-pacing check, 2026-12-30

In earlier live scripted Pokémon Black runs (muted WASAPI in a background window on an isolated
desktop, PGO build `20f0a40`), 45 minutes on AC High Performance averaged 59.80 FPS (4.29 ms
emulation, 2 audio underruns and 2 picture gaps over 50 ms). Running the same isolated
background test for 10 minutes on battery Power Saver dropped to 33.66 FPS (28.81 ms emulation)
and recorded 2,064 audio underruns because audio stretching was capped at 1.4x and queue refill
was bounded to 5% per chunk.

Commit `cd49668` tracks sustained slowdowns down to about 17 FPS and recovers a quarter of a
depleted queue deficit per frame, while ignoring single-frame stalls. Under simulated CPU
contention (`tools/pacing-test.py` on Pokémon Black), sustained play held without new underruns
even at 85% contention (~30 FPS average, dipping to 18–23 FPS); brief startup gaps remain under
heavy contention, while AC playback stays at 59.8 FPS with zero stretched frames.

Paired foreground battery Power Saver runs (`tools/pacing-test.py`, two alternating 45-second
muted WASAPI runs per PGO ZIP build, `plugged=False`) showed that normal foreground play on
battery Power Saver does not suffer the background-window throttle:

| Pokémon Black (foreground, battery Power Saver) | Avg FPS | 1% low | Worst frame | Emulate | Audio underruns | Clock |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Before (`20f0a40`) | 59.81 | 51.71 | 23.47 ms | 6.05 ms | 0 | 1,999 MHz |
| After (`cd49668`) | 59.81 | 54.28 | 18.95 ms | 5.77 ms | 0 | 2,084 MHz |

Short 45-second foreground runs cannot rule out rare stalls over long sessions, and background
windows on Power Saver remain subject to Windows CPU throttling.

## 0.6.0 development check, 2026-12-29

Fire Emblem: Shadow Dragon ran for 45 minutes with SDL dummy audio. The window
was in the background for all but seven seconds. It averaged 60.06 FPS on the
window thread and 60.07 FPS including frames the game ran while that thread
was late. The strict test failed with three audio underruns and three picture
gaps over 50 ms. The longest gap was 98.5 ms. Private memory grew from 48.7
to 50.4 MiB. A separate three-minute muted WASAPI run averaged 59.82 FPS
without underruns or gaps over 50 ms. The short run cannot establish long-term
stability. Neither run used scripted inputs.

Seven alternating uncapped Release runs per build, measuring frames 600–1800,
gave lower median throughput than the preceding build. Fire Emblem on GBA
went from 872.7 to 850.4 FPS and Shadow Dragon from 431.5 to 417.2 FPS.

That loss was not in the source. Those builds had no profile. Another build without one, from the same emulation code, ran at
1.00 times the older build's speed in both games. The profile-guided builds that a release uses were
then compared: the source before the timing changes (`aae257b`), an identical copy of that exe, and the
current source. Six runs each of frames 0–1500, the first build changing every turn:

| Game | Before | Identical copy | Current |
| --- | ---: | ---: | ---: |
| Fire Emblem | 937.7 | 934.2 | 950.5 |
| Fire Emblem Shadow Dragon | 460.2 | 466.9 | 458.5 |

Differences of about 1.5% are therefore noise here. `tools/bench.py` used to run the builds in the same order every
time, and an identical copy in second place measured 2% slower. It now changes the order.

All three underruns of the 45-minute run fell in two moments, 1076 and 1095 seconds in. The
emulating thread spent about 40 ms on frames that needed 6 to 10 ms of CPU time: Windows ran something else.
What that was is not known, and it has not been reproduced. Muted 28-second WASAPI runs of the current profile-guided
build in both games had no underrun and no gap over 21 ms. With 60% of its two CPUs taken away, Shadow Dragon had no
underrun and a longest gap of 38 ms in 22 seconds. Runs this short cannot rule out rare ones.

## Earlier baseline

Target: full speed (60 FPS) on a 2010s PC (e.g. 4-core Sandy Bridge i5-2400 or dual-core i3: roughly 2.5–3x slower per core than this host, 2–4 cores, SSE4.2/AVX1 at most). That corresponds to roughly **150–180+ FPS** headroom on this host.

Host machine: **13th Gen Intel Core i5-13450HX** (10 cores / 16 logical CPUs), Windows x64, MSVC 19.44 Release (`/O2 /Ob3 /LTCG`).

## 0.6.0 candidate compared with 0.5.1

On 2026-12-27, the two profile-guided Windows builds ran in turn on the plugged-in
i5-13450HX. Each result is the median of five runs from startup through frame 1200.
These headless runs measure emulation throughput. They exclude the window, overlay,
audio device and battery power limits.

| Game | 0.5.1 FPS | 0.6.0 FPS | Change |
| --- | ---: | ---: | ---: |
| Fire Emblem | 1070.7 | 1054.9 | −1.5% |
| Pokémon Emerald | 870.8 | 860.9 | −1.1% |
| Fire Emblem Shadow Dragon | 515.9 | 521.8 | +1.1% |
| Pokémon Black | 370.0 | 373.3 | +0.9% |
| Devil Survivor | 541.0 | 548.6 | +1.4% |

The largest slowdown was 1.5%. Small differences can vary with background load and CPU clocks.

```powershell
python tools/bench.py --exe old/emugbds.exe --exe new/emugbds.exe --warmup 0 --end 1200 --runs 5 --max-loss 3
```

## How to Run the Tools

### 1. Headless Benchmark (`tools/bench.py`)

Copies each ROM in `roms/` (plus its `.sav` and `bios/`) into a temporary directory, runs headless for warm-up (`--warmup`, default 600) and warm-up+window (`--end`, default 1800), subtracts wall times, and reports median FPS over 3 runs:

```powershell
# All cores (uses build/Release/emugbds.exe by default)
python tools/bench.py

# Pinned to the first 2 logical CPUs to simulate a dual-core machine
python tools/bench.py --cores 2

# Custom executable or frame window
python tools/bench.py --exe build/prof/Release/emugbds.exe --warmup 600 --end 1800 --runs 3
```

Repeat `--exe` to compare builds in turns. `--max-loss 5` makes the exit code 1 when one is more than 5%
slower than the first, and `--json report.json` keeps every run.

### 2. Windows Sampling Profiler (`tools/sampleprof/`)

Build the profiler once:

```powershell
cmake -S tools/sampleprof -B build/sampleprof
cmake --build build/sampleprof --config Release
```

Build a separate Release tree of `emugbds` with PDB debug info (keeping full Release optimization):

```powershell
cmake -S . -B build/prof -DBUILD_TESTING=OFF `
  -DCMAKE_CXX_FLAGS_RELEASE="/O2 /Ob2 /DNDEBUG /Zi" `
  -DCMAKE_EXE_LINKER_FLAGS_RELEASE="/DEBUG /OPT:REF /OPT:ICF"
cmake --build build/prof --config Release --target emugbds --parallel
```

Run the profiler on a temporary copy of a ROM (never directly on `roms/`):

```powershell
build\sampleprof\Release\sampleprof.exe build\profile.txt -- build\prof\Release\emugbds.exe <temp-rom-copy> --frames 1800
```

`sampleprof.exe` samples each thread's `RIP` every ~1 ms via `SuspendThread` / `GetThreadContext` / `ResumeThread`, resolves symbols with `dbghelp` using `emugbds.pdb`, and writes self-sample counts and percentages overall and per thread.

---

## 0.5.0 on a PC that cannot keep up

On battery this PC needed about 17 ms of CPU time for a Pokémon Black frame, against 4.4 ms on mains, and a
frame may take 16.7. What changed for that case:

- While frames need more than 75% of their time and one comes late, every other picture at most is left out,
  and a window that would look the same is not presented again. The game itself runs every frame.
- Sound is stretched to the speed the game really has (a slightly lower pitch) instead of running dry.
- Unchanged 3D scenes are not drawn again, and when both DS CPUs wait, time jumps to the next event. Both are
  exact: pictures, sound and machine state were identical over 600 frames in four DS ROMs.

A PC that keeps up behaves as before. Skipping equal pictures there too was tried and dropped: the NVIDIA
driver stalled for up to 45 ms on the first picture after a pause.

Both builds profile-guided, in turns. Headless (frames 0-900, median of 3) the new one is 1.00-1.05x on all
cores, 1.01-1.04x with `--cores 2` and 1.01-1.04x with `--cores 1`; much of that is noise. Real windows for
13 seconds, medians, sound gaps for each run:

| CPU time taken away | Game | Before: fps, slowest 1%, longest frame, gaps | After |
| --- | --- | --- | --- |
| none | Pokémon Black | 59.8, 54.1, 18.6 ms, 0/0/0 | 59.7, 54.4, 18.8 ms, 0/0/0 |
| none | Devil Survivor | 59.8, 54.5, 18.6 ms, 0/0/0 | 59.9, 54.8, 18.4 ms, 0/0/0 |
| none | Emerald | 59.7, 54.4, 19.2 ms, 0/1/0 | 59.6, 54.6, 18.6 ms, 0/0/0 |
| 60% of CPUs 12, 13 | Pokémon Black | 58.3, 30.8, 36.7 ms, 10/16/10 | 59.6, 30.4, 44.1 ms, 4/4/3 |
| 60% of CPUs 12, 13 | Devil Survivor | 58.0, 26.7, 52.3 ms, 4/9/9 | 58.9, 30.9, 38.4 ms, 5/7/6 |
| 60% of CPUs 12, 13 | Emerald | 59.7, 43.3, 24.5 ms, 0/0/0 | 59.6, 43.3, 24.4 ms, 0/0/0 |
| 75% of CPUs 12, 13 | Pokémon Black | 50.9, 21.1, 52.3 ms, 36/40/38 | 52.2, 20.8, 54.3 ms, 21/20/24 |
| 40% of CPU 12 | Pokémon Black | 59.6, 41.0, 48.5 ms, 2/3 | 59.0, 35.9, 183 ms, 2/2 |
| 40% of CPU 12 | Devil Survivor | 59.8, 47.1, 22.3 ms, 0/0 | 59.8, 48.0, 21.9 ms, 0/0 |
| 40% of CPU 12 | Emerald | 59.6, 42.7, 42.1 ms, 0/1 | 59.7, 49.7, 21.1 ms, 0/0 |

So fewer sound gaps in Pokémon Black, not smoother frames: the slowest 1% did not improve there, and left-out
pictures show as judder. Single long stalls remain in both builds; two of the new one's runs had one of 342 ms
(handling window events) and one of 427 ms (in the graphics driver). This is a modern CPU made slower, not a
PC on battery, where the new build has not been measured.

```powershell
python tools/pacing-test.py --exe old/emugbds.exe --exe new/emugbds.exe --rom roms/Pokemon_Black_Version.nds --cpus 12,13 --steal 60
# As the PC is, for example on battery. "graphics", average_ms and worst_frame_ms in the report say where time went.
python tools/pacing-test.py --exe old/emugbds.exe --exe new/emugbds.exe --rom roms/Pokemon_Black_Version.nds --json battery.json
```

## 0.5.0 polishing: same speed, steadier frames

The build before the polishing work against the finished one, both profile-guided, in turns; frames
0-900, median of 5 runs (`tools/bench.py --max-loss 5`). Differences this small are noise. The pictures
of all games and test ROMs are identical at frames 300, 900, 1800 and 2700, with and without a BIOS.

| Game | All cores: before | after | | `--cores 2`: before | after | |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Fire Emblem | 1050.3 | 1050.5 | 1.000x | 1067.6 | 1056.7 | 0.990x |
| Emerald | 876.9 | 873.2 | 0.996x | 874.2 | 863.7 | 0.988x |
| Shadow Dragon | 493.5 | 498.4 | 1.010x | 488.9 | 493.5 | 1.009x |
| Devil Survivor | 515.7 | 519.9 | 1.008x | 427.4 | 430.2 | 1.006x |
| Pokémon Black (underscore filename) | 347.3 | 346.8 | 0.999x | 345.1 | 345.1 | 1.000x |

What a player sees is how evenly frames come. Real windows with Emerald and Pokémon Black at the same
time, 25 seconds (plain Release builds; the old one had only the timer added):

| | Slowest 1% of frames | Longest frame | Sound gaps |
| --- | ---: | ---: | ---: |
| before: paced by the sound queue | 29.3-29.6 fps | 35 ms | 0 |
| after: paced by the clock | 53.8-55.1 fps | 19-21 ms | 0 |

Short of CPU time (Pokémon Black for 21 seconds, sharing its CPUs with programs that compute half of the time):

| CPUs, other programs | Before: slowest 1%, sound gaps | After |
| --- | ---: | ---: |
| 1, 1 | 15.0 fps, 1 | 47.4-49.7 fps, 0 |
| 1, 2 | 14.1 fps, 51 | 44.7-53.8 fps, 0-1 |
| 2, 3 | 16.9 fps, 46 | 43.1-49.8 fps, 0 |

The last step was thread priority: without it the new pacing still had 23 to 32 gaps in the 2, 3 row.
These are modern CPU cores under a limit, not an old PC. Before is one run each, after two; the PC
was also doing other work, so read them as rough.

31 minutes with three windows (start page, Emerald, Pokémon Black): slowest 1% at 54.6 and 53.9 fps,
1 and 2 sound gaps in 111,000 frames each. Private memory went 38.1 to 38.2, 40.3 to 40.5 and 52.7 to
54.1 MiB. Opening Emerald and Pokémon Black in turn 200 times: 52.0 to 52.3 MiB.
On battery with the Windows power saver, Pokémon Black did not hold full speed on this PC: about 51 of 60 fps, with
sound gaps (one 45-second run; another program had just been suspended for it).

An idle start page wakes about 150 times a second. Nearly all of it is a thread of the Intel OpenGL
driver; the app's own thread wakes about 4 times.

## 0.5.0 startup and resource changes

Three interleaved runs per profile-guided build, all cores, frames 0–900 including startup.
These medians measure the intro only.

| Game | Released 0.4.0 FPS | Earlier 0.5.0 FPS | Current 0.5.0 FPS |
| --- | ---: | ---: | ---: |
| Fire Emblem | 1072.0 | 1034.4 | 1039.0 |
| Emerald | 873.2 | 848.8 | 845.2 |
| Shadow Dragon | 480.8 | 449.4 | 477.1 |
| Devil Survivor | 490.9 | 470.0 | 504.0 |
| Pokémon Black (underscore filename) | 319.4 | 294.7 | 336.9 |

The first two-core Pokémon Black measurements varied widely. A separate three-run
comparison on two logical CPUs over the same 900 frames gave 298.0 FPS before
and 336.9 FPS after. A longer Emerald check (1,800 frames, five runs, all cores)
gave 836.1 and 847.6 FPS respectively.

On this PC, the idle start page used 0.24% of one logical CPU and 81.4 MiB of
working set, down from 2.48% and 97.9 MiB in the earlier 0.5.0 build. Playing
Pokémon Black used 95.0 MiB instead of 363.6 MiB. These are short samples of
the real window with the ROM on an internal SSD. Windows can cache mapped ROM
pages outside the process working set. Other drives can still load the whole file.
During a two-minute Pokémon Black run, the working set rose from 99.4 MiB at
30 seconds to 123.2 MiB at 120 seconds. Private memory rose from 49.0 to 53.0 MiB.
This short run cannot establish long-term memory stability.

To reproduce, pass the two builds in the same order to both tools. The resource
test opens temporary copies of the app and measures active, paused and minimized windows.

```powershell
python tools/bench.py --exe old/emugbds.exe --exe new/emugbds.exe --warmup 0 --end 900 --runs 3
python tools/resource-test.py old/emugbds.exe new/emugbds.exe --seconds 3 --rom roms/Pokemon_Black_Version.nds
```

## Earlier 0.5.0 baseline (frames 0–1200, best of 2 runs)

The released 0.4.0 exe against 0.5.0 built the same way (PGO), runs interleaved, start-up included. Do not compare with the tables below, which measure other frames and builds.

| ROM | 0.4.0 (all cores) | 0.5.0 | | 0.4.0 (`--cores 2`) | 0.5.0 | |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| `Fire_Emblem.gba` | 1067.6 | 1042.9 | 0.98x | 1023.3 | 1038.2 | 1.01x |
| `Pokemon_Emerald.gba` | 876.4 | 838.5 | 0.96x | 879.7 | 847.8 | 0.96x |
| `Fire_Emblem_Shadow_Dragon.nds` | 497.9 | 462.2 | 0.93x | 497.9 | 461.2 | 0.93x |
| `Shin_Megami_Tensei_Devil_Survivor.nds` | 493.5 | 470.2 | 0.95x | 394.5 | 374.7 | 0.95x |
| `Pokemon_Black_Version.nds` | 336.6 | 308.0 | 0.92x | 325.3 | 298.3 | 0.92x |

The up to 8% goes to accuracy: the ARM9 checks its cache tags on each access, DMA and timers are exact within a slice, and the GBA picture is drawn a line at a time. Two things keep that cost down: the last cache line hit is remembered, and DS timers advance in batches up to the next overflow or register access.

---

## 0.4.0 Results (Frames 600–1800, Median of 3 Runs)

Before is commit `beddf3c`, after is the 0.4.0 code; both are plain Release builds (no PGO) measured back to back on the host above. Compare columns within this table only: the host ran faster that day than for the baseline further down, and single runs vary by up to about 10%.

| ROM | All cores: before | after | | `--cores 2`: before | after | | Est. 2010s PC (2 cores, ÷2.5–3) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `Fire_Emblem.gba` | 260.5 | 864.9 | 3.3x | 233.2 | 673.9 | 2.9x | ~225–270 |
| `Pokemon_Emerald.gba` | 207.5 | 749.3 | 3.6x | 162.2 | 706.4 | 4.4x | ~235–283 |
| `Fire_Emblem_Shadow_Dragon.nds` | 257.9 | 466.7 | 1.8x | 235.9 | 414.3 | 1.8x | ~138–166 |
| `Shin_Megami_Tensei_Devil_Survivor.nds` | 182.2 | 445.4 | 2.4x | 153.0 | 356.6 | 2.3x | ~119–143 |
| `Pokemon_Black_Version.nds` | 146.9 | 255.9 | 1.7x | 140.4 | 245.4 | 1.7x | ~82–98 |
| `Pokemon Black Version.nds` | 146.6 | 260.8 | 1.8x | 135.0 | 247.1 | 1.8x | ~82–99 |

Every ROM measured is above the 150–180 FPS target. The last column is an estimate; no 2010s PC has been measured.

What changed:
- **CPU and memory**: decode tables for ARM and Thumb, and 16 KiB page tables so most reads and writes skip the bus. GBA timers and sound advance in batches up to the next overflow or register access.
- **2D**: tile rows are decoded once per tile, layers are composed a line at a time, and the GBA screen no longer allocates frame-sized buffers.
- **3D**: per-polygon setup and texture format are resolved before the pixel loop. With 4 or more logical CPUs a helper thread draws every other 16-row strip.

### Where the time goes now (main thread, 1800 frames)

| ROM | Top functions |
| --- | --- |
| `Pokemon_Black_Version.nds` | `RunNoPrefetch` ARM9 35.5%, ARM7 8.2%, `RenderAffineBg` 5.2%, `ExecuteArmBlockDataTransfer` 5.2%, `Timers::Advance` 4.2% |
| `Shin_Megami_Tensei_Devil_Survivor.nds` | `RunNoPrefetch` ARM9 28.9%, waiting for the 3D threads 10.7% (was 33.6%), `ComposeLine` 8.6%, `Timers::Advance` 6.6% |
| `Pokemon_Emerald.gba` | `StepPrefetchFast` 41.3%, `RunFrame` 15.1%, `ExecuteThumbInstruction` 14.4%, `UpdateVideoFrame` 8.9% |

In Devil Survivor each 3D thread is idle about 80% of the time, so the ARM9 interpreter is now the limit in every DS game measured.

### Checking that a speed change keeps the picture

The frame hashes in `tests/accuracy-expected.txt` cover the test ROMs. For the games, compare frames against a build of the starting commit. Games do not reach every path: two differences in this round (a 3D span clipped to one column, and MASTER_BRIGHT FFFFh on the first line) only showed up when random scenes were run through the old and new code side by side. Both are fixed and have unit tests.

---

## Baseline Benchmark Table (Before the 0.4.0 Speed Work; Frames 600–1800, Median of 3 Runs)

| ROM | System | All Cores (FPS) | `--cores 2` (FPS) | Est. 2010s PC (÷2.5–3) |
| --- | --- | ---: | ---: | ---: |
| `Fire_Emblem.gba` | GBA | 205.5 | 195.8 | ~65–82 |
| `Pokemon_Emerald.gba` | GBA | 177.1 | 167.8 | ~56–71 |
| `Fire_Emblem_Shadow_Dragon.nds` | DS (2D) | 206.4 | 186.5 | ~62–83 |
| `Shin_Megami_Tensei_Devil_Survivor.nds` | DS (3D) | 141.9 | 123.7 | ~41–57 |
| `Pokemon_Black_Version.nds` | DS (CPU/3D) | 118.5 | 106.5 | ~35–47 |
| `Pokemon Black Version.nds` | DS (CPU/3D) | 118.4 | 111.3 | ~37–47 |

Both `Pokemon_Black_Version.nds` and `Shin_Megami_Tensei_Devil_Survivor.nds` are well below the 150–180 FPS headroom needed for a 2010s PC, and `Pokemon_Emerald.gba` is borderline.

The hotspot lists from before the 0.4.0 work named code that is gone since; they are in the git history of this file.
