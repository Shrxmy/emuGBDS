import argparse
import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

TIMEOUT_SECONDS = 120
MIN_DISTINCT_COLORS = 8


def count_ppm_colors(ppm_path: Path, limit: int) -> int:
    data = ppm_path.read_bytes()
    pos = 0
    length = len(data)
    tokens: list[bytes] = []

    while len(tokens) < 4:
        while pos < length and data[pos] in b" \t\r\n":
            pos += 1
        if pos < length and data[pos] == ord("#"):
            while pos < length and data[pos] != ord("\n"):
                pos += 1
            continue
        start = pos
        while pos < length and data[pos] not in b" \t\r\n#":
            pos += 1
        if pos == start:
            raise ValueError("invalid PPM header")
        tokens.append(data[start:pos])

    if tokens[0] != b"P6":
        raise ValueError(f"unsupported PPM format: {tokens[0]!r}")

    width = int(tokens[1])
    height = int(tokens[2])
    maxval = int(tokens[3])
    if width <= 0 or height <= 0 or maxval != 255:
        raise ValueError("invalid PPM dimensions or maxval")

    if pos >= length or data[pos] not in b" \t\r\n":
        raise ValueError("missing whitespace after PPM header")
    pos += 1

    expected_bytes = width * height * 3
    pixels = memoryview(data)[pos : pos + expected_bytes]
    if len(pixels) < expected_bytes:
        raise ValueError("truncated PPM pixel data")

    colors: set[bytes] = set()
    for i in range(0, expected_bytes, 3):
        colors.add(pixels[i : i + 3].tobytes())
        if len(colors) >= limit:
            break
    return len(colors)


def run_rom(exe_path: Path, rom_path: Path, bios_dir: Path, frames: int) -> tuple[bool, float, str]:
    ext = rom_path.suffix.lower()
    if ext == ".nds":
        dump_env_var = "EMUGBDS_DUMP_DS_FRAME"
        dump_rel_path = Path("build") / "debug-ds-frame.ppm"
    else:
        dump_env_var = "EMUGBDS_DUMP_FRAME"
        dump_rel_path = Path("build") / "debug-frame.ppm"

    dump_frame = max(0, frames - 10)
    start = time.monotonic()

    with tempfile.TemporaryDirectory(prefix="emugbds-smoke-") as tmp_dir:
        tmp_path = Path(tmp_dir)
        (tmp_path / "build").mkdir()
        if bios_dir.is_dir():
            shutil.copytree(bios_dir, tmp_path / "bios")

        rom_copy = tmp_path / rom_path.name
        shutil.copy2(rom_path, rom_copy)

        save_path = rom_path.with_suffix(".sav")
        if save_path.is_file():
            shutil.copy2(save_path, tmp_path / save_path.name)

        env = os.environ.copy()
        env.pop("EMUGBDS_DUMP_DS_FRAME", None)
        env.pop("EMUGBDS_DUMP_FRAME", None)
        env[dump_env_var] = str(dump_frame)

        try:
            result = subprocess.run(
                [str(exe_path), str(rom_copy), "--frames", str(frames)],
                cwd=tmp_path,
                env=env,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.PIPE,
                timeout=TIMEOUT_SECONDS,
            )
        except subprocess.TimeoutExpired:
            elapsed = time.monotonic() - start
            return False, elapsed, f"timed out after {TIMEOUT_SECONDS}s"

        elapsed = time.monotonic() - start
        if result.returncode != 0:
            return False, elapsed, f"exit code {result.returncode}"

        dump_path = tmp_path / dump_rel_path
        if not dump_path.is_file():
            return False, elapsed, f"missing dump ({dump_rel_path.as_posix()})"

        try:
            distinct = count_ppm_colors(dump_path, MIN_DISTINCT_COLORS)
        except ValueError as exc:
            return False, elapsed, str(exc)

        if distinct < MIN_DISTINCT_COLORS:
            return False, elapsed, f"only {distinct} distinct colour(s)"

        return True, elapsed, ""


def main() -> int:
    parser = argparse.ArgumentParser(description="Smoke-test ROMs in roms/ headless.")
    parser.add_argument(
        "--exe",
        default="build/Release/emugbds.exe",
        help="Path to emugbds executable (default: build/Release/emugbds.exe)",
    )
    parser.add_argument(
        "--frames",
        type=int,
        default=600,
        help="Number of frames to run per ROM (default: 600; boot fades are still blank around 300)",
    )
    args = parser.parse_args()

    exe_path = Path(args.exe).resolve()
    if not exe_path.is_file():
        print(f"error: executable not found: {exe_path}", file=sys.stderr)
        return 2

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
    failed = False
    for rom_path in roms:
        ok, elapsed, reason = run_rom(exe_path, rom_path, bios_dir, args.frames)
        status = "ok" if ok else "FAIL"
        line = f"{status:4s}  {rom_path.name}  {elapsed:.2f}s"
        if reason:
            line += f"  {reason}"
        print(line, flush=True)
        if not ok:
            failed = True

    return 1 if failed else 0


if __name__ == "__main__":
    from test_processes import contain_children
    contain_children()
    sys.exit(main())
