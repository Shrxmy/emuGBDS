#include "AppWindow.h"
#include "emugbds/input/GbaKeys.h"

#include <string_view>

namespace emugbds::frontend {
namespace {

constexpr std::array<std::pair<std::string_view, Uint16>, 3> kModifiers = {{
    {"Ctrl+", static_cast<Uint16>(KMOD_CTRL)}, {"Alt+", static_cast<Uint16>(KMOD_ALT)}, {"Shift+", static_cast<Uint16>(KMOD_SHIFT)}}};

bool IsModifier(SDL_Scancode key) { return key >= SDL_SCANCODE_LCTRL && key <= SDL_SCANCODE_RGUI; }

} // namespace

void App::HandleEvent(const SDL_Event& event) {
    if (event.type != SDL_KEYDOWN || !Capturing()) { // a key being bound must not press a button as well
        ImGui_ImplSDL2_ProcessEvent(&event);
    }
    if (event.type != SDL_JOYAXISMOTION && event.type != SDL_CONTROLLERAXISMOTION) {
        awake_until_ = Clock::now() + kAwakeTime;
    }
    const ImGuiIO& io = ImGui::GetIO();
    switch (event.type) {
    case SDL_QUIT:
        quit_ = true;
        break;
    case SDL_DROPFILE:
        OpenRom(std::filesystem::u8path(event.drop.file));
        SDL_free(event.drop.file);
        break;
    case SDL_WINDOWEVENT:
        presented_ = {}; // uncovered, resized, moved to another screen...
        if (event.window.windowID != SDL_GetWindowID(window_)) {
            break;
        }
        if (event.window.event == SDL_WINDOWEVENT_CLOSE) {
            quit_ = true;
        } else if (event.window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
            held_mask_ = 0u; // keys released while unfocused never send KEYUP
            pad_mask_ = 0u;
            stick_mask_ = 0u;
            mouse_down_ = false;
            fast_forward_hold_ = false;
            trigger_fast_forward_ = false;
            if (settings_.pause_on_focus_loss && session_ && !paused_) {
                paused_ = true;
                auto_paused_ = true;
            }
        } else if (event.window.event == SDL_WINDOWEVENT_FOCUS_GAINED) {
            recents_stale_ = true; // a game may have come back, or gone
            if (auto_paused_) {
                paused_ = false;
                auto_paused_ = false;
            }
        }
        break;
    case SDL_CONTROLLERDEVICEADDED:
        if (!pad_) {
            OpenNextPad(true);
        }
        break;
    case SDL_AUDIODEVICEREMOVED:
        // The open devices are closed here and opened again, on whatever is the default now, by the next frame.
        if (event.adevice.which == audio_device_ && event.adevice.iscapture == 0) {
            std::cerr << "[audio] the output device went away\n";
            CloseAudio();
        } else if (event.adevice.which == mic_device_ && event.adevice.iscapture != 0) {
            SDL_CloseAudioDevice(mic_device_);
            mic_device_ = 0;
        }
        break;
    case SDL_AUDIODEVICEADDED:
        (event.adevice.iscapture != 0 ? mic_failed_ : audio_failed_) = false; // worth another try
        break;
    case SDL_CONTROLLERDEVICEREMOVED:
        if (pad_ && event.cdevice.which == SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(pad_))) {
            SDL_GameControllerClose(pad_);
            pad_ = nullptr;
            pad_mask_ = 0u;
            stick_mask_ = 0u;
            trigger_fast_forward_ = false;
            ShowStatus("Gamepad disconnected");
            OpenNextPad(true); // another one may be plugged in
        }
        break;
    case SDL_CONTROLLERBUTTONDOWN:
        if (capture_pad_button_ >= 0) {
            const char* name = SDL_GameControllerGetStringForButton(static_cast<SDL_GameControllerButton>(event.cbutton.button));
            if (name != nullptr) {
                (capture_for_game_ ? Pad() : settings_.pad)[static_cast<size_t>(capture_pad_button_)] = name;
                RebuildBindings();
                SaveSettings();
            }
            capture_pad_button_ = -1;
            break;
        }
        for (size_t i = 0; i < Settings::kButtonCount; ++i) {
            if (pad_bindings_[i] != SDL_CONTROLLER_BUTTON_INVALID && pad_bindings_[i] == event.cbutton.button) {
                pad_mask_ |= 1u << i;
            }
        }
        break;
    case SDL_CONTROLLERBUTTONUP:
        for (size_t i = 0; i < Settings::kButtonCount; ++i) {
            if (pad_bindings_[i] == event.cbutton.button) {
                pad_mask_ &= ~(1u << i);
            }
        }
        break;
    case SDL_CONTROLLERAXISMOTION:
        UpdateStick();
        break;
    case SDL_KEYDOWN:
        if (capture_pad_button_ >= 0) {
            if (event.key.keysym.scancode == SDL_SCANCODE_ESCAPE) {
                capture_pad_button_ = -1;
            }
            break;
        }
        if (capture_hotkey_ >= 0) {
            const SDL_Scancode pressed = event.key.keysym.scancode;
            if (IsModifier(pressed)) {
                break; // goes with the key still to come
            }
            const size_t index = static_cast<size_t>(std::exchange(capture_hotkey_, -1));
            if (pressed == SDL_SCANCODE_DELETE || pressed == SDL_SCANCODE_BACKSPACE) {
                SetHotkey(index, "");
            } else if (pressed != SDL_SCANCODE_ESCAPE && *SDL_GetScancodeName(pressed) != '\0') {
                Chord chord{pressed, 0};
                for (const auto& [prefix, modifier] : kModifiers) {
                    chord.modifiers = static_cast<Uint16>(chord.modifiers | ((event.key.keysym.mod & modifier) != 0 ? modifier : 0));
                }
                SetHotkey(index, ChordName(chord));
            }
            break;
        }
        if (capture_button_ >= 0) {
            if (event.key.keysym.scancode != SDL_SCANCODE_ESCAPE) {
                (capture_for_game_ ? Keys() : settings_.keys)[static_cast<size_t>(capture_button_)] = SDL_GetScancodeName(event.key.keysym.scancode);
                RebuildBindings();
                SaveSettings();
            }
            capture_button_ = -1;
            break;
        }
        if (event.key.repeat != 0 || io.WantCaptureKeyboard) {
            break;
        }
        HandleHotkey(event.key);
        if (DialogHasKeys()) {
            break;
        }
        for (size_t i = 0; i < Settings::kButtonCount; ++i) {
            if (bindings_[i] != SDL_SCANCODE_UNKNOWN && bindings_[i] == event.key.keysym.scancode) {
                held_mask_ |= 1u << i;
            }
        }
        break;
    case SDL_KEYUP:
        if (event.key.keysym.scancode == hotkeys_[static_cast<size_t>(Hotkey::FastForward)].key) {
            fast_forward_hold_ = false;
        }
        for (size_t i = 0; i < Settings::kButtonCount; ++i) {
            if (bindings_[i] == event.key.keysym.scancode) {
                held_mask_ &= ~(1u << i);
            }
        }
        break;
    case SDL_MOUSEBUTTONDOWN:
        if (event.button.windowID == SDL_GetWindowID(window_) &&
            event.button.button == SDL_BUTTON_LEFT && !io.WantCaptureMouse) {
            mouse_down_ = true;
            mouse_x_ = event.button.x;
            mouse_y_ = event.button.y;
        }
        break;
    case SDL_MOUSEBUTTONUP:
        if (event.button.button == SDL_BUTTON_LEFT) {
            mouse_down_ = false;
        }
        break;
    case SDL_MOUSEMOTION:
        if (event.motion.windowID == SDL_GetWindowID(window_)) {
            mouse_x_ = event.motion.x;
            mouse_y_ = event.motion.y;
            mouse_time_ = Clock::now();
        }
        break;
    default:
        break;
    }
}


