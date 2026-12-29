"""Play the scripts in tests/gameplay/ headless, from an empty save, and compare the pictures they take.

    python tools/play-test.py                                   # every game and test ROM you have
    python tools/play-test.py --update --only emerald           # record its pictures (look at them first: --out)
    python tools/play-test.py --exe old.exe --keep build/states # keep the states and pictures of a build...
    python tools/play-test.py --exe new.exe --states build/states  # ...and play on from them in another one
    python tools/play-test.py --soak 30                         # 30 minutes of game time each, twice, and from a state

ROMs are found in roms/ and tests/roms/ (and --roms) by their hash (tests/compatibility.json), whatever their name. Everything runs
on temporary copies; your ROMs, saves and BIOS files are only read. The clock chips show a fixed time.
"""
import argparse
import hashlib
import importlib.util
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import compatibility

REPO = Path(__file__).resolve().parent.parent
_spec = importlib.util.spec_from_file_location("accuracy_test", REPO / "tools" / "accuracy-test.py")
_accuracy = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(_accuracy)

FRAMES_PER_MINUTE = 3600
MAX_GROWTH_MIB = 8.0
MIB = 1024 * 1024


def find_roms(more: list[Path] = ()) -> dict[str, Path]:
    files = [p for folder in (REPO / "roms", REPO / "tests/roms", *more) if folder.is_dir() for p in sorted(folder.iterdir())
             if p.suffix.lower() in {".gba", ".nds"}]
    return {hashlib.sha256(p.read_bytes()).hexdigest(): p for p in files}


def picture_hash(path: Path) -> str:
    return hashlib.sha256(_accuracy.extract_ppm_pixel_data(path)).hexdigest()


def pictures(folder: Path) -> dict[str, str]:
    return {p.stem: picture_hash(p) for p in sorted(folder.glob("*.ppm"))}


def commands(script: str, action: str) -> list[tuple[int, str]]:
    return [(int(frame), name) for frame, name in re.findall(rf"^(\d+) {action}\b *([\w-]*)", script, re.M)]


def play(exe: Path, rom: Path, script: str, out: Path, work: Path, *, bios: bool = True, frames: int = 0,
         state: Path | None = None, first: int = 1, save: Path | None = None, memory: list[float] | None = None) -> None:
    """Runs a script to its end (or `frames`); raises with the emulator's own message when it stops early."""
    work.mkdir(parents=True)
    out.mkdir(parents=True, exist_ok=True)
    if bios and (REPO / "bios").is_dir():
        # The player's DS settings and clock offset must not affect a recorded replay.
        shutil.copytree(REPO / "bios", work / "bios", ignore=shutil.ignore_patterns("*.sav", "*.rtc", "*.sav.lock"))
    copy = work / f"game{rom.suffix.lower()}"
    shutil.copy2(rom, copy)
    if save is not None and save.is_file():
        shutil.copy2(save, copy.with_suffix(".sav"))
    (work / "script.txt").write_text(script, encoding="utf-8")
    command = [str(exe), copy.name, "--script", "script.txt", "--script-out", str(out)]
    command += ["--frames", str(frames)] if frames else []
    command += ["--load-state", str(state), "--script-from", str(first)] if state else []
    with open(work / "errors.txt", "w+b") as errors:
        process = subprocess.Popen(command, cwd=work, stdout=subprocess.DEVNULL, stderr=errors)
        try:
            watched = None
            if memory is not None:
                import psutil
                watched = psutil.Process(process.pid)
            longest = 120 + (frames or 100_000) / 20  # far slower than any PC that can play
            deadline = time.monotonic() + longest
            while process.poll() is None:
                if time.monotonic() > deadline:
                    raise RuntimeError(f"still running after {longest:.0f} s")
                if watched is not None:
                    try:
                        memory.append(watched.memory_info().private / MIB)
                    except psutil.NoSuchProcess:
                        pass
                time.sleep(0.25 if memory is not None else 0.05)
        finally:
            if process.poll() is None:
                process.kill()
            process.wait()
        errors.seek(0)
        if process.returncode != 0:
            raise RuntimeError(errors.read().decode("utf-8", "replace").strip()[-300:] or f"exit code {process.returncode}")


