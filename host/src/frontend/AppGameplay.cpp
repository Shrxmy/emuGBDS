#include "AppWindow.h"
#include "TexturePack.h"
#include "emugbds/nds/NdsCartridgeHeader.h"

#include <cctype>
#include <cmath>
#include <cstring>
#include <exception>
#include <fstream>
#include <thread>

namespace emugbds::frontend {

void App::OpenAudio() {
    if (audio_stream_ != nullptr || audio_failed_) {
        return;
    }
    // Audio is optional: without a device the loop falls back to the frame timer.
    if (SDL_WasInit(SDL_INIT_AUDIO) != 0u || SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        SDL_AudioSpec want{};
        want.freq = kSampleRate;
        want.format = SDL_AUDIO_S16;
        want.channels = 2;
        audio_stream_ = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &want, nullptr, nullptr);
    }
    if (audio_stream_ == nullptr) {
        audio_failed_ = true;
        std::cerr << "[audio] disabled: " << SDL_GetError() << "\n";
        return;
    }
    audio_gain_ = 0.0f;
    audio_fed_ = false;
    SDL_ResumeAudioStreamDevice(audio_stream_);
}


void App::CloseAudio() {
    if (audio_stream_ != nullptr) {
        SDL_DestroyAudioStream(audio_stream_);
        audio_stream_ = nullptr;
    }
    audio_failed_ = false;
}


void App::SetUnseen(bool unseen) {
    session_->gba().SetUnseen(unseen);
    session_->ds().SetUnseen(unseen);
}


void App::RunEmulation(Clock::time_point frame_begin) {
    session_->gba().SetHiddenLayers(hidden_layers_[0]);
    session_->ds().SetHiddenLayers(0, hidden_layers_[1]);
    session_->ds().SetHiddenLayers(1, hidden_layers_[2]);
    SendInput();

    if (!step_ && rewind_hold_ && settings_.rewind_enabled) {
        if (audio_stream_ != nullptr) {
            SDL_ClearAudioStream(audio_stream_);
            audio_gain_ = 0.0f;
            audio_fed_ = false;
        }
        if (++rewind_frame_tick_ % (RewindStride() / 4u) != 0u) {
            return; // four times normal speed, however far apart the snapshots are
        }
        std::vector<uint8_t> snap;
        if (core::IEmuCore* core = session_->kernel().active_core(); core != nullptr && rewind_.Pop(snap)) {
            std::string error;
            core->LoadState(snap, error);
        }
        return;
    }

    const bool fast = !step_ && (FastForward());
    if (!fast) {
        TickOnce(!step_);
        return;
    }
    if (audio_stream_ != nullptr) {
        SDL_ClearAudioStream(audio_stream_); // sped-up sound is noise; drop it
        audio_gain_ = 0.0f;
        audio_fed_ = false;
    }
    const int speed = settings_.fast_forward_speed;
    for (int i = 0; speed == 0 || i < speed; ++i) {
        if (!TickOnce(false) || (speed == 0 && Clock::now() - frame_begin >= kFrameTarget)) {
            break;
        }
    }
}


bool App::TickOnce(bool queue_audio) {
    ApplyCheats();
    runtime::TickResult result{};
    std::string error;
    bool ticked = false;
    try {
        ticked = session_->kernel().Tick(result, error);
    } catch (const std::exception& problem) { // out of memory, or a folder that went away
        error = problem.what();
    }
    if (!ticked) {
        paused_ = true;
        const bool bios_call = error.find("BIOS SWI") != std::string::npos; // only the built-in replacement refuses one
        ShowError("Emulation stopped: " + error + (bios_call ? ".\n\nThe built-in BIOS replacement cannot do this. The game may run with BIOS files." : ""),
            bios_call ? ErrorAction::BiosSettings : ErrorAction::None);
        return false;
    }
    if (result.status == runtime::TickStatus::Stopped) {
        paused_ = true;
        ShowStatus("The game stopped");
        return false;
    }
    ++executed_frames_;
    ++fps_frames_;
    if (settings_.rewind_enabled && !rewind_hold_ && !options_.hidden && (++rewind_frame_tick_ % RewindStride()) == 0u) {
        if (core::IEmuCore* core = session_->kernel().active_core(); core != nullptr) {
            std::vector<uint8_t> snap;
            std::string snap_err;
            if (core->SaveState(snap, snap_err)) {
                rewind_.Push(std::move(snap));
            }
        }
    }
    if (result.status == runtime::TickStatus::Transitioned) {
        became_gba_ = true; // the window's thread does the rest: CoverStalls ticks as well
        FadeOutAudio();
    }
    if (queue_audio && audio_stream_ != nullptr) {
        runtime::OutputBundle output{};
        session_->kernel().PollOutputs(output);
        if (output.audio.has_value()) {
            QueueAudio(*output.audio);
        } else {
            // Sleeping DS (closed lid) or GBA STOP produces no audio: fade out cleanly and pace at 60 Hz
            // instead of staying stuck on whatever partial frame happened right before sleep.
            FadeOutAudio();
            audio_fed_ = false;
            frame_time_ = kFrameTarget;
        }
    } else if (queue_audio) {
        frame_time_ = kFrameTarget;
    }
    return options_.frame_limit == 0u || executed_frames_ < options_.frame_limit;
}


