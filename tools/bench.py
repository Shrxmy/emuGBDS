"""Speed of the ROMs in roms/, run headless on temporary copies, and whether a build got slower.

    python tools/bench.py --exe <old.exe> --exe <new.exe> [--cores 2] [--max-loss 5] [--json report.json]

Builds are compared by running them in turns, never with numbers from another day: the PC's own speed
changes more than most code does. With --max-loss the exit code is 1 when a ROM lost more than that.
"""
import argparse
import ctypes
import json
import os
import platform
import shutil
import statistics
import subprocess
import sys
import tempfile
import time
from pathlib import Path

TIMEOUT_SECONDS = 300
EXE_RETRY_SECONDS = 30.0


def set_cpu_affinity(cores: int) -> None:
    if cores <= 0:
        raise ValueError("--cores must be >= 1")
    if os.name == "nt":
        kernel32 = ctypes.windll.kernel32
        kernel32.GetCurrentProcess.restype = ctypes.c_void_p
        kernel32.SetProcessAffinityMask.argtypes = [ctypes.c_void_p, ctypes.c_size_t]
        kernel32.SetProcessAffinityMask.restype = ctypes.c_int
        max_cores = os.cpu_count() or cores
        n = min(cores, max_cores)
        mask = (1 << n) - 1
        if not kernel32.SetProcessAffinityMask(kernel32.GetCurrentProcess(), mask):
            raise OSError(f"SetProcessAffinityMask failed (error {ctypes.GetLastError()})")
    elif hasattr(os, "sched_setaffinity"):
        os.sched_setaffinity(0, set(range(cores)))


def run_frames(exe_path: Path, rom_copy: Path, cwd: Path, frames: int) -> float:
    deadline = time.monotonic() + EXE_RETRY_SECONDS
    while True:
        if not exe_path.is_file():
            if time.monotonic() >= deadline:
                raise FileNotFoundError(f"executable not found: {exe_path}")
            time.sleep(0.5)
            continue
        start = time.monotonic()
        try:
            result = subprocess.run(
                [str(exe_path), str(rom_copy), "--frames", str(frames)],
                cwd=cwd,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.PIPE,
                timeout=TIMEOUT_SECONDS,
            )
        except OSError:
            if time.monotonic() >= deadline:
                raise
            time.sleep(0.5)
            continue
        elapsed = time.monotonic() - start
        if result.returncode != 0:
            err = result.stderr.decode("utf-8", errors="replace").strip()
            raise RuntimeError(f"exit code {result.returncode}: {err}")
        return elapsed


def bench_rom(
    exe_paths: list[Path],
    rom_path: Path,
    bios_dir: Path,
    warmup: int,
    end_frame: int,
    runs: int,
) -> list[list[float]]:
    """FPS of each run, per exe. The builds take turns, so a slow spell of the machine hits them all."""
    window_frames = end_frame - warmup
    with tempfile.TemporaryDirectory(prefix="emugbds-bench-") as tmp_dir:
        tmp_path = Path(tmp_dir)
        if bios_dir.is_dir():
            shutil.copytree(bios_dir, tmp_path / "bios")
        rom_copy = tmp_path / rom_path.name
        shutil.copy2(rom_path, rom_copy)
        # Each run starts with the same cartridge data, even if the last
        # executable set the clock or created a save during warm-up.
        sidecars = [rom_path.with_suffix(suffix) for suffix in (".sav", ".rtc")]

        def timed(exe_path: Path, frames: int) -> float:
            for source in sidecars:
                target = tmp_path / source.name
                if source.is_file():
                    shutil.copy2(source, target)
                else:
                    target.unlink(missing_ok=True)
            return run_frames(exe_path, rom_copy, tmp_path, frames)

        samples: list[list[float]] = [[] for _ in exe_paths]
        for turn in range(runs):
            # Another one begins each time: being second alone cost an identical build 2%.
            for step in range(len(exe_paths)):
                which = (turn + step) % len(exe_paths)
                exe_path, fps = exe_paths[which], samples[which]
                dt = -timed(exe_path, warmup) if warmup > 0 else 0.0
                dt += timed(exe_path, end_frame)
                if dt <= 0.0:
                    raise RuntimeError(f"non-positive measured window ({dt:.4f}s)")
                fps.append(window_frames / dt)

    return samples


