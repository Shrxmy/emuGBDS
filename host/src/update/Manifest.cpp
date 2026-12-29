#include "emugbds/update/Update.h"

#include "emugbds/frontend/Text.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <memory>
#include <set>
#include <sstream>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#endif

namespace emugbds::update {
namespace {

constexpr std::string_view kHeader = "emugbds-update 1\n"; // also keeps the key's signatures from meaning anything else
constexpr std::string_view kSignature = "signature=";
constexpr uint64_t kMaxPackage = 64u * 1024u * 1024u;
constexpr uint64_t kMaxUnpacked = 256u * 1024u * 1024u;
constexpr size_t kMaxFiles = 64u;
constexpr size_t kMaxSignatures = 8u;
constexpr int64_t kDay = 24 * 60 * 60;
constexpr int64_t kMaxValid = 366 * kDay;

template <typename T>
bool ReadNumber(std::string_view text, T& out) { // digits only, and no leading zero
    const auto [end, result] = std::from_chars(text.data(), text.data() + text.size(), out);
    return result == std::errc{} && end == text.data() + text.size() && text[0] != '-' && (text.size() == 1u || text[0] != '0');
}


bool AllDigits(std::string_view text) {
    return !text.empty() && std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; });
}


bool NameCharacter(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '.' || c == '_';
}


std::string_view Next(std::string_view& rest, char separator) {
    const size_t at = rest.find(separator);
    const std::string_view part = rest.substr(0u, at);
    rest = at == std::string_view::npos ? std::string_view() : rest.substr(at + 1u);
    return part;
}


bool FromHex(std::string_view text, std::vector<uint8_t>& out) {
    out.clear();
    for (size_t i = 0u; i + 1u < text.size(); i += 2u) {
        uint8_t byte = 0u;
        const auto [end, result] = std::from_chars(text.data() + i, text.data() + i + 2u, byte, 16);
        if (result != std::errc{} || end != text.data() + i + 2u) {
            return false;
        }
        out.push_back(byte);
    }
    return text.size() % 2u == 0u;
}


bool IsSha256(std::string_view text) {
    return text.size() == 64u && std::all_of(text.begin(), text.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}


// SHA-256 of `bytes`, raw.
bool Hash(const void* bytes, size_t size, std::array<uint8_t, 32>& out) {
#ifdef _WIN32
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (size > 0xFFFFFFFFu || BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0u) < 0) {
        return false;
    }
    const NTSTATUS status = BCryptHash(algorithm, nullptr, 0u, static_cast<PUCHAR>(const_cast<void*>(bytes)), static_cast<ULONG>(size), out.data(),
        static_cast<ULONG>(out.size()));
    BCryptCloseAlgorithmProvider(algorithm, 0u);
    return status >= 0;
#else
    static_cast<void>(bytes), static_cast<void>(size), static_cast<void>(out);
    return false;
#endif
}


bool SignatureFits(std::string_view text, std::string_view public_key, std::string_view signature_hex) {
    std::vector<uint8_t> key;
    std::vector<uint8_t> signature;
    std::array<uint8_t, 32> hash{};
    if (!FromHex(public_key, key) || key.size() != 64u || !FromHex(signature_hex, signature) || signature.size() != 64u ||
        !Hash(text.data(), text.size(), hash)) {
        return false;
    }
#ifdef _WIN32
    BCRYPT_ECCKEY_BLOB header{BCRYPT_ECDSA_PUBLIC_P256_MAGIC, 32u};
    std::vector<uint8_t> blob(sizeof(header));
    std::copy_n(reinterpret_cast<const uint8_t*>(&header), sizeof(header), blob.begin());
    blob.insert(blob.end(), key.begin(), key.end());
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_KEY_HANDLE handle = nullptr;
    bool fits = BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0u) >= 0;
    fits = fits && BCryptImportKeyPair(algorithm, nullptr, BCRYPT_ECCPUBLIC_BLOB, &handle, blob.data(), static_cast<ULONG>(blob.size()), 0u) >= 0;
    fits = fits && BCryptVerifySignature(handle, nullptr, hash.data(), static_cast<ULONG>(hash.size()), signature.data(),
        static_cast<ULONG>(signature.size()), 0u) == 0;
    if (handle != nullptr) {
        BCryptDestroyKey(handle);
    }
    if (algorithm != nullptr) {
        BCryptCloseAlgorithmProvider(algorithm, 0u);
    }
    return fits;
