"""The CPU's real clock and what else the PC is doing, once a second, for tests that compare builds.

    python tools/cpu-sampler.py [--seconds 5]      prints a few samples, to see what this PC can tell

The clock is Windows' own counter: "% Processor Performance" (cycles really run, from the CPU's counters, while a
CPU was not idle) times the nominal "Processor Frequency". `performance_mhz` is that for the performance cores,
which emuGBDS prefers, each weighted by how busy it was. Limits: it is an average over the sample for everything
that ran on those cores, not the emulator alone. Efficiency cores are left out, because Windows states their share
of a nominal clock that is not theirs (4.5 GHz on one that ends at 3.4). Nothing here says what the graphics
card's clock was. `limit_percent` below 100 means that Windows itself was holding the CPU back; the CPU's own
power limit shows only as a lower clock.
"""
import argparse
import ctypes
import json
import statistics
import sys
import threading
import time
from ctypes import wintypes

import psutil

COUNTERS = {"performance": "% Processor Performance", "nominal": "Processor Frequency", "busy": "% Processor Time",
            "limit": "% Performance Limit"}


class _Item(ctypes.Structure):
    _fields_ = [("name", wintypes.LPWSTR), ("status", wintypes.DWORD), ("value", ctypes.c_double)]


class _Battery(ctypes.Structure):  # SYSTEM_BATTERY_STATE
    _fields_ = [("flags", ctypes.c_ubyte * 4), ("spare", ctypes.c_ubyte * 4), ("max", wintypes.DWORD), ("remaining", wintypes.DWORD),
                ("rate", ctypes.c_long), ("time", wintypes.DWORD), ("alert1", wintypes.DWORD), ("alert2", wintypes.DWORD)]


def performance_cores() -> set[str]:
    """Counter names ("group,number") of the CPUs in the highest efficiency class; all of them where they are alike."""
    kernel = ctypes.WinDLL("kernel32")
    kernel.GetCurrentProcess.restype = ctypes.c_void_p
    process = ctypes.c_void_p(kernel.GetCurrentProcess())
    size = wintypes.ULONG()
    kernel.GetSystemCpuSetInformation(None, 0, ctypes.byref(size), process, 0)
    buffer = (ctypes.c_ubyte * size.value)()
    if not kernel.GetSystemCpuSetInformation(buffer, size, ctypes.byref(size), process, 0):
        return set()
    data, at, cpus = bytes(buffer), 0, {}
    while at < len(data):  # SYSTEM_CPU_SET_INFORMATION: size, type, id, group, number, core, cache, node, class
        cpus[f"{int.from_bytes(data[at + 12:at + 14], 'little')},{data[at + 14]}"] = data[at + 18]
        at += int.from_bytes(data[at:at + 4], "little")
    return {name for name, kind in cpus.items() if kind == max(cpus.values())}


class _Counters:
    def __init__(self):
        self.pdh = ctypes.WinDLL("pdh")
        self.query = ctypes.c_void_p()
        self._check(self.pdh.PdhOpenQueryW(None, None, ctypes.byref(self.query)))
        self.handles = {}
        try:
            for key, name in COUNTERS.items():
                handle = ctypes.c_void_p()
                self._check(self.pdh.PdhAddEnglishCounterW(self.query, f"\\Processor Information(*)\\{name}", None, ctypes.byref(handle)))
                self.handles[key] = handle
            self._check(self.pdh.PdhCollectQueryData(self.query))  # rates need a first one to start from
        except OSError:
            self.close()
            raise

    @staticmethod
    def _check(status: int) -> None:
        if status:
            raise OSError(f"PDH error {status & 0xFFFFFFFF:08X}")

    def read(self) -> dict[str, dict[str, float]]:
        self._check(self.pdh.PdhCollectQueryData(self.query))
        result = {}
        for key, handle in self.handles.items():
            size, count = wintypes.DWORD(), wintypes.DWORD()
            kind = 0x200 | 0x8000  # as a double, above 100% too
            self.pdh.PdhGetFormattedCounterArrayW(handle, kind, ctypes.byref(size), ctypes.byref(count), None)
            buffer = ctypes.create_string_buffer(max(1, size.value))
            self._check(self.pdh.PdhGetFormattedCounterArrayW(handle, kind, ctypes.byref(size), ctypes.byref(count), buffer))
            items = ctypes.cast(buffer, ctypes.POINTER(_Item))
            result[key] = {items[i].name: items[i].value for i in range(count.value) if items[i].status in (0, 1)}
        return result

    def close(self) -> None:
        self.pdh.PdhCloseQuery(self.query)