void App::StretchAudio(uint32_t queued) {
    if (audio_tail_.size() < 2u) return;
    const size_t pairs = audio_tail_.size() / 2u;
    const double missing = (static_cast<double>(kAudioQueueTargetBytes) - queued) / kSampleBytes;
    double ratio = 1.0;
    if ((slow_work_ > 1.05 && slow_work_ <= 1.5 && frame_ratio_ < 1.5) || mild_audio_ratio_ > 1.0) {
        // Let the queue absorb the first few mildly late frames. Refill gradually and recover
        // gradually too, rather than switching pitch when a two-frame work estimate changes.
        if (slow_work_ <= 1.5 && frame_ratio_ < 1.5) {
            const bool critical = mild_slow_frames_ >= 8u && queued < kAudioQueueTargetBytes / 4u;
            const double limit = critical || mild_slow_frames_ >= 30u ? 1.5 : 1.08;
            const double target = mild_slow_frames_ >= 4u && queued < kAudioQueueTargetBytes
                ? std::clamp(frame_ratio_ + missing * 0.05 / pairs, 1.0, limit) : 1.0;
            // A sustained dip that nearly empties the queue needs faster protection.
            const double recovery = mild_audio_ratio_ > 1.08 ? 0.005 : 0.001;
            mild_audio_ratio_ += std::clamp(target - mild_audio_ratio_, -recovery, critical ? 0.02 : 0.002);
            if (mild_audio_ratio_ < 1.0005) mild_audio_ratio_ = 1.0;
            ratio = mild_audio_ratio_;
        } else {
            mild_audio_ratio_ = 1.0; // severe sustained slowdown uses the full protection below
        }
    }
    if (ratio == 1.0 && slow_work_ > 1.05 && slow_work_ <= 1.5 && frame_ratio_ < 1.5) return;
    if (ratio == 1.0) {
        // Less than 2% is jitter, or one late frame, which the queue is there for.
        const bool draining = slow_work_ > 1.2 && queued < kAudioQueueTargetBytes;
        if (!draining && (!Overloaded() || frame_ratio_ < 1.02)) return;
        // Severe slowdown keeps the existing queue protection, recovering a quarter
        // of the missing samples per frame and easing off as the queue fills.
        const double speed = draining ? std::max(frame_ratio_, slow_work_) : frame_ratio_;
        ratio = std::clamp(speed + missing * 0.25 / static_cast<double>(pairs), 1.0, 4.0);
    }
    if (ratio == 1.0) {
        return;
    }
    const size_t longer = static_cast<size_t>(std::lround(static_cast<double>(pairs) * ratio));
    std::vector<int16_t> out(longer * 2u);
    for (size_t i = 0u; i < longer; ++i) {
        // Between the neighbouring samples; the one before the first is the last one queued.
        const double at = static_cast<double>((i + 1u) * pairs) / static_cast<double>(longer);
        const size_t next = std::min(static_cast<size_t>(at), pairs - 1u);
        const double part = at - static_cast<double>(next);
        for (size_t side = 0u; side < 2u; ++side) {
            const double before = next == 0u ? audio_last_[side] : audio_tail_[(next - 1u) * 2u + side];
            const double after = audio_tail_[next * 2u + side];
            out[i * 2u + side] = static_cast<int16_t>(std::lround(before + (after - before) * part));
        }
    }
    audio_tail_.swap(out);
    ++slowed_chunks_;
}