App::Chord App::ParseChord(const std::string& name) {
    Chord chord;
    std::string_view rest = name;
    for (const auto& [prefix, modifier] : kModifiers) {
        if (rest.substr(0, prefix.size()) == prefix) {
            chord.modifiers = static_cast<Uint16>(chord.modifiers | modifier);
            rest.remove_prefix(prefix.size());
        }
    }
    chord.key = SDL_GetScancodeFromName(std::string(rest).c_str());
    return chord;
}


std::string App::ChordName(const Chord& chord) {
    std::string name;
    for (const auto& [prefix, modifier] : kModifiers) {
        if ((chord.modifiers & modifier) != 0) {
            name += prefix;
        }
    }
    return name + SDL_GetScancodeName(chord.key);
}


// One key, one job: whatever had it before goes without.
void App::SetHotkey(size_t index, const std::string& name) {
    for (size_t i = 0; i < kHotkeyCount; ++i) {
        if (i != index && !name.empty() && settings_.hotkeys[i] == name) {
            settings_.hotkeys[i].clear();
            ShowStatus(std::string(kHotkeys[i].label) + " no longer has a key");
        }
    }
    settings_.hotkeys[index] = name;
    RebuildBindings();
    SaveSettings();
}


void App::SetPaused(bool paused) {
    paused_ = session_ && paused;
    auto_paused_ = false;
}


