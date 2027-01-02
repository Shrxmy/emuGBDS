#pragma once

// The window itself, behind RunApp (App.h). One class, one file per part of the job:
//   App.cpp          start-up, the main loop, sleeping while idle, settings
//   AppInput.cpp     events, shortcuts, gamepad, microphone, what the core gets
//   AppGameplay.cpp  running frames: sound, picture, pacing, layout
//   AppThreads.cpp   the helpers: gamepads, and the game while the window is stuck
//   AppSession.cpp   opening, closing and restarting games
//   AppSaves.cpp     save states
//   AppCarts.cpp     the cartridge slots window
//   AppVault.cpp     the backups of battery saves (Save Vault)
//   AppInfo.cpp      game properties, the diagnostic report
//   AppStart.cpp     the start page
//   AppSettings.cpp  the Settings window
//   AppDebug.cpp     performance monitor, memory viewer
//   AppUi.cpp        menus, status bar, debug panel, dialogs, messages

#include "App.h"

#include "FileBrowser.h"
#include "Theme.h"
#include "VideoFilterGl.h"
#include "VideoVulkan.h"
#include "VideoSoftware.h"
#include "WindowsShell.h"
#include "emugbds/core/CheatEngine.h"
#include "emugbds/core/SaveFile.h"
#include "emugbds/core/SaveVault.h"
#include "emugbds/frontend/FrameStats.h"
#include "emugbds/frontend/LogFile.h"
#include "emugbds/frontend/RewindBuffer.h"
#include "emugbds/frontend/SaveSlots.h"
#include "emugbds/frontend/Settings.h"
#include "emugbds/frontend/Text.h"
#include "emugbds/ingba/Backup.h"

#include "imgui.h"
#include "imgui_impl_opengl3.h"
#include "imgui_impl_sdl3.h"
#include "imgui_impl_sdlrenderer3.h"

#define SDL_MAIN_HANDLED
#include <SDL3/SDL.h>
#include <SDL3/SDL_opengl.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <future>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace emugbds::frontend {

using Clock = std::chrono::steady_clock;

constexpr int kDsWidth = 256;
constexpr int kDsScreenHeight = 192;
constexpr double kFrameRate = 59.7275;
constexpr auto kFrameTarget = std::chrono::duration<double>(1.0 / kFrameRate);
constexpr int kSampleRate = 32768; // of both consoles
constexpr uint32_t kSampleBytes = 2u * sizeof(int16_t); // one stereo sample
// About 60 ms of queued audio: enough to ride out frame jitter.
constexpr uint32_t kAudioQueueTargetBytes = 2048u * kSampleBytes;
constexpr double kStatusSeconds = 4.0;
constexpr double kPointerSeconds = 2.0; // in fullscreen, until a still pointer hides
// How long the UI goes on drawing after an event: past ImGui's slowest reaction, a tooltip at 0.55 s.
constexpr auto kAwakeTime = std::chrono::milliseconds(700);
constexpr auto kFrameLate = std::chrono::milliseconds(25); // longer than any frame with time to spare; well within the sound queue
constexpr int kMostCovered = 20; // frames the game plays on, about a third of a second, while the window is stuck
constexpr int kLogoPixels = 128;
constexpr const char* kTimeFormat = "%Y-%m-%d %H:%M";
constexpr const char* kTitle = "emuGBDS " EMUGBDS_VERSION;

struct MemoryRegion {
    const char* name;
    bool arm9; // DS: which CPU's bus to read through
    uint32_t base;
    uint32_t size;
};

const std::vector<MemoryRegion>& MemoryRegions(bool gba, bool gb = false);

struct SaveChip {
    const char* name;
    uint32_t size;
};

// The DS core picks the chip type from the save file's size (see inds::Backup).
constexpr std::array<SaveChip, 7> kSaveChips = {{
    {"EEPROM 512 B", 0x200u},
    {"EEPROM 8 KB", 0x2000u},
    {"EEPROM 64 KB", 0x10000u},
    {"EEPROM 128 KB", 0x20000u},
    {"FLASH 256 KB", 0x40000u},
    {"FLASH 512 KB", 0x80000u},
    {"FLASH 1 MB", 0x100000u},
}};

// In the order of App::PathSetting; boot::ResolveDefaultBootPaths names them the same way.
constexpr std::array<const char*, 10> kBiosNames = {
    "GBA BIOS", "DS ARM7 BIOS", "DS ARM9 BIOS", "DS firmware", "GB boot ROM", "GBC boot ROM",
    "DSi ARM7 BIOS", "DSi ARM9 BIOS", "DSi firmware", "DSi NAND"};

