#include "AppWindow.h"

#include <cmath>
#include <cstdlib>
#include <fstream>
#include <random>
#include <sstream>

namespace emugbds::frontend {

bool App::Run(uint64_t& executed_frames, std::string& error) {
    std::vector<uint8_t> state;
    if (!options_.load_state.empty() && !ReadSlotState(options_.load_state, state, error)) {
        error = "Could not load the state: " + error;
        return false; // before a window appears
    }
    if (!InitSdl(error)) {
        ShutdownSdl();
        return false;
    }
    log_.emplace(BasePath() / "emugbds.log");
    std::cerr << "[emugbds] " << kTitle << " started\n";
    LoadSettings();
    if (!options_.hidden && (settings_.show_console || options_.show_console)) {
        SetConsoleVisible(true);
    }
    ResizeWindow(); // the saved GBA scale; a DS game resizes again on its first frame
    PlaceWindow();
    if (!options_.hidden) {
        SDL_ShowWindow(window_);
    }
    awake_until_ = Clock::now() + kAwakeTime;
    if (options_.has_rom) {
        runtime::BootConfig config = options_.boot;
        const std::vector<std::string> problems = ResolvePaths(config);
        Boot(config, problems);
    }
    if (!options_.load_state.empty()) {
        error = session_ ? "" : error_.empty() ? "no game is running" : error_;
        if (!session_ || !RestoreState(state, error)) {
            error = "Could not load the state: " + error;
            ShutdownSdl();
            log_.reset();
            return false;
        }
        std::vector<uint8_t>().swap(state); // or a DSi state's 19 MiB stay until the window closes
    }

    do {
        quit_ = false;
        while (!quit_) {
            WaitWhileIdle();
            Frame();
        }
    } while (!MayQuit());

    executed_frames = executed_frames_;
    if (!fullscreen_ && (SDL_GetWindowFlags(window_) & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_MAXIMIZED)) == 0u) {
        SDL_GetWindowPosition(window_, &windowed_.x, &windowed_.y);
        settings_.window_position = {windowed_.x, windowed_.y};
    }
    SaveSettings();
    if (!options_.frame_stats.empty()) {
        const auto parts = [](const FrameParts& p) {
            return "{\"ui\": " + std::to_string(p.ui) + ", \"emulate\": " + std::to_string(p.emulate) +
                ", \"present\": " + std::to_string(p.present) + ", \"events\": " + std::to_string(p.events) +
                ", \"swap\": " + std::to_string(p.swap) + ", \"on_cpu\": " + std::to_string(p.on_cpu) + ", \"look\": " + std::to_string(p.look) + "}";
        };
        std::ostringstream slowest;
        for (const FrameStats::SlowFrame& frame : frame_stats_.slowest()) {
            if (frame.milliseconds > 0.0) {
                slowest << (slowest.tellp() > 0 ? ", " : "") << "{\"at_s\": " << frame.at_seconds << ", \"clock\": " << std::to_string(frame.clock) << ", \"ms\": " << frame.milliseconds
                    << ", \"covered_frames\": " << frame.covered
                    << ", \"parts\": " << parts(frame.parts) << "}";
            }
        }
        constexpr const char* kStates[] = {"focused", "background", "minimized"};
        std::ostringstream seconds;
        for (const FrameStats::Second& second : frame_stats_.seconds()) {
            seconds << (seconds.tellp() > 0 ? ", " : "") << "{\"begin\": " << std::to_string(second.begin) << ", \"end\": " << std::to_string(second.end)
                << ", \"window\": \"" << kStates[static_cast<size_t>(second.window)] << "\", \"frames\": " << second.frames
                << ", \"covered_frames\": " << second.covered << ", \"audio_underruns_total\": " << second.underruns_total
                << ", \"worst_ms\": " << second.worst_ms << ", \"average_ms\": " << parts(second.sum.Per(second.frames)) << "}";
        }
        std::ofstream(options_.frame_stats) << "{\"frames\": " << frame_stats_.frames() << ", \"average_fps\": " << frame_stats_.average_fps()
            << ", \"game_fps\": " << frame_stats_.game_fps()
            << ", \"low_1_percent_fps\": " << frame_stats_.low_fps(0.01) << ", \"worst_ms\": " << frame_stats_.worst_ms()
            << ", \"audio_underruns\": " << underruns_ << ", \"sound_slowed_frames\": " << slowed_chunks_ << ", \"pictures\": " << pictures_
            << ", \"pictures_left_out\": " << pictures_left_out_ << ", \"average_ms\": " << parts(frame_stats_.average_parts())
            << ", \"worst_frame_ms\": " << parts(frame_stats_.worst_parts())
            << ", \"pictures_not_ready\": " << pictures_not_ready_
            << ", \"longest_picture_gap_ms\": " << frame_stats_.longest_gap_ms() << ", \"picture_gaps_over_50_ms\": " << frame_stats_.long_gaps()
            << ", \"covered_frames\": " << covered_ << ", \"slowest_frames\": [" << slowest.str() << "], \"seconds\": [" << seconds.str() << "]"
            << ", \"sound\": \"" << (SDL_GetCurrentAudioDriver() != nullptr ? SDL_GetCurrentAudioDriver() : "none") << "\""
            << ", \"backend\": \"" << (using_vulkan_ ? "Vulkan" : using_software_ ? "Software" : "OpenGL") << "\""
            << ", \"graphics\": \"" << gpu_name_ << "\"}\n";
    }
    ShutdownSdl();
    log_.reset();
    if (!options_.hidden) {
        SetConsoleVisible(false);
    }
    return true;
}