def compare(expected: dict[str, str], actual: dict[str, str]) -> list[str]:
    return [f"{name}: {'no picture' if name not in actual else 'CHANGED'}" for name in expected if actual.get(name) != expected[name]] + \
           [f"{name}: new" for name in actual if name not in expected]


def test_script(args, record, rom, tmp) -> list[str]:
    script = (compatibility.SCRIPTS / f"{record['id']}.txt").read_text(encoding="utf-8")
    out = (args.keep or args.out).resolve() / record["id"]
    if out.is_dir():
        for old in [*out.glob("*.ppm"), *out.glob("*.state")]:
            old.unlink()
    play(args.exe, rom, script, out, tmp / record["id"], bios=not args.no_bios)
    if args.keep:
        # A state leaves the cartridge save out, and some games write theirs at the first start: keep it as it was then.
        for frame, name in commands(script, "save"):
            work = tmp / f"{record['id']}-{name}-save"
            play(args.exe, rom, script, work / "out", work / "run", bios=not args.no_bios, frames=frame)
            snapshot = out / f"{name}.sav"
            if (work / "run" / "game.sav").is_file():
                shutil.copy2(work / "run" / "game.sav", snapshot)
            else:
                snapshot.unlink(missing_ok=True)
    actual = pictures(out)
    if args.update:
        record["pictures"] = actual
        return []
    return compare(record.get("pictures", {}), actual)


def test_states(args, record, rom, tmp) -> list[str]:
    """Goes on from each kept state; the pictures from there on have to be the ones the other build took."""
    folder = args.states.resolve() / record["id"]
    script = (args.states / f"{record['id']}.txt").read_text(encoding="utf-8")
    failures = []
    for frame, name in commands(script, "save"):
        out = args.out.resolve() / "states" / f"{record['id']}-{name}"
        shutil.rmtree(out, ignore_errors=True)
        play(args.exe, rom, script, out, tmp / f"{record['id']}-{name}", bios=not args.no_bios,
             state=folder / f"{name}.state", first=frame + 1, save=folder / f"{name}.sav")
        later = {shot: picture_hash(folder / f"{shot}.ppm") for at, shot in commands(script, "shot") if at > frame}
        failures += [f"from {name}: {line}" for line in compare(later, pictures(out))]
    return failures