const char* ChipName(ingba::BackupType type);

inline double SecondsSince(Clock::time_point time) {
    return std::chrono::duration<double>(Clock::now() - time).count();
}

inline const char* LayoutLabel(DsLayout layout) {
    switch (layout) {
    case DsLayout::Horizontal: return "Side by side";
    case DsLayout::Hybrid: return "Large primary + small secondary";
    case DsLayout::Single: return "Single screen";
    default: return "Top above bottom";
    }
}

inline GLuint NewTexture() {
    GLuint texture = 0u;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return texture;
}

class App {
public:
    App(const AppOptions& options, std::unique_ptr<Session>& session) : options_(options), session_(session) {}
    bool Run(uint64_t& executed_frames, std::string& error);


#ifdef EMUGBDS_UI_TESTS
public: // the tests look at and set everything
#else
private:
#endif
    enum class Browse { Rom, GbaBios, Bios7, Bios9, Firmware, GbBoot, GbcBoot, DsiBios7, DsiBios9, DsiFirmware, DsiNand, Slot1, Slot2, DsiSd };
    enum class Page { General, Video, Sound, Controls, Saves, Ds, Bios, Game }; // of the Settings window
    enum class SlotAction { Overwrite, Rename, Delete, LoadLegacy };                 // that a dialog asks about
    enum class ErrorAction { None, BiosSettings, SaveBackups };           // a button besides OK
    struct Chord { // a keyboard shortcut
        SDL_Scancode key = SDL_SCANCODE_UNKNOWN;
        SDL_Keymod modifiers = SDL_KMOD_NONE; // SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_SHIFT
    };
    struct RecentGame { // a row of the start page
        std::string rom;
        bool missing = false;
        ImTextureID icon = 0u; // custom PNG/BMP from icons/, or a DS game's own banner; 0: vector cart
        uint32_t shell_rgb = 0u; // iconic cart shell tint (0xRRGGBB) when falling back to vector cart
    };
    struct VaultRow {
        core::VaultEntry entry;
        std::string state;   // "OK", "Same as now", ...
        std::string problem; // why it cannot be restored
    };
    struct CartView { // a cartridge in the slots window
        std::string title;   // from its header
        std::string save;    // what is known about its save
        std::string warning;
        std::string error;   // why it cannot start
    };
    struct InfoRow {
        std::string name;
        std::string value;
    };
    struct BiosView { // one file on the BIOS page
        std::string text;
        std::string summary; // for the report: no names or folders
        bool bad = false;
    };
    struct SlotView {
        SlotInfo info;
        ImTextureID texture = 0u;
    };

    // The window's thread owns everything here and holds game_mutex_, except while one of these exists: around calls
    // into Windows and the graphics driver that may not come back for a while, and around the sleep between frames,
    // which a busy PC can end late. Inside, touch only what CoverStalls does not: the window, OpenGL, ImGui and the
    // picture already copied.
    class Away {
    public:
        explicit Away(App& app, Clock::time_point since = Clock::now())
            : app_(app), prev_in_away_(app.in_away_) {
            app_.in_away_ = true;
            app_.away_since_ = since.time_since_epoch().count();
            app_.game_lock_.unlock();
        }
        ~Away() {
            app_.away_since_ = 0; // first, so that CoverStalls gives way
            app_.game_lock_.lock();
            app_.in_away_ = prev_in_away_;
        }
        Away(const Away&) = delete;
        Away& operator=(const Away&) = delete;

    private:
        App& app_;
        bool prev_in_away_ = false;
    };

    bool StartPads(std::string& error);
    void WatchPads(std::promise<std::string>& ready); // a thread of its own
    void AskPads(); // for what is held right now; the events are in SDL's queue afterwards
    void CoverStalls(); // a thread of its own
    bool MayCover() const;
    void StopThreads();
    bool NextEvent(SDL_Event& event);
    void BeginSizeMove();
    void TickSizeMove();
    void EndSizeMove();

    void Frame();
    // With no game running, or a paused one, the picture only changes when something happens: sleep until then.
    void WaitWhileIdle();
    // The window is minimized and no dialog is outside it, so nothing drawn would be seen.
    bool Hidden() const;

