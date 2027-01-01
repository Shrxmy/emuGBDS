#include "AppWindow.h"
#include "emugbds/input/GbaKeys.h"

#include <cmath>
#include <string_view>

namespace emugbds::frontend {
namespace {

constexpr std::array<std::pair<std::string_view, SDL_Keymod>, 3> kModifiers = {{
    {"Ctrl+", SDL_KMOD_CTRL}, {"Alt+", SDL_KMOD_ALT}, {"Shift+", SDL_KMOD_SHIFT}}};

// 0 for no gamepad, which no valid SDL3 joystick ID has.
SDL_JoystickID PadId(SDL_Gamepad* pad) { return pad ? SDL_GetGamepadID(pad) : 0; }

bool IsModifier(SDL_Scancode key) { return key >= SDL_SCANCODE_LCTRL && key <= SDL_SCANCODE_RGUI; }

} // namespace

void App::HandleEvent(const SDL_Event& event) {
    if (event.type != SDL_EVENT_KEY_DOWN || !Capturing()) { // a key being bound must not press a button as well
        ImGui_ImplSDL3_ProcessEvent(&event);
    }
    if (event.type != SDL_EVENT_JOYSTICK_AXIS_MOTION && event.type != SDL_EVENT_GAMEPAD_AXIS_MOTION) {
        awake_until_ = Clock::now() + kAwakeTime;
    }
    const ImGuiIO& io = ImGui::GetIO();
    if (event.type >= SDL_EVENT_WINDOW_FIRST && event.type <= SDL_EVENT_WINDOW_LAST) {
        presented_ = {}; // uncovered, resized, moved to another screen...
        const bool is_main = event.window.windowID == SDL_GetWindowID(window_);
        const auto app_focused = [&]() {
            SDL_Window* focused = SDL_GetKeyboardFocus();
            if (focused == nullptr) return false;
            if (focused == window_) return true;
            for (const ImGuiViewport* vp : ImGui::GetPlatformIO().Viewports) {
                if (vp != nullptr && vp->PlatformHandle != nullptr &&
                    SDL_GetWindowFromID(static_cast<SDL_WindowID>(reinterpret_cast<uintptr_t>(vp->PlatformHandle))) == focused) {
                    return true;
                }
            }
            return false;
        };
        if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST) {
            piano_keys_ = 0u;
            paddle_motion_ = slide_dx_ = slide_dy_ = 0;
            held_mask_ = 0u; // keys released while unfocused never send KEYUP
            pad_mask_ = 0u;
            stick_mask_ = 0u;
            mouse_down_ = false;
            fast_forward_hold_ = false;
            rewind_hold_ = false;
            trigger_fast_forward_ = false;
            if (settings_.pause_on_focus_loss && session_ && !paused_ && !app_focused()) {
                paused_ = true;
                auto_paused_ = true;
            }
            return;
        }
        if (event.type == SDL_EVENT_WINDOW_FOCUS_GAINED) {
            if (is_main) {
                recents_stale_ = true; // a game may have come back, or gone
                bios_stale_ = true;
            }
            if (auto_paused_ && app_focused()) {
                paused_ = false;
                auto_paused_ = false;
            }
            return;
        }
        if (!is_main) {
            return;
        }
        if (event.type == SDL_EVENT_WINDOW_MOUSE_LEAVE) {
            mouse_y_ = -1;
        } else if (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
            quit_ = true;
        }
        return;
    }
    switch (event.type) {
    case SDL_EVENT_QUIT:
        quit_ = true;
        break;
    case SDL_EVENT_DROP_FILE:
        if (event.drop.data != nullptr) {
            OpenRom(std::filesystem::u8path(event.drop.data));
        }
        break;
    case SDL_EVENT_GAMEPAD_ADDED:
        OpenPads();
        break;
    case SDL_EVENT_AUDIO_DEVICE_REMOVED:
        // The open devices are closed here and opened again, on whatever is the default now, by the next frame.
        if (audio_stream_ != nullptr && event.adevice.which == SDL_GetAudioStreamDevice(audio_stream_) && !event.adevice.recording) {
            std::cerr << "[audio] the output device went away\n";
            CloseAudio();
        } else if (mic_stream_ != nullptr && event.adevice.which == SDL_GetAudioStreamDevice(mic_stream_) && event.adevice.recording) {
            SDL_DestroyAudioStream(mic_stream_);
            mic_stream_ = nullptr;
        }
        break;
    case SDL_EVENT_AUDIO_DEVICE_ADDED:
        (event.adevice.recording ? mic_failed_ : audio_failed_) = false; // worth another try
        break;
    case SDL_EVENT_GAMEPAD_REMOVED:
        ClosePad(event.gdevice.which);
        break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        if (const auto pressed = std::find_if(pads_.begin(), pads_.end(), [&](SDL_Gamepad* pad) { return PadId(pad) == event.gbutton.which; });
            pressed == pads_.end()) {
            break; // A queued button press can outlive the controller.
        } else if (*pressed != pad_) {
            UsePad(*pressed); // whoever picks one up wants to play with it
        }
        pad_used_ = true;
        if (pad_paused_) {
            ResumeWithPad();
            break; // the button was for that, not for the game
        }
        if (capture_pad_button_ >= 0) {
            const char* name = SDL_GetGamepadStringForButton(static_cast<SDL_GamepadButton>(event.gbutton.button));
            if (name != nullptr) {
                (capture_for_game_ ? Pad() : settings_.pad)[static_cast<size_t>(capture_pad_button_)] = name;
                RebuildBindings();
                SaveSettings();
            }
            capture_pad_button_ = -1;
            break;
        }
        for (size_t i = 0; i < Settings::kButtonCount; ++i) {
            if (pad_bindings_[i] != SDL_GAMEPAD_BUTTON_INVALID && pad_bindings_[i] == event.gbutton.button) {
                pad_mask_ |= 1u << i;
            }
        }
        break;
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
        if (event.gbutton.which != PadId(pad_)) {
            break;
        }
        for (size_t i = 0; i < Settings::kButtonCount; ++i) {
            if (pad_bindings_[i] == event.gbutton.button) {
                pad_mask_ &= ~(1u << i);
            }
        }
        break;
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
        UpdateStick();
        break;
    case SDL_EVENT_KEY_DOWN:
        if (capture_pad_button_ >= 0) {
            if (event.key.scancode == SDL_SCANCODE_ESCAPE) {
                capture_pad_button_ = -1;
            }
            break;
        }
        if (capture_hotkey_ >= 0) {
            const SDL_Scancode pressed = event.key.scancode;
            if (IsModifier(pressed)) {
                break; // goes with the key still to come
            }
            const size_t index = static_cast<size_t>(std::exchange(capture_hotkey_, -1));
            if (pressed == SDL_SCANCODE_DELETE) {
                SetHotkey(index, "");
            } else if (pressed != SDL_SCANCODE_ESCAPE && *SDL_GetScancodeName(pressed) != '\0') {
                Chord chord{pressed, SDL_KMOD_NONE};
                for (const auto& [prefix, modifier] : kModifiers) {
                    chord.modifiers = static_cast<SDL_Keymod>(chord.modifiers | ((event.key.mod & modifier) != 0 ? modifier : SDL_KMOD_NONE));
                }
                SetHotkey(index, ChordName(chord));
            }
            break;
        }
        if (capture_button_ >= 0) {
            if (event.key.scancode != SDL_SCANCODE_ESCAPE) {
                (capture_for_game_ ? Keys() : settings_.keys)[static_cast<size_t>(capture_button_)] = SDL_GetScancodeName(event.key.scancode);
                RebuildBindings();
                SaveSettings();
            }
            capture_button_ = -1;
            break;
        }
        if (event.key.repeat || io.WantCaptureKeyboard) {
            break;
        }
        HandleHotkey(event.key);
        if (DialogHasKeys() || PianoKey(event.key.scancode, true)) {
            break;
        }
        for (size_t i = 0; i < Settings::kButtonCount; ++i) {
            if (bindings_[i] != SDL_SCANCODE_UNKNOWN && bindings_[i] == event.key.scancode) {
                held_mask_ |= 1u << i;
                pad_used_ = false;
            }
        }
        break;
    case SDL_EVENT_KEY_UP:
        if (event.key.scancode == hotkeys_[static_cast<size_t>(Hotkey::FastForward)].key) {
            fast_forward_hold_ = false;
        }
        if (event.key.scancode == hotkeys_[static_cast<size_t>(Hotkey::Rewind)].key) {
            rewind_hold_ = false;
        }
        PianoKey(event.key.scancode, false);
        for (size_t i = 0; i < Settings::kButtonCount; ++i) {
            if (bindings_[i] == event.key.scancode) {
                held_mask_ &= ~(1u << i);
            }
        }
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (event.button.windowID == SDL_GetWindowID(window_) &&
            event.button.button == SDL_BUTTON_LEFT && !io.WantCaptureMouse) {
            mouse_down_ = true;
            mouse_x_ = static_cast<int>(event.button.x);
            mouse_y_ = static_cast<int>(event.button.y);
        }
        break;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (event.button.button == SDL_BUTTON_LEFT) {
            mouse_down_ = false;
        }
        break;
    case SDL_EVENT_MOUSE_MOTION:
        if (event.motion.windowID == SDL_GetWindowID(window_)) {
            mouse_x_ = static_cast<int>(event.motion.x);
            mouse_y_ = static_cast<int>(event.motion.y);
            mouse_time_ = Clock::now();
            if (!io.WantCaptureMouse && ShowingDs()) {
                const auto accessory = session_->ds().core().memory().slot2_accessory();
                if (accessory == core::Slot2Accessory::Paddle && mouse_down_ && SDL_GetMouseFocus() == window_) {
                    int width = 0, height = 0;
                    SDL_GetWindowSize(window_, &width, &height);
                    if (mouse_x_ >= 0 && mouse_x_ < width && mouse_y_ >= 0 && mouse_y_ < height) {
                        paddle_motion_ += event.motion.xrel * 8.0;
                    }
                } else if (accessory == core::Slot2Accessory::Slide) {
                    slide_dx_ += event.motion.xrel;
                    slide_dy_ += event.motion.yrel;
                }
            }
        }
        break;
    case SDL_EVENT_MOUSE_WHEEL:
        if (event.wheel.windowID == SDL_GetWindowID(window_) && !io.WantCaptureMouse && ShowingDs() &&
            session_->ds().core().memory().slot2_accessory() == core::Slot2Accessory::Paddle) {
            const double direction = event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1.0 : 1.0;
            paddle_motion_ += direction * event.wheel.y * 96.0;
        }
        break;
    default:
        break;
    }
}