def test_soak(args, record, rom, tmp) -> list[str]:
    script = (compatibility.SCRIPTS / f"{record['id']}.txt").read_text(encoding="utf-8")
    script = re.sub(r"^\d+ (shot|save)\b.*\n", "", script, flags=re.M)  # only the pictures below
    loop = commands(script, "loop")
    if not loop:
        return ["the script has no loop"]
    start = loop[0][0]
    frames = max(int(args.soak * FRAMES_PER_MINUTE), start + 1000)
    middle = start + (frames - start) // 2
    # Uneven steps, or they could fall on the same moment of the loop every time.
    script += "".join(f"{start + (frames - start) * i // 20 - i * 37 % 240} shot soak-{i:02d}\n" for i in range(1, 21))
    script += f"{middle} save soak-middle\n{frames} save soak-end\n"
    out = args.out.resolve() / "soak" / record["id"]
    shutil.rmtree(out, ignore_errors=True)
    memory: list[float] = []
    for run in ("first", "second"):
        play(args.exe, rom, script, out / run, tmp / f"{record['id']}-{run}", bios=not args.no_bios, frames=frames,
             memory=memory if run == "first" else None)
    play(args.exe, rom, script, out / "resumed", tmp / f"{record['id']}-resumed", bios=not args.no_bios, frames=frames,
         state=out / "first" / "soak-middle.state", first=middle + 1,
         save=tmp / f"{record['id']}-first" / "game.sav")  # for a state of an older build; the loops do not save
    first, second, resumed = (pictures(out / run) for run in ("first", "second", "resumed"))
    failures = [f"second run: {line}" for line in compare(first, second)]
    expected = {name: first[name] for at, name in commands(script, "shot") if at > middle}
    failures += [f"from the state: {line}" for line in compare(expected, resumed)]
    ends = [(out / run / "soak-end.state").read_bytes() for run in ("first", "second", "resumed")]
    other = [sum(a != b for a, b in zip(ends[0], end)) + abs(len(ends[0]) - len(end)) for end in ends[1:]]
    if any(other):
        failures.append("the machines ended in different states")
    if len(set(first.values())) < 3:
        failures.append("the picture hardly changed: hung, or the loop does nothing")
    late = memory[len(memory) // 4:]
    growth = late[-1] - late[0] if late else 0.0
    if growth > MAX_GROWTH_MIB:
        failures.append(f"memory grew by {growth:.1f} MiB")
    print(f"         {record['id']}: {frames} frames, {len(set(first.values()))} of {len(first)} pictures differ, memory {growth:+.1f} MiB, "
          f"state bytes that differ: {other[0]} (second run), {other[1]} (resumed)", flush=True)
    return failures


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--exe", type=Path, default=REPO / "build" / "Release" / "emugbds.exe")
    parser.add_argument("--only", default="", help="only records whose id contains this")
    parser.add_argument("--out", type=Path, default=REPO / "build" / "play-test", help="where the pictures go")
    parser.add_argument("--roms", type=Path, action="append", default=[], metavar="FOLDER", help="look for ROMs here too")
    parser.add_argument("--no-bios", action="store_true", help="run without BIOS files; intros take other frames, so expect changes")
    parser.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 4) // 4), help="games at a time")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--update", action="store_true", help="record the pictures as the expected ones")
    mode.add_argument("--keep", type=Path, metavar="FOLDER", help="also keep the save states here, for --states")
    mode.add_argument("--states", type=Path, metavar="FOLDER", help="play on from the states another build kept")
    mode.add_argument("--soak", type=float, metavar="MINUTES", help="long run of game time, repeating the script's loop")
    args = parser.parse_args()
    args.exe = args.exe.resolve()
    if not args.exe.is_file():
        parser.error(f"{args.exe} does not exist")
    if args.soak is not None and args.soak <= 0:
        parser.error("--soak needs a time")
    if args.update and args.no_bios:
        parser.error("the expected pictures are recorded with the BIOS files")

    records = compatibility.load()
    roms = find_roms(args.roms)
    chosen = [r for r in records if args.only in r["id"] and (compatibility.SCRIPTS / f"{r['id']}.txt").is_file()]
    if args.states:  # test ROM scripts save none
        chosen = [r for r in chosen if any((args.states / r["id"]).glob("*.state"))]
    test = test_soak if args.soak else test_states if args.states else test_script
    failed = ran = 0
    kept = []
    with tempfile.TemporaryDirectory(prefix="emugbds-play-") as tmp, ThreadPoolExecutor(args.jobs) as pool:
        jobs = {r["id"]: pool.submit(test, args, r, roms[r["sha256"]], Path(tmp)) for r in chosen if r["sha256"] in roms}
        for record in chosen:
            if record["id"] not in jobs:
                print(f"no ROM   {record['id']}")
                continue
            ran += 1
            try:
                failures = jobs[record["id"]].result()
            except Exception as error:  # noqa: BLE001 - a crash or a hang is a result here
                failures = [str(error)]
            failed += bool(failures)
            print(f"{'FAIL' if failures else 'ok':8s} {record['id']}", flush=True)
            for line in failures:
                print(f"         {line}", flush=True)
            if args.keep:
                source = (compatibility.SCRIPTS / f"{record['id']}.txt").read_text(encoding="utf-8")
                (args.keep / f"{record['id']}.txt").write_text(source, encoding="utf-8")
                for frame, name in commands(source, "save"):
                    if not (args.keep / record["id"] / f"{name}.state").is_file():
                        continue
                    reset = max([at for at, _ in commands(source, "reset") if at <= frame], default=1)
                    kept.append({"rom": record["sha256"], "file": f"{record['id']}/{name}.state", "frame": frame - reset + 1})
    if not ran:
        print("error: nothing to run: no recorded ROM in roms/, tests/roms/ or --roms matches", file=sys.stderr)
        return 2
    if args.keep:
        (args.keep / "states.json").write_text(json.dumps(kept, indent=2) + "\n", encoding="utf-8")
    if args.update:
        compatibility.save(records)
    return 1 if failed else 0


if __name__ == "__main__":
    from test_processes import contain_children
    contain_children()
    sys.exit(main())
