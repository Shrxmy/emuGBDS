#pragma once

// Updates from the project's GitHub releases. Nothing here is trusted because of where it came from: a release
// carries emugbds-update.txt, signed with two of three keys that only the project has, and that file names the version, the
// time until which it may be believed, and the size and SHA-256 of the package and of every file in it. See docs/RELEASING.md,
// and docs/UPDATE_SECURITY.md for what this does and does not protect from.
//
// Everything the updater writes before an installation is in emugbds-update/ next to the program:
//   manifest.txt, new/   a downloaded and checked version
//   backup/, journal     the files being replaced, and how far that got
//   helper/              a copy of the program, which replaces the files while no window is open

#include "emugbds/core/SaveFile.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace emugbds::update {

struct Version { // "0.6.1", or "0.7.0-beta.1" for a prerelease; ordered as semver.org says
    std::array<uint32_t, 3> numbers{};
    std::string prerelease;
};
std::optional<Version> ParseVersion(std::string_view text);
int Compare(const Version& a, const Version& b); // <0, 0, >0
bool Newer(std::string_view version, std::string_view than);

// Where updates come from and what proves them. Fixed when the program is compiled (BuiltIn.h).
struct Source {
    std::string version;      // of this program
    std::string public_keys;  // ECDSA P-256, X then Y in hex, with spaces between: three, of which two must sign. Empty: this build cannot update itself
    std::string releases_url; // https://github.com/<owner>/<project>/releases
    std::string list_url;     // the same in GitHub's API, for prereleases
};

struct PackageFile {
    std::string path; // in the program's folder
    uint64_t size = 0u;
    std::string sha256;
};
struct Manifest {
    std::string version;
    int64_t issued = 0;  // seconds since 1970
    int64_t expires = 0;
    uint64_t size = 0u; // of the package
    std::string sha256;
    std::vector<PackageFile> files;
    std::string notes; // what is new, one line each

    std::string PackageName() const { return "emuGBDS-" + version + "-windows-x64"; } // also the folder inside the zip
};

std::string Sha256(const std::vector<uint8_t>& bytes); // lower-case hex; empty if Windows refuses
// Only the program's own kind of files, so that no manifest can reach a save, a state, the settings or another folder.
bool AllowedPath(std::string_view path);
// False unless two distinct trusted keys signed the same body and every line makes sense.
bool ReadManifest(const std::string& text, const std::string& public_keys, Manifest& out, std::string& error);
// False if it has expired, or was issued after `now`: whoever delivers it may be holding back a newer one.
bool Current(const Manifest& manifest, int64_t now, std::string& error);

// Shared with the thread that does the work.
struct Progress {
    std::atomic<bool> cancel = false;
    std::atomic<uint64_t> done = 0u; // bytes of the package
};

enum class Found { Nothing, Update, Unreachable, Refused };
struct CheckResult {
    Found found = Found::Nothing;
    Manifest manifest;
    std::string text;  // the manifest as signed
    std::string error; // for Unreachable and Refused
    int64_t seen = 0;  // to be remembered, and passed to the next Check
};
// `seen`: when the newest latest-release manifest this PC has had was issued. An older one is refused.
CheckResult Check(const Source& source, bool prereleases, int64_t seen, Progress& progress);

// Downloads, checks and unpacks into emugbds-update. Nothing outside that folder changes.
bool Download(const Source& source, const CheckResult& update, const std::filesystem::path& install, Progress& progress, std::string& error);
// The version waiting in emugbds-update, with its signature and every file checked again.
std::optional<Manifest> Staged(const Source& source, const std::filesystem::path& install, std::string& error);

// Whether another window of the program in `install` is open: its files cannot be replaced then.
bool OtherWindows(const std::filesystem::path& install);
// Starts the copy that installs the waiting version once this process has ended, or undoes a broken installation.
bool StartHelper(const std::filesystem::path& install, std::string& error);
// What that copy does; it opens the program again at the end. `replaced` is for tests: called after each file.
int RunHelper(const Source& source, unsigned long wait_for, const std::function<void(int)>& replaced = {});
// The two halves of RunHelper's work, without processes. False leaves, or puts back, the files as they were.
bool Install(const Source& source, const std::filesystem::path& install, std::string& error,
    const std::function<void(int)>& replaced = {}, const std::function<bool(const std::string&)>& starts = {});
bool Undo(const std::filesystem::path& install, std::string& error);

// Before the window opens. An update may have just been installed, or have been cut short.
struct Start {
    bool leave = false;         // the helper is at work, and opens the program again
    bool first = false;         // of a new version: call FinishStart once it runs, until it returns true
    std::string notice;
    std::string failed_version; // it did not start here: not to be offered again by itself
};
Start BeginStart(const Source& source, const std::filesystem::path& install, bool after_update, core::FileLock& lock);
bool FinishStart(const std::filesystem::path& install, core::FileLock& lock);

} // namespace emugbds::update
