#include "emugbds/update/Update.h"

#include "Files.h"

#include "emugbds/frontend/Text.h"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <sstream>
#include <system_error>
#include <thread>

#ifdef _WIN32
#include <tlhelp32.h>
#endif

namespace emugbds::update {
namespace files {

bool IsLink(const std::filesystem::path& path) {
    std::error_code error;
    const std::filesystem::file_type type = std::filesystem::symlink_status(path, error).type();
#ifdef _WIN32
    return type == std::filesystem::file_type::symlink || type == std::filesystem::file_type::junction;
#else
    return type == std::filesystem::file_type::symlink;
#endif
}


void Clean(const std::filesystem::path& install) {
    if (IsLink(Folder(install))) {
        return;
    }
    for (const char* name : {"manifest.txt", "package.zip", "new", "backup", "helper"}) {
        std::error_code ignored;
        std::filesystem::remove_all(Folder(install) / name, ignored); // of a link, only the link
    }
}


bool Lock(core::FileLock& lock, const std::filesystem::path& path, int seconds, const std::atomic<bool>* cancel) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (!lock.Acquire(path)) {
        if (std::chrono::steady_clock::now() >= end || (cancel != nullptr && *cancel)) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return true;
}


#ifdef _WIN32
Process::Process(const std::filesystem::path& program, const std::string& arguments, const std::filesystem::path& directory, DWORD flags, bool output) {
    HANDLE write = nullptr;
    STARTUPINFOW info{};
    info.cb = sizeof(info);
    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    if (output && CreatePipe(&read_, &write, &inherit, 16384u)) {
        SetHandleInformation(read_, HANDLE_FLAG_INHERIT, 0u);
        info.dwFlags = STARTF_USESTDHANDLES;
        info.hStdOutput = info.hStdError = write;
    }
    std::wstring line = L"\"" + program.wstring() + L"\" " + std::wstring(arguments.begin(), arguments.end());
    PROCESS_INFORMATION started{};
    if (CreateProcessW(program.c_str(), line.data(), nullptr, nullptr, output ? TRUE : FALSE, flags, nullptr,
            directory.empty() ? nullptr : directory.c_str(), &info, &started)) {
        CloseHandle(started.hThread);
        process_ = started.hProcess;
    }
    if (write != nullptr) {
        CloseHandle(write);
    }
}


Process::~Process() {
    for (const HANDLE handle : {process_, read_}) {
        if (handle != nullptr) {
            CloseHandle(handle);
        }
    }
}


DWORD Process::ExitCode() const {
    DWORD code = 1u;
    GetExitCodeProcess(process_, &code);
    return code;
}


void Process::Kill() const {
    if (process_ != nullptr && !Ended(0u)) {
        TerminateProcess(process_, 1u);
        Ended(5000u);
    }
}


std::string Process::Output() const {
    std::string text(4096u, '\0');
    DWORD size = 0u;
    if (!ReadFile(read_, text.data(), static_cast<DWORD>(text.size()), &size, nullptr)) {
        size = 0u;
    }
    text.resize(size);
    return text;
}
#endif

} // namespace files

namespace {

constexpr const char* kProgram = "emugbds.exe";

// How far an installation got. The program that reads this may be older or newer than the one that wrote it, so
// the form cannot change.
struct Journal {
    struct Entry {
        std::string sha256; // of the file before the update; "-": there was none
        std::string path;
    };
    std::string state; // applying -> installed -> starting -> (no journal); or undone
    std::string from;
    std::string to;
    std::string reason;
    bool broken = false; // undone because the new version did not start, not because something got in the way
    std::vector<Entry> files;
};

std::filesystem::path JournalPath(const std::filesystem::path& install) { return files::Folder(install) / "journal"; }

std::optional<Journal> ReadJournal(const std::filesystem::path& install) {
    std::vector<uint8_t> bytes;
    std::string error;
    if (files::IsLink(files::Folder(install)) || !core::ReadWholeFile(JournalPath(install), bytes, error)) {
        return std::nullopt;
    }
    Journal journal;
    std::istringstream input(std::string(bytes.begin(), bytes.end()));
    for (std::string line; std::getline(input, line);) {
        const size_t equals = std::min(line.find('='), line.size() - 1u);
        const std::string key = line.substr(0u, equals);
        const std::string value = line.substr(equals + 1u);
        if (key == "state") {
            journal.state = value;
        } else if (key == "from") {
            journal.from = value;
        } else if (key == "to") {
            journal.to = value;
        } else if (key == "reason") {
            journal.reason = value;
        } else if (key == "broken") {
            journal.broken = value == "1";
        } else if (key == "file") {
            const size_t space = std::min(value.find(' '), value.size());
            if (space + 1u < value.size() && AllowedPath(value.substr(space + 1u))) { // the journal is only a file, too
                journal.files.push_back({value.substr(0u, space), value.substr(space + 1u)});
            }
        }
    }
    return journal;
}


// One step for whoever looks: the old file or the new one, never half of it. A virus scanner may hold it for a moment.
bool Replace(const std::filesystem::path& target, const std::vector<uint8_t>& bytes, std::string& error) {
    if (files::IsLink(target) || files::IsLink(target.parent_path())) {
        error = target.u8string() + " is a link to somewhere else.";
        return false;
    }
    std::error_code ignored;
    std::filesystem::create_directory(target.parent_path(), ignored);
    for (int attempt = 0; attempt < 10; ++attempt) {
        if (core::WriteFileReplacing(target, bytes, error)) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    return false;
}


bool WriteJournal(const std::filesystem::path& install, const Journal& journal, std::string& error) {
    std::string text = "state=" + journal.state + "\nfrom=" + journal.from + "\nto=" + journal.to + "\nreason=" + journal.reason + "\nbroken=" + (journal.broken ? "1" : "0") + "\n";
    for (const Journal::Entry& file : journal.files) {
        text += "file=" + file.sha256 + " " + file.path + "\n";
    }
    return Replace(JournalPath(install), {text.begin(), text.end()}, error);
}


bool RemoveJournal(const std::filesystem::path& install) {
    std::error_code error;
    std::filesystem::remove(JournalPath(install), error);
    return !error;
}


// <target>.<process>.tmp, which WriteFileReplacing leaves when the power goes.
void RemoveTemporaries(const std::filesystem::path& target) {
    const std::string begin = frontend::Lower(target.filename().u8string()) + ".";
    std::vector<std::filesystem::path> found;
    std::error_code error;
    for (std::filesystem::directory_iterator it(target.parent_path(), error), end; !error && it != end; it.increment(error)) {
        const std::string name = frontend::Lower(it->path().filename().u8string());
        if (name.size() > begin.size() + 4u && name.rfind(begin, 0u) == 0u && name.substr(name.size() - 4u) == ".tmp" &&
            std::all_of(name.begin() + static_cast<std::ptrdiff_t>(begin.size()), name.end() - 4, [](char c) { return c >= '0' && c <= '9'; })) {
            found.push_back(it->path());
        }
    }
    for (const std::filesystem::path& path : found) {
        std::filesystem::remove(path, error);
    }
}


#ifdef _WIN32
// Whether the installed program gets as far as saying its version: it is whole, and Windows finds its DLLs.
bool Starts(const std::filesystem::path& install, const std::string& version) {
    const UINT mode = SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX); // for the program as well: no dialog about a bad DLL
    const files::Process program(install / kProgram, "--version", install, CREATE_NO_WINDOW, true);
    SetErrorMode(mode);
    if (!program || !program.Ended(30000u)) {
        program.Kill();
        return false;
    }
    const std::string said = program.Output();
    const std::string expected = "emuGBDS " + version;
    return program.ExitCode() == 0u && said.rfind(expected, 0u) == 0u && said.size() > expected.size() && std::isspace(static_cast<unsigned char>(said[expected.size()]));
}


// Nothing runs the program any more, so its file can be replaced.
bool WaitUntilClosed(const std::filesystem::path& program) {
    for (int attempt = 0; attempt < 150; ++attempt) {
        const HANDLE file = CreateFileW(program.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0u, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            CloseHandle(file);
            return true;
        }
        if (GetLastError() == ERROR_FILE_NOT_FOUND) {
            return true;
        }
        Sleep(200u);
    }
    return false;
}


std::filesystem::path ProgramPath(HANDLE process) {
    std::wstring path(32768u, L'\0');
    DWORD size = static_cast<DWORD>(path.size());
    path.resize(QueryFullProcessImageNameW(process, 0u, path.data(), &size) ? size : 0u);
    return path;
}
#endif

} // namespace

bool Undo(const std::filesystem::path& install, std::string& error) {
    std::optional<Journal> journal = ReadJournal(install);
    if (!journal) {
        error = "There is no record of an update.";
        return false;
    }
    bool good = true;
    for (const Journal::Entry& file : journal->files) {
        const std::filesystem::path target = install / file.path;
        std::vector<uint8_t> bytes;
        std::string why;
        if (file.sha256 == "-") {
            std::error_code problem;
            if (!files::IsLink(target.parent_path())) {
                std::filesystem::remove(target, problem);
            }
            if (problem) {
                good = false;
                error = "Could not remove " + target.u8string() + ".";
            }
        } else if (core::ReadWholeFile(target, bytes, why) && Sha256(bytes) == file.sha256) {
            // not replaced yet
        } else if (!core::ReadWholeFile(files::Folder(install) / "backup" / file.path, bytes, why) || Sha256(bytes) != file.sha256) {
            good = false;
            error = "The copy of " + file.path + " is damaged.";
        } else {
            good &= Replace(target, bytes, error);
        }
        RemoveTemporaries(target);
    }
    if (!good) {
        return false; // the journal stays: it is tried again at the next start
    }
    journal->state = "undone";
    return WriteJournal(install, *journal, error);
}


bool Install(const Source& source, const std::filesystem::path& install, std::string& error, const std::function<void(int)>& replaced,
    const std::function<bool(const std::string&)>& starts) {
    const std::filesystem::path folder = files::Folder(install);
    const std::optional<Manifest> manifest = files::IsLink(folder) ? std::nullopt : Staged(source, install, error);
    Journal journal{"undone", source.version, manifest ? manifest->version : "", "", false, {}};
    std::string ignored;
    const auto fail = [&] {
        journal.files.clear();
        journal.reason = error;
        WriteJournal(install, journal, ignored);
        return false;
    };
    if (!manifest) {
        return fail();
    }
    // The program itself goes last. Until then the old one starts, sees the journal and undoes the rest.
    std::vector<PackageFile> order = manifest->files;
    std::stable_partition(order.begin(), order.end(), [](const PackageFile& file) { return frontend::Lower(file.path) != kProgram; });

    std::error_code problem;
    std::filesystem::remove_all(folder / "backup", problem);
    std::filesystem::create_directories(folder / "backup" / "licenses", problem);
    for (const PackageFile& file : order) {
        const std::filesystem::path target = install / file.path;
        std::vector<uint8_t> bytes;
        const bool exists = std::filesystem::exists(std::filesystem::symlink_status(target, problem));
        if (files::IsLink(target) || files::IsLink(target.parent_path())) {
            error = target.u8string() + " is a link to somewhere else.";
            return fail();
        }
        if (exists && (!core::ReadWholeFile(target, bytes, error) || !core::WriteFileReplacing(folder / "backup" / file.path, bytes, error))) {
            return fail();
        }
        journal.files.push_back({exists ? Sha256(bytes) : "-", file.path});
    }
    journal.state = "applying";
    if (!WriteJournal(install, journal, error)) {
        return fail();
    }

    bool good = true;
    int count = 0;
    for (const PackageFile& file : order) {
        std::vector<uint8_t> bytes; // hashed again: this is the copy that gets written
        good = core::ReadWholeFile(folder / "new" / manifest->PackageName() / file.path, bytes, error);
        if (good && Sha256(bytes) != file.sha256) {
            error = "The downloaded " + file.path + " is damaged.";
            good = false;
        }
        good = good && Replace(install / file.path, bytes, error);
        if (!good) {
            break;
        }
        if (replaced) {
            replaced(++count);
        }
    }
    if (good && starts && !starts(manifest->version)) {
        error = "The new version did not start.";
        journal.broken = true;
        good = false;
    }
    if (good) {
        journal.state = "installed";
        good = WriteJournal(install, journal, error);
    }
    if (good) {
        return true;
    }
    journal.state = "applying";
    journal.reason = error;
    WriteJournal(install, journal, ignored);
    std::string undo_error;
    if (!Undo(install, undo_error)) {
        error += " Going back failed as well: " + undo_error;
    }
    return false;
}


#ifdef _WIN32
bool OtherWindows(const std::filesystem::path& install) {
    const HANDLE list = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0u);
    if (list == INVALID_HANDLE_VALUE) {
        return false; // the helper finds out as well
    }
    bool found = false;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL more = Process32FirstW(list, &entry); more && !found; more = Process32NextW(list, &entry)) {
        if (entry.th32ProcessID == GetCurrentProcessId() || _wcsicmp(entry.szExeFile, std::filesystem::path(kProgram).c_str()) != 0) {
            continue;
        }
        if (const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID)) {
            std::error_code error;
            found = std::filesystem::equivalent(ProgramPath(process), install / kProgram, error);
            CloseHandle(process);
        }
    }
    CloseHandle(list);
    return found;
}


