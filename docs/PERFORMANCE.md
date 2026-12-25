# Performance Baseline and Hotspot Report

Target: full speed (60 FPS) on a 2010s PC (e.g. 4-core Sandy Bridge i5-2400 or dual-core i3: roughly 2.5–3x slower per core than this host, 2–4 cores, SSE4.2/AVX1 at most). That corresponds to roughly **150–180+ FPS** headroom on this host.

Host machine: **13th Gen Intel Core i5-13450HX** (10 cores / 16 logical CPUs), Windows x64, MSVC 19.44 Release (`/O2 /Ob3 /LTCG`).

## How to Run the Tools

### 1. Headless Benchmark (`tools/bench.py`)

Copies each ROM in `roms/` (plus its `.sav` and `bios/`) into a temporary directory, runs headless for warm-up (`--warmup`, default 600) and warm-up+window (`--end`, default 1800), subtracts wall times, and reports median FPS over 3 runs:

```powershell
# All cores (uses build/Release/emugbds.exe by default)
python tools/bench.py

# Pinned to the first 2 logical CPUs to simulate a dual-core machine
python tools/bench.py --cores 2

# Custom executable or frame window
python tools/bench.py --exe build-prof/Release/emugbds.exe --warmup 600 --end 1800 --runs 3
```

### 2. Windows Sampling Profiler (`tools/sampleprof/`)

Build the profiler once:

```powershell
cmake -S tools/sampleprof -B build-sampleprof
cmake --build build-sampleprof --config Release
```

Build a separate Release tree of `emugbds` with PDB debug info (keeping full Release optimization):

```powershell
cmake -S . -B build-prof -DBUILD_TESTING=OFF `
  -DCMAKE_CXX_FLAGS_RELEASE="/O2 /Ob2 /DNDEBUG /Zi" `
  -DCMAKE_EXE_LINKER_FLAGS_RELEASE="/DEBUG /OPT:REF /OPT:ICF"
cmake --build build-prof --config Release --target emugbds --parallel
```

Run the profiler on a temporary copy of a ROM (never directly on `roms/`):

```powershell
build-sampleprof\Release\sampleprof.exe profile.txt -- build-prof\Release\emugbds.exe <temp-rom-copy> --frames 1800
```

`sampleprof.exe` samples each thread's `RIP` every ~1 ms via `SuspendThread` / `GetThreadContext` / `ResumeThread`, resolves symbols with `dbghelp` using `emugbds.pdb`, and writes self-sample counts and percentages overall and per thread.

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

---

## Baseline Hotspot Reports (Before the 0.4.0 Speed Work; 1800 Frames, Self Samples)

Windows OS thread-pool threads (`NtWaitForWorkViaWorkerFactory`, `ZwWaitForMultipleObjects`, 100% idle) are omitted below; only active emulator threads (main thread and, on DS, the `Gpu3d` worker thread) are shown. Percentages are of that thread's samples.

### 1. GBA: `Pokemon_Emerald.gba` (1910 main-thread samples, 9.74 s)

#### Main Thread

| Rank | Samples | % | Function |
| ---: | ---: | ---: | --- |
| 1 | 319 | 16.70% | `emugbds::ingba::Core::UpdateVideoFrame` (`sample_mode0_text_bg` lambda) |
| 2 | 269 | 14.08% | `emugbds::ingba::MemoryBus::DirectReadPointer` |
| 3 | 184 | 9.63% | `emugbds::ingba::Core::RunFrame` |
| 4 | 156 | 8.17% | `emugbds::arm::ArmCpu::ExecuteThumbInstruction` |
| 5 | 132 | 6.91% | `emugbds::ingba::Core::UpdateVideoFrame` |
| 6 | 112 | 5.86% | `emugbds::ingba::MemoryBus::AdvanceTimers` |
| 7 | 110 | 5.76% | `emugbds::arm::ArmCpu::ExecuteNext` |
| 8 | 91 | 4.76% | `emugbds::ingba::MemoryBus::Read16` |
| 9 | 66 | 3.46% | `emugbds::ingba::MemoryBus::Read8` |
| 10 | 60 | 3.14% | `emugbds::ingba::MemoryBus::IncrementTimer` |
| 11 | 56 | 2.93% | `emugbds::arm::ArmCpu::Step` |
| 12 | 45 | 2.36% | `emugbds::arm::ArmCpu::ExecuteArmDataProcessing` |
| 13 | 43 | 2.25% | `emugbds::ingba::Core::ServicePendingInterrupts` |
| 14 | 41 | 2.15% | `memset_repstos` |
| 15 | 40 | 2.09% | `emugbds::ingba::Apu::RunPsg` |

