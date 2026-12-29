#include "emugbds/update/Update.h"

#include "Files.h"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <memory>
#include <system_error>
#include <thread>

#ifdef _WIN32
#include <winhttp.h>
#endif

namespace emugbds::update {
namespace {

constexpr const char* kManifestName = "emugbds-update.txt";
constexpr size_t kMaxManifest = 64u * 1024u;
constexpr size_t kMaxList = 8u * 1024u * 1024u;
constexpr uint64_t kSlowest = 8u * 1024u; // bytes per second on average, after the first half minute

enum class Got { Everything, NotFound, Failed };

#ifdef _WIN32
struct CloseInternet {
    void operator()(void* handle) const { WinHttpCloseHandle(handle); }
};
using Internet = std::unique_ptr<void, CloseInternet>;

// GET, following redirects. Windows checks the certificates and uses the proxy the user has set. The request says
// "emuGBDS" and nothing else about the program, the PC or the user.
Got Fetch(const std::string& url, uint64_t limit, Progress& progress, bool count, std::vector<uint8_t>& out, std::string& error) {
    const auto begin = std::chrono::steady_clock::now();
    error = "The server cannot be reached.";
    const std::wstring wide(url.begin(), url.end()); // ASCII
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = parts.dwUrlPathLength = parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(wide.c_str(), 0u, 0u, &parts)) {
        return Got::Failed;
    }
    const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    const std::wstring path = std::wstring(parts.lpszUrlPath, parts.dwUrlPathLength) + std::wstring(parts.lpszExtraInfo, parts.dwExtraInfoLength);
    const bool secure = parts.nScheme == INTERNET_SCHEME_HTTPS;
    if (!secure && host != L"127.0.0.1") { // the tests' server
        return Got::Failed;
    }
    const Internet session(WinHttpOpen(L"emuGBDS", secure ? WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY : WINHTTP_ACCESS_TYPE_NO_PROXY, nullptr, nullptr, 0u));
    if (!session) {
        return Got::Failed;
    }
    WinHttpSetTimeouts(session.get(), 10000, 10000, 15000, 15000);
    const Internet connection(WinHttpConnect(session.get(), host.c_str(), parts.nPort, 0u));
    const Internet request(connection ? WinHttpOpenRequest(connection.get(), L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES, secure ? WINHTTP_FLAG_SECURE : 0u) : nullptr);
    if (!request) {
        return Got::Failed;
    }
    DWORD off = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
    WinHttpSetOption(request.get(), WINHTTP_OPTION_DISABLE_FEATURE, &off, sizeof(off));
    if (!WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0u, WINHTTP_NO_REQUEST_DATA, 0u, 0u, 0u) ||
        !WinHttpReceiveResponse(request.get(), nullptr)) {
        return Got::Failed;
    }
    DWORD status = 0u;
    DWORD size = sizeof(status);
    WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &size,
        WINHTTP_NO_HEADER_INDEX);
    if (status != HTTP_STATUS_OK) {
        error = "The server answered with error " + std::to_string(status) + ".";
        return status == HTTP_STATUS_NOT_FOUND ? Got::NotFound : Got::Failed;
    }
    out.clear();
    std::vector<uint8_t> chunk(64u * 1024u);
    while (!progress.cancel) {
        // Asking first: a read waits for the whole chunk, and every single byte that comes would start its timeout again.
        DWORD read = 0u;
        if (!WinHttpQueryDataAvailable(request.get(), &read) ||
            (read != 0u && !WinHttpReadData(request.get(), chunk.data(), std::min(read, static_cast<DWORD>(chunk.size())), &read))) {
            error = "The connection was lost.";
            return Got::Failed;
        }
        if (read == 0u) {
            error.clear();
            return Got::Everything; // or cut short: whoever asked checks the size or the signature
        }
        if (out.size() + read > limit) {
            error = "The server sent more than expected.";
            return Got::Failed;
        }
        const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - begin).count();
        if (seconds >= 30 && (out.size() + read) / static_cast<uint64_t>(seconds) < kSlowest) {
            error = "The server is too slow.";
            return Got::Failed;
        }
        out.insert(out.end(), chunk.begin(), chunk.begin() + read);
        if (count) {
            progress.done = out.size();
        }
    }
    error = "Cancelled.";
    return Got::Failed;
}
#else
Got Fetch(const std::string&, uint64_t, Progress&, bool, std::vector<uint8_t>&, std::string& error) {
    error = "Updates are only available on Windows.";
    return Got::Failed;
}
#endif