bool App::MayQuit() {
    save_trouble_ = false;
    if ((KeepSaves() && !save_trouble_) || quit_warned_) {
        return true;
    }
    quit_warned_ = true;
    paused_ = true;
    error_ += "\n\nClose the window again to leave anyway.";
    return false;
}


bool App::NextEvent(SDL_Event& event) {
    const Away away(*this);
    return SDL_PollEvent(&event) != 0;
}


void App::BeginSizeMove() {
    in_size_move_.store(true, std::memory_order_relaxed);
    if (in_away_) {
        away_since_ = 0;
        game_lock_.lock();
        size_move_locked_ = true;
        in_away_ = false;
    }
    SDL_GetWindowSize(window_, &size_move_w_, &size_move_h_);
}


void App::EndSizeMove() {
    if (size_move_locked_) {
        size_move_locked_ = false;
        in_away_ = true;
        away_since_ = 0;
        game_lock_.unlock();
    }
    in_size_move_.store(false, std::memory_order_relaxed);
}


void App::TickSizeMove() {
    if (quit_ || !imgui_ready_ || Hidden()) {
        return;
    }
    int cur_w = 0;
    int cur_h = 0;
    SDL_GetWindowSize(window_, &cur_w, &cur_h);
    const bool resized = cur_w != size_move_w_ || cur_h != size_move_h_;
    size_move_w_ = cur_w;
    size_move_h_ = cur_h;

    const bool playing = session_ && !paused_;
    if (!playing && !resized) {
        return;
    }

    const Clock::time_point frame_begin = Clock::now();
    const bool fast = FastForward();
    int steps = 0;
    if (playing) {
        if (fast) {
            steps = 1;
        } else {
            std::chrono::duration<double> length = frame_time_;
            if (audio_stream_ != nullptr && audio_fed_) {
                constexpr double kTarget = static_cast<double>(kAudioQueueTargetBytes) / (kSampleBytes * kSampleRate);
                const int queued_signed = SDL_GetAudioStreamQueued(audio_stream_);
                const double queued = static_cast<double>(queued_signed > 0 ? queued_signed : 0) / (kSampleBytes * kSampleRate);
                audio_level_ += (queued - audio_level_) * 0.05;
                length *= 1.0 + std::clamp((audio_level_ - kTarget) * 0.5, -0.015, 0.015);
            }
            if (next_frame_ == Clock::time_point{} ||
                frame_begin - next_frame_ > std::chrono::milliseconds(100) ||
                next_frame_ - frame_begin > std::chrono::milliseconds(100)) {
                next_frame_ = frame_begin;
            }
            while (steps < 2 && frame_begin >= next_frame_) {
                next_frame_ += std::chrono::duration_cast<Clock::duration>(length);
                ++steps;
            }
            if (steps == 0 && !resized) {
                return;
            }
        }
    }

    AskPads();
    if (using_vulkan_) vulkan_.NewFrame();
    else if (using_software_) ImGui_ImplSDLRenderer3_NewFrame();
    else ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags = (!session_ || DialogHasKeys()) && !Capturing() ? io.ConfigFlags | ImGuiConfigFlags_NavEnableKeyboard
                                                                    : io.ConfigFlags & ~ImGuiConfigFlags_NavEnableKeyboard;
    ImGui::NewFrame();
    DrawUi();

    if (playing && steps > 0) {
        OpenAudio();
        UpdateMicrophone();
        UpdateWebcam();
        for (int i = 0; i < steps; ++i) {
            SetUnseen(i + 1 < steps);
            RunEmulation(frame_begin);
            if (std::exchange(became_gba_, false)) {
                EnterGbaMode();
            }
            if (paused_ || quit_) {
                break;
            }
        }
    }
    if (resized) {
        presented_ = {};
    }
    Render(UpdatePicture());
    UpdateFps();
    const Clock::time_point now = Clock::now();
    if (playing && steps > 0) {
        played_ += std::min(1.0, static_cast<double>(steps) * frame_time_.count());
        last_frame_ = fast ? Clock::time_point{} : now;
        ticked_ = false;
    }
    if (options_.frame_limit != 0u && executed_frames_ >= options_.frame_limit) {
        quit_ = true;
    }
}