**Top 5 — likely causes:**
1. **`sample_mode0_text_bg` lambda (16.70%)**: Invoked per pixel per enabled BG layer, recomputing tile coordinates and calling `bus_.Read16`/`Read8` for the tilemap entry, tile byte, and palette on every pixel instead of once per tile/row.
2. **`ingba::MemoryBus::DirectReadPointer` (14.08%)**: Switch/bounds/mirroring dispatch executed on every CPU fetch, data load, and per-pixel VRAM/palette read from `UpdateVideoFrame`.
3. **`ingba::Core::RunFrame` (9.63%)**: Per-instruction outer loop polling halt/interrupts, calling `AdvanceTimers`, and doing modulo `% kCyclesPerScanline` / `% kCyclesPerFrame` LCD edge checks on every single CPU step.
4. **`arm::ArmCpu::ExecuteThumbInstruction` (8.17%)**: Per-instruction Thumb decode/dispatch branch chain (GBA games run mostly Thumb code).
5. **`ingba::Core::UpdateVideoFrame` (6.91%)**: Allocates 8 frame-sized `std::vector`s per frame (also driving `memset_repstos` and `NtFreeVirtualMemory`) and evaluates pixel composition/windows across all 38,400 pixels.

---

### 2. 2D DS: `Fire_Emblem_Shadow_Dragon.nds` (1801 main / 1770 3D-worker samples, 9.05 s)

#### Main Thread (1801 samples)

| Rank | Samples | % | Function |
| ---: | ---: | ---: | --- |
| 1 | 274 | 15.21% | `emugbds::inds::Engine2d::RenderTextBg` |
| 2 | 248 | 13.77% | `emugbds::inds::Engine2d::Compose` |
| 3 | 205 | 11.38% | `emugbds::arm::ArmCpu::ExecuteNext` |
| 4 | 183 | 10.16% | `emugbds::inds::MemoryBus::View::Read32` |
| 5 | 178 | 9.88% | `emugbds::inds::Core::RunCpu` |
| 6 | 137 | 7.61% | `emugbds::arm::ArmCpu::ExecuteArmDataProcessing` |
| 7 | 54 | 3.00% | `emugbds::inds::Timers::Advance` |
| 8 | 53 | 2.94% | `emugbds::arm::ArmCpu::ExecuteArmBlockDataTransfer` |
| 9 | 34 | 1.89% | `emugbds::inds::Engine2d::DrawLine` |
| 10 | 31 | 1.72% | `emugbds::inds::Engine2d::FillWindowMasks` |
| 11 | 30 | 1.67% | `emugbds::inds::Engine2d::ComposeLine` |
| 12 | 29 | 1.61% | `emugbds::arm::ArmCpu::DecodeArmOperand2` |
| 13 | 28 | 1.55% | `emugbds::arm::ArmCpu::ConditionPassed` |
| 14 | 26 | 1.44% | `emugbds::inds::Core::RunFrame` |
| 15 | 25 | 1.39% | `emugbds::arm::ArmCpu::ExecuteArmSingleDataTransfer` |

#### 3D Worker Thread (1770 samples)

| Rank | Samples | % | Function |
| ---: | ---: | ---: | --- |
| 1 | 1727 | 97.57% | `ntdll.dll!ZwWaitForAlertByThreadId` (idle waiting on `worker_cv_`) |
| 2 | 32 | 1.81% | `emugbds::inds::Gpu3d::Render` |
| 3 | 6 | 0.34% | `memset_repstos` |
| 4 | 4 | 0.23% | `ntdll.dll!RtlSleepConditionVariableSRW` |
| 5 | 1 | 0.06% | `ntdll.dll!RtlWakeAllConditionVariable` |

