"""The compatibility list: checks tests/compatibility.json and writes docs/COMPATIBILITY.md from it.

    python tools/compatibility.py            # after editing the records
    python tools/compatibility.py --check    # what ctest runs: the rules hold and the page is up to date
"""
import json
import re
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
RECORDS = REPO / "tests" / "compatibility.json"
SCRIPTS = REPO / "tests" / "gameplay"
PAGE = REPO / "docs" / "COMPATIBILITY.md"
STATUSES = {
    "Verified": "A person finished it without a problem that matters; for a test ROM, every result it judges passes.",
    "Playable": "A person played it for hours, saved and came back, and nothing stopped them.",
    "In-game": "A new game reaches the part the player controls, and it reacts as it should. Nobody checked the rest.",
    "Boots": "It shows its title, menus or story, but nothing past that was checked.",
    "Broken": "It stops, hangs or is unusable before or soon after its title.",
    "Untested": "Nobody recorded a test. True of every game that is not listed.",
}


def load() -> list[dict]:
    return json.loads(RECORDS.read_text(encoding="utf-8"))


def save(records: list[dict]) -> None:
    RECORDS.write_text(json.dumps(records, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


def problems(records: list[dict]) -> list[str]:
    """Why a record cannot stand. A script may show that a game is In-game; only a person can say more."""
    found = []
    for record in records:
        def bad(text: str) -> None:
            found.append(f"{record.get('id', '?')}: {text}")

        for key in ("id", "title", "system", "sha256", "status", "build", "date", "evidence", "limits"):
            if not isinstance(record.get(key), str) or not record[key].strip():
                bad(f'"{key}" is missing')
        status = record.get("status")
        if status not in STATUSES:
            bad(f"status {status!r} is not one of {', '.join(STATUSES)}")
        if not re.fullmatch(r"[a-z0-9-]+", record.get("id", "")):
            bad("the id is made of a-z, 0-9 and -")
        if not re.fullmatch(r"[0-9a-f]{64}", record.get("sha256", "")):
            bad("sha256 is the hash of the ROM file")
        script = SCRIPTS / f"{record.get('id')}.txt"
        shots = re.findall(r"^\d+ shot (\S+)", script.read_text(encoding="utf-8"), re.M) if script.is_file() else []
        if sorted(shots) != sorted(record.get("pictures", {})):
            bad(f"the pictures differ from the shots in {script.name}; run tools/play-test.py --update")
        proven = bool(shots) or bool(record.get("played"))
        if status in ("Boots", "In-game") and not proven:
            bad(f"{status} needs a script with shots, or who played it")
        if status == "Verified" and record.get("test_rom") and not shots:
            bad("a verified test ROM needs a script with a shot of every result")
        if status in ("Playable", "Verified") and not record.get("test_rom") and not record.get("played"):
            bad(f'{status} needs "played": who, how far, and for how long')
    for key in ("id", "sha256"):
        values = [r.get(key) for r in records]
        found += [f"{value}: listed twice" for value in sorted({v for v in values if v and values.count(v) > 1})]
    return found


def page(records: list[dict]) -> str:
    lines = ["# Compatibility", "",
             "<!-- Written by tools/compatibility.py from tests/compatibility.json. Do not edit here. -->", "",
             "What was tested, on which build, and what was not. [TESTING.md](TESTING.md) says how to add a game.",
             "\"0.5.1 emulation\" is the 0.5.1 source with the script runner added, which 0.5.1 itself does not have.",
             "The long recordings were played on 0.6.0 builds from before its GBA and DS timing changes; the scripts were played again.", "",
             "| Status | Meaning |", "| --- | --- |"]
    lines += [f"| {status} | {meaning} |" for status, meaning in STATUSES.items()]
    for heading, test_rom in (("Games", False), ("Hardware test ROMs", True)):
        lines += ["", f"## {heading}", "", "| Title | System | Status | Build | Evidence | Limits |", "| --- | --- | --- | --- | --- | --- |"]
        for r in sorted((r for r in records if bool(r.get("test_rom")) == test_rom), key=lambda r: r["title"]):
            evidence = r["evidence"] + (f" Played: {r['played']}" if r.get("played") else "")
            cells = [r["title"], r["system"], r["status"], f"{r['build']} ({r['date']})", evidence, r["limits"]]
            lines.append("| " + " | ".join(c.replace("|", "\\|") for c in cells) + " |")
    lines += ["", "The jsmolka GBA test ROMs are checked by `tools/accuracy-test.py` against `tests/accuracy-expected.txt`.", ""]
    return "\n".join(lines)


def main() -> int:
    records = load()
    found = problems(records)
    if "--check" in sys.argv[1:]:
        if not found and (not PAGE.is_file() or PAGE.read_text(encoding="utf-8") != page(records)):
            found.append("docs/COMPATIBILITY.md is out of date; run tools/compatibility.py")
    elif not found:
        PAGE.write_text(page(records), encoding="utf-8")
    for line in found:
        print(line, file=sys.stderr)
    print(f"{len(records)} records, {len(found)} problems")
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main())