void App::Frame() {
    const Clock::time_point frame_begin = Clock::now();
    const CpuClock cpu_begin = ReadCpuClock();
    const uint64_t covered_before = covered_;
    if (ahead_) {
        frame_begin_ = frame_begin.time_since_epoch().count();
        cover_alarm_.Set(kFrameLate);
    }
    AskPads();
    SDL_Event event{};
    while (NextEvent(event)) {
        HandleEvent(event);
    }
    parts_ = {};
    parts_.events = std::chrono::duration<double, std::milli>(Clock::now() - frame_begin).count();
    if (quit_) {
        return;
    }

    if (SecondsSince(look_time_) > 1.0) {
        const Clock::time_point look_begin = Clock::now();
        CheckLook();
        parts_.look = std::chrono::duration<double, std::milli>(Clock::now() - look_begin).count();
    }
    const bool hidden = Hidden();
    if (!hidden) {
        if (using_vulkan_) vulkan_.NewFrame();
        else if (using_software_) ImGui_ImplSDLRenderer3_NewFrame();
        else ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        // Arrow keys and Enter work the start page and the dialogs; otherwise they are the game's, or being bound.
        ImGuiIO& io = ImGui::GetIO();
        io.ConfigFlags = (!session_ || DialogHasKeys()) && !Capturing() ? io.ConfigFlags | ImGuiConfigFlags_NavEnableKeyboard
                                                      : io.ConfigFlags & ~ImGuiConfigFlags_NavEnableKeyboard;
        ImGui::NewFrame();
        DrawUi();
    }

    const bool fast = FastForward();
    const bool playing = session_ && !paused_;
    if (was_playing_ && !playing) {
        FadeOutAudio();
    }
    was_playing_ = playing;
    if (const bool ahead = playing && !fast; ahead != ahead_) {
        // A game sleeps most of each frame but must wake in time. Other programs can wait those milliseconds.
        SDL_SetCurrentThreadPriority(ahead ? SDL_THREAD_PRIORITY_HIGH : SDL_THREAD_PRIORITY_NORMAL);
        ahead_ = ahead;
    }
    const bool emulate = session_ && (!paused_ || step_);
    if (session_ && !paused_) {
        OpenAudio();
    }
    UpdateMicrophone();
    UpdateWebcam();
    const bool even = emulate && !step_ && !fast; // a frame at normal speed
    const Clock::time_point emulate_begin = Clock::now();
    // Too slow for this PC just now: the game and its sound go on at full speed, and every other picture at
    // most is left out. The console never notices.
    unseen_ = even && behind_ && !unseen_;
    if (even) {
        if (ticked_) { // a stall this frame was covered: this is the frame after
            next_frame_ += std::chrono::duration_cast<Clock::duration>(frame_time_);
        }
        ticked_ = true;
    }
    if (emulate) {
        SetUnseen(unseen_);
        RunEmulation(frame_begin);
        if (std::exchange(became_gba_, false)) {
            EnterGbaMode(); // before its first picture, which sizes the window
        }
    }
    if (!even || hidden) {
        shown_ = {};
    }
    const Clock::time_point present_begin = Clock::now();
    if (!hidden && unseen_) {
        ImGui::EndFrame();
        ++pictures_left_out_;
    } else if (!hidden) {
        Render(UpdatePicture());
        pictures_ += even && presented_ >= present_begin ? 1u : 0u;
    }
    const Clock::time_point present_end = Clock::now();
    const CpuClock cpu_end = ReadCpuClock();
    const uint64_t covered = covered_ - covered_before;
    if (even && covered == 0u) { // waiting is not work
        const double busy = std::chrono::duration<double>(present_end - frame_begin) / frame_time_;
        busy_ += (std::min(busy, 1.4) - busy_) * 0.05;
    }
    UpdateFps();
    Pace(frame_begin, emulate && !step_, fast);
    step_ = false;
    const Clock::time_point now = Clock::now();
    if (playing) {
        played_ += std::min(1.0, std::chrono::duration<double>(now - frame_begin).count());
    }
    if (even && last_frame_ != Clock::time_point{}) {
        const double ratio = std::chrono::duration<double>(now - last_frame_) / (frame_time_ * static_cast<double>(1u + covered_ - covered_before));
        const double work = covered == 0u ? std::chrono::duration<double>(present_end - frame_begin) / frame_time_ : 0.0;
        ObserveFrameRatio(ratio, work);
        using Milliseconds = std::chrono::duration<double, std::milli>;
        parts_.ui = Milliseconds(emulate_begin - frame_begin).count();
        parts_.emulate = Milliseconds(present_begin - emulate_begin).count();
        parts_.present = Milliseconds(present_end - present_begin).count();
        parts_.on_cpu = OnCpu(cpu_begin, cpu_end) * Milliseconds(present_end - frame_begin).count();
        if (frame_stats_skip_ > 0u) {
            --frame_stats_skip_;
        } else {
            const double length = Milliseconds(now - last_frame_).count();
            const Uint32 flags = SDL_GetWindowFlags(window_);
            const WindowState state = (flags & SDL_WINDOW_MINIMIZED) != 0u ? WindowState::Minimized
                : (flags & SDL_WINDOW_INPUT_FOCUS) != 0u ? WindowState::Focused : WindowState::Background;
            frame_stats_.Add(length, parts_, std::chrono::duration<double>(now.time_since_epoch()).count(), underruns_, covered_ - covered_before, state);
            frame_sum_ += length;
            frame_longest_ = std::max(frame_longest_, length);
            ++frame_count_;
        }
    }
    last_frame_ = even ? now : Clock::time_point{};
    if (!even) {
        frame_ratio_ = 1.0;
        previous_work_ = slow_work_ = 0.0;
        mild_slow_frames_ = 0u;
        mild_audio_ratio_ = 1.0;
    }
    if (options_.frame_limit != 0u && executed_frames_ >= options_.frame_limit) {
        quit_ = true;
    }
}