    bool InitSdl(std::string& error);
    void LoadFonts();
    // Theme, text size and bar height, from the settings and the screen the window is on.
    void ApplyLook();
    void CheckLook(); // whether Windows' theme or the screen's scale changed
    float DisplayScale() const;
    void PlaceWindow(); // where it was last time, if that is still on a screen
    void ShutdownSdl();
    std::filesystem::path BasePath() const;
    void LoadSettings();
    void SaveSettings();
    void RebuildBindings();
    std::string* PathSetting(int index);

    // Sessions
    void OpenRom(const std::filesystem::path& rom);
    // Fills in the BIOS files; returns what is wrong with the ones it had to leave out.
    std::vector<std::string> ResolvePaths(runtime::BootConfig& config) const;
    // Starts `config` in place of the running game, which goes on if the new one cannot start.
    // `keep` holds save locks to take over.
    void Boot(const runtime::BootConfig& config, const std::vector<std::string>& problems = {}, core::SaveLocks keep = {});
    // Writes the running game's saves, or if that fails, copies of them to rescued-saves. False: neither worked.
    bool KeepSaves();
    bool KeepBatterySaves(); // its part without the DSi SD card
    bool MayQuit();
    void EndSession(); // the game's own part of closing: settings, playtime, slots
    void CommitPlaytime();
    // The console's DS files that `config` lacks for starting the DS menu; empty: none.
    static std::string MissingDsFiles(const runtime::BootConfig& config);
    void ShowMissingDsFiles(const std::string& missing);
    static std::string MissingDsiFiles(const runtime::BootConfig& config);
    void ShowMissingDsiFiles(const std::string& missing);
    void StartDsiMenu();
    std::optional<std::filesystem::path> GameRom() const; // the one whose battery save is in use
    void ResetGame();
    // The running game's save states: states/<game>-<id>.state next to the executable is slot 1
    // (F5 / F7), see SaveSlots.h for the others.
    void SaveGameState(int slot);
    bool RestoreState(const std::vector<uint8_t>& state, std::string& error); // needs a running game
    void LoadGameState(int slot, bool allow_legacy = false);
    std::filesystem::path StatePath() const;
    bool DsSession() const; // also once its Slot-2 game runs in GBA mode
    void EnterGbaMode();
    // Puts a cartridge into (or with nullopt, takes it out of) carts_. A running game keeps the ones it started
    // with: the DS reads its slots at power-on, and a restart nobody asked for would lose progress.
    void SetSlot(int slot, const std::optional<std::filesystem::path>& rom);
    // The GBA cartridge last used in Slot-2 with this DS game; it may be gone by now.
    std::optional<std::filesystem::path> RememberedSlot2(const std::filesystem::path& nds) const;
    void RememberSlot2();
    // Starts the DS with carts_: the card's game, or the DS menu.
    void StartDs(bool menu);
    void OpenCarts();
    void RefreshCarts();
    void DrawCartsWindow();
    void DrawCart(int slot);
    static std::string AbsoluteKey(const std::filesystem::path& path);
    void CloseGame();
    std::string GameName() const;
    std::optional<std::filesystem::path> DsSavePath() const;
    bool ReplaceSave(const std::filesystem::path& save, const std::vector<uint8_t>& bytes);
    void RecreateSave(const std::filesystem::path& save, uint32_t size);

    // Frame loop
    void HandleEvent(const SDL_Event& event);
    void HandleHotkey(const SDL_KeyboardEvent& key);
    static Chord ParseChord(const std::string& name);
    static std::string ChordName(const Chord& chord);
    const char* HotkeyLabel(Hotkey key) const { return settings_.hotkeys[static_cast<size_t>(key)].c_str(); }
    bool Capturing() const noexcept { return capture_button_ >= 0 || capture_pad_button_ >= 0 || capture_hotkey_ >= 0; }
    void StopCapturing() { capture_button_ = capture_pad_button_ = capture_hotkey_ = -1; }
    void SetHotkey(size_t index, const std::string& name);
    void OpenPads(); // the ones that are not open yet
    void UsePad(SDL_Gamepad* pad);
    void ClosePad(SDL_JoystickID which);
    void ResumeWithPad();
    void SetPaused(bool paused);
    void SwapScreens();
    void SendInput();
    bool HasSolarSensor() const {
        return session_ && (ShowingDs() ? session_->ds().core().memory().HasSolarSensor()
            : session_->kernel().active_mode() == core::EmuMode::GBA && session_->gba().HasSolarSensor());
    }
    bool PianoKey(SDL_Scancode key, bool down); // true if the Easy Piano is in and has it
    bool HasMotionSensor() const { return session_ && session_->kernel().active_mode() == core::EmuMode::GBA && session_->gba().HasMotionSensor(); }
    void ReadMotion(runtime::InputSnapshot& input); // for GBA cartridges that feel how the console is held
    void DrawSunlight(); // in the Game menu of a game that has the sensor, and in the settings
    // The sound device is only open while a game runs: an open one costs CPU time even when silent.
    void OpenAudio();
    void CloseAudio();
    // Opens or closes the PC microphone to match the setting and what is running.
    void UpdateMicrophone();
    // Opt-in PC webcam feed for DSi Camera (closed unless enabled in Settings > Nintendo DS).
    void UpdateWebcam();
    void SetUnseen(bool unseen); // whether the next frames' pictures are left out
    void RunEmulation(Clock::time_point frame_begin);
    bool TickOnce(bool queue_audio);
    void QueueAudio(const runtime::AudioChunk& audio);
    void ObserveFrameRatio(double ratio, double work);
    void StretchAudio(uint32_t queued); // audio_tail_ to the game's real speed, when the PC cannot hold the full one
    void FadeOutAudio(); // plays the last moment backwards into silence: a cut would click
    // Copies the picture. True when it is another one than before; only then the graphics card gets it.
    bool UpdatePicture();
    void UploadPicture();
    // Puts the window on the screen, unless it would look exactly as it does.
    void Render(bool new_picture);
    bool InterfaceChanged(); // since it was last drawn
    bool DriverBusy(); // drawing now would only wait
    void UpdateFps();
    void Pace(Clock::time_point frame_begin, bool emulated, bool fast);

