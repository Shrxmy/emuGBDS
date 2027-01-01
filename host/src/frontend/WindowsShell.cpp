#include "WindowsShell.h"

#include <thread>

#ifdef _WIN32

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dwmapi.h>
#include <ole2.h>
#include <psapi.h>
#include <shellapi.h>
#include <shobjidl.h>

#define SDL_MAIN_HANDLED
#include <SDL3/SDL.h>

#include <intrin.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <string>
#include <utility>

namespace emugbds::frontend {
namespace {

bool g_drag_over = false;

void SetDragOver(bool over) {
    if (g_drag_over != over) {
        g_drag_over = over;
        SDL_Event event{};
        event.type = SDL_EVENT_USER;
        SDL_PushEvent(&event);
    }
}


HWND Handle(SDL_Window* window) {
    return window ? static_cast<HWND>(SDL_GetPointerProperty(
                        SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr))
                  : nullptr;
}


// One lives as long as the program, so the reference counts mean nothing.
class DropTarget final : public IDropTarget {
public:
    Uint32 window_id = 0u;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
        if (id == IID_IUnknown || id == IID_IDropTarget) {
            *out = static_cast<IDropTarget*>(this);
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1u; }
    ULONG STDMETHODCALLTYPE Release() override { return 1u; }

    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data, DWORD, POINTL, DWORD* effect) override {
        FORMATETC format = kFiles;
        has_files_ = data != nullptr && data->QueryGetData(&format) == S_OK;
        SetDragOver(has_files_);
        return DragOver(0u, {}, effect);
    }
    HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL, DWORD* effect) override {
        *effect = has_files_ ? (*effect & DROPEFFECT_COPY) : DROPEFFECT_NONE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragLeave() override {
        SetDragOver(false);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* data, DWORD, POINTL, DWORD* effect) override {
        SetDragOver(false);
        FORMATETC format = kFiles;
        STGMEDIUM medium{};
        if (data != nullptr && data->GetData(&format, &medium) == S_OK) {
            const HDROP drop = static_cast<HDROP>(medium.hGlobal);
            const UINT count = DragQueryFileW(drop, 0xFFFFFFFFu, nullptr, 0u);
            dropped_paths_.clear();
            dropped_paths_.reserve(count);
            for (UINT i = 0u; i < count; ++i) {
                std::wstring path(DragQueryFileW(drop, i, nullptr, 0u), L'\0');
                DragQueryFileW(drop, i, path.data(), static_cast<UINT>(path.size() + 1u));
                dropped_paths_.push_back(std::filesystem::path(path).u8string());
                SDL_Event event{};
                event.type = SDL_EVENT_DROP_FILE;
                event.drop.windowID = window_id;
                event.drop.data = dropped_paths_.back().c_str();
                SDL_PushEvent(&event);
            }
            ReleaseStgMedium(&medium);
        }
        return DragOver(0u, {}, effect);
    }

private:
    static constexpr FORMATETC kFiles = {CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    bool has_files_ = false;
    std::vector<std::string> dropped_paths_;
};

DropTarget g_target;
bool g_ole_ready = false;
bool g_own_console = false;

struct SizeMoveHook {
    HWND hwnd = nullptr;
    WNDPROC prev_proc = nullptr;
    bool active = false;
    bool in_tick = false;
    std::function<void()> on_enter;
    std::function<void()> on_tick;
    std::function<void()> on_exit;
};

SizeMoveHook g_size_move;
constexpr UINT_PTR kSizeMoveTimerId = 0x534D5431u; // 'SMT1'

LRESULT CALLBACK SizeMoveWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (hwnd == g_size_move.hwnd) {
        if (msg == WM_ENTERSIZEMOVE && !g_size_move.active) {
            g_size_move.active = true;
            if (g_size_move.on_enter) g_size_move.on_enter();
            SetTimer(hwnd, kSizeMoveTimerId, 10u, nullptr);
        } else if (msg == WM_EXITSIZEMOVE && g_size_move.active) {
            KillTimer(hwnd, kSizeMoveTimerId);
            g_size_move.active = false;
            if (g_size_move.on_exit) g_size_move.on_exit();
        } else if (msg == WM_TIMER && wParam == kSizeMoveTimerId && g_size_move.active && !g_size_move.in_tick) {
            g_size_move.in_tick = true;
            if (g_size_move.on_tick) g_size_move.on_tick();
            g_size_move.in_tick = false;
            return 0;
        } else if (msg == WM_NCDESTROY) {
            if (g_size_move.active) {
                KillTimer(hwnd, kSizeMoveTimerId);
                g_size_move.active = false;
                if (g_size_move.on_exit) g_size_move.on_exit();
            }
            const WNDPROC prev = g_size_move.prev_proc;
            if (prev != nullptr) {
                SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(prev));
            }
            g_size_move = {};
            return prev ? CallWindowProcW(prev, hwnd, msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
        }
    }
    return g_size_move.prev_proc ? CallWindowProcW(g_size_move.prev_proc, hwnd, msg, wParam, lParam)
                                 : DefWindowProcW(hwnd, msg, wParam, lParam);
}

void RebindStdStreams(const char* out_path, const char* in_path) {
    std::freopen(out_path, "w", stdout);
    std::freopen(out_path, "w", stderr);
    std::freopen(in_path, "r", stdin);
    std::cout.clear();
    std::cerr.clear();
    std::cin.clear();
}

} // namespace


