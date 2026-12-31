#include "AppWindow.h"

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
    if (result.status == runtime::TickStatus::Transitioned) {
        became_gba_ = true; // the window's thread does the rest: CoverStalls ticks as well
        FadeOutAudio();
    }
    if (queue_audio && audio_stream_ != nullptr) {
        runtime::OutputBundle output{};
        session_->kernel().PollOutputs(output);
        if (output.audio.has_value()) {
            QueueAudio(*output.audio);
        }
    }
    return options_.frame_limit == 0u || executed_frames_ < options_.frame_limit;
}


void App::StretchAudio(uint32_t queued) {
    // Less than 2% is jitter, or one late frame, which the queue is there for.
    const bool draining = slow_work_ > 1.2 && queued < kAudioQueueTargetBytes;
    if ((!draining && (!Overloaded() || frame_ratio_ < 1.02)) || audio_tail_.size() < 2u) {
        return;
    }
    const size_t pairs = audio_tail_.size() / 2u;
    // Measure before adding this chunk. Recover a quarter of the missing samples per frame,
    // and ease off when the PC speeds up before the smoothed frame time catches up.
    const double missing = (static_cast<double>(kAudioQueueTargetBytes) - queued) / kSampleBytes;
    const double speed = draining ? std::max(frame_ratio_, slow_work_) : frame_ratio_;
    const double ratio = std::clamp(speed + missing * 0.25 / static_cast<double>(pairs), 1.0, 4.0);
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
    frame_time_ = std::chrono::duration<double>(static_cast<double>(pairs) / kSampleRate);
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


void App::UploadPicture() {
    const GLsizei width = static_cast<GLsizei>(texture_width_);
    const GLsizei height = static_cast<GLsizei>(texture_height_);
    glBindTexture(GL_TEXTURE_2D, texture_);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    if (std::exchange(new_shape_, false)) {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, picture_.data());
    } else {
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, picture_.data());
    }
    glBindTexture(GL_TEXTURE_2D, 0);
}


bool App::InterfaceChanged() {
    const ImDrawData& data = *ImGui::GetDrawData();
    interface_now_.clear();
    const auto add = [this](const void* bytes, size_t size) {
        const auto* first = static_cast<const unsigned char*>(bytes);
        interface_now_.insert(interface_now_.end(), first, first + size);
    };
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
    if (glFenceSync_ == nullptr) {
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
    if (session_ && have_frame_) {
        std::array<SDL_Rect, 2> src{};
        std::array<SDL_Rect, 2> dst{};
        const int count = Screens(src, dst);
        ImGuiViewport* viewport = ImGui::GetMainViewport();
        ImDrawList* draw_list = ImGui::GetBackgroundDrawList(viewport);
        const ImTextureID tex_id = static_cast<ImTextureID>(static_cast<intptr_t>(texture_));
        const float inv_w = 1.0f / static_cast<float>(texture_width_);
        const float inv_h = 1.0f / static_cast<float>(texture_height_);
        for (int i = 0; i < count; ++i) {
            const SDL_Rect& s = src[static_cast<size_t>(i)];
            const SDL_Rect& d = dst[static_cast<size_t>(i)];
            const ImVec2 p_min(viewport->Pos.x + static_cast<float>(d.x),
                               viewport->Pos.y + static_cast<float>(d.y));
            const ImVec2 p_max(p_min.x + static_cast<float>(d.w),
                               p_min.y + static_cast<float>(d.h));
            const ImVec2 uv0(static_cast<float>(s.x) * inv_w,
                             static_cast<float>(s.y) * inv_h);
            const ImVec2 uv1(static_cast<float>(s.x + s.w) * inv_w,
                             static_cast<float>(s.y + s.h) * inv_h);
            draw_list->AddImage(tex_id, p_min, p_max, uv0, uv1);
        }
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
    if (!InterfaceChanged() && !new_picture && behind_ && !show_slots_ && now - presented_ < std::chrono::seconds(1) &&
        ImGui::GetPlatformIO().Viewports.Size <= 1) {
        shown_ = now; // as good as drawn
        return;
    }
    presented_ = now;
    const Away away(*this); // any of the calls below may wait for the driver
    if (new_picture) {
        UploadPicture();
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
    const int gap = ShowingDs() ? settings_.ds_gap : 0;
    if (ShowingDs() && Layout() == DsLayout::Horizontal) {
        return {2 * kDsWidth + gap, kDsScreenHeight};
    }
    return {static_cast<int>(texture_width_), static_cast<int>(texture_height_) + gap};
}


int App::Screens(std::array<SDL_Rect, 2>& src, std::array<SDL_Rect, 2>& dst) {
    int width = 0;
    int height = 0;
    SDL_GetWindowSize(window_, &width, &height);
    const int top = fullscreen_ ? 0 : menu_height_; // in fullscreen the menu opens over the picture
    const int area_height = std::max(1, height - top - StatusBarHeight());
    const bool ds = ShowingDs();
    const bool side_by_side = ds && Layout() == DsLayout::Horizontal;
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
    if (!ds) {
        src[0] = {0, 0, static_cast<int>(texture_width_), static_cast<int>(texture_height_)};
        dst[0] = {x, y, shown_width, shown_height};
        return 1;
    }
    const int screen_width = static_cast<int>(static_cast<float>(kDsWidth) * scale);
    const int screen_height = static_cast<int>(static_cast<float>(kDsScreenHeight) * scale);
    const size_t first = settings_.ds_swap ? 1u : 0u;
    src[0] = {0, 0, kDsWidth, kDsScreenHeight};
    src[1] = {0, kDsScreenHeight, kDsWidth, kDsScreenHeight};
    dst[first] = {x, y, screen_width, screen_height};
    dst[1u - first] = side_by_side ? SDL_Rect{x + shown_width - screen_width, y, screen_width, screen_height}
                                   : SDL_Rect{x, y + shown_height - screen_height, screen_width, screen_height};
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
    SDL_SetWindowSize(window_, width * scale, height * scale + menu_height_ + StatusBarHeight());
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
    runtime::OutputBundle output{};
    session_->kernel().PollOutputs(output);
    if (!output.video.has_value() || output.video->pixels == nullptr) {
        return;
    }
    const runtime::VideoFrame& frame = *output.video;
    const std::string stamp = LocalTime(static_cast<int64_t>(std::time(nullptr)), "%Y%m%d-%H%M%S");
    const std::filesystem::path path = NewOutputFile("screenshots", GameName() + "-" + stamp, ".bmp");
    SDL_Surface* source = SDL_CreateSurfaceFrom(static_cast<int>(frame.width), static_cast<int>(frame.height),
        SDL_PIXELFORMAT_ABGR8888, const_cast<uint32_t*>(frame.pixels), static_cast<int>(frame.width * 4u));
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
