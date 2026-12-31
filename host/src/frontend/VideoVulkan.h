#pragma once
#include "VideoFilterGl.h"
#include "imgui.h"
#include <memory>
#include <string>

namespace emugbds::frontend {
// Vulkan entry points come exclusively from SDL's system Vulkan loader.
class VideoVulkan {
  public:
    VideoVulkan();
    ~VideoVulkan();
    bool Init(SDL_Window* window, std::string& error);
    bool InitGui(std::string& error);
    void Shutdown();
    void NewFrame();
    void RebuildFonts();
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
