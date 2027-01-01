"""Checks what PRIVACY.md promises about the network and about other libraries.

    python tools/privacy-check.py [--exe build/Release/emugbds.exe]

The source: only the listed files may use the network or start programs, and only the listed addresses are in it.
The program (with --exe, and SDL2.dll beside it): it loads nothing but what is listed here. This does not prove
that no code misbehaves; it makes a new connection or library something that has to be added to this list on purpose.
"""
import argparse
import re
import struct
import sys
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
MAY = {  # what: (how it is spelled, the files allowed to)
    "the internet": (r"(?i:winhttp|wininet|urlmon|msxml|DnsQuery|getaddrinfo|gethostby)|URLDownload|libcurl", set()),
    "sockets": (r"(?i:winsock|ws2tcpip|ws2_32|wsock32)|WSAStartup|WSASocket|::socket\(", {"inds/UdpWifiLink.cpp"}),
    "other programs": (r"CreateProcess|ShellExecute|SHOpenFolder|WinExec|SDL_OpenURL|SDL_CreateProcess|(?m:^\s*|[;{(=!:]\s*)system\(|\b_w?(system|popen|spawn|exec)[a-z]*\(", {"frontend/WindowsShell.cpp"}),
    "the PC microphone": (r"SDL_OpenAudioDeviceStream\(\s*SDL_AUDIO_DEVICE_DEFAULT_RECORDING|SDL_OpenAudioDevice\(\s*[^,]+,\s*1\s*,", {"frontend/AppInput.cpp"}),
    # SDL's default Vulkan driver loader is part of the graphics API. Named
    # library requests, including SDL_Vulkan_LoadLibrary("a.dll"), still fail.
    "libraries by name, which the check of the program cannot see": (r"(?<!SDL_Vulkan_)LoadLibrary|SDL_Vulkan_LoadLibrary\s*\((?!\s*nullptr\s*\))|LoadPackagedLibrary|LdrLoadDll|SDL_LoadObject|\bGetProcAddress", set()),
    "a service or start-up entry": (r"CreateService|CurrentVersion\\\\Run|schtasks|RegSet|RegCreate", set()),
}
ADDRESSES = {"https://github.com/Shrxmy/emuGBDS/releases"}  # the button in About opens it in the browser
EXE_LIBRARIES = {"sdl3.dll", "kernel32.dll", "user32.dll", "gdi32.dll", "advapi32.dll", "shell32.dll", "ole32.dll", "oleaut32.dll",
                 "dwmapi.dll", "imm32.dll", "opengl32.dll", "setupapi.dll", "version.dll", "winmm.dll", "ws2_32.dll"}
NETWORK_LIBRARIES = {"ws2_32.dll", "wsock32.dll", "winhttp.dll", "wininet.dll", "urlmon.dll"}


def source_problems(root: Path) -> list[str]:
    found = []
    for path in sorted(p for folder in ("src", "include") for p in (root / folder).rglob("*") if p.suffix in (".cpp", ".h")):
        text = path.read_text(encoding="utf-8")
        name = path.relative_to(root).as_posix()
        for what, (pattern, files) in MAY.items():
            if re.search(pattern, text) and not any(name.endswith(file) for file in files):
                found.append(f"{name} uses {what}")
        code = re.sub(r"^\s*//.*$", "", text, flags=re.MULTILINE)
        found += [f"{name} has the address {url}" for url in re.findall(r'"(https?://[^"]*)"', code) if url not in ADDRESSES]
    return found


def imports(path: Path) -> set[str]:
    """The libraries a 64-bit program is linked to, at start or later, from its PE headers."""
    data = path.read_bytes()
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe:pe + 4] != b"PE\0\0" or struct.unpack_from("<H", data, pe + 24)[0] != 0x20B:
        raise ValueError(f"{path} is no 64-bit Windows program")
    count, optional = struct.unpack_from("<H", data, pe + 6)[0], struct.unpack_from("<H", data, pe + 20)[0]
    sections = [struct.unpack_from("<4I", data, pe + 24 + optional + 40 * i + 8) for i in range(count)]

    def at(rva: int) -> int:
        return next(raw + rva - start for size, start, raw_size, raw in ((s[0], s[1], s[2], s[3]) for s in sections)
                    if start <= rva < start + max(size, raw_size))

    names = set()
    for directory, step, name_at in ((1, 20, 12), (13, 32, 4)):  # imports, delayed imports
        rva = struct.unpack_from("<I", data, pe + 24 + 112 + 8 * directory)[0]
        entry = at(rva) if rva else None
        while entry is not None and (name := struct.unpack_from("<I", data, entry + name_at)[0]):
            begin = at(name)
            names.add(data[begin:data.index(b"\0", begin)].decode("ascii").lower())
            entry += step
    return names


def test_itself() -> None:
    """A check that finds nothing should at least find these."""
    with tempfile.TemporaryDirectory() as folder:
        source = Path(folder) / "src" / "new.cpp"
        source.parent.mkdir()
        for line in ('#include <WinHttp.h>', 'GetAddrInfoW(name, 0, 0, &out);', 'gethostbyname(name);', 'WSASocketW(2, 1, 6);', '_wsystem(L"x");', 'system("x");', 'LoadLibraryW(L"x.dll");',
                     'GetProcAddress(library, "send");', 'SDL_Vulkan_LoadLibrary("a.dll");', 'SDL_Vulkan_LoadLibrary(path);', 'RegSetValueExW(key);', 'SDL_OpenAudioDevice(name, 1, &a, &b, 0);', 'auto url = "https://example.com/";',
                     'auto url = "https://github.com/Shrxmy/emuGBDS/releases/latest/download/x.txt";', 'auto url = "http://127.0.0.1:8000/";'):
            source.write_text(line, encoding="utf-8")
            assert len(source_problems(Path(folder))) == 1, f"not found, or twice: {line}"
        source.write_text('SDL_GL_GetProcAddress("glFenceSync"); // https://example.com/', encoding="utf-8")
        assert not source_problems(Path(folder)), "graphics functions are fine"
        for call in ('SDL_Vulkan_LoadLibrary(nullptr);', 'SDL_Vulkan_LoadLibrary( nullptr );'):
            source.write_text(call, encoding="utf-8")
            assert not source_problems(Path(folder)), "the default system Vulkan loader is fine"
        # Files that may do one thing may not do another.
        socket = Path(folder) / "src" / "inds" / "UdpWifiLink.cpp"
        socket.parent.mkdir()
        socket.write_text("WSAStartup(1, &data);", encoding="utf-8")
        assert not source_problems(Path(folder)), "local wireless is fine"
        socket.write_text("WinHttpOpen(L\"x\");", encoding="utf-8")
        assert len(source_problems(Path(folder))) == 1, "a web request is not, anywhere"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--exe", type=Path)
    parser.add_argument("--source", type=Path, default=REPO / "host")
    options = parser.parse_args()
    test_itself()
    problems = source_problems(options.source)
    if options.exe:
        libraries = imports(options.exe)
        print(f"{options.exe.name}: {', '.join(sorted(libraries))}")
        problems += [f"{options.exe.name} is linked to {name}" for name in sorted(libraries - EXE_LIBRARIES)]
        sdl = options.exe.with_name("SDL3.dll")
        if sdl.is_file():
            problems += [f"SDL3.dll is linked to {name}" for name in sorted(imports(sdl) & NETWORK_LIBRARIES)]
    print("\n".join(problems) or "Nothing beyond what PRIVACY.md says.")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