std::vector<uint8_t> LoadAppIcon(int size) {
    std::vector<uint8_t> pixels;
    const auto icon = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, size, size, 0u));
    ICONINFO parts{};
    if (icon != nullptr && GetIconInfo(icon, &parts)) {
        BITMAPINFO format{};
        format.bmiHeader.biSize = sizeof(format.bmiHeader);
        format.bmiHeader.biWidth = size;
        format.bmiHeader.biHeight = -size; // top row first
        format.bmiHeader.biPlanes = 1;
        format.bmiHeader.biBitCount = 32;
        pixels.resize(static_cast<size_t>(size) * static_cast<size_t>(size) * 4u);
        const HDC screen = GetDC(nullptr);
        if (GetDIBits(screen, parts.hbmColor, 0u, static_cast<UINT>(size), pixels.data(), &format, DIB_RGB_COLORS) != size) {
            pixels.clear();
        }
        ReleaseDC(nullptr, screen);
        // Clear pixels are black, which would draw a dark rim when the picture is scaled: give them the
        // colour of the icon's own edge, found going down the middle.
        size_t edge = static_cast<size_t>(size) / 2u * 4u;
        while (edge + static_cast<size_t>(size) * 4u < pixels.size() && pixels[edge + 3u] != 0xFFu) {
            edge += static_cast<size_t>(size) * 4u;
        }
        for (size_t i = 0u; i < pixels.size(); i += 4u) {
            if (pixels[i + 3u] == 0u) {
                std::copy_n(&pixels[edge], 3, &pixels[i]);
            }
        }
        for (size_t i = 0u; i < pixels.size(); i += 4u) {
            std::swap(pixels[i], pixels[i + 2u]); // BGRA
        }
        DeleteObject(parts.hbmColor);
        DeleteObject(parts.hbmMask);
    }
    if (icon != nullptr) {
        DestroyIcon(icon);
    }
    return pixels;
}


void WatchFileDrags(SDL_Window* window) {
    const HWND handle = Handle(window);
    if (handle == nullptr || FAILED(OleInitialize(nullptr))) {
        return;
    }
    g_target.window_id = SDL_GetWindowID(window);
    RevokeDragDrop(handle); // SDL3 registers its own OLE drop target on Windows
    g_ole_ready = SUCCEEDED(RegisterDragDrop(handle, &g_target));
    if (!g_ole_ready) {
        OleUninitialize();
    }
}


