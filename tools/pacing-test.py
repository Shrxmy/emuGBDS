"""How evenly real windows play when the PC is slow: builds in turns, on CPUs that are made slower on purpose.

    python tools/pacing-test.py --exe <old.exe> --exe <new.exe> --rom roms/Pokemon_Black_Version.nds --cpus 12,13 --steal 60

--cpus keeps the game on those logical CPUs. --steal 60 takes 60% of each away in slices of a few milliseconds
(a program of this test that comes before everything ordinary), which is as near to a CPU with 40% of the clock
as a test can get without touching the power settings. Without either it measures the PC as it is, for example
on battery. --stall 250 holds each window for 250 ms every two seconds, inside its handling of events, by starting
and cancelling a move of the window with the keyboard (the pointer jumps for it).

Builds with the same work can differ only because the PC did: every run is reported with the CPU's real clock and
what else was running, second by second next to the emulator's own numbers (see cpu-sampler.py for what that can
tell). mcycles_per_frame is emulation time times that clock, which stays put when only the clock changes (not with
--steal or a crowded CPU: time that others took is in it). Needs `pip install psutil`. Everything runs on temporary copies, with the sound on at 1% volume.
"""
import argparse
import ctypes
import hashlib
import json
import subprocess
import sys
import tempfile
import time
from importlib import import_module
from pathlib import Path

import psutil

start = import_module("endurance-test").start
cpu_sampler = import_module("cpu-sampler")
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


def stall(pid: int, milliseconds: float, seconds: float) -> int:
    user32 = ctypes.WinDLL("user32")
    found = []

    @ctypes.WINFUNCTYPE(ctypes.c_bool, ctypes.c_void_p, ctypes.c_void_p)
    def look(window, _):
        owner = ctypes.c_ulong()
        user32.GetWindowThreadProcessId(ctypes.c_void_p(window), ctypes.byref(owner))
        if owner.value == pid and user32.IsWindowVisible(ctypes.c_void_p(window)):
            found.append(ctypes.c_void_p(window))
        return True

    user32.EnumWindows(look, None)
    if len(found) != 1:
        raise RuntimeError(f"expected one window, found {len(found)}")
    begin = time.monotonic()
    count = 0
    while time.monotonic() - begin < seconds - 2:
        pointer = (ctypes.c_long * 2)()
        user32.GetCursorPos(pointer)
        user32.PostMessageW(found[0], 0x0112, ctypes.c_void_p(0xF010), None)  # WM_SYSCOMMAND, SC_MOVE
        time.sleep(milliseconds / 1000)
        user32.PostMessageW(found[0], 0x001F, None, None)  # WM_CANCELMODE
        user32.SetCursorPos(*pointer)
        count += 1
        time.sleep(2)
    time.sleep(max(0.0, seconds - (time.monotonic() - begin)))
    return count


def digest(exe: Path) -> str:
    return hashlib.sha256(exe.read_bytes()).hexdigest()


def play(exe: Path, rom: str, args) -> dict:
    with tempfile.TemporaryDirectory(prefix="emugbds-pacing-") as tmp:
        folder = Path(tmp) / "app"
        thieves = [subprocess.Popen([sys.executable, __file__, "--thief", str(cpu), str(args.steal)])
                   for cpu in (args.cpus if args.steal else [])]
        plugged = getattr(psutil.sensors_battery(), "power_plugged", None)
        window = start(exe, rom, folder, True)
        try:
            others = cpu_sampler.busiest()
            time.sleep(3)
            before = window.cpu_times()
            begin = time.monotonic()
            with cpu_sampler.Sampler(window) as sampler:
                stalls = stall(window.pid, args.stall, args.seconds) if args.stall else time.sleep(args.seconds)
            if window.poll() is not None or getattr(psutil.sensors_battery(), "power_plugged", None) != plugged:
                raise RuntimeError("the window closed, or the power changed")
            after = window.cpu_times()
            cpu = 100 * (after.user + after.system - before.user - before.system) / (time.monotonic() - begin)
            others = cpu_sampler.busiest(others)
        finally:
            for thief in thieves:  # first, so that closing is quick
                thief.kill()
                thief.wait()
            if window.poll() is None:  # as the player would close it
                subprocess.run(["taskkill", "/PID", str(window.pid)], capture_output=True, check=False)
            window.wait(20)
        frames = json.loads((folder / "frames.json").read_text())
        host = sampler.report()
        mhz = cpu_sampler.median(host["samples"], "performance_mhz")
        # Builds before 0.5.1 do not say when their frames were: only whole runs can be compared with those.
        host["with_frames"] = cpu_sampler.per_second(frames.pop("seconds", []), host["samples"])
        host["busiest_cpu_seconds"] = others
        return {**frames, "cpu_percent": round(cpu, 1), "plugged": plugged, "performance_mhz": mhz,
                "others_percent": cpu_sampler.median(host["samples"], "others_percent"),
                "mcycles_per_frame": round(frames["average_ms"]["emulate"] * mhz / 1000, 2) if mhz else None, "host": host,
                **({"stalls": stalls} if args.stall else {})}


def main() -> int:
    if sys.argv[1:2] == ["--thief"]:
        steal(int(sys.argv[2]), float(sys.argv[3]))
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--exe", action="append", type=Path, required=True)
    parser.add_argument("--rom", action="append", required=True)
    parser.add_argument("--cpus", type=lambda text: [int(n) for n in text.split(",")], help="logical CPUs, such as 12,13")
    parser.add_argument("--steal", type=float, default=0.0, help="percent of each of --cpus to take away")
    parser.add_argument("--stall", type=float, default=0.0, help="milliseconds to hold the window every two seconds")
    parser.add_argument("--seconds", type=float, default=25)
    parser.add_argument("--runs", type=int, default=1)
    parser.add_argument("--json", type=Path)
    args = parser.parse_args()
    if args.steal and (not args.cpus or not 0 < args.steal < 100):
        parser.error("--steal needs --cpus, and is between 0 and 100")
    if args.cpus:
        psutil.Process().cpu_affinity(args.cpus)  # the windows inherit it
    report = {"cpus": args.cpus, "steal": args.steal, "stall": args.stall, "seconds": args.seconds, "runs": []}
    for rom in args.rom:
        for number in range(args.runs):
            for exe in args.exe if number % 2 == 0 else args.exe[::-1]:
                result = play(exe.resolve(), rom, args)
                report["runs"].append({"exe": str(exe), "sha256": digest(exe),
                                       "rom": Path(rom).name, **result})
                print(f"{Path(rom).stem[:28]:28s} {digest(exe)[:12]} " + ", ".join(
                    f"{k} {v}" for k, v in result.items() if not isinstance(v, (dict, list))), flush=True)
    if args.runs > 1:
        for rom in args.rom:
            for exe in args.exe:
                runs = [r for r in report["runs"] if r["exe"] == str(exe) and r["rom"] == Path(rom).name]
                print(f"median {Path(rom).stem[:21]:21s} {digest(exe)[:12]} " + ", ".join(
                    f"{k} {cpu_sampler.median(runs, k) or 0:.1f}" for k in (*KEYS, "cpu_percent", "performance_mhz", "mcycles_per_frame")))
    if args.json:
        args.json.write_text(json.dumps(report, indent=1))
    return 0


if __name__ == "__main__":
    sys.exit(main())