void App::ObserveFrameRatio(double ratio, double work) {
    mild_slow_frames_ = work > 1.05 && work <= 1.5 ? std::min(mild_slow_frames_ + 1u, 60u) : 0u;
    slow_work_ = std::min(previous_work_, work);
    previous_work_ = work;
    // Track sustained slowdown down to about 17 FPS, but limit the effect of a single stall.
    frame_ratio_ += (std::clamp(ratio, 0.5, 3.5) - frame_ratio_) * 0.05;
}


bool App::Hidden() const {
    return (SDL_GetWindowFlags(window_) & SDL_WINDOW_MINIMIZED) != 0u && ImGui::GetPlatformIO().Viewports.Size <= 1;
}


void App::WaitWhileIdle() {
    const Clock::time_point now = Clock::now();
    if ((session_ && !paused_) || step_ || now < awake_until_ || ImGui::IsAnyMouseDown()) {
        return;
    }
    CloseAudio();
    double seconds = 1.0; // and look around once a second anyway
    const auto wake_at = [&seconds](double left) {
        if (left > 0.0) {
            seconds = std::min(seconds, left + 0.01);
        }
    };
    if (!Hidden()) {
        wake_at(status_.empty() ? 0.0 : kStatusSeconds - SecondsSince(status_time_));
        wake_at(fullscreen_ ? kPointerSeconds - SecondsSince(mouse_time_) : 0.0);
        wake_at(ImGui::GetIO().WantTextInput ? 0.1 : 0.0); // the text cursor blinks
    }
    int joystick_count = 0;
    if (SDL_JoystickID* joysticks = SDL_GetJoysticks(&joystick_count)) {
        SDL_free(joysticks);
    }
    if (joystick_count == 0) {
        SDL_WaitEventTimeout(nullptr, static_cast<int>(seconds * 1000.0));
        return;
    }
    // SDL would look at the gamepad every millisecond. Stick movement does not count: a worn one never rests.
    while (SecondsSince(now) < seconds) {
        AskPads();
        SDL_PumpEvents();
        SDL_FlushEvent(SDL_EVENT_JOYSTICK_AXIS_MOTION);
        SDL_FlushEvent(SDL_EVENT_GAMEPAD_AXIS_MOTION);
        if (SDL_HasEvents(SDL_EVENT_FIRST, SDL_EVENT_LAST)) {
            break;
        }
        SDL_Delay(15);
    }
    UpdateStick(); // for the movements left out above
}


