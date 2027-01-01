#include "AppWindow.h"
#include "emugbds/core/HostPerformance.h"

#include <future>

namespace emugbds::frontend {

// When any device comes or goes, SDL lists all of them again, asking each for its name. That takes 40 ms on a fast
// PC and longer when they have to wake up first, so it happens on this thread and not between two frames.
bool App::StartPads(std::string& error) {
    std::promise<std::string> ready;
    std::future<std::string> problem = ready.get_future();
    pads_thread_ = std::thread([this, &ready] { WatchPads(ready); });
    error = problem.get();
    if (error.empty()) {
        return true;
    }
    pads_thread_.join();
    return false;
}


void App::WatchPads(std::promise<std::string>& ready) {
    // The windows that Windows tells about devices belong to the thread that starts this.
    const bool started = SDL_InitSubSystem(SDL_INIT_GAMEPAD);
    ready.set_value(started ? "" : SDL_GetError()); // gone from here on
    if (!started) {
        return;
    }
    std::unique_lock<std::mutex> lock(pads_mutex_);
    while (!pads_quit_) {
        // With no gamepad in use nobody asks, and looking for a new one twice a second is enough.
        pads_wake_.wait_for(lock, std::chrono::milliseconds(500), [this] { return pads_asked_ || pads_quit_; });
        lock.unlock();
        PumpThreadMessages();
        SDL_UpdateJoysticks();
        lock.lock();
        pads_asked_ = false;
        pads_wake_.notify_all();
    }
    lock.unlock();
    SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
}


void App::AskPads() {
    if (!pad_) {
        return;
    }
    std::unique_lock<std::mutex> lock(pads_mutex_);
    pads_asked_ = true;
    pads_wake_.notify_all();
    // Usually a few microseconds. If it is listing devices, this frame goes on with what was held before.
    pads_wake_.wait_for(lock, std::chrono::milliseconds(2), [this] { return !pads_asked_; });
}


bool App::MayCover() const {
    // last_frame_: the frame before was one at normal speed, so next_frame_ means something.
    return session_ && !paused_ && !step_ && !quit_ && !FastForward() && !options_.uncapped && options_.frame_limit == 0u &&
        last_frame_ != Clock::time_point{} && !in_size_move_.load(std::memory_order_relaxed);
}


// Windows or the graphics driver can keep the window's thread for hundreds of milliseconds, and a busy PC may wake it
// late. The game and its sound need neither, so meanwhile they run here, on the schedule they had.
void App::CoverStalls() {
    using std::chrono::milliseconds;
    constexpr auto kLook = milliseconds(10); // while a frame is late
    constexpr auto kPatience = milliseconds(12); // far more than an ordinary visit takes, and well within the sound queue
    core::PreferPerformanceCores();
    SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_HIGH); // asleep unless a frame is late, and then in as much of a hurry
    std::unique_lock<std::mutex> lock(game_mutex_, std::defer_lock);
    Clock::rep late = 0; // the frame the alarm went off in
    while (!cover_quit_) {
        if (!ahead_ || frame_begin_ != late) {
            cover_alarm_.Wait(); // every frame puts it off, so this thread sleeps on as long as they come in time
            late = frame_begin_;
        } else {
            std::this_thread::sleep_for(kLook);
        }
        const Clock::rep since = away_since_;
        if (since == 0 || Clock::now() - Clock::time_point(Clock::duration(since)) < kPatience) {
            continue;
        }
        lock.lock();
        for (int covered = 0; away_since_ == since && MayCover();) {
            const Clock::time_point due = next_frame_ + (ticked_ ? std::chrono::duration_cast<Clock::duration>(frame_time_) : Clock::duration(0));
            if (covered == kMostCovered) {
                // Nobody can see or steer: better a pause than a game that plays on alone.
                underruns_ += audio_fed_ ? 1u : 0u;
                FadeOutAudio();
                break;
            }
            if (Clock::now() < due) {
                lock.unlock();
                std::this_thread::sleep_until(due);
                lock.lock();
                continue;
            }
            next_frame_ = due;
            ticked_ = true;
            SetUnseen(true);
            if (!TickOnce(true)) {
                break;
            }
            ++covered;
            ++covered_;
        }
        lock.unlock();
        while (away_since_ == since && !cover_quit_) {
            std::this_thread::sleep_for(kLook);
        }
    }
}


void App::StopThreads() {
    if (cover_thread_.joinable()) {
        cover_quit_ = true;
        cover_alarm_.Set(std::chrono::milliseconds(0));
        game_lock_.unlock();
        cover_thread_.join();
        game_lock_.lock();
        cover_quit_ = false;
    }
    if (pads_thread_.joinable()) {
        {
            const std::lock_guard<std::mutex> lock(pads_mutex_);
            pads_quit_ = true;
        }
        pads_wake_.notify_all();
        pads_thread_.join();
        pads_quit_ = false;
    }
}

} // namespace emugbds::frontend
