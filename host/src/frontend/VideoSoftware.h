#pragma once
#include "VideoFilterGl.h"
#include <vector>

namespace emugbds::frontend {
// CPU post-processing into a streaming texture, using only statically linked SDL.
class VideoSoftware {
  public:
    ~VideoSoftware() { Shutdown(); }
    bool Init(SDL_Window* window);
    void Shutdown();
    SDL_Renderer* renderer() const { return renderer_; }
    bool Draw(const std::vector<uint32_t>& picture, const std::vector<uint32_t>& previous, uint32_t width,
              uint32_t height, bool blend, const std::array<ScreenQuad, 2>& quads, int count,
              const FilterUniforms& params);

    // Paint one screen into a buffer starting at the destination rectangle's top-left pixel.
    static bool PaintScreen(const std::vector<uint32_t>& picture, const std::vector<uint32_t>& previous,
                            uint32_t width, uint32_t height, bool blend, const ScreenQuad& quad,
                            const FilterUniforms& params, uint32_t* pixels, size_t stride);

  private:
    SDL_Renderer* renderer_ = nullptr;
    SDL_Texture* texture_ = nullptr;
    int width_ = 0, height_ = 0;
    std::vector<uint32_t> pixels_;
};
} // namespace emugbds::frontend