#else
    return false;
#endif
}

} // namespace

std::optional<Version> ParseVersion(std::string_view text) {
    Version version;
    if (text.size() > 40u) {
        return std::nullopt;
    }
    const size_t dash = text.find('-');
    std::string_view numbers = text.substr(0u, dash);
    if (std::count(numbers.begin(), numbers.end(), '.') != 2) {
        return std::nullopt;
    }
    for (uint32_t& number : version.numbers) {
        if (const std::string_view part = Next(numbers, '.'); !AllDigits(part) || !ReadNumber(part, number)) {
            return std::nullopt;
        }
    }
    if (dash != std::string_view::npos) {
        version.prerelease = text.substr(dash + 1u);
        const std::string dotted = "." + version.prerelease + ".";
        if (!std::all_of(version.prerelease.begin(), version.prerelease.end(), [](char c) { return NameCharacter(c) && c != '_'; }) ||
            dotted.find("..") != std::string::npos) {
            return std::nullopt;
        }
    }
    return version;
}


int Compare(const Version& a, const Version& b) {
    if (a.numbers != b.numbers) {
        return a.numbers < b.numbers ? -1 : 1;
    }
    if (a.prerelease.empty() || b.prerelease.empty()) { // the release comes after its prereleases
        return static_cast<int>(a.prerelease.empty()) - static_cast<int>(b.prerelease.empty());
    }
    std::string_view left = a.prerelease;
    std::string_view right = b.prerelease;
    while (!left.empty() && !right.empty()) {
        const std::string_view x = Next(left, '.');
        const std::string_view y = Next(right, '.');
        const bool numeric = AllDigits(x);
        if (numeric != AllDigits(y)) {
            return numeric ? -1 : 1;
        }
        if (numeric && x.size() != y.size()) {
            return x.size() < y.size() ? -1 : 1;
        }
        if (const int order = x.compare(y); order != 0) {
            return order;
        }
    }
    return static_cast<int>(!left.empty()) - static_cast<int>(!right.empty());
}


bool Newer(std::string_view version, std::string_view than) {
    const std::optional<Version> a = ParseVersion(version);
    const std::optional<Version> b = ParseVersion(than);
    return a && b && Compare(*a, *b) > 0;
}


std::string Sha256(const std::vector<uint8_t>& bytes) {
    std::array<uint8_t, 32> hash{};
    if (!Hash(bytes.data(), bytes.size(), hash)) {
        return {};
    }
    std::string text;
    for (const uint8_t byte : hash) {
        text += "0123456789abcdef"[byte >> 4u];
        text += "0123456789abcdef"[byte & 15u];
    }
    return text;
}


bool AllowedPath(std::string_view path) {
    const auto ends = [](std::string_view name, std::string_view end) {
        return name.size() > end.size() && name.substr(name.size() - end.size()) == end;
    };
    const std::string lower = frontend::Lower(std::string(path));
    std::string_view name = lower;
    const bool license = name.rfind("licenses/", 0u) == 0u;
    if (license) {
        name.remove_prefix(9u);
    }
    if (name.empty() || name.size() > 80u || name[0] == '.' || !std::all_of(name.begin(), name.end(), NameCharacter)) {
        return false; // no other folder, drive, stream or parent can be written with these letters
    }
    return license ? ends(name, ".txt")
        : name == "emugbds.exe" || ends(name, ".dll") || name == "readme.md" || name == "privacy.md" || name == "license" || name == "changelog.md" || name == "third_party_notices.md";
}


