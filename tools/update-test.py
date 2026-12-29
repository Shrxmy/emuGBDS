"""Updates a copy of emuGBDS 0.6.0 to 0.6.1 the way a player's PC would, and breaks it on purpose along the way.

    python tools/update-test.py [--work <folder>]

Everything is made for the run in a temporary folder: signing keys, both versions built to trust three of them and a web
server on this PC, and one program folder with settings and saves per scenario. Real windows open and close for a
minute or two. --work keeps that folder, so that a second run does not build again.
"""
import argparse
import ctypes
import ctypes.wintypes as wt
import hashlib
import http.server
import json
import os
import re
import secrets
import shutil
import subprocess
import sys
import tempfile
import threading
import time
import zipfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
PORT = 47613
OLD, NEW = "0.6.0", "0.6.1"
user32, kernel32 = ctypes.windll.user32, ctypes.windll.kernel32
kernel32.OpenProcess.restype = wt.HANDLE
failures = 0


def expect(good, what):
    global failures
    print(("    ok    " if good else "    FAIL  ") + what, flush=True)
    failures += not good


# ---- the two versions ----

def run(*command, cwd=None):
    done = subprocess.run([str(part) for part in command], cwd=cwd, capture_output=True, text=True)
    if done.returncode != 0:
        sys.exit(f"{command[0]} failed:\n{done.stdout[-3000:]}\n{done.stderr[-3000:]}")
    return done.stdout


def script_line(script, *arguments, passphrase):
    return (f"$p = ConvertTo-SecureString '{passphrase}' -AsPlainText -Force; & '{REPO / 'tools' / script}' "
            + " ".join(f"-{name} '{value}'" for name, value in arguments) + " -Passphrase $p")


def pwsh(script, *arguments, passphrase):
    return run("pwsh", "-NoProfile", "-Command", script_line(script, *arguments, passphrase=passphrase))


def package(folder, version):
    return folder / f"emuGBDS-{version}-windows-x64.zip"


def build(work, version, keys):
    tree = work / f"build-{version}"
    run("cmake", "-S", REPO, "-B", tree, "-DBUILD_TESTING=OFF", "-DEMUGBDS_UPDATE_TEST=ON", f"-DEMUGBDS_UPDATE_TEST_KEYS={keys}",
        f"-DEMUGBDS_UPDATE_TEST_URL=http://127.0.0.1:{PORT}", f"-DEMUGBDS_UPDATE_TEST_VERSION={version}")
    run("cmake", "--build", tree, "--config", "Release", "--target", "emugbds", "-j", "2")
    run("cpack", "-G", "ZIP", "-C", "Release", "--config", "CPackConfig.cmake", cwd=tree)
    return package(tree, version)


def repack(source, target, change):
    """A copy of the package in which `change` may replace files."""
    target.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(source) as old, zipfile.ZipFile(target, "w", zipfile.ZIP_DEFLATED) as new:
        for name in old.namelist():
            new.writestr(name, change(name.split("/", 1)[-1], old.read(name)))