void App::QueueAudio(const runtime::AudioChunk& audio) {
    const int queued_signed = SDL_GetAudioStreamQueued(audio_stream_);
    const uint32_t queued = queued_signed > 0 ? static_cast<uint32_t>(queued_signed) : 0u;
    if (queued > kAudioQueueTargetBytes * 4u) {
        // Uncapped runs or a stalled device outpace playback; drop instead of lagging.
        SDL_ClearAudioStream(audio_stream_);
        audio_gain_ = 0.0f;
        audio_fed_ = false;
    } else if (queued == 0u) {
        underruns_ += audio_fed_ ? 1u : 0u;
        audio_gain_ = 0.0f;
        audio_fed_ = false;
    }
    const bool priming = !audio_fed_;
    if (priming) {
        const std::vector<uint8_t> silence(kAudioQueueTargetBytes, 0u); // the head start the queue should always have
        SDL_PutAudioStreamData(audio_stream_, silence.data(), static_cast<int>(kAudioQueueTargetBytes));
        audio_level_ = static_cast<double>(kAudioQueueTargetBytes) / (kSampleBytes * kSampleRate);
        audio_fed_ = true;
    }
    // Muted output still queues (silent) samples: the queue's length keeps the frames in time with the sound.
    const float gain = Muted() ? 0.0f : static_cast<float>(Volume()) / 100.0f;
    const size_t pairs = audio.sample_count / 2u;
    audio_tail_.assign(audio.samples, audio.samples + audio.sample_count);
    if (gain != 1.0f || audio_gain_ != 1.0f) {
        const float step = pairs != 0u ? (gain - audio_gain_) / static_cast<float>(pairs) : 0.0f; // no sudden jump, no click
        for (size_t i = 0u; i < pairs * 2u; ++i) {
            const float now = audio_gain_ + step * static_cast<float>(i / 2u + 1u);
            audio_tail_[i] = static_cast<int16_t>(static_cast<float>(audio_tail_[i]) * now);
        }
    }
    audio_gain_ = gain;
    StretchAudio(priming ? kAudioQueueTargetBytes : queued);
    if (audio_tail_.size() >= 2u) {
        audio_last_ = {audio_tail_[audio_tail_.size() - 2u], audio_tail_.back()};
    }
    frame_time_ = pairs != 0u ? std::chrono::duration<double>(static_cast<double>(pairs) / kSampleRate) : kFrameTarget;
    SDL_PutAudioStreamData(audio_stream_, audio_tail_.data(), static_cast<int>(audio_tail_.size() * sizeof(int16_t)));
}


void App::FadeOutAudio() {
    if (audio_stream_ == nullptr || !audio_fed_ || audio_tail_.empty()) {
        return;
    }
    const size_t pairs = audio_tail_.size() / 2u;
    std::vector<int16_t> fade(pairs * 2u);
    for (size_t i = 0u; i < pairs; ++i) {
        for (size_t side = 0u; side < 2u; ++side) {
            const float gain = 1.0f - static_cast<float>(i + 1u) / static_cast<float>(pairs);
            fade[i * 2u + side] = static_cast<int16_t>(static_cast<float>(audio_tail_[(pairs - 1u - i) * 2u + side]) * gain);
        }
    }
    SDL_PutAudioStreamData(audio_stream_, fade.data(), static_cast<int>(fade.size() * sizeof(int16_t)));
    audio_gain_ = 0.0f;
    audio_fed_ = false;
}


bool App::UpdatePicture() {
    if (!session_) {
        return false;
    }
    runtime::OutputBundle output{};
    session_->kernel().PollOutputs(output);
    if (!output.video.has_value() || output.video->pixels == nullptr) {
        return false;
    }
    const runtime::VideoFrame& frame = *output.video;
    const size_t pixels = static_cast<size_t>(frame.width) * frame.height;
    // Many games draw 30 pictures a second or fewer: the frames between show the same one again.
    if (have_frame_ && picture_.size() == pixels && std::memcmp(picture_.data(), frame.pixels, pixels * sizeof(uint32_t)) == 0) {
        return false;
    }
    picture_.assign(frame.pixels, frame.pixels + pixels);
    if (frame.width != texture_width_ || frame.height != texture_height_) {
        texture_width_ = frame.width;
        texture_height_ = frame.height;
        new_shape_ = true;
        ResizeWindow();
    }
    have_frame_ = true;
    return true;
}


void App::ApplyDsVideo() {
    if (!ShowingDs()) {
        return;
    }
    session_->ds().SetVideoOptions(
        InEffect(&GameOverrides::ds_3d_scale, settings_.ds_3d_scale),
        InEffect(&GameOverrides::ds_3d_texture_filter, settings_.ds_3d_texture_filter),
        Widescreen());
    inds::TextureLoader loader;
    inds::TextureDumper dumper;
    const bool custom = InEffect(&GameOverrides::ds_custom_textures, settings_.ds_custom_textures);
    const auto& rom = session_->config().nds_rom_path;
    nds::NdsCartridgeHeaderInfo header;
    std::string error;
    if ((custom || settings_.ds_dump_textures) && rom && nds::InspectNdsCartridgeHeader(*rom, header, error)) {
        std::string code = header.game_code.empty() ? "____" : header.game_code; // homebrew often has none, or "####"
        std::replace_if(code.begin(), code.end(), [](unsigned char c) { return std::isalnum(c) == 0; }, '_');
        const std::filesystem::path folder = BasePath() / "textures" / code;
        if (custom) {
            loader = LoadTexturesFrom(folder);
        }
        if (settings_.ds_dump_textures && !(dumper = DumpTexturesTo(folder / "dump"))) {
            ShowStatus("Could not make the folder for dumped textures");
        }
    }
    session_->ds().SetTextureHooks(std::move(loader), std::move(dumper));
}

FilterUniforms App::FilterParams() const {
    return {InEffect(&GameOverrides::video_filter, settings_.video_filter), settings_.filter_strength / 100.0f,
        InEffect(&GameOverrides::color_correction, settings_.color_correction),
        InEffect(&GameOverrides::lcd_ghosting, settings_.lcd_ghosting), ShowingDs() ? 2 : ShowingGb() ? 0 : 1};
}