bool ReadManifest(const std::string& text, const std::string& public_keys, Manifest& out, std::string& error) {
    const size_t line = text.rfind("\n" + std::string(kSignature));
    if (text.rfind(kHeader, 0u) != 0u || line == std::string::npos) {
        error = "The update information is not in a form this version knows.";
        return false;
    }
    const std::string_view body = std::string_view(text).substr(0u, line + 1u);
    std::string_view signature = std::string_view(text).substr(line + 1u + kSignature.size());
    if (!signature.empty() && signature.back() == '\n') {
        signature.remove_suffix(1u);
    }
    // All signatures cover the exact same bytes, and what counts is how many of our keys signed, not how many signatures
    // there are. More than two let one file satisfy copies from before and after a key was replaced (docs/RELEASING.md).
    std::string_view rest_of_keys = public_keys;
    std::array<std::string_view, 3> keys;
    for (std::string_view& key : keys) {
        key = Next(rest_of_keys, ' ');
    }
    bool approved = false;
    if (rest_of_keys.empty() && std::all_of(keys.begin(), keys.end(), [](std::string_view key) { return key.size() == 128u; }) &&
        keys[0] != keys[1] && keys[1] != keys[2] && keys[0] != keys[2] && signature.size() < kMaxSignatures * 129u) {
        std::array<bool, 3> signed_by{};
        bool whole = true;
        for (bool more = true; more && whole;) {
            more = signature.size() > 128u && signature[128] == ' ';
            const std::string_view one = Next(signature, ' ');
            whole = one.size() == 128u && (more || signature.empty());
            for (size_t i = 0u; i < keys.size() && whole; ++i) {
                signed_by[i] = signed_by[i] || SignatureFits(body, keys[i], one);
            }
        }
        approved = whole && std::count(signed_by.begin(), signed_by.end(), true) >= 2;
    }
    if (!approved) {
        error = "The update information is not signed by the emuGBDS project.";
        return false;
    }
    // From here on it is what the project signed. The checks below are for the project's own mistakes.
    Manifest manifest;
    std::set<std::string> names;
    std::string platform;
    uint64_t unpacked = 0u;
    bool good = true;
    std::string_view rest = body.substr(kHeader.size());
    while (!rest.empty()) {
        std::string_view value = Next(rest, '\n');
        const std::string_view key = Next(value, '=');
        if (key == "platform") {
            platform = value;
        } else if (key == "version") {
            manifest.version = value;
        } else if (key == "issued") {
            good &= AllDigits(value) && ReadNumber(value, manifest.issued);
        } else if (key == "expires") {
            good &= AllDigits(value) && ReadNumber(value, manifest.expires);
        } else if (key == "size") {
            good &= AllDigits(value) && ReadNumber(value, manifest.size);
        } else if (key == "sha256") {
            manifest.sha256 = value;
        } else if (key == "file") {
            PackageFile file;
            file.sha256 = Next(value, ' ');
            const std::string_view size = Next(value, ' ');
            file.path = value;
            good &= IsSha256(file.sha256) && AllDigits(size) && ReadNumber(size, file.size) && file.size > 0u && file.size <= kMaxPackage &&
                AllowedPath(file.path) && names.insert(frontend::Lower(file.path)).second;
            unpacked += good ? file.size : 0u;
            manifest.files.push_back(std::move(file));
        } else if (key == "note") {
            manifest.notes += std::string(value) + "\n";
        } // a later version may have more to say
    }
    good &= platform == "windows-x64" && ParseVersion(manifest.version) && manifest.size > 0u && manifest.size <= kMaxPackage &&
        IsSha256(manifest.sha256) && names.count("emugbds.exe") != 0u && manifest.files.size() <= kMaxFiles && unpacked <= kMaxUnpacked &&
        manifest.issued > 0 && manifest.expires > manifest.issued && manifest.expires - manifest.issued <= kMaxValid;
    if (!good) {
        error = "The update information is incomplete.";
        return false;
    }
    out = std::move(manifest);
    return true;
}


bool Current(const Manifest& manifest, int64_t now, std::string& error) {
    if (now >= manifest.expires) {
        error = "The update information has expired. If the date of this PC is right, look at the release page.";
    } else if (manifest.issued > now + 2 * kDay) { // clocks and time zones are often a little off
        error = "The update information is from the future. Check the date of this PC.";
    } else {
        return true;
    }
    return false;
}

} // namespace emugbds::update