void UnwatchFileDrags(SDL_Window* window) {
    if (g_ole_ready) {
        RevokeDragDrop(Handle(window));
        OleUninitialize();
        g_ole_ready = false;
    }
    g_drag_over = false;
}


bool FileDragOver() noexcept { return g_drag_over; }


void WatchSizeMove(SDL_Window* window, std::function<void()> on_enter, std::function<void()> on_tick,
                   std::function<void()> on_exit) {
    UnwatchSizeMove(window);
    const HWND hwnd = Handle(window);
    if (hwnd == nullptr) {
        return;
    }
    g_size_move.hwnd = hwnd;
    g_size_move.on_enter = std::move(on_enter);
    g_size_move.on_tick = std::move(on_tick);
    g_size_move.on_exit = std::move(on_exit);
    g_size_move.prev_proc = reinterpret_cast<WNDPROC>(
        SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(SizeMoveWndProc)));
}


void UnwatchSizeMove(SDL_Window* window) {
    const HWND hwnd = Handle(window);
    if (g_size_move.hwnd != nullptr && (hwnd == nullptr || hwnd == g_size_move.hwnd)) {
        if (g_size_move.active) {
            KillTimer(g_size_move.hwnd, kSizeMoveTimerId);
            g_size_move.active = false;
            if (g_size_move.on_exit) g_size_move.on_exit();
        }
        if (g_size_move.prev_proc != nullptr &&
            reinterpret_cast<WNDPROC>(GetWindowLongPtrW(g_size_move.hwnd, GWLP_WNDPROC)) == SizeMoveWndProc) {
            SetWindowLongPtrW(g_size_move.hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(g_size_move.prev_proc));
        }
        g_size_move = {};
    }
}


void PumpThreadMessages() {
    MSG message;
    while (PeekMessageW(&message, nullptr, 0u, 0u, PM_REMOVE)) {
        DispatchMessageW(&message);
    }
}


Alarm::Alarm() : timer_(CreateWaitableTimerW(nullptr, FALSE, nullptr)) {}


Alarm::~Alarm() {
    if (timer_ != nullptr) {
        CloseHandle(timer_);
    }
}


void Alarm::Set(std::chrono::milliseconds from_now) noexcept {
    LARGE_INTEGER due;
    due.QuadPart = -from_now.count() * 10000; // negative: from now, in units of 100 ns
    if (timer_ != nullptr) {
        SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE);
    }
}


void Alarm::Wait() noexcept {
    if (timer_ == nullptr || WaitForSingleObject(timer_, INFINITE) != WAIT_OBJECT_0) {
        Sleep(10);
    }
}


CpuClock ReadCpuClock() noexcept {
    ULONG64 thread = 0u; // counted by the same clock as __rdtsc
    QueryThreadCycleTime(GetCurrentThread(), &thread);
    return {thread, __rdtsc()};
}


ProcessUsage ReadProcessUsage() noexcept {
    ProcessUsage usage;
    usage.processors = static_cast<int>(GetActiveProcessorCount(ALL_PROCESSOR_GROUPS));
    FILETIME created{};
    FILETIME ended{};
    FILETIME kernel{};
    FILETIME user{};
    if (GetProcessTimes(GetCurrentProcess(), &created, &ended, &kernel, &user)) {
        const auto seconds = [](const FILETIME& time) {
            return static_cast<double>((static_cast<uint64_t>(time.dwHighDateTime) << 32u) | time.dwLowDateTime) / 1e7;
        };
        usage.cpu_seconds = seconds(kernel) + seconds(user);
    }
    PROCESS_MEMORY_COUNTERS_EX memory{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory))) {
        usage.working_set = memory.WorkingSetSize;
        usage.peak_working_set = memory.PeakWorkingSetSize;
        usage.private_bytes = memory.PrivateUsage;
    }
    return usage;
}