// The highest version among the releases in GitHub's answer. A quote inside a JSON string is written \", so
// "tag_name" with bare quotes is always the field. It is only a hint: the signed manifest has to agree.
std::string HighestTag(const std::string& json) {
    constexpr std::string_view kField = "\"tag_name\"";
    std::string best;
    for (size_t at = json.find(kField); at != std::string::npos; at = json.find(kField, at + 1u)) {
        const size_t begin = json.find_first_not_of(" :", at + kField.size());
        if (begin == std::string::npos || json[begin] != '"') {
            continue;
        }
        const size_t end = json.find('"', begin + 1u);
        const std::string tag = json.substr(begin + 1u, end == std::string::npos ? end : end - begin - 1u);
        if (tag.size() > 1u && tag[0] == 'v' && ParseVersion(tag.substr(1u)) && (best.empty() || Newer(tag.substr(1u), best))) {
            best = tag.substr(1u);
        }
    }
    return best;
}


// Unpacks the listed files with the tar that comes with Windows (libarchive). It runs inside `folder` and only sees
// plain names, because it does not get along with every letter a Windows path may have.
bool Unpack(const std::filesystem::path& folder, const Manifest& manifest, Progress& progress, std::string& error) {
#ifdef _WIN32
    std::wstring system(MAX_PATH, L'\0');
    system.resize(GetSystemDirectoryW(system.data(), static_cast<UINT>(system.size())));
    std::string arguments = "-xf package.zip -C new";
    for (const PackageFile& file : manifest.files) {
        arguments += " " + manifest.PackageName() + "/" + file.path;
    }
    const files::Process tar(std::filesystem::path(system) / "tar.exe", arguments, folder, CREATE_NO_WINDOW);
    for (int waited = 0; tar && waited < 1200 && !progress.cancel; ++waited) {
        if (tar.Ended(100u)) {
            if (tar.ExitCode() == 0u) {
                return true;
            }
            break;
        }
    }
    tar.Kill();
#else
    static_cast<void>(folder), static_cast<void>(manifest), static_cast<void>(progress);
#endif
    error = "The download could not be unpacked.";
    return false;
}

} // namespace

CheckResult Check(const Source& source, bool prereleases, int64_t seen, Progress& progress) {
    CheckResult result;
    result.seen = seen;
    if (source.public_keys.empty()) {
        result.found = Found::Refused;
        result.error = "This build has no key to check updates with.";
        return result;
    }
    std::vector<uint8_t> bytes;
    std::string version; // empty: whatever GitHub calls the latest release, which is never a prerelease
    Got got = Got::NotFound;
    if (prereleases) {
        if (Fetch(source.list_url, kMaxList, progress, false, bytes, result.error) != Got::Everything) {
            result.found = Found::Unreachable;
            return result;
        }
        version = HighestTag(std::string(bytes.begin(), bytes.end()));
        if (Newer(version, source.version)) {
            got = Fetch(source.releases_url + "/download/v" + version + "/" + kManifestName, kMaxManifest, progress, false, bytes, result.error);
        }
    }
    if (got == Got::NotFound) { // no prerelease wanted or listed (nobody signs that list), or it cannot be installed this way
        version.clear();
        got = Fetch(source.releases_url + "/latest/download/" + kManifestName, kMaxManifest, progress, false, bytes, result.error);
    }
    if (got == Got::NotFound && seen == 0) {
        result.error.clear();
        return result;
    }
    if (got != Got::Everything) { // or it has been there before, and is gone
        result.found = Found::Unreachable;
        return result;
    }
    result.error.clear();
    result.text.assign(bytes.begin(), bytes.end());
    if (!ReadManifest(result.text, source.public_keys, result.manifest, result.error) || !Current(result.manifest, std::time(nullptr), result.error)) {
        result.found = Found::Refused;
    } else if (version.empty() && result.manifest.issued < seen) {
        result.found = Found::Refused;
        result.error = "The server sent older update information than before.";
    } else if (!version.empty() && result.manifest.version != version) {
        result.found = Found::Refused;
        result.error = "The update information is for another version.";
    } else if (Newer(result.manifest.version, source.version) &&
        (prereleases || ParseVersion(result.manifest.version)->prerelease.empty())) {
        result.found = Found::Update;
    }
    if (version.empty() && result.found != Found::Refused) {
        result.seen = result.manifest.issued;
    }
    return result;
}


