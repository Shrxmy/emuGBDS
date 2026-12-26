"""How evenly real windows play when the PC is slow: builds in turns, on CPUs that are made slower on purpose.

    python tools/pacing-test.py --exe <old.exe> --exe <new.exe> --rom roms/Pokemon_Black_Version.nds --cpus 12,13 --steal 60

--cpus keeps the game on those logical CPUs. --steal 60 takes 60% of each away in slices of a few milliseconds
(a program of this test that comes before everything ordinary), which is as near to a CPU with 40% of the clock
as a test can get without touching the power settings. Without either it measures the PC as it is, for example
on battery. Needs `pip install psutil`. Everything runs on temporary copies, with the sound on at 1% volume.
"""
import argparse
import ctypes
import hashlib
import json
import statistics
import subprocess
import sys
import tempfile
import time
from importlib import import_module
from pathlib import Path

import psutil

start = import_module("endurance-test").start
KEYS = ("average_fps", "low_1_percent_fps", "worst_ms", "audio_underruns")


def steal(cpu: int, percent: float) -> None:
    """Runs in a process of its own until it is killed."""
    kernel = ctypes.WinDLL("kernel32")
    kernel.CreateWaitableTimerExW.restype = kernel.GetCurrentThread.restype = kernel.GetCurrentProcess.restype = ctypes.c_void_p
    psutil.Process().cpu_affinity([cpu])
    kernel.SetThreadPriority(ctypes.c_void_p(kernel.GetCurrentThread()), 15)  # above the game's own priority
    timer = ctypes.c_void_p(kernel.CreateWaitableTimerExW(None, None, 2, 0x1F0003))  # 2: high resolution
    rest = 0.002  # what the game gets at a time; the timer may add to it, so the taking follows the clock
    clock = time.perf_counter
    while True:
        begin = clock()
        kernel.SetWaitableTimer(timer, ctypes.byref(ctypes.c_int64(int(-rest * 1e7))), 0, None, None, False)
        kernel.WaitForSingleObject(timer, 0xFFFFFFFF)
        until = clock()
        until += (until - begin) * percent / (100.0 - percent)
        while clock() < until:
            pass


def play(exe: Path, rom: str, args) -> dict:
    with tempfile.TemporaryDirectory(prefix="emugbds-pacing-") as tmp:
        folder = Path(tmp) / "app"
        thieves = [subprocess.Popen([sys.executable, __file__, "--thief", str(cpu), str(args.steal)])
                   for cpu in (args.cpus if args.steal else [])]
        plugged = getattr(psutil.sensors_battery(), "power_plugged", None)
        window = start(exe, rom, folder, True)
        try:
            time.sleep(3)
            before = window.cpu_times()
            begin = time.monotonic()
            time.sleep(args.seconds)
            if window.poll() is not None or getattr(psutil.sensors_battery(), "power_plugged", None) != plugged:
                raise RuntimeError("the window closed, or the power changed")
            after = window.cpu_times()
            cpu = 100 * (after.user + after.system - before.user - before.system) / (time.monotonic() - begin)
        finally:
            for thief in thieves:  # first, so that closing is quick
                thief.kill()
                thief.wait()
            if window.poll() is None:  # as the player would close it
                subprocess.run(["taskkill", "/PID", str(window.pid)], capture_output=True, check=False)
            window.wait(20)
        return {**json.loads((folder / "frames.json").read_text()), "cpu_percent": round(cpu, 1), "plugged": plugged}


def main() -> int:
    if sys.argv[1:2] == ["--thief"]:
        steal(int(sys.argv[2]), float(sys.argv[3]))
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--exe", action="append", type=Path, required=True)
    parser.add_argument("--rom", action="append", required=True)
    parser.add_argument("--cpus", type=lambda text: [int(n) for n in text.split(",")], help="logical CPUs, such as 12,13")
    parser.add_argument("--steal", type=float, default=0.0, help="percent of each of --cpus to take away")
    parser.add_argument("--seconds", type=float, default=25)
    parser.add_argument("--runs", type=int, default=1)
    parser.add_argument("--json", type=Path)
    args = parser.parse_args()
    if args.steal and (not args.cpus or not 0 < args.steal < 100):
        parser.error("--steal needs --cpus, and is between 0 and 100")
    if args.cpus:
        psutil.Process().cpu_affinity(args.cpus)  # the windows inherit it
    report = {"cpus": args.cpus, "steal": args.steal, "seconds": args.seconds, "runs": []}
    for rom in args.rom:
        for number in range(args.runs):
            for exe in args.exe if number % 2 == 0 else args.exe[::-1]:
                result = play(exe.resolve(), rom, args)
                report["runs"].append({"exe": str(exe), "sha256": hashlib.sha256(exe.read_bytes()).hexdigest(),
                                       "rom": Path(rom).name, **result})
                print(f"{Path(rom).stem[:28]:28s} {exe.parent.name:12s} " + ", ".join(
                    f"{k} {v}" for k, v in result.items() if not isinstance(v, dict)), flush=True)
    if args.runs > 1:
        for rom in args.rom:
            for exe in args.exe:
                runs = [r for r in report["runs"] if r["exe"] == str(exe) and r["rom"] == Path(rom).name]
                print(f"median {Path(rom).stem[:21]:21s} {exe.parent.name:12s} " + ", ".join(
                    f"{k} {statistics.median(r[k] for r in runs):.1f}" for k in (*KEYS, "cpu_percent")))
    if args.json:
        args.json.write_text(json.dumps(report, indent=1))
    return 0


if __name__ == "__main__":
    sys.exit(main())