bool App::InitSdl(std::string& error) {
    SDL_SetHint(SDL_HINT_AUTO_UPDATE_JOYSTICKS, "0"); // WatchPads does
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS)) {
        error = std::string("SDL_Init failed: ") + SDL_GetError();
        return false;
    }
    // Read the requested API before choosing the window's immutable graphics flag.
    Settings startup;
    std::string startup_error;
    startup.Load(BasePath() / "emugbds.ini", startup_error);
    settings_.vsync = startup.vsync;
    gpu_devices_ = VideoVulkan::DetectDevices();
    if (startup.graphics_backend == GraphicsBackend::Vulkan && !vulkan_failed_) {
        window_ = SDL_CreateWindow(kTitle, 240 * 3, 160 * 3 + menu_height_,
            SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIDDEN);
        if (window_ && vulkan_.Init(window_, startup_error, startup.gpu_device)) {
            using_vulkan_ = true;
            gpu_name_ = vulkan_.gpu();
        } else {
            std::cerr << "[video] Vulkan unavailable; using OpenGL: " << startup_error << " " << SDL_GetError() << "\n";
            vulkan_failed_ = true;
            vulkan_.Shutdown();
            if (window_) SDL_DestroyWindow(window_);
            window_ = nullptr;
        }
    }
    if (!using_vulkan_ && startup.graphics_backend != GraphicsBackend::Software && !opengl_failed_) {
        const auto init_gl = [&]() -> bool {
#if defined(__APPLE__)
            // macOS only exposes Core Profile at 3.2+ and requires the forward-compatible bit.
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG);
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 2);
#else
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, 0);
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
#endif
            SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
            SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0); // everything drawn is flat

            window_ = SDL_CreateWindow(kTitle, 240 * 3, 160 * 3 + menu_height_,
                SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIDDEN); // Run shows it, once it has its size and place
            if (!window_) {
                error = std::string("SDL_CreateWindow failed: ") + SDL_GetError();
                return false;
            }
            gl_context_ = SDL_GL_CreateContext(window_);
            if (!gl_context_) {
                error = std::string("SDL_GL_CreateContext failed: ") + SDL_GetError();
                return false;
            }
            if (!SDL_GL_MakeCurrent(window_, gl_context_)) {
                error = std::string("SDL_GL_MakeCurrent failed: ") + SDL_GetError();
                return false;
            }
            const int interval = settings_.vsync == VsyncMode::Off ? 0 : settings_.vsync == VsyncMode::On ? 1 : -1;
            if (!SDL_GL_SetSwapInterval(interval) && interval == -1) SDL_GL_SetSwapInterval(1);
            applied_vsync_ = settings_.vsync;
            const GLubyte* gpu = glGetString(GL_RENDERER);
            gpu_name_ = gpu ? reinterpret_cast<const char*>(gpu) : "unknown";
            if (!filter_gl_.Init()) { error = "OpenGL video shader initialization failed"; return false; }
            prev_texture_ = NewTexture();
            glClientWaitSync_ = reinterpret_cast<decltype(glClientWaitSync_)>(SDL_GL_GetProcAddress("glClientWaitSync"));
            glDeleteSync_ = reinterpret_cast<decltype(glDeleteSync_)>(SDL_GL_GetProcAddress("glDeleteSync"));
            if (glClientWaitSync_ != nullptr && glDeleteSync_ != nullptr) {
                glFenceSync_ = reinterpret_cast<decltype(glFenceSync_)>(SDL_GL_GetProcAddress("glFenceSync"));
            }

            texture_ = NewTexture();
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, static_cast<GLsizei>(texture_width_), static_cast<GLsizei>(texture_height_),
                0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            glBindTexture(GL_TEXTURE_2D, 0);
            return true;
        };
        if (!init_gl()) {
            std::cerr << "[video] OpenGL unavailable; using Software: " << error << "\n";
            filter_gl_.Shutdown();
            if (gl_context_) SDL_GL_DestroyContext(gl_context_);
            gl_context_ = nullptr;
            if (window_) SDL_DestroyWindow(window_);
            window_ = nullptr;
            texture_ = prev_texture_ = 0;
            opengl_failed_ = true;
            error.clear();
        }
    }
    if (!using_vulkan_ && !gl_context_) {
        window_ = SDL_CreateWindow(kTitle, 240 * 3, 160 * 3 + menu_height_, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIDDEN);
        if (!window_ || !software_.Init(window_)) { error = std::string("Software renderer initialization failed: ") + SDL_GetError(); return false; }
        using_software_ = true;
        gpu_name_ = "SDL software renderer (CPU)";
        SDL_SetRenderVSync(software_.renderer(), settings_.vsync == VsyncMode::Off ? 0 : 1);
        applied_vsync_ = settings_.vsync;
    }
    ui_scale_ = DisplayScale();

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    if (!using_software_) {
        io.ConfigFlags |= ImGuiConfigFlags_ViewportsEnable;
        io.ConfigViewportsNoAutoMerge = true;
    }
    io.IniFilename = nullptr; // window positions are not worth a second file
    io.ConfigNavCaptureKeyboard = false; // the shortcuts work on the start page too
    LoadFonts();
    if (!(using_vulkan_ ? ImGui_ImplSDL3_InitForVulkan(window_) : using_software_ ? ImGui_ImplSDL3_InitForSDLRenderer(window_, software_.renderer()) : ImGui_ImplSDL3_InitForOpenGL(window_, gl_context_))) {
        ImGui::DestroyContext();
        error = "ImGui SDL3 platform initialization failed";
        return false;
    }
    if (using_vulkan_ && !vulkan_.InitGui(error)) {
        std::cerr << "[video] Vulkan UI unavailable; using OpenGL: " << error << "\n";
        vulkan_.Shutdown();
        ImGui_ImplSDL3_Shutdown();
        ImGui::DestroyContext();
        SDL_DestroyWindow(window_);
        window_ = nullptr;
        using_vulkan_ = false;
        vulkan_failed_ = true;
        error.clear();
        return InitSdl(error);
    }
    if (using_software_ && (!ImGui_ImplSDLRenderer3_Init(software_.renderer()) ||
                           !ImGui_ImplSDLRenderer3_CreateDeviceObjects())) {
        if (ImGui::GetIO().BackendRendererUserData) ImGui_ImplSDLRenderer3_Shutdown();
        ImGui_ImplSDL3_Shutdown(); ImGui::DestroyContext(); error = "ImGui software initialization failed"; return false;
    }