bool Download(const Source& source, const CheckResult& update, const std::filesystem::path& install, Progress& progress, std::string& error) {
    const std::filesystem::path folder = files::Folder(install);
    std::error_code problem;
    std::filesystem::create_directory(folder, problem);
    std::string why;
    if (files::IsLink(folder) || !core::WriteFileReplacing(folder / "test", {1u}, why)) {
        error = "The folder of emuGBDS cannot be written to. Download the new version from the release page instead.";
        return false;
    }
    std::filesystem::remove(folder / "test", problem);
    core::FileLock lock; // against another window, and a cancelled download that has not noticed yet
    if (!files::Lock(lock, folder / "download.lock", 20, &progress.cancel)) {
        error = "Another emuGBDS window is downloading.";
        return false;
    }
    std::vector<uint8_t> bytes;
    if (core::ReadWholeFile(folder / "manifest.txt", bytes, why) && std::string(bytes.begin(), bytes.end()) == update.text && Staged(source, install, why)) {
        return true; // downloaded before
    }
    files::Clean(install);
    const Manifest& manifest = update.manifest;
    uint64_t needed = manifest.size;
    for (const PackageFile& file : manifest.files) {
        needed += 2u * file.size; // the new file, and the old one in the backup
    }
    if (const std::filesystem::space_info space = std::filesystem::space(folder, problem); !problem && space.available < needed) {
        error = "There is not enough free space for the update: it takes " + std::to_string(needed / 1024u / 1024u + 1u) + " MB.";
        return false;
    }
    if (Fetch(source.releases_url + "/download/v" + manifest.version + "/" + manifest.PackageName() + ".zip", manifest.size, progress, true, bytes, error) != Got::Everything) {
        return false;
    }
    if (bytes.size() != manifest.size || Sha256(bytes) != manifest.sha256) {
        error = "The download is damaged or not the file that was signed, so it was thrown away.";
        return false;
    }
    std::filesystem::create_directory(folder / "new", problem);
    // manifest.txt comes last: with it, everything is there.
    const bool ready = core::WriteFileReplacing(folder / "package.zip", bytes, error) && Unpack(folder, manifest, progress, error) &&
        core::WriteFileReplacing(folder / "manifest.txt", {update.text.begin(), update.text.end()}, error) && Staged(source, install, error) && !progress.cancel;
    std::filesystem::remove(folder / "package.zip", problem);
    if (!ready) {
        files::Clean(install);
    }
    return ready;
}


std::optional<Manifest> Staged(const Source& source, const std::filesystem::path& install, std::string& error) {
    const std::filesystem::path folder = files::Folder(install);
    std::vector<uint8_t> bytes;
    Manifest manifest;
    if (!core::ReadWholeFile(folder / "manifest.txt", bytes, error, 1u, kMaxManifest) ||
        !ReadManifest(std::string(bytes.begin(), bytes.end()), source.public_keys, manifest, error) || !Current(manifest, std::time(nullptr), error)) {
        return std::nullopt;
    }
    if (!Newer(manifest.version, source.version)) {
        error = "The downloaded version is not newer than this one.";
        return std::nullopt;
    }
    for (const PackageFile& file : manifest.files) {
        if (!core::ReadWholeFile(folder / "new" / manifest.PackageName() / file.path, bytes, error, 1u, static_cast<size_t>(file.size))) {
            return std::nullopt;
        }
        if (bytes.size() != file.size || Sha256(bytes) != file.sha256) {
            error = "The downloaded " + file.path + " is damaged.";
            return std::nullopt;
        }
    }
    return manifest;
}

} // namespace emugbds::update