ImTextureID App::CreateUiTexture(uint32_t width, uint32_t height, const void* pixels) {
    if (using_vulkan_) {
        try { return vulkan_.CreateTexture(width, height, pixels); }
        catch (const std::exception& e) { std::cerr << "[video] " << e.what() << "\n"; return 0; }
    }
    if (using_software_) {
        SDL_Texture* texture = SDL_CreateTexture(software_.renderer(), SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, width, height);
        if (texture && !SDL_UpdateTexture(texture, nullptr, pixels, width * 4)) { SDL_DestroyTexture(texture); return 0; }
        if (texture) { SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_LINEAR); SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND); }
        return static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(texture));
    }
    const GLuint texture = NewTexture();
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    glBindTexture(GL_TEXTURE_2D, 0);
    return static_cast<ImTextureID>(texture);
}

void App::DeleteUiTexture(ImTextureID& texture) {
    if (!texture) return;
    if (using_vulkan_) {
        try { vulkan_.DeleteTexture(texture); }
        catch (const std::exception& e) { std::cerr << "[video] " << e.what() << "\n"; }
    }
    else if (using_software_) SDL_DestroyTexture(reinterpret_cast<SDL_Texture*>(static_cast<uintptr_t>(texture)));
    else { const GLuint id = static_cast<GLuint>(texture); glDeleteTextures(1, &id); }
    texture = 0;
}

void App::UploadPicture() {
    const bool reset = new_shape_ || uploaded_picture_.size() != picture_.size();
    has_prev_ = !reset && uploaded_picture_ != picture_;
    if (using_vulkan_) {
        try {
            vulkan_.Upload(texture_width_, texture_height_, picture_.data(), reset);
        } catch (const std::exception& e) {
            std::cerr << "[video] " << e.what() << "\n";
            ShowError(e.what());
            quit_ = true;
            return;
        }
    } else if (!using_software_) {
        const GLsizei width = static_cast<GLsizei>(texture_width_);
        const GLsizei height = static_cast<GLsizei>(texture_height_);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glBindTexture(GL_TEXTURE_2D, prev_texture_);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE,
            has_prev_ ? uploaded_picture_.data() : picture_.data());
        glBindTexture(GL_TEXTURE_2D, texture_);
        if (reset) glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, picture_.data());
        else glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, picture_.data());
        glBindTexture(GL_TEXTURE_2D, 0);
    }
    previous_picture_.swap(uploaded_picture_);
    uploaded_picture_ = picture_;
    new_shape_ = false;
}

void App::DrawFilteredScreens() {
    const ImGuiIO& io = ImGui::GetIO();
    auto quads = filter_quads_;
    for (auto& quad : quads) {
        quad.dst.x = static_cast<int>(quad.dst.x * io.DisplayFramebufferScale.x);
        quad.dst.y = static_cast<int>(quad.dst.y * io.DisplayFramebufferScale.y);
        quad.dst.w = static_cast<int>(quad.dst.w * io.DisplayFramebufferScale.x);
        quad.dst.h = static_cast<int>(quad.dst.h * io.DisplayFramebufferScale.y);
    }
    filter_gl_.Draw(texture_, prev_texture_, has_prev_, texture_width_, texture_height_,
        static_cast<int>(io.DisplaySize.x * io.DisplayFramebufferScale.x),
        static_cast<int>(io.DisplaySize.y * io.DisplayFramebufferScale.y), quads, filter_count_, FilterParams());
}


bool App::InterfaceChanged() {
    const ImDrawData& data = *ImGui::GetDrawData();
    interface_now_.clear();
    const auto add = [this](const void* bytes, size_t size) {
        const auto* first = static_cast<const unsigned char*>(bytes);
        interface_now_.insert(interface_now_.end(), first, first + size);
    };
    const auto effective_filter = FilterParams();
    add(&effective_filter.filter, sizeof(effective_filter.filter));
    add(&effective_filter.color_correction, sizeof(effective_filter.color_correction));
    add(&effective_filter.lcd_ghosting, sizeof(effective_filter.lcd_ghosting));
    add(&settings_.filter_strength, sizeof(settings_.filter_strength));
    add(&settings_.color_correction, sizeof(settings_.color_correction));
    add(&settings_.lcd_ghosting, sizeof(settings_.lcd_ghosting));
    add(&settings_.vsync, sizeof(settings_.vsync));
    add(filter_quads_.data(), sizeof(filter_quads_));
    add(&filter_count_, sizeof(filter_count_));
    add(&data.DisplaySize, sizeof(data.DisplaySize));
    add(&data.FramebufferScale, sizeof(data.FramebufferScale));
    for (const ImDrawList* list : data.CmdLists) {
        for (const ImDrawCmd& command : list->CmdBuffer) {
            add(&command.ClipRect, sizeof(command.ClipRect));
            add(&command.TextureId, sizeof(command.TextureId));
            add(&command.ElemCount, sizeof(command.ElemCount));
        }
        add(list->VtxBuffer.Data, static_cast<size_t>(list->VtxBuffer.size_in_bytes()));
        add(list->IdxBuffer.Data, static_cast<size_t>(list->IdxBuffer.size_in_bytes()));
    }
    interface_.swap(interface_now_);
    return interface_ != interface_now_;
}