    // The value in effect: the running game's own, or else the one for all games.
    template <typename T>
    T& InEffect(std::optional<T> GameOverrides::*own, T& all) {
        const auto game = settings_.games.find(game_key_);
        return game != settings_.games.end() && game->second.*own ? *(game->second.*own) : all;
    }
    template <typename T>
    T InEffect(std::optional<T> GameOverrides::*own, const T& all) const {
        const auto game = settings_.games.find(game_key_);
        return game != settings_.games.end() && game->second.*own ? *(game->second.*own) : all;
    }
    int Rotation() const { return InEffect(&GameOverrides::ds_rotation, settings_.ds_rotation); }
    bool Widescreen() const { return InEffect(&GameOverrides::ds_widescreen, settings_.ds_widescreen); }
    void ApplyDsVideo();
    int& Scale() { return InEffect(&GameOverrides::scale, ShowingDs() ? settings_.ds_scale : ShowingGb() ? settings_.gb_scale : settings_.gba_scale); }
    DsLayout Layout() const {
        const auto game = settings_.games.find(game_key_);
        return game != settings_.games.end() ? game->second.ds_layout.value_or(settings_.ds_layout) : settings_.ds_layout;
    }
    DsLayout& Layout() { return InEffect(&GameOverrides::ds_layout, settings_.ds_layout); }
    int& Volume() { return InEffect(&GameOverrides::volume, settings_.volume); }
    bool& Muted() { return InEffect(&GameOverrides::muted, settings_.muted); }
    Bindings& Keys() { return InEffect(&GameOverrides::keys, settings_.keys); }
    Bindings& Pad() { return InEffect(&GameOverrides::pad, settings_.pad); }
    GameOverrides Overrides() const {
        const auto game = settings_.games.find(game_key_);
        return game != settings_.games.end() ? game->second : GameOverrides{};
    }

    // Layout
    bool ShowingGb() const noexcept { return session_ && session_->kernel().active_mode() == core::EmuMode::GB; }
    bool ShowingGba() const noexcept { return session_ && session_->kernel().active_mode() == core::EmuMode::GBA; }
    bool ShowingDs() const noexcept { return session_ && session_->kernel().active_mode() == core::EmuMode::DS; }
    bool FastForward() const noexcept { return fast_forward_toggle_ || fast_forward_hold_ || trigger_fast_forward_; }
    void UpdateStick();
    std::pair<int, int> ContentSize() const; // of the picture, in the console's pixels
    // Where each DS screen (top, bottom) or the GBA one goes.
    int Screens(std::array<SDL_Rect, 2>& src, std::array<SDL_Rect, 2>& dst);
    int ScreensAtScale(std::array<SDL_Rect, 2>& src, std::array<SDL_Rect, 2>& dst,
                       int x, int y, float scale) const;
    int StatusBarHeight() const noexcept { return settings_.show_status_bar && !fullscreen_ ? menu_height_ : 0; }
    void ResizeWindow();
    void ToggleFullscreen();

