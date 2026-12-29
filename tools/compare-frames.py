"""Compare the pictures of two builds, frame by frame, on every ROM in roms/ and tests/roms/.

    python tools/compare-frames.py --ref <old emugbds.exe> --exe <new emugbds.exe> [--no-bios] [--states <folder>]

Runs on temporary copies (one per ROM, hard-linked into each run's folder); your ROMs and saves are only read.
Pictures are kept under --out in a folder per build (named by the exe's hash), so an unchanged build is not run again.
With --states both builds go on from the save states in a folder that play-test.py --keep made.
"""
import argparse
import hashlib
import importlib.util
import json
import os
import shutil
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
_spec = importlib.util.spec_from_file_location("accuracy_test", REPO / "tools" / "accuracy-test.py")
_accuracy = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(_accuracy)


def capture(exe: Path, rom: Path, save: Path, frame: int, bios: Path | None, work: Path, out: Path,
            state: Path | None = None, state_frame: int = 0) -> bytes:
    """The RGB pixels `exe` shows at `frame`, or that many frames after `state`, reusing `out` when it is there already."""
    if out.is_file():
        return _accuracy.extract_ppm_pixel_data(out)
    work.mkdir(parents=True)
    (work / "build").mkdir()
    if bios is not None:
        shutil.copytree(bios, work / "bios")
    os.link(rom, work / rom.name)
    if save.is_file():
        shutil.copy2(save, work / save.name)
    env = os.environ.copy()
    ds = rom.suffix.lower() == ".nds"
    env["EMUGBDS_DUMP_DS_FRAME" if ds else "EMUGBDS_DUMP_FRAME"] = str(state_frame + frame)
    start = ["--load-state", str(state)] if state is not None else []
    subprocess.run([str(exe), rom.name, "--frames", str(frame + 1), *start], cwd=work, env=env, check=True,
                   stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, timeout=300)
    dump = work / "build" / ("debug-ds-frame.ppm" if ds else "debug-frame.ppm")
    pixels = _accuracy.extract_ppm_pixel_data(dump)
    shutil.copy2(dump, out)
    return pixels


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--ref", required=True, help="the build to compare with")
    parser.add_argument("--exe", default="build/Release/emugbds.exe")
    parser.add_argument("--frames", help="comma-separated frame numbers (default: 300,900,1800,2700; after a state: 1,60,300)")
    parser.add_argument("--states", type=Path, help="start from the save states in this folder instead of from power-on")
    parser.add_argument("--out", default="build/compare", help="where the PPM pairs go")
    parser.add_argument("--no-bios", action="store_true", help="run without any BIOS or firmware file")
    parser.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 4) // 3), help="runs at a time")
    parser.add_argument("--only", default="", help="only ROMs whose name contains this")
    args = parser.parse_args()

    exes = {"ref": Path(args.ref).resolve(), "new": Path(args.exe).resolve()}
    roms = [p for folder in ("roms", "tests/roms") if (REPO / folder).is_dir()
            for p in sorted((REPO / folder).iterdir())
            if p.suffix.lower() in {".gba", ".nds"} and args.only.lower() in p.name.lower()]
    # What to run: a label for the pictures, the ROM, and the state with its frame number.
    runs = [(rom.name, rom, None, 0) for rom in roms]
    if args.states:
        by_hash = {hashlib.sha256(rom.read_bytes()).hexdigest(): rom for rom in roms}
        states = json.loads((args.states / "states.json").read_text(encoding="utf-8"))
        runs = [(f"{s['file'].replace('/', '-')}-{hashlib.sha256((args.states / s['file']).read_bytes()).hexdigest()[:8]}", by_hash[s["rom"]],
                 (args.states / s["file"]).resolve(), s["frame"]) for s in states if s["rom"] in by_hash]
    if not runs:
        print("error: no ROMs found", file=sys.stderr)
        return 2
    frames = [int(f) for f in (args.frames or ("1,60,300" if args.states else "300,900,1800,2700")).split(",")]
    bios = None if args.no_bios else REPO / "bios"
    out = {}
    for side, exe in exes.items():
        digest = hashlib.sha256(exe.read_bytes()).hexdigest()[:12]
        out[side] = Path(args.out).resolve() / (digest + ("-no-bios" if args.no_bios else ""))
        out[side].mkdir(parents=True, exist_ok=True)

    changed = failed = 0
    with tempfile.TemporaryDirectory(prefix="emugbds-cmp-") as tmp_name, ThreadPoolExecutor(args.jobs) as pool:
        tmp = Path(tmp_name)
        (tmp / "roms").mkdir()
        jobs = {}
        for number, (label, rom, state, state_frame) in enumerate(runs):
            copy = tmp / "roms" / rom.name
            if not copy.is_file():
                shutil.copy2(rom, copy)
            for frame in frames:
                for side, exe in exes.items():
                    jobs[label, frame, side] = pool.submit(
                        capture, exe, copy, rom.with_suffix(".sav"), frame, bios,
                        tmp / side / f"{number}-{frame}", out[side] / f"{label}-{frame}.ppm", state, state_frame)
        for label, *_ in runs:
            for frame in frames:
                try:
                    ref, new = (jobs[label, frame, side].result() for side in ("ref", "new"))
                except Exception as error:  # noqa: BLE001 - a crash or timeout is a result here
                    failed += 1
                    print(f"FAIL     {label} frame {frame}: {error}", flush=True)
                    continue
                pixels = sum(ref[i:i + 3] != new[i:i + 3] for i in range(0, len(ref), 3)) if ref != new else 0
                largest = max(abs(a - b) for a, b in zip(ref, new)) if pixels else 0
                changed += pixels != 0
                print(f"{'CHANGED' if pixels else 'same':8s} {label} frame {frame}"
                      + (f": {pixels} of {len(ref) // 3} pixels, by up to {largest}/255" if pixels else ""), flush=True)
    for side in exes:
        print(f"{side}: {out[side]}")
    print(f"{changed} changed, {failed} failed")
    return 1 if changed or failed else 0


if __name__ == "__main__":
    from test_processes import contain_children
    contain_children()
    sys.exit(main())