#if defined(__APPLE__)
    constexpr const char* kGlslVersion = "#version 150";
#else
    constexpr const char* kGlslVersion = "#version 130";
#endif
    if (!using_vulkan_ && !using_software_ && (!ImGui_ImplOpenGL3_Init(kGlslVersion) ||
                                            !ImGui_ImplOpenGL3_CreateDeviceObjects())) {
        if (ImGui::GetIO().BackendRendererUserData) ImGui_ImplOpenGL3_Shutdown();
        ImGui_ImplSDL3_Shutdown();
        ImGui::DestroyContext();
        std::cerr << "[video] ImGui OpenGL initialization failed; using Software\n";
        filter_gl_.Shutdown();
        glDeleteTextures(1, &texture_); glDeleteTextures(1, &prev_texture_);
        texture_ = prev_texture_ = 0;
        SDL_GL_DestroyContext(gl_context_); gl_context_ = nullptr;
        SDL_DestroyWindow(window_); window_ = nullptr;
        opengl_failed_ = true;
        return InitSdl(error);
    }
    imgui_ready_ = true;
    ImGui::GetIO().Fonts->ClearTexData(); // the graphics card has the letters now
    ImGui::GetIO().Fonts->ClearInputData();

    if (const std::vector<uint8_t> icon = LoadAppIcon(kLogoPixels); !icon.empty()) {
        logo_ = CreateUiTexture(kLogoPixels, kLogoPixels, icon.data());
    }
    // Gamepads are optional; connected ones arrive as SDL_EVENT_GAMEPAD_ADDED events.
    if (std::string problem; !StartPads(problem)) {
        std::cerr << "[gamepad] disabled: " << problem << "\n";
    }

    WatchFileDrags(window_);
    WatchSizeMove(window_, [this] { BeginSizeMove(); }, [this] { TickSizeMove(); }, [this] { EndSizeMove(); });
    cover_thread_ = std::thread([this] { CoverStalls(); });
    return true;
}


// Windows' own interface font: easy to read, and it has the accents in game names. ImGui's built-in
// font (where that file is missing, and for the register columns) covers ASCII and Latin-1.
void App::LoadFonts() {
    ImFontAtlas& atlas = *ImGui::GetIO().Fonts;
    static constexpr ImWchar kRanges[] = {0x0020, 0x024F, 0x0370, 0x052F, 0x2010, 0x2122, 0}; // Latin, Greek, Cyrillic
    static constexpr ImWchar kTitleRange[] = {0x0020, 0x007E, 0};
    std::filesystem::path file;
    std::error_code error;
    if (const char* windows = std::getenv("WINDIR")) {
        file = std::filesystem::u8path(windows) / "Fonts" / "segoeui.ttf";
    } else {
        // Pick a clean native sans-serif on macOS or Linux when available; otherwise fall back to ImGui's built-in font.
        constexpr const char* kUnixFonts[] = {
            "/System/Library/Fonts/SFNS.ttf",
            "/System/Library/Fonts/Supplemental/Arial.ttf",
            "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
            "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
            "/usr/share/fonts/noto/NotoSans-Regular.ttf",
        };
        for (const char* candidate : kUnixFonts) {
            if (std::filesystem::is_regular_file(candidate, error)) {
                file = candidate;
                break;
            }
        }
    }
    if (!file.empty() && std::filesystem::is_regular_file(file, error)) {
        ImFontConfig cfg;
        cfg.OversampleH = 3;
        cfg.OversampleV = 2;
        cfg.PixelSnapH = true;
        ImGui::GetIO().FontDefault = atlas.AddFontFromFileTTF(file.u8string().c_str(), std::round(17.0f * ui_scale_), &cfg, kRanges);
        title_font_ = atlas.AddFontFromFileTTF(file.u8string().c_str(), std::round(32.0f * ui_scale_), &cfg, kTitleRange);
    }
    ImFontConfig mono;
    mono.SizePixels = std::round(13.0f * ui_scale_);
    mono_font_ = atlas.AddFontDefault(&mono);
    atlas.Build(); // LoadSettings sizes the bars by the font before the first frame
}