// The graphics card is still busy with the last pictures (another program's work, or its clock is low). One more
// would have to wait in line, and we with it, inside the driver.
bool App::DriverBusy() {
    if (using_vulkan_ || using_software_ || glFenceSync_ == nullptr) {
        return false;
    }
    void*& oldest = fences_[fence_];
    if (oldest != nullptr && glClientWaitSync_(oldest, 0u, 0u) == GL_TIMEOUT_EXPIRED) {
        return true;
    }
    glDeleteSync_(std::exchange(oldest, nullptr)); // ignores null
    return false;
}


void App::Render(bool new_picture) {
    if (pad_) {
        const bool rumble = !paused_ && ((ShowingDs() && !session_->ds().core().memory().io().sleeping() &&
                                             session_->ds().core().memory().rumble_active()) ||
            (ShowingGb() && session_->gb().rumble_active()) || (ShowingGba() && session_->gba().rumble_active()));
        SDL_RumbleGamepad(pad_, 0, rumble ? 0x8000 : 0, 50);
    }
    filter_count_ = 0;
    if (session_ && have_frame_) {
        std::array<SDL_Rect, 2> src{}, dst{};
        filter_count_ = Screens(src, dst);
        for (int i = 0; i < filter_count_; ++i) filter_quads_[i] = {src[i], dst[i], ShowingDs() ? Rotation() : 0};
        if (!using_vulkan_ && !using_software_) {
            ImDrawList* list = ImGui::GetBackgroundDrawList(ImGui::GetMainViewport());
            list->AddCallback([](const ImDrawList*, const ImDrawCmd* cmd) {
                static_cast<App*>(cmd->UserCallbackData)->DrawFilteredScreens();
            }, this);
            list->AddCallback(ImDrawCallback_ResetRenderState, nullptr);
        }
    }
    if (using_software_ && applied_vsync_ != settings_.vsync) {
        // SDL software presentation supports Off/On; Adaptive falls back to On.
        SDL_SetRenderVSync(software_.renderer(), settings_.vsync == VsyncMode::Off ? 0 : 1);
        applied_vsync_ = settings_.vsync;
    }
    if (!using_vulkan_ && !using_software_ && applied_vsync_ != settings_.vsync) {
        const int interval = settings_.vsync == VsyncMode::Off ? 0 : settings_.vsync == VsyncMode::On ? 1 : -1;
        if (!SDL_GL_SetSwapInterval(interval) && interval == -1) SDL_GL_SetSwapInterval(1);
        applied_vsync_ = settings_.vsync;
    }
    DrawFps();
    ImGui::Render();
    // Handing the same window to the graphics card again costs a weak PC a tenth of its time. Only then is it
    // skipped: some drivers stall for a frame or two on the first picture after a pause, which a PC with time
    // to spare would show as a stutter. Once a second it happens anyway, whatever we failed to think of. The
    // windows outside this one and the slots' little pictures are not compared.
    const Clock::time_point now = Clock::now();
    if (now - presented_ < std::chrono::seconds(1) && ImGui::GetPlatformIO().Viewports.Size <= 1 && DriverBusy()) {
        owed_ = owed_ || new_picture;
        ++pictures_not_ready_;
        return;
    }
    new_picture = std::exchange(owed_, false) || new_picture;
    const bool settle_ghost = InEffect(&GameOverrides::lcd_ghosting, settings_.lcd_ghosting) && has_prev_;
    if (!InterfaceChanged() && !new_picture && !settle_ghost && behind_ && !show_slots_ && now - presented_ < std::chrono::seconds(1) &&
        ImGui::GetPlatformIO().Viewports.Size <= 1) {
        shown_ = now; // as good as drawn
        return;
    }
    presented_ = now;
    const Away away(*this); // any of the calls below may wait for the driver
    if ((new_picture || settle_ghost) && have_frame_) UploadPicture();
    if (using_software_) {
        SDL_Renderer* renderer = software_.renderer();
        SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
        SDL_RenderClear(renderer);
        const ImGuiIO& io = ImGui::GetIO();
        auto quads = filter_quads_;
        for (auto& q : quads) {
            q.dst.x = int(q.dst.x * io.DisplayFramebufferScale.x); q.dst.y = int(q.dst.y * io.DisplayFramebufferScale.y);
            q.dst.w = int(q.dst.w * io.DisplayFramebufferScale.x); q.dst.h = int(q.dst.h * io.DisplayFramebufferScale.y);
        }
        if (filter_count_ && !software_.Draw(picture_, previous_picture_, texture_width_, texture_height_, has_prev_, quads, filter_count_, FilterParams())) {
            ShowError(std::string("Software video: ") + SDL_GetError()); quit_ = true;
        }
        ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer);
        SDL_RenderPresent(renderer);
        const Clock::time_point end = Clock::now();
        if (shown_ != Clock::time_point{} && frame_stats_skip_ == 0u)
            frame_stats_.AddPicture(std::chrono::duration<double, std::milli>(end - shown_).count());
        shown_ = end;
        return;
    }
    if (using_vulkan_) {
        std::string error;
        if (!vulkan_.Render(ImGui::GetDrawData(), settings_.vsync, filter_quads_, filter_count_, FilterParams(), error)) {
            std::cerr << "[video] " << error << "\n";
            ShowError(error);
            quit_ = true;
        }
        if (!quit_ && (ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable) != 0) {
            try {
                ImGui::UpdatePlatformWindows();
                ImGui::RenderPlatformWindowsDefault();
                const int cur_vp = ImGui::GetPlatformIO().Viewports.Size;
                if (cur_vp < vulkan_viewports_) {
                    vulkan_.MarkRebuild();
                }
                vulkan_viewports_ = cur_vp;
            } catch (const std::exception& e) {
                std::cerr << "[video] " << e.what() << "\n";
                ShowError(e.what());
                quit_ = true;
            }
        }
        const Clock::time_point end = Clock::now();
        if (shown_ != Clock::time_point{} && frame_stats_skip_ == 0u)
            frame_stats_.AddPicture(std::chrono::duration<double, std::milli>(end - shown_).count());
        shown_ = end;
        return;
    }
    const ImGuiIO& io = ImGui::GetIO();
    glViewport(0, 0, static_cast<GLsizei>(io.DisplaySize.x * io.DisplayFramebufferScale.x),
        static_cast<GLsizei>(io.DisplaySize.y * io.DisplayFramebufferScale.y));
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());

    if (io.ConfigFlags & ImGuiConfigFlags_ViewportsEnable) {
        SDL_Window* backup_current_window = SDL_GL_GetCurrentWindow();
        SDL_GLContext backup_current_context = SDL_GL_GetCurrentContext();
        ImGui::UpdatePlatformWindows();
        ImGui::RenderPlatformWindowsDefault();
        SDL_GL_MakeCurrent(backup_current_window, backup_current_context);
    }

    if (glFenceSync_ != nullptr) {
        glDeleteSync_(fences_[fence_]); // still there when a second was up
        fences_[fence_] = glFenceSync_(GL_SYNC_GPU_COMMANDS_COMPLETE, 0u);
        fence_ = (fence_ + 1u) % fences_.size();
    }
    const Clock::time_point swap_begin = Clock::now();
    SDL_GL_SwapWindow(window_);
    const Clock::time_point end = Clock::now();
    parts_.swap = std::chrono::duration<double, std::milli>(end - swap_begin).count();
    if (shown_ != Clock::time_point{} && frame_stats_skip_ == 0u) {
        frame_stats_.AddPicture(std::chrono::duration<double, std::milli>(end - shown_).count());
    }
    shown_ = end;
}