def clock_mhz(values: dict[str, dict[str, float]], cpus: set[str]) -> float | None:
    """The clock of `cpus`, each weighted by how busy it was."""
    cpus = [c for c in cpus if all(c in values[k] for k in ("performance", "nominal", "busy")) and values["performance"][c] > 0]
    busy = sum(values["busy"][c] for c in cpus)
    if busy <= 0:
        return None
    return round(sum(values["nominal"][c] * values["performance"][c] / 100 * values["busy"][c] for c in cpus) / busy)


class Sampler:
    """`with Sampler(process) as s:` then `s.report()`. `clock` in a sample is time.perf_counter(): on Windows the
    clock of the emulator's --frame-stats too."""

    def __init__(self, window: psutil.Process | None = None, every: float = 1.0):
        self.window, self.every = window, every
        self.samples: list[dict] = []
        self.problem = None
        self.counters = None
        self.cpu_seconds = 0.0
        self.ready = threading.Event()
        self.stop = threading.Event()
        self.thread = threading.Thread(target=self._run, daemon=True)

    def __enter__(self):
        self.thread.start()
        self.ready.wait()  # opening the counters takes seconds the first time, and must not be part of the test
        return self

    def __exit__(self, *_):
        self.stop.set()
        self.thread.join()

    def _run(self) -> None:
        cpus = set()
        try:
            cpus = performance_cores()
            self.counters = _Counters()
        except (OSError, AttributeError) as error:
            self.problem = str(error)
        self.ready.set()
        begin = time.thread_time()
        system, own, before = psutil.cpu_times(), self._own(), time.perf_counter()
        while not self.stop.wait(self.every):
            now = time.perf_counter()
            sample = {"clock": round(now, 3), "seconds": round(now - before, 3), "performance_mhz": None}
            if self.counters:
                try:
                    values = self.counters.read()
                    everyone = {c for c in values["busy"] if not c.endswith("_Total")}
                    sample |= {"performance_mhz": clock_mhz(values, cpus or everyone),
                               "limit_percent": round(min((v for c, v in values["limit"].items() if c in everyone), default=0))}
                except OSError as error:  # one bad reading; the next may work
                    self.problem = str(error)
            if sample["performance_mhz"] is None and self.problem:
                frequency = psutil.cpu_freq()
                sample["nominal_mhz"] = round(frequency.current) if frequency else None
            new_system, new_own = psutil.cpu_times(), self._own()
            total = sum(new_system[:3]) - sum(system[:3])  # user, system (with interrupts), idle
            busy = total - (new_system.idle - system.idle)
            sample["system_percent"] = round(100 * busy / total, 1) if total > 0 else None
            if own is not None and new_own is not None and total > 0:
                sample["others_percent"] = round(max(0.0, 100 * (busy - (new_own - own)) / total), 1)
                sample["window_percent_of_one"] = round(100 * (new_own - own) / (now - before), 1)
            sample |= self._battery()
            self.samples.append(sample)
            system, own, before = new_system, new_own, now
        if self.counters:
            self.counters.close()
        self.cpu_seconds = time.thread_time() - begin

    def _own(self) -> float | None:
        try:
            return sum(self.window.cpu_times()[:2]) if self.window else None
        except psutil.Error:
            return None

    @staticmethod
    def _battery() -> dict:
        state = _Battery()
        if ctypes.WinDLL("powrprof").CallNtPowerInformation(5, None, 0, ctypes.byref(state), ctypes.sizeof(state)):
            return {}
        present = state.flags[1] and state.max not in (0, 0xFFFFFFFF)
        rate = state.rate if present and state.rate not in (0, -0x80000000) else None  # some batteries do not say
        return {"plugged": bool(state.flags[0]), **({"battery_mw": rate} if rate is not None else {})}

    def report(self) -> dict:
        measured = any(s["performance_mhz"] is not None for s in self.samples)
        span = sum(s["seconds"] for s in self.samples)
        return {"frequency_source": "PDH: % Processor Performance x Processor Frequency, weighted by % Processor Time" if measured
                else f"not measured ({self.problem or 'no samples'}); nominal_mhz is what Windows states, not the real clock",
                **({"problem": self.problem} if measured and self.problem else {}),
                "sampler_percent_of_one": round(100 * self.cpu_seconds / span, 2) if span else None, "samples": self.samples}