void App::SwapScreens() {
    settings_.ds_swap = !settings_.ds_swap;
    SaveSettings();
}


void App::HandleHotkey(const SDL_KeyboardEvent& key) {
    if (key.keysym.scancode == SDL_SCANCODE_ESCAPE) {
        if (DialogHasKeys()) {
            return; // it closes that, see BeginDialog and the questions
        }
        if (fullscreen_) {
            ToggleFullscreen(); // the first Esc only leaves fullscreen
        } else if (session_) {
            ask_quit_ = true;
        } else {
            quit_ = true;
        }
        return;
    }
    if (popup_open_) {
        return; // a question is waiting for its answer
    }
    const auto matches = [&key](const Chord& chord) {
        const auto held = [&key](int modifier) { return (key.keysym.mod & modifier) != 0; };
        const auto wanted = [&chord](int modifier) { return (chord.modifiers & modifier) != 0; };
        // Shift may be a game button that is held right now, so it only counts where it is asked for.
        return chord.key != SDL_SCANCODE_UNKNOWN && chord.key == key.keysym.scancode && held(KMOD_CTRL) == wanted(KMOD_CTRL) &&
            held(KMOD_ALT) == wanted(KMOD_ALT) && (held(KMOD_SHIFT) || !wanted(KMOD_SHIFT));
    };
    size_t found = kHotkeyCount;
    for (size_t i = 0; i < kHotkeyCount; ++i) {
        // Of P and Shift+P, Shift+P is meant when Shift is held.
        if (matches(hotkeys_[i]) && (found == kHotkeyCount || hotkeys_[i].modifiers != 0)) {
            found = i;
        }
    }
    switch (static_cast<Hotkey>(found)) {
    case Hotkey::OpenRom: BrowseForRom(); break;
    case Hotkey::Settings: OpenSettings(settings_page_); break;
    case Hotkey::Restart: ResetGame(); break;
    case Hotkey::Pause: SetPaused(!paused_); break;
    case Hotkey::Step: step_ = paused_; break;
    case Hotkey::FastForward:
        if (dialog_focus_) {
            break; // Tab moves through the dialog
        }
        if (settings_.fast_forward_toggles) {
            fast_forward_toggle_ = !fast_forward_toggle_;
        } else {
            fast_forward_hold_ = true;
        }
        break;
    case Hotkey::Mute:
        Muted() = !Muted();
        SaveSettings();
        ShowStatus(Muted() ? "Sound muted" : "Sound on");
        break;
    case Hotkey::SaveState: SaveGameState(1); break;
    case Hotkey::LoadState: LoadGameState(1); break;
    case Hotkey::States: show_slots_ = session_ && !show_slots_; break;
    case Hotkey::SwapScreens:
        if (ShowingDs()) {
            SwapScreens();
        }
        break;
    case Hotkey::Fullscreen: ToggleFullscreen(); break;
    case Hotkey::ShowFps:
        settings_.show_fps = !settings_.show_fps;
        SaveSettings();
        break;
    case Hotkey::Screenshot: SaveScreenshot(); break;
    case Hotkey::Debug: show_debug_ = !show_debug_; break;
    case Hotkey::Count: break;
    }
}


void App::OpenNextPad(bool announce) {
    for (int i = 0; i < SDL_NumJoysticks() && !pad_; ++i) {
        if (SDL_IsGameController(i)) {
            pad_ = SDL_GameControllerOpen(i);
        }
    }
    if (pad_ && announce) {
        const char* name = SDL_GameControllerName(pad_);
        ShowStatus(std::string("Gamepad: ") + (name != nullptr ? name : "connected"));
    }
}