void App::UpdateFps() {
    const auto now = Clock::now();
    const double elapsed = std::chrono::duration<double>(now - fps_time_).count();
    if (elapsed >= 1.0) {
        fps_ = static_cast<double>(fps_frames_) / elapsed;
        fps_frames_ = 0;
        fps_time_ = now;
        save_status_ = SaveStatus();
        shown_average_ms_ = frame_count_ != 0u ? frame_sum_ / static_cast<double>(frame_count_) : 0.0;
        shown_longest_ms_ = std::exchange(frame_longest_, 0.0);
        frame_sum_ = 0.0;
        frame_count_ = 0u;
        WarnAboutBiosCalls();
    }
}


void App::Pace(Clock::time_point frame_begin, bool emulated, bool fast) {
    ticked_ = false;
    if (options_.uncapped && emulated) {
        return;
    }
    if (emulated && !fast) {
        // The clock spaces the frames evenly; the sound card's own idea of a second differs a little, so
        // the queue's length bends the spacing to stay where it should be. (The device takes sound in gulps, hence the
        // smoothing. Waiting for the gulps would make frames uneven.) A real sound card needs less than a tenth of a
        // percent. A virtual one can be off by 1%, and a limit below that lets the queue run dry again and again.
        std::chrono::duration<double> length = frame_time_;
        double missing = 0.0; // seconds of sound, from what the queue should hold
        if (audio_stream_ != nullptr && audio_fed_) {
            constexpr double kTarget = static_cast<double>(kAudioQueueTargetBytes) / (kSampleBytes * kSampleRate);
            const int queued_signed = SDL_GetAudioStreamQueued(audio_stream_);
            const double queued = static_cast<double>(queued_signed > 0 ? queued_signed : 0) / (kSampleBytes * kSampleRate);
            missing = queued > 0.0 ? std::clamp(kTarget - queued, 0.0, 0.05) : 0.0; // an empty one starts over, see QueueAudio
            audio_level_ += (queued - audio_level_) * 0.05;
            length *= 1.0 + std::clamp((audio_level_ - kTarget) * 0.5, -0.015, 0.015);
        }
        const Clock::time_point now = Clock::now();
        behind_ = Overloaded() && now > next_frame_ + length;
        next_frame_ += std::chrono::duration_cast<Clock::duration>(length);
        if (next_frame_ < now - std::chrono::milliseconds(50) || next_frame_ > now + std::chrono::milliseconds(50)) {
            // Just started, or fell behind: go on from here instead of rushing after it. Only what the sound queue
            // lost is made up for at once, or the next short delay would find it nearly empty.
            next_frame_ = now - std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(missing));
        }
        const Clock::time_point wake = next_frame_;
        const Away away(*this, wake); // counts from when this should have woken up
        std::this_thread::sleep_until(wake);
        return;
    }
    if (emulated && fast && settings_.fast_forward_speed == 0) {
        return; // unlimited: the batch already filled the frame time
    }
    const auto elapsed = Clock::now() - frame_begin;
    if (elapsed < kFrameTarget) {
        std::this_thread::sleep_for(kFrameTarget - elapsed);
    }
}


