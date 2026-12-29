#include "AppWindow.h"

#include <ctime>

namespace emugbds::frontend {
namespace {

constexpr int64_t kDay = 24 * 60 * 60;

const char* IntervalName(int days) { return days == 1 ? "Every day" : days == 7 ? "Every week" : "Every month"; }

} // namespace

std::filesystem::path App::InstallFolder() const {
    const std::filesystem::path base = BasePath();
    return base.has_filename() ? base : base.parent_path(); // SDL's base path ends with a separator
}


// Once per frame. Nothing here starts, shows or restarts anything while a game is open.
void App::TickUpdates() {
    if (update_work_ && update_work_->finished) {
        FinishUpdateWork();
    }
    if (session_) {
        update_restart_ = false; // the player went on to something else: the notification asks again afterwards
        if (update_work_ && !update_by_hand_) {
            StopUpdateWork();
            update_looked_ = update_stage_ != UpdateStage::Checking; // again once the game is closed
            update_stage_ = update_stage_ == UpdateStage::Checking ? UpdateStage::Idle : UpdateStage::Available;
            update_card_ = update_stage_ == UpdateStage::Available;
        }
        return;
    }
    if (update_stage_ == UpdateStage::Ready && update_restart_) {
        InstallUpdate();
    }
    const int64_t since = static_cast<int64_t>(std::time(nullptr)) - settings_.update_checked;
    if (!update_looked_ && settings_.update_check && update_stage_ == UpdateStage::Idle && !update_source_.public_keys.empty() && !options_.hidden &&
        options_.frame_limit == 0u && (since < 0 || since >= settings_.update_days * kDay)) {
        CheckForUpdates(false);
    }
}


void App::CheckForUpdates(bool by_hand) {
    StopUpdateWork();
    update_looked_ = true;
    update_by_hand_ = by_hand;
    update_stage_ = UpdateStage::Checking;
    update_card_ = false;
    update_message_.clear();
    update_work_ = std::make_shared<UpdateWork>();
    std::thread([work = update_work_, source = update_source_, prereleases = settings_.update_prereleases, seen = settings_.update_seen] {
        work->check = update::Check(source, prereleases, seen, work->progress);
        work->finished = true;
    }).detach();
}


void App::DownloadUpdate(bool by_hand) {
    StopUpdateWork();
    update_by_hand_ = by_hand;
    update_restart_ = by_hand;
    update_stage_ = UpdateStage::Downloading;
    update_message_.clear();
    update_work_ = std::make_shared<UpdateWork>();
    std::thread([work = update_work_, source = update_source_, found = update_, install = InstallFolder()] {
        work->downloaded = update::Download(source, found, install, work->progress, work->error);
        work->finished = true;
    }).detach();
}


void App::StopUpdateWork() {
    if (update_work_) {
        update_work_->progress.cancel = true;
        update_work_.reset(); // the thread keeps its own share until it notices
    }
}


void App::FinishUpdateWork() {
    const std::shared_ptr<UpdateWork> work = std::exchange(update_work_, nullptr);
    if (update_stage_ == UpdateStage::Downloading) {
        update_stage_ = work->downloaded ? UpdateStage::Ready : UpdateStage::Available;
        update_failed_ = !work->downloaded;
        update_message_ = work->error;
        update_card_ = true;
        if (!work->downloaded) {
            update_restart_ = false;
            std::cerr << "[update] " << work->error << "\n";
        }
        return;
    }
    update_ = std::move(work->check);
    update_stage_ = UpdateStage::Idle;
    update_failed_ = update_.found == update::Found::Unreachable || update_.found == update::Found::Refused;
    if (update_failed_) {
        // Being offline is not worth a word, unless the player asked. It is tried again at the next start.
        update_message_ = update_by_hand_ ? "Could not check for updates. " + update_.error : std::string();
        if (update_by_hand_ || update_.found == update::Found::Refused) {
            std::cerr << "[update] " << update_.error << "\n";
        }
        return;
    }
    settings_.update_checked = static_cast<int64_t>(std::time(nullptr));
    settings_.update_seen = std::max(settings_.update_seen, update_.seen);
    SaveSettings();
    if (update_.found == update::Found::Nothing) {
        update_message_ = "No newer version was found.";
        return;
    }
    update_stage_ = UpdateStage::Available;
    if (!update_by_hand_ && update_.manifest.version == settings_.update_skip) {
        return; // the Settings window still has it
    }
    if (settings_.update_download && !update_by_hand_) {
        DownloadUpdate(false);
    } else {
        update_card_ = true;
    }
}


void App::InstallUpdate() {
    update_restart_ = false;
    std::string error;
    if (update::OtherWindows(InstallFolder())) {
        ShowError("Close the other emuGBDS windows first, then install the update.");
    } else if (!update::StartHelper(InstallFolder(), error)) {
        ShowError(error);
    } else {
        update_stage_ = UpdateStage::Installing;
        quit_ = true;
    }
}


void App::DrawUpdateButtons(bool card) {
    if (update_stage_ == UpdateStage::Downloading) {
        const uint64_t done = update_work_ ? update_work_->progress.done.load() : 0u;
        const float part = static_cast<float>(static_cast<double>(done) / static_cast<double>(update_.manifest.size));
        const std::string text = std::to_string(done / 1024u) + " of " + std::to_string(update_.manifest.size / 1024u) + " KB";
        ImGui::ProgressBar(part, ImVec2(card ? -1.0f : Px(300.0f), 0.0f), text.c_str());
        if (ImGui::Button("Cancel")) {
            StopUpdateWork();
            update_stage_ = UpdateStage::Available;
            update_restart_ = false;
        }
    } else if (update_stage_ == UpdateStage::Ready || update_stage_ == UpdateStage::Available) {
        const bool ready = update_stage_ == UpdateStage::Ready;
        ImGui::BeginDisabled(session_ != nullptr);
        if (PrimaryButton(ready ? "Install & Restart" : "Download & Restart") || (options_.accept_update && !update_failed_)) {
            if (ready) {
                InstallUpdate();
            } else {
                DownloadUpdate(true);
            }
        }
        ImGui::EndDisabled();
    }
    ImGui::SameLine();
    if (ImGui::Button("Release Notes") && !OpenWebPage(update_source_.releases_url + "/tag/v" + update_.manifest.version)) {
        ShowError("The browser could not be opened.");
    }
}


void App::DrawUpdateCard() {
    if (!update_card_ || session_ || update_stage_ == UpdateStage::Installing) {
        return;
    }
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float margin = Px(10.0f);
    const float width = std::min(Px(350.0f), viewport->Size.x - 2.0f * margin);
    ImGui::SetNextWindowPos(ImVec2(viewport->Pos.x + viewport->Size.x - margin, viewport->Pos.y + viewport->Size.y - static_cast<float>(StatusBarHeight()) - margin),
        ImGuiCond_Always, ImVec2(1.0f, 1.0f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(width, 0.0f), ImVec2(width, viewport->Size.y - 2.0f * margin));
    ImGui::SetNextWindowViewport(viewport->ID);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImGui::GetStyleColorVec4(ImGuiCol_PopupBg));
    ImGui::Begin("##update", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing);
    if (logo_ != 0u) {
        ImGui::Image(static_cast<ImTextureID>(static_cast<intptr_t>(logo_)), ImVec2(Px(40.0f), Px(40.0f)));
        ImGui::SameLine();
    }
    ImGui::BeginGroup();
    ImGui::Text("emuGBDS %s is %s", update_.manifest.version.c_str(), update_stage_ == UpdateStage::Ready ? "ready to install" : "available");
    ImGui::TextDisabled("You have %s", update_source_.version.c_str());
    ImGui::EndGroup();
    if (!update_.manifest.notes.empty()) {
        const float inside = ImGui::GetContentRegionAvail().x;
        const float text = ImGui::CalcTextSize(update_.manifest.notes.c_str(), nullptr, false, inside - ImGui::GetStyle().ScrollbarSize).y;
        const float lines = viewport->Size.y < Px(700.0f) ? 2.0f : 6.0f; // clear of the start page's button in a small window
        ImGui::BeginChild("##notes", ImVec2(0.0f, std::min(text, lines * ImGui::GetTextLineHeight()) + Px(2.0f)), ImGuiChildFlags_NavFlattened);
        ImGui::TextWrapped("%s", update_.manifest.notes.c_str());
        ImGui::EndChild();
    }
    if (update_failed_ && !update_message_.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ErrorColor());
        ImGui::TextWrapped("%s", update_message_.c_str());
        ImGui::PopStyleColor();
    }
    DrawUpdateButtons(true);
    if (update_stage_ != UpdateStage::Downloading) {
        if (ImGui::Button("Remind Me Later")) {
            update_card_ = false; // until it is time to look again
        }
        ImGui::SameLine();
        if (ImGui::Button("Skip Version")) {
            update_card_ = false;
            settings_.update_skip = update_.manifest.version;
            SaveSettings();
        }
    }
    ImGui::End();
    ImGui::PopStyleColor();
}