bool SystemUsesLightTheme() {
    DWORD light = 0u; // dark where Windows has no such setting
    DWORD size = sizeof(light);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme",
        RRF_RT_REG_DWORD, nullptr, &light, &size);
    return light != 0u;
}


bool AnimationsEnabled() {
    BOOL enabled = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0u, &enabled, 0u);
    return enabled != FALSE;
}


void SetDarkTitleBar(SDL_Window* window, bool dark) {
    constexpr DWORD kUseImmersiveDarkMode = 20u; // DWMWA_USE_IMMERSIVE_DARK_MODE; older Windows refuse it
    const BOOL value = dark ? TRUE : FALSE;
    if (const HWND handle = Handle(window)) {
        DwmSetWindowAttribute(handle, kUseImmersiveDarkMode, &value, sizeof(value));
    }
}


bool ShowInFolder(const std::filesystem::path& path) {
    std::error_code error;
    const std::filesystem::path full = std::filesystem::absolute(path, error);
    if (error || !std::filesystem::exists(full, error)) {
        return false;
    }
    HINSTANCE result = nullptr;
    if (std::filesystem::is_directory(full, error)) {
        result = ShellExecuteW(nullptr, L"explore", full.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    } else {
        const std::wstring select = L"/select,\"" + full.wstring() + L"\"";
        result = ShellExecuteW(nullptr, L"open", L"explorer.exe", select.c_str(), nullptr, SW_SHOWNORMAL);
    }
    return reinterpret_cast<INT_PTR>(result) > 32;
}


bool OpenWebPage(const std::string& url) {
    const std::wstring wide(url.begin(), url.end()); // ASCII
    return reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", wide.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32;
}


void SetConsoleVisible(bool show) {
    if (show) {
        if (GetConsoleWindow() == nullptr) {
            if (AllocConsole() == FALSE) {
                return;
            }
            g_own_console = true;
            SetConsoleTitleW(L"emuGBDS Console");
            // Keep the Close button disabled so closing the console cannot kill a running game without saving.
            if (const HWND console = GetConsoleWindow()) {
                if (const HMENU menu = GetSystemMenu(console, FALSE)) {
                    DeleteMenu(menu, SC_CLOSE, MF_BYCOMMAND);
                }
            }
            RebindStdStreams("CONOUT$", "CONIN$");
            std::cerr << "[emugbds] Debug console opened (uncheck \"Show debug console\" in Settings > General to close it)\n";
        } else if (g_own_console) {
            ShowWindow(GetConsoleWindow(), SW_SHOW);
        }
        return;
    }
    if (g_own_console && GetConsoleWindow() != nullptr) {
        std::cout.flush();
        std::cerr.flush();
        FreeConsole();
        g_own_console = false;
        RebindStdStreams("NUL", "NUL");
    }
}


namespace {
std::wstring ToWide(const std::string& utf8) {
    if (utf8.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring wide(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), wide.data(), needed);
    return wide;
}

bool ShellItemToPath(IShellItem* item, std::filesystem::path& out) {
    if (item == nullptr) {
        return false;
    }
    PWSTR raw = nullptr;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &raw)) || raw == nullptr) {
        return false;
    }
    out = std::filesystem::path(raw);
    CoTaskMemFree(raw);
    return true;
}
} // namespace


