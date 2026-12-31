#include "FileBrowser.h"

#include "Theme.h"
#include "emugbds/frontend/Text.h"

#include "imgui.h"

#include <algorithm>
#include <cstring>
#include <system_error>

namespace emugbds::frontend {

void FileBrowser::Open(std::string title, const std::filesystem::path& directory, std::vector<std::string> extensions) {
    title_ = std::move(title);
    extensions_ = std::move(extensions);
    std::error_code error;
    const bool usable = !directory.empty() && std::filesystem::is_directory(directory, error);
    ChangeDirectory(usable ? directory : std::filesystem::current_path(error));
    open_requested_ = true;
}


void FileBrowser::ChangeDirectory(const std::filesystem::path& directory) {
    std::error_code error;
    std::filesystem::path resolved = std::filesystem::weakly_canonical(directory, error);
    if (error) {
        resolved = directory;
    }
    entries_.clear();
    list_error_.clear();
    selected_ = -1;
    directory_ = resolved;
    std::filesystem::directory_iterator it(resolved, std::filesystem::directory_options::skip_permission_denied, error);
    if (error) {
        list_error_ = "Cannot open folder: " + error.message();
    }
    for (; !error && it != std::filesystem::directory_iterator(); it.increment(error)) {
        std::error_code type_error;
        const bool folder = it->is_directory(type_error);
        const std::string extension = Lower(it->path().extension().u8string());
        if (!folder && !extensions_.empty() &&
            std::find(extensions_.begin(), extensions_.end(), extension) == extensions_.end()) {
            continue;
        }
        entries_.push_back({it->path().filename().u8string(), folder});
    }
    std::sort(entries_.begin(), entries_.end(), [](const Entry& a, const Entry& b) {
        if (a.folder != b.folder) {
            return a.folder;
        }
        return Lower(a.name) < Lower(b.name);
    });
    const std::string text = resolved.u8string();
    std::strncpy(path_box_, text.c_str(), sizeof(path_box_) - 1u);
    path_box_[sizeof(path_box_) - 1u] = '\0';
}


void PrepareDialogWindow(const ImVec2& default_size) {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const bool viewports = (ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable) != 0;
    ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (default_size.x > 0.0f || default_size.y > 0.0f) {
        // Never larger than the screen, whatever its scale. With one viewport the dialog lives inside the window.
        ImVec2 room = viewport->WorkSize;
        if (ImGuiPlatformIO& platform = ImGui::GetPlatformIO(); platform.Monitors.Size > 0 && viewports) {
            const ImVec2 center = viewport->GetCenter();
            room = platform.Monitors[0].WorkSize;
            for (const ImGuiPlatformMonitor& monitor : platform.Monitors) {
                if (center.x >= monitor.MainPos.x && center.x < monitor.MainPos.x + monitor.MainSize.x &&
                    center.y >= monitor.MainPos.y && center.y < monitor.MainPos.y + monitor.MainSize.y) {
                    room = monitor.WorkSize;
                    break;
                }
            }
        }
        ImGui::SetNextWindowSize(ImVec2(std::min(Px(default_size.x), room.x), std::min(Px(default_size.y), room.y)), ImGuiCond_Appearing);
    }
}


bool FileBrowser::Draw(std::filesystem::path& chosen) {
    if (open_requested_) {
        ImGui::OpenPopup(title_.c_str());
        open_requested_ = false;
        open_ = true;
    }
    if (!open_) {
        return false;
    }
    PrepareDialogWindow(ImVec2(560.0f, 420.0f));
    if (!ImGui::BeginPopupModal(title_.c_str(), &open_)) {
        open_ = false;
        return false;
    }

    bool picked = false;
    std::filesystem::path next_directory;
    if (ImGui::Button("Up")) {
        next_directory = directory_.has_relative_path() ? directory_.parent_path() : directory_; // "D:\" stays put
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::InputText("##path", path_box_, sizeof(path_box_), ImGuiInputTextFlags_EnterReturnsTrue)) {
        const std::filesystem::path typed = std::filesystem::u8path(path_box_);
        std::error_code error;
        if (std::filesystem::is_regular_file(typed, error)) {
            chosen = typed;
            picked = true;
        } else {
            next_directory = typed;
        }
    }
    if (!list_error_.empty()) {
        ImGui::TextColored(ErrorColor(), "%s", list_error_.c_str());
    }

    const float footer = ImGui::GetFrameHeightWithSpacing();
    if (ImGui::BeginChild("##entries", ImVec2(0.0f, -footer), ImGuiChildFlags_Borders)) {
        for (int i = 0; i < static_cast<int>(entries_.size()); ++i) {
            const Entry& entry = entries_[static_cast<size_t>(i)];
            const std::string label = (entry.folder ? "[folder] " : "") + entry.name;
            ImGui::PushID(i);
            if (ImGui::Selectable(label.c_str(), selected_ == i, ImGuiSelectableFlags_AllowDoubleClick)) {
                selected_ = i;
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) || !ImGui::IsMouseReleased(ImGuiMouseButton_Left)) { // or Enter
                    if (entry.folder) {
                        next_directory = directory_ / std::filesystem::u8path(entry.name);
                    } else {
                        chosen = directory_ / std::filesystem::u8path(entry.name);
                        picked = true;
                    }
                }
            }
            ImGui::PopID();
        }
    }
    ImGui::EndChild();

    const bool file_selected = selected_ >= 0 && !entries_[static_cast<size_t>(selected_)].folder;
    ImGui::BeginDisabled(!file_selected);
    if (ImGui::Button("Open") && file_selected) {
        chosen = directory_ / std::filesystem::u8path(entries_[static_cast<size_t>(selected_)].name);
        picked = true;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        open_ = false;
    }

    if (picked) {
        open_ = false;
    }
    if (!open_) {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
    if (!picked && !next_directory.empty()) {
        ChangeDirectory(next_directory);
    }
    return picked;
}

} // namespace emugbds::frontend
