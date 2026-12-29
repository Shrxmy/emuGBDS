"""Leave real windows running for a long time and watch what grows: memory, handles, threads, CPU, wakeups.

    python tools/endurance-test.py --exe <emugbds.exe> [--minutes 45] [--state idle --state roms/Pokemon_Emerald.gba]

Not part of ctest's normal run (see EMUGBDS_LONG_TESTS). Needs `pip install psutil`. One window per --state
("idle" is the start page), all at the same time, on temporary copies of the exe, ROMs, saves and bios/.
Growth is judged from the end of the warm-up on; exits with 1 when a limit is passed or a window dies.
Builds with --frame-stats must write a report for every window. Use --strict-pacing on a quiet PC
to also fail on audio underruns or picture gaps over 50 ms.
"""
import argparse
import csv
import ctypes
from ctypes import wintypes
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
    (folder / "emugbds.ini").write_text("volume=0\n")  # silent output, with the audio queue still active
    command = [str(folder / exe.name)]
    if state != "idle":
        rom = Path(state).resolve()
        shutil.copy2(rom, folder / rom.name)
        for suffix in (".sav", ".rtc"):
            sidecar = rom.with_suffix(suffix)
            if sidecar.is_file():
                shutil.copy2(sidecar, folder)
        command.append(str(folder / rom.name))
    if frame_stats:
        command += ["--frame-stats", str(folder / "frames.json")]
    return psutil.Popen(command, cwd=folder, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                        creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))


def game_window(pid):
    """Windows may also create visible input indicator windows in the same process."""
    user = ctypes.WinDLL("user32")
    found = None

    @ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    def visit(handle, _):
        nonlocal found
        owner = wintypes.DWORD()
        hwnd = wintypes.HWND(handle)
        user.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
        if owner.value == pid and user.IsWindowVisible(hwnd):
            name = ctypes.create_unicode_buffer(256)
            user.GetClassNameW(hwnd, name, len(name))
            if name.value == "SDL_app":
                found = hwnd
        return found is None

    user.EnumWindows(visit, 0)
    return found


def wait_for_windows(windows):
    """Exclude process startup from memory growth, even on a busy host."""
    deadline = time.monotonic() + 120
    for process in windows:
        while game_window(process.pid) is None:
            if process.poll() is not None or time.monotonic() >= deadline:
                raise RuntimeError(f"PID {process.pid} failed to open its window")
            time.sleep(0.1)


def request_close(process):
    hwnd = game_window(process.pid)
    if not hwnd or not ctypes.WinDLL("user32").PostMessageW(hwnd, 0x0010, 0, 0):  # WM_CLOSE
        subprocess.run(["taskkill", "/PID", str(process.pid)], capture_output=True, check=False)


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


def pacing_by_window(seconds: list[dict]) -> list[str]:
    """One line for each state the window was in: `window` frames came from its own thread, `game` adds those that
    ran without it while it was late. Older builds do not say which state it was."""
    lines = []
    for state in ("focused", "background", "minimized"):
        spans = [s for s in seconds if s.get("window") == state]
        length = sum(s["end"] - s["begin"] for s in spans)
        if length > 0:
            frames = sum(s["frames"] for s in spans)
            covered = sum(s["covered_frames"] for s in spans)
            lines.append(f"{state}: {length:.0f} s, window {frames / length:.2f} fps, game {(frames + covered) / length:.2f} fps, "
                         f"{covered} covered, longest {max(s['worst_ms'] for s in spans):.1f} ms")
    return lines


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
    parser.add_argument("--strict-pacing", action="store_true", help="fail on underruns or picture gaps over 50 ms")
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
    if args.strict_pacing and not frame_stats:
        parser.error("--strict-pacing needs a build with --frame-stats")
    if args.every <= 0 or args.minutes <= 0:
        parser.error("--every and --minutes must be positive")
    seconds = args.minutes * 60
    warm_up = min(WARM_UP, seconds / 4)
    failed = False
    with tempfile.TemporaryDirectory(prefix="emugbds-endurance-") as tmp:
        folders = [Path(tmp) / str(i) for i in range(len(states))]
        windows = []
        rows: list[list[dict]] = [[] for _ in states]
        others = []
        try:
            for state, folder in zip(states, folders):
                windows.append(start(exe, state, folder, frame_stats))
            wait_for_windows(windows)
            for _ in range(args.busy):
                others.append(subprocess.Popen([sys.executable, "-c", BUSY]))
            begin = time.monotonic()
            deadline = begin + seconds
            tick = min(begin + args.every, deadline)
            while True:
                time.sleep(max(0.0, tick - time.monotonic()))
                for window, row in zip(windows, rows):
                    if window.is_running() and window.poll() is None:
                        row.append({"t": time.monotonic() - begin, **sample(window)})
                now = time.monotonic()
                if now >= deadline:
                    break
                tick += args.every
                if tick <= now:
                    tick = now + args.every
                tick = min(deadline, tick)
        finally:
            for other in others:
                other.kill()
                other.wait()
            for window in windows:
                if window.poll() is None:
                    request_close(window)
                else:
                    failed = True
                    print(f"PID {window.pid} exited before shutdown")
            for state, window in zip(states, windows):
                try:
                    code = window.wait(30)
                except psutil.TimeoutExpired:
                    print(f"{state}: timed out flushing results")
                    failed = True
                    window.kill()
                    window.wait()
                else:
                    if code != 0:
                        failed = True
                        print(f"{state}: exit code {code}")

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
            if frame_stats:
                try:
                    stats = json.loads((folder / "frames.json").read_text())
                    if state != "idle" and stats["frames"] <= 0:
                        raise ValueError("no frames recorded")
                    if args.strict_pacing and (stats["audio_underruns"] or stats["picture_gaps_over_50_ms"]):
                        print(f"{name}: pacing check failed")
                        failed = True
                except (OSError, ValueError, KeyError, TypeError) as error:
                    failed = True
                    print(f"{name}: missing or invalid frame report ({error})")
                    continue
                if args.csv:
                    shutil.copyfile(folder / "frames.json", Path(args.csv).with_suffix(f".{folder.name}.frames.json"))
                print("    " + ", ".join(f"{k} {v}" for k, v in stats.items() if not isinstance(v, (dict, list))))
                for line in pacing_by_window(stats.get("seconds", [])):
                    print("    " + line)
        if args.csv:
            with open(args.csv, "w", newline="") as output:
                writer = csv.writer(output)
                writer.writerow(["window", "t", "ws", "private", "handles", "threads", "cpu", "switches"])
                for state, row in zip(states, rows):
                    writer.writerows([Path(state).stem, *(round(v, 2) for v in r.values())] for r in row)
    return 1 if failed else 0


if __name__ == "__main__":
    from test_processes import contain_children
    contain_children()
    sys.exit(main())