std::pair<int, int> App::ContentSize() const {
    if (!ShowingDs()) return {static_cast<int>(texture_width_), static_cast<int>(texture_height_)};
    const bool sideways = Rotation() == 90 || Rotation() == 270;
    const int base_w = Widescreen() ? 341 : kDsWidth;
    const int w = sideways ? kDsScreenHeight : base_w;
    const int h = sideways ? base_w : kDsScreenHeight;
    switch (Layout()) {
    case DsLayout::Horizontal: return {2 * w + settings_.ds_gap, h};
    case DsLayout::Hybrid: return {w + w / 2 + settings_.ds_gap, h};
    case DsLayout::Single: return {w, h};
    default: return {w, 2 * h + settings_.ds_gap};
    }
}


int App::Screens(std::array<SDL_Rect, 2>& src, std::array<SDL_Rect, 2>& dst) {
    int width = 0;
    int height = 0;
    SDL_GetWindowSize(window_, &width, &height);
    const int top = fullscreen_ ? 0 : menu_height_; // in fullscreen the menu opens over the picture
    const int area_height = std::max(1, height - top - StatusBarHeight());
    const auto [content_width, content_height] = ContentSize();
    float scale = std::min(static_cast<float>(width) / static_cast<float>(content_width),
        static_cast<float>(area_height) / static_cast<float>(content_height));
    if (settings_.integer_scaling && scale >= 1.0f) {
        scale = std::floor(scale);
    }
    const int shown_width = static_cast<int>(static_cast<float>(content_width) * scale);
    const int shown_height = static_cast<int>(static_cast<float>(content_height) * scale);
    const int x = (width - shown_width) / 2;
    const int y = top + (area_height - shown_height) / 2;
    return ScreensAtScale(src, dst, x, y, scale);
}


int App::ScreensAtScale(std::array<SDL_Rect, 2>& src, std::array<SDL_Rect, 2>& dst,
                        int x, int y, float scale) const {
    const auto [content_width, content_height] = ContentSize();
    const int shown_width = static_cast<int>(content_width * scale);
    const int shown_height = static_cast<int>(content_height * scale);
    if (!ShowingDs()) {
        src[0] = {0, 0, static_cast<int>(texture_width_), static_cast<int>(texture_height_)};
        dst[0] = {x, y, shown_width, shown_height};
        return 1;
    }
    const bool sideways = Rotation() == 90 || Rotation() == 270;
    const int base_w = Widescreen() ? 341 : kDsWidth;
    const int logical_w = sideways ? kDsScreenHeight : base_w;
    const int logical_h = sideways ? base_w : kDsScreenHeight;
    const int screen_width = static_cast<int>(logical_w * scale);
    const int screen_height = static_cast<int>(logical_h * scale);
    const size_t first = settings_.ds_swap ? 1u : 0u;
    const int sw = static_cast<int>(texture_width_), sh = static_cast<int>(texture_height_ / 2u);
    src[0] = {0, 0, sw, sh};
    src[1] = {0, sh, sw, sh};
    dst = {};
    dst[first] = {x, y, screen_width, screen_height};
    if (Layout() == DsLayout::Single) {
        src[0] = src[first];
        dst[0] = dst[first];
        dst[1] = {};
        return 1;
    }
    if (Layout() == DsLayout::Hybrid) {
        const int small_w = static_cast<int>((logical_w / 2) * scale);
        const int small_h = static_cast<int>((logical_h / 2) * scale);
        dst[1u - first] = {x + shown_width - small_w, y + (shown_height - small_h) / 2, small_w, small_h};
    } else if (Layout() == DsLayout::Horizontal) {
        dst[1u - first] = {x + shown_width - screen_width, y, screen_width, screen_height};
    } else {
        dst[1u - first] = {x, y + shown_height - screen_height, screen_width, screen_height};
    }
    return 2;
}


