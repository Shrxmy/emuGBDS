// The updater without a network and without other processes: versions, signatures, and installing into folders made
// for the test. The key is made here and forgotten. tools/update-test.py runs the real thing from end to end.

#include "TestSupport.h"

#include "emugbds/update/Update.h"

#include <ctime>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#endif

namespace emugbds::tests {
namespace {

namespace fs = std::filesystem;

void TestUpdateVersions(TestContext& t) {
    using namespace emugbds::update;
    // semver.org's own example, then ours.
    const std::vector<std::string> rising = {"0.6.0-alpha", "0.6.0-alpha.1", "0.6.0-alpha.beta", "0.6.0-beta", "0.6.0-beta.2", "0.6.0-beta.11",
        "0.6.0-rc.1", "0.6.0", "0.6.1-beta.1", "0.6.1", "0.6.10", "0.10.0", "1.0.0"};
    for (size_t i = 0; i < rising.size(); ++i) {
        for (size_t j = 0; j < rising.size(); ++j) {
            t.Expect(Newer(rising[i], rising[j]) == (i > j), rising[i] + " against " + rising[j]);
        }
    }
    for (const char* bad : {"", "1", "1.2", "1.2.3.4", "v1.2.3", "01.2.3", "1.2.-3", "1.2.3-", "1.2.3-a..b", "1.2.3-a/b", "1.2.3 ", "1.2.99999999999", "1.2.3-\"x"}) {
        t.Expect(!ParseVersion(bad), std::string("not a version: ") + bad);
        t.Expect(!Newer(bad, "0.0.1") && !Newer("9.0.0", bad), "and never newer or older");
    }
}


void TestUpdatePaths(TestContext& t) {
    using emugbds::update::AllowedPath;
    for (const char* good : {"emugbds.exe", "SDL2.dll", "README.md", "PRIVACY.md", "LICENSE", "CHANGELOG.md", "THIRD_PARTY_NOTICES.md", "licenses/imgui-LICENSE.txt"}) {
        t.Expect(AllowedPath(good), std::string("part of the program: ") + good);
    }
    for (const char* bad : {"", "emugbds.ini", "Game.sav", "Game.nds", "Game.gba", "states/x.state", "other.exe", "../emugbds.exe", "licenses/../x.txt",
             "licenses/a/b.txt", "licenses\\x.txt", "C:evil.dll", "C:/evil.dll", "/evil.dll", "..dll", ".dll", "a.dll:stream", "x.dll ", "bios/x.dll",
             "emugbds-update/journal", "licenses/.txt", "licenses/x.sav", "roms/a.txt", "notes.txt"}) {
        t.Expect(!AllowedPath(bad), std::string("not the updater's to touch: ") + bad);
    }
}

#ifdef _WIN32

struct TestKey {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_KEY_HANDLE key = nullptr;
    TestKey() {
        BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0u);
        BCryptGenerateKeyPair(algorithm, &key, 256u, 0u);
        BCryptFinalizeKeyPair(key, 0u);
    }
    ~TestKey() {
        BCryptDestroyKey(key);
        BCryptCloseAlgorithmProvider(algorithm, 0u);
    }
    static std::string Hex(const uint8_t* bytes, size_t size) {
        std::string text;
        for (size_t i = 0; i < size; ++i) {
            text += "0123456789abcdef"[bytes[i] >> 4u];
            text += "0123456789abcdef"[bytes[i] & 15u];
        }
        return text;
    }
    std::string Public() const {
        std::array<uint8_t, sizeof(BCRYPT_ECCKEY_BLOB) + 64u> blob{};
        ULONG size = 0u;
        BCryptExportKey(key, nullptr, BCRYPT_ECCPUBLIC_BLOB, blob.data(), static_cast<ULONG>(blob.size()), &size, 0u);
        return Hex(blob.data() + sizeof(BCRYPT_ECCKEY_BLOB), 64u);
    }
    std::string Sign(const std::string& text) const {
        const std::string hash = emugbds::update::Sha256({text.begin(), text.end()});
        std::array<uint8_t, 32> raw{};
        for (size_t i = 0; i < raw.size(); ++i) {
            raw[i] = static_cast<uint8_t>(std::stoi(hash.substr(i * 2u, 2u), nullptr, 16));
        }
        std::array<uint8_t, 64> signature{};
        ULONG size = 0u;
        BCryptSignHash(key, nullptr, raw.data(), 32u, signature.data(), 64u, &size, 0u);
        return Hex(signature.data(), signature.size());
    }
};

struct Signer {
    TestKey a, b, spare;
    std::string Public() const { return a.Public() + " " + b.Public() + " " + spare.Public(); }
    std::string Sign(const std::string& text) const {
        return text + "signature=" + a.Sign(text) + " " + b.Sign(text) + "\n";
    }
};

std::vector<uint8_t> Text(const std::string& text) { return {text.begin(), text.end()}; }

std::vector<uint8_t> ReadBytes(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

std::string FileLine(const std::string& path, const std::vector<uint8_t>& bytes) {
    return "file=" + emugbds::update::Sha256(bytes) + " " + std::to_string(bytes.size()) + " " + path + "\n";
}

constexpr int64_t kDay = 24 * 60 * 60;

std::string Body(const std::string& version, const std::string& files, int64_t issued = std::time(nullptr) - kDay, int64_t valid = 30 * kDay) {
    return "emugbds-update 1\nplatform=windows-x64\nversion=" + version + "\nissued=" + std::to_string(issued) + "\nexpires=" +
        std::to_string(issued + valid) + "\nsize=1000\nsha256=" + emugbds::update::Sha256({1u}) + "\n" + files +
        "note=First\nnote=Second = 2\nlater=unknown\n";
}


void TestUpdateManifest(TestContext& t) {
    using namespace emugbds::update;
    t.Expect(Sha256(Text("abc")) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "SHA-256 of the standard's example");
    const Signer project;
    const Signer stranger;
    const std::string files = FileLine("emugbds.exe", Text("exe")) + FileLine("SDL2.dll", Text("dll"));
    const std::string good = project.Sign(Body("0.6.1", files));
    Manifest manifest;
    std::string error;
    t.Expect(ReadManifest(good, project.Public(), manifest, error) && manifest.version == "0.6.1" && manifest.size == 1000u && manifest.files.size() == 2u &&
        manifest.files[1].path == "SDL2.dll" && manifest.files[1].size == 3u && manifest.notes == "First\nSecond = 2\n", "a signed manifest reads back: " + error);

    const auto refused = [&](const std::string& text, const std::string& key, const std::string& what) {
        Manifest out;
        out.version = "untouched";
        std::string why;
        t.Expect(!ReadManifest(text, key, out, why) && !why.empty() && out.version == "untouched", what);
    };
    refused(stranger.Sign(Body("0.6.1", files)), project.Public(), "another key's signature is refused");
    refused(good, "", "without a key nothing is accepted");
    refused(good, project.Public().substr(2u), "nor with a broken one");
    refused(Body("0.6.1", files), project.Public(), "an unsigned manifest is refused");
    refused(Body("0.6.1", files) + "signature=\n", project.Public(), "so is an empty signature");
    refused(Body("0.6.1", files) + "signature=" + std::string(128u, '0') + "\n", project.Public(), "and one of zeros");
    refused("", project.Public(), "and an empty file");
    refused(good + "file=x\n", project.Public(), "nothing can follow the signature");
    bool all = true;
    for (size_t i = 0; i < good.size() - 1u; ++i) { // the last line break is not signed and means nothing
        std::string bent = good;
        bent[i] = static_cast<char>(bent[i] ^ 1);
        Manifest out;
        std::string why;
        all &= !ReadManifest(bent, project.Public(), out, why);
        all &= !ReadManifest(good.substr(0u, i), project.Public(), out, why);
    }
    t.Expect(all, "no single changed character and no shortened file gets through");

    // Signed, but wrong: the project's own mistakes must not do harm either.
    refused(project.Sign(Body("0.6", files)), project.Public(), "a bad version is refused");
    refused(project.Sign(Body("0.6.1", FileLine("SDL2.dll", Text("dll")))), project.Public(), "so is a package without the program");
    refused(project.Sign(Body("0.6.1", files + FileLine("emugbds.ini", Text("x")))), project.Public(), "and one that would replace the settings");
    refused(project.Sign(Body("0.6.1", files + FileLine("..\\x.dll", Text("x")))), project.Public(), "or reach out of the folder");
    refused(project.Sign(Body("0.6.1", files + FileLine("sdl2.DLL", Text("x")))), project.Public(), "or name a file twice");
    std::string other = Body("0.6.1", files);
    other.replace(other.find("windows-x64"), 11u, "windows-arm");
    refused(project.Sign(other), project.Public(), "or is for another platform");
    std::string large = Body("0.6.1", files);
    for (int i = 0; i < 5; ++i) { // each of them is allowed
        large += "file=" + Sha256({1u}) + " " + std::to_string(60 * 1024 * 1024) + " " + std::to_string(i) + ".dll\n";
    }
    refused(project.Sign(large), project.Public(), "or would unpack to 300 MB");

    const auto payload = Body("0.6.1", files);
    const auto prefix = payload + "signature=" + project.a.Sign(payload);
    refused(prefix + "\n", project.Public(), "one trusted key cannot approve an update");
    refused(prefix + " " + project.a.Sign(payload) + "\n", project.Public(), "one signer cannot count twice");
    refused(prefix + " " + stranger.a.Sign(payload) + "\n", project.Public(), "both signers must be trusted");
    refused(good, project.a.Public() + " " + project.b.Public() + " " + project.a.Public(), "duplicate pins fail closed");
    t.Expect(ReadManifest(prefix + " " + project.spare.Sign(payload) + "\n", project.Public(), manifest, error),
             "the spare can replace one lost signer");
    // One file for copies from before and after the spare was replaced: each side counts only the keys it knows.
    const auto a = project.a.Sign(payload), b = project.b.Sign(payload), spare = project.spare.Sign(payload), other_key = stranger.a.Sign(payload);
    const auto with = [&](const std::string& signatures) { return payload + "signature=" + signatures + "\n"; };
    const std::string later = project.a.Public() + " " + stranger.a.Public() + " " + stranger.b.Public();
    t.Expect(ReadManifest(with(a + " " + b + " " + other_key), project.Public(), manifest, error) &&
        ReadManifest(with(a + " " + b + " " + other_key), later, manifest, error), "three signatures satisfy the keys before and after a change: " + error);
    refused(with(a + " " + b), later, "but the old pair alone does not satisfy the new keys");
    refused(with(a + " " + a + " " + a), project.Public(), "one key does not add up, however often it signs");
    refused(with(a + " " + other_key + " " + stranger.b.Sign(payload)), project.Public(), "nor do strangers add anything");
    refused(with(a + "  " + b), project.Public(), "signatures have one space between them");
    refused(with(a + " " + b + " "), project.Public(), "and none after them");
    refused(with(a + " " + b + " 00"), project.Public(), "and all of them are whole");
    refused(with(a + " " + b + " " + spare + " " + a + " " + b + " " + spare + " " + a + " " + b + " " + spare), project.Public(), "and there are not endlessly many");
    refused(good, project.Public() + " " + stranger.a.Public(), "a fourth trusted key is a mistake");

    refused(project.Sign(Body("0.6.1", files, 1000, 0)), project.Public(), "information that is never valid is refused");
    refused(project.Sign(Body("0.6.1", files, 1000, 367 * kDay)), project.Public(), "so is a validity of more than a year");
    refused(project.Sign(Body("0.6.1", files, 1000, INT64_MAX - 1000)), project.Public(), "or for ever");
    refused(project.Sign(Body("0.6.1", files, -5)), project.Public(), "or from before 1970");
    std::string undated = Body("0.6.1", files);
    undated.erase(undated.find("expires="), undated.find("size=") - undated.find("expires="));
    refused(project.Sign(undated), project.Public(), "or without an end");
    manifest.issued = 100 * kDay;
    manifest.expires = 130 * kDay;
    t.Expect(Current(manifest, 100 * kDay, error) && Current(manifest, 130 * kDay - 1, error) && Current(manifest, 98 * kDay, error), "it is believed until it expires");
    t.Expect(!Current(manifest, 130 * kDay, error) && error.find("expired") != std::string::npos, "and not from then on");
    t.Expect(!Current(manifest, 98 * kDay - 1, error) && error.find("future") != std::string::npos, "nor on a PC whose clock is days behind it");
}


// A program folder with a player's things in it, and a downloaded update.
struct Place {
    fs::path install;
    Signer signer;
    emugbds::update::Source source;
    std::vector<std::pair<std::string, std::vector<uint8_t>>> before;

    explicit Place(const std::string& name, const std::string& version = "0.6.1") {
        install = MakeTempRoot() / fs::u8path(name + " \xC3\xA9 folder");
        fs::remove_all(install);
        source = {"0.6.0", signer.Public(), "http://127.0.0.1:9/releases", "http://127.0.0.1:9/api"};
        before = {{"emugbds.exe", Text("old exe")}, {"SDL2.dll", Text("old dll")}, {"README.md", Text("old readme")}, {"emugbds.ini", Text("volume=50\n")},
            {"Game.sav", Text("a save")}, {"Game.gba", Text("a rom")}, {"states/Game.state", Text("a state")}, {"bios/gba_bios.bin", Text("a bios")},
            {"licenses/mine.txt", Text("not ours")}, {"notes.txt", Text("the player's own")}};
        for (const auto& [path, bytes] : before) {
            fs::create_directories((install / path).parent_path());
            WriteFile(install / path, bytes);
        }
        Stage(version);
    }
    ~Place() {
        std::error_code error;
        fs::remove_all(install, error);
    }
    void Stage(const std::string& version, int64_t issued = std::time(nullptr) - kDay) const {
        const fs::path root = install / "emugbds-update" / "new" / ("emuGBDS-" + version + "-windows-x64");
        fs::create_directories(root / "licenses");
        std::string files;
        for (const char* path : {"emugbds.exe", "SDL2.dll", "README.md", "licenses/new.txt"}) {
            WriteFile(root / path, Text(std::string("new ") + path));
            files += FileLine(path, Text(std::string("new ") + path));
        }
        WriteFile(install / "emugbds-update" / "manifest.txt", Text(signer.Sign(Body(version, files, issued))));
    }
    std::string At(const std::string& path) const {
        const auto bytes = ReadBytes(install / path);
        return {bytes.begin(), bytes.end()};
    }
    bool Untouched() const {
        return !fs::exists(install / "licenses" / "new.txt") &&
            std::all_of(before.begin(), before.end(), [&](const auto& file) { return ReadBytes(install / file.first) == file.second; });
    }
    bool Updated() const {
        return At("emugbds.exe") == "new emugbds.exe" && At("SDL2.dll") == "new SDL2.dll" && At("README.md") == "new README.md" &&
            At("licenses/new.txt") == "new licenses/new.txt" && std::all_of(before.begin() + 3, before.end(), [&](const auto& file) {
                return ReadBytes(install / file.first) == file.second;
            });
    }
};

struct PowerCut {};


void TestUpdateInstall(TestContext& t) {
    using namespace emugbds::update;
    std::string error;
    {
        Place place("update-good");
        std::string asked;
        t.Expect(Install(place.source, place.install, error, {}, [&](const std::string& version) { asked = version; return true; }) && place.Updated() && asked == "0.6.1",
            "the program's files are replaced and nothing else: " + error);
        emugbds::core::FileLock lock;
        Source next = place.source;
        next.version = "0.6.1";
        const Start start = BeginStart(next, place.install, true, lock);
        t.Expect(start.first && !start.leave && start.notice.empty(), "the new version knows it is new");
        emugbds::core::FileLock other;
        t.Expect(BeginStart(next, place.install, false, other).leave, "a second window waits for the first to have started");
        // A virus scanner has the journal open just then. If it stayed, the next start would take the good version back.
        const HANDLE scanner = CreateFileW((place.install / "emugbds-update" / "journal").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0u, nullptr);
        t.Expect(!FinishStart(place.install, lock) && fs::exists(place.install / "emugbds-update" / "backup"), "a journal in use: not finished yet");
        CloseHandle(scanner);
        t.Expect(FinishStart(place.install, lock), "but at the next try");
        t.Expect(!fs::exists(place.install / "emugbds-update" / "journal") && !fs::exists(place.install / "emugbds-update" / "backup") &&
            !fs::exists(place.install / "emugbds-update" / "new"), "and cleans up after itself");
        const Start again = BeginStart(next, place.install, false, lock);
        t.Expect(!again.first && !again.leave && again.notice.empty() && place.Updated(), "from then on it starts as always");
    }
    { // power cuts after each of the files
        for (int at = 1; at <= 4; ++at) {
            Place place("update-cut");
            try {
                Install(place.source, place.install, error, [at](int count) {
                    if (count == at) {
                        throw PowerCut();
                    }
                });
                t.Expect(false, "the installation was cut short");
            } catch (const PowerCut&) {
            }
            t.Expect(!place.Untouched(), "some files are new");
            t.Expect((place.At("emugbds.exe") == "old exe") == (at < 4), "the program is replaced last");
            WriteFile(place.install / "emugbds.exe.123.tmp", {1u});
            WriteFile(place.install / "emugbds.exe.mine.tmp", {1u});
            t.Expect(Undo(place.install, error) && place.Untouched(), "a cut after file " + std::to_string(at) + " is undone: " + error);
            t.Expect(!fs::exists(place.install / "emugbds.exe.123.tmp") && fs::exists(place.install / "emugbds.exe.mine.tmp"), "half-written files go, others stay");
            t.Expect(Undo(place.install, error) && place.Untouched(), "undoing twice changes nothing");
            emugbds::core::FileLock lock;
            const Start start = BeginStart(place.source, place.install, true, lock);
            t.Expect(!start.first && !start.leave && start.failed_version.empty() && start.notice.find("still have version 0.6.0") != std::string::npos,
                "the old version says what happened");
            t.Expect(BeginStart(place.source, place.install, false, lock).notice.empty(), "once");
        }
    }
    {
        Place place("update-bad-start");
        t.Expect(!Install(place.source, place.install, error, {}, [](const std::string&) { return false; }) && place.Untouched() &&
            error.find("did not start") != std::string::npos, "a new version that does not start is taken back");
        emugbds::core::FileLock lock;
        t.Expect(BeginStart(place.source, place.install, true, lock).failed_version == "0.6.1", "and not offered again by itself, unlike one that was only cut short");
    }
    {
        Place place("update-locked"); // the third file cannot be replaced
        const HANDLE held = CreateFileW((place.install / "README.md").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0u, nullptr);
        t.Expect(!Install(place.source, place.install, error), "a file in use stops the installation");
        CloseHandle(held);
        t.Expect(place.Untouched(), "and the ones before it are put back");
    }
}


void TestUpdateRefusals(TestContext& t) {
    using namespace emugbds::update;
    std::string error;
    const auto refused = [&](Place& place, const std::string& what) {
        t.Expect(!Install(place.source, place.install, error) && !error.empty() && place.Untouched(), what);
    };
    {
        Place place("update-damaged");
        WriteFile(place.install / "emugbds-update/new/emuGBDS-0.6.1-windows-x64/SDL2.dll", Text("new SDL2.dlL"));
        refused(place, "a file changed since the download is refused");
    }
    {
        Place place("update-missing");
        fs::remove(place.install / "emugbds-update/new/emuGBDS-0.6.1-windows-x64/emugbds.exe");
        refused(place, "so is a missing one");
    }
    {
        Place place("update-older", "0.5.1");
        refused(place, "an older version is refused although it is signed");
        place.Stage("0.6.0");
        refused(place, "so is the same one");
        place.Stage("0.6.1", std::time(nullptr) - 31 * kDay);
        refused(place, "so is one that waited until it expired");
        WriteFile(place.install / "emugbds-update/manifest.txt", std::vector<uint8_t>(64u * 1024u + 1u, 'x'));
        refused(place, "so is a manifest of any size");
    }
    {
        Place place("update-stranger");
        const Signer stranger;
        const auto bytes = ReadBytes(place.install / "emugbds-update/manifest.txt");
        const std::string text(bytes.begin(), bytes.end());
        WriteFile(place.install / "emugbds-update/manifest.txt", Text(stranger.Sign(text.substr(0u, text.rfind("signature=")))));
        refused(place, "so is another signature");
        Source none = place.source;
        none.public_keys.clear();
        place.Stage("0.6.1");
        t.Expect(!Install(none, place.install, error) && place.Untouched(), "a build without a key installs nothing");
    }
    { // a journal that somebody wrote by hand cannot reach other files
        Place place("update-journal");
        WriteFile(place.install / "emugbds-update/journal", Text("state=applying\nfrom=0.6.0\nto=0.6.1\nfile=- Game.sav\nfile=- ../other.txt\nfile=- emugbds.ini\nrubbish\n\n"));
        Undo(place.install, error);
        t.Expect(place.Untouched(), "going back only touches the program's files");
    }
    { // damaged backup: the program that is there stays, and it is said
        Place place("update-backup");
        try {
            Install(place.source, place.install, error, [](int count) {
                if (count == 4) throw PowerCut();
            });
            t.Expect(false, "interrupted after replacing the executable");
        } catch (const PowerCut&) {
        }
        WriteFile(place.install / "emugbds-update/backup/emugbds.exe", Text("rubbish"));
        t.Expect(!Undo(place.install, error) && place.At("emugbds.exe") == "new emugbds.exe" && place.At("SDL2.dll") == "old dll", "a damaged backup is not put back");
        emugbds::core::FileLock lock;
        Source next = place.source;
        next.version = "0.6.1";
        const Start failed = BeginStart(next, place.install, true, lock);
        t.Expect(failed.notice.find("Move the emugbds-update") != std::string::npos, "explain how to avoid a rollback loop");
        lock.Release();
        fs::rename(place.install / "emugbds-update", place.install / "quarantined");
        for (const char* path : {"emugbds.exe", "SDL2.dll", "README.md", "licenses/new.txt"}) {
            WriteFile(place.install / path, Text(std::string("new ") + path));
        }
        const Start recovered = BeginStart(next, place.install, false, lock);
        t.Expect(!recovered.leave && recovered.notice.empty() && place.Updated(), "a fresh extraction starts and preserves user files");
    }
    { // a folder that is really somewhere else
        Place place("update-link");
        const fs::path outside = MakeTempRoot() / "update-outside";
        fs::remove_all(outside);
        fs::create_directories(outside);
        WriteFile(outside / "new.txt", Text("elsewhere"));
        fs::remove_all(place.install / "licenses");
        const std::string make = "mklink /J \"" + (place.install / "licenses").string() + "\" \"" + outside.string() + "\" >nul";
        if (std::system(make.c_str()) == 0) {
            t.Expect(!Install(place.source, place.install, error) && place.At("emugbds.exe") == "old exe" && ReadBytes(outside / "new.txt") == Text("elsewhere"),
                "nothing is written through a junction");
            fs::remove(place.install / "licenses");
        } else {
            t.Expect(false, "the junction for the test could be made");
        }
        fs::remove_all(outside);
    }
}


void TestUpdateOffline(TestContext& t) {
    using namespace emugbds::update;
    const Signer signer;
    Source source{"0.6.0", signer.Public(), "http://127.0.0.1:9/releases", "http://127.0.0.1:9/api"}; // nobody listens there
    Progress progress;
    t.Expect(Check(source, false, 0, progress).found == Found::Unreachable && Check(source, true, 5, progress).found == Found::Unreachable, "no server: unreachable, not an error");
    source.releases_url = "http://example.com/releases";
    t.Expect(Check(source, false, 0, progress).found == Found::Unreachable, "nothing is fetched from elsewhere without TLS");
    source.public_keys.clear();
    t.Expect(Check(source, false, 0, progress).found == Found::Refused, "a build without a key does not even look");
}

#endif

} // namespace

std::vector<NamedTest> UpdateTests() {
    return {
        {"update_versions", &TestUpdateVersions},
        {"update_paths", &TestUpdatePaths},
#ifdef _WIN32
        {"update_manifest", &TestUpdateManifest},
        {"update_install", &TestUpdateInstall},
        {"update_refusals", &TestUpdateRefusals},
        {"update_offline", &TestUpdateOffline},
#endif
    };
}

} // namespace emugbds::tests