void App::DrawUpdateSettings() {
    ImGui::SeparatorText("Updates");
    if (update_source_.public_keys.empty()) {
        ImGui::TextWrapped("This build cannot update itself. New versions are on the project's release page.");
        return;
    }
    if (ImGui::Checkbox("Check for updates", &settings_.update_check)) {
        if (!settings_.update_check && !update_by_hand_ &&
            (update_stage_ == UpdateStage::Checking || update_stage_ == UpdateStage::Downloading)) {
            StopUpdateWork();
            update_stage_ = UpdateStage::Idle;
            update_card_ = false;
            update_restart_ = false;
            update_message_.clear();
        }
        SaveSettings();
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!settings_.update_check);
    ImGui::SetNextItemWidth(Px(130.0f));
    if (ImGui::BeginCombo("##update_days", IntervalName(settings_.update_days))) {
        for (const int days : Settings::kUpdateDays) {
            if (ImGui::Selectable(IntervalName(days), settings_.update_days == days)) {
                settings_.update_days = days;
                SaveSettings();
            }
        }
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    ImGui::TextDisabled("On the start page, never during a game. GitHub sees your IP address, as any website does; no games or settings are sent.");
    if (ImGui::Checkbox("Include prereleases", &settings_.update_prereleases)) {
        if (update_stage_ != UpdateStage::Installing) { // what was found may not be wanted any more
            StopUpdateWork();
            update_stage_ = UpdateStage::Idle;
            update_card_ = false;
            update_message_.clear();
        }
        SaveSettings();
    }
    ImGui::BeginDisabled(!settings_.update_check);
    if (ImGui::Checkbox("Download updates automatically (installing always asks)", &settings_.update_download)) {
        SaveSettings();
    }
    ImGui::EndDisabled();

    if (update_stage_ == UpdateStage::Idle || update_stage_ == UpdateStage::Checking) {
        ImGui::BeginDisabled(session_ != nullptr || update_stage_ == UpdateStage::Checking);
        if (ImGui::Button(update_stage_ == UpdateStage::Checking ? "Checking...###look" : "Check Now###look")) {
            CheckForUpdates(true);
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Release Notes") && !OpenWebPage(update_source_.releases_url + "/tag/v" + update_source_.version)) {
            ShowError("The browser could not be opened.");
        }
    } else {
        ImGui::Text("emuGBDS %s is %s. You have %s.", update_.manifest.version.c_str(),
            update_stage_ == UpdateStage::Ready ? "ready to install" : "available", update_source_.version.c_str());
        DrawUpdateButtons(false);
    }
    if (!update_message_.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, update_failed_ ? ErrorColor() : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        ImGui::TextWrapped("%s", update_message_.c_str());
        ImGui::PopStyleColor();
    }
    if (session_) {
        ImGui::TextDisabled("Close the game to update.");
    }
}

} // namespace emugbds::frontend