float App::DisplayScale() const {
    if (options_.ui_scale > 0.0f) {
        return options_.ui_scale;
    }
    const float scale = SDL_GetWindowDisplayScale(window_);
    return scale > 0.0f ? std::clamp(scale, 1.0f, 4.0f) : 1.0f;
}


void App::ApplyLook() {
    look_time_ = Clock::now();
    light_ = settings_.theme == Theme::Light || (settings_.theme == Theme::System && SystemUsesLightTheme());
    ApplyTheme(light_, ui_scale_);
    SetDarkTitleBar(window_, !light_);
    const ImFont* font = ImGui::GetIO().FontDefault ? ImGui::GetIO().FontDefault : mono_font_;
    menu_height_ = static_cast<int>(font->FontSize + ImGui::GetStyle().FramePadding.y * 2.0f);
}


void App::CheckLook() {
    look_time_ = Clock::now();
    float scale = 0.0f;
    bool light = light_;
    {
        const Away away(*this); // Windows usually answers in microseconds, but it has taken a quarter of a second
        scale = DisplayScale();
        light = settings_.theme == Theme::System ? SystemUsesLightTheme() : light_;
    }
    if (scale != ui_scale_) { // moved to another screen, or changed in Windows
        ui_scale_ = scale;
        ImGuiIO& io = ImGui::GetIO();
        io.Fonts->Clear();
        io.FontDefault = nullptr;
        title_font_ = nullptr;
        LoadFonts();
        if (using_vulkan_) {
            try { vulkan_.RebuildFonts(); }
            catch (const std::exception& e) { std::cerr << "[video] " << e.what() << "\n"; quit_ = true; }
        }
        else if (using_software_) {
            ImGui_ImplSDLRenderer3_DestroyFontsTexture();
            ImGui_ImplSDLRenderer3_CreateFontsTexture();
        }
        else {
            ImGui_ImplOpenGL3_DestroyFontsTexture();
            ImGui_ImplOpenGL3_CreateFontsTexture();
        }
        io.Fonts->ClearTexData();
        io.Fonts->ClearInputData();
        ApplyLook();
        ResizeWindow();
    } else if (light != light_) {
        ApplyLook();
    }
}