def median(samples: list[dict], key: str) -> float | None:
    values = [s[key] for s in samples if s.get(key) is not None]
    return statistics.median(values) if values else None


def per_second(seconds: list[dict], samples: list[dict]) -> list[dict]:
    """The emulator's own seconds, each with the sample that overlaps it most (or none)."""
    result = []
    for second in seconds:
        def overlap(sample):
            return min(second["end"], sample["clock"]) - max(second["begin"], sample["clock"] - sample["seconds"])
        best = max(samples, key=overlap, default=None)
        if best is not None and overlap(best) >= 0.4 * (second["end"] - second["begin"]):
            result.append({**second, **{k: v for k, v in best.items() if k not in ("clock", "seconds")}})
    return result


def busiest(seconds_before: dict | None = None) -> dict:
    """CPU seconds of every process so far; or, given such a reading, the five that used the most since then."""
    now = {}
    size = 1 << 20
    while True:  # one call for all of them: psutil takes most of a second of CPU time, which a test on battery would feel
        buffer, needed = ctypes.create_string_buffer(size), wintypes.ULONG()
        status = ctypes.WinDLL("ntdll").NtQuerySystemInformation(5, buffer, size, ctypes.byref(needed))
        if status & 0xFFFFFFFF != 0xC0000004:  # too small
            break
        size *= 2
    if status:
        return {}
    at, base = 0, ctypes.addressof(buffer)
    while True:  # SYSTEM_PROCESS_INFORMATION on 64-bit Windows
        step = ctypes.c_ulong.from_buffer(buffer, at).value
        user, kernel = ctypes.c_int64.from_buffer(buffer, at + 40).value, ctypes.c_int64.from_buffer(buffer, at + 48).value
        length, text = ctypes.c_ushort.from_buffer(buffer, at + 56).value, ctypes.c_uint64.from_buffer(buffer, at + 64).value
        pid = ctypes.c_uint64.from_buffer(buffer, at + 80).value
        if pid != 0:  # the idle time
            inside = base <= text <= base + size - length
            now[pid, ctypes.wstring_at(text, length // 2) if inside and length else "System"] = (user + kernel) / 1e7
        if step == 0:
            break
        at += step
    if seconds_before is None:
        return now
    used = {f"{name} ({pid})": round(cpu - seconds_before.get((pid, name), 0.0), 1) for (pid, name), cpu in now.items()}
    return dict(sorted(used.items(), key=lambda item: -item[1])[:5])


def self_check() -> None:
    values = {"performance": {"0,0": 200.0, "0,1": 100.0}, "nominal": {"0,0": 2000.0, "0,1": 2000.0}, "busy": {"0,0": 75.0, "0,1": 25.0}}
    assert clock_mhz(values, {"0,0", "0,1"}) == 3500 and clock_mhz(values, {"0,1"}) == 2000 and clock_mhz(values, set()) is None
    samples = [{"clock": 11.0, "seconds": 1.0, "performance_mhz": 1}, {"clock": 12.0, "seconds": 1.0, "performance_mhz": 2}]
    joined = per_second([{"begin": 10.8, "end": 11.8}, {"begin": 11.9, "end": 12.9}], samples)
    assert [s["performance_mhz"] for s in joined] == [2] and "clock" not in joined[0]


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--seconds", type=float, default=5)
    seconds = parser.parse_args().seconds
    self_check()
    before = busiest()
    with Sampler() as sampler:
        time.sleep(seconds + 0.5)
    print(json.dumps({**sampler.report(), "busiest_cpu_seconds": busiest(before)}, indent=1))
    sys.exit(0 if median(sampler.samples, "performance_mhz") else 1)