    // UI
    void DrawUi();
    // Begins a window that Esc closes and that has the keyboard while it is in front.
    bool BeginDialog(const char* name, bool* open, const ImVec2& size);
    bool DialogHasKeys() const noexcept { return dialog_focus_ || popup_open_; }
    void DrawMenuBar();
    void DrawNotices();
    void DrawFps();
    void DrawAbout();
    int64_t Playtime(const std::string& key) const; // seconds, the running game's up to now
    static std::vector<InfoRow> CartridgeInfo(const std::filesystem::path& rom, bool title);
    void OpenProperties(const std::filesystem::path& rom);
    void DrawPropertiesWindow();
    std::string Diagnostics(bool name_game);
    void OpenReport();
    void DrawReportWindow();
    void ExportReport();
    void RefreshBios();
    void WarnAboutBiosCalls();
    void DrawStatusBar();
    void DrawStartPage();
    void DrawRecentGames(float width);
    void DrawRecentMenu(const RecentGame& game);
    void DrawSparkles(const ImVec2& middle, float size);
    void RefreshRecents();
    void BrowseForRom();
    void OpenFilePicker(Browse kind, const std::string& title, const std::filesystem::path& initial_dir,
                        const std::vector<FileFilter>& filters, std::vector<std::string> fallback_extensions);
    void ApplyPickedFile(Browse kind, const std::filesystem::path& chosen);
    void OpenSettings(Page page);
    void DrawSettingsWindow();
    void DrawGeneralPage();
    void DrawVideoPage();
    void DrawSoundPage();
    void DrawControlsPage();
    void DrawProfiles();
    void CreateSdImage();
    void DrawHotkeys();
    void DrawSavesPage();
    void DrawDsPage();
    void DrawBiosPage();
    void DrawGamePage();
    void DrawBindings(Bindings& keys, Bindings& pad, bool for_game);
    // Save Vault: the previous versions of one game's battery save.
    void OpenVault(const std::filesystem::path& rom);
    void RefreshVault();
    void DrawVaultWindow();
    void DrawVaultPopup();
    std::string VaultProblem(const std::vector<uint8_t>& bytes) const;
    bool AskToRestore(const VaultRow& row);
    void RestoreBackup();
    void ExportBackup(const VaultRow& row);
    static bool ScaleCombo(const char* label, int& scale);
    static bool LayoutCombo(const char* label, DsLayout& current);
    static void NoteOverride(bool own);
    void DrawSlotsWindow();
    void RefreshSlots();
    void AskAboutSlot(SlotAction action, int number);
    void DrawSlotPopup();
    std::filesystem::path CheatFilePath() const;
    void LoadCheats();
    std::optional<uint64_t> ActiveCheatTitle() const;
    void SyncCheatTitle();
    void UpdateGbRomPatches();
    void SaveCheats();
    void ApplyCheats();
    void DrawCheatsWindow();
    uint32_t RewindStride() const;
    void ConfigureRewind();
    void DrawDebugWindow();
    void DrawMonitor();
    static std::string PowerText(SDL_PowerState state, int percent);
    void DrawMemoryWindow();
    bool GoToMemory(const std::string& text); // hexadecimal
    std::string MemoryRow(const MemoryRegion& region, uint32_t row) const;
    std::optional<uint8_t> ReadMemory(const MemoryRegion& region, uint32_t offset) const; // empty: outside, or nothing mapped
    void DrawPopups();
    std::string SaveStatus() const;
    void ShowStatus(std::string text);
    void ShowError(std::string text, ErrorAction action = ErrorAction::None);
    // Something to know that does not stop the game; stays in the corner until it is dismissed.
    void ShowNotice(std::string text);

    // Debug outputs
    void SaveScreenshot();
    void DumpMemory(const MemoryRegion& region);
    std::filesystem::path OutputFile(const char* folder, const std::string& name) const;
    // <folder>/<name><extension>, or with -2, -3... if there is one already.
    std::filesystem::path NewOutputFile(const char* folder, const std::string& name, const char* extension) const;

    AppOptions options_;
    std::unique_ptr<Session>& session_;
    Settings settings_;
    std::filesystem::path settings_path_;
    std::optional<LogFile> log_;
    std::array<SDL_Scancode, Settings::kButtonCount> bindings_{};
    std::array<Chord, kHotkeyCount> hotkeys_{};
    FileBrowser browser_;
    std::array<char, 1024> sd_path_edit_{};
    std::array<char, 128> lan_peer_edit_{};
    bool lan_peer_editing_ = false;
    std::array<char, 64> wfc_dns_edit_{};
    bool wfc_dns_editing_ = false;
    bool sd_path_editing_ = false;
    std::array<char, kMaxProfileName + 1u> profile_name_{};
    Browse browse_ = Browse::Rom;
    std::array<std::optional<std::filesystem::path>, 2> carts_{}; // Slot-1 (DS) and Slot-2 (GBA), for the next start
    std::array<CartView, 2> cart_views_{};
    bool show_carts_ = false;
    bool carts_stale_ = true; // look at the files again before drawing them
    bool became_gba_ = false; // the last tick did: see EnterGbaMode