void App::ResizeWindow() {
    if (fullscreen_) {
        resize_pending_ = true;
        return;
    }
    // "3x" is as large on a 4K screen at 200% as on an old one, and still a whole multiple.
    const int points = session_ ? Scale() : std::max(2, Scale()); // the start page needs some room
    const int scale = std::max(1, static_cast<int>(std::round(static_cast<float>(points) * ui_scale_)));
    const auto [width, height] = ContentSize();
    int window_width = width * scale;
    int window_height = height * scale + menu_height_ + StatusBarHeight();
    SDL_Rect screen{};
    if (!options_.hidden && SDL_GetDisplayUsableBounds(SDL_GetDisplayForWindow(window_), &screen)) {
        int top = 0, left = 0, bottom = 0, right = 0; // all stay 0 where the system does not say
        SDL_GetWindowBordersSize(window_, &top, &left, &bottom, &right);
        window_width = std::clamp(window_width, 1, std::max(1, screen.w - left - right));
        window_height = std::clamp(window_height, 1, std::max(1, screen.h - top - bottom));
    }
    SDL_SetWindowSize(window_, window_width, window_height);
}


void App::ToggleFullscreen() {
    if (!fullscreen_) {
        SDL_GetWindowPosition(window_, &windowed_.x, &windowed_.y);
        resize_pending_ = false;
    }
    if (!SDL_SetWindowFullscreen(window_, !fullscreen_)) {
        ShowNotice(std::string("Could not change to or from fullscreen: ") + SDL_GetError());
        return;
    }
    fullscreen_ = !fullscreen_;
    if (!fullscreen_ && resize_pending_) {
        ResizeWindow(); // otherwise SDL puts back the size the window had, also one made by hand
    }
}


void App::SaveScreenshot() {
    if (!session_ || !have_frame_) {
        return;
    }
    const int scale = Scale();
    const auto [content_width, content_height] = ContentSize();
    const int width = content_width * scale, height = content_height * scale;
    std::vector<uint32_t> pixels(size_t(width) * height, 0xFF000000u);
    std::array<SDL_Rect, 2> src{}, dst{};
    const int count = ScreensAtScale(src, dst, 0, 0, static_cast<float>(scale));
    const int rotation = ShowingDs() ? Rotation() : 0;
    const auto params = FilterParams();
    const bool pending_upload = params.lcd_ghosting && picture_ != uploaded_picture_;
    const auto& previous = pending_upload ? uploaded_picture_ : previous_picture_;
    const bool blend = !new_shape_ && (pending_upload || has_prev_);
    for (int i = 0; i < count; ++i) {
        const auto& rect = dst[i];
        if (!VideoSoftware::PaintScreen(picture_, previous, texture_width_, texture_height_, blend,
                                       {src[i], rect, rotation}, params,
                                       pixels.data() + size_t(rect.y) * width + rect.x, width)) {
            ShowError(std::string("Screenshot failed: ") + SDL_GetError());
            return;
        }
    }
    const std::string stamp = LocalTime(static_cast<int64_t>(std::time(nullptr)), "%Y%m%d-%H%M%S");
    const std::filesystem::path path = NewOutputFile("screenshots", GameName() + "-" + stamp, ".bmp");
    SDL_Surface* source = SDL_CreateSurfaceFrom(width, height, SDL_PIXELFORMAT_ABGR8888, pixels.data(), width * 4);
    SDL_Surface* rgb = source ? SDL_ConvertSurface(source, SDL_PIXELFORMAT_RGB24) : nullptr;
    const bool saved = rgb && SDL_SaveBMP(rgb, path.u8string().c_str());
    SDL_DestroySurface(rgb);
    SDL_DestroySurface(source);
    if (saved) {
        ShowStatus("Saved " + ShortPath(path));
    } else {
        ShowError(std::string("Screenshot failed: ") + SDL_GetError());
    }
}


void App::DumpMemory(const MemoryRegion& region) {
    if (!session_) {
        return;
    }
    std::vector<char> bytes(region.size);
    for (uint32_t i = 0; i < region.size; ++i) {
        bytes[i] = static_cast<char>(ReadMemory(region, i).value_or(0u));
    }
    std::string name = Lower(region.name);
    std::replace(name.begin(), name.end(), ' ', '-');
    const std::filesystem::path path = OutputFile("dumps", GameName() + "-" + name + ".bin");
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    output.flush();
    if (output.fail()) {
        ShowError("Could not write " + path.u8string());
        return;
    }
    char base[16];
    std::snprintf(base, sizeof(base), "%08X", region.base);
    ShowStatus("Dumped " + std::string(region.name) + " (" + base + ") to " + ShortPath(path));
}

} // namespace emugbds::frontend
