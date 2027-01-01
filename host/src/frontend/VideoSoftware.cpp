// Original CPU filter implementation based on this project's filter definitions and SDL3's public API.
#include "VideoSoftware.h"
#include <algorithm>
#include <cmath>

namespace emugbds::frontend {
namespace {
using Color = std::array<float, 3>;
Color Mix(Color a, Color b, float t) {
    for (int c = 0; c < 3; ++c)
        a[c] += (b[c] - a[c]) * t;
    return a;
}
float Smooth(float end, float x) {
    x = std::clamp(x / end, 0.0f, 1.0f);
    return x * x * (3 - 2 * x);
}
bool Similar(Color a, Color b) { return std::abs(a[0] - b[0]) + std::abs(a[1] - b[1]) + std::abs(a[2] - b[2]) < 0.14f; }
} // namespace
bool VideoSoftware::Init(SDL_Window* window) {
    renderer_ = SDL_CreateRenderer(window, "software");
    return renderer_ != nullptr;
}
void VideoSoftware::Shutdown() {
    SDL_DestroyTexture(texture_);
    texture_ = nullptr;
    SDL_DestroyRenderer(renderer_);
    renderer_ = nullptr;
    pixels_.clear();
    width_ = height_ = 0;
}
bool VideoSoftware::Draw(const std::vector<uint32_t>& picture, const std::vector<uint32_t>& previous, uint32_t width,
                         uint32_t height, bool blend, const std::array<ScreenQuad, 2>& quads, int count,
                         const FilterUniforms& p) {
    for (int screen = 0; screen < count; ++screen) {
        const auto& q = quads[screen];
        if (q.dst.w <= 0 || q.dst.h <= 0)
            continue;
        if (width_ != q.dst.w || height_ != q.dst.h || !texture_) {
            SDL_DestroyTexture(texture_);
            texture_ =
                SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STREAMING, q.dst.w, q.dst.h);
            if (!texture_)
                return false;
            width_ = q.dst.w;
            height_ = q.dst.h;
            SDL_SetTextureScaleMode(texture_, SDL_SCALEMODE_NEAREST);
            pixels_.resize(size_t(width_) * height_);
        }
        if (!PaintScreen(picture, previous, width, height, blend, q, p, pixels_.data(), width_))
            return false;
        if (!SDL_UpdateTexture(texture_, nullptr, pixels_.data(), width_ * 4))
            return false;
        const SDL_FRect dst{float(q.dst.x), float(q.dst.y), float(q.dst.w), float(q.dst.h)};
        if (!SDL_RenderTexture(renderer_, texture_, nullptr, &dst))
            return false;
    }
    return true;
}