    SDL_Window* window_ = nullptr;
    SDL_GLContext gl_context_ = nullptr;
    GLuint texture_ = 0u;
    GLuint prev_texture_ = 0u;
    bool has_prev_ = false;
    std::vector<uint32_t> uploaded_picture_;
    VideoFilterGl filter_gl_;
    VideoVulkan vulkan_;
    VideoSoftware software_;
    bool using_software_ = false;
    bool opengl_failed_ = false;
    std::vector<VideoVulkan::Device> gpu_devices_;
    std::vector<uint32_t> previous_picture_;
    bool using_vulkan_ = false;
    int vulkan_viewports_ = 1;
    bool vulkan_failed_ = false;
    VsyncMode applied_vsync_ = static_cast<VsyncMode>(-1);
    std::string gpu_name_;
    std::array<ScreenQuad, 2> filter_quads_{};
    int filter_count_ = 0;
    FilterUniforms FilterParams() const;
    void DrawFilteredScreens();
    ImTextureID CreateUiTexture(uint32_t width, uint32_t height, const void* pixels);
    void DeleteUiTexture(ImTextureID& texture);
    ImTextureID logo_ = 0u;    // the program's icon, for the start page; 0 where it could not be read
    Clock::time_point sparkle_time_{}; // when the pointer reached the logo
    bool logo_hovered_ = false;
    std::vector<RecentGame> recents_;
    bool recents_stale_ = true;
    std::optional<CartridgeKind> start_system_; // the recent games shown; empty: of every system
    std::array<char, 64> start_filter_{};
    Clock::time_point awake_until_{};
    SDL_AudioStream* audio_stream_ = nullptr;
    bool audio_failed_ = false; // opening it failed: tried again after the next pause
    float audio_gain_ = 0.0f;   // of the last sample queued; every change is a ramp
    std::vector<int16_t> audio_tail_; // the last chunk queued
    std::array<int16_t, 2> audio_last_{}; // and its last sample
    bool audio_fed_ = false;    // the queue should not run dry
    uint64_t underruns_ = 0;    // times it did
    SDL_AudioStream* mic_stream_ = nullptr; // PC microphone, open while a DS game runs (not paused) and it is enabled
    bool mic_failed_ = false;          // opening it failed: not retried until the setting is toggled
    SDL_Camera* webcam_ = nullptr;     // opt-in PC webcam for DSi Camera
    bool webcam_failed_ = false;
    std::vector<uint32_t> webcam_frame_;
    bool imgui_ready_ = false;
    bool settings_writable_ = true; // false after a failed load, so the unread file is not overwritten
    uint32_t texture_width_ = 240u;
    uint32_t texture_height_ = 160u;
    bool have_frame_ = false;
    bool new_shape_ = false;              // the texture needs another size first
    std::vector<uint32_t> picture_;       // what the texture holds
    std::vector<unsigned char> interface_; // everything ImGui drew last, to compare with
    std::vector<unsigned char> interface_now_;
    Clock::time_point presented_{};       // when the window last went to the screen; reset: draw it again
    // OpenGL 3.2 or ARB_sync; null where the driver has neither. A fence passes when the card has drawn all before it.
    void*(APIENTRY* glFenceSync_)(GLenum, GLbitfield) = nullptr;
    GLenum(APIENTRY* glClientWaitSync_)(void*, GLbitfield, uint64_t) = nullptr;
    void(APIENTRY* glDeleteSync_)(void*) = nullptr;
    std::array<void*, 2> fences_{};       // of the last pictures: this many may be on their way
    size_t fence_ = 0u;                   // the oldest
    bool owed_ = false;                   // a new picture is not in the texture yet
    uint64_t pictures_not_ready_ = 0;     // times the graphics card had no time for one
    Clock::time_point shown_{};           // when the window was last up to date, while playing at normal speed
    bool Overloaded() const { return busy_ > 0.75; } // a late frame is more than a hiccup of the driver or Windows
    bool behind_ = false;                 // overloaded, and the last frame at normal speed ended too late
    bool unseen_ = false;                 // this frame's picture is left out to catch up
    uint64_t pictures_ = 0;               // that went to the screen while playing at normal speed
    uint64_t pictures_left_out_ = 0;
    int menu_height_ = 19; // and the status bar's; the real one follows from the font
    bool menu_visible_ = true;
    ImFont* title_font_ = nullptr;
    ImFont* mono_font_ = nullptr;
    bool fullscreen_ = false;
    SDL_Rect windowed_{};         // the window before it went fullscreen
    bool resize_pending_ = false; // the picture changed shape in fullscreen
    float ui_scale_ = 1.0f;
    bool light_ = false; // the theme in use
    Clock::time_point look_time_{};