FileDialogResult OpenNativeFileDialog(
    SDL_Window* window,
    const std::string& title,
    const std::filesystem::path& initial_dir,
    const std::vector<FileFilter>& filters,
    std::filesystem::path& chosen,
    std::filesystem::path* last_folder) {
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const bool uninit = SUCCEEDED(com);
    if (FAILED(com) && com != RPC_E_CHANGED_MODE) {
        return FileDialogResult::Unavailable;
    }

    IFileOpenDialog* dialog = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog));
    if (FAILED(hr) || dialog == nullptr) {
        if (uninit) { CoUninitialize(); }
        return FileDialogResult::Unavailable;
    }

    DWORD options = 0u;
    if (SUCCEEDED(dialog->GetOptions(&options))) {
        dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_NOCHANGEDIR);
    }
    if (!title.empty()) {
        dialog->SetTitle(ToWide(title).c_str());
    }

    // Keep the wide filter strings alive for the lifetime of the modal dialog.
    std::vector<std::pair<std::wstring, std::wstring>> wide_filters;
    std::vector<COMDLG_FILTERSPEC> specs;
    wide_filters.reserve(filters.size());
    specs.reserve(filters.size());
    for (const FileFilter& f : filters) {
        wide_filters.emplace_back(ToWide(f.name), ToWide(f.pattern));
        specs.push_back({wide_filters.back().first.c_str(), wide_filters.back().second.c_str()});
    }
    if (!specs.empty()) {
        dialog->SetFileTypes(static_cast<UINT>(specs.size()), specs.data());
        dialog->SetFileTypeIndex(1u);
    }

    std::error_code ec;
    if (!initial_dir.empty() && std::filesystem::is_directory(initial_dir, ec)) {
        const std::filesystem::path full = std::filesystem::absolute(initial_dir, ec);
        if (!ec) {
            IShellItem* start = nullptr;
            if (SUCCEEDED(SHCreateItemFromParsingName(full.c_str(), nullptr, IID_PPV_ARGS(&start))) && start != nullptr) {
                dialog->SetFolder(start);
                start->Release();
            }
        }
    }

    hr = dialog->Show(Handle(window));
    FileDialogResult result = FileDialogResult::Cancelled;
    if (SUCCEEDED(hr)) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dialog->GetResult(&item)) && item != nullptr) {
            if (ShellItemToPath(item, chosen)) {
                result = FileDialogResult::Picked;
                if (last_folder != nullptr && chosen.has_parent_path()) {
                    *last_folder = chosen.parent_path();
                }
            }
            item->Release();
        }
    } else if (hr == HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
        if (last_folder != nullptr) {
            IShellItem* folder = nullptr;
            if (SUCCEEDED(dialog->GetFolder(&folder)) && folder != nullptr) {
                ShellItemToPath(folder, *last_folder);
                folder->Release();
            }
        }
        result = FileDialogResult::Cancelled;
    } else {
        result = FileDialogResult::Unavailable;
    }

    dialog->Release();
    if (uninit) { CoUninitialize(); }
    return result;
}

} // namespace emugbds::frontend

#else

namespace emugbds::frontend {

std::vector<uint8_t> LoadAppIcon(int) { return {}; }
void WatchFileDrags(SDL_Window*) {}
void UnwatchFileDrags(SDL_Window*) {}
bool FileDragOver() noexcept { return false; }
void WatchSizeMove(SDL_Window*, std::function<void()>, std::function<void()>, std::function<void()>) {}
void UnwatchSizeMove(SDL_Window*) {}
void PumpThreadMessages() {}
Alarm::Alarm() = default;
Alarm::~Alarm() = default;
void Alarm::Set(std::chrono::milliseconds) noexcept {}
void Alarm::Wait() noexcept { std::this_thread::sleep_for(std::chrono::milliseconds(10)); }
CpuClock ReadCpuClock() noexcept { return {}; }
ProcessUsage ReadProcessUsage() noexcept { return {}; }
bool SystemUsesLightTheme() { return false; }
bool AnimationsEnabled() { return true; }
void SetDarkTitleBar(SDL_Window*, bool) {}
bool ShowInFolder(const std::filesystem::path&) { return false; }
bool OpenWebPage(const std::string&) { return false; }
void SetConsoleVisible(bool) {}
FileDialogResult OpenNativeFileDialog(
    SDL_Window*, const std::string&, const std::filesystem::path&, const std::vector<FileFilter>&,
    std::filesystem::path&, std::filesystem::path*) {
    return FileDialogResult::Unavailable;
}

} // namespace emugbds::frontend

#endif