def main() -> int:
    parser = argparse.ArgumentParser(description="Benchmark ROMs in roms/ headless.")
    parser.add_argument(
        "--exe",
        action="append",
        help="Path to emugbds executable (default: build/Release/emugbds.exe). Repeat to compare builds with the first one",
    )
    parser.add_argument(
        "--cores",
        type=int,
        default=None,
        help="Pin process to the first N logical CPUs",
    )
    parser.add_argument(
        "--warmup",
        type=int,
        default=600,
        help="Warm-up frames (default: 600)",
    )
    parser.add_argument(
        "--end",
        type=int,
        default=1800,
        help="End frame of measured window (default: 1800)",
    )
    parser.add_argument(
        "--runs",
        type=int,
        default=3,
        help="Number of runs for median (default: 3)",
    )
    parser.add_argument("--max-loss", type=float, help="Fail when a build is more than this many percent slower than the first")
    parser.add_argument("--json", help="Write a report with every run here")
    parser.add_argument("--only", default="", help="Only ROMs whose name contains this")
    args = parser.parse_args()

    if args.end <= args.warmup or args.warmup < 0 or args.runs <= 0:
        print("error: invalid --warmup/--end/--runs values", file=sys.stderr)
        return 2

    if args.cores is not None:
        set_cpu_affinity(args.cores)

    exe_paths = [Path(exe).resolve() for exe in args.exe or ["build/Release/emugbds.exe"]]
    repo_root = Path(__file__).resolve().parent.parent
    roms_dir = repo_root / "roms"
    if not roms_dir.is_dir():
        print(f"error: roms directory not found: {roms_dir}", file=sys.stderr)
        return 2

    roms = sorted(
        (p for p in roms_dir.iterdir() if p.is_file() and p.suffix.lower() in {".gba", ".nds"}
         and args.only.lower() in p.name.lower()),
        key=lambda p: p.name.lower(),
    )
    if not roms:
        print(f"error: no .gba or .nds ROMs found in {roms_dir}", file=sys.stderr)
        return 2

    bios_dir = repo_root / "bios"
    cores_label = str(args.cores) if args.cores is not None else "all"
    print(
        f"Benchmarking {len(roms)} ROM(s), frames {args.warmup}-{args.end}, "
        f"median of {args.runs} runs, cores={cores_label}",
        flush=True,
    )
    print(f"{'ROM':40s}  {'Median FPS':>10s}  {'Best':>7s}  Runs", flush=True)

    failed = False
    report = {"pc": platform.processor(), "cpus": os.cpu_count(), "cores": cores_label, "frames": [args.warmup, args.end],
              "date": time.strftime("%Y-%m-%d %H:%M"), "builds": [str(p) for p in exe_paths], "roms": {}}
    for rom_path in roms:
        try:
            results = bench_rom(exe_paths, rom_path, bios_dir, args.warmup, args.end, args.runs)
            report["roms"][rom_path.name] = [{"median": round(statistics.median(s), 1), "runs": [round(v, 1) for v in s]} for s in results]
            for number, samples in enumerate(results):
                name = rom_path.name if number == 0 else f"  {exe_paths[number].parent.parent.name}/{exe_paths[number].parent.name}"
                ratio = f"  {statistics.median(samples) / statistics.median(results[0]):.3f}x" if number else ""
                runs_str = ", ".join(f"{s:.1f}" for s in samples)
                if args.max_loss is not None and statistics.median(samples) < statistics.median(results[0]) * (1 - args.max_loss / 100):
                    ratio += "  SLOWER"
                    failed = True
                print(f"{name[:40]:40s}  {statistics.median(samples):10.1f}  {max(samples):7.1f}  [{runs_str}]{ratio}", flush=True)
        except Exception as exc:
            print(f"{rom_path.name:40s}  {'FAIL':>10s}  {exc}", flush=True)
            failed = True

    if args.json:
        Path(args.json).write_text(json.dumps(report, indent=2), encoding="utf-8")
    return 1 if failed else 0


if __name__ == "__main__":
    from test_processes import contain_children
    contain_children()
    sys.exit(main())