bool StartHelper(const std::filesystem::path& install, std::string& error) {
    const std::filesystem::path helper = files::Folder(install) / "helper";
    std::error_code problem;
    std::filesystem::create_directory(helper, problem);
    if (files::IsLink(files::Folder(install)) || files::IsLink(helper)) {
        error = "The updater's folder is a link to somewhere else.";
        return false;
    }
    std::filesystem::copy_file(install / kProgram, helper / kProgram, std::filesystem::copy_options::overwrite_existing, problem);
    if (!problem && std::filesystem::exists(install / "SDL2.dll", problem)) {
        std::filesystem::copy_file(install / "SDL2.dll", helper / "SDL2.dll", std::filesystem::copy_options::overwrite_existing, problem);
    }
    // In the same working directory: a bios folder may be found there.
    if (problem || !files::Process(helper / kProgram, "--update-helper " + std::to_string(GetCurrentProcessId()), {}, CREATE_NO_WINDOW)) {
        error = "The updater could not be started" + (problem ? ": " + problem.message() : std::string("."));
        return false;
    }
    return true;
}


int RunHelper(const Source& source, unsigned long wait_for, const std::function<void(int)>& replaced) {
    // <install>/emugbds-update/helper/emugbds.exe, and nothing anywhere else
    const std::filesystem::path self = ProgramPath(GetCurrentProcess());
    const std::filesystem::path install = self.parent_path().parent_path().parent_path();
    if (self.parent_path() != files::Folder(install) / "helper") {
        std::cerr << "This is started by the updater.\n";
        return 1;
    }
    if (const HANDLE parent = OpenProcess(SYNCHRONIZE, FALSE, wait_for)) {
        const DWORD ended = WaitForSingleObject(parent, 60000u);
        CloseHandle(parent);
        if (ended != WAIT_OBJECT_0) {
            std::cerr << "[update] the window did not close\n";
            return 1;
        }
    }
    int result = 0;
    {
        core::FileLock lock;
        if (!files::Lock(lock, files::Folder(install) / "lock", 10)) {
            return 1; // another helper is at it
        }
        std::string error;
        std::optional<Journal> journal = ReadJournal(install);
        const bool undo = journal && (journal->state == "applying" || journal->state == "starting");
        bool good = WaitUntilClosed(install / kProgram);
        if (!good) {
            error = "Another emuGBDS window was open.";
            if (!undo) {
                WriteJournal(install, {"undone", source.version, "", error, false, {}}, error);
            }
        } else if (undo) {
            journal->broken |= journal->state == "starting";
            journal->reason = journal->broken ? "It did not start." : journal->reason.empty() ? "It was interrupted." : journal->reason;
            good = WriteJournal(install, *journal, error) && Undo(install, error);
        } else {
            good = Install(source, install, error, replaced, [&](const std::string& version) { return Starts(install, version); });
        }
        std::cerr << "[update] " << (undo ? "going back to the earlier version: " : "installing: ") << (good ? "done" : error) << "\n";
        result = good ? 0 : 1;
    }
    return files::Process(install / kProgram, "--after-update", {}, CREATE_NEW_CONSOLE) ? result : 1;
}
#else
bool OtherWindows(const std::filesystem::path&) { return false; }
bool StartHelper(const std::filesystem::path&, std::string& error) {
    error = "Updates are only available on Windows.";
    return false;
}
int RunHelper(const Source&, unsigned long, const std::function<void(int)>&) { return 1; }
#endif