def prepare(work):
    secret = work / "disposable.pem"
    public = work / "disposable.pub"
    if not (work / "ready").exists():
        phrase = secrets.token_hex(16)
        (work / "disposable.txt").write_text(phrase)
        make = lambda file: pwsh("new-update-key.ps1", ("KeyFile", file), passphrase=phrase).strip().splitlines()[-1]
        keys = [make(secret), make(work / "second.pem"), make(work / "recovery.pem")]
        public.write_text("\n".join(keys))
        print("building both versions...", flush=True)
        # Avoid two concurrent compiler and link-time optimization workloads.
        built = {version: build(work, version, ";".join(keys)) for version in (OLD, NEW)}
        for version, path in built.items():
            log = f"# Changelog\n\n## {version}\n\nTests\n- What is new in\n  {version}.\n- Caf\u00e9 & more\n\n## 0.0.1\n\n- Old\n".encode()
            repack(path, package(work / version, version), lambda name, data: log if name == "CHANGELOG.md" else data)
        # 0.6.1 once more, signed as well, but it cannot start.
        repack(package(work / NEW, NEW), package(work / "broken", NEW), lambda name, data: data[:5000] if name == "SDL2.dll" else data)
        (work / "new-keys.txt").write_text("\n".join((make(work / "stranger.pem"), make(work / "fifth.pem"))))
        (work / "ready").touch()
    # The same 0.6.1, signed at other times and by others. The dates count from now, so this is done in every run.
    day = 24 * 60 * 60
    now = int(time.time())
    second, recovery, stranger = (work / f"{name}.pem" for name in ("second", "recovery", "stranger"))
    later = work / "later.pub"
    sets = {OLD: (OLD, now - day, public, secret, second), NEW: (NEW, now - day, public, secret, second), "broken": (NEW, now - day, public, secret, second),
            "expired": (NEW, now - 200 * day, public, secret, second), "earlier": (NEW, now - 5 * day, public, secret, second),
            "future": (NEW, now + 5 * day, public, secret, second), "recovery": (NEW, now - day, public, recovery, second),
            "stranger": (NEW, now - day, public, stranger, second), "rotated": (NEW, now - day, later, secret, second, stranger)}
    # 0.6.1 once more, after two of the keys were replaced: the program differs in nothing but the keys it trusts.
    first_key, second_key, recovery_key = public.read_text().split()
    before = [first_key, second_key, recovery_key]
    after = [first_key, *(work / "new-keys.txt").read_text().split()]
    later.write_text("\n".join(after))
    Path(f"{later}.history").write_text(f"trusted {OLD} {' '.join(before)}\ntrusted {NEW} {' '.join(after)}\nretired {second_key}\nretired {recovery_key}\n")

    def new_keys(name, data):
        if name != "emugbds.exe":
            return data
        assert data.count(" ".join(before).encode()) == 1
        return data.replace(" ".join(before).encode(), " ".join(after).encode())

    repack(package(work / NEW, NEW), package(work / "rotated", NEW), new_keys)

    def sign(name):
        """As docs/RELEASING.md says, but on one PC: prepare, each key by itself, combine, verify."""
        version, issued, trusted, *signers = sets[name]
        if name not in (OLD, NEW, "broken", "rotated"):
            (work / name).mkdir(exist_ok=True)
            shutil.copy2(package(work / NEW, NEW), package(work / name, NEW))
        target = package(work / name, version)
        base = f"& '{REPO / 'tools' / 'sign-release.ps1'}' -Package '{target}' -PublicKeyFile '{trusted}'"
        steps = [f"$p = ConvertTo-SecureString '{(work / 'disposable.txt').read_text()}' -AsPlainText -Force", f"$h = {base} -Prepare -Issued {issued}"]
        steps += [f"{base} -Sign -Sha256 $h -KeyFile '{key}' -Passphrase $p" for key in signers] + [f"{base} -Combine", f"{base} -Verify"]
        command = ["pwsh", "-NoProfile", "-Command", "$ErrorActionPreference = 'Stop'; " + "; ".join(steps)]
        return subprocess.run(command, capture_output=True, text=True) if name == "stranger" else run(*command)

    with ThreadPoolExecutor(4) as pool:
        signed = dict(zip(sets, pool.map(sign, sets)))
    refused = signed["stranger"]
    expect(refused.returncode != 0 and "does not belong" in refused.stderr and not (work / "stranger" / "emugbds-update.txt").exists(), "a key the program does not know cannot sign a release")
    return {name: ((work / name / "emugbds-update.txt").read_bytes(), package(work / name, version).read_bytes())
            for name, (version, *_) in sets.items() if name != "stranger"}


# ---- GitHub ----

class Server(http.server.ThreadingHTTPServer):
    daemon_threads = True
    pages = {}      # path -> bytes, or a function that answers
    requests = []   # (path, headers)

    def handle_error(self, request, client_address):
        pass  # the program hung up