    bool quit_ = false;
    bool quit_warned_ = false;  // said that a save cannot be written: the next try to leave succeeds
    bool rewind_noted_ = false; // told once per game that a state brought back an older in-game save
    bool save_trouble_ = false; // KeepSaves had to rescue something
    bool sd_warned_ = false;    // said that the SD image cannot be written: the next try to close drops its changes
    bool ask_quit_ = false;
    bool resume_after_ask_ = false;
    bool paused_ = false;
    bool was_playing_ = false;
    bool step_ = false;
    bool fast_forward_toggle_ = false;
    bool fast_forward_hold_ = false;
    bool rewind_hold_ = false;
    RewindBuffer rewind_;
    uint32_t rewind_frame_tick_ = 0u;
    bool show_cheats_ = false;
    std::vector<core::CheatEntry> cheats_;
    std::optional<uint64_t> cheat_title_;
    std::array<char, 128> cheat_name_{};
    std::array<char, 4096> cheat_code_{};
    uint64_t executed_frames_ = 0;

    uint32_t held_mask_ = 0u;
    uint16_t piano_keys_ = 0u;
    double paddle_motion_ = 0;
    double slide_dx_ = 0;
    double slide_dy_ = 0;
    uint32_t previous_mask_ = 0u;
    bool mouse_down_ = false;
    int mouse_x_ = 0;
    int mouse_y_ = -1; // not seen yet
    Clock::time_point mouse_time_ = Clock::now();
    bool previous_touch_ = false;
    uint32_t previous_touch_x_ = 0u;
    uint32_t previous_touch_y_ = 0u;

    bool show_settings_ = false;
    Page settings_page_ = Page::General;
    bool show_debug_ = false;
    UsageMonitor monitor_;
    std::string power_;
    bool show_memory_ = false;
    std::array<size_t, 2> memory_region_{};    // in MemoryRegions: GBA, DS
    std::array<char, 16> memory_address_{};    // as typed
    bool memory_bad_address_ = false;
    std::optional<uint32_t> memory_marked_;    // the row with this address
    std::optional<uint32_t> memory_scroll_;    // to this row, once
    int capture_button_ = -1;
    int capture_pad_button_ = -1;
    int capture_hotkey_ = -1;
    bool dialog_focus_ = false; // as the last frame was drawn: a dialog is in front
    bool debug_focus_ = false;  // or the CPU / IO panel, which takes only Esc from the game
    bool popup_open_ = false;   // or a menu or question
    bool capture_for_game_ = false; // the captured key goes to the running game's own controls
    std::string game_key_;          // the running game in settings_.games; empty with no game (or the DS menu)

