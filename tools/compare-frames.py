"""Compare the pictures of two builds, frame by frame, on every ROM in roms/ and tests/roms/.

    python tools/compare-frames.py --ref <old emugbds.exe> --exe <new emugbds.exe> [--no-bios]

Runs on temporary copies (one per ROM, hard-linked into each run's folder); your ROMs and saves are only read.
Pictures are kept under --out in a folder per build (named by the exe's hash), so an unchanged build is not run again.
"""
import argparse
import hashlib
import importlib.util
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


def capture(exe: Path, rom: Path, save: Path, frame: int, bios: Path | None, work: Path, out: Path) -> bytes:
    """The RGB pixels `exe` shows at `frame`, reusing `out` when it is there already."""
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
    env["EMUGBDS_DUMP_DS_FRAME" if ds else "EMUGBDS_DUMP_FRAME"] = str(frame)
    subprocess.run([str(exe), rom.name, "--frames", str(frame + 1)], cwd=work, env=env, check=True,
                   stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, timeout=300)
    dump = work / "build" / ("debug-ds-frame.ppm" if ds else "debug-frame.ppm")
    pixels = _accuracy.extract_ppm_pixel_data(dump)
    shutil.copy2(dump, out)
    return pixels


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--ref", required=True, help="the build to compare with")
    parser.add_argument("--exe", default="build/Release/emugbds.exe")
    parser.add_argument("--frames", default="300,900,1800,2700", help="comma-separated frame numbers")
    parser.add_argument("--out", default="build/compare", help="where the PPM pairs go")
    parser.add_argument("--no-bios", action="store_true", help="run without any BIOS or firmware file")
    parser.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 4) // 3), help="runs at a time")
    parser.add_argument("--only", default="", help="only ROMs whose name contains this")
    args = parser.parse_args()

    exes = {"ref": Path(args.ref).resolve(), "new": Path(args.exe).resolve()}
    roms = [p for folder in ("roms", "tests/roms") if (REPO / folder).is_dir()
            for p in sorted((REPO / folder).iterdir())
            if p.suffix.lower() in {".gba", ".nds"} and args.only.lower() in p.name.lower()]
    if not roms:
        print("error: no ROMs found", file=sys.stderr)
        return 2
    frames = [int(f) for f in args.frames.split(",")]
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
        for rom in roms:
            copy = tmp / "roms" / rom.name
            shutil.copy2(rom, copy)
            for frame in frames:
                for side, exe in exes.items():
                    jobs[rom.name, frame, side] = pool.submit(
                        capture, exe, copy, rom.with_suffix(".sav"), frame, bios,
                        tmp / side / f"{rom.stem}{rom.suffix[1:]}-{frame}", out[side] / f"{rom.name}-{frame}.ppm")
        for rom in roms:
            for frame in frames:
                try:
                    ref, new = (jobs[rom.name, frame, side].result() for side in ("ref", "new"))
                except Exception as error:  # noqa: BLE001 - a crash or timeout is a result here
                    failed += 1
                    print(f"FAIL     {rom.name} frame {frame}: {error}", flush=True)
                    continue
                pixels = sum(ref[i:i + 3] != new[i:i + 3] for i in range(0, len(ref), 3)) if ref != new else 0
                largest = max(abs(a - b) for a, b in zip(ref, new)) if pixels else 0
                changed += pixels != 0
                print(f"{'CHANGED' if pixels else 'same':8s} {rom.name} frame {frame}"
                      + (f": {pixels} of {len(ref) // 3} pixels, by up to {largest}/255" if pixels else ""), flush=True)
    for side in exes:
        print(f"{side}: {out[side]}")
    print(f"{changed} changed, {failed} failed")
    return 1 if changed or failed else 0


if __name__ == "__main__":
    sys.exit(main())