class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        self.server.requests.append((self.path, dict(self.headers)))
        page = self.server.pages.get(self.path)
        if page is None:
            self.send_error(404)
        elif callable(page):
            page(self)
        elif self.path.startswith("/releases/latest/"):  # GitHub redirects as well
            self.server.pages["/moved"] = page
            self.send_response(302)
            self.send_header("Location", "/moved")
            self.send_header("Content-Length", "0")
            self.end_headers()
        else:
            self.send_response(200)
            self.send_header("Content-Length", str(len(page)))
            self.end_headers()
            self.wfile.write(page)

    def log_message(self, *arguments):
        pass


def cut_short(data):
    def answer(handler):
        handler.send_response(200)
        handler.send_header("Content-Length", str(len(data)))
        handler.end_headers()
        handler.wfile.write(data[:len(data) // 2])
        handler.close_connection = True
    return answer


def drip(handler):
    """A byte now and then, so that no single wait is ever long."""
    handler.send_response(200)
    handler.send_header("Content-Length", "60000")
    handler.end_headers()
    try:
        for _ in range(600):
            handler.wfile.write(b"e")
            time.sleep(0.1)
    except OSError:
        pass  # the program had enough


def release(manifest, data, version=NEW, latest=True):
    pages = {f"/releases/download/v{version}/emugbds-update.txt": manifest,
             f"/releases/download/v{version}/emuGBDS-{version}-windows-x64.zip": data}
    if latest:
        pages["/releases/latest/download/emugbds-update.txt"] = manifest
    return pages


# ---- a player's PC ----

def processes(folder):
    """The program's processes that run from `folder` (also the updater's), by process ID."""
    ids = (wt.DWORD * 4096)()
    size = wt.DWORD()
    ctypes.windll.psapi.EnumProcesses(ids, ctypes.sizeof(ids), ctypes.byref(size))
    found = {}
    for pid in ids[:size.value // 4]:
        if handle := kernel32.OpenProcess(0x1000, False, pid):
            path = ctypes.create_unicode_buffer(32768)
            length = wt.DWORD(len(path))
            if kernel32.QueryFullProcessImageNameW(wt.HANDLE(handle), 0, path, ctypes.byref(length)):
                if path.value.lower().startswith(str(folder).lower() + "\\"):
                    found[pid] = Path(path.value)
            kernel32.CloseHandle(wt.HANDLE(handle))
    return found


def windows(folder):
    pids = processes(folder)
    found = []

    @ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
    def look(window, _):
        pid = wt.DWORD()
        user32.GetWindowThreadProcessId(window, ctypes.byref(pid))
        name = ctypes.create_unicode_buffer(64)
        user32.GetClassNameW(window, name, 64)
        if pid.value in pids and name.value == "SDL_app" and user32.IsWindowVisible(window):
            title = ctypes.create_unicode_buffer(256)
            user32.GetWindowTextW(window, title, 256)
            found.append((window, title.value))
        return True

    user32.EnumWindows(look, 0)
    return found


def until(what, condition, seconds=45):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if result := condition():
            return result
        time.sleep(0.05)
    expect(False, f"{what} within {seconds} s")
    return None


class Pc:
    """One program folder of version 0.6.0, with a name that is not plain ASCII, and the player's files in it."""

    def __init__(self, root, name, data, settings="", version=OLD):
        print(f"[ {name} ]", flush=True)
        self.root = root / f"{name} \u30b2\u30fc\u30e0 {version}"
        with zipfile.ZipFile(data) as archive:
            archive.extractall(self.root)
        self.folder = next(self.root.iterdir()).rename(self.root / "emu GBDS")
        self.mine = {}
        for path, text in {"Game.sav": "save", "Game.sav.vault/1.sav": "older save", "states/Game-1.state": "state", "screenshots/a.bmp": "picture",
                           "bios/gb-bios/notes.txt": "mine", "licenses/mine.txt": "mine", "my notes.txt": "mine", "roms/b.txt": "mine",
                           "emugbds.exe.bak": "mine"}.items():
            target = self.folder / path
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text(text)
            self.mine[path] = text
        (self.folder / "emugbds.ini").write_text("# emuGBDS settings\nvolume=37\ntheme=light\nds_scale=3\nkey.A=Q\nplaytime=C:\\x.gba|77\n" + settings)
        self.program = self.files()

    def files(self):
        known = ("emugbds.exe", "SDL2.dll", "README.md", "PRIVACY.md", "LICENSE", "CHANGELOG.md", "THIRD_PARTY_NOTICES.md", "licenses/imgui-LICENSE.txt", "licenses/SDL2-LICENSE.txt")
        return {name: hashlib.sha256((self.folder / name).read_bytes()).hexdigest() for name in known if (self.folder / name).exists()}

    def start(self, *arguments, **env):
        process = subprocess.Popen([self.folder / "emugbds.exe", *arguments], cwd=self.folder, env={**os.environ, "SDL_AUDIODRIVER": "dummy", **env},
                                   creationflags=0x08000000, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        return process

    def window(self, title):
        return until(f"a window of {title}", lambda: [w for w, text in windows(self.folder) if text.startswith(f"emuGBDS {title} ")])

    def close(self):
        """Asks the windows to close, as the X does, and waits for the program to end."""
        for window, _ in windows(self.folder):
            user32.PostMessageW(window, 0x0010, 0, 0)
        begin = time.monotonic()
        until("everything ended", lambda: not processes(self.folder), 20)
        return time.monotonic() - begin

    def journal(self):
        path = self.folder / "emugbds-update" / "journal"
        try:
            return path.read_text() if path.exists() else ""
        except PermissionError:  # caught while the program replaces or deletes it: Windows keeps the name until the last handle closes
            return "busy"

    def log(self):
        path = self.folder / "emugbds.log"
        return path.read_text(encoding="utf-8") if path.exists() else ""

    def says(self):
        return subprocess.run([self.folder / "emugbds.exe", "--version"], capture_output=True, text=True, cwd=self.folder).stdout.strip()

    def check_mine(self):
        kept = all((self.folder / path).read_text() == text for path, text in self.mine.items())
        expect(kept, "saves, states and the player's other files are as they were")
        settings = (self.folder / "emugbds.ini").read_text()
        expect(all(line in settings for line in ("volume=37\n", "theme=light\n", "ds_scale=3\n", "key.A=Q\n", "playtime=C:\\x.gba|77\n")), "so are the settings")

    def check_old(self):
        expect(self.files() == self.program, "every file of the program is the old one")
        self.check_mine()
        expect(self.says() == f"emuGBDS {OLD} UPDATE TEST", "and it runs")

    def fails(self, words):
        """The update is accepted and must not be installed: the window stays, or comes back, as 0.6.0."""
        self.start(EMUGBDS_UPDATE_TEST_ACCEPT="1")
        until("a word about it in the log", lambda: words in self.log())
        self.window(OLD)
        until("the updater ended", lambda: len(processes(self.folder)) == 1)
        self.close()
        expect(words in self.log(), f"it says: {words}")
        self.check_old()


ACCEPT = {"EMUGBDS_UPDATE_TEST_ACCEPT": "1"}


def look_again(pc):
    ini = pc.folder / "emugbds.ini"
    ini.write_text(re.sub(r"update_checked=\d+", "update_checked=0", ini.read_text()))


def scenarios(root, made, server):
    good, data = made[NEW]
    old = package(root, OLD)
    old.write_bytes(made[OLD][1])
    looks = lambda: [path for path, _ in server.requests]

    def pc(name, pages, settings="", version=OLD, archive=None):
        server.pages, server.requests = dict(pages), []
        return Pc(root, name, archive or old, settings, version)

    p = pc("update", release(good, data))
    begin = time.monotonic()
    p.start(**ACCEPT)
    p.window(NEW)
    until("the new version cleaned up", lambda: not p.journal())
    print(f"    0.6.0 to 0.6.1 in {time.monotonic() - begin:.1f} s", flush=True)
    p.close()
    with zipfile.ZipFile(package(root.parent / NEW, NEW)) as archive:
        wanted = {name.split("/", 1)[1]: hashlib.sha256(archive.read(name)).hexdigest() for name in archive.namelist() if not name.endswith("/")}
    expect(p.files() == wanted, "every file of the program is the new one")
    expect(p.says() == f"emuGBDS {NEW} UPDATE TEST", "it says the new version")
    p.check_mine()
    expect(looks() == ["/releases/latest/download/emugbds-update.txt", "/moved", f"/releases/download/v{NEW}/emuGBDS-{NEW}-windows-x64.zip"], "three requests in all")
    told = {(name, value) for _, headers in server.requests for name, value in headers.items() if name not in ("Host", "Connection")}
    expect(told == {("User-Agent", "emuGBDS")} or told == {("User-Agent", "emuGBDS"), ("Accept", "*/*")}, f"which say no more than the program's name: {sorted(told)}")
    server.requests.clear()
    p.start()
    p.window(NEW)
    time.sleep(1.5)
    p.close()
    leftovers = [path.name for path in (p.folder / "emugbds-update").iterdir()]
    expect(not looks() and leftovers == [], f"the next start the same day does not look again, and nothing is left over {leftovers}")

    # The new version is offered the older one, still properly signed.
    look_again(p)
    server.pages = release(*made[OLD], version=OLD)
    p.start(**ACCEPT)
    until("a look", lambda: "/moved" in looks())
    time.sleep(1)
    p.close()
    expect(len(looks()) == 2 and p.says() == f"emuGBDS {NEW} UPDATE TEST", "an older version, although signed, is not installed")

    p = pc("nothing without a yes", release(good, data))
    p.start()
    p.window(OLD)
    until("a look", lambda: "/moved" in looks())
    time.sleep(1.5)
    expect(not any(path.endswith(".zip") for path in looks()) and not (p.folder / "emugbds-update").exists(), "it only looks: nothing is downloaded")
    p.close()
    p.check_old()

    p = pc("download by itself", release(good, data), "update_download=1\n")
    p.start()
    until("the download", lambda: (p.folder / "emugbds-update" / "manifest.txt").exists())
    time.sleep(1.5)
    expect(len(processes(p.folder)) == 1 and not p.journal(), "downloaded, but not installed without a yes")
    p.close()
    p.check_old()

    p = pc("turned off, or playing", release(good, data), "update_check=0\n")
    p.start()
    p.window(OLD)
    time.sleep(1.5)
    p.close()
    ini = p.folder / "emugbds.ini"
    ini.write_text(ini.read_text().replace("update_check=0", "update_check=1"))
    rom = bytearray(0x400)
    rom[0:4] = bytes.fromhex("FEFFFFEA")  # b .
    rom[0xB2] = 0x96
    rom[0xBD] = (-(sum(rom[0xA0:0xBD]) + 0x19)) & 0xFF
    (p.folder / "game.gba").write_bytes(rom)
    p.start(p.folder / "game.gba", "--no-bios-gba")
    until("the game", lambda: [w for w, text in windows(p.folder) if "game" in text])
    time.sleep(2)
    p.close()
    expect(looks() == [], "no request with the setting off, and none during a game")

    p = pc("prerelease", {**release(good, data, latest=False), "/api": json.dumps([
        {"tag_name": "v0.5.1", "body": "\"tag_name\":\"v9.9.9\""}, {"tag_name": f"v{NEW}", "prerelease": True}, {"tag_name": "nonsense"}]).encode()})
    p.start(**ACCEPT)
    p.window(OLD)
    until("a look", looks)
    time.sleep(1)
    expect(looks()[:1] == ["/releases/latest/download/emugbds-update.txt"] and "/api" not in looks(), "a prerelease is not offered to those who did not ask")
    p.close()
    ini = p.folder / "emugbds.ini"
    ini.write_text(ini.read_text().replace("update_prereleases=0", "update_prereleases=1"))
    look_again(p)
    p.start(**ACCEPT)
    p.window(NEW)
    until("the new version cleaned up", lambda: not p.journal())
    p.close()
    expect(p.says() == f"emuGBDS {NEW} UPDATE TEST", "it is installed for those who did")
    p.check_mine()

    p = pc("withdrawn highest tag", {**release(good, data), "/api": b'[{"tag_name":"v0.7.0"}]'}, "update_prereleases=1\n")
    p.start(**ACCEPT)
    p.window(NEW)
    until("stable fallback installed", lambda: not p.journal())
    p.close()
    expect("/releases/download/v0.7.0/emugbds-update.txt" in looks() and
           "/releases/latest/download/emugbds-update.txt" in looks() and p.says() == f"emuGBDS {NEW} UPDATE TEST",
           "a missing withdrawn manifest falls back to the signed stable version")
    p.check_mine()

    pc("damaged download", release(good, data[:-1] + bytes([data[-1] ^ 1]))).fails("thrown away")
    pc("another package", release(good, made["broken"][1])).fails("[update] ")
    pc("download cut short", release(good, cut_short(data))).fails("[update] ")
    pc("package gone", {"/releases/latest/download/emugbds-update.txt": good}).fails("error 404")
    pc("tampered manifest", release(good.replace(b"version=0.6.1", b"version=0.6.2"), data)).fails("not signed by the emuGBDS project")
    first = good.rsplit(b" ", 1)[0]
    pc("only one signature", release(first + b"\n", data)).fails("not signed")
    pc("unsigned manifest", release(good[:good.rindex(b"signature=")], data)).fails("not in a form")
    pc("other version than its tag", {"/api": b'[{"tag_name":"v0.7.0"}]', "/releases/download/v0.7.0/emugbds-update.txt": good}, "update_prereleases=1\n").fails("for another version")
    pc("expired information", release(*made["expired"])).fails("has expired")
    pc("information from the future", release(*made["future"])).fails("from the future")

    p = pc("signed with the recovery key", release(*made["recovery"]))
    p.start(**ACCEPT)
    p.window(NEW)
    until("the new version cleaned up", lambda: not p.journal())
    p.close()
    expect(p.says() == f"emuGBDS {NEW} UPDATE TEST", "it is installed as well")
    p.check_mine()

    p = pc("two keys replaced", release(*made["rotated"]))
    p.start(**ACCEPT)
    p.window(NEW)
    until("the new version cleaned up", lambda: not p.journal())
    p.close()
    expect(p.says() == f"emuGBDS {NEW} UPDATE TEST" and made["rotated"][0].rsplit(b"=", 1)[1].count(b" ") == 2, "three signatures carry an old copy over to the new keys")
    p.check_mine()
    look_again(p)
    server.pages = release(good, data)
    p.start()
    until("a word about it in the log", lambda: "not signed by the emuGBDS project" in p.log())
    p.close()
    expect("not signed by the emuGBDS project" in p.log(), "and from then on the two replaced keys count for nothing")

    p = pc("older information than before", release(good, data))
    ini = p.folder / "emugbds.ini"
    seen = lambda: int(re.search(r"update_seen=(\d+)", ini.read_text()).group(1))
    p.start()
    p.window(OLD)
    until("a look", lambda: "/moved" in looks())
    time.sleep(1)
    p.close()
    newest = seen()
    expect(newest == int(re.search(rb"issued=(\d+)", good).group(1)), "the PC remembers when the information was signed")
    look_again(p)
    server.pages = release(*made["earlier"])
    p.fails("older update information than before")
    expect(seen() == newest, "and still does")
    for path, what in (("/api", "the list hides the new release"), (None, "all information is gone")):
        ini.write_text(ini.read_text().replace("update_prereleases=0", "update_prereleases=1"))
        look_again(p)
        server.pages = {"/api": b"[]", **(release(*made["earlier"]) if path else {})}
        server.requests.clear()
        p.start(**ACCEPT)
        p.window(OLD)
        until("a look", lambda: "/releases/latest/download/emugbds-update.txt" in looks())
        time.sleep(1)
        p.close()
        expect("update_checked=0\n" in ini.read_text() and p.says() == f"emuGBDS {OLD} UPDATE TEST", f"{what}: that is no answer, and the next start asks again")

    pc("new version does not start", release(*made["broken"])).fails("The new version did not start.")

    for name, count, state in (("power cut after two files", 2, None), ("power cut after the last file", len(wanted), None), ("new version dies at its first start", len(wanted), "starting")):
        p = pc(name, release(good, data))
        p.start(EMUGBDS_UPDATE_TEST_STOP=str(count), **ACCEPT)
        until("the cut", lambda: p.journal().startswith("state=applying") and not processes(p.folder))
        expect((p.files() == wanted) if count == len(wanted) else (p.files() not in (p.program, wanted)), "all files are new" if count == len(wanted) else "the files are a mixture")
        p.check_mine()
        if state:
            (p.folder / "emugbds-update" / "journal").write_text(p.journal().replace("state=applying", f"state={state}"), newline="")
        p.start()
        p.window(OLD)
        until("it is undone", lambda: not p.journal())
        p.close()
        expect("was not installed" in p.log(), "it says that the update was not installed")
        p.check_old()
        expect((f"update_skip={NEW}\n" in (p.folder / "emugbds.ini").read_text()) == bool(state), "that version is offered again, unless it was its own fault")

    p = pc("two windows", release(good, data))
    p.start()
    p.window(OLD)
    until("its look", lambda: "/moved" in looks())
    time.sleep(1)
    look_again(p)
    p.start(**ACCEPT)
    until("the download", lambda: (p.folder / "emugbds-update" / "manifest.txt").exists())
    time.sleep(1.5)
    expect(len(processes(p.folder)) == 2 and not p.journal(), "with another window open nothing is replaced")
    p.close()
    p.check_old()

    p = pc("slow server", {"/releases/latest/download/emugbds-update.txt": lambda handler: time.sleep(30)})
    begin = time.monotonic()
    p.start()
    p.window(OLD)
    slow = time.monotonic() - begin
    until("a look", looks)
    left = p.close()
    expect(slow < 5 and left < 3, f"the window is up in {slow:.1f} s and closes in {left:.1f} s while the server says nothing")

    p = pc("endless download", {**release(good, data), f"/releases/download/v{NEW}/emuGBDS-{NEW}-windows-x64.zip": drip})
    begin = time.monotonic()
    p.fails("too slow")
    print(f"    given up after {time.monotonic() - begin:.0f} s", flush=True)

    server.shutdown()
    server.server_close()
    p = pc("offline", {})
    p.start(**ACCEPT)
    p.window(OLD)
    time.sleep(4)
    p.close()
    expect("[update]" not in p.log() and "update_checked=0\n" in (p.folder / "emugbds.ini").read_text(), "not a word, and the next start tries again")
    p.check_old()


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--work", type=Path, help="keep the key, the builds and the folders here (outside the repository)")
    options = parser.parse_args()
    work = (options.work or Path(tempfile.mkdtemp(prefix="emugbds-update-"))).resolve()
    if work == REPO or REPO in work.parents:
        sys.exit("--work must be outside the repository: a key is made there.")
    work.mkdir(parents=True, exist_ok=True)
    root = work / "run"
    try:
        made = prepare(work)
        if root.exists():
            shutil.rmtree(root)
        root.mkdir()
        server = Server(("127.0.0.1", PORT), Handler)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        begin = time.monotonic()
        try:
            scenarios(root, made, server)
        finally:
            for pid in processes(root):
                subprocess.run(["taskkill", "/F", "/PID", str(pid)], capture_output=True)
        print(f"{time.monotonic() - begin:.0f} s. " + ("Everything as it should be." if failures == 0 else f"{failures} check(s) failed."))
    finally:
        if options.work is None:
            shutil.rmtree(work, ignore_errors=True)
    return failures != 0


if __name__ == "__main__":
    from test_processes import contain_children
    contain_children()
    sys.exit(main())