void App::PlaceWindow() {
    SDL_Rect title{0, 0, 0, 0};
    SDL_GetWindowSize(window_, &title.w, nullptr);
    if (settings_.window_position) {
        title.x = settings_.window_position->first;
        title.y = settings_.window_position->second;
        int count = 0;
        SDL_DisplayID* displays = SDL_GetDisplays(&count);
        bool placed = false;
        for (int i = 0; displays != nullptr && i < count; ++i) {
            SDL_Rect screen;
            // Enough of the title bar to take hold of.
            const int grip = std::min(title.w, static_cast<int>(Px(120.0f)));
            if (SDL_GetDisplayUsableBounds(displays[i], &screen) && title.x + title.w >= screen.x + grip &&
                title.x <= screen.x + screen.w - grip && title.y >= screen.y && title.y <= screen.y + screen.h - grip) {
                SDL_SetWindowPosition(window_, title.x, title.y);
                placed = true;
                break;
            }
        }
        SDL_free(displays);
        if (placed) {
            return;
        }
    }
    SDL_SetWindowPosition(window_, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
}


void App::ShutdownSdl() {
    for (SDL_Gamepad* pad : pads_) {
        SDL_CloseGamepad(pad);
    }
    pads_.clear();
    pad_ = nullptr;
    if (imgui_ready_) {
        for (SlotView& slot : slots_) DeleteUiTexture(slot.texture);
        DeleteUiTexture(logo_);
        for (RecentGame& game : recents_) DeleteUiTexture(game.icon);
        if (using_vulkan_) vulkan_.Shutdown();
        else if (using_software_) ImGui_ImplSDLRenderer3_Shutdown();
        else ImGui_ImplOpenGL3_Shutdown();
        ImGui_ImplSDL3_Shutdown();
        ImGui::DestroyContext();
        imgui_ready_ = false;
    }
    if (window_) {
        UnwatchSizeMove(window_);
        UnwatchFileDrags(window_);
    }
    CloseAudio();
    if (mic_stream_ != nullptr) {
        SDL_DestroyAudioStream(mic_stream_);
        mic_stream_ = nullptr;
    }
    if (webcam_ != nullptr) {
        SDL_CloseCamera(webcam_);
        webcam_ = nullptr;
    }
    StopThreads(); // after ImGui, which holds gamepads of its own
    if (texture_ != 0u && gl_context_) {
        SDL_GL_MakeCurrent(window_, gl_context_);
        filter_gl_.Shutdown();
        glDeleteTextures(1, &prev_texture_);
        for (void*& fence : fences_) { if (fence && glDeleteSync_) glDeleteSync_(std::exchange(fence, nullptr)); }
        glDeleteTextures(1, &texture_);
        texture_ = 0u;
    }
    if (using_vulkan_) vulkan_.Shutdown();
    software_.Shutdown();
    if (gl_context_) {
        SDL_GL_DestroyContext(gl_context_);
        gl_context_ = nullptr;
    }
    if (window_) {
        SDL_DestroyWindow(window_);
        window_ = nullptr;
    }
    SDL_Quit();
}


std::filesystem::path App::BasePath() const {
    if (!options_.home.empty()) {
        return options_.home;
    }
    const char* base = SDL_GetBasePath();
    if (!base) {
        std::error_code error;
        return std::filesystem::current_path(error);
    }
    return std::filesystem::u8path(base);
}


void App::LoadSettings() {
    settings_path_ = BasePath() / "emugbds.ini";
    std::string error;
    bool damaged = false;
    if (!settings_.Load(settings_path_, error, &damaged)) {
        settings_writable_ = false;
        ShowError(error + ". Changes this session will not be saved.");
    } else if (damaged) {
        std::filesystem::path bad = settings_path_;
        bad += ".bad";
        std::error_code rename_error;
        std::filesystem::rename(settings_path_, bad, rename_error);
        settings_writable_ = !rename_error;
        ShowNotice(rename_error ? "The settings file is damaged and could not be set aside, so changes this session will not be saved."
                                : "The settings file was damaged. It is kept as emugbds.ini.bad, and the settings start fresh.");
    }
    core::SetVaultSize(settings_.vault_size);
    RebuildBindings();
    ApplyLook();
}


void App::SaveSettings() {
    if (!settings_writable_) {
        return;
    }
    std::string error;
    // Another window may have added playing time since; everything else is as this window has it.
    if (Settings saved; saved.Load(settings_path_, error)) {
        settings_.playtime = std::move(saved.playtime);
    }
    CommitPlaytime();
    if (!settings_.Save(settings_path_, error)) {
        ShowStatus(error);
        std::cerr << "[settings] " << error << "\n";
    }
}


void App::CommitPlaytime() {
    const auto seconds = static_cast<int64_t>(played_);
    if (!game_key_.empty() && seconds > 0) {
        settings_.playtime[game_key_] += seconds;
        played_ -= static_cast<double>(seconds);
    }
}


void App::RebuildBindings() {
    std::transform(settings_.hotkeys.begin(), settings_.hotkeys.end(), hotkeys_.begin(), ParseChord);
    for (size_t i = 0; i < Settings::kButtonCount; ++i) {
        bindings_[i] = SDL_GetScancodeFromName(Keys()[i].c_str());
        pad_bindings_[i] = SDL_GetGamepadButtonFromString(Pad()[i].c_str());
    }
    pad_mask_ = 0u;
    held_mask_ = 0u; // a held key may no longer map to its button; the release reaches the core next frame
}


std::string* App::PathSetting(int index) {
    switch (index) {
    case 0: return &settings_.gba_bios;
    case 1: return &settings_.nds_bios7;
    case 2: return &settings_.nds_bios9;
    case 3: return &settings_.nds_firmware;
    case 4: return &settings_.gb_boot_rom;
    case 5: return &settings_.gbc_boot_rom;
    case 6: return &settings_.dsi_bios7;
    case 7: return &settings_.dsi_bios9;
    case 8: return &settings_.dsi_firmware;
    default: return &settings_.dsi_nand;
    }
}


std::filesystem::path App::OutputFile(const char* folder, const std::string& name) const {
    const std::filesystem::path directory = BasePath() / folder;
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    return directory / std::filesystem::u8path(name);
}


std::filesystem::path App::NewOutputFile(const char* folder, const std::string& name, const char* extension) const {
    std::filesystem::path path = OutputFile(folder, name + extension);
    std::error_code error;
    for (int n = 2; std::filesystem::exists(path, error); ++n) {
        path = OutputFile(folder, name + "-" + std::to_string(n) + extension);
    }
    return path;
}


bool RunApp(const AppOptions& options, std::unique_ptr<Session>& session, uint64_t& executed_frames, std::string& error) {
    App app(options, session);
    return app.Run(executed_frames, error);
}

} // namespace emugbds::frontend
