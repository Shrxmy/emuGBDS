"""Leave real windows running for a long time and watch what grows: memory, handles, threads, CPU, wakeups.

    python tools/endurance-test.py --exe <emugbds.exe> [--minutes 45] [--state idle --state roms/Pokemon_Emerald.gba]

Not part of ctest's normal run (see EMUGBDS_LONG_TESTS). Needs `pip install psutil`. One window per --state
("idle" is the start page), all at the same time, on temporary copies of the exe, ROMs, saves and bios/.
Growth is judged from the end of the warm-up on; exits with 1 when a limit is passed or a window dies.
A build with --frame-stats also reports frame pacing; other work on the PC spoils that part, not the growth.
"""
import argparse
import csv
import json
import shutil
import statistics
import subprocess
import sys
import tempfile
import time
from pathlib import Path

import psutil

REPO = Path(__file__).resolve().parent.parent
WARM_UP = 5 * 60  # seconds: caches fill and the first saves are written
MIB = 1024 * 1024
BUSY = """import time
while True:
    until = time.perf_counter() + 0.03
    while time.perf_counter() < until: pass
    time.sleep(0.03)"""


def start(exe: Path, state: str, folder: Path, frame_stats: bool):
    folder.mkdir()
    shutil.copy2(exe, folder / exe.name)
    for library in exe.parent.glob("*.dll"):
        shutil.copy2(library, folder / library.name)
    if (REPO / "bios").is_dir():
        shutil.copytree(REPO / "bios", folder / "bios")
    (folder / "emugbds.ini").write_text("volume=1\n")  # hardly audible; the sound device works as usual
    command = [str(folder / exe.name)]
    if state != "idle":
        rom = Path(state).resolve()
        shutil.copy2(rom, folder / rom.name)
        if rom.with_suffix(".sav").is_file():
            shutil.copy2(rom.with_suffix(".sav"), folder / (rom.stem + ".sav"))
        command.append(str(folder / rom.name))
    if frame_stats:
        command += ["--frame-stats", str(folder / "frames.json")]
    return psutil.Popen(command, cwd=folder, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                        creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))


def sample(process) -> dict:
    with process.oneshot():
        memory = process.memory_info()
        cpu = process.cpu_times()
        return {"ws": memory.rss / MIB, "private": memory.private / MIB, "handles": process.num_handles(),
                "threads": process.num_threads(), "cpu": cpu.user + cpu.system,
                "switches": process.num_ctx_switches().voluntary}


def per_hour(rows: list[dict], key: str) -> float:
    """Least-squares slope, so one odd sample at either end does not decide."""
    if len(rows) < 3:
        return 0.0
    return statistics.linear_regression([r["t"] for r in rows], [r[key] for r in rows]).slope * 3600


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--exe", default="build/Release/emugbds.exe")
    parser.add_argument("--minutes", type=float, default=45)
    parser.add_argument("--cores", type=int, help="Limit the test and its windows to this many logical CPUs")
    parser.add_argument("--busy", type=int, default=0, metavar="N",
                        help="N other programs computing on the same CPUs, half of the time each: a PC that is short of time")
    parser.add_argument("--state", action="append", help='"idle" or a ROM; repeat for more windows (default: idle and every kind in roms/)')
    parser.add_argument("--every", type=float, default=15, help="seconds between samples")
    parser.add_argument("--max-growth", type=float, default=8.0, help="allowed private memory growth, MiB per hour")
    parser.add_argument("--csv", help="write every sample here")
    args = parser.parse_args()
    if args.cores is not None:
        process = psutil.Process()
        available = process.cpu_affinity()
        if not 1 <= args.cores <= len(available):
            parser.error(f"--cores must be between 1 and {len(available)}")
        process.cpu_affinity(available[:args.cores])

    exe = Path(args.exe).resolve()
    states = args.state
    if not states:
        states = ["idle"]
        for kind in ("*.gba", "*.nds"):
            states += [str(p) for p in sorted((REPO / "roms").glob(kind))[-1:]]
    frame_stats = b"--frame-stats" in exe.read_bytes()
    seconds = args.minutes * 60
    warm_up = min(WARM_UP, seconds / 4)
    failed = False
    with tempfile.TemporaryDirectory(prefix="emugbds-endurance-") as tmp:
        folders = [Path(tmp) / str(i) for i in range(len(states))]
        windows = [start(exe, s, f, frame_stats) for s, f in zip(states, folders)]
        rows: list[list[dict]] = [[] for _ in windows]
        others = [subprocess.Popen([sys.executable, "-c", BUSY]) for _ in range(args.busy)]
        try:
            begin = time.monotonic()
            while time.monotonic() - begin < seconds:
                time.sleep(min(args.every, max(0.0, seconds - (time.monotonic() - begin))))
                for window, row in zip(windows, rows):
                    if window.is_running() and window.poll() is None:
                        row.append({"t": time.monotonic() - begin, **sample(window)})
        finally:
            for other in others:
                other.kill()
                other.wait()
            for window in windows:
                if window.poll() is None:  # as the player would close it
                    subprocess.run(["taskkill", "/PID", str(window.pid)], capture_output=True, check=False)
            for window in windows:
                try:
                    window.wait(15)
                except psutil.TimeoutExpired:
                    window.kill()
                    window.wait()

        print(f"{'window':26s} {'min':>5s} {'private MiB':>17s} {'MiB/h':>7s} {'handles':>12s} {'threads':>9s} {'CPU %':>6s} {'wakeups/s':>9s}")
        for state, row, folder in zip(states, rows, folders):
            name = Path(state).stem[:26]
            late = [r for r in row if r["t"] >= warm_up]
            if len(late) < 2 or late[-1]["t"] < seconds - 3 * args.every - 5:
                print(f"{name:26s} the window closed early")
                failed = True
                continue
            first, last = late[0], late[-1]
            span = last["t"] - first["t"]
            growth = per_hour(late, "private")
            # Short runs turn noise into a large slope, so what was really added must be large as well.
            bad = growth > args.max_growth and last["private"] - first["private"] > 2.0 or last["handles"] > first["handles"] + 30
            failed |= bad
            print(f"{name:26s} {last['t'] / 60:5.1f} {first['private']:7.1f} -> {last['private']:6.1f} {growth:7.2f} "
                  f"{first['handles']:5d} -> {last['handles']:3d} {first['threads']:3d} -> {last['threads']:2d} "
                  f"{100 * (last['cpu'] - first['cpu']) / span:6.2f} {(last['switches'] - first['switches']) / span:9.1f}"
                  + ("  GROWS" if bad else ""))
            if (folder / "frames.json").is_file():
                stats = json.loads((folder / "frames.json").read_text())
                print("    " + ", ".join(f"{k} {v}" for k, v in stats.items()))
        if args.csv:
            with open(args.csv, "w", newline="") as output:
                writer = csv.writer(output)
                writer.writerow(["window", "t", "ws", "private", "handles", "threads", "cpu", "switches"])
                for state, row in zip(states, rows):
                    writer.writerows([Path(state).stem, *(round(v, 2) for v in r.values())] for r in row)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