**Top 5 (Main Thread) — likely causes:**
1. **`inds::Engine2d::RenderTextBg` (15.21%)**: Runs on both 2D engines for every visible scanline (384 lines/frame × active text BGs), doing per-pixel nibble/palette unpacking and branches inside the inner 8-pixel tile loop.
2. **`inds::Engine2d::Compose` (13.77%)**: Called per pixel whenever windows, colour effects, or semi-transparent OBJs are enabled, scanning up to 4 BGs + OBJ + backdrop with per-pixel priority and blend logic.
3. **`arm::ArmCpu::ExecuteNext` (11.38%)**: Per-instruction ARM/Thumb fetch + cascading bitmask decode chain executed at ~66 MHz (ARM9) + ~33 MHz (ARM7).
4. **`inds::MemoryBus::View::Read32` (10.16%)**: Virtual `IBus` read dispatch and TCM/region address translation on every 32-bit ARM opcode fetch and word load.
5. **`inds::Core::RunCpu` (9.88%)**: Per-instruction loop interleaved in 32-cycle slices checking halt state, IRQ assertion, `cpu.Step()`, `TakeCycles()`, and halt/GBA-mode flags every instruction.

---

### 3. 3D DS Scene: `Shin_Megami_Tensei_Devil_Survivor.nds` (2350 main / 2320 3D-worker samples, 12.82 s)

#### Main Thread (2350 samples)

| Rank | Samples | % | Function |
| ---: | ---: | ---: | --- |
| 1 | 789 | 33.57% | `ntdll.dll!ZwWaitForAlertByThreadId` (stalled in `Gpu3d::FinishRender`) |
| 2 | 217 | 9.23% | `emugbds::arm::ArmCpu::ExecuteNext` |
| 3 | 182 | 7.74% | `emugbds::inds::Core::RunCpu` |
| 4 | 165 | 7.02% | `emugbds::inds::Engine2d::Compose` |
| 5 | 150 | 6.38% | `emugbds::inds::MemoryBus::View::Read32` |
| 6 | 144 | 6.13% | `emugbds::arm::ArmCpu::ExecuteArmDataProcessing` |
| 7 | 53 | 2.26% | `emugbds::arm::ArmCpu::ExecuteArmBlockDataTransfer` |
| 8 | 53 | 2.26% | `emugbds::inds::Engine2d::ComposeLine` |
| 9 | 50 | 2.13% | `emugbds::inds::Timers::Advance` |
| 10 | 48 | 2.04% | `emugbds::inds::Engine2d::DrawLine` |
| 11 | 45 | 1.91% | `emugbds::inds::Engine2d::RenderAffineBg` |
| 12 | 43 | 1.83% | `emugbds::inds::Engine2d::RenderTextBg` |
| 13 | 32 | 1.36% | `emugbds::arm::ArmCpu::ExecuteArmSingleDataTransfer` |
| 14 | 29 | 1.23% | `emugbds::arm::ArmCpu::TimedBus::Read32` |
| 15 | 26 | 1.11% | `emugbds::arm::ArmCpu::DecodeArmOperand2` |

#### 3D Worker Thread (2320 samples)

| Rank | Samples | % | Function |
| ---: | ---: | ---: | --- |
| 1 | 1301 | 56.08% | `ntdll.dll!ZwWaitForAlertByThreadId` (idle before 3D intro / between frames) |
| 2 | 715 | 30.82% | `emugbds::inds::Gpu3d::DrawPolygon` |
| 3 | 239 | 10.30% | `emugbds::inds::Gpu3d::TexelColor` |
| 4 | 23 | 0.99% | `emugbds::inds::Gpu3d::Render` |
| 5 | 23 | 0.99% | `floor` (CRT `std::floor`) |
| 6 | 7 | 0.30% | `emugbds::inds::Gpu3d::ClearFrame` |
| 7 | 6 | 0.26% | `memset_repstos` |
| 8 | 2 | 0.09% | `ntdll.dll!RtlSleepConditionVariableSRW` |
| 9 | 1 | 0.04% | `floor_sse41` |
| 10 | 1 | 0.04% | `std::thread::_Invoke` |

