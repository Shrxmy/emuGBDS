// Drives the real App (host/src/frontend/AppWindow.h) in a hidden window: SDL events go in, ImGui's test
// hooks say where each widget is, and the checks look at the files and state that come out.
// Usage: emugbds_ui_tests <fixture folder> [folder for screenshots]
//        emugbds_ui_tests --recover <a ROM with a .sav>            loses a copy of its save and gets it back
//        emugbds_ui_tests --switch <times> <a ROM> <another ROM>   memory after going back and forth (long)
// Everything it writes goes under the system's temporary folder.

#include "AppWindow.h"
#include "TexturePack.h"
#include "emugbds/boot/BootPolicy.h"
#include "emugbds/core/SaveFile.h"
#include "emugbds/frontend/SaveSlots.h"
#include "emugbds/frontend/Settings.h"
#include "emugbds/input/GbaKeys.h"

#include "imgui.h"
#include "imgui_impl_opengl3.h"
#include "imgui_impl_sdl3.h"
#include "imgui_internal.h"

#define SDL_MAIN_HANDLED
#include <SDL3/SDL.h>
#include <SDL3/SDL_opengl.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <map>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <vector>

namespace {
std::filesystem::path g_home; // stands in for the folder of the exe: settings, states, screenshots
} // namespace

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>
#include <psapi.h>
#endif

namespace {

struct Item {
    std::string window;
    std::string label;
    ImRect box;
    bool enabled = true;
};
std::vector<Item> g_items; // of the frame being drawn
std::unordered_map<ImGuiID, ImRect> g_boxes;

} // namespace

void ImGuiTestEngineHook_ItemAdd(ImGuiContext*, ImGuiID id, const ImRect& box, const ImGuiLastItemData*) {
    g_boxes[id] = box;
}

void ImGuiTestEngineHook_ItemInfo(ImGuiContext* context, ImGuiID id, const char* label, ImGuiItemStatusFlags) {
    if (label != nullptr && context->CurrentWindow != nullptr) {
        ImRect box = g_boxes[id];
        box.ClipWith(context->CurrentWindow->ClipRect);
        g_items.push_back({context->CurrentWindow->Name, label, box,
            (context->LastItemData.ItemFlags & ImGuiItemFlags_Disabled) == 0});
    }
}

void ImGuiTestEngineHook_Log(ImGuiContext*, const char*, ...) {}

const char* ImGuiTestEngine_FindItemDebugLabel(ImGuiContext*, ImGuiID) {
    return nullptr;
}

