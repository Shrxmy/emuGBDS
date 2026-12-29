"""CPU time and memory of the real window in each state: idle start page, playing, paused, minimized.

    python tools/resource-test.py <emugbds.exe> [<another.exe> ...] [--rom roms/Pokemon_Emerald.gba] [--seconds 5]

CPU is in percent of one logical CPU. Memory is in MiB: working set, private bytes, and the peak working set.
Opens windows on this desktop. Runs on temporary copies of the exe, ROM, save and bios/; yours are only read.
"""
import argparse
import ctypes
import shutil
import subprocess
import sys
import tempfile
import time
from ctypes import wintypes
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
user32 = ctypes.WinDLL("user32")
kernel32 = ctypes.WinDLL("kernel32")
kernel32.GetCurrentThread.restype = ctypes.c_void_p
psapi = ctypes.WinDLL("psapi")
for name in ("PostMessageW", "ShowWindow"):
    getattr(user32, name).argtypes = [wintypes.HWND] + ([wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
                                                        if name == "PostMessageW" else [ctypes.c_int])
WM_CLOSE, WM_KEYDOWN, WM_KEYUP = 0x10, 0x100, 0x101
SW_MINIMIZE = 6


class MemoryCounters(ctypes.Structure):
    _fields_ = [("cb", wintypes.DWORD), ("faults", wintypes.DWORD)] + [
        (n, ctypes.c_size_t) for n in ("peak_ws", "ws", "peak_paged", "paged", "peak_nonpaged", "nonpaged",
                                       "pagefile", "peak_pagefile", "private")]


def cycles_per_second() -> float:
    """What a busy thread is charged per second (the rate of the time stamp counter)."""
    before, after = ctypes.c_ulonglong(), ctypes.c_ulonglong()
    thread = wintypes.HANDLE(kernel32.GetCurrentThread())
    rates = []
    for _ in range(5):
        kernel32.QueryThreadCycleTime(thread, ctypes.byref(before))
        start = time.perf_counter()
        while time.perf_counter() - start < 0.05:
            pass
        kernel32.QueryThreadCycleTime(thread, ctypes.byref(after))
        rates.append((after.value - before.value) / (time.perf_counter() - start))
    return max(rates)  # the least interrupted one


CYCLES_PER_SECOND = 0.0


class App:
    def __init__(self, exe: Path, args: list[str]):
        self.process = subprocess.Popen([str(exe), *args], cwd=exe.parent, stdout=subprocess.DEVNULL,
                                        stderr=subprocess.DEVNULL, creationflags=subprocess.CREATE_NO_WINDOW)
        self.handle = wintypes.HANDLE(int(self.process._handle))
        self.window = None
        deadline = time.monotonic() + 20
        while self.window is None and time.monotonic() < deadline:
            time.sleep(0.1)
            self.window = self.find_window()
        if self.window is None:
            self.process.kill()
            raise RuntimeError(f"{exe}: no window")

    def find_window(self):
        found = []

        @ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
        def visit(window, _):
            pid = wintypes.DWORD()
            user32.GetWindowThreadProcessId(wintypes.HWND(window), ctypes.byref(pid))
            title = ctypes.create_unicode_buffer(256)
            user32.GetWindowTextW(wintypes.HWND(window), title, 256)
            if pid.value == self.process.pid and title.value.startswith("emuGBDS") and user32.IsWindowVisible(wintypes.HWND(window)):
                found.append(window)
            return True

        user32.EnumWindows(visit, 0)
        return found[0] if found else None

    def key(self, virtual_key: int, scancode: int) -> None:
        user32.PostMessageW(self.window, WM_KEYDOWN, virtual_key, 1 | scancode << 16)
        time.sleep(0.1)
        user32.PostMessageW(self.window, WM_KEYUP, virtual_key, 0xC0000001 | scancode << 16)

    def cpu_cycles(self) -> int:
        # Not GetProcessTimes: it samples on the timer tick, which a program that sleeps by that timer dodges.
        cycles = ctypes.c_ulonglong()
        kernel32.QueryProcessCycleTime(self.handle, ctypes.byref(cycles))
        return cycles.value

    def memory(self) -> MemoryCounters:
        counters = MemoryCounters(cb=ctypes.sizeof(MemoryCounters))
        psapi.GetProcessMemoryInfo(self.handle, ctypes.byref(counters), counters.cb)
        return counters

    def measure(self, seconds: float) -> str:
        time.sleep(2.0)  # let the last change settle
        cycles, start = self.cpu_cycles(), time.perf_counter()
        time.sleep(seconds)
        percent = (self.cpu_cycles() - cycles) / (time.perf_counter() - start) / CYCLES_PER_SECOND * 100.0
        memory = self.memory()
        mib = 1024.0 * 1024.0
        return f"{percent:7.2f} {memory.ws / mib:8.1f} {memory.private / mib:8.1f} {memory.peak_ws / mib:8.1f}"

    def close(self) -> None:
        user32.PostMessageW(self.window, WM_CLOSE, 0, 0)
        try:
            self.process.wait(10)
        except subprocess.TimeoutExpired:
            self.process.kill()
            raise RuntimeError("the window did not close")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("exe", nargs="+", type=Path)
    parser.add_argument("--rom", action="append", type=Path, help="may be repeated (default: Pokemon_Emerald.gba)")
    parser.add_argument("--seconds", type=float, default=5.0, help="how long each state is measured")
    parser.add_argument("--growth", type=float, default=0.0, metavar="MINUTES",
                        help="instead, play this long and print the memory every 30 seconds")
    args = parser.parse_args()
    global CYCLES_PER_SECOND
    CYCLES_PER_SECOND = cycles_per_second()
    roms = args.rom or [REPO / "roms" / "Pokemon_Emerald.gba"]

    print(f"{'build':28s} {'state':34s} {'CPU %':>7s} {'WS':>8s} {'private':>8s} {'peak WS':>8s}")
    for exe in args.exe:
        exe = exe.resolve()
        label = str(exe.parent.relative_to(REPO)) if exe.is_relative_to(REPO) else exe.parent.name
        with tempfile.TemporaryDirectory(prefix="emugbds-res-") as name:
            home = Path(name)
            shutil.copy2(exe, home / "emugbds.exe")
            shutil.copy2(REPO / "sdl" / "SDL2.dll", home)
            shutil.copytree(REPO / "bios", home / "bios")
            (home / "emugbds.ini").write_text("volume=0\n")  # silent output

            def show(state: str, result: str) -> None:
                print(f"{label[:28]:28s} {state[:34]:34s} {result}", flush=True)

            if not args.growth:
                app = App(home / "emugbds.exe", [])
                show("start page", app.measure(args.seconds))
                user32.ShowWindow(app.window, SW_MINIMIZE)
                show("start page, minimized", app.measure(args.seconds))
                app.close()
            for rom in roms:
                shutil.copy2(rom, home)
                if rom.with_suffix(".sav").is_file():
                    shutil.copy2(rom.with_suffix(".sav"), home)
                app = App(home / "emugbds.exe", [rom.name])
                game = rom.stem[:18]
                if args.growth:
                    end = time.monotonic() + args.growth * 60
                    while time.monotonic() < end:
                        show(game, app.measure(28.0))
                else:
                    show(f"{game} playing", app.measure(args.seconds))
                    app.key(0x50, 0x19)  # P
                    show(f"{game} paused", app.measure(args.seconds))
                    # Last, because Windows empties a minimized program's working set.
                    user32.ShowWindow(app.window, SW_MINIMIZE)
                    show(f"{game} paused, minimized", app.measure(args.seconds))
                    app.key(0x50, 0x19)
                    show(f"{game} playing, minimized", app.measure(args.seconds))
                app.close()
                (home / rom.name).unlink()
    return 0


if __name__ == "__main__":
    from test_processes import contain_children
    contain_children()
    sys.exit(main())