bool App::PianoKey(SDL_Scancode key, bool down) {
    // One octave from C to C, laid out like the keys of a piano.
    constexpr std::array<SDL_Scancode, 13> kKeys = {SDL_SCANCODE_A, SDL_SCANCODE_W, SDL_SCANCODE_S, SDL_SCANCODE_E, SDL_SCANCODE_D,
        SDL_SCANCODE_F, SDL_SCANCODE_T, SDL_SCANCODE_G, SDL_SCANCODE_Y, SDL_SCANCODE_H, SDL_SCANCODE_U, SDL_SCANCODE_J, SDL_SCANCODE_K};
    const auto at = std::find(kKeys.begin(), kKeys.end(), key);
    if (at == kKeys.end()) {
        return false;
    }
    const uint16_t bit = static_cast<uint16_t>(1u << (at - kKeys.begin()));
    if (!down) {
        piano_keys_ = static_cast<uint16_t>(piano_keys_ & ~bit);
        return false;
    }
    if (!ShowingDs() || session_->ds().core().memory().slot2_accessory() != core::Slot2Accessory::EasyPiano) {
        return false;
    }
    piano_keys_ = static_cast<uint16_t>(piano_keys_ | bit);
    return true;
}


App::Chord App::ParseChord(const std::string& name) {
    Chord chord;
    std::string_view rest = name;
    for (const auto& [prefix, modifier] : kModifiers) {
        if (rest.substr(0, prefix.size()) == prefix) {
            chord.modifiers = static_cast<SDL_Keymod>(chord.modifiers | modifier);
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


void App::SetHotkey(size_t index, const std::string& name) {
    settings_.hotkeys[index] = name;
    RebuildBindings();
    SaveSettings();
}


void App::SetPaused(bool paused) {
    paused_ = session_ && paused;
    auto_paused_ = false;
    pad_paused_ = false;
}


void App::SwapScreens() {
    settings_.ds_swap = !settings_.ds_swap;
    SaveSettings();
}


void App::HandleHotkey(const SDL_KeyboardEvent& key) {
    if (key.scancode == SDL_SCANCODE_ESCAPE) {
        if (DialogHasKeys() || debug_focus_) {
            return; // it closes that, see BeginDialog, DrawDebugWindow and the questions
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
        const auto held = [&key](SDL_Keymod modifier) { return (key.mod & modifier) != 0; };
        const auto wanted = [&chord](SDL_Keymod modifier) { return (chord.modifiers & modifier) != 0; };
        // Shift may be a game button that is held right now, so it only counts where it is asked for.
        return chord.key != SDL_SCANCODE_UNKNOWN && chord.key == key.scancode && held(SDL_KMOD_CTRL) == wanted(SDL_KMOD_CTRL) &&
            held(SDL_KMOD_ALT) == wanted(SDL_KMOD_ALT) && (held(SDL_KMOD_SHIFT) || !wanted(SDL_KMOD_SHIFT));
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
    case Hotkey::Rewind:
        if (dialog_focus_) {
            break;
        }
        if (settings_.rewind_enabled && session_) {
            rewind_hold_ = true;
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


// All of them, or a button on the second one would say nothing. Only pad_ plays.
void App::OpenPads() {
    const size_t before = pads_.size();
    int count = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&count);
    for (int i = 0; ids != nullptr && i < count; ++i) {
        const SDL_JoystickID id = ids[i];
        if (std::any_of(pads_.begin(), pads_.end(), [id](SDL_Gamepad* pad) { return PadId(pad) == id; })) {
            continue;
        }
        if (SDL_Gamepad* pad = SDL_OpenGamepad(id)) {
            pads_.push_back(pad);
        }
    }
    SDL_free(ids);
    if (pads_.size() == before) {
        return;
    }
    if (!pad_) {
        UsePad(pads_.front());
    }
    if (pad_paused_) {
        ResumeWithPad();
    }
}


void App::UsePad(SDL_Gamepad* pad) {
    pad_ = pad;
    pad_mask_ = 0u; // what was held on the other one
    UpdateStick();
    if (pad_) {
        const char* name = SDL_GetGamepadName(pad_);
        ShowStatus(std::string("Gamepad: ") + (name != nullptr ? name : "connected"));
    }
}


void App::ClosePad(SDL_JoystickID which) {
    const auto gone = std::find_if(pads_.begin(), pads_.end(), [which](SDL_Gamepad* pad) { return PadId(pad) == which; });
    if (gone == pads_.end()) {
        return;
    }
    SDL_Gamepad* const pad = *gone;
    pads_.erase(gone);
    if (pad == pad_) {
        // An empty battery must not cost a life. Someone at the keyboard is not disturbed.
        if (session_ && !paused_ && pad_used_) {
            paused_ = true;
            pad_paused_ = true;
        }
        UsePad(pads_.empty() ? nullptr : pads_.front());
        if (!pad_) {
            ShowStatus("Gamepad disconnected");
        }
        if (pad_paused_) {
            status_.clear(); // the status bar says why it is paused, for as long as it is
        }
    }
    SDL_CloseGamepad(pad);
}


void App::ResumeWithPad() {
    pad_paused_ = false;
    // Not behind the player's back, where the window should be paused anyway.
    auto_paused_ = settings_.pause_on_focus_loss && (SDL_GetWindowFlags(window_) & SDL_WINDOW_INPUT_FOCUS) == 0u;
    paused_ = auto_paused_;
}


// The left stick acts as the D-pad past half deflection; the right trigger holds fast-forward.
void App::UpdateStick() {
    constexpr int kThreshold = 16384;
    stick_mask_ = 0u;
    trigger_fast_forward_ = false;
    if (!pad_) {
        return;
    }
    const int x = SDL_GetGamepadAxis(pad_, SDL_GAMEPAD_AXIS_LEFTX);
    const int y = SDL_GetGamepadAxis(pad_, SDL_GAMEPAD_AXIS_LEFTY);
    using input::GbaKey;
    using input::GbaKeyMask;
    stick_mask_ |= x > kThreshold ? GbaKeyMask(GbaKey::Right) : x < -kThreshold ? GbaKeyMask(GbaKey::Left) : 0u;
    stick_mask_ |= y > kThreshold ? GbaKeyMask(GbaKey::Down) : y < -kThreshold ? GbaKeyMask(GbaKey::Up) : 0u;
    trigger_fast_forward_ = SDL_GetGamepadAxis(pad_, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > kThreshold;
    pad_used_ = pad_used_ || stick_mask_ != 0u;
}


// The right stick, or the mouse held down on the picture: the farther from the middle, the more.
void App::ReadMotion(runtime::InputSnapshot& input) {
    if (pad_) {
        constexpr int kDeadZone = 12; // percent
        const int x = SDL_GetGamepadAxis(pad_, SDL_GAMEPAD_AXIS_RIGHTX) * 100 / 32767;
        const int y = SDL_GetGamepadAxis(pad_, SDL_GAMEPAD_AXIS_RIGHTY) * 100 / 32767;
        input.motion_x = std::abs(x) > kDeadZone ? x : 0;
        input.motion_y = std::abs(y) > kDeadZone ? y : 0;
    }
    std::array<SDL_Rect, 2> src{};
    std::array<SDL_Rect, 2> dst{};
    if (mouse_down_ && Screens(src, dst) >= 1 && dst[0].w > 0 && dst[0].h > 0) {
        input.motion_x = std::clamp((2 * (mouse_x_ - dst[0].x) - dst[0].w) * 100 / dst[0].w, -100, 100);
        input.motion_y = std::clamp((2 * (mouse_y_ - dst[0].y) - dst[0].h) * 100 / dst[0].h, -100, 100);
    }
}


void App::UpdateMicrophone() {
    const bool wanted = settings_.use_microphone && !mic_failed_ && session_ && ShowingDs() && !paused_;
    if (wanted && mic_stream_ == nullptr) {
        if (SDL_WasInit(SDL_INIT_AUDIO) == 0u && !SDL_InitSubSystem(SDL_INIT_AUDIO)) {
            mic_failed_ = true;
            ShowError(std::string("No microphone: ") + SDL_GetError());
            return;
        }
        SDL_AudioSpec want{};
        want.freq = 16000;
        want.format = SDL_AUDIO_S16;
        want.channels = 1;
        mic_stream_ = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_RECORDING, &want, nullptr, nullptr);
        if (mic_stream_ == nullptr) {
            mic_failed_ = true;
            ShowError(std::string("No microphone: ") + SDL_GetError());
            return;
        }
        SDL_ResumeAudioStreamDevice(mic_stream_);
    } else if (!wanted && mic_stream_ != nullptr) {
        SDL_DestroyAudioStream(mic_stream_);
        mic_stream_ = nullptr;
    }
}


void App::UpdateWebcam() {
    const bool wanted = settings_.use_webcam && !webcam_failed_ && !options_.hidden &&
        session_ && ShowingDs() && session_->ds().core().memory().model() == inds::ConsoleModel::Dsi && !paused_;
    if (wanted && webcam_ == nullptr) {
        if (SDL_WasInit(SDL_INIT_CAMERA) == 0u && !SDL_InitSubSystem(SDL_INIT_CAMERA)) {
            webcam_failed_ = true;
            return;
        }
        int count = 0;
        SDL_CameraID* ids = SDL_GetCameras(&count);
        if (ids != nullptr && count > 0) {
            SDL_CameraSpec spec{};
            spec.format = SDL_PIXELFORMAT_ABGR8888;
            spec.width = inds::DsiCamera::kWidth;
            spec.height = inds::DsiCamera::kHeight;
            webcam_ = SDL_OpenCamera(ids[0], &spec);
        }
        SDL_free(ids);
        if (webcam_ == nullptr) {
            webcam_failed_ = true;
            return;
        }
    } else if (!wanted && webcam_ != nullptr) {
        SDL_CloseCamera(webcam_);
        webcam_ = nullptr;
        if (session_ && ShowingDs()) {
            session_->ds().SetDsiCameraFrame(nullptr);
        }
    }
    if (webcam_ != nullptr && session_ && ShowingDs()) {
        Uint64 timestamp = 0u;
        if (SDL_Surface* frame = SDL_AcquireCameraFrame(webcam_, &timestamp)) {
            SDL_Surface* abgr = frame->format == SDL_PIXELFORMAT_ABGR8888 ? frame
                : SDL_ConvertSurface(frame, SDL_PIXELFORMAT_ABGR8888);
            if (abgr != nullptr && abgr->w > 0 && abgr->h > 0) {
                webcam_frame_.resize(static_cast<size_t>(inds::DsiCamera::kWidth) * inds::DsiCamera::kHeight);
                const auto* src = static_cast<const uint8_t*>(abgr->pixels);
                for (uint32_t y = 0u; y < inds::DsiCamera::kHeight; ++y) {
                    const int sy = static_cast<int>(y * static_cast<uint32_t>(abgr->h) / inds::DsiCamera::kHeight);
                    const auto* row = reinterpret_cast<const uint32_t*>(src + sy * abgr->pitch);
                    for (uint32_t x = 0u; x < inds::DsiCamera::kWidth; ++x) {
                        const int sx = static_cast<int>(x * static_cast<uint32_t>(abgr->w) / inds::DsiCamera::kWidth);
                        webcam_frame_[y * inds::DsiCamera::kWidth + x] = row[sx];
                    }
                }
                session_->ds().SetDsiCameraFrame(webcam_frame_.data());
            }
            if (abgr != nullptr && abgr != frame) SDL_DestroySurface(abgr);
            SDL_ReleaseCameraFrame(webcam_, frame);
        }
    }
}


void App::SendInput() {
    runtime::InputSnapshot input{};
    if (mic_stream_ != nullptr) {
        // Only the newest quarter second: anything older is a backlog nobody will hear.
        constexpr int kKeepBytes = 16000 / 4 * 2;
        int bytes = SDL_GetAudioStreamAvailable(mic_stream_) & ~1;
        std::vector<int16_t> discard;
        if (bytes > kKeepBytes) {
            discard.resize(static_cast<size_t>((bytes - kKeepBytes) / 2));
            SDL_GetAudioStreamData(mic_stream_, discard.data(), bytes - kKeepBytes);
            bytes = kKeepBytes;
        }
        if (bytes > 0) {
            input.microphone.resize(static_cast<size_t>(bytes / 2));
            const int got = SDL_GetAudioStreamData(mic_stream_, input.microphone.data(), bytes);
            input.microphone.resize(got > 0 ? static_cast<size_t>(got / 2) : 0u);
        }
    }
    const uint32_t held = held_mask_ | pad_mask_ | stick_mask_;
    input.gba_press_mask = held & ~previous_mask_;
    input.gba_release_mask = previous_mask_ & ~held;
    previous_mask_ = held;
    std::array<SDL_Rect, 2> src{};
    std::array<SDL_Rect, 2> dst{};
    if (mouse_down_ && ShowingDs()) {
        const int count = Screens(src, dst);
        for (int i = 0; i < count; ++i) {
            if (src[i].y == 0) continue; // only the bottom screen has a digitizer
            const SDL_Rect& bottom = dst[i];
            if (bottom.w > 0 && bottom.h > 0 && mouse_x_ >= bottom.x && mouse_x_ < bottom.x + bottom.w &&
                mouse_y_ >= bottom.y && mouse_y_ < bottom.y + bottom.h) {
                const auto [u, v] = ScreenUv(
                    static_cast<float>(mouse_x_ - bottom.x) / static_cast<float>(bottom.w),
                    static_cast<float>(mouse_y_ - bottom.y) / static_cast<float>(bottom.h),
                    Rotation());
                input.touch_down = true;
                input.touch_x = static_cast<uint32_t>(std::clamp(static_cast<int>(u * kDsWidth), 0, kDsWidth - 1));
                input.touch_y = static_cast<uint32_t>(std::clamp(static_cast<int>(v * kDsScreenHeight), 0, kDsScreenHeight - 1));
            }
        }
    }
    const bool touch_changed = input.touch_down != previous_touch_ ||
        (input.touch_down && (input.touch_x != previous_touch_x_ || input.touch_y != previous_touch_y_));
    previous_touch_ = input.touch_down;
    previous_touch_x_ = input.touch_x;
    previous_touch_y_ = input.touch_y;
    input.sunlight = static_cast<uint32_t>(settings_.sunlight);
    if (HasMotionSensor()) {
        ReadMotion(input);
    }
    if (ShowingDs()) {
        const auto& bus = session_->ds().core().memory();
        const auto acc = bus.slot2_accessory();
        if (acc == core::Slot2Accessory::GuitarGrip) {
            const bool* kb = SDL_GetKeyboardState(nullptr);
            uint8_t frets = 0u;
            if (kb) {
                if (kb[SDL_SCANCODE_4]) frets |= 1u; // Blue
                if (kb[SDL_SCANCODE_3]) frets |= 2u; // Yellow
                if (kb[SDL_SCANCODE_2]) frets |= 4u; // Red
                if (kb[SDL_SCANCODE_1]) frets |= 8u; // Green
            }
            session_->ds().SetSlot2GuitarFrets(frets);
        } else if (acc == core::Slot2Accessory::Paddle) {
            if (SDL_GetKeyboardFocus() == window_ && !ImGui::GetIO().WantCaptureKeyboard && !DialogHasKeys() && !Capturing()) {
                const bool* keys = SDL_GetKeyboardState(nullptr);
                if (keys) paddle_motion_ += (int{keys[SDL_SCANCODE_E]} - int{keys[SDL_SCANCODE_Q]}) * 32;
            }
            const int delta = static_cast<int>(std::fmod(paddle_motion_, 4096.0));
            paddle_motion_ -= std::trunc(paddle_motion_);
            if (delta) input.paddle_position = static_cast<uint16_t>((bus.slot2_paddle() + delta) & 0x0FFF);
        } else if (acc == core::Slot2Accessory::Slide) {
            const auto take_delta = [](double& motion) {
                const int delta = static_cast<int>(std::clamp(motion, -32768.0, 32767.0));
                motion -= std::trunc(motion);
                return delta;
            };
            input.slide_dx = take_delta(slide_dx_);
            input.slide_dy = take_delta(slide_dy_);
        } else if (acc == core::Slot2Accessory::MotionPak) {
            runtime::InputSnapshot m{};
            ReadMotion(m);
            session_->ds().SetSlot2Motion(m.motion_x, m.motion_y);
        } else if (acc == core::Slot2Accessory::EasyPiano) {
            session_->ds().SetSlot2PianoKeys(piano_keys_);
        }
    }
    if (input.gba_press_mask || input.gba_release_mask || touch_changed || !input.microphone.empty() || HasSolarSensor() ||
        HasMotionSensor() || input.paddle_position || input.slide_dx || input.slide_dy) {
        std::string error;
        if (!session_->kernel().InjectInput(input, error)) {
            ShowError("Input failed: " + error);
        }
    }
}

} // namespace emugbds::frontend
