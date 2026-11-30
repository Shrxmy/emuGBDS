import argparse
import ctypes
import os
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
    exe_path: Path,
    rom_path: Path,
    bios_dir: Path,
    warmup: int,
    end_frame: int,
    runs: int,
) -> tuple[float, list[float]]:
    window_frames = end_frame - warmup
    with tempfile.TemporaryDirectory(prefix="emugbds-bench-") as tmp_dir:
        tmp_path = Path(tmp_dir)
        if bios_dir.is_dir():
            shutil.copytree(bios_dir, tmp_path / "bios")
        rom_copy = tmp_path / rom_path.name
        shutil.copy2(rom_path, rom_copy)
        save_src = rom_path.with_suffix(".sav")
        save_dst = tmp_path / save_src.name

        fps_samples: list[float] = []
        for _ in range(runs):
            if save_src.is_file():
                shutil.copy2(save_src, save_dst)
            elif save_dst.exists():
                save_dst.unlink()
            t_warm = run_frames(exe_path, rom_copy, tmp_path, warmup) if warmup > 0 else 0.0

            if save_src.is_file():
                shutil.copy2(save_src, save_dst)
            elif save_dst.exists():
                save_dst.unlink()
            t_total = run_frames(exe_path, rom_copy, tmp_path, end_frame)

            dt = t_total - t_warm
            if dt <= 0.0:
                raise RuntimeError(f"non-positive measured window ({dt:.4f}s)")
            fps_samples.append(window_frames / dt)

    return statistics.median(fps_samples), fps_samples


def main() -> int:
    parser = argparse.ArgumentParser(description="Benchmark ROMs in roms/ headless.")
    parser.add_argument(
        "--exe",
        default="build/Release/emugbds.exe",
        help="Path to emugbds executable (default: build/Release/emugbds.exe)",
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
    args = parser.parse_args()

    if args.end <= args.warmup or args.warmup < 0 or args.runs <= 0:
        print("error: invalid --warmup/--end/--runs values", file=sys.stderr)
        return 2

    if args.cores is not None:
        set_cpu_affinity(args.cores)

    exe_path = Path(args.exe).resolve()
    repo_root = Path(__file__).resolve().parent.parent
    roms_dir = repo_root / "roms"
    if not roms_dir.is_dir():
        print(f"error: roms directory not found: {roms_dir}", file=sys.stderr)
        return 2

    roms = sorted(
        (p for p in roms_dir.iterdir() if p.is_file() and p.suffix.lower() in {".gba", ".nds"}),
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
    print(f"{'ROM':40s}  {'Median FPS':>10s}  Runs", flush=True)

    failed = False
    for rom_path in roms:
        try:
            med, samples = bench_rom(exe_path, rom_path, bios_dir, args.warmup, args.end, args.runs)
            runs_str = ", ".join(f"{s:.1f}" for s in samples)
            print(f"{rom_path.name:40s}  {med:10.1f}  [{runs_str}]", flush=True)
        except Exception as exc:
            print(f"{rom_path.name:40s}  {'FAIL':>10s}  {exc}", flush=True)
            failed = True

    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