    bool show_slots_ = false;
    bool slots_stale_ = true; // read the slot files again before drawing them
    std::array<SlotView, kSaveSlots> slots_{};
    bool slot_popup_ = false;
    SlotAction slot_action_ = SlotAction::Overwrite;
    int slot_number_ = 1;
    std::filesystem::path slot_path_; // the file the open dialog is about
    std::array<char, kMaxSlotName + 1u> slot_name_{};
    std::vector<SDL_Gamepad*> pads_; // every one connected
    SDL_Gamepad* pad_ = nullptr;     // the one that plays: the first, until a button is pressed on another
    bool pad_used_ = false;                 // the last thing the player touched was a gamepad, not the keyboard
    bool pad_paused_ = false;               // paused because the one in use went away
    std::array<SDL_GamepadButton, Settings::kButtonCount> pad_bindings_{};
    uint32_t pad_mask_ = 0u;            // gamepad buttons, as game buttons
    uint32_t stick_mask_ = 0u;          // the left stick as the D-pad
    bool trigger_fast_forward_ = false; // right trigger held
    bool auto_paused_ = false;          // paused because the window lost focus
    std::array<std::array<char, 1024>, 10> path_edit_{};
    bool show_vault_ = false;
    bool vault_stale_ = true;
    std::filesystem::path vault_rom_;
    std::filesystem::path vault_save_;
    int64_t vault_save_time_ = 0;
    std::optional<size_t> vault_gb_ram_;
    bool vault_gb_rtc_ = false;
    std::optional<ingba::BackupType> vault_chip_; // of a GBA game whose ROM could be read
    std::string vault_now_;                       // the current save in words
    uint64_t vault_now_size_ = 0;
    std::vector<VaultRow> vault_rows_;
    bool vault_popup_ = false;
    std::vector<uint8_t> vault_bytes_; // of the backup the open question is about
    std::string vault_question_;
    bool show_properties_ = false;
    std::string properties_name_;
    std::string properties_error_;
    std::string properties_warning_;
    std::vector<InfoRow> properties_;
    bool show_report_ = false;
    bool report_names_game_ = false;
    std::string report_; // as shown, copied and saved
    std::filesystem::path report_path_; // where it was saved; empty: not yet
    std::array<BiosView, 10> bios_{};
    bool bios_stale_ = true;
    std::string ds_menu_missing_;
    std::string dsi_missing_;
    bool bios_calls_warned_ = false;
    int save_chip_choice_ = 4;
    bool confirm_save_chip_ = false;
    bool about_popup_ = false;
    std::filesystem::path confirm_save_path_; // the file the open "Replace save?" dialog is about
    std::array<uint8_t, 3> hidden_layers_{}; // GBA, DS engine A, DS engine B

    std::string status_;
    Clock::time_point status_time_{};
    std::string error_;
    bool error_popup_ = false;
    ErrorAction error_action_ = ErrorAction::None;
    std::filesystem::path error_rom_; // whose save backups the button opens
    std::vector<std::string> notices_;
    Clock::time_point fps_time_ = Clock::now();
    uint64_t fps_frames_ = 0;
    double fps_ = 0.0;
    // Of frames at normal speed: this second's so far, and what the overlay shows of the last one (0: there were none).
    double frame_sum_ = 0.0;
    double frame_longest_ = 0.0;
    uint64_t frame_count_ = 0;
    double shown_average_ms_ = 0.0;
    double shown_longest_ms_ = 0.0;
    std::string save_status_;
    FrameStats frame_stats_;               // of the running game at normal speed
    std::atomic<bool> ahead_ = false;      // a game runs at normal speed: our thread has priority over other programs
    FrameParts parts_;                     // of this frame, as far as Render and the event loop fill it in
    uint64_t frame_stats_skip_ = 0;        // frames to leave out: a start is never even
    Clock::time_point last_frame_{};       // when the last such frame ended
    std::chrono::duration<double> frame_time_ = kFrameTarget; // the last frame's length on the console
    Clock::time_point next_frame_{};
    double audio_level_ = 0.0; // the queue's length in seconds, smoothed
    double frame_ratio_ = 1.0;     // how long frames take, 1 = as on the console, smoothed over about 20
    double mild_audio_ratio_ = 1.0; // bounded, slowly varying correction for brief modest overload
    unsigned mild_slow_frames_ = 0;
    double previous_work_ = 0.0; // consecutive over-budget frames can drain the queue before busy_ catches up
    double slow_work_ = 0.0;
    double busy_ = 0.0;            // the part of its time a frame needs, smoothed the same way
    uint64_t slowed_chunks_ = 0;   // frames whose sound was stretched
    double played_ = 0.0;      // seconds not in settings_.playtime yet

    std::mutex game_mutex_; // see Away
    std::unique_lock<std::mutex> game_lock_{game_mutex_};
    bool in_away_ = false;
    std::atomic<bool> in_size_move_ = false;
    bool size_move_locked_ = false;
    int size_move_w_ = 0;
    int size_move_h_ = 0;
    std::atomic<Clock::rep> away_since_ = 0; // 0: not away
    std::atomic<Clock::rep> frame_begin_ = 0;
    Alarm cover_alarm_;     // goes off when a frame takes kFrameLate
    std::atomic<bool> cover_quit_ = false;
    std::thread cover_thread_;
    bool ticked_ = false;   // the console's frame that began at next_frame_ has run
    uint64_t covered_ = 0;  // frames that ran while the window was stuck

    std::mutex pads_mutex_;
    std::condition_variable pads_wake_;
    bool pads_asked_ = false;
    bool pads_quit_ = false;
    std::thread pads_thread_;
};

} // namespace emugbds::frontend