namespace {

using namespace emugbds;
using namespace emugbds::frontend;
namespace fs = std::filesystem;

int g_failures = 0;
fs::path g_shots;
float g_scale = 1.0f; // of the screen the tests pretend to have

void Expect(bool condition, const std::string& what) {
    if (!condition) {
        ++g_failures;
        std::cerr << "  FAIL: " << what << "\n";
    }
}

std::vector<uint8_t> Bytes(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

void Write(const fs::path& path, const std::vector<uint8_t>& bytes) {
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

// One run of the program, from opening its window to closing it.
class Ui {
public:
    Ui() : app(Options(), session) {
        // X11 resizes later, and the checks read the size at once. Here, because SDL_Quit forgets hints.
        SDL_SetHint(SDL_HINT_VIDEO_SYNC_WINDOW_OPERATIONS, "1");
        std::string error;
        ready = app.InitSdl(error);
        if (!ready) {
            std::cerr << error << "\n";
            return;
        }
        ImGui::GetIO().ConfigFlags &= ~ImGuiConfigFlags_ViewportsEnable; // dialogs would open visible windows
        ImGui::GetCurrentContext()->TestEngineHookItems = true;
        app.LoadSettings();
        app.ResizeWindow();
        Frames(2);
    }
    ~Ui() {
        if (ready) {
            app.SaveSettings();
        }
        app.ShutdownSdl();
    }

    void Frames(int count) {
        for (int i = 0; i < count; ++i) {
            g_items.clear();
            g_boxes.clear();
            app.Frame();
        }
    }

    const Item* Find(const std::string& window, const std::string& label) const {
        for (const Item& item : g_items) {
            if (item.label == label && item.window.find(window) != std::string::npos) {
                return &item;
            }
        }
        // Combo boxes report their box but not their label; the ID is made from it.
        static Item combo;
        for (ImGuiWindow* candidate : ImGui::GetCurrentContext()->Windows) {
            const auto box = g_boxes.find(candidate->GetID(label.c_str()));
            if (box != g_boxes.end() && std::string(candidate->Name).find(window) != std::string::npos) {
                combo = {candidate->Name, label, box->second, true};
                return &combo;
            }
        }
        return nullptr;
    }

    // The dialogs are windows of their own in the real app; here they share the hidden one, so make it big.
    void Room() {
        if (WindowSize() != std::make_pair(1200, 900)) {
            SDL_SetWindowSize(app.window_, 1200, 900);
            Frames(2);
        }
    }

    bool Click(const std::string& window, const std::string& label) {
        Room();
        const Item* item = Find(window, label);
        const bool usable = item != nullptr && item->enabled && item->box.GetWidth() > 0.0f && item->box.GetHeight() > 0.0f;
        Expect(usable, "\"" + label + "\" can be clicked in " + window);
        if (!usable) {
            return false;
        }
        ClickAt(static_cast<int>(item->box.GetCenter().x), static_cast<int>(item->box.GetCenter().y));
        return true;
    }

    void ClickAt(int x, int y) {
        MoveTo(x, y);
        for (const Uint32 type : {SDL_EVENT_MOUSE_BUTTON_DOWN, SDL_EVENT_MOUSE_BUTTON_UP}) {
            SDL_Event event{};
            event.type = type;
            event.button.windowID = SDL_GetWindowID(app.window_);
            event.button.button = SDL_BUTTON_LEFT;
            event.button.x = static_cast<float>(x);
            event.button.y = static_cast<float>(y);
            SDL_PushEvent(&event);
            Frames(1);
        }
        Frames(2);
    }

    void MoveTo(int x, int y) {
        SDL_Event event{};
        event.type = SDL_EVENT_MOUSE_MOTION;
        event.motion.windowID = SDL_GetWindowID(app.window_);
        event.motion.x = static_cast<float>(x);
        event.motion.y = static_cast<float>(y);
        SDL_PushEvent(&event);
        Frames(2);
    }

    void Press(SDL_Scancode key, SDL_Keymod modifiers = SDL_KMOD_NONE) {
        for (const Uint32 type : {SDL_EVENT_KEY_DOWN, SDL_EVENT_KEY_UP}) {
            SDL_Event event{};
            event.type = type;
            event.key.windowID = SDL_GetWindowID(app.window_);
            event.key.scancode = key;
            event.key.key = SDL_GetKeyFromScancode(key, modifiers, false);
            event.key.mod = modifiers;
            event.key.down = (type == SDL_EVENT_KEY_DOWN);
            SDL_PushEvent(&event);
            Frames(1);
        }
        Frames(1);
    }

    void Type(const std::string& text) {
        SDL_Event event{};
        event.type = SDL_EVENT_TEXT_INPUT;
        event.text.windowID = SDL_GetWindowID(app.window_);
        event.text.text = text.c_str();
        SDL_PushEvent(&event);
        Frames(2);
    }

    void Drop(const fs::path& file) {
        const std::string utf8 = file.u8string();
        SDL_Event event{};
        event.type = SDL_EVENT_DROP_FILE;
        event.drop.data = utf8.c_str();
        SDL_PushEvent(&event);
        Frames(3);
    }

    // Opens the Settings window on one page.
    void Settings(const std::string& page) {
        Room();
        if (!app.show_settings_) {
            Press(SDL_SCANCODE_COMMA, SDL_KMOD_CTRL);
            Press(SDL_SCANCODE_LCTRL); // lets go of Ctrl, or text fields take no letters
        }
        Frames(2);
        Click("##pages", page);
    }

    std::pair<int, int> WindowSize() const {
        int width = 0;
        int height = 0;
        SDL_GetWindowSize(app.window_, &width, &height);
        return {width, height};
    }

    // The next frame as it reaches the screen (the back buffer is read before the swap would lose it).
    void Shot(const std::string& name) {
        if (g_shots.empty()) {
            return;
        }
        Frames(1);
        if (app.using_vulkan_) return;
        if (app.using_software_) {
            if (SDL_Surface* surface = SDL_RenderReadPixels(app.software_.renderer(), nullptr)) {
                SDL_SaveBMP(surface, (g_shots / (name + ".bmp")).u8string().c_str());
                SDL_DestroySurface(surface);
            }
            return;
        }
        const auto [width, height] = WindowSize();
        std::vector<uint8_t> pixels(static_cast<size_t>(width) * static_cast<size_t>(height) * 4u);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        SDL_Surface* image = SDL_CreateSurface(width, height, SDL_PIXELFORMAT_RGB24);
        for (int y = 0; y < height; ++y) {
            const uint8_t* from = pixels.data() + static_cast<size_t>(height - 1 - y) * static_cast<size_t>(width) * 4u;
            uint8_t* to = static_cast<uint8_t*>(image->pixels) + y * image->pitch;
            for (int x = 0; x < width; ++x) {
                std::copy_n(from + x * 4, 3, to + x * 3);
            }
        }
        SDL_SaveBMP(image, (g_shots / (name + ".bmp")).u8string().c_str());
        SDL_DestroySurface(image);
    }

    void PressMouse(int x, int y, Uint8 button) {
        MoveTo(x, y);
        for (const Uint32 type : {SDL_EVENT_MOUSE_BUTTON_DOWN, SDL_EVENT_MOUSE_BUTTON_UP}) {
            SDL_Event event{};
            event.type = type;
            event.button.windowID = SDL_GetWindowID(app.window_);
            event.button.button = button;
            event.button.x = static_cast<float>(x);
            event.button.y = static_cast<float>(y);
            SDL_PushEvent(&event);
            Frames(1);
        }
        Frames(2);
    }

    static AppOptions Options() {
        AppOptions options;
        options.uncapped = true;
        options.no_gba_bios = true;
        options.home = g_home;
        options.hidden = true;
        options.ui_scale = g_scale;
        return options;
    }

    std::unique_ptr<Session> session;
    App app;
    bool ready = false;
};

uint8_t SaveByte(const Ui& ui) {
    return ui.session->gba().core().bus().backup().data().at(0);
}

void StartPageAndMigration(const fs::path& gba) {
    {
        Ui ui;
        Expect(ui.Find("##start", "Open ROM...") != nullptr, "with no game the window offers Open ROM");
        Expect(ui.app.menu_height_ == static_cast<int>(ImGui::GetFrameHeight()) && ui.app.menu_height_ > 16,
            "the room kept for the bars is as high as they are");
        Expect(ui.app.settings_.recent_roms.empty() && ui.app.settings_.theme == Theme::System, "a first start looks like Windows, with no recent games");
        ui.Click("##start", "Open ROM...");
        Expect(ui.Find("Open ROM", "Cancel") != nullptr, "Open ROM opens the file browser");
        ui.Click("Open ROM", "Cancel");
    }
    // The file 0.4.0 wrote: no theme, no per-game lines.
    std::ofstream(g_home / "emugbds.ini", std::ios::trunc)
        << "# emuGBDS settings\ngba_bios=\nlast_directory=" << gba.parent_path().u8string() << "\nrecent=" << gba.u8string()
        << "\ngba_scale=2\nds_scale=1\nds_layout=horizontal\nvolume=50\nmuted=0\nkey.A=Q\n";
    Ui ui;
    const Settings& settings = ui.app.settings_;
    Expect(settings.gba_scale == 2 && settings.ds_scale == 1 && settings.ds_layout == DsLayout::Horizontal &&
        settings.volume == 50 && settings.keys[0] == "Q" && settings.games.empty(), "0.4.0 settings carry over");
    Expect(settings.theme == Theme::System && settings.hotkeys == DefaultHotkeys() && settings.vault_size == 5, "and what is new has its defaults");
    ui.Click("##start_content", gba.stem().u8string());
    Expect(ui.session != nullptr, "a click on a recent game starts it");
    ui.app.ResizeWindow();
    Expect(ui.WindowSize() == std::make_pair(480, 320 + 2 * ui.app.menu_height_),
        "the window is the game at its scale plus the two bars");
}

#ifdef _WIN32
// A drag of one file, as Explorer would announce it.
IDataObject* DraggedFile(const fs::path& file) {
    const std::wstring path = file.wstring();
    const HGLOBAL memory = GlobalAlloc(GHND, sizeof(DROPFILES) + (path.size() + 2u) * sizeof(wchar_t)); // zeroed
    auto* files = static_cast<DROPFILES*>(GlobalLock(memory));
    files->pFiles = sizeof(DROPFILES);
    files->fWide = TRUE;
    std::memcpy(files + 1, path.c_str(), path.size() * sizeof(wchar_t));
    GlobalUnlock(memory);
    IDataObject* data = nullptr;
    SHCreateDataObject(nullptr, 0u, nullptr, nullptr, IID_PPV_ARGS(&data));
    FORMATETC format = {CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM medium{};
    medium.tymed = TYMED_HGLOBAL;
    medium.hGlobal = memory;
    data->SetData(&format, &medium, TRUE);
    return data;
}
#endif

double WaitSeconds(Ui& ui) {
    const auto begin = std::chrono::steady_clock::now();
    ui.app.WaitWhileIdle();
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
}

// A DS game's own icon on the start page, with whichever renderer runs. Leaves the list as it was.
void BannerIcon(Ui& ui, const fs::path& folder) {
    App& app = ui.app;
    const auto listed = app.settings_.recent_roms;
    const fs::path rom = folder / "Paper Lantern.nds";
    std::vector<uint8_t> bytes = Bytes(folder / "ds.nds");
    const size_t banner = bytes.size();
    for (int i = 0; i < 4; ++i) {
        bytes[0x68u + static_cast<size_t>(i)] = static_cast<uint8_t>(banner >> (8 * i));
    }
    bytes.resize(banner + 0x240u);
    bytes[banner] = 1u; // version
    std::fill_n(bytes.begin() + static_cast<std::ptrdiff_t>(banner) + 0x20, 0x200, uint8_t{0x11u}); // colour 1 everywhere:
    bytes[banner + 0x222u] = 0x1Fu; // red
    Write(rom, bytes);
    app.settings_.AddRecentRom(rom.u8string());
    app.recents_stale_ = true;
    ui.Frames(2);
    const auto icon = [&] {
        const auto game = std::find_if(app.recents_.begin(), app.recents_.end(), [&](const auto& entry) { return entry.rom == rom.u8string(); });
        return game != app.recents_.end() ? game->icon : ImTextureID{0};
    };
    const ImTextureID first = icon();
    Expect(first != 0, "the start page has the game's own icon");
    ui.Shot("start-banner");
    const bool opengl = app.gl_context_ != nullptr;
    Expect(!opengl || glIsTexture(static_cast<GLuint>(first)), "as a texture");
    bytes[0x68u] = bytes[0x69u] = bytes[0x6Au] = bytes[0x6Bu] = 0u;
    Write(rom, bytes);
    app.recents_stale_ = true;
    ui.Frames(2);
    Expect(icon() == 0 && !app.quit_, "a game without one gets the cartridge");
    Expect(!opengl || !glIsTexture(static_cast<GLuint>(first)), "and the texture is gone");
    app.settings_.recent_roms = listed;
    app.recents_stale_ = true;
    ui.Frames(2);
    fs::remove(rom);
}

void StartPageLook(const fs::path& gba) {
    Ui ui;
    const auto resize = [&ui](int width, int height) {
        SDL_SetWindowSize(ui.app.window_, width, height);
        ui.Frames(3);
    };
    ui.app.settings_.recent_roms.clear();
    resize(720, 526);
    ui.Shot("start-first-run");
    BannerIcon(ui, gba.parent_path());
    for (const char* name : {"Moonlit Garden.nds", "Tiny Harbor.gba", "Clockwork Kingdom - The Long Winter (Europe) (En,Fr,De,Es,It).nds",
             "Pocket Trail.gb", "Star Courier.nds", "Prism Isle.gbc", "Rainy Day Racers.gba"}) {
        ui.app.settings_.AddRecentRom((gba.parent_path() / name).u8string());
    }
    ui.app.settings_.AddRecentRom(gba.u8string());
    for (const bool light : {false, true}) {
        const std::string theme = light ? "light" : "dark";
        ui.app.settings_.theme = light ? Theme::Light : Theme::Dark;
        ui.app.ApplyLook();
        for (const auto& [name, width, height] : {std::make_tuple("", 720, 526), std::make_tuple("-small", 480, 366),
                 std::make_tuple("-smallest", 256, 214), std::make_tuple("-large", 1440, 1000)}) {
            resize(width, height);
            const Item* open = ui.Find("##start", "Open ROM...");
            Expect(open != nullptr && open->box.GetHeight() > 20.0f && open->box.Max.x <= static_cast<float>(width) &&
                open->box.Max.y <= static_cast<float>(height), "Open ROM is in view at " + std::to_string(width) + " x " + std::to_string(height));
            ui.Shot("start-" + theme + name);
        }
    }

    // Asleep when nothing happens, awake at once when something does.
    ui.app.status_.clear();
    ui.app.awake_until_ = {};
    SDL_FlushEvents(SDL_EVENT_FIRST, SDL_EVENT_LAST);
    Expect(WaitSeconds(ui) > 0.5, "the start page sleeps while nothing happens");
    ui.app.status_ = "Hello";
    ui.app.status_time_ = Clock::now() - std::chrono::milliseconds(3800);
    const double until_expiry = WaitSeconds(ui);
    Expect(until_expiry > 0.1 && until_expiry < 0.5, "it wakes to take an old message away");
    SDL_Event event{};
    event.type = SDL_EVENT_USER;
    SDL_PushEvent(&event);
    Expect(WaitSeconds(ui) < 0.1, "an event wakes it");
    ui.Frames(1);
    Expect(WaitSeconds(ui) < 0.1, "and it stays awake for a moment after");
    ui.app.awake_until_ = {};
    ui.app.ShowError("Something stopped");
    Expect(WaitSeconds(ui) < 0.1, "an error with no event behind it shows at once");
    ui.Frames(2);
    ui.Click("Error", "OK");

#ifdef _WIN32
    resize(720, 526);
    HWND hwnd = static_cast<HWND>(SDL_GetPointerProperty(SDL_GetWindowProperties(ui.app.window_), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
    auto* target = static_cast<IDropTarget*>(GetPropW(hwnd, L"OleDropTargetInterface"));
    Expect(target != nullptr, "the window takes drags");
    if (target != nullptr) {
        IDataObject* data = DraggedFile(gba);
        DWORD effect = DROPEFFECT_COPY | DROPEFFECT_MOVE;
        target->DragEnter(data, 0u, {}, &effect);
        Expect(effect == DROPEFFECT_COPY && FileDragOver(), "a file over the window shows");
        ui.Frames(2);
        ui.Shot("start-drag");
        target->DragLeave();
        Expect(!FileDragOver() && ui.session == nullptr, "taking it away again does nothing");
        effect = DROPEFFECT_COPY;
        target->DragEnter(data, 0u, {}, &effect);
        target->Drop(data, 0u, {}, &effect);
        data->Release();
        ui.Frames(3);
        Expect(!FileDragOver() && ui.session != nullptr, "dropping it starts the game");
        ui.app.CloseGame();
        ui.Frames(2);
    }
#endif

    // The files are not there, all but one: shown as missing, and still in the list after a click.
    const size_t listed = ui.app.settings_.recent_roms.size();
    ui.app.recents_stale_ = true;
    ui.Frames(2);
    Expect(ui.app.recents_.size() == listed && std::count_if(ui.app.recents_.begin(), ui.app.recents_.end(),
        [](const auto& game) { return game.missing; }) == static_cast<std::ptrdiff_t>(listed) - 1, "games whose files are gone are marked");
    ui.app.settings_.pinned_roms = {(gba.parent_path() / "Star Courier.nds").u8string()};
    ui.app.settings_.playtime[gba.u8string()] = 7260;
    ui.app.recents_stale_ = true;
    ui.Frames(2);
    Expect(ui.app.recents_.front().rom == (gba.parent_path() / "Star Courier.nds").u8string(), "a pinned game comes first");
    ui.Room();
    ui.Click("##start_content", "Star Courier");
    Expect(ui.app.error_.find("Cannot find") != std::string::npos && ui.app.settings_.recent_roms.size() == listed, "a missing game says so and stays listed");
    ui.Shot("start-missing");
    ui.Press(SDL_SCANCODE_ESCAPE);
    Expect(!ui.app.quit_ && ui.Find("Error", "OK") == nullptr, "Esc closes the message, not the program");
    if (const Item* item = ui.Find("##start_content", gba.stem().u8string())) {
        ui.PressMouse(static_cast<int>(item->box.GetCenter().x), static_cast<int>(item->box.GetCenter().y), SDL_BUTTON_RIGHT);
    }
    ui.Shot("start-menu");
    ui.Click("##Popup", "Pin to the top");
    Expect(ui.app.settings_.pinned_roms.count(gba.u8string()) == 1u, "the menu of a game pins it");
    if (const Item* item = ui.Find("##start_content", "Star Courier")) {
        ui.PressMouse(static_cast<int>(item->box.GetCenter().x), static_cast<int>(item->box.GetCenter().y), SDL_BUTTON_RIGHT);
    }
    ui.Click("##Popup", "Remove from this list");
    Expect(ui.app.settings_.recent_roms.size() == listed - 1u && ui.app.settings_.pinned_roms.size() == 1u, "and takes one out of the list");

    // The twinkle runs its course and lets the window sleep again.
    ui.app.sparkle_time_ = Clock::now();
    ui.Shot("start-sparkle");
    ui.app.awake_until_ = {};
    ui.app.sparkle_time_ = Clock::now() - std::chrono::seconds(1);
    ui.app.status_.clear();
    ui.Frames(1);
    SDL_FlushEvents(SDL_EVENT_FIRST, SDL_EVENT_LAST);
    ui.app.awake_until_ = std::min(ui.app.awake_until_, Clock::now());
    Expect(WaitSeconds(ui) > 0.5, "after the twinkle the start page sleeps");

    // By keyboard alone: Tab reaches the button, Enter presses it, and the shortcuts still work.
    ui.Press(SDL_SCANCODE_TAB);
    ui.Shot("start-keyboard");
    ui.Press(SDL_SCANCODE_RETURN);
    ui.Frames(2);
    Expect(ui.Find("Open ROM", "Cancel") != nullptr, "Tab and Enter open the file browser");
    ui.Click("Open ROM", "Cancel");
    ui.Press(SDL_SCANCODE_COMMA, SDL_KMOD_CTRL);
    Expect(ui.app.show_settings_, "Ctrl+, opens the settings from the start page");
    ui.app.settings_.theme = Theme::Dark;
}

// The tabs and the search above the recent games. Leaves the list as it was.
void StartPageFilter(const fs::path& gba) {
    Ui ui;
    App& app = ui.app;
    const auto listed = app.settings_.recent_roms;
    const auto pinned = app.settings_.pinned_roms;
    const auto resize = [&ui](int width, int height) {
        SDL_SetWindowSize(ui.app.window_, width, height);
        ui.Frames(3);
    };
    const auto shown = [&ui](const char* name) { return ui.Find("##start_content", name) != nullptr; };
    app.settings_.recent_roms.clear();
    app.settings_.pinned_roms.clear();
    app.recents_stale_ = true;
    ui.Frames(2);
    Expect(!shown("All") && !shown("##filter"), "with no recent games there is nothing to filter");
    for (const char* name : {"Moonlit Garden.nds", "Tiny Harbor.gba", "Pocket Trail.gb", "Prism Isle.gbc", "Moon Racers.GBA"}) {
        app.settings_.AddRecentRom((gba.parent_path() / name).u8string());
    }
    app.recents_stale_ = true;
    ui.Room();
    ui.Frames(2);
    struct Case { const char* tab; std::vector<const char*> games; };
    const std::vector<const char*> all = {"Moonlit Garden", "Tiny Harbor", "Pocket Trail", "Prism Isle", "Moon Racers"};
    for (const Case& c : {Case{"DS", {"Moonlit Garden"}}, Case{"GBA", {"Tiny Harbor", "Moon Racers"}}, Case{"GBC", {"Prism Isle"}},
             Case{"GB", {"Pocket Trail"}}, Case{"All", all}}) {
        ui.Click("##start_content", c.tab);
        for (const char* name : all) {
            const bool wanted = std::find(c.games.begin(), c.games.end(), name) != c.games.end();
            Expect(shown(name) == wanted, std::string(c.tab) + (wanted ? " shows " : " hides ") + name);
        }
    }
    ui.Click("##start_content", "##filter");
    ui.Type("mOOn");
    Expect(shown("Moonlit Garden") && shown("Moon Racers") && !shown("Tiny Harbor"), "typing finds games by part of their name, in any case");
    ui.Shot("start-filter");
    ui.Click("##start_content", "GBA");
    Expect(!shown("Moonlit Garden") && shown("Moon Racers"), "tab and search work together");
    ui.Click("##start_content", "GB");
    Expect(!shown("Moon Racers") && !shown("Pocket Trail") && shown("All"), "with no match the tabs stay");
    ui.Shot("start-filter-none");
    resize(400, 366);
    Expect(!shown("##filter") && shown("Pocket Trail"), "a small window has no search, and does not filter by it");
    for (const auto& [width, height] : {std::make_pair(256, 214), std::make_pair(480, 366), std::make_pair(720, 526), std::make_pair(1440, 1000)}) {
        resize(width, height);
        const Item* open = ui.Find("##start", "Open ROM...");
        const Item* last = ui.Find("##start_content", "GB");
        const std::string size = std::to_string(width) + " x " + std::to_string(height);
        Expect(open != nullptr && open->box.GetHeight() > 20.0f && open->box.Max.y <= static_cast<float>(height), "Open ROM is in view at " + size);
        Expect(last != nullptr && last->box.Max.x <= static_cast<float>(width), "the tabs fit at " + size);
        const Item* search = ui.Find("##start_content", "##filter");
        Expect((search != nullptr) == (width >= 420) && (search == nullptr || last == nullptr || search->box.Min.x >= last->box.Max.x),
            "the search is there and clear of the tabs at " + size);
        ui.Shot("start-filter-" + std::to_string(width));
    }
    app.settings_.recent_roms = listed;
    app.settings_.pinned_roms = pinned;
}

// What the graphics card is about to show at a place of the window.
std::array<uint8_t, 3> PixelAt(Ui& ui, int x, int y) {
    if (ui.app.using_software_) {
        auto& app = ui.app;
        if (app.filter_count_) {
            app.software_.Draw(app.picture_, app.previous_picture_, app.texture_width_, app.texture_height_,
                app.has_prev_, app.filter_quads_, app.filter_count_, app.FilterParams());
        }
        ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), app.software_.renderer());
        const SDL_Rect area{x, y, 1, 1};
        SDL_Surface* surface = SDL_RenderReadPixels(app.software_.renderer(), &area);
        SDL_Surface* rgba = surface ? SDL_ConvertSurface(surface, SDL_PIXELFORMAT_ABGR8888) : nullptr;
        std::array<uint8_t, 3> result{};
        if (rgba) std::copy_n(static_cast<const uint8_t*>(rgba->pixels), 3, result.data());
        SDL_DestroySurface(rgba);
        SDL_DestroySurface(surface);
        return result;
    }
    std::array<uint8_t, 4> pixel{};
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    glReadPixels(x, ui.WindowSize().second - 1 - y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel.data());
    return {pixel[0], pixel[1], pixel[2]};
}

void VideoFilters(const fs::path& gba) {
    Ui ui;
    ui.Drop(gba);
    ui.Settings("Video");
    for (const char* label : {"Graphics backend", "Graphics device (GPU)", "Video filter", "Filter intensity", "Handheld color correction", "LCD ghosting (frame blend)", "VSync"})
        Expect(ui.Find("/##page", label) != nullptr, std::string("Video page offers ") + label);
    ui.Click("/##page", "Handheld color correction");
    Expect(ui.app.settings_.color_correction, "color correction is enabled from the Video page");
    ui.Click("/##page", "LCD ghosting (frame blend)");
    Expect(ui.app.settings_.lcd_ghosting, "ghosting is enabled from the Video page");
    ui.app.show_settings_ = false;
    auto& app = ui.app;
    app.paused_ = true;
    app.status_.clear();
    app.settings_.integer_scaling = true;
    app.settings_.color_correction = false;
    app.settings_.lcd_ghosting = false;
    SDL_SetWindowSize(app.window_, 480, 320 + app.menu_height_ + app.StatusBarHeight());
    ui.Frames(2);
    std::array<SDL_Rect, 2> src{}, dst{};
    app.Screens(src, dst);
    app.picture_.assign(240 * 160, 0xFFFFFFFFu);
    app.UploadPicture();
    const int grid_x = dst[0].x + 60, grid_y = dst[0].y + 60;
    Expect(dst[0].w == 480 && dst[0].h == 320, "OpenGL draws at exactly 2x");
    Expect(PixelAt(ui, grid_x + 1, grid_y + 1)[0] == 255, "OpenGL Nearest leaves texel borders bright at 2x");
    app.settings_.video_filter = VideoFilter::LcdGrid;
    app.settings_.filter_strength = 100;
    Expect(PixelAt(ui, grid_x, grid_y)[0] == 255 && PixelAt(ui, grid_x + 1, grid_y)[0] == 214 &&
        PixelAt(ui, grid_x, grid_y + 1)[0] == 214 && PixelAt(ui, grid_x + 1, grid_y + 1)[0] == 214,
        "OpenGL LCD Grid darkens only the last row and column of each 2x texel");
    app.settings_.video_filter = VideoFilter::Nearest;
    SDL_SetWindowSize(app.window_, 960, 640 + app.menu_height_ + app.StatusBarHeight());
    ui.Frames(2);
    app.Screens(src, dst);
    app.picture_.assign(240 * 160, 0xFFFFFFFFu);
    app.UploadPicture();
    const int x = dst[0].x + 4 * 30 + 1, y = dst[0].y + 4 * 30;
    const auto plain = PixelAt(ui, x, y);
    Expect(plain[0] == 255, "nearest filter renders source pixels through the callback");
    app.InterfaceChanged();
    for (int filter = 1; filter < 7; ++filter) {
        app.settings_.video_filter = static_cast<VideoFilter>(filter);
        app.settings_.filter_strength = 100;
        app.behind_ = true;
        Expect(app.InterfaceChanged(), "changing a filter invalidates frame-skipping with an unchanged game frame");
        const auto pixel = PixelAt(ui, filter == 3 ? x + 2 : x, y);
        if (filter >= 3 && filter <= 5) Expect(*std::min_element(pixel.begin(), pixel.end()) < 250, "LCD and CRT masks change rendered pixels");
        else Expect(pixel[0] == plain[0], "interpolation preserves a solid white frame");
    }
    // A checkerboard distinguishes interpolation from nearest, and sharp interpolation preserves integer pixels.
    for (int row = 0; row < 160; ++row) for (int col = 0; col < 240; ++col)
        app.picture_[row * 240 + col] = col % 2 ? 0xFFFFFFFFu : 0xFF000000u;
    app.UploadPicture();
    const int sample_x = dst[0].x + 4 * 30 + 3;
    app.settings_.video_filter = VideoFilter::Nearest;
    const auto nearest = PixelAt(ui, sample_x, y);
    app.settings_.video_filter = VideoFilter::Bilinear;
    const auto bilinear = PixelAt(ui, sample_x, y);
    Expect(nearest[0] == 0 && bilinear[0] > 50 && bilinear[0] < 150, "bilinear blends neighboring source pixels");
    app.settings_.video_filter = VideoFilter::SharpBilinear;
    Expect(PixelAt(ui, sample_x, y)[0] < 5, "sharp bilinear preserves source pixels at an integer scale");
    for (int row = 0; row < 160; ++row) for (int col = 0; col < 240; ++col)
        app.picture_[row * 240 + col] = col >= row ? 0xFFFFFFFFu : 0xFF000000u;
    app.UploadPicture();
    app.settings_.video_filter = VideoFilter::EdgeSmooth;
    const auto diagonal = PixelAt(ui, dst[0].x + 4 * 30, dst[0].y + 4 * 30 + 3);
    Expect(diagonal[0] > 30 && diagonal[0] < 200, "edge smoothing rounds diagonal pixel corners");
    app.settings_.video_filter = VideoFilter::Nearest;
    app.picture_.assign(240 * 160, 0xFF0000FFu);
    app.UploadPicture();
    app.settings_.color_correction = true;
    const auto corrected = PixelAt(ui, x, y);
    Expect(corrected[1] > 0 && corrected[2] > 0, "handheld color correction compresses the source gamut");
    app.settings_.color_correction = false;
    app.settings_.lcd_ghosting = true;
    app.picture_.assign(240 * 160, 0xFF000000u);
    app.UploadPicture();
    // Draw directly before the next frame settles a repeated picture.
    const auto blended = PixelAt(ui, x, y);
    Expect(blended[0] > 90 && blended[0] < 140, "LCD ghosting blends the previous frame");
    app.UploadPicture();
    Expect(PixelAt(ui, x, y)[0] == 0, "a repeated frame settles without retaining a stale ghost");
    for (VsyncMode mode : {VsyncMode::On, VsyncMode::Adaptive, VsyncMode::Off}) {
        app.settings_.vsync = mode; ui.Frames(1);
        Expect(app.applied_vsync_ == mode, "VSync applies during the session");
    }
    app.settings_.video_filter = VideoFilter::Nearest;
    app.settings_.lcd_ghosting = false;
}

void VulkanWorkflow(const fs::path& gba) {
#if EMUGBDS_HAS_VULKAN
    Settings original;
    std::string error;
    original.Load(g_home / "emugbds.ini", error);
    Settings selected = original;
    selected.graphics_backend = GraphicsBackend::Vulkan;
    selected.gpu_device = "missing GPU used to verify automatic fallback";
    selected.Save(g_home / "emugbds.ini", error);
    {
        Ui ui;
        Expect(ui.ready, "Vulkan selection initializes or falls back cleanly");
        if (ui.ready && ui.app.using_vulkan_) {
            SDL_ShowWindow(ui.app.window_);
            ui.Frames(2);
            Expect(!ui.app.gpu_name_.empty() && ui.app.gl_context_ == nullptr, "Vulkan identifies its GPU without an OpenGL context");
            const auto discrete = std::find_if(ui.app.gpu_devices_.begin(), ui.app.gpu_devices_.end(), [](const auto& gpu) { return gpu.type == "Discrete"; });
            if (discrete != ui.app.gpu_devices_.end()) Expect(ui.app.gpu_name_ == discrete->name, "a missing GPU preference falls back to Auto and prefers the dedicated GPU");
#ifdef _WIN32 // the logo comes from app.rc
            Expect(ui.app.logo_ != 0, "Vulkan uploads the application logo");
#endif
            BannerIcon(ui, gba.parent_path());
            ui.Drop(gba);
            ui.app.settings_.lcd_ghosting = true;
            ui.app.settings_.color_correction = true;
            for (int filter = 0; filter < 7; ++filter) {
                ui.app.settings_.video_filter = static_cast<VideoFilter>(filter);
                ui.app.settings_.vsync = static_cast<VsyncMode>(filter % 3);
                SDL_SetWindowSize(ui.app.window_, 720 + 10 * filter, 560 + 10 * filter);
                ui.Frames(3);
                Expect(!ui.app.quit_ && ui.app.have_frame_, "Vulkan presents filtered game frames after resizing and changing VSync");
            }
            ui.app.SaveGameState(1);
            ui.app.RefreshSlots();
            Expect(ui.app.slots_[0].texture != 0, "Vulkan uploads the save-state thumbnail");
            ui.Settings("Video");
            ui.Frames(2);
            // Verify Vulkan multi-viewport pop-out dialogs render and tear down cleanly.
            ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_ViewportsEnable;
            ui.Frames(3);
            Expect(!ui.app.quit_ && ImGui::GetPlatformIO().Viewports.Size >= 2, "Vulkan pops Settings out into its own OS viewport");
            ui.app.show_settings_ = false;
            ui.Frames(2);
            ImGui::GetIO().ConfigFlags &= ~ImGuiConfigFlags_ViewportsEnable;
            Expect(ui.app.Diagnostics(false).find("Vulkan") != std::string::npos, "diagnostics report the active Vulkan backend");
            std::cout << "[Vulkan] presented all seven filters on " << ui.app.gpu_name_ << "\n";
        } else std::cout << "[Vulkan] unavailable on this machine; verified OpenGL fallback\n";
    }
    // Select every detected physical device explicitly on a fresh renderer.
    std::vector<VideoVulkan::Device> detected;
    { Ui ui; detected = ui.app.gpu_devices_; }
    for (const auto& device : detected) {
        selected.gpu_device = device.name;
        selected.Save(g_home / "emugbds.ini", error);
        Ui ui;
        Expect(ui.ready, "an explicit GPU preference initializes or falls back cleanly");
        if (ui.ready && ui.app.using_vulkan_) {
            Expect(ui.app.gpu_name_ == device.name, "Vulkan uses the explicitly selected physical device");
            ui.Drop(gba); ui.Frames(2);
            Expect(!ui.app.quit_ && ui.app.have_frame_, "the selected GPU presents game frames");
            std::cout << "[GPU] explicit selection: " << device.name << " (" << device.type << ")\n";
        }
    }
    selected.Save(g_home / "emugbds.ini", error);
    SDL_SetHint(SDL_HINT_VULKAN_LIBRARY, "emugbds-missing-vulkan-test.dll");
    {
        Ui fallback;
        Expect(fallback.ready && !fallback.app.using_vulkan_, "a missing Vulkan loader falls back to OpenGL cleanly");
    }
    SDL_ResetHint(SDL_HINT_VULKAN_LIBRARY);
    original.Save(g_home / "emugbds.ini", error);
#endif
}

void SoftwareWorkflow(const fs::path& gba) {
    Settings original;
    std::string error;
    original.Load(g_home / "emugbds.ini", error);
    Settings selected = original;
    selected.graphics_backend = GraphicsBackend::Software;
    selected.Save(g_home / "emugbds.ini", error);
    {
        Ui ui;
        Expect(ui.ready && ui.app.using_software_ && !ui.app.gl_context_, "Software initializes without a hardware graphics context");
        if (ui.ready && ui.app.using_software_) {
            auto& app = ui.app;
            SDL_ShowWindow(app.window_);
            BannerIcon(ui, gba.parent_path());
            ui.Drop(gba);
            Expect(app.have_frame_, "Software uploads real game frames");
#ifdef _WIN32 // the logo comes from app.rc
            Expect(app.logo_, "and the application logo");
#endif
            for (int filter = 0; filter < 7; ++filter) {
                app.settings_.video_filter = static_cast<VideoFilter>(filter);
                app.settings_.lcd_ghosting = true;
                app.settings_.color_correction = true;
                app.settings_.filter_strength = 100;
                app.settings_.vsync = static_cast<VsyncMode>(filter % 3);
                SDL_SetWindowSize(app.window_, 720 + 10 * filter, 560 + 10 * filter);
                ui.Frames(2);
                Expect(!app.quit_ && app.have_frame_ && app.applied_vsync_ == app.settings_.vsync, "Software presents every filter after resizing and changing VSync");
            }
            app.SaveGameState(1); app.RefreshSlots();
            Expect(app.slots_[0].texture != 0, "Software uploads a save-state thumbnail");
            // Read back the actual SDL render target: catches missing or incorrectly packed game textures.
            app.paused_ = true; app.settings_.video_filter = VideoFilter::Nearest;
            app.settings_.color_correction = app.settings_.lcd_ghosting = false;
            app.picture_.assign(size_t(app.texture_width_) * app.texture_height_, 0xFF0000FFu);
            app.UploadPicture();
            std::array<ScreenQuad, 2> quads{};
            quads[0] = {{0, 0, int(app.texture_width_), int(app.texture_height_)}, {0, 0, 480, 320}};
            const auto red = [&](int sample_x = 100, int sample_y = 100) {
                Expect(app.software_.Draw(app.picture_, app.previous_picture_, app.texture_width_, app.texture_height_, app.has_prev_, quads, 1, app.FilterParams()), "Software CPU filter draw succeeds");
                const SDL_Rect area{sample_x, sample_y, 1, 1};
                SDL_Surface* surface = SDL_RenderReadPixels(app.software_.renderer(), &area);
                SDL_Surface* rgba = surface ? SDL_ConvertSurface(surface, SDL_PIXELFORMAT_ABGR8888) : nullptr;
                std::array<uint8_t, 3> result{};
                if (rgba) std::copy_n(static_cast<const uint8_t*>(rgba->pixels), 3, result.data());
                Expect(rgba != nullptr, "Software framebuffer can be read back");
                SDL_DestroySurface(rgba); SDL_DestroySurface(surface);
                return result;
            };
            Expect(red() == std::array<uint8_t,3>{255,0,0}, "Software nearest preserves packed source colors");
            Expect(red(101, 101)[0] == 255, "Software Nearest leaves texel borders bright at 2x");
            app.settings_.video_filter = VideoFilter::LcdGrid;
            app.settings_.filter_strength = 100;
            Expect(red()[0] == 255 && red(101, 100)[0] == 214 && red(100, 101)[0] == 214 && red(101, 101)[0] == 214,
                "Software LCD Grid matches OpenGL's 2x texel pattern");
            app.settings_.video_filter = VideoFilter::Nearest;
            app.settings_.color_correction = true;
            const auto corrected = red();
            Expect(corrected[1] > 0 && corrected[2] > 0, "Software handheld gamut correction affects output pixels");
            app.settings_.color_correction = false; app.settings_.lcd_ghosting = true;
            app.picture_.assign(app.picture_.size(), 0xFF000000u); app.UploadPicture();
            const auto ghost = red();
            Expect(ghost[0] > 90 && ghost[0] < 140, "Software ghosting blends the previous frame");
            app.UploadPicture();
            Expect(red()[0] == 0, "Software repeated frames settle ghosting");
            app.settings_.lcd_ghosting = false;
            quads[0].dst = {0, 0, 960, 640};
            app.picture_.assign(app.picture_.size(), 0xFFFFFFFFu);
            for (VideoFilter filter : {VideoFilter::LcdGrid, VideoFilter::SubpixelLcd, VideoFilter::CrtScanlines}) {
                app.settings_.video_filter = filter;
                app.settings_.filter_strength = 0;
                Expect(red() == std::array<uint8_t,3>{255,255,255}, "zero Software mask intensity preserves the picture");
                app.settings_.filter_strength = 100;
                const auto masked = filter == VideoFilter::LcdGrid ? red(103, 100) : red();
                Expect(masked[0] < 250 || masked[1] < 250 || masked[2] < 250, "Software LCD/CRT masks respond to intensity");
            }
            for (size_t i = 0; i < app.picture_.size(); ++i)
                app.picture_[i] = (i % app.texture_width_) & 1u ? 0xFFFFFFFFu : 0xFF000000u;
            app.settings_.video_filter = VideoFilter::Nearest;
            Expect(red()[0] == 255, "Software nearest preserves a stripe edge");
            app.settings_.video_filter = VideoFilter::Bilinear;
            const auto linear = red()[0];
            Expect(linear > 50 && linear < 220, "Software bilinear interpolates between source pixels");
            app.settings_.video_filter = VideoFilter::SharpBilinear;
            Expect(red()[0] == 255, "Software sharp bilinear retains integer-scaled source pixels");
            for (size_t i = 0; i < app.picture_.size(); ++i)
                app.picture_[i] = i % app.texture_width_ >= i / app.texture_width_ ? 0xFFFFFFFFu : 0xFF000000u;
            app.settings_.video_filter = VideoFilter::EdgeSmooth;
            const auto edge = red(100, 103)[0];
            Expect(edge > 50 && edge < 200, "Software edge smoothing rounds a diagonal corner");
            Expect(app.Diagnostics(false).find("Software") != std::string::npos, "diagnostics identify Software rendering");
            std::cout << "[Software] presented all seven filters and verified framebuffer colors, correction, blending and thumbnails\n";
        }
    }
    // Exercise both fallback chains with deliberately unavailable hardware loaders.
    for (GraphicsBackend backend : {GraphicsBackend::OpenGL, GraphicsBackend::Vulkan}) {
        selected.graphics_backend = backend; selected.Save(g_home / "emugbds.ini", error);
        SDL_SetHint(SDL_HINT_OPENGL_LIBRARY, "emugbds-missing-opengl-test.dll");
        SDL_SetHint(SDL_HINT_VULKAN_LIBRARY, "emugbds-missing-vulkan-test.dll");
        { Ui fallback; Expect(fallback.ready && fallback.app.using_software_, "unavailable hardware backends fall back to Software"); }
        SDL_ResetHint(SDL_HINT_VULKAN_LIBRARY);
    }
    SDL_ResetHint(SDL_HINT_OPENGL_LIBRARY);
    original.Save(g_home / "emugbds.ini", error);
}

void Overlay(const fs::path& gba) {
    {
        Ui ui;
        App& app = ui.app;
        ui.Drop(gba);
        app.settings_.integer_scaling = false;
        SDL_SetWindowSize(app.window_, 720, 480 + 2 * app.menu_height_); // the picture reaches every edge
        app.paused_ = true;
        app.status_.clear();
        ui.Frames(3);
        app.picture_.assign(240u * 160u, 0xFFFFFFFFu);
        app.UploadPicture();
        const int x = 720 - static_cast<int>(ImGui::GetStyle().FramePadding.x * 2.0f);
        const int y = app.menu_height_ + static_cast<int>(ImGui::GetStyle().FramePadding.y * 1.5f);
        const auto plain = PixelAt(ui, x, y);
        Expect(plain[0] == 255u, "the picture is there");
        ui.Click("##MainMenuBar", "View");
        ui.Click("##Menu", "Frame times and sound gaps");
        Expect(app.settings_.show_fps && app.settings_.show_frame_times, "one click shows speed, frame times and sound gaps");
        SDL_SetWindowSize(app.window_, 720, 480 + 2 * app.menu_height_);
        ui.Frames(2);
        app.paused_ = false;
        app.options_.uncapped = false;
        app.frame_stats_skip_ = 0u;
        app.fps_time_ = Clock::now();
        ui.Frames(65); // a second and a bit, for the numbers
        Expect(app.shown_average_ms_ > 10.0 && app.shown_average_ms_ < 200.0 && app.shown_longest_ms_ >= app.shown_average_ms_,
            "the frame times of the last second are measured (avg=" + std::to_string(app.shown_average_ms_) +
            " max=" + std::to_string(app.shown_longest_ms_) + ")");
        ui.Shot("overlay");
        SDL_SetWindowSize(app.window_, 720, 480 + 2 * app.menu_height_);
        app.paused_ = true;
        app.status_.clear();
        ui.Frames(3);
        app.picture_.assign(240u * 160u, 0xFFFFFFFFu);
        app.UploadPicture();
        Expect(PixelAt(ui, x, y)[0] < 200u, "the overlay is in front of the picture, with the status bar on");
        ui.Frames(1);
        Expect(!app.InterfaceChanged(), "and costs no drawing while its numbers stand still");
        ui.Press(SDL_SCANCODE_F3);
        app.picture_.assign(240u * 160u, 0xFFFFFFFFu);
        app.UploadPicture();
        Expect(!app.settings_.show_fps && PixelAt(ui, x, y)[0] == 255u, "F3 takes all of it away");
        ui.Press(SDL_SCANCODE_F3);
        Expect(app.settings_.show_fps && app.settings_.show_frame_times, "and brings it back as it was");
        app.settings_.integer_scaling = false;
    }
    Ui ui;
    Expect(ui.app.settings_.show_frame_times, "the overlay is remembered");
    ui.app.settings_ = {};
}

bool HasRow(const App& app, const std::string& name, const std::string& value) {
    return std::any_of(app.properties_.begin(), app.properties_.end(), [&](const App::InfoRow& row) { return row.name == name && row.value.find(value) != std::string::npos; });
}

void PropertiesAndReport(const fs::path& gba, const fs::path& nds) {
    const fs::path folder = gba.parent_path() / "Zebediah Quill";
    fs::create_directories(folder);
    const fs::path rom = folder / "Hidden Treasure.gba";
    const fs::path card = folder / "Hidden Card.nds";
    fs::copy_file(gba, rom);
    fs::copy_file(nds, card);
    Write(folder / "seven.bin", std::vector<uint8_t>(100u));
    Write(folder / "nine.bin", std::vector<uint8_t>(0x1000u, 0xFFu));

    Ui ui;
    App& app = ui.app;
    app.settings_.nds_bios7 = (folder / "seven.bin").u8string();
    app.settings_.nds_bios9 = (folder / "nine.bin").u8string();
    app.settings_.playtime[rom.u8string()] = 7265;
    app.settings_.AddRecentRom(rom.u8string());
    app.recents_stale_ = true;
    ui.Room();

    // From the start page, with nothing running.
    if (const Item* item = ui.Find("##start_content", "Hidden Treasure")) {
        ui.PressMouse(static_cast<int>(item->box.GetCenter().x), static_cast<int>(item->box.GetCenter().y), SDL_BUTTON_RIGHT);
    }
    ui.Click("##Popup", "Properties...");
    Expect(app.show_properties_ && !ui.session && HasRow(app, "Title", "TESTGBADEMO") && HasRow(app, "Game code", "EGBD (Germany)") && HasRow(app, "Save chip", "SRAM") &&
        HasRow(app, "Header", "changed") && HasRow(app, "ROM size", "64 KB (65536 bytes)") && HasRow(app, "Played", "2 h 1 min") && HasRow(app, "In-game save", "none yet") &&
        HasRow(app, "Folder", "Zebediah Quill"), "the properties of a game that is not running");
    ui.Shot("properties");
    ui.Press(SDL_SCANCODE_ESCAPE);
    Expect(!app.show_properties_ && !app.quit_, "Esc closes them");

    // The BIOS page says what each file is.
    ui.Settings("BIOS files");
    Expect(!app.bios_[0].bad && app.bios_[1].bad && app.bios_[1].text.find("100 bytes") != std::string::npos && app.bios_[2].bad &&
        app.bios_[2].text.find("blank") != std::string::npos && !app.bios_[3].bad && app.bios_[3].text.find("built-in") != std::string::npos,
        "a wrong, a blank and a missing BIOS file are told apart");
    Expect(app.ds_menu_missing_.find("firmware") != std::string::npos, "and what the DS menu lacks is named");
    ui.Shot("settings-bios-status");
    ui.Press(SDL_SCANCODE_ESCAPE);
    ui.Drop(rom);
    Expect(ui.session && app.notices_.empty(), "a GBA game says nothing about DS files");
    ui.Drop(card);
    Expect(ui.session && app.notices_.size() == 2u, "a DS game does");
    ui.Shot("bios-notices");
    ui.Drop(rom);

    // The report: nothing that says who, where or which game, until asked for.
    const auto finds = [&app](const char* word) { return app.report_.find(word) != std::string::npos; };
    const auto is_private = [&] {
        bool clean = !finds("Zebediah") && !finds("Hidden") && !finds(":\\") && !finds("roms") && !finds("seven.bin") && !finds(".sav") && !finds("emugbds-ui-");
        for (const char* name : {"USERNAME", "USERPROFILE", "COMPUTERNAME"}) {
            const char* value = std::getenv(name);
            clean = clean && (value == nullptr || std::string(value).size() < 3u || !finds(value));
        }
        return clean;
    };
    ui.Click("##MainMenuBar", "Tools");
    ui.Click("##Menu", "Diagnostic report...");
    Expect(app.show_report_ && is_private() && !finds("TESTGBADEMO") && !finds("EGBD"), "the report names no person, folder, file or game");
    Expect(finds("Running: GBA") && finds("Save chip: 32 KB SRAM") && finds("DS ARM7 BIOS: file refused, built in") && finds("DS ARM9 BIOS: in use, but blank") &&
        finds("sound gaps") && finds("Gamepads: "), "and has what a bug report needs");
    Expect(!fs::exists(g_home / "reports"), "nothing is written before Save");
    ui.Shot("report");
    ui.Click("Diagnostic report", "Save report");
    Expect(!app.report_path_.empty() && app.report_path_.parent_path() == g_home / "reports", "Save writes it to the reports folder");
    std::vector<uint8_t> saved = Bytes(app.report_path_);
    Expect(std::string(saved.begin(), saved.end()) == app.report_, "exactly as it was shown");
    ui.Click("Diagnostic report", "Name the game (title and code from its header)");
    Expect(is_private() && finds("TESTGBADEMO") && finds("EGBD"), "the game is named only when asked for, and still no file or folder");
    app.OpenReport();
    Expect(!app.report_names_game_ && !finds("TESTGBADEMO") && !finds("EGBD"), "each new report starts anonymous");
    app.CloseGame();
    app.OpenReport();
    Expect(finds("Running: no game") && is_private(), "it works with no game running, too");
    app.show_report_ = false;
    ui.Click("##MainMenuBar", "Tools");
    ui.Click("##Menu", "About emuGBDS");
    Expect(ui.Find("About emuGBDS", "Release page") != nullptr, "About says where new versions are");
    ui.Shot("about");
    ui.Click("About emuGBDS", "Diagnostic report...");
    Expect(app.show_report_ && ui.Find("About emuGBDS", "Close") == nullptr, "About leads to it");
    app.settings_ = {};

    // The built-in BIOS lacks the music player: said once.
    std::vector<uint8_t> music = Bytes(gba);
    const std::array<uint32_t, 2> code = {0xEF200000u, 0xEAFFFFFDu}; // SWI 20h (the first of its functions), for ever
    std::memcpy(music.data(), code.data(), sizeof(code));
    Write(folder / "music.gba", music);
    ui.Drop(folder / "music.gba");
    app.fps_time_ -= std::chrono::seconds(2);
    ui.Frames(2);
    Expect(ui.session && app.notices_.size() == 1u && app.notices_[0].find("built-in replacement lacks") != std::string::npos, "a game that needs the real BIOS says so");
    app.notices_.clear();
    app.fps_time_ -= std::chrono::seconds(2);
    ui.Frames(2);
    Expect(app.notices_.empty(), "once");
    app.CloseGame();
    app.settings_ = {};
}

std::vector<std::pair<std::string, std::vector<uint8_t>>> AllFiles() {
    std::vector<std::pair<std::string, std::vector<uint8_t>>> files;
    for (const auto& entry : fs::recursive_directory_iterator(g_home.parent_path())) {
        if (entry.is_regular_file() && entry.path().extension() != ".lock") { // a held one cannot be read
            files.emplace_back(entry.path().u8string(), Bytes(entry.path()));
        }
    }
    std::sort(files.begin(), files.end());
    return files;
}

void PerformanceMonitor(const fs::path& gba) {
    Ui ui;
    App& app = ui.app;
    app.options_.uncapped = false; // real speed, for real numbers
    ui.Drop(gba);
    app.frame_stats_skip_ = 0u;
    ui.Room();
    ui.Press(SDL_SCANCODE_F1);
    ui.Frames(70);
    Expect(ui.Find("CPU / IO", "Performance monitor") != nullptr && app.monitor_.working_set().empty(), "the monitor starts closed, and closed it measures nothing");
    const auto files = AllFiles();
    ui.Click("CPU / IO", "Performance monitor");
#ifdef _WIN32 // ReadProcessUsage has no numbers elsewhere
    Expect(app.monitor_.working_set().size() == 1u && !app.monitor_.cpu_share(), "opening it takes one reading");
#endif
    ui.Frames(135);
#ifdef _WIN32
    const size_t readings = app.monitor_.working_set().size();
    Expect(readings >= 2u && readings <= 20u, "then about one a second, not one a frame: " + std::to_string(readings));
    PROCESS_MEMORY_COUNTERS_EX memory{};
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory));
    const ProcessUsage usage = app.monitor_.usage();
    const auto close_to = [](const std::optional<uint64_t>& ours, uint64_t windows) {
        return ours && std::abs(static_cast<double>(*ours) - static_cast<double>(windows)) < 64.0 * 1024.0 * 1024.0;
    };
    Expect(close_to(usage.working_set, memory.WorkingSetSize) && close_to(usage.private_bytes, memory.PrivateUsage) &&
        close_to(usage.peak_working_set, memory.PeakWorkingSetSize) && *usage.peak_working_set >= *usage.working_set, "the memory is what Windows says");
    Expect(app.monitor_.cpu_share() && *app.monitor_.cpu_share() > 0.0 && usage.processors >= 1, "and the CPU share is measured");
#endif
    Expect(!app.power_.empty(), "power says something, also where there is no battery");
    app.status_.clear();
    ui.Shot("performance-monitor");
    app.settings_.theme = Theme::Light;
    app.ApplyLook();
    ui.Frames(2);
    ui.Shot("performance-monitor-light");
    app.settings_.theme = Theme::System;
    app.ApplyLook();
    ui.Click("CPU / IO", "Performance monitor");
    const size_t kept = app.monitor_.working_set().size();
    ui.Frames(70);
    Expect(app.monitor_.working_set().size() == kept, "closed again, it stops");
    ui.Click("CPU / IO", "Performance monitor");
    ui.Press(SDL_SCANCODE_F1);
    ui.Frames(1);
    const size_t before = app.monitor_.working_set().size();
    ui.Frames(70);
    Expect(!app.show_debug_ && app.monitor_.working_set().size() == before, "and so it does with the whole panel closed");
    Expect(AllFiles().size() == files.size(), "it writes no file");

    app.CloseGame();
    ui.Press(SDL_SCANCODE_F1);
    ui.Frames(2);
    Expect(app.show_debug_ && !ui.session, "without a game it still shows the program's own numbers");
    ui.Shot("performance-monitor-no-game");
    Expect(App::PowerText(SDL_POWERSTATE_UNKNOWN, -1) == "Not available" && App::PowerText(SDL_POWERSTATE_NO_BATTERY, -1) == "Plugged in, no battery" &&
        App::PowerText(SDL_POWERSTATE_ON_BATTERY, 41) == "On battery, 41%" && App::PowerText(SDL_POWERSTATE_CHARGING, -1) == "Plugged in, charging, charge unknown",
        "every power state has words");
}

void MemoryViewer(const fs::path& gba, const fs::path& nds) {
    Ui ui;
    App& app = ui.app;
    ui.Click("##MainMenuBar", "Tools");
    const Item* item = ui.Find("##Menu", "Memory viewer");
    Expect(item != nullptr && !item->enabled, "with no game there is no memory to view");
    ui.Press(SDL_SCANCODE_ESCAPE);

    for (const bool on_gba : {true, false}) {
        ui.Drop(on_gba ? gba : nds);
        ui.Frames(5);
        app.SetPaused(true);
        ui.Room();
        app.status_.clear();
        const auto& regions = MemoryRegions(on_gba);
        // What the game sees later: all of the console, and the diagnostics' counters.
        const auto state = [&] {
            std::vector<uint8_t> bytes;
            std::string error;
            Expect((on_gba ? ui.session->gba().SaveState(bytes, error) : ui.session->ds().SaveState(bytes, error)) && !bytes.empty(), "a state for comparing");
            return bytes;
        };
        const auto logged = [&]() -> std::pair<std::map<uint32_t, uint64_t>, std::map<uint32_t, uint64_t>> {
            if (on_gba) {
                return {}; // the DS is not there
            }
            const inds::MemoryBus& bus = ui.session->ds().core().memory();
            return {bus.arm9_unmapped().reads, bus.arm7_unmapped().reads};
        };
        const std::vector<uint8_t> state_before = state();
        const auto logged_before = logged();
        const auto files = AllFiles();

        ui.Click("##MainMenuBar", "Tools");
        ui.Click("##Menu", "Memory viewer");
        Expect(app.show_memory_, "it opens from the Tools menu");
        ui.Frames(2);
        const auto rows = [] { return std::count_if(g_items.begin(), g_items.end(), [](const Item& any) { return any.label == "##row"; }); };
        Expect(rows() > 5 && rows() < 60, "only the rows in sight are read: " + std::to_string(rows()));
        const auto type = [&](const char* address) {
            ui.Click("Memory viewer", "##address");
            ui.Type(address);
            ui.Click("Memory viewer", "Go");
        };
        size_t& index = app.memory_region_[on_gba ? 0u : 1u];
        for (size_t i = 0u; i < regions.size(); ++i) {
            const MemoryRegion& region = regions[i];
            char address[16];
            std::snprintf(address, sizeof(address), "%08X", region.base + region.size - 1u);
            type(address);
            Expect(index == i && !app.memory_bad_address_, std::string("the last byte of ") + region.name + " is found");
            ui.Frames(2);
            Expect(rows() >= 1 && rows() < 60, "and its row is there");
            Expect(!app.ReadMemory(region, region.size) && !app.ReadMemory(region, 0xFFFFFFFFu), "nothing is read past the end");
        }
        for (const char* address : {"04000000", "0", "FFFFFFFF", "123456789"}) {
            const size_t stays = index;
            type(address);
            Expect(app.memory_bad_address_ && index == stays, std::string("no such region: ") + address);
        }
        ui.Shot(on_gba ? "memory-viewer-bad-address" : "memory-viewer-ds-unmapped");
        Expect(state() == state_before && logged() == logged_before, "looking at all of it changes nothing in the console");
        Expect(AllFiles() == files, "or on the disk");

        // Known bytes, put there by the test.
        const char text[] = "emuGBDS ##memory";
        for (uint32_t i = 0u; i < 16u; ++i) {
            const uint32_t at = 0x02000120u + i;
            if (on_gba) {
                const_cast<ingba::MemoryBus&>(ui.session->gba().core().bus()).Write8(at, static_cast<uint8_t>(text[i]));
            } else {
                const_cast<inds::MemoryBus&>(ui.session->ds().core().memory()).arm9().Write8(at, static_cast<uint8_t>(text[i]));
            }
        }
        const std::string row = app.MemoryRow(regions[0], 0x12u);
        Expect(row == "02000120   65 6D 75 47 42 44 53 20  23 23 6D 65 6D 6F 72 79   emuGBDS ##memory", "a row has address, bytes and letters: " + row);
        type("0x02000125"); // the x does not get into the field
        Expect(index == 0u && app.memory_marked_ == 0x02000125u, "an address may be pasted with 0x");
        ui.Shot(on_gba ? "memory-viewer-gba" : "memory-viewer-ds");
        if (!on_gba) {
            const auto bg = std::find_if(regions.begin(), regions.end(), [](const MemoryRegion& any) { return any.base == 0x06200000u; });
            const_cast<inds::MemoryBus&>(ui.session->ds().core().memory()).arm9().Write8(0x04000242u, 0u); // VRAMCNT_C
            Expect(app.MemoryRow(*bg, 0u).find("-- --") != std::string::npos, "unmapped memory is shown as such, not as zeros");
        }
        // The game goes on behind it, and closing the game leaves nothing to read.
        app.SetPaused(false);
        ui.Frames(5);
        Expect(app.show_memory_ && ui.session != nullptr, "it stays open while the game runs");
        app.CloseGame();
        ui.Frames(2);
        Expect(rows() == 0 && !app.ReadMemory(regions[0], 0u) && !app.GoToMemory("02000000"), "with the game closed it is empty");
        app.show_memory_ = false;
        app.memory_marked_.reset();
        ui.Frames(1);
    }
    app.settings_ = {};
}

void SaveStates(const fs::path& gba, const fs::path& other) {
    Ui ui;
    ui.Drop(gba);
    Expect(ui.session != nullptr, "a dropped ROM starts");
    if (!ui.session) {
        return;
    }
    ui.Drop(gba.parent_path() / "gba_bios.bin");
    Expect(ui.session != nullptr && ui.app.error_.find("Not a GB, GBC, GBA or DS ROM") != std::string::npos,
        "a dropped file that is no ROM says so and leaves the game running");
    ui.Click("Error", "OK");

    ui.Frames(30);
    const fs::path first = ui.app.StatePath();
    Expect(ReadSlotInfo(first).used == false, "no state yet");
    ui.Press(SDL_SCANCODE_F5);
    SlotInfo info = ReadSlotInfo(first);
    Expect(info.used && info.width == 120u && info.height == 80u && info.time != 0 && info.played >= 1u, "F5 writes slot 1 with a picture, a time and the playing time");
    ui.app.settings_.playtime[ui.app.game_key_] = 7200;
    ui.app.played_ = 65.5;
    ui.Press(SDL_SCANCODE_F5);
    const uint32_t played = ReadSlotInfo(first).played;
    Expect(played >= 7265u && played <= 7270u, "which counts earlier sessions and this one");
    ui.app.settings_.playtime.clear();
    ui.app.played_ = 0.0;

    const uint8_t save_then = SaveByte(ui);
    const uint64_t frame_then = ui.session->gba().core().frame_counter();
    ui.Frames(60);
    const uint8_t save_later = SaveByte(ui);
    Expect(save_later != save_then, "the game keeps writing its save");
    ui.app.paused_ = true;
    ui.Press(SDL_SCANCODE_F7);
    Expect(ui.session->gba().core().frame_counter() <= frame_then + 1u, "F7 goes back to the state");
    Expect(static_cast<uint8_t>(save_then - SaveByte(ui)) < 10u, "with the in-game save it was made with, a few frames before the first look");
    const fs::path file = fs::path(gba).replace_extension(".sav");
    Expect(Bytes(file).at(0) == save_later, "and the later one is in the save file");
    Expect(ui.app.notices_.size() == 1u && ui.app.notices_[0].find("Save backups") != std::string::npos, "which a notice says");
    ui.Shot("state-with-older-save");
    ui.Click("##notices", "Dismiss");
    ui.app.paused_ = false;

    // A 0.4.0 file in the same place: the state alone.
    std::vector<uint8_t> state;
    std::string error;
    Expect(ReadSlotState(first, state, error), "slot 1 reads");
    // Simulate a pre-cartridge header. Cancel before deserialization, even after a modern state was loaded.
    auto legacy = state;
    legacy.at(4) = 8u;
    Write(first, legacy);
    ui.app.paused_ = true;
    const auto before_cancel = ui.session->gba().core().frame_counter();
    const auto disk_before_cancel = Bytes(file);
    ui.Press(SDL_SCANCODE_F7);
    Expect(ui.Find("Save state", "Load anyway") != nullptr, "F7 warns before loading a legacy state");
    ui.Click("Save state", "Cancel");
    Expect(before_cancel == ui.session->gba().core().frame_counter() && Bytes(file) == disk_before_cancel &&
        !ui.app.error_popup_, "cancelling leaves the running game and battery save alone");
    ui.app.paused_ = false;
    Write(first, state);
    ui.Frames(20);
    ui.app.paused_ = true;
    ui.Press(SDL_SCANCODE_F7);
    Expect(ui.app.status_ == "State loaded" && ui.session->gba().core().frame_counter() <= frame_then + 1u,
        "a state file without the gallery part still loads with F7");
    ui.app.paused_ = false;

    ui.Room();
    ui.Press(SDL_SCANCODE_F6);
    Expect(ui.Find("Save states", "Save###save1") != nullptr, "F6 opens the save states");
    ui.Click("Save states", "Save###save2");
    ui.Click("Save states", "Save###save3");
    const fs::path second = SlotPath(first, 2);
    const fs::path third = SlotPath(first, 3);
    Expect(ReadSlotInfo(second).used && ReadSlotInfo(third).used, "an empty slot saves at once");
    ui.Click("Save states", "Rename###rename2");
    ui.Type("Before the b\xC3\xB6ss");
    ui.Click("Save state", "Rename");
    Expect(ReadSlotInfo(second).name == "Before the b\xC3\xB6ss", "a slot can be named");
    ui.Shot("save-states");

    const std::vector<uint8_t> before = Bytes(second);
    ui.Frames(5);
    ui.Click("Save states", "Save###save2");
    Expect(Bytes(second) == before, "a used slot asks before it is replaced");
    ui.Shot("replace-dialog");
    ui.Click("Save state", "Cancel");
    Expect(Bytes(second) == before, "Cancel keeps the old state");
    ui.Click("Save states", "Save###save2");
    ui.Click("Save state", "Replace");
    Expect(Bytes(second) != before && ReadSlotInfo(second).name == "Before the b\xC3\xB6ss", "Replace saves and keeps the name");

    ui.Click("Save states", "Delete###delete3");
    ui.Click("Save state", "Cancel");
    Expect(fs::exists(third), "Cancel keeps the state");
    ui.Click("Save states", "Delete###delete3");
    ui.Drop(other); // another game starts while the dialog is open
    Expect(fs::exists(third) && ui.app.StatePath() != first, "a dialog about another game's state does nothing");
    Expect(!ui.app.slots_[1].info.used, "the gallery shows the new game's slots");
    ui.Drop(gba);
    ui.Click("Save states", "Delete###delete3");
    ui.Click("Save state", "Delete");
    Expect(!fs::exists(third) && fs::exists(second) && fs::exists(first), "Delete removes that one state");

    // Damaged on disk: refused, and the game goes on.
    std::vector<uint8_t> damaged = Bytes(second);
    damaged[1000] ^= 0x10u;
    Write(second, damaged);
    const uint64_t frame = ui.session->gba().core().frame_counter();
    ui.Click("Save states", "###picture2");
    Expect(ui.app.error_.find("damaged") != std::string::npos && ui.session->gba().core().frame_counter() > frame,
        "a damaged state is refused and the game goes on");
    ui.Click("Error", "OK");
    Expect(Bytes(second) == damaged, "and its file is left alone");
}

// Esc belongs to the panel while it is in front; every other key still goes to the game.
void DebugPanelEscape(const fs::path& gba) {
    Ui ui;
    App& app = ui.app;
    for (const bool game : {false, true}) {
        const std::string when = game ? " with a game" : " without a game";
        if (game) {
            ui.Drop(gba);
        }
        ui.Room();
        ui.Press(SDL_SCANCODE_F1);
        ui.Click("CPU / IO", "Performance monitor"); // gives it the focus
        Expect(app.show_debug_ && app.debug_focus_, "the CPU / IO panel is in front" + when);
        if (game) {
            SDL_Event event{};
            event.type = SDL_EVENT_KEY_DOWN;
            event.key.windowID = SDL_GetWindowID(app.window_);
            event.key.scancode = app.bindings_[0];
            event.key.down = true;
            SDL_PushEvent(&event);
            ui.Frames(1);
            Expect((app.held_mask_ & 1u) != 0u, "the game still gets its keys");
            ui.Press(app.bindings_[0]);
        }
        ui.Press(SDL_SCANCODE_ESCAPE);
        Expect(!app.show_debug_ && !app.quit_ && !app.ask_quit_ && !app.popup_open_, "Esc closes only the CPU / IO panel" + when);
    }
    ui.Press(SDL_SCANCODE_ESCAPE);
    Expect(app.popup_open_ && !app.quit_, "the next Esc asks about leaving the game");
}

// What `emugbds --interactive --load-state <file>` does.
void LoadStateOption(const fs::path& gba) {
    fs::path state;
    uint64_t saved_at = 0u;
    {
        Ui ui;
        ui.Drop(gba);
        ui.Frames(40);
        ui.app.SaveGameState(1);
        saved_at = ui.session->gba().core().frame_counter();
        state = SlotPath(ui.app.StatePath(), 1);
    }
    const auto run = [&](const fs::path& file, bool game, std::string& error) {
        AppOptions options = Ui::Options();
        options.has_rom = game;
        if (game) options.boot.gba_rom_path = gba;
        options.frame_limit = 3u;
        options.load_state = file;
        std::unique_ptr<Session> session;
        uint64_t frames = 0u;
        error.clear();
        const bool ok = RunApp(options, session, frames, error);
        return std::make_pair(ok, ok && session ? session->gba().core().frame_counter() : 0u);
    };
    std::string error;
    Expect(run({}, true, error) == std::make_pair(true, uint64_t{3u}), "without a state the game starts from the beginning");
    Expect(saved_at > 30u && run(state, true, error) == std::make_pair(true, saved_at + 3u), "with one it goes on from there");
    const auto fails = [&](const fs::path& file, bool game) { return !run(file, game, error).first && error.find("Could not load the state: ") == 0u; };
    Expect(fails(g_home / "no-such.state", true), "a missing state ends the program with an error");
    const fs::path broken = g_home / "broken.state";
    Write(broken, std::vector<uint8_t>(64u, 0x42u));
    Expect(fails(broken, true), "and so does a broken one");
    Expect(fails(state, false), "or one without a game");
    fs::remove(broken);
    fs::remove(state);
}

// A sideways screen has the same scale as an upright one, so a filter is as strong.
void RotatedFilters(const fs::path& nds) {
    Ui ui;
    App& app = ui.app;
    ui.Drop(nds);
    const Settings original = app.settings_;
    app.paused_ = true;
    app.settings_.ds_scale = 2;
    app.settings_.filter_strength = 100;
    for (const VideoFilter filter : {VideoFilter::SubpixelLcd, VideoFilter::CrtScanlines}) {
        app.settings_.video_filter = filter;
        std::array<int, 4> light{};
        for (int turn = 0; turn < 4; ++turn) {
            app.settings_.ds_rotation = turn * 90;
            app.ResizeWindow();
            ui.Frames(2);
            app.picture_.assign(app.picture_.size(), 0xFFFFFFFFu);
            app.UploadPicture();
            std::array<SDL_Rect, 2> src{}, dst{};
            app.Screens(src, dst);
            for (int i = 0; i < 4; ++i) { // the four window pixels of one console pixel
                for (const int c : PixelAt(ui, dst[0].x + 40 + i % 2, dst[0].y + 40 + i / 2)) light[static_cast<size_t>(turn)] += c;
            }
        }
        const auto [low, high] = std::minmax_element(light.begin(), light.end());
        Expect(*high < 12 * 255 && *high - *low <= 12, "filter " + std::to_string(static_cast<int>(filter)) + " is as strong at every rotation: " +
            std::to_string(*low) + " to " + std::to_string(*high));
    }
    app.settings_ = original;
}

void PerGameVideo(const fs::path& gba) {
    Ui ui;
    App& app = ui.app;
    ui.Drop(gba);
    const Settings original = app.settings_;
    app.paused_ = true;
    app.settings_.lcd_ghosting = false;
    app.settings_.games[app.game_key_].lcd_ghosting = true;
    app.has_prev_ = true;
    ui.Frames(2);
    Expect(!app.has_prev_, "a game's own LCD ghosting settles while it is paused");

    app.settings_.video_filter = VideoFilter::Nearest;
    ui.Settings("Video");
    const Item* intensity = ui.Find("/##page_", "Filter intensity");
    Expect(intensity != nullptr && !intensity->enabled, "Nearest has no intensity");
    app.settings_.games[app.game_key_].video_filter = VideoFilter::LcdGrid;
    ui.Frames(1);
    intensity = ui.Find("/##page_", "Filter intensity");
    Expect(intensity != nullptr && intensity->enabled, "but the filter the game has for itself does");

    app.show_settings_ = false;
    SDL_SetWindowSize(app.window_, 512, 424);
    ui.Frames(3);
    app.show_settings_ = true; // takes its size from the window as it opens
    ui.Frames(3);
    const auto& windows = ImGui::GetCurrentContext()->Windows;
    const auto page = std::find_if(windows.begin(), windows.end(), [](const ImGuiWindow* window) {
        return window->WasActive && std::string(window->Name).find("/##page_") != std::string::npos; });
    Expect(page != windows.end() && (*page)->ScrollbarX && (*page)->ScrollMax.x > 0.0f && (*page)->OuterRectClipped.Max.x <= 512.0f, "a small window can scroll Settings sideways");
    app.show_settings_ = false;

    // A window someone sees stays within the screen.
    app.settings_.games.clear();
    app.settings_.gba_scale = 50;
    app.options_.hidden = false;
    app.ResizeWindow();
    app.options_.hidden = true;
    SDL_Rect screen{};
    Expect(SDL_GetDisplayUsableBounds(SDL_GetDisplayForWindow(app.window_), &screen) && ui.WindowSize().first <= screen.w &&
        ui.WindowSize().second <= screen.h, "a window larger than the screen is made to fit");
    app.settings_ = original;
}

void PerGameSettings(const fs::path& gba, const fs::path& other) {
    {
        Ui ui;
        ui.Drop(gba);
        ui.app.settings_.volume = 50;
        ui.Settings("This game");
        ui.Shot("this-game-inherits");
        ui.Click("/##page_", "Window size");
        ui.app.settings_.gba_scale = 4; // the game keeps the size it had when ticked
        Expect(ui.app.Scale() == 2, "a ticked setting starts from the value for all games and stays the game's own");
        ui.Click("/##page_", "##own_scale");
        ui.Click("##Combo", "3x");
        Expect(ui.app.Scale() == 3 && ui.app.settings_.gba_scale == 4, "its window size is its own");
        ui.app.ResizeWindow();
        Expect(
            ui.WindowSize() == std::make_pair(720, 480 + 2 * ui.app.menu_height_), "its window size applies at once");
        ui.Click("/##page_", "Sound");
        ui.Press(SDL_SCANCODE_M);
        Expect(ui.app.Muted() && !ui.app.settings_.muted, "M mutes the game that has its own sound");
        ui.Click("/##page_", "Controls");
        ui.Click("/##page_", "Q###keyA");
        ui.Press(SDL_SCANCODE_K);
        Expect(ui.app.Keys()[0] == "K" && ui.app.settings_.keys[0] == "Q", "a key set here is this game's alone");
        Expect(ui.app.bindings_[0] == SDL_SCANCODE_K, "and is what the game listens to");
        ui.Shot("this-game-own");

        ui.Drop(other);
        Expect(ui.app.Scale() == 4 && !ui.app.Muted() && ui.app.bindings_[0] == SDL_SCANCODE_Q &&
            ui.WindowSize() == std::make_pair(960, 640 + 2 * ui.app.menu_height_), "another game follows the settings for all games");
    }
    Ui ui;
    ui.Drop(gba);
    Expect(ui.app.Scale() == 3 && ui.app.Muted() && ui.app.bindings_[0] == SDL_SCANCODE_K && ui.app.Volume() == 50,
        "a game's own settings are there after a restart");
    ui.Settings("This game");
    ui.Click("/##page_", "Controls"); // untick: the long table makes room for the button below it
    Expect(ui.app.bindings_[0] == SDL_SCANCODE_Q, "unticking follows the settings for all games again");
    ui.Click("/##page_", "Use the settings for all games");
    Expect(ui.app.settings_.games.empty() && ui.app.Scale() == 4 && !ui.app.Muted(), "one button drops all of them");
}

void TexturePacks(const fs::path& nds) {
    using emugbds::inds::TextureImage;
    const fs::path folder = g_home / "textures" / fs::u8path("p\xC3\xA4" "ck");
    TextureImage picture{2u, 1u, {1u, 2u, 3u, 255u, 40u, 50u, 60u, 132u}};
    const auto dump = DumpTexturesTo(folder);
    Expect(static_cast<bool>(dump) && !LoadTexturesFrom(folder), "an empty folder is no pack");
    dump(0x0123456789ABCDEFu, picture);
    const fs::path png = folder / "0123456789abcdef.png";
    Expect(fs::is_regular_file(png), "a texture is dumped under its hash");
    const auto written = Bytes(png);
    picture.rgba[0] = 99u;
    dump(0x0123456789ABCDEFu, picture);
    Expect(Bytes(png) == written, "a file that is there is left alone");
    fs::copy_file(png, folder / "00000000000000AA.PNG");
    fs::copy_file(png, folder / "notes.png");
    Write(folder / "00000000000000bb.png", {0x89u, 'P', 'N', 'G', 0u});
#ifdef _WIN32
    Write(folder / L"half a pair \xD800.png", {0u}); // NTFS takes it, UTF-8 cannot
#endif
    SDL_Surface* bmp = SDL_CreateSurface(3, 2, SDL_PIXELFORMAT_RGB24);
    SDL_FillSurfaceRect(bmp, nullptr, SDL_MapSurfaceRGB(bmp, 10, 20, 30));
    SDL_SaveBMP(bmp, (folder / "00000000000000cc.bmp").u8string().c_str());
    SDL_DestroySurface(bmp);
    auto load = LoadTexturesFrom(folder);
    TextureImage back;
    Expect(load && load(0x0123456789ABCDEFu, back) && back.width == 2u && back.height == 1u &&
        back.rgba == std::vector<uint8_t>({1u, 2u, 3u, 255u, 40u, 50u, 60u, 132u}), "and comes back as it was");
    Expect(load && load(0xAAu, back) && back.width == 2u, "in capitals as well");
    Expect(load && load(0xCCu, back) && back.width == 3u && back.height == 2u && back.rgba[0] == 10u && back.rgba[2] == 30u && back.rgba[3] == 255u, "a BMP is read");
    Expect(load && !load(0xBBu, back) && !load(0xDDu, back), "a broken file and an unknown texture are not");

    Ui ui;
    App& app = ui.app;
    ui.Drop(nds);
    Expect(!app.settings_.ds_custom_textures && !app.settings_.ds_dump_textures, "texture packs are off at first");
    const auto header = Bytes(nds);
    const fs::path game = g_home / "textures" / std::string(header.begin() + 0x0C, header.begin() + 0x10); // the game code
    Expect(!fs::exists(game), "and nothing is written");
    ui.Settings("Video");
    ui.Click("/##page_", "Custom 3D texture packs");
    Expect(app.settings_.ds_custom_textures && !fs::exists(game), "a pack is only read");
    ui.Click("/##page_", "Dump 3D textures");
    Expect(app.settings_.ds_dump_textures && fs::is_directory(game / "dump"), "dumps have a folder named after the game code");
    ui.Shot("settings-textures");
    ui.Click("/##page_", "Custom 3D texture packs");
    ui.Click("/##page_", "Dump 3D textures");
    Expect(!app.settings_.ds_custom_textures && !app.settings_.ds_dump_textures && !app.quit_, "both switch off again");
}

void ControllerProfiles() {
    const Bindings first = [] {
        Ui ui;
        App& app = ui.app;
        const Bindings keys = app.settings_.keys;
        ui.Settings("Controls");
        const Item* none = ui.Find("/##page_", "Delete##profile");
        Expect(none != nullptr && !none->enabled, "there is no profile to delete at first");
        ui.Click("/##page_", "Save as...");
        ui.Type("Arcade");
        ui.Shot("settings-profile-save");
        ui.Click("##Popup", "Save###save_profile");
        Expect(app.settings_.profile == "Arcade" && app.settings_.profiles.count("Arcade") == 1u && app.settings_.keys == keys, "the controls are saved under a name");
        app.capture_button_ = 0;
        app.capture_for_game_ = false;
        ui.Press(SDL_SCANCODE_J);
        Expect(app.settings_.keys[0] == "J" && app.settings_.profiles["Arcade"].keys == keys, "a new key does not change the saved profile");
        ui.Shot("settings-profile-changed");
        ui.Click("/##page_", "Save as...");
        ui.Press(SDL_SCANCODE_END);
        ui.Type(" 2");
        ui.Press(SDL_SCANCODE_RETURN);
        Expect(app.settings_.profiles.count("Arcade 2") == 1u && app.settings_.profiles["Arcade 2"].keys[0] == "J", "Enter saves a second one");
        ui.Click("/##page_", "Save as...");
        ui.Type("Third");
        Expect(std::string(app.profile_name_.data()) == "Third", "typing replaces the suggested name");
        ui.Press(SDL_SCANCODE_ESCAPE);
        ui.Press(SDL_SCANCODE_ESCAPE);
        ui.Settings("Controls");
        ui.Click("/##page_", "##profile");
        ui.Click("##Combo", "Arcade");
        Expect(app.settings_.keys == keys && app.bindings_[0] == SDL_GetScancodeFromName(keys[0].c_str()), "picking a profile applies it at once");
        ui.Click("/##page_", "##profile");
        ui.Click("##Combo", "Arcade 2");
        Expect(app.bindings_[0] == SDL_SCANCODE_J, "and so does the other");
        return keys;
    }();
    Ui ui;
    App& app = ui.app;
    Expect(app.settings_.profile == "Arcade 2" && app.settings_.profiles.size() == 2u && app.bindings_[0] == SDL_SCANCODE_J, "profiles are remembered");
    ui.Settings("Controls");
    ui.Click("/##page_", "Delete##profile");
    Expect(app.settings_.profiles.size() == 1u && app.settings_.profile.empty() && app.settings_.keys[0] == "J", "deleting one leaves the controls as they are");
    ui.Click("/##page_", "##profile");
    ui.Click("##Combo", "Default");
    Expect(app.settings_.keys == Settings{}.keys && app.settings_.pad == Settings{}.pad, "Default brings the program's own controls back");
    app.settings_.profiles.clear();
    app.settings_.keys = first;
}

void DsiSdCardImage(const fs::path& nds) {
    Ui ui;
    App& app = ui.app;
    ui.Settings("Nintendo DS");
    const Item* option = ui.Find("/##page_", "Save writes back to SD image");
    Expect(option != nullptr && !option->enabled && !app.settings_.dsi_sd_write_back, "without an image there is nothing to write back to");
    ui.Click("/##page_", "Create blank 64 MiB SD image...");
    const fs::path image = fs::u8path(app.settings_.dsi_sd_image);
    std::error_code gone;
    Expect(fs::file_size(image, gone) == 64u * 1024u * 1024u && !app.settings_.dsi_sd_write_back, "a blank card is made and selected, still read-only");
    ui.Click("/##page_", "Save writes back to SD image");
    Expect(app.settings_.dsi_sd_write_back, "until the box is ticked");
    ui.Shot("settings-dsi-sd");
    app.show_settings_ = false;

    // Without the console's files a session can still stand in: only its card matters here.
    runtime::BootConfig config;
    config.nds_rom_path = nds;
    config.dsi_mode = true;
    config.dsi_sd_image = image.u8string();
    config.dsi_sd_write_back = true;
    std::string error;
    const auto start = [&] {
        ui.session = Session::Start(config, error);
        Expect(ui.session && ui.session->config().dsi_sd_write_back, "a DSi session takes the card: " + error);
        return ui.session != nullptr;
    };
    const auto write = [&](uint8_t value) {
        emugbds::inds::DsiSdCard::Sector sector;
        sector.fill(value);
        const_cast<emugbds::inds::MemoryBus&>(ui.session->ds().core().memory()).dsi_sd()->WriteSectors(5000u, 1u, sector.data());
    };
    const auto on_disk = [&] {
        std::ifstream input(image, std::ios::binary);
        input.seekg(5000 * 512);
        return input.get();
    };
    if (start()) {
        write(0x5Au);
        Expect(on_disk() == 0, "the image does not change while the game runs");
        app.CloseGame();
        Expect(!ui.session && on_disk() == 0x5A, "closing the game writes the card");
    }
    if (start()) {
        const auto all_write = fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write; // Windows knows only all or none
        write(0x77u);
        fs::permissions(image, all_write, fs::perm_options::remove);
        app.CloseGame();
        ui.Frames(2);
        Expect(ui.session && app.error_.find("SD image") != std::string::npos, "a card that cannot be written keeps the game open and says so");
        ui.Click("Error", "OK");
        app.CloseGame();
        Expect(!ui.session && on_disk() == 0x5A, "a second try closes it, without the changes");
        fs::permissions(image, all_write, fs::perm_options::add);
    }
    fs::remove(image, gone);
    app.settings_.dsi_sd_image.clear();
    app.settings_.dsi_sd_write_back = false;
}

void SettingsPages(const fs::path& gba) {
    {
        Ui ui;
        ui.Drop(gba);
        for (const char* page : {"General", "Video", "Sound", "Controls", "Nintendo DS", "BIOS files"}) {
            ui.Settings(page);
            ui.Shot(std::string("settings-") + page);
        }
        ui.Settings("Controls");
        Expect(ui.Find("/##page_", "Sunlight") != nullptr, "the light is on the Controls page");
        ui.Click("/##page_", "x###padY");
        ui.Press(SDL_SCANCODE_ESCAPE);
        Expect(ui.app.capture_pad_button_ == -1 && !ui.app.quit_, "Esc cancels a capture");
        ui.Settings("General");
        ui.Click("/##page_", "Light");
        ui.Shot("settings-light");
        ui.Click("/##page_", "Show the status bar");
        const auto [width, height] = ui.WindowSize();
        Expect(height == width * 160 / 240 + ui.app.menu_height_, "hiding the status bar gives its room back");
    }
    // The light of a Boktai cartridge is set in the Game menu, where it is out of the way for every other game.
    const fs::path solar = gba.parent_path() / "solar.gba";
    std::vector<uint8_t> rom = Bytes(gba);
    rom[0xACu] = 'U'; // the game code's first letter
    std::ofstream(solar, std::ios::binary).write(reinterpret_cast<const char*>(rom.data()), static_cast<std::streamsize>(rom.size()));
    {
        Ui ui;
        ui.Drop(solar);
        Expect(ui.app.settings_.sunlight == 0, "it is dark at first, as the game asks for when it sets up its sensor");
        ui.Click("##MainMenuBar", "Game");
        ui.Shot("menu-sunlight");
        ui.Click("##Menu", "Sunlight");
        Expect(ui.app.settings_.sunlight > 20 && ui.app.settings_.sunlight < 80, "a click on the slider sets the light");
        ui.Shot("menu-sunlight-set");
        ui.Frames(2);
        auto& bus = const_cast<emugbds::ingba::MemoryBus&>(ui.session->gba().core().bus());
        bus.Write16(0x080000C8u, 1u); // the game's own way to read the sensor: reset, then count until the flag
        bus.Write16(0x080000C6u, 7u);
        bus.Write16(0x080000C4u, 2u);
        int count = 0;
        for (; count < 256 && (bus.Read16(0x080000C4u) & 8u) == 0u; ++count) {
            bus.Write16(0x080000C4u, 1u);
            bus.Write16(0x080000C4u, 0u);
        }
        Expect(count > 0x51 && count < 0xE9, "and the cartridge sees it");
    }
    // A tilt cartridge leans with the mouse held on the picture, and lies level again when it is let go.
    const fs::path tilt = gba.parent_path() / "tilt.gba";
    rom[0xACu] = 'K';
    std::ofstream(tilt, std::ios::binary).write(reinterpret_cast<const char*>(rom.data()), static_cast<std::streamsize>(rom.size()));
    {
        Ui ui;
        ui.Drop(tilt);
        std::array<SDL_Rect, 2> src{};
        std::array<SDL_Rect, 2> dst{};
        ui.app.Screens(src, dst);
        const auto lean = [&] {
            auto& bus = const_cast<emugbds::ingba::MemoryBus&>(ui.session->gba().core().bus());
            bus.Write8(0x0E008000u, 0x55u);
            bus.Write8(0x0E008100u, 0xAAu);
            return std::pair<int, int>(bus.Read8(0x0E008200u) | (bus.Read8(0x0E008300u) & 0xF) << 8,
                bus.Read8(0x0E008400u) | (bus.Read8(0x0E008500u) & 0xF) << 8);
        };
        ui.MoveTo(dst[0].x + dst[0].w * 3 / 4, dst[0].y + dst[0].h / 4);
        ui.Frames(2);
        const auto level = lean();
        ui.app.mouse_down_ = true;
        ui.Frames(2);
        const auto leaning = lean();
        ui.app.mouse_down_ = false;
        ui.Frames(2);
        Expect(leaning.first > level.first + 50 && leaning.second < level.second - 50, "the cartridge leans towards the mouse");
        Expect(lean() == level, "and is level again after it");
    }
    Ui ui;
    Expect(ui.app.settings_.sunlight > 20, "the light is remembered");
    Expect(ui.app.settings_.theme == Theme::Light && !ui.app.settings_.show_status_bar, "theme and status bar are remembered");
    ui.Drop(gba);
    ui.MoveTo(300, 300);
    ui.app.fullscreen_ = true; // a hidden window cannot really go fullscreen; the layout is what matters
    ui.Frames(2);
    std::array<SDL_Rect, 2> src{};
    std::array<SDL_Rect, 2> dst{};
    ui.app.Screens(src, dst);
    Expect(ui.Find("##MainMenuBar", "File") == nullptr && dst[0].y + dst[0].h / 2 == ui.WindowSize().second / 2,
        "fullscreen shows only the game");
    ui.MoveTo(300, 2);
    Expect(ui.Find("##MainMenuBar", "File") != nullptr, "the menu comes back at the top edge");
    ui.Click("##MainMenuBar", "Game");
    ui.MoveTo(300, 300);
    Expect(ui.Find("##MainMenuBar", "File") != nullptr, "and stays while a menu is open");
    Expect(ui.Find("##Menu", "Screenshot") != nullptr && ui.Find("##Menu", "Sunlight") == nullptr, "a game without the sensor has no light to set");
    ui.app.fullscreen_ = false;
}

void GbWorkflow(const fs::path& gb) {
    Ui ui;
    ui.Drop(gb);
    Expect(ui.session && ui.app.ShowingGb() && ui.app.texture_width_ == 160 && ui.app.texture_height_ == 144,
        "a dropped GB game presents its native frame");
    if (!ui.session) return;
    ui.Press(SDL_SCANCODE_F1);
    ui.app.show_memory_ = true;
    ui.Frames(2);
    Expect(ui.app.GoToMemory("c000"), "GB memory viewer finds work RAM");
    ui.Press(SDL_SCANCODE_F5);
    const auto slot = ReadSlotInfo(ui.app.StatePath());
    Expect(slot.width == 80 && slot.height == 72, "GB save slots retain the picture");
    ui.Press(SDL_SCANCODE_F7);
    Expect(ui.session && ui.session->kernel().active_mode() == core::EmuMode::GB, "GB state reloads through the frontend");
    ui.app.OpenProperties(gb);
    ui.app.OpenVault(gb);
    ui.Frames(2);
    Expect(ui.app.Diagnostics(false).find("Running: GB") != std::string::npos, "GB diagnostic report is safe");

    ui.Settings("General");
    const std::string peer_ip = "Peer IP (optional, for LAN)";
    Expect(!ui.app.settings_.local_wireless, "multiplayer is off at first");
    Expect(ui.Find("/##page_", peer_ip) != nullptr && !ui.Find("/##page_", peer_ip)->enabled, "and its LAN settings are disabled");
    ui.Click("/##page_", "Multiplayer: link cable (GB/GBC, GBA) and DS local wireless");
    Expect(ui.app.settings_.local_wireless, "the link cable is switched on the General page");
    ui.Click("/##page_", peer_ip);
    ui.Type("my-pc");
    ui.Shot("settings-lan-invalid");
    Expect(ui.app.settings_.lan_peer_ip.empty(), "an address counts once it is entered");
    ui.Press(SDL_SCANCODE_RETURN);
    Expect(ui.app.settings_.lan_peer_ip == "my-pc" && !inds::UdpWifiLink::ParsePeerAddresses(ui.app.settings_.lan_peer_ip), "a name is no address");
    ui.app.settings_.lan_peer_ip.clear();
    ui.Frames(2);
    ui.Click("/##page_", peer_ip);
    ui.Type("127.0.0.1");
    ui.Press(SDL_SCANCODE_RETURN);
    Expect(ui.app.settings_.lan_peer_ip == "127.0.0.1", "the peer IP is kept");
    ui.Click("/##page_", "Player slot");
    ui.Shot("settings-lan-slot");
    ui.Click("##Combo", "Player 2");
    Expect(ui.app.settings_.lan_player_slot == 2, "the player is chosen on the General page");
    ui.Drop(gb); // takes effect with the next start
    Expect(ui.session && ui.app.ShowingGb(), "a game starts with multiplayer on");
    ui.app.settings_.local_wireless = false;
    ui.app.settings_.lan_peer_ip.clear();
    ui.app.settings_.lan_player_slot = 0;
    ui.Settings("Video");
    ui.Click("/##page_", "Super Game Boy borders & palettes");
    Expect(!ui.app.settings_.super_game_boy, "the Super Game Boy is switched on the Video page");
    ui.app.settings_.super_game_boy = true;

    // A game that sends a border: the window grows around it.
    std::vector<uint8_t> rom = Bytes(gb);
    rom[0x146] = 0x03;
    rom[0x14B] = 0x33;
    const fs::path sgb = gb.parent_path() / "border.gb";
    std::ofstream(sgb, std::ios::binary).write(reinterpret_cast<const char*>(rom.data()), static_cast<std::streamsize>(rom.size()));
    ui.Drop(sgb);
    Expect(ui.session && ui.app.texture_width_ == 160, "without a border it looks like any GB game");
    if (!ui.session) return;
    auto& bus = const_cast<emugbds::ingb::MemoryBus&>(ui.session->gb().core().bus());
    for (const int command : {0x99, 0xA1}) { // CHR_TRN, PCT_TRN
        const auto pulse = [&bus](uint8_t lines) { bus.Write8(0xFF00, lines); bus.Write8(0xFF00, 0x30); };
        pulse(0);
        for (int bit = 0; bit <= 128; ++bit) pulse(bit < 8 && ((command >> bit) & 1) != 0 ? 0x10 : 0x20);
        ui.Frames(4);
    }
    const int scale = std::max(1, static_cast<int>(std::round(static_cast<float>(ui.app.Scale()) * ui.app.ui_scale_)));
    Expect(ui.app.texture_width_ == 256 && ui.app.texture_height_ == 224 && ui.WindowSize().first == 256 * scale,
        "the window follows the Super Game Boy border");
}

void DsAndMenus(const fs::path& nds) {
    Ui ui;
    ui.app.settings_.show_status_bar = true;
    ui.Drop(nds);
    Expect(ui.session != nullptr && ui.app.ShowingDs(), "a DS game starts");
    if (!ui.session) {
        return;
    }
    Expect(ui.app.audio_stream_ != nullptr, "a running game has the sound device open");
    Expect(WaitSeconds(ui) < 0.1, "a running game never waits");
    ui.app.paused_ = true;
    ui.app.awake_until_ = {};
    ui.app.status_.clear();
    SDL_FlushEvents(SDL_EVENT_FIRST, SDL_EVENT_LAST);
    Expect(WaitSeconds(ui) > 0.5 && ui.app.audio_stream_ == nullptr, "a paused one sleeps, with the sound device closed");
    ui.app.paused_ = false;
    ui.Frames(1);
    Expect(ui.app.audio_stream_ != nullptr, "and sound is back with the game");
    ui.Click("##MainMenuBar", "Game");
    ui.Shot("menu-game");
    ui.Click("##Menu", "Close the DS lid");
    Expect(ui.session->ds().core().lid_closed(), "the lid closes from the menu");
    // Simulate a partial frame right before sleep (ARM7 HALTCNT = C0h) and verify pacing resets to 60 Hz cleanly.
    auto& ds_bus = const_cast<emugbds::inds::MemoryBus&>(ui.session->ds().core().memory());
    ds_bus.arm7().Write32(0x04000210u, inds::Io::kIrqHinge);
    ui.app.frame_time_ = std::chrono::duration<double>(0.0119);
    ds_bus.arm7().Write8(0x04000301u, 0xC0u);
    ui.Frames(2);
    Expect(std::abs(ui.app.frame_time_.count() - kFrameTarget.count()) < 1e-6 && !ui.app.audio_fed_,
        "sleeping DS resets frame pacing to 60 Hz instead of sticking to a partial frame");
    ui.Click("##MainMenuBar", "Game");
    ui.Click("##Menu", "Close the DS lid");
    Expect(!ui.session->ds().core().lid_closed(), "and opens again");
    ui.Frames(2);
    Expect(!ui.session->ds().core().memory().io().sleeping() && ui.app.audio_fed_, "opening the lid wakes the DS and resumes audio");
    ui.Click("##MainMenuBar", "View");
    ui.Click("##Menu", "DS screens");
    ui.Click("##Menu", "Top above bottom");
    const auto [width, height] = ui.WindowSize();
    Expect(ui.app.settings_.ds_layout == DsLayout::Vertical && height - 2 * ui.app.menu_height_ == width * 384 / 256,
        "the screen layout changes from the menu");
    ui.Press(SDL_SCANCODE_F5);
    Expect(ReadSlotInfo(ui.app.StatePath()).height == 192u, "a DS state's picture has both screens");
    ui.Settings("Nintendo DS");
    ui.Shot("settings-ds-running");
    ui.Press(SDL_SCANCODE_F1);
    ui.Shot("debug-panel");
    ui.Click("##MainMenuBar", "File");
    ui.Click("##Menu", "Close game");
    Expect(ui.session == nullptr && ui.Find("##start", "Open ROM...") != nullptr, "closing a game returns to the start page");
}

void Vault(const fs::path& gba) {
    const fs::path rom = gba.parent_path() / "vault.gba";
    fs::path save = rom;
    save.replace_extension(".sav");
    fs::copy_file(gba, rom);
    const auto old = [&save](int number) { return core::VaultFolder(save) / ("previous-" + std::to_string(number) + ".sav"); };
    const std::vector<uint8_t> good(0x8000u, 0x5Au);
    Write(save, std::vector<uint8_t>(0x8000u, 0x33u));
    fs::create_directories(core::VaultFolder(save));
    Write(old(1), good);
    Write(old(2), std::vector<uint8_t>(100u, 1u));
    Write(old(3), std::vector<uint8_t>(0x8000u, 0xFFu));

    Ui ui;
    ui.Room();
    // Not running: opened as the start page's menu does.
    ui.app.OpenVault(rom);
    ui.Frames(3);
    Expect(ui.app.vault_rows_.size() == 3u && ui.app.vault_rows_[0].state == "OK" && ui.app.vault_rows_[1].state == "Damaged" &&
        ui.app.vault_rows_[2].state == "Blank", "the window tells good, damaged and blank backups apart");
    ui.Shot("save-backups");
    const Item* damaged = ui.Find("Save backups", "Restore...###restore2");
    Expect(damaged != nullptr && !damaged->enabled, "a damaged backup cannot be restored");
    ui.Click("Save backups", "Export###export2");
    ui.Click("Save backups", "Export###export1");
    int exported = 0;
    for (const auto& entry : fs::directory_iterator(g_home / "exports")) {
        exported += Bytes(entry.path()) == good || fs::file_size(entry.path()) == 100u ? 1 : 0;
    }
    Expect(exported == 2, "both can be exported as they are");
    ui.Click("Save backups", "Restore...###restore1");
    ui.Shot("save-backups-question");
    ui.Press(SDL_SCANCODE_ESCAPE);
    Expect(ui.app.show_vault_ && Bytes(save)[0] == 0x33u, "Esc answers no and leaves the window open");
    {
        core::FileLock elsewhere; // another window plays it
        Expect(elsewhere.Acquire(save.parent_path() / "vault.sav.lock"), "the lock is free");
        ui.Click("Save backups", "Restore...###restore1");
        ui.Click("Restore save?", "Restore");
        Expect(Bytes(save)[0] == 0x33u && ui.app.error_.find("Another emuGBDS window") != std::string::npos, "a save in use elsewhere is left alone");
        ui.Click("Error", "OK");
    }
    ui.Click("Save backups", "Restore...###restore1");
    fs::remove(old(1)); // after the question was asked
    ui.Click("Restore save?", "Restore");
    Expect(Bytes(save) == good && Bytes(old(1))[0] == 0x33u, "the backup asked about is restored and the replaced save kept");

    // Running: the game's last changes go to the backups, and it starts again with the restored save.
    ui.Drop(rom);
    Expect(ui.session != nullptr && ui.session->locks().Holds(save), "the game starts and holds its save");
    ui.Frames(80);
    ui.app.OpenVault(rom);
    ui.Frames(2);
    const uint8_t played = SaveByte(ui);
    const size_t before = core::ListVault(save).size();
    ui.app.paused_ = true;
    int pick = 0;
    for (const auto& row : ui.app.vault_rows_) {
        pick = row.entry.size == 0x8000u && Bytes(row.entry.path)[0] == 0x33u ? row.entry.number : pick;
    }
    Expect(pick != 0, "the save from before is on offer");
    ui.Click("Save backups", "Restore...###restore" + std::to_string(pick));
    Expect(ui.app.vault_question_.find("restarts") != std::string::npos, "the question says the game restarts");
    ui.Click("Restore save?", "Restore");
    Expect(ui.session != nullptr && Bytes(old(1))[0] == played && core::ListVault(save).size() > before, "what was just played is the newest backup");
    Expect(ui.session->gba().core().bus().backup().data().at(1) == 0x33u, "the game runs with the restored save");
    ui.app.CloseGame();
    Expect(Bytes(save).at(1) == 0x33u, "and closing it writes nothing stale over it");

#ifdef _WIN32
    // The save cannot be written: the first try to leave is stopped, with a copy kept.
    ui.Drop(rom);
    ui.Frames(10);
    const HANDLE held = CreateFileW(save.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0u, nullptr);
    Expect(!ui.app.MayQuit() && fs::exists(g_home / "rescued-saves") && !fs::is_empty(g_home / "rescued-saves"),
        "a save that cannot be written stops the program from closing, and is kept elsewhere");
    ui.Frames(2);
    ui.Shot("save-failure");
    Expect(ui.app.MayQuit(), "a second try leaves");
    CloseHandle(held);
    ui.Press(SDL_SCANCODE_RETURN);
    ui.app.CloseGame();
#endif
}

void SafeSwitching(const fs::path& gba, const fs::path& nds) {
    Ui ui;
    ui.Drop(gba);
    const fs::path bad = gba.parent_path() / "bad.nds";
    std::vector<uint8_t> bytes = Bytes(nds);
    bytes.resize(0x201u);
    Write(bad, bytes);
    ui.Drop(bad);
    Expect(ui.session != nullptr && ui.app.error_.find("cut short") != std::string::npos && ui.app.GameName() == "ui",
        "a damaged ROM is refused and the running game goes on");
    ui.Click("Error", "OK");

    ui.app.settings_.gba_bios = bad.u8string();
    ui.Drop(gba);
    Expect(ui.session != nullptr && ui.app.notices_.size() == 1u && ui.app.notices_[0].find("GBA BIOS not used") == 0u,
        "a wrong BIOS file is a notice, and the game starts without it");
    ui.Shot("notice");
    ui.Click("##notices", "Dismiss");
    Expect(ui.app.notices_.empty(), "which can be dismissed");
    ui.app.settings_.gba_bios.clear();

    ui.app.settings_.nds_firmware = bad.u8string();
    ui.app.StartDs(true);
    ui.Frames(2);
    Expect(ui.session != nullptr && ui.app.error_.find("firmware") != std::string::npos, "the DS menu without its files says which are missing");
    ui.Click("Error", "BIOS files...");
    Expect(ui.app.show_settings_ && ui.app.settings_page_ == App::Page::Bios, "and leads to where they are set");
    ui.app.settings_.nds_firmware.clear();
    ui.Press(SDL_SCANCODE_ESCAPE);
    Expect(!ui.app.show_settings_ && !ui.app.quit_, "Esc closes the settings");

    { // the same game in a second window
        core::FileLock elsewhere;
        ui.app.CloseGame();
        Expect(elsewhere.Acquire(fs::path(gba).replace_extension(".sav.lock")), "a closed game lets go of its save");
        ui.Drop(gba);
        Expect(ui.session != nullptr && ui.app.SaveStatus().find("not kept") != std::string::npos && !ui.app.notices_.empty(),
            "a GBA game open elsewhere plays without writing the save");
    }
    ui.app.ResetGame();
    Expect(ui.app.SaveStatus().find("not kept") == std::string::npos && ui.app.notices_.empty(), "restarting it later takes the save over");

    // Back and forth, as the endurance test does for an hour.
    for (int i = 0; i < 20; ++i) {
        ui.Drop(i % 2 == 0 ? nds : gba);
        ui.Frames(3);
        Expect(ui.session != nullptr && ui.app.ShowingDs() == (i % 2 == 0), "switching between DS and GBA works every time");
    }

    // Esc in a running game asks first.
    ui.Press(SDL_SCANCODE_ESCAPE);
    Expect(!ui.app.quit_ && ui.app.paused_ && ui.Find("Leave emuGBDS?", "Leave") != nullptr, "Esc in a game asks before leaving");
    ui.Shot("leave");
    ui.Press(SDL_SCANCODE_ESCAPE);
    Expect(!ui.app.quit_ && !ui.app.paused_, "and Esc again keeps playing");
}

void ShortcutsAndLayout(const fs::path& gba, const fs::path& nds) {
    {
        Ui ui;
        ui.Drop(nds);
        ui.Settings("Controls");
        ui.app.SetHotkey(static_cast<size_t>(Hotkey::Pause), "");
        ui.Frames(1);
        ImGui::SetNextWindowSize(ImVec2(800, 850));
        ui.app.capture_hotkey_ = static_cast<int>(Hotkey::Pause);
        ui.Press(SDL_SCANCODE_LCTRL, SDL_KMOD_LCTRL);
        Expect(ui.app.capture_hotkey_ >= 0, "Ctrl alone waits for the key");
        ui.Press(SDL_SCANCODE_F8, SDL_KMOD_LCTRL);
        Expect(ui.app.settings_.hotkeys[static_cast<size_t>(Hotkey::Pause)] == "Ctrl+F8", "a shortcut can be changed");
        ui.Press(SDL_SCANCODE_F8);
        Expect(!ui.app.paused_ && ui.app.settings_.ds_swap, "the plain key still has its own job");
        ui.Press(SDL_SCANCODE_F8, SDL_KMOD_LCTRL);
        Expect(ui.app.paused_, "and the new one works");
        ui.Press(SDL_SCANCODE_F8, SDL_KMOD_LCTRL);
        ui.app.capture_hotkey_ = static_cast<int>(Hotkey::Mute);
        ui.Press(SDL_SCANCODE_F8);
        Expect(ui.app.settings_.hotkeys[static_cast<size_t>(Hotkey::SwapScreens)] == "F8" &&
            ui.app.settings_.hotkeys[static_cast<size_t>(Hotkey::Mute)] == "F8", "rebinding preserves both shortcuts");
        ui.Shot("settings-shortcuts");
        ui.app.show_settings_ = false;
        ui.Frames(2);

        ui.app.settings_.fast_forward_toggles = true;
        ui.Press(SDL_SCANCODE_TAB);
        Expect(ui.app.FastForward(), "Tab can switch fast-forward on");
        ui.Press(SDL_SCANCODE_TAB);
        Expect(!ui.app.FastForward(), "and off");

        std::array<SDL_Rect, 2> src{};
        std::array<SDL_Rect, 2> dst{};
        ui.app.settings_.ds_layout = DsLayout::Vertical;
        ui.app.settings_.ds_scale = 2;
        ui.app.settings_.ds_gap = 40;
        ui.app.ResizeWindow();
        ui.app.Screens(src, dst);
        Expect(dst[0].h == 384 && dst[1].h == 384 && dst[0].y - dst[1].y == (192 + 40) * 2, "swapped, the touch screen is on top, with the gap between");
        SDL_SetWindowSize(ui.app.window_, 700, 1300);
        ui.app.settings_.integer_scaling = true;
        ui.app.Screens(src, dst);
        Expect(dst[0].w == 512 && dst[1].h == 384 && dst[0].x == (700 - 512) / 2, "whole-number scaling keeps to whole multiples, in the middle");
        // The touch screen still takes the pen where it is now.
        ui.MoveTo(dst[1].x + 100, dst[1].y + 60);
        ui.app.mouse_down_ = true;
        ui.Frames(1);
        Expect(ui.app.previous_touch_ && ui.app.previous_touch_x_ == 50u && ui.app.previous_touch_y_ == 30u, "touch follows the swapped screen");
        ui.app.mouse_down_ = false;
        // A quarter across and halfway down the drawn touch screen is (64, 96), whatever its place and shape.
        for (const bool widescreen : {false, true}) {
            for (const DsLayout layout : {DsLayout::Vertical, DsLayout::Horizontal, DsLayout::Hybrid, DsLayout::Single}) {
                for (const bool integer : {false, true}) {
                    ui.app.settings_.ds_widescreen = widescreen;
                    ui.app.settings_.ds_layout = layout;
                    ui.app.settings_.integer_scaling = integer;
                    ui.app.ApplyDsVideo();
                    ui.app.ResizeWindow();
                    ui.Frames(2);
                    const int count = ui.app.Screens(src, dst);
                    const SDL_Rect pen = dst[count == 1 ? 0 : 1]; // swapped, so a single screen is the touch screen
                    const std::string name = std::string(widescreen ? "16:9" : "4:3") + ", layout " + std::to_string(static_cast<int>(layout)) + (integer ? ", whole multiples" : "");
                    Expect(std::abs(pen.w * 192 - pen.h * (widescreen ? 341 : 256)) <= 400, "the touch screen has its shape: " + name);
                    ui.MoveTo(pen.x + pen.w / 4 + 1, pen.y + pen.h / 2 + 1);
                    ui.app.mouse_down_ = true;
                    ui.Frames(1);
                    Expect(ui.app.previous_touch_ && std::abs(static_cast<int>(ui.app.previous_touch_x_) - 64) <= 1 &&
                        std::abs(static_cast<int>(ui.app.previous_touch_y_) - 96) <= 1, "the pen lands where it points: " + name);
                    ui.app.mouse_down_ = false;
                    ui.Frames(1);
                }
            }
        }
        ui.app.settings_.ds_widescreen = false;
        ui.app.settings_.ds_layout = DsLayout::Vertical;
        ui.app.ApplyDsVideo();
        ui.app.ResizeWindow();
        ui.Shot("ds-gap-swap");
        ui.app.fullscreen_ = true;
        ui.app.settings_.show_fps = true;
        ui.Frames(2);
        ui.Shot("fullscreen-fps");
        ui.app.fullscreen_ = false;

        const int64_t before_play = ui.app.settings_.playtime[nds.u8string()];
        ui.app.played_ = 90.0;
        ui.app.CloseGame();
        Expect(ui.app.settings_.playtime[nds.u8string()] == before_play + 90, "playing time is added up");
        // Another window played as well meanwhile.
        Settings other;
        std::string error;
        other.Load(g_home / "emugbds.ini", error);
        other.playtime[nds.u8string()] += 30;
        other.Save(g_home / "emugbds.ini", error);
        ui.app.SaveSettings();
        Expect(ui.app.settings_.playtime[nds.u8string()] == before_play + 120, "and what another window added is not lost");
        ui.app.settings_ = {};
        ui.app.SaveSettings();
    }
    for (const char* text : {"\0\0\0\0", "garbage\nmore garbage\n"}) {
        std::ofstream(g_home / "emugbds.ini", std::ios::binary | std::ios::trunc).write(text, *text == '\0' ? 4 : 21);
        fs::remove(g_home / "emugbds.ini.bad");
        Ui ui;
        Expect(ui.app.notices_.size() == 1u && fs::exists(g_home / "emugbds.ini.bad") && ui.app.settings_.gba_scale == 3,
            "a damaged settings file is set aside and said so");
        ui.Drop(gba);
        Expect(ui.session != nullptr, "and the program works");
    }
    fs::remove(g_home / "emugbds.ini.bad");
}

void BindingWarnings() {
    Ui ui;
    ui.Settings("Controls");
    auto& app = ui.app;
    const Settings original = app.settings_;
    app.capture_button_ = 2; // Select
    ui.Press(SDL_SCANCODE_BACKSPACE);
    app.settings_.pad[1] = app.settings_.pad[0];
    ImGui::NewFrame();
    ImGui::Begin("Controls warning capture");
    ImGui::LogToBuffer();
    app.DrawSettingsWindow();
    const std::string text = ImGui::GetCurrentContext()->LogBuffer.c_str();
    ImGui::LogFinish();
    ImGui::End();
    ImGui::EndFrame();
    Expect(text.find("Keyboard binding conflict (Backspace): Select and Rewind") != std::string::npos,
        "Controls displays the Select and Rewind Backspace conflict");
    Expect(text.find("Gamepad binding conflict (b): A and B") != std::string::npos,
        "Controls displays duplicate gamepad buttons");
    Expect(app.settings_.keys[2] == "Backspace" && app.settings_.hotkeys[size_t(Hotkey::Rewind)] == "Backspace",
        "both Backspace assignments survive binding and drawing the warning");
    app.settings_ = original;
}

void GameScreenshots(const fs::path& nds) {
    Ui ui;
    auto& app = ui.app;
    ui.Drop(nds);
    app.paused_ = true;
    app.settings_.ds_scale = 2;
    app.settings_.ds_layout = DsLayout::Horizontal;
    app.settings_.ds_gap = 0;
    app.settings_.ds_swap = false;
    app.settings_.ds_rotation = 0;
    app.settings_.ds_widescreen = false;
    app.settings_.video_filter = VideoFilter::LcdGrid;
    app.settings_.filter_strength = 100;
    app.settings_.color_correction = app.settings_.lcd_ghosting = false;
    std::vector<fs::path> captures;
    const auto capture = [&]() -> SDL_Surface* {
        app.picture_.assign(256 * 384, 0xFFFFFFFFu);
        std::fill(app.picture_.begin() + 256 * 192, app.picture_.end(), 0xFFFF0000u);
        app.picture_[0] = 0xFF00FF00u;
        ui.Press(SDL_SCANCODE_F12);
        const auto dir = g_home / "screenshots";
        if (fs::is_directory(dir)) {
            for (const auto& entry : fs::directory_iterator(dir)) {
                const auto& path = entry.path();
                if (path.extension() == ".bmp" && std::find(captures.begin(), captures.end(), path) == captures.end()) {
                    captures.push_back(path);
                    return SDL_LoadBMP(path.u8string().c_str());
                }
            }
        }
        return nullptr;
    };
    const auto rgb = [](SDL_Surface* surface, int x, int y, Uint8 r, Uint8 g, Uint8 b) {
        Uint8 actual_r, actual_g, actual_b;
        return SDL_ReadSurfacePixel(surface, x, y, &actual_r, &actual_g, &actual_b, nullptr) &&
            actual_r == r && actual_g == g && actual_b == b;
    };
    SDL_Surface* horizontal = capture();
    Expect(horizontal && horizontal->w == 1024 && horizontal->h == 384, "F12 composes the horizontal DS layout at 2x");
    if (horizontal && horizontal->w == 1024 && horizontal->h == 384) {
        Expect(rgb(horizontal, 2, 0, 255, 255, 255) && rgb(horizontal, 3, 0, 214, 214, 214) &&
            rgb(horizontal, 512, 0, 0, 0, 255), "F12 captures the LCD Grid and both DS screens");
    }
    SDL_DestroySurface(horizontal);

    app.settings_.ds_rotation = 90;
    app.settings_.ds_swap = true;
    app.settings_.ds_gap = 8;
    app.settings_.video_filter = VideoFilter::Nearest;
    SDL_Surface* rotated = capture();
    Expect(rotated && rotated->w == 784 && rotated->h == 512, "F12 rotates both horizontal DS screens by 90 degrees");
    if (rotated && rotated->w == 784 && rotated->h == 512) {
        Expect(rgb(rotated, 0, 0, 0, 0, 255) && rgb(rotated, 384, 0, 0, 0, 0) &&
            rgb(rotated, 783, 0, 0, 255, 0), "F12 preserves screen swap, gap and clockwise pixel orientation");
    }
    SDL_DestroySurface(rotated);

    app.settings_.ds_layout = DsLayout::Single;
    app.settings_.ds_widescreen = true;
    SDL_Surface* single = capture();
    Expect(single && single->w == 384 && single->h == 682 && rgb(single, 0, 0, 0, 0, 255),
        "F12 captures only the selected screen with the rotated widescreen aspect");
    SDL_DestroySurface(single);
}

// The DS slots window: what goes in, what is remembered, and what is refused.
void CartridgeSlots(const fs::path& roms) {
    const fs::path folder = roms / "slots";
    fs::create_directories(folder);
    for (const char* name : {"one.nds", "two.nds", "clash.nds"}) {
        fs::copy_file(roms / "ds.nds", folder / name);
    }
    for (const char* name : {"red.gba", "blue.gba", "clash.gba"}) {
        fs::copy_file(roms / "ui.gba", folder / name);
    }
    std::vector<uint8_t> writer = Bytes(folder / "one.nds"); // a DS game that writes to the cartridge, as Pal Park does
    const std::array<uint32_t, 4> code = {
        0xE3A0040Au, // MOV  R0, #0A000000h
        0xE3A01042u, // MOV  R1, #42h
        0xE5C01010u, // STRB R1, [R0, #10h]
        0xEAFFFFFEu, // B    .
    };
    std::memcpy(writer.data() + 0x400, code.data(), sizeof(code));
    Write(folder / "one.nds", writer);
    fs::remove(g_home / "emugbds.ini");
    {
        Ui ui;
        App& app = ui.app;
        const auto pair = [&app](const char* nds) {
            const auto found = app.settings_.slot2_carts.find((fs::path(nds)).u8string());
            return found == app.settings_.slot2_carts.end() ? std::string() : FileName(found->second);
        };
        const std::string one = (folder / "one.nds").u8string();
        const std::string two = (folder / "two.nds").u8string();
        const std::string clash = (folder / "clash.nds").u8string();
        const auto enabled = [&ui](const char* label) {
            const Item* item = ui.Find("Cartridge slots", label);
            return item != nullptr && item->enabled;
        };
        ui.Room();
        ui.Click("##MainMenuBar", "File");
        ui.Click("##Menu", "Cartridge slots...");
        Expect(app.show_carts_ && !enabled("Play DS game") && !enabled("Play GBA game") && !enabled("Eject###eject1"), "both slots start empty");
        ui.Shot("slots-empty");
        ui.Click("Cartridge slots", "Insert...###insert1");
        Expect(ui.Find("Insert DS card", "Cancel") != nullptr, "Insert opens the file browser");
        ui.Click("Insert DS card", "Cancel");

        app.SetSlot(1, folder / "one.nds");
        app.SetSlot(2, folder / "red.gba");
        ui.Frames(2);
        Expect(pair(one.c_str()) == "red.gba" && enabled("Play DS game") && enabled("Play GBA game"), "a pair is remembered and can start");
        ui.Shot("slots-pair");
        app.settings_.theme = Theme::Light;
        app.ApplyLook();
        ui.Shot("slots-pair-light");
        app.settings_.theme = Theme::Dark;
        app.ApplyLook();

        app.SetSlot(1, folder / "two.nds");
        Expect(!app.carts_[1] && pair(two.c_str()).empty(), "another DS game does not get the first one's cartridge");
        app.SetSlot(1, folder / "one.nds");
        Expect(app.carts_[1] == folder / "red.gba", "which goes back in with its own game");

        app.SetSlot(2, folder / "one.nds");
        ui.Frames(2);
        Expect(app.error_.find("does not fit into Slot-2") != std::string::npos && app.carts_[1] == folder / "red.gba", "a DS game is refused in Slot-2");
        ui.Click("Error", "OK");
        app.SetSlot(1, folder / "gone.nds");
        ui.Frames(2);
        Expect(app.error_.find("Cannot open") == 0u && app.carts_[0] == folder / "one.nds", "and so is a file that is not there");
        ui.Click("Error", "OK");

        // One .sav for both.
        app.SetSlot(2, std::nullopt);
        Expect(pair(one.c_str()).empty(), "ejecting ends the pairing");
        app.SetSlot(1, folder / "clash.nds");
        app.SetSlot(2, folder / "clash.gba");
        ui.Frames(2);
        Expect(!enabled("Play DS game") && !enabled("Start DS menu") && app.cart_views_[1].error.find("clash.sav") != std::string::npos &&
            pair(clash.c_str()).empty(), "two games with one save file cannot start together, and are not remembered");
        ui.Shot("slots-same-save");
        ui.Click("Cartridge slots", "Eject###eject2");
        Expect(!app.carts_[1] && enabled("Play DS game"), "without the GBA one the DS game can");

        // Starting, and changing cartridges while it runs.
        app.SetSlot(1, folder / "one.nds");
        app.SetSlot(2, folder / "red.gba");
        ui.Frames(2);
        ui.Click("Cartridge slots", "Play DS game");
        Expect(ui.session && !app.show_carts_ && ui.session->config().slot2_rom_path == folder / "red.gba" && app.GameName() == "one" &&
            ui.session->ds().core().memory().HasSlot2Rom(), "Play starts the DS game with the cartridge in Slot-2");
        const Session* running = ui.session.get();
        app.OpenCarts();
        app.SetSlot(2, folder / "blue.gba");
        ui.Frames(2);
        Expect(ui.session.get() == running && ui.session->config().slot2_rom_path == folder / "red.gba", "changing it leaves the running game alone");
        ui.Shot("slots-running");
        app.ResetGame();
        Expect(app.carts_[1] == folder / "blue.gba", "and a restart keeps what was put in");
        ui.Frames(2);
        ui.Click("Cartridge slots", "Play DS game");
        Expect(ui.session && ui.session->config().slot2_rom_path == folder / "blue.gba", "it goes in with the next start");
        app.CloseGame();
        Expect(fs::exists(folder / "blue.sav") && Bytes(folder / "blue.sav").at(0x10) == 0x42u && !fs::exists(folder / "one.sav") &&
            Bytes(folder / "red.sav").at(0x10) == 0x42u, "what the DS game writes to the cartridge goes to the save of the cartridge that is in, only");
    }
    {
        Ui ui;
        App& app = ui.app;
        auto rom = Bytes(folder / "red.gba");
        rom[0xACu] = 'U'; // a Boktai cartridge
        std::ofstream(folder / "sun.gba", std::ios::binary).write(reinterpret_cast<const char*>(rom.data()), static_cast<std::streamsize>(rom.size()));
        ui.Drop(folder / "one.nds");
        Expect(ui.session && app.ShowingDs() && !app.HasSolarSensor(), "a DS game without a Boktai cartridge has no light to set");
        app.settings_.slot2_carts[(folder / "one.nds").u8string()] = (folder / "sun.gba").u8string();
        ui.Drop(folder / "one.nds");
        ui.Room();
        ui.Click("##MainMenuBar", "Game");
        Expect(ui.session && app.ShowingDs() && ui.Find("##Menu", "Sunlight") != nullptr, "with one in Slot-2 the Game menu has it");
        ui.Click("##Menu", "Sunlight");
        Expect(app.settings_.sunlight > 20 && app.settings_.sunlight < 80, "and it can be set");
        ui.Press(SDL_SCANCODE_ESCAPE);

        const auto key = [&ui](SDL_Scancode code, bool down) {
            SDL_Event event{};
            event.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
            event.key.windowID = SDL_GetWindowID(ui.app.window_);
            event.key.scancode = code;
            event.key.key = SDL_GetKeyFromScancode(code, SDL_KMOD_NONE, false);
            event.key.down = down;
            SDL_PushEvent(&event);
            ui.Frames(2);
        };
        const auto keys = [&ui] {
            return const_cast<emugbds::inds::MemoryBus&>(ui.session->ds().core().memory()).arm9().Read16(0x09FFFFFEu);
        };
        key(SDL_SCANCODE_A, true);
        Expect(app.piano_keys_ == 0u && app.held_mask_ != 0u, "without the Easy Piano A is the L button");
        key(SDL_SCANCODE_A, false);
        app.settings_.slot2_accessory = emugbds::core::Slot2Accessory::EasyPiano;
        ui.Drop(folder / "one.nds");
        key(SDL_SCANCODE_A, true);
        key(SDL_SCANCODE_K, true);
        Expect(keys() == 0xA7FEu && app.held_mask_ == 0u, "with it A and K are the two Cs, and no button");
        key(SDL_SCANCODE_A, false);
        Expect(keys() == 0xA7FFu, "each is let go on its own");
        key(SDL_SCANCODE_K, false);
        key(SDL_SCANCODE_Z, true);
        Expect(keys() == 0xE7FFu && app.held_mask_ != 0u, "the other buttons still work");
        key(SDL_SCANCODE_Z, false);
        app.settings_.slot2_accessory = emugbds::core::Slot2Accessory::Auto;
        app.settings_.slot2_carts[(folder / "one.nds").u8string()] = (folder / "blue.gba").u8string(); // as it was
        app.settings_.sunlight = 0;
        app.SaveSettings();
        app.CloseGame();
    }
    {
        Ui ui;
        ui.Drop(folder / "one.nds");
        Expect(ui.session && ui.session->config().slot2_rom_path == folder / "blue.gba" && ui.app.status_ == "In Slot-2: blue",
            "the next time, opening the DS game brings its cartridge, and says so");
        fs::rename(folder / "blue.gba", folder / "away.gba");
        ui.Drop(folder / "one.nds");
        Expect(ui.session && !ui.session->config().slot2_rom_path && ui.app.notices_.size() == 1u &&
            ui.app.notices_[0].find("Slot-2 is empty this time. Cannot find") == 0u, "a missing one is said, and the DS game starts without it");
        fs::rename(folder / "away.gba", folder / "blue.gba");
        Write(folder / "blue.sav", std::vector<uint8_t>(0x2000u, 7u));
        ui.Drop(folder / "one.nds");
        Expect(ui.session && !ui.session->config().slot2_rom_path && ui.app.notices_.size() == 1u, "so is one beside a save that is not its own");
        ui.app.settings_.slot2_carts[(folder / "clash.nds").u8string()] = (folder / "clash.gba").u8string(); // 0.5.1 allowed it
        ui.Drop(folder / "clash.nds");
        Expect(ui.session && ui.app.GameName() == "clash" && !ui.session->config().slot2_rom_path, "an old pair with one save starts as the DS game alone");
        Expect(std::any_of(ui.app.notices_.begin(), ui.app.notices_.end(), [](const std::string& n) { return n.find("share one save file") != std::string::npos; }),
            "with a warning that the GBA game has the same save");
        runtime::BootConfig both; // the command line
        both.nds_rom_path = folder / "clash.nds";
        both.slot2_rom_path = folder / "clash.gba";
        const Session* running = ui.session.get();
        ui.app.Boot(both);
        Expect(ui.session.get() == running && ui.app.error_.find("overwrite each other") != std::string::npos, "asked for outright, they are refused");
        ui.Frames(2);
        ui.Click("Error", "OK");
        Expect(Bytes(folder / "blue.sav") == std::vector<uint8_t>(0x2000u, 7u) && !fs::exists(folder / "clash.sav"), "and no save was touched");
    }
    fs::remove(g_home / "emugbds.ini");
}

// The DS menu with a stand-in for the firmware, whose ARM7 waits a moment and then asks for GBA mode.
void DsMenuToGba(const fs::path& roms) {
    const fs::path folder = roms / "menu";
    fs::create_directories(folder);
    fs::copy_file(roms / "ds.nds", folder / "card.nds");
    fs::copy_file(roms / "ui.gba", folder / "cart.gba");
    const auto words = [](size_t size, const std::vector<uint32_t>& code) {
        std::vector<uint8_t> image(size);
        std::memcpy(image.data(), code.data(), code.size() * sizeof(uint32_t));
        return image;
    };
    Write(folder / "bios9.bin", words(0x1000u, {0xEAFFFFFEu})); // B .
    Write(folder / "bios7.bin", words(0x4000u, {
        0xE3A02501u, // MOV  R2, #400000h
        0xE2522001u, // SUBS R2, R2, #1
        0x1AFFFFFDu, // BNE  the SUBS
        0xE3A00404u, // MOV  R0, #04000000h
        0xE2800C03u, // ADD  R0, R0, #300h
        0xE3A01040u, // MOV  R1, #40h
        0xE5C01001u, // STRB R1, [R0, #1]   ; HALTCNT: GBA mode
        0xEAFFFFFEu, // B    .
    }));
    std::vector<uint8_t> firmware(0x40000u, 0xFFu);
    firmware.front() = 1u;
    Write(folder / "firmware.bin", firmware);

    Ui ui;
    App& app = ui.app;
    app.settings_.nds_bios7 = (folder / "bios7.bin").u8string();
    app.settings_.nds_bios9 = (folder / "bios9.bin").u8string();
    app.settings_.nds_firmware = (folder / "firmware.bin").u8string();
    app.RefreshBios();
    Expect(!app.bios_[3].bad && app.bios_[3].summary == "file", "Settings accepts 256 KiB DS firmware");
    const std::string key = (folder / "cart.gba").u8string();
    app.settings_.games[key].volume = 37;
    app.settings_.games[key].scale = 1;
    app.settings_.games[key].keys = app.settings_.keys;
    (*app.settings_.games[key].keys)[0] = "Q";
    const auto until_gba = [&] {
        for (int i = 0; i < 60 && ui.session && ui.session->kernel().active_mode() == core::EmuMode::DS; ++i) {
            ui.Frames(1);
        }
        return ui.session && ui.session->kernel().active_mode() == core::EmuMode::GBA;
    };

    app.SetSlot(1, folder / "card.nds");
    app.SetSlot(2, folder / "cart.gba");
    app.StartDs(true);
    ui.Frames(2);
    Expect(ui.session && app.ShowingDs() && app.GameName() == "DS menu" && app.game_key_.empty() && app.Volume() == 100, "the DS menu runs with both cartridges");
    Expect(std::none_of(app.notices_.begin(), app.notices_.end(), [](const std::string& notice) {
        return notice.find("too large") != std::string::npos;
    }), "starting with 256 KiB firmware does not show a BIOS size warning");
    const fs::path menu_states = app.StatePath();
    ui.Press(SDL_SCANCODE_F5);
    const std::vector<uint8_t> menu_state = Bytes(menu_states);
    app.held_mask_ = 1u; // A, which picks the game
    Expect(until_gba(), "picking the GBA game turns the DS into a GBA");
    Expect(app.game_key_ == key && app.GameName() == "cart" && app.Volume() == 37 && app.bindings_[0] == SDL_SCANCODE_Q && app.held_mask_ == 0u,
        "which is that game from the first frame on, with its own settings, and without the button that picked it");
    Expect(std::string(SDL_GetWindowTitle(app.window_)).find("- cart") != std::string::npos && app.settings_.recent_roms.front() == key, "by name, too");
    ui.Frames(3);
    Expect(!app.ShowingDs() && app.have_frame_ && ui.WindowSize() == std::make_pair(240, 160 + 2 * app.menu_height_),
        "the window takes the GBA's shape at the game's own size");
    const fs::path gba_states = app.StatePath();
    Expect(gba_states != menu_states, "its states are not the DS menu's");
    ui.Press(SDL_SCANCODE_F5);
    Expect(!menu_state.empty() && Bytes(menu_states) == menu_state && fs::exists(gba_states), "so saving one leaves the menu's alone");
    ui.Shot("gba-after-ds-menu");
    ui.Frames(80);
    app.played_ = 65.0;
    app.CloseGame();
    Expect(app.settings_.playtime[key] >= 65 && app.settings_.playtime.count((folder / "card.nds").u8string()) == 0u, "the time counts for the GBA game");
    Expect(fs::exists(folder / "cart.sav") && !fs::exists(folder / "card.sav"), "and only its own save is written");

    ui.Drop(folder / "cart.gba");
    Expect(ui.session && app.StatePath() == gba_states, "started by itself it finds the same states");
    app.LoadGameState(1);
    Expect(app.status_ == "State loaded", "and loads them");

    app.settings_.gba_via_ds_firmware = true;
    ui.Drop(folder / "cart.gba");
    Expect(ui.session && app.ShowingDs() && app.StatePath() != gba_states, "a GBA game can start from the DS menu, whose states stay apart");
    Expect(until_gba() && app.StatePath() == gba_states && app.Volume() == 37, "and ends up as the same game");
    app.settings_.gba_via_ds_firmware = false;

    ui.Room();
    app.carts_ = {};
    app.OpenCarts();
    ui.Frames(2);
    ui.Click("Cartridge slots", "Start DS menu");
    Expect(ui.session && ui.session->kernel().active_mode() == core::EmuMode::DS && app.GameName() == "DS menu" && !app.GameRom(),
        "the DS menu starts with both slots empty, too");
    ui.Frames(3);
    app.CloseGame();
    app.settings_ = {};
}

// What is on the screen already is not sent there again, and a PC that falls behind leaves out pictures, not frames.
void FewerPictures(const fs::path& nds) {
    Ui ui;
    ui.Drop(nds);
    ui.app.status_.clear();
    ui.Frames(3);
    const auto drawn = [&ui] {
        const Clock::time_point before = ui.app.presented_;
        ui.app.unseen_ = true; // so that this frame's picture is not one of those left out
        ui.Frames(1);
        return ui.app.presented_ != before;
    };
    const auto fence = std::exchange(ui.app.glFenceSync_, nullptr); // other tests may keep the graphics card busy
    Expect(drawn() && drawn() && drawn(), "a PC that keeps up draws every frame");
    ui.app.behind_ = true; // uncapped: nothing sets it again
    int repeats = 0;
    for (int i = 0; i < 10; ++i) { // the speed in the status bar changes once a second
        repeats += drawn() ? 0 : 1;
    }
    Expect(repeats >= 8, "one that does not leaves out a window that looks the same");
    ui.app.picture_.at(5) ^= 1u;
    Expect(drawn(), "a new picture is");
    ui.app.ShowStatus("Hello");
    Expect(drawn(), "and a new message");
    SDL_Event event{};
    event.type = SDL_EVENT_WINDOW_EXPOSED;
    event.window.windowID = SDL_GetWindowID(ui.app.window_);
    SDL_PushEvent(&event);
    Expect(drawn(), "and a window that was covered");

    ui.app.unseen_ = false;
    const uint64_t frames = ui.app.executed_frames_;
    const uint64_t left_out = ui.app.pictures_left_out_;
    ui.Frames(4);
    Expect(ui.app.executed_frames_ == frames + 4u, "every frame runs when the PC is too slow");
    Expect(ui.app.pictures_left_out_ == left_out + 2u, "and every other picture is left out");
    ui.app.behind_ = false;
    ui.Frames(2);
    Expect(ui.app.pictures_left_out_ == left_out + 2u && !ui.app.unseen_, "until it has caught up");

    // The graphics card has not drawn the last pictures yet: the game does not wait for it.
    if (fence == nullptr) {
        std::cout << "  (no fences here)\n";
        return;
    }
    ui.app.glFenceSync_ = fence;
    ui.Frames(3);
    ui.app.presented_ = Clock::now();
    const auto real = std::exchange(ui.app.glClientWaitSync_, [](void*, GLbitfield, uint64_t) -> GLenum { return GL_TIMEOUT_EXPIRED; });
    const Clock::time_point presented = ui.app.presented_;
    const uint64_t begun = ui.app.executed_frames_;
    ui.app.picture_.at(5) ^= 1u;
    ui.Frames(3);
    Expect(ui.app.presented_ == presented && ui.app.pictures_not_ready_ >= 3u && ui.app.owed_, "a busy graphics card gets no more pictures");
    Expect(ui.app.executed_frames_ == begun + 3u, "and the game goes on");
    ui.app.presented_ = Clock::now() - std::chrono::seconds(2);
    ui.Frames(1);
    Expect(SecondsSince(ui.app.presented_) < 1.0 && !ui.app.owed_, "but one a second, whatever it says");
    ui.app.picture_.at(5) ^= 1u;
    ui.Frames(1);
    Expect(ui.app.owed_, "a picture it had no time for is remembered");
    ui.app.glClientWaitSync_ = [](void*, GLbitfield, uint64_t) -> GLenum { return GL_ALREADY_SIGNALED; };
    ui.Frames(1);
    Expect(!ui.app.owed_, "and shown as soon as it has");
    ui.app.glClientWaitSync_ = real;
}

void Sound(const fs::path& gba) {
    Ui ui;
    ui.Drop(gba);
    std::vector<int16_t> loud(1096u, 10000);
    ui.app.paused_ = true;
    ui.Frames(1);
    ui.app.OpenAudio();
    const runtime::AudioChunk chunk{32768u, 2u, loud.data(), loud.size()};
    ui.app.QueueAudio(chunk);
    Expect(ui.app.audio_tail_.front() < 100 && ui.app.audio_tail_.back() == 10000, "sound begins with a ramp");
    ui.app.frame_ratio_ = 1.25; // late frames, but not for want of time: a stall of the driver
    ui.app.busy_ = 0.4;
    ui.app.QueueAudio(chunk);
    Expect(ui.app.audio_tail_ == loud, "then plays as it is");
    ui.app.busy_ = 1.25; // the PC manages 80% of full speed
    SDL_PauseAudioStreamDevice(ui.app.audio_stream_);
    SDL_ClearAudioStream(ui.app.audio_stream_);
    const std::vector<uint8_t> queued(kAudioQueueTargetBytes);
    SDL_PutAudioStreamData(ui.app.audio_stream_, queued.data(), static_cast<int>(kAudioQueueTargetBytes));
    ui.app.QueueAudio(chunk);
    SDL_ResumeAudioStreamDevice(ui.app.audio_stream_);
    Expect(ui.app.audio_tail_.size() == loud.size() / 4u * 5u && ui.app.audio_tail_.front() == 10000 && ui.app.audio_tail_.back() == 10000,
        "sound slows down with the game instead of stopping in between");
    ui.app.busy_ = 0.0;
    ui.app.frame_ratio_ = 1.0;
    ui.app.previous_work_ = 0.0;
    ui.app.audio_tail_ = loud;
    ui.app.ObserveFrameRatio(3.0, 3.0);
    ui.app.StretchAudio(kAudioQueueTargetBytes / 2u);
    Expect(ui.app.audio_tail_ == loud, "one stall does not slow the sound");
    ui.app.ObserveFrameRatio(3.0, 3.0);
    ui.app.StretchAudio(kAudioQueueTargetBytes / 2u);
    Expect(ui.app.audio_tail_.size() >= 3u * loud.size(), "two slow frames protect the queue during startup");
    ui.app.busy_ = 1.25;
    for (double ratio : {1.78, 3.0}) {
        for (int i = 0; i < 200; ++i) {
            ui.app.ObserveFrameRatio(ratio, ratio);
        }
        ui.app.audio_tail_ = loud;
        ui.app.StretchAudio(kAudioQueueTargetBytes);
        const auto samples = ui.app.audio_tail_.size();
        Expect(samples == 2u * static_cast<size_t>(std::lround(548.0 * ratio)), "sound covers sustained slow frames");
        ui.app.audio_tail_ = loud;
        ui.app.StretchAudio(kAudioQueueTargetBytes / 2u);
        Expect(ui.app.audio_tail_.size() == samples + 512u, "recover a quarter of the stereo queue deficit");
        ui.app.audio_tail_ = loud;
        ui.app.StretchAudio(kAudioQueueTargetBytes * 2u);
        Expect(ui.app.audio_tail_.size() < samples && ui.app.audio_tail_.size() >= loud.size(), "ease off as the queue fills");
    }
    ui.app.ObserveFrameRatio(1.0, 0.5);
    ui.app.frame_ratio_ = 1.01;
    ui.app.QueueAudio(chunk);
    Expect(ui.app.audio_tail_ == loud, "and small unevenness leaves it alone");
    ui.app.frame_ratio_ = 1.0;
    ui.app.settings_.volume = 50;
    ui.app.QueueAudio(chunk);
    Expect(ui.app.audio_tail_.front() > 9900 && ui.app.audio_tail_.back() == 5000, "a new volume is reached smoothly");
    ui.app.FadeOutAudio();
    Expect(!ui.app.audio_fed_ && ui.app.audio_gain_ == 0.0f, "a pause fades out");
    ui.app.settings_.volume = 100;

    ui.app.frame_ratio_ = 1.0;
    ui.app.previous_work_ = ui.app.slow_work_ = 0.0;
    ui.app.mild_slow_frames_ = 0;
    for (int i = 0; i < 2; ++i) {
        ui.app.ObserveFrameRatio(1.25, 1.25);
        ui.app.audio_tail_ = loud;
        ui.app.StretchAudio(kAudioQueueTargetBytes / 2);
        Expect(ui.app.audio_tail_ == loud, "a one or two frame mild dip leaves pitch steady");
    }
    double previous_ratio = 1.0;
    for (int i = 0; i < 12; ++i) {
        ui.app.ObserveFrameRatio(1.25, 1.25);
        ui.app.audio_tail_ = loud;
        ui.app.StretchAudio(kAudioQueueTargetBytes / 2);
        Expect(ui.app.mild_audio_ratio_ - previous_ratio <= 0.00201 && ui.app.mild_audio_ratio_ <= 1.08, "mild slowdown changes pitch gradually within a bounded range");
        previous_ratio = ui.app.mild_audio_ratio_;
    }
    for (int i = 0; i < 40; ++i) {
        ui.app.ObserveFrameRatio(1.0, 0.5);
        ui.app.audio_tail_ = loud;
        ui.app.StretchAudio(kAudioQueueTargetBytes);
        Expect(previous_ratio - ui.app.mild_audio_ratio_ <= 0.00151, "mild slowdown recovers without a pitch snap");
        previous_ratio = ui.app.mild_audio_ratio_;
    }
    Expect(ui.app.mild_audio_ratio_ == 1.0, "mild audio correction settles to normal speed");

    // The device goes away and another one comes: events from SDL, as when headphones are pulled out.
    SDL_Event event{};
    event.type = SDL_EVENT_AUDIO_DEVICE_REMOVED;
    event.adevice.which = SDL_GetAudioStreamDevice(ui.app.audio_stream_);
    ui.app.HandleEvent(event);
    Expect(ui.app.audio_stream_ == nullptr, "a device that went away is closed");
    ui.app.paused_ = false;
    ui.Frames(1);
    Expect(ui.app.audio_stream_ != nullptr && ui.session->kernel().state() == runtime::RuntimeState::Running, "and the game goes on with the next one");
}

#ifdef _WIN32
int g_stall = 0; // milliseconds, once

void Stall() { std::this_thread::sleep_for(std::chrono::milliseconds(std::exchange(g_stall, 0))); }

// Windows or the graphics driver keeps the window's thread: the game and its sound go on, for a while.
void Stalls(const fs::path& rom) {
    Ui ui;
    App& app = ui.app;
    ui.Drop(rom);
    app.options_.uncapped = false;
    app.frame_stats_skip_ = 0u;
    ui.Frames(20);
    Expect(app.covered_ == 0u && app.underruns_ == 0u, "nobody steps in while frames come in time");

    SDL_SetWindowsMessageHook([](void*, MSG* msg) -> bool {
        if (msg != nullptr && msg->message == WM_APP) {
            Stall();
        }
        return true;
    }, nullptr);
    ImGuiContextHook hook;
    hook.Type = ImGuiContextHookType_RenderPre;
    hook.Callback = [](ImGuiContext*, ImGuiContextHook*) {
        ImGui::GetForegroundDrawList(ImGui::GetMainViewport())->AddCallback([](const ImDrawList*, const ImDrawCmd*) { Stall(); }, nullptr);
    };
    const auto stall = [&](bool drawing, int milliseconds) {
        const uint64_t covered = app.covered_;
        const ImGuiID id = drawing ? ImGui::AddContextHook(ImGui::GetCurrentContext(), &hook) : 0u;
        if (drawing) {
            // The injected delay lives in the draw callback. Force this frame through
            // both the catch-up and GPU-busy checks so the callback always runs.
            app.behind_ = false;
            app.presented_ = {};
        } else {
            PostThreadMessageW(GetCurrentThreadId(), WM_APP, 0u, 0);
        }
        g_stall = milliseconds;
        ui.Frames(1);
        if (drawing) {
            ImGui::RemoveContextHook(ImGui::GetCurrentContext(), id);
        }
        Expect(g_stall == 0, "the stall happened");
        return app.covered_ - covered;
    };
    for (const bool drawing : {false, true}) {
        const std::string where = drawing ? "the graphics driver" : "Windows";
        const uint64_t before = app.executed_frames_;
        const Clock::time_point begin = Clock::now();
        const uint64_t covered = stall(drawing, 200);
        ui.Frames(20);
        const double due = std::chrono::duration<double>(Clock::now() - begin) / app.frame_time_;
        Expect(covered >= 6u && covered <= 18u, "the game plays on while " + where + " keeps the window (" + std::to_string(covered) + " frames)");
        Expect(std::abs(static_cast<double>(app.executed_frames_ - before) - due) < 6.0, "at its own speed, no frame lost or added");
        Expect(app.underruns_ == 0u, "and without a gap in the sound");
    }
    const FrameParts& parts = app.frame_stats_.worst_parts();
    Expect(app.frame_stats_.worst_ms() >= 200.0 && std::max(parts.events, parts.present) >= 200.0 && parts.on_cpu < 100.0,
        "the statistics still show the stall, and that it was waiting");

    const uint64_t underruns_before_long = app.underruns_;
    const uint64_t long_covered = stall(true, 900);
    Expect(long_covered >= static_cast<uint64_t>(kMostCovered) && long_covered <= static_cast<uint64_t>(kMostCovered + 2) &&
        app.underruns_ == underruns_before_long + 1u, "a long one becomes a pause, and counts as a gap");
    ui.Frames(5);
    Expect(app.audio_fed_ && app.audio_gain_ > 0.0f && app.underruns_ <= underruns_before_long + 2u, "from which the sound comes back");
    app.paused_ = true;
    ui.Frames(1);
    Expect(stall(false, 100) == 0u && stall(true, 100) == 0u, "a paused game stays paused");
    app.paused_ = false;
    ui.Frames(3);
    app.fast_forward_toggle_ = true;
    Expect(stall(false, 100) == 0u, "and fast-forward is left alone");
    app.fast_forward_toggle_ = false;
    SDL_SetWindowsMessageHook(nullptr, nullptr);

    // Windows once took a quarter of a second to say which theme it has. The game must be free to go on meanwhile.
    std::atomic<bool> done = false;
    std::atomic<bool> free = false;
    std::thread other([&] {
        while (!done && !free) {
            if (app.game_mutex_.try_lock()) {
                free = app.away_since_ != 0;
                app.game_mutex_.unlock();
            }
        }
    });
    const Clock::time_point begin = Clock::now();
    while (!free && Clock::now() - begin < std::chrono::seconds(10)) {
        app.CheckLook();
    }
    done = true;
    other.join();
    Expect(free, "the look is checked without holding the game");
}

// After a delay the queue fills up again at once, not over the next ten seconds.
void SoundRefills(const fs::path& gba) {
    Ui ui;
    App& app = ui.app;
    ui.Drop(gba);
    app.options_.uncapped = false;
    ui.Frames(20);
    const auto queued = [&app] { return static_cast<uint32_t>(std::max(0, SDL_GetAudioStreamQueued(app.audio_stream_))); };
    std::vector<uint8_t> played(kAudioQueueTargetBytes);
    SDL_PauseAudioStreamDevice(app.audio_stream_); // so that the queue changes only as the test wants
    SDL_ClearAudioStream(app.audio_stream_);
    SDL_PutAudioStreamData(app.audio_stream_, played.data(), static_cast<int>(kAudioQueueTargetBytes / 4u));
    app.next_frame_ = Clock::now() - std::chrono::milliseconds(80);
    const Clock::time_point begin = Clock::now();
    app.Pace(begin, true, false);
    const double behind = std::chrono::duration<double>(begin - app.next_frame_).count();
    Expect(queued() == kAudioQueueTargetBytes / 4u && behind > 0.040 && behind < 0.055, "a drained queue is made up for by the next frames");
    SDL_PutAudioStreamData(app.audio_stream_, played.data(), static_cast<int>(kAudioQueueTargetBytes));
    app.next_frame_ = Clock::now() - std::chrono::milliseconds(80);
    const Clock::time_point again = Clock::now();
    app.Pace(again, true, false);
    Expect(std::chrono::duration<double>(again - app.next_frame_).count() < 0.010, "a full one is not: no rush, and no added delay");
}

// Gamepads are looked for on a thread of their own.
void Gamepads(const fs::path& gba) {
    Ui ui;
    App& app = ui.app;
    ui.Drop(gba);
    const auto attach = [] {
        SDL_VirtualJoystickDesc desc{};
        SDL_INIT_INTERFACE(&desc);
        desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
        desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
        desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
        return SDL_AttachVirtualJoystick(&desc);
    };
    const SDL_JoystickID first_id = attach();
    Expect(first_id != 0, "a virtual gamepad");
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1"); // the window is hidden
    for (int i = 0; i < 100 && !app.pad_; ++i) {
        ui.Frames(1);
        SDL_Delay(10);
    }
    Expect(app.pad_ != nullptr, "a new gamepad is found");
    if (app.pad_) {
        SDL_Joystick* stick = SDL_GetGamepadJoystick(app.pad_);
        const uint32_t button = 1u << static_cast<uint32_t>(std::find(app.pad_bindings_.begin(), app.pad_bindings_.end(), SDL_GAMEPAD_BUTTON_SOUTH) - app.pad_bindings_.begin());
        SDL_SetJoystickVirtualButton(stick, SDL_GAMEPAD_BUTTON_SOUTH, true);
        ui.Frames(1);
        Expect((app.pad_mask_ & button) != 0u, "a button counts in the very next frame");
        SDL_SetJoystickVirtualButton(stick, SDL_GAMEPAD_BUTTON_SOUTH, false);
        ui.Frames(1);
        Expect((app.pad_mask_ & button) == 0u, "and so does letting go");
    }
    SDL_DetachVirtualJoystick(first_id);
    for (int i = 0; i < 100 && app.pad_; ++i) {
        ui.Frames(1);
        SDL_Delay(10);
    }
    Expect(app.pad_ == nullptr && app.pads_.empty(), "one that is unplugged is let go");
    Expect(app.paused_ && app.pad_paused_, "and the game waits, as it was being played with it");
    SDL_Event stale{};
    stale.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
    stale.gbutton.which = 42;
    app.HandleEvent(stale);
    Expect(app.pad_paused_ && app.paused_, "a stale button event cannot resume the game");
    app.status_.clear();
    app.fullscreen_ = true;
    ui.Frames(2);
    ui.Shot("gamepad-gone");
    app.fullscreen_ = false;

    const auto until = [&ui](const auto& done) {
        for (int i = 0; i < 100 && !done(); ++i) {
            ui.Frames(1);
            SDL_Delay(10);
        }
        return done();
    };
    const auto press = [&ui](SDL_Gamepad* pad, bool down) {
        SDL_SetJoystickVirtualButton(SDL_GetGamepadJoystick(pad), SDL_GAMEPAD_BUTTON_SOUTH, down);
        ui.Frames(1);
    };
    const auto id_of = [](SDL_Gamepad* pad) { return SDL_GetGamepadID(pad); };
    attach();
    Expect(until([&] { return app.pad_ != nullptr; }) && !app.paused_ && !app.pad_paused_, "it goes on when the gamepad is back");

    // A second one: heard only once a button is pressed on it.
    attach();
    Expect(until([&] { return app.pads_.size() == 2u; }), "a second gamepad is opened as well");
    if (app.pads_.size() == 2u) {
        SDL_Gamepad* const one = app.pads_[0];
        SDL_Gamepad* const two = app.pads_[1];
        Expect(app.pad_ == one, "but the first one plays on");
        SDL_SetJoystickVirtualAxis(SDL_GetGamepadJoystick(two), SDL_GAMEPAD_AXIS_LEFTX, 32000);
        ui.Frames(2);
        Expect(app.pad_ == one && app.stick_mask_ == 0u, "a worn stick on the second changes nothing");
        press(one, true);
        press(two, true);
        Expect(app.pad_ == two && app.pad_mask_ != 0u && app.stick_mask_ != 0u, "a button on it hands over");
        press(one, false);
        Expect(app.pad_mask_ != 0u, "letting go of the first is not letting go of the second");
        press(two, false);
        Expect(app.pad_mask_ == 0u && !app.paused_, "and the second lets go by itself");
        ui.Settings("Controls");
        ui.Shot("settings-two-gamepads");
        app.show_settings_ = false;

        SDL_DetachVirtualJoystick(id_of(two));
        Expect(until([&] { return app.pads_.size() == 1u; }) && app.pad_ == one && app.paused_, "losing the one in use pauses, with another one at hand");
        press(one, true);
        Expect(!app.paused_ && app.pad_mask_ == 0u, "a button there goes on, and is not pressed in the game");
        press(one, false);

        // Someone at the keyboard does not care.
        ui.Press(SDL_SCANCODE_Z);
        SDL_DetachVirtualJoystick(id_of(one));
        Expect(until([&] { return app.pads_.empty(); }) && !app.paused_, "unplugging one that is not in use pauses nothing");

        // Paused for the gamepad, then by hand: only the player's own choice counts.
        attach();
        until([&] { return app.pad_ != nullptr; });
        press(app.pad_, true);
        SDL_DetachVirtualJoystick(id_of(app.pad_));
        Expect(until([&] { return app.pad_paused_; }), "paused again");
        ui.Press(SDL_SCANCODE_P);
        Expect(!app.paused_ && !app.pad_paused_, "P goes on without it");
        app.SetPaused(true);
        attach();
        Expect(until([&] { return app.pad_ != nullptr; }) && app.paused_, "a pause by hand outlasts a new gamepad");
        SDL_DetachVirtualJoystick(id_of(app.pad_));
        until([&] { return app.pads_.empty(); });
    }
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "0");
}
#endif

void HighDpi(const fs::path& gba) {
    g_scale = 2.0f;
    {
        Ui ui;
        const bool segoe = ImGui::GetIO().FontDefault != nullptr; // without Windows' font the built-in one is used
        Expect(ImGui::GetFontSize() == (segoe ? 34.0f : 26.0f) && ui.app.menu_height_ > 40, "text and bars are twice the size at 200%");
        ui.Shot("dpi200-start");
        ui.Drop(gba);
        Expect(ui.WindowSize().first == 240 * 6, "a 3x window has 6x the pixels");
        SDL_SetWindowSize(ui.app.window_, 1900, 1400);
        ui.Frames(2);
        ui.app.OpenSettings(App::Page::General);
        ui.Frames(3);
        ui.Shot("dpi200-settings");
        ui.app.options_.ui_scale = 1.5f; // moved to another screen
        ui.app.CheckLook();
        ui.Frames(2);
        Expect(segoe ? ImGui::GetFontSize() == 26.0f || ImGui::GetFontSize() == 25.0f : ImGui::GetFontSize() == 20.0f, "moving to another screen changes the text size at once");
        ui.Shot("dpi150-settings");
    }
    g_scale = 1.0f;
}

#ifdef _WIN32
// `rom` is a copy, with a copy of its real save beside it.
int RecoverRealSave(const fs::path& rom) {
    fs::path save = rom;
    save.replace_extension(".sav");
    const std::vector<uint8_t> real = Bytes(save);
    if (real.empty()) {
        std::cerr << "Recovery needs a nonempty save fixture.\n";
        return 1;
    }
    Ui ui;
    if (!ui.ready) {
        return 77;
    }
    const bool ds = rom.extension() == ".nds";
    const auto chip = [&]() -> const std::vector<uint8_t>& {
        return ds ? ui.session->ds().core().memory().io().card().backup().data()
                  : ui.session->gba().core().bus().backup().data();
    };
    // Both Drop and the confirmation click run three frames. Some games write
    // to the chip during those frames, so compare with a normal boot.
    ui.Drop(rom);
    if (!ui.session) {
        return 1;
    }
    const auto expected = chip();
    ui.app.CloseGame();
    Write(save, real);
    Expect(core::ArchivePreviousSave(save), "the real save goes into the backups");
    Write(core::VaultFolder(save) / "previous-2.sav", std::vector<uint8_t>(real.begin(), real.begin() + real.size() / 2 + 1));
    Write(save, std::vector<uint8_t>(real.size(), static_cast<uint8_t>(~real.front())));

    ui.Drop(rom);
    ui.app.paused_ = true; // Keep the game from regenerating the original before Restore.
    ui.Room();
    ui.app.OpenVault(rom);
    ui.Frames(3);
    // By content: a game that already wrote its save has moved the backups up by one.
    int number = 0;
    int half = 0;
    for (const auto& row : ui.app.vault_rows_) {
        number = Bytes(row.entry.path) == real ? row.entry.number : number;
        half = row.entry.size == real.size() / 2 + 1 ? row.entry.number : half;
    }
    const Item* damaged = ui.Find("Save backups", "Restore...###restore" + std::to_string(half));
    Expect(damaged != nullptr && !damaged->enabled, "half a save is refused");
    Expect(number != 0, "the real one is listed");
    Expect(Bytes(save) != real, "recovery starts with different save data");
    ui.Click("Save backups", "Restore...###restore" + std::to_string(number));
    ui.Click("Restore save?", "Restore");
    if (!ui.session) {
        std::cerr << "Restore did not restart the game.\n";
        return 1;
    }
    Expect(Bytes(save) == real, "it is back, byte for byte");
    Expect(chip() == expected, "the restarted chip matches a normal boot with the original save");
    ui.app.paused_ = false;
    ui.Frames(300);
    ui.app.CloseGame();
    std::cout << rom.filename() << ": " << real.size() << " bytes, after playing on "
              << (Bytes(save) == real ? "unchanged" : "changed by the game") << "\n";
    return g_failures == 0 ? 0 : 1;
}

// Opens two games in turn, each played for a moment, and looks at what is left behind.
int SwitchForLong(int times, const fs::path& first, const fs::path& second) {
    const auto measure = [] {
        PROCESS_MEMORY_COUNTERS_EX memory{};
        GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory));
        DWORD handles = 0;
        GetProcessHandleCount(GetCurrentProcess(), &handles);
        return std::make_pair(static_cast<double>(memory.PrivateUsage) / (1024.0 * 1024.0), static_cast<int>(handles));
    };
    Ui ui;
    if (!ui.ready) {
        return 77;
    }
    std::pair<double, int> before;
    const int warm_up = std::min(20, times / 4);
    for (int i = 0; i < times; ++i) {
        ui.Drop(i % 2 == 0 ? first : second);
        ui.Frames(20);
        Expect(ui.session != nullptr && ui.session->kernel().state() == runtime::RuntimeState::Running, "the game runs");
        if (i % 2 == 1 && i >= warm_up && before.second == 0) {
            before = measure();
        }
    }
    const auto after = measure();
    std::cout << times << " switches: private memory " << before.first << " -> " << after.first << " MiB, handles " << before.second
              << " -> " << after.second << "\n";
    Expect(after.first - before.first < 8.0 && after.second - before.second < 30, "memory and handles stay level");
    return g_failures == 0 ? 0 : 1;
}
#endif

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: emugbds_ui_tests <fixture folder> [folder for screenshots]\n";
        return 1;
    }
    SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");