bool VideoSoftware::PaintScreen(const std::vector<uint32_t>& picture, const std::vector<uint32_t>& previous,
                                uint32_t width, uint32_t height, bool blend, const ScreenQuad& q,
                                const FilterUniforms& p, uint32_t* pixels, size_t stride) {
    if (picture.size() != size_t(width) * height)
        return SDL_SetError("Invalid software video frame size");
    if (q.src.x < 0 || q.src.y < 0 || q.src.w <= 0 || q.src.h <= 0 || uint64_t(q.src.x) + q.src.w > width ||
        uint64_t(q.src.y) + q.src.h > height)
        return SDL_SetError("Invalid software video source rectangle");
    const bool sideways = q.rotation == 90 || q.rotation == 270;
    const float sx = float(sideways ? q.dst.h : q.dst.w) / q.src.w;
    const float sy = float(sideways ? q.dst.w : q.dst.h) / q.src.h;
    const float visibility = std::clamp((std::min(sx, sy) - 1.5f) * 0.5f, 0.0f, 1.0f) * p.strength;
    const auto sample = [&](const std::vector<uint32_t>& image, float x, float y) {
        const auto get = [&](int ix, int iy) {
            ix = std::clamp(ix, q.src.x, q.src.x + q.src.w - 1);
            iy = std::clamp(iy, q.src.y, q.src.y + q.src.h - 1);
            const uint32_t pixel = image[size_t(iy) * width + ix];
            return Color{float(pixel & 255) / 255, float((pixel >> 8) & 255) / 255,
                         float((pixel >> 16) & 255) / 255};
        };
        const int ix = int(std::floor(x)), iy = int(std::floor(y));
        if (p.filter == VideoFilter::EdgeSmooth) {
            const auto center = get(ix, iy), n = get(ix, iy - 1), s = get(ix, iy + 1), w = get(ix - 1, iy),
                       e = get(ix + 1, iy);
            if (Similar(n, s) || Similar(w, e))
                return center;
            const float fx = x - ix, fy = y - iy;
            const auto a = fy < 0.5f ? n : s, b = fx < 0.5f ? w : e;
            if (!Similar(a, b))
                return center;
            const float distance = (fx < 0.5f ? fx : 1 - fx) + (fy < 0.5f ? fy : 1 - fy);
            return Mix(center, Mix(a, b, 0.5f), std::clamp(1 - distance * 1.4f, 0.0f, 1.0f));
        }
        if (p.filter != VideoFilter::Bilinear && p.filter != VideoFilter::SharpBilinear &&
            p.filter != VideoFilter::CrtScanlines)
            return get(ix, iy);
        const int bx = int(std::floor(x - 0.5f)), by = int(std::floor(y - 0.5f));
        float tx = x - 0.5f - bx, ty = y - 0.5f - by;
        if (p.filter != VideoFilter::Bilinear) {
            tx = std::clamp((tx - 0.5f) * std::max(1.0f, sx) + 0.5f, 0.0f, 1.0f);
            ty = std::clamp((ty - 0.5f) * std::max(1.0f, sy) + 0.5f, 0.0f, 1.0f);
        }
        return Mix(Mix(get(bx, by), get(bx + 1, by), tx), Mix(get(bx, by + 1), get(bx + 1, by + 1), tx), ty);
    };
    for (int y = 0; y < q.dst.h; ++y)
        for (int x = 0; x < q.dst.w; ++x) {
            const auto uv = ScreenUv((x + 0.5f) / q.dst.w, (y + 0.5f) / q.dst.h, q.rotation);
            const float u = q.src.x + uv.first * q.src.w, v = q.src.y + uv.second * q.src.h;
            Color color = sample(picture, u, v);
            if (blend && p.lcd_ghosting && previous.size() == picture.size())
                color = Mix(sample(previous, u, v), color, 0.55f);
            if (p.color_correction) {
                for (float& c : color)
                    c = std::pow(c, 2.2f);
                const Color a = color;
                color =
                    p.console_type == 2
                        ? Color{.88f * a[0] + .06f * a[1] + .04f * a[2], .08f * a[0] + .86f * a[1] + .10f * a[2],
                                .04f * a[0] + .08f * a[1] + .86f * a[2]}
                        : Color{.82f * a[0] + .10f * a[1] + .06f * a[2], .12f * a[0] + .78f * a[1] + .16f * a[2],
                                .06f * a[0] + .12f * a[1] + .78f * a[2]};
                for (float& c : color)
                    c = std::pow(std::clamp(c, 0.0f, 1.0f), 1.0f / 2.2f);
            }
            const float fx = u - std::floor(u), fy = v - std::floor(v);
            if (p.filter == VideoFilter::LcdGrid) {
                const float grid = Smooth(1.0f, (1 - fx) * sx - 0.5f) * Smooth(1.0f, (1 - fy) * sy - 0.5f);
                for (float& c : color)
                    c *= 1 + (.35f + .65f * grid - 1) * visibility;
            } else if (p.filter == VideoFilter::SubpixelLcd) {
                const float gap = .72f + .28f * Smooth(.15f, fy) * Smooth(.15f, 1 - fy);
                for (int c = 0; c < 3; ++c) {
                    const float center = c == 0 ? .18f : c == 1 ? .50f : .82f;
                    const float triad = Smooth(.35f, 1 - std::abs(fx - center) * 2.4f);
                    color[c] *= 1 + ((.55f + .65f * triad) * gap - 1) * visibility;
                }
            } else if (p.filter == VideoFilter::CrtScanlines) {
                const float vis = std::clamp((sy - 1.2f) * .5f, 0.0f, 1.0f) * p.strength;
                for (float& c : color)
                    c *= 1 + (.65f + .35f * std::sin(fy * 3.14159265f) - 1) * vis;
            }
            uint32_t pixel = 0xFF000000u;
            for (int c = 0; c < 3; ++c)
                pixel |= uint32_t(std::lround(std::clamp(color[c], 0.0f, 1.0f) * 255)) << (c * 8);
            pixels[size_t(y) * stride + x] = pixel;
        }
    return true;
}
} // namespace emugbds::frontend