Start BeginStart(const Source& source, const std::filesystem::path& install, bool after_update, core::FileLock& lock) {
    Start start;
    std::error_code problem;
    const std::filesystem::path folder = files::Folder(install);
    if (!std::filesystem::is_directory(folder, problem) || files::IsLink(folder)) {
        return start;
    }
    if (!files::Lock(lock, folder / "lock", after_update ? 5 : 0)) {
        start.leave = true;
        return start;
    }
    std::string error;
    std::optional<Journal> journal = ReadJournal(install);
    const bool ours = journal && journal->to == source.version;
    if (journal && ours && journal->state == "installed") {
        journal->state = "starting"; // if this is still there at the next start, this one did not get far
        start.first = WriteJournal(install, *journal, error);
        if (start.first) {
            return start; // holding the lock
        }
    } else if (journal && (journal->state == "applying" || (ours && journal->state == "starting"))) {
        lock.Release();
        if (!after_update && StartHelper(install, error)) {
            start.leave = true;
            return start;
        }
        start.notice = "An update to version " + journal->to + " was interrupted and could not be undone. "
            "Close all emuGBDS windows. Move the emugbds-update subfolder out of the program folder, then extract a fresh official ZIP "
            "over the program folder before starting again. Keep your saves and settings.";
        return start;
    } else if (journal && journal->state == "undone") {
        start.failed_version = journal->broken ? journal->to : "";
        start.notice = (journal->to.empty() ? "The update" : "The update to version " + journal->to) + " was not installed. " + journal->reason +
            " You still have version " + source.version + ".";
        RemoveJournal(install);
        files::Clean(install);
    } else if (journal) { // the folder has another version by now
        RemoveJournal(install);
        files::Clean(install);
    } else {
        std::filesystem::remove_all(folder / "helper", problem);
    }
    lock.Release();
    return start;
}


bool FinishStart(const std::filesystem::path& install, core::FileLock& lock) {
    if (!RemoveJournal(install)) { // first: from here on there is no way back, and no need for one
        return false;
    }
    files::Clean(install);
    lock.Release();
    return true;
}

} // namespace emugbds::update
