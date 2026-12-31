#pragma once
#include "VideoFilterGl.h"
#include "imgui.h"
#include <memory>
#include <string>
#include <vector>

namespace emugbds::frontend {
// Vulkan entry points come exclusively from SDL's system Vulkan loader.
class VideoVulkan {
  public:
    VideoVulkan();
    ~VideoVulkan();
    struct Device { std::string name; std::string type; };
    static std::vector<Device> DetectDevices();
    bool Init(SDL_Window* window, std::string& error, const std::string& preferred = {});
    bool InitGui(std::string& error);
    void Shutdown();
    void NewFrame();
    void RebuildFonts();
    void MarkRebuild();
    bool Render(ImDrawData* data, VsyncMode vsync, const std::array<ScreenQuad, 2>& quads, int count,
                const FilterUniforms& params, std::string& error);
    void Upload(uint32_t width, uint32_t height, const uint32_t* pixels, bool reset);
    ImTextureID CreateTexture(uint32_t width, uint32_t height, const void* pixels);
    void DeleteTexture(ImTextureID id);
    const std::string& gpu() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace emugbds::frontend