#ifdef _WIN32
    const bool recover = argc == 3 && std::string(argv[1]) == "--recover";
    if (recover || (argc == 5 && std::string(argv[1]) == "--switch")) {
        // Copies: the games write their saves next to them.
        g_home = fs::temp_directory_path() / ("emugbds-switch-" + std::to_string(GetCurrentProcessId()));
        fs::create_directories(g_home);
        const auto copy = [](const fs::path& rom, const char* name) {
            const fs::path to = g_home / (name + rom.extension().string());
            fs::copy_file(rom, to);
            return to;
        };
        int result = 0;
        if (recover) {
            fs::copy_file(fs::path(argv[2]).replace_extension(".sav"), g_home / "game.sav");
        }
        const fs::path first = copy(argv[recover ? 2 : 3], recover ? "game" : "game0");
        const fs::path second = recover ? fs::path() : copy(argv[4], "game1");
        const fs::path before = fs::current_path();
        fs::current_path(g_home); // so a bios folder in the working directory, and its firmware save, stay out of it
        result = recover ? RecoverRealSave(first) : SwitchForLong(std::max(8, std::atoi(argv[2])), first, second);
        fs::current_path(before);
        std::error_code error;
        fs::remove_all(g_home, error);
        return result;
    }
#endif
    if (argc > 2) {
        g_shots = fs::absolute(argv[2]);
        fs::create_directories(g_shots);
    }
    const fs::path root = fs::temp_directory_path() / ("emugbds-ui-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const fs::path roms = root / "roms";
    fs::create_directories(roms);
    for (const char* name : {"ui.gba", "ui.nds", "test.gb", "gba_bios.bin"}) {
        fs::copy_file(fs::path(argv[1]) / name, roms / name);
    }
    fs::rename(roms / "ui.nds", roms / "ds.nds"); // or it would share ui.sav with the GBA game
    fs::copy_file(roms / "ui.gba", roms / "other.gba");
    g_home = root / "app";
    fs::create_directories(g_home);
    const fs::path before = fs::current_path();
    fs::current_path(g_home); // not where a bios folder may be

    int result = 0;
    if (Ui probe; !probe.ready) {
        std::cerr << "skipped: no window with OpenGL 3 here\n";
        result = 77;
    }
    fs::remove(g_home / "emugbds.ini");
    if (result == 0) {
        const std::vector<std::pair<const char*, std::function<void()>>> tests = {
            {"start_page_and_migration", [&] { StartPageAndMigration(roms / "ui.gba"); }},
            {"start_page_look", [&] { StartPageLook(roms / "ui.gba"); }},
            {"start_page_filter", [&] { StartPageFilter(roms / "ui.gba"); }},
            {"save_states", [&] { SaveStates(roms / "ui.gba", roms / "other.gba"); }},
            {"per_game_settings", [&] { PerGameSettings(roms / "ui.gba", roms / "other.gba"); }},
            {"debug_panel_escape", [&] { DebugPanelEscape(roms / "ui.gba"); }},
            {"load_state_option", [&] { LoadStateOption(roms / "ui.gba"); }},
            {"rotated_filters", [&] { RotatedFilters(roms / "ds.nds"); }},
            {"per_game_video", [&] { PerGameVideo(roms / "ui.gba"); }},
            {"video_filters", [&] { VideoFilters(roms / "ui.gba"); }},
            {"vulkan_workflow", [&] { VulkanWorkflow(roms / "ui.gba"); }},
            {"software_workflow", [&] { SoftwareWorkflow(roms / "ui.gba"); }},
            {"overlay", [&] { Overlay(roms / "ui.gba"); }},
            {"performance_monitor", [&] { PerformanceMonitor(roms / "ui.gba"); }},
            {"memory_viewer", [&] { MemoryViewer(roms / "ui.gba", roms / "ds.nds"); }},
            {"properties_and_report", [&] { PropertiesAndReport(roms / "ui.gba", roms / "ds.nds"); }},
            {"settings_pages", [&] { SettingsPages(roms / "ui.gba"); }},
            {"controller_profiles", [&] { ControllerProfiles(); }},
            {"dsi_sd_card_image", [&] { DsiSdCardImage(roms / "ds.nds"); }},
            {"texture_packs", [&] { TexturePacks(roms / "ds.nds"); }},
            {"gb_workflow", [&] { GbWorkflow(roms / "test.gb"); }},
            {"ds_and_menus", [&] { DsAndMenus(roms / "ds.nds"); }},
            {"vault", [&] { Vault(roms / "ui.gba"); }},
            {"safe_switching", [&] { SafeSwitching(roms / "ui.gba", roms / "ds.nds"); }},
            {"shortcuts_and_layout", [&] { ShortcutsAndLayout(roms / "ui.gba", roms / "ds.nds"); }},
            {"binding_warnings", BindingWarnings},
            {"game_screenshots", [&] { GameScreenshots(roms / "ds.nds"); }},
            {"cartridge_slots", [&] { CartridgeSlots(roms); }},
            {"ds_menu_to_gba", [&] { DsMenuToGba(roms); }},
            {"sound", [&] { Sound(roms / "ui.gba"); }},
            {"fewer_pictures", [&] { FewerPictures(roms / "ds.nds"); }},
            {"high_dpi", [&] { HighDpi(roms / "ui.gba"); }},
#ifdef _WIN32
            {"stalls_gba", [&] { Stalls(roms / "ui.gba"); }},
            {"stalls_ds", [&] { Stalls(roms / "ds.nds"); }},
            {"sound_refills", [&] { SoundRefills(roms / "ui.gba"); }},
            {"gamepads", [&] { Gamepads(roms / "ui.gba"); }},
#endif
        };
        for (const auto& [name, run] : tests) {
            std::cout << "[ RUN ] " << name << std::endl;
            run();
        }
        bool leftovers = false;
        for (const auto& entry : fs::recursive_directory_iterator(root)) {
            leftovers |= entry.path().extension() == ".tmp";
        }
        Expect(!leftovers, "no temporary files are left behind");
        std::cout << (g_failures == 0 ? "All UI tests passed.\n" : std::to_string(g_failures) + " UI check(s) failed.\n");
        result = g_failures == 0 ? 0 : 1;
    }
    std::error_code error;
    fs::current_path(before, error);
    fs::remove_all(root, error);
    return result;
}
