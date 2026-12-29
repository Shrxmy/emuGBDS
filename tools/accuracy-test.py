import argparse
import hashlib
import os
import shutil
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

TIMEOUT_SECONDS = 120


def extract_ppm_pixel_data(ppm_path: Path) -> bytes:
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
    pixel_data = data[pos : pos + expected_bytes]
    if len(pixel_data) < expected_bytes:
        raise ValueError("truncated PPM pixel data")

    return pixel_data


def run_rom(
    exe_path: Path, rom_path: Path, bios_dir: Path, frames: int, out_dir: Path
) -> tuple[bool, str, str]:
    ext = rom_path.suffix.lower()
    if ext == ".nds":
        dump_env_var = "EMUGBDS_DUMP_DS_FRAME"
        dump_rel_path = Path("build") / "debug-ds-frame.ppm"
    else:
        dump_env_var = "EMUGBDS_DUMP_FRAME"
        dump_rel_path = Path("build") / "debug-frame.ppm"

    dump_frame = max(0, frames - 10)

    with tempfile.TemporaryDirectory(prefix="emugbds-acc-") as tmp_dir:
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
            return False, "", f"timed out after {TIMEOUT_SECONDS}s"

        if result.returncode != 0:
            return False, "", f"crash/exit code {result.returncode}"

        dump_path = tmp_path / dump_rel_path
        if not dump_path.is_file():
            return False, "", f"missing dump ({dump_rel_path.as_posix()})"

        try:
            pixel_data = extract_ppm_pixel_data(dump_path)
        except ValueError as exc:
            return False, "", f"invalid dump: {exc}"

        dest_ppm = out_dir / f"{rom_path.name}.ppm"
        shutil.copy2(dump_path, dest_ppm)

        sha256 = hashlib.sha256(pixel_data).hexdigest()
        return True, sha256, ""


def load_expected(expected_file: Path) -> dict[str, str]:
    expected = {}
    if not expected_file.is_file():
        return expected
    for line in expected_file.read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        parts = line.split()
        if len(parts) >= 2:
            expected[parts[0]] = parts[1]
    return expected


def main() -> int:
    parser = argparse.ArgumentParser(description="Accuracy test runner for test ROMs.")
    parser.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 4) // 3),
                        help="number of games to test at once (use 1 for a light run)")
    parser.add_argument(
        "--exe",
        default="build/Release/emugbds.exe",
        help="Path to emugbds executable (default: build/Release/emugbds.exe)",
    )
    parser.add_argument(
        "--frames",
        type=int,
        default=900,
        help="Number of frames to run per ROM (default: 900)",
    )
    parser.add_argument(
        "--out",
        default="build/accuracy",
        help="Output directory for dumped PPM frames (default: build/accuracy)",
    )
    parser.add_argument(
        "--update",
        action="store_true",
        help="Update tests/accuracy-expected.txt with current hashes",
    )
    parser.add_argument(
        "--no-bios",
        action="store_true",
        help="Run without any BIOS or firmware file (same expected screens)",
    )
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error("--jobs must be positive")

    exe_path = Path(args.exe).resolve()
    if not exe_path.is_file():
        print(f"error: executable not found: {exe_path}", file=sys.stderr)
        return 2

    repo_root = Path(__file__).resolve().parent.parent
    roms_dir = repo_root / "tests" / "roms"
    if not roms_dir.is_dir():
        print(f"error: tests/roms directory not found: {roms_dir}", file=sys.stderr)
        return 2

    roms = sorted(
        (p for p in roms_dir.iterdir() if p.is_file() and p.suffix.lower() in {".gba", ".nds"}),
        key=lambda p: p.name.lower(),
    )
    if not roms:
        print(f"error: no .gba or .nds ROMs found in {roms_dir}", file=sys.stderr)
        return 2

    out_dir = Path(args.out).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)

    if args.no_bios and args.update:
        print("error: the expected screens are recorded with the BIOS", file=sys.stderr)
        return 2
    bios_dir = repo_root / ("no-bios" if args.no_bios else "bios")
    expected_file = repo_root / "tests" / "accuracy-expected.txt"
    expected = load_expected(expected_file)

    results: list[tuple[str, str, str, str]] = []  # (rom_name, status, hash, reason)

    with ThreadPoolExecutor(args.jobs) as pool:
        runs = list(pool.map(lambda rom: run_rom(exe_path, rom, bios_dir, args.frames, out_dir), roms))
    for rom_path, (ok, sha256, reason) in zip(roms, runs):
        if not ok:
            status = "FAIL"
        else:
            if rom_path.name not in expected:
                status = "new"
            elif expected[rom_path.name] == sha256:
                status = "same"
            else:
                status = "CHANGED"

        results.append((rom_path.name, status, sha256, reason))

        if not args.update:
            if status == "FAIL":
                print(f"{status:7s}  {rom_path.name}  {reason}", flush=True)
            else:
                print(f"{status:7s}  {rom_path.name}", flush=True)

    if args.update:
        lines = [
            f"{rom_name} {sha256}"
            for rom_name, status, sha256, _ in results
            if status != "FAIL"
        ]
        expected_file.write_text("\n".join(lines) + ("\n" if lines else ""), encoding="utf-8")
        return 0

    has_changed_or_fail = any(status in ("CHANGED", "FAIL") for _, status, _, _ in results)
    return 1 if has_changed_or_fail else 0


if __name__ == "__main__":
    from test_processes import contain_children
    contain_children()
    sys.exit(main())