// The left stick acts as the D-pad past half deflection; the right trigger holds fast-forward.
void App::UpdateStick() {
    constexpr int kThreshold = 16384;
    stick_mask_ = 0u;
    trigger_fast_forward_ = false;
    if (!pad_) {
        return;
    }
    const int x = SDL_GameControllerGetAxis(pad_, SDL_CONTROLLER_AXIS_LEFTX);
    const int y = SDL_GameControllerGetAxis(pad_, SDL_CONTROLLER_AXIS_LEFTY);
    using input::GbaKey;
    using input::GbaKeyMask;
    stick_mask_ |= x > kThreshold ? GbaKeyMask(GbaKey::Right) : x < -kThreshold ? GbaKeyMask(GbaKey::Left) : 0u;
    stick_mask_ |= y > kThreshold ? GbaKeyMask(GbaKey::Down) : y < -kThreshold ? GbaKeyMask(GbaKey::Up) : 0u;
    trigger_fast_forward_ = SDL_GameControllerGetAxis(pad_, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > kThreshold;
}


void App::UpdateMicrophone() {
    const bool wanted = settings_.use_microphone && !mic_failed_ && session_ && ShowingDs() && !paused_;
    if (wanted && mic_device_ == 0) {
        SDL_AudioSpec want{};
        want.freq = 16000;
        want.format = AUDIO_S16SYS;
        want.channels = 1;
        want.samples = 512;
        mic_device_ = SDL_OpenAudioDevice(nullptr, 1, &want, nullptr, 0); // SDL converts from the device format
        if (mic_device_ == 0) {
            mic_failed_ = true;
            ShowError(std::string("No microphone: ") + SDL_GetError());
            return;
        }
        SDL_PauseAudioDevice(mic_device_, 0);
    } else if (!wanted && mic_device_ != 0) {
        SDL_CloseAudioDevice(mic_device_);
        mic_device_ = 0;
    }
}


void App::SendInput() {
    runtime::InputSnapshot input{};
    if (mic_device_ != 0) {
        // Only the newest quarter second: anything older is a backlog nobody will hear.
        constexpr Uint32 kKeepBytes = 16000u / 4u * 2u;
        Uint32 bytes = SDL_GetQueuedAudioSize(mic_device_) & ~1u;
        std::vector<int16_t> discard;
        if (bytes > kKeepBytes) {
            discard.resize((bytes - kKeepBytes) / 2u);
            SDL_DequeueAudio(mic_device_, discard.data(), bytes - kKeepBytes);
            bytes = kKeepBytes;
        }
        if (bytes != 0u) {
            input.microphone.resize(bytes / 2u);
            input.microphone.resize(SDL_DequeueAudio(mic_device_, input.microphone.data(), bytes) / 2u);
        }
    }
    const uint32_t held = held_mask_ | pad_mask_ | stick_mask_;
    input.gba_press_mask = held & ~previous_mask_;
    input.gba_release_mask = previous_mask_ & ~held;
    previous_mask_ = held;
    std::array<SDL_Rect, 2> src{};
    std::array<SDL_Rect, 2> dst{};
    if (mouse_down_ && ShowingDs() && Screens(src, dst) == 2) {
        const SDL_Rect& bottom = dst[1];
        if (bottom.w > 0 && bottom.h > 0 && mouse_x_ >= bottom.x && mouse_x_ < bottom.x + bottom.w &&
            mouse_y_ >= bottom.y && mouse_y_ < bottom.y + bottom.h) {
            input.touch_down = true;
            input.touch_x = static_cast<uint32_t>((mouse_x_ - bottom.x) * kDsWidth / bottom.w);
            input.touch_y = static_cast<uint32_t>((mouse_y_ - bottom.y) * kDsScreenHeight / bottom.h);
        }
    }
    const bool touch_changed = input.touch_down != previous_touch_ ||
        (input.touch_down && (input.touch_x != previous_touch_x_ || input.touch_y != previous_touch_y_));
    previous_touch_ = input.touch_down;
    previous_touch_x_ = input.touch_x;
    previous_touch_y_ = input.touch_y;
    if (input.gba_press_mask != 0u || input.gba_release_mask != 0u || touch_changed || !input.microphone.empty()) {
        std::string error;
        if (!session_->kernel().InjectInput(input, error)) {
            ShowError("Input failed: " + error);
        }
    }
}

} // namespace emugbds::frontend