**Top 5 (Main + 3D Worker) — likely causes:**
1. **`ntdll!ZwWaitForAlertByThreadId` on Main Thread (33.57%)**: Main thread blocks in `Gpu3d::FinishRender()` because the software 3D rasterizer on the worker thread takes longer than a full CPU+2D frame during the 3D intro.
2. **`inds::Gpu3d::DrawPolygon` on Worker Thread (30.82%)**: Per-pixel `double`-precision division (`1.0 / at(left.inv_w, right.inv_w)`), `std::floor` calls, and branchy shading/blending/AA checks inside the innermost span loop.
3. **`inds::Gpu3d::TexelColor` on Worker Thread (10.30%)**: Called per visible textured pixel; re-decodes texture format, dimensions, wrap flags, and palette base from `polygon.texture` on every pixel instead of hoisting per-polygon.
4. **`arm::ArmCpu::ExecuteNext` on Main Thread (9.23%)**: Per-instruction ARM/Thumb fetch and decode chain across both DS CPUs.
5. **`inds::Core::RunCpu` on Main Thread (7.74%)**: Per-instruction stepping loop with halt/IRQ/cycle-balance checks on every instruction in 32-cycle slices.

---

### 4. CPU-Heavy DS Scene: `Pokemon_Black_Version.nds` (2963 main / 2880 3D-worker samples, 15.27 s)

`Pokemon_Black_Version.nds` is the slowest ROM in the 600–1800 benchmark (118.5 FPS all cores / 106.5 FPS on 2 cores) and is overwhelmingly **CPU-interpreter and memory-bus bound** during frames 0–1800:

#### Main Thread (2963 samples)

| Rank | Samples | % | Function |
| ---: | ---: | ---: | --- |
| 1 | 496 | 16.74% | `emugbds::arm::ArmCpu::ExecuteNext` |
| 2 | 404 | 13.63% | `emugbds::inds::Core::RunCpu` |
| 3 | 370 | 12.49% | `emugbds::inds::MemoryBus::View::Read32` |
| 4 | 357 | 12.05% | `emugbds::arm::ArmCpu::ExecuteArmDataProcessing` |
| 5 | 124 | 4.18% | `emugbds::arm::ArmCpu::ExecuteArmBlockDataTransfer` |
| 6 | 96 | 3.24% | `emugbds::inds::Engine2d::RenderAffineBg` |
| 7 | 79 | 2.67% | `emugbds::arm::ArmCpu::TimedBus::Read8` |
| 8 | 69 | 2.33% | `emugbds::arm::ArmCpu::ExecuteArmSingleDataTransfer` |
| 9 | 64 | 2.16% | `emugbds::inds::Timers::Advance` |
| 10 | 56 | 1.89% | `emugbds::inds::MemoryBus::View::Read8` |
| 11 | 54 | 1.82% | `emugbds::inds::Engine2d::ComposeLine` |
| 12 | 52 | 1.75% | `emugbds::arm::ArmCpu::TimedBus::Read32` |
| 13 | 48 | 1.62% | `ntdll.dll!NtReadFile` (loading 256 MiB ROM at startup) |
| 14 | 47 | 1.59% | `emugbds::arm::ArmCpu::DecodeArmOperand2` |
| 15 | 42 | 1.42% | `emugbds::inds::Engine2d::DrawLine` |

#### 3D Worker Thread (2880 samples)

| Rank | Samples | % | Function |
| ---: | ---: | ---: | --- |
| 1 | 2830 | 98.26% | `ntdll.dll!ZwWaitForAlertByThreadId` (idle) |
| 2 | 40 | 1.39% | `emugbds::inds::Gpu3d::Render` |
| 3 | 9 | 0.31% | `memset_repstos` |
| 4 | 1 | 0.03% | `ntdll.dll!RtlSleepConditionVariableSRW` |

**Top 5 (Main Thread) — likely causes:**
1. **`arm::ArmCpu::ExecuteNext` (16.74%)**: Per-instruction ARM decode cascade; Pokemon Black keeps ARM9 active without halting as much as 2D games, amplifying interpreter dispatch cost.
2. **`inds::Core::RunCpu` (13.63%)**: Per-instruction loop checking halt, IRQ, and cycle balance on every executed instruction across 32-cycle slices.
3. **`inds::MemoryBus::View::Read32` (12.49%)**: Virtual bus read + TCM/region lookup executed on every 32-bit instruction fetch and word load.
4. **`arm::ArmCpu::ExecuteArmDataProcessing` (12.05%)**: High-frequency ALU instruction handler with per-instruction opcode switch, operand-2 barrel shifter decode, and CPSR flag updates.
5. **`arm::ArmCpu::ExecuteArmBlockDataTransfer` (4.18%)**: `LDM`/`STM` loops issuing individual timed bus reads/writes per register bit in the 16-bit mask.
