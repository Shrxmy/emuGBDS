#include "emugbds/inds/Gpu3d.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <system_error>

#if defined(_M_X64) || defined(__x86_64__) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2) || defined(__SSE2__)
#include <emmintrin.h>
#define EMUGBDS_GPU3D_SSE2 1
#endif

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

// Rendering engine: draws the polygon list handed over by the last SWAP_BUFFERS into the frame
// buffer (GBATEK "DS 3D Texture Blending", "Toon, Edge, Fog, Alpha-Blending", "Rear-Plane").

namespace emugbds::inds {
namespace {

using Area = VideoMemory::Area;

constexpr uint32_t kEdgeColor = 0x00u;    // render register offsets from 4000330h
constexpr uint32_t kAlphaTestRef = 0x10u;
constexpr uint32_t kClearColor = 0x20u;
constexpr uint32_t kClearDepth = 0x24u;
constexpr uint32_t kClearImageOffset = 0x26u;
constexpr uint32_t kFogColor = 0x28u;
constexpr uint32_t kFogOffset = 0x2Cu;
constexpr uint32_t kFogTable = 0x30u;
constexpr uint32_t kToonTable = 0x50u;

constexpr uint8_t kExpand5[32] = {
    0u, 3u, 5u, 7u, 9u, 11u, 13u, 15u, 17u, 19u, 21u, 23u, 25u, 27u, 29u, 31u,
    33u, 35u, 37u, 39u, 41u, 43u, 45u, 47u, 49u, 51u, 53u, 55u, 57u, 59u, 61u, 63u,
};

uint32_t AvailableCpuCount() noexcept {
#ifdef _WIN32
    DWORD_PTR process_mask = 0;
    DWORD_PTR system_mask = 0;
    if (GetProcessAffinityMask(GetCurrentProcess(), &process_mask, &system_mask) != 0 && process_mask != 0) {
        uint32_t count = 0u;
        while (process_mask != 0) {
            process_mask &= process_mask - 1u;
            ++count;
        }
        return count;
    }
#endif
    const uint32_t hw = std::thread::hardware_concurrency();
    return hw != 0u ? hw : 1u;
}

inline uint32_t PackRgb5(uint32_t color) noexcept {
    return static_cast<uint32_t>(kExpand5[color & 31u]) |
        (static_cast<uint32_t>(kExpand5[(color >> 5u) & 31u]) << 8u) |
        (static_cast<uint32_t>(kExpand5[(color >> 10u) & 31u]) << 16u);
}

// The 15-bit rear-plane depth as 24 bits.
inline uint32_t Depth15(uint32_t depth) noexcept {
    return depth * 0x200u + ((depth + 1u) / 0x8000u) * 0x1FFu;
}

inline int32_t FastFloorToInt(double x) noexcept {
    const int32_t i = static_cast<int32_t>(x);
    return i - (x < static_cast<double>(i) ? 1 : 0);
}

inline int32_t FastCeilToInt(double x) noexcept {
    const int32_t i = static_cast<int32_t>(x);
    return i + (x > static_cast<double>(i) ? 1 : 0);
}

inline double Clamp01(double t) noexcept {
    return t < 0.0 ? 0.0 : (t > 1.0 ? 1.0 : t);
}

inline int32_t Clamp63(int32_t c) noexcept {
    return c < 0 ? 0 : (c > 63 ? 63 : c);
}

inline uint8_t CoverageByte(double coverage) noexcept {
    const double scaled = coverage * 255.0;
    const int32_t trunc = static_cast<int32_t>(scaled);
    const int32_t rounded = trunc + ((scaled - static_cast<double>(trunc)) >= 0.5 ? 1 : 0);
    return static_cast<uint8_t>(rounded < 1 ? 1 : (rounded > 254 ? 254 : rounded));
}

#ifdef EMUGBDS_GPU3D_SSE2
inline void Floor2(const __m128d val, int32_t& out0, int32_t& out1) noexcept {
    const __m128i vi = _mm_cvttpd_epi32(val);
    const __m128d vfi = _mm_cvtepi32_pd(vi);
    const int32_t mask = _mm_movemask_pd(_mm_cmplt_pd(val, vfi));
    out0 = _mm_cvtsi128_si32(vi) - (mask & 1);
    out1 = _mm_cvtsi128_si32(_mm_srli_si128(vi, 4)) - ((mask >> 1) & 1);
}

inline void FloorPair(const __m128d left_st, const __m128d d_st, double t, double w, int32_t& out_s, int32_t& out_t) noexcept {
    const __m128d vst = _mm_mul_pd(_mm_add_pd(left_st, _mm_mul_pd(d_st, _mm_set1_pd(t))), _mm_set1_pd(w));
    Floor2(vst, out_s, out_t);
}
#endif

inline uint16_t ReadU16(const uint8_t* ptr) noexcept {
    uint16_t value;
    std::memcpy(&value, ptr, sizeof(value));
    return value;
}

inline uint32_t ReadU32(const uint8_t* ptr) noexcept {
    uint32_t value;
    std::memcpy(&value, ptr, sizeof(value));
    return value;
}

inline int32_t WrapCoord(int32_t coordinate, int32_t mask, uint8_t mode) noexcept {
    if (mode == 1u) {
        return coordinate & mask;
    }
    if (mode == 0u) {
        return coordinate < 0 ? 0 : (coordinate > mask ? mask : coordinate);
    }
    const int32_t size = mask + 1;
    const int32_t period = coordinate & (size * 2 - 1);
    return period < size ? period : size * 2 - 1 - period;
}

template <uint32_t Format, typename TexInfoT>
inline void SampleTexel(const TexInfoT& tex, int32_t u, int32_t v, int32_t& tr, int32_t& tg, int32_t& tb, int32_t& ta) noexcept {
    if constexpr (Format == 1u) { // A3I5
        const uint32_t texel = static_cast<uint32_t>((v << tex.width_shift) + u);
        const uint8_t byte = tex.tex_data[(tex.base + texel) & 0x7FFFFu];
        const uint16_t color = ReadU16(tex.pal_data + (byte & 31u) * 2u);
        const int32_t alpha3 = byte >> 5u;
        tr = kExpand5[color & 31u];
        tg = kExpand5[(color >> 5u) & 31u];
        tb = kExpand5[(color >> 10u) & 31u];
        ta = alpha3 * 4 + (alpha3 >> 1);
    } else if constexpr (Format == 2u) { // 4 colours
        const uint32_t texel = static_cast<uint32_t>((v << tex.width_shift) + u);
        const uint32_t index = (tex.tex_data[(tex.base + (texel >> 2u)) & 0x7FFFFu] >> ((texel & 3u) * 2u)) & 3u;
        if (tex.transparent0 && index == 0u) {
            tr = tg = tb = ta = 0;
            return;
        }
        const uint16_t color = ReadU16(tex.pal_data + index * 2u);
        tr = kExpand5[color & 31u];
        tg = kExpand5[(color >> 5u) & 31u];
        tb = kExpand5[(color >> 10u) & 31u];
        ta = 31;
    } else if constexpr (Format == 3u) { // 16 colours
        const uint32_t texel = static_cast<uint32_t>((v << tex.width_shift) + u);
        const uint32_t index = (tex.tex_data[(tex.base + (texel >> 1u)) & 0x7FFFFu] >> ((texel & 1u) * 4u)) & 15u;
        if (tex.transparent0 && index == 0u) {
            tr = tg = tb = ta = 0;
            return;
        }
        const uint16_t color = ReadU16(tex.pal_data + index * 2u);
        tr = kExpand5[color & 31u];
        tg = kExpand5[(color >> 5u) & 31u];
        tb = kExpand5[(color >> 10u) & 31u];
        ta = 31;
    } else if constexpr (Format == 4u) { // 256 colours
        const uint32_t texel = static_cast<uint32_t>((v << tex.width_shift) + u);
        const uint32_t index = tex.tex_data[(tex.base + texel) & 0x7FFFFu];
        if (tex.transparent0 && index == 0u) {
            tr = tg = tb = ta = 0;
            return;
        }
        const uint16_t color = ReadU16(tex.pal_data + index * 2u);
        tr = kExpand5[color & 31u];
        tg = kExpand5[(color >> 5u) & 31u];
        tb = kExpand5[(color >> 10u) & 31u];
        ta = 31;
    } else if constexpr (Format == 5u) { // 4x4-texel compressed: 2 bits per texel, palette info per block in slot 1
        const uint32_t block = tex.base + static_cast<uint32_t>(((v >> 2) << (tex.width_shift - 2u)) + (u >> 2)) * 4u;
        const uint32_t block_masked = block & 0x7FFFFu;
        const uint32_t bits = ReadU32(tex.tex_data + block_masked);
        const uint32_t index = (bits >> (((v & 3) << 3) + ((u & 3) << 1))) & 3u;
        const uint32_t info_address = 0x20000u + ((block_masked & 0x1FFFFu) >> 1u) + (block_masked >= 0x40000u ? 0x10000u : 0u);
        const uint16_t info = ReadU16(tex.tex_data + info_address);
        const uint32_t mode = info >> 14u;
        if (index == 3u && mode <= 1u) {
            tr = tg = tb = ta = 0;
            return;
        }
        uint32_t colors = tex.pal_base + (info & 0x3FFFu) * 4u;
        if (colors >= 0x18000u) {
            colors -= 0x18000u;
        }
        const uint8_t* cptr = tex.pal_root + colors;
        if (index <= 1u || mode == 0u || mode == 2u) {
            const uint16_t color = ReadU16(cptr + index * 2u);
            tr = kExpand5[color & 31u];
            tg = kExpand5[(color >> 5u) & 31u];
            tb = kExpand5[(color >> 10u) & 31u];
            ta = 31;
            return;
        }
        const uint16_t c0 = ReadU16(cptr);
        const uint16_t c1 = ReadU16(cptr + 2u);
        if (mode == 1u) {
            tr = kExpand5[((c0 & 31u) + (c1 & 31u)) >> 1u];
            tg = kExpand5[(((c0 >> 5u) & 31u) + ((c1 >> 5u) & 31u)) >> 1u];
            tb = kExpand5[(((c0 >> 10u) & 31u) + ((c1 >> 10u) & 31u)) >> 1u];
        } else if (index == 2u) {
            tr = kExpand5[((c0 & 31u) * 5u + (c1 & 31u) * 3u) >> 3u];
            tg = kExpand5[(((c0 >> 5u) & 31u) * 5u + ((c1 >> 5u) & 31u) * 3u) >> 3u];
            tb = kExpand5[(((c0 >> 10u) & 31u) * 5u + ((c1 >> 10u) & 31u) * 3u) >> 3u];
        } else {
            tr = kExpand5[((c0 & 31u) * 3u + (c1 & 31u) * 5u) >> 3u];
            tg = kExpand5[(((c0 >> 5u) & 31u) * 3u + ((c1 >> 5u) & 31u) * 5u) >> 3u];
            tb = kExpand5[(((c0 >> 10u) & 31u) * 3u + ((c1 >> 10u) & 31u) * 5u) >> 3u];
        }
        ta = 31;
    } else if constexpr (Format == 6u) { // A5I3
        const uint32_t texel = static_cast<uint32_t>((v << tex.width_shift) + u);
        const uint8_t byte = tex.tex_data[(tex.base + texel) & 0x7FFFFu];
        const uint16_t color = ReadU16(tex.pal_data + (byte & 7u) * 2u);
        tr = kExpand5[color & 31u];
        tg = kExpand5[(color >> 5u) & 31u];
        tb = kExpand5[(color >> 10u) & 31u];
        ta = byte >> 3u;
    } else if constexpr (Format == 7u) { // direct colour
        const uint32_t texel = static_cast<uint32_t>((v << tex.width_shift) + u);
        const uint16_t color = ReadU16(tex.tex_data + ((tex.base + texel * 2u) & 0x7FFFFu));
        tr = kExpand5[color & 31u];
        tg = kExpand5[(color >> 5u) & 31u];
        tb = kExpand5[(color >> 10u) & 31u];
        ta = (color & 0x8000u) != 0u ? 31 : 0;
    }
}

// Adjacent HD samples often land on the same compressed texel. The cache belongs to one
// polygon draw and only reads the texture and palette snapshots used for that draw.
struct LastTexel {
    int32_t u = -1;
    int32_t v = -1;
    int32_t r = 0, g = 0, b = 0, a = 0;
};

template <uint32_t Format, uint32_t Scale, typename TexInfoT>
inline void SampleNearest(const TexInfoT& tex, int32_t u, int32_t v, LastTexel& last,
    int32_t& r, int32_t& g, int32_t& b, int32_t& a) noexcept {
    if constexpr (Format == 5u && Scale > 1u) {
        if (u != last.u || v != last.v) {
            SampleTexel<5u>(tex, u, v, last.r, last.g, last.b, last.a);
            last.u = u;
            last.v = v;
        }
        r = last.r;
        g = last.g;
        b = last.b;
        a = last.a;
    } else {
        SampleTexel<Format>(tex, u, v, r, g, b, a);
    }
}

inline int32_t WrapPixel(int32_t coordinate, int32_t size, uint8_t mode) noexcept { // WrapCoord for any size
    if (mode == 0u) {
        return std::clamp(coordinate, 0, size - 1);
    }
    const int32_t length = mode == 1u ? size : size * 2;
    int32_t at = coordinate % length;
    at += at < 0 ? length : 0;
    return at < size ? at : length - 1 - at;
}

// Bilinear, at a position in the DS texture's own texels, whatever the size of the replacement.
template <typename TexInfoT>
inline void SampleImage(const TexInfoT& tex, double s, double t, int32_t& tr, int32_t& tg, int32_t& tb, int32_t& ta) noexcept {
    const auto& image = *tex.image;
    const int32_t width = static_cast<int32_t>(image.width);
    const int32_t height = static_cast<int32_t>(image.height);
    const double x = s * width / (tex.width_mask + 1) - 0.5;
    const double y = t * height / (tex.height_mask + 1) - 0.5;
    const int32_t left = FastFloorToInt(x), top = FastFloorToInt(y);
    const double fx = x - left, fy = y - top;
    double red = 0.0, green = 0.0, blue = 0.0, alpha = 0.0;
    for (int32_t j = 0; j < 2; ++j) {
        const int32_t row = WrapPixel(top + j, height, tex.wrap_t);
        for (int32_t i = 0; i < 2; ++i) {
            const size_t at = (static_cast<size_t>(row) * image.width + static_cast<size_t>(WrapPixel(left + i, width, tex.wrap_s))) * 4u;
            const uint8_t* const pixel = image.rgba.data() + at;
            const double weight = (i != 0 ? fx : 1.0 - fx) * (j != 0 ? fy : 1.0 - fy) * pixel[3];
            red += pixel[0] * weight;
            green += pixel[1] * weight;
            blue += pixel[2] * weight;
            alpha += weight;
        }
    }
    // An opaque polygon has no half-transparent pixels: there the replacement is cut out along its half-way line.
    ta = tex.soft_alpha ? static_cast<int32_t>(alpha * 31.0 / 255.0 + 0.5) : (alpha >= 127.5 ? 31 : 0);
    if (ta == 0) {
        tr = tg = tb = 0;
        return;
    }
    const double to6 = 63.0 / (255.0 * alpha);
    tr = static_cast<int32_t>(red * to6 + 0.5);
    tg = static_cast<int32_t>(green * to6 + 0.5);
    tb = static_cast<int32_t>(blue * to6 + 0.5);
}

template <uint32_t Format, typename ScreenVertexT>
inline bool FindSpanEndpoints(const ScreenVertexT* screen, uint32_t count, double center, bool flat_color, bool w_buffer,
    ScreenVertexT& left, ScreenVertexT& right) noexcept {
    bool found = false;
    const auto take = [&](const ScreenVertexT& point) {
        if (!found || point.x < left.x) {
            left = point;
        }
        if (!found || point.x > right.x) {
            right = point;
        }
        found = true;
    };
    for (uint32_t i = 0u; i < count; ++i) {
        const ScreenVertexT& a = screen[i];
        const ScreenVertexT& b = screen[i + 1u];
        if (a.y == b.y) {
            if (a.y == center) {
                take(a);
                take(b);
            }
        } else if ((a.y <= center && center <= b.y) || (b.y <= center && center <= a.y)) {
            const double t = (center - a.y) / (b.y - a.y);
            ScreenVertexT v;
            v.x = a.x + (b.x - a.x) * t;
            v.inv_w = a.inv_w + (b.inv_w - a.inv_w) * t;
            if (!w_buffer) {
                v.depth = a.depth + (b.depth - a.depth) * t;
            }
            if (!flat_color) {
                v.r = a.r + (b.r - a.r) * t;
                v.g = a.g + (b.g - a.g) * t;
                v.b = a.b + (b.b - a.b) * t;
            }
            if constexpr (Format != 0u) {
                v.s = a.s + (b.s - a.s) * t;
                v.t = a.t + (b.t - a.t) * t;
            }
            take(v);
        }
    }
    return found;
}

} // namespace

// 64-bit FNV-1a over what the texture looks like, not where it lies in VRAM: its format, size and colour-0 flag, its
// texels, and the colours these use (a palette's other entries may hold anything). docs/TEXTURE_PACKS.md describes it.
uint64_t Gpu3d::HashTexture(const TexInfo& tex) noexcept {
    uint64_t hash = 0xCBF29CE484222325u;
    const auto byte = [&hash](uint32_t value) { hash = (hash ^ (value & 0xFFu)) * 0x100000001B3u; };
    const auto half = [&byte](uint32_t value) { byte(value); byte(value >> 8u); };
    const uint32_t width = static_cast<uint32_t>(tex.width_mask) + 1u;
    const uint32_t height = static_cast<uint32_t>(tex.height_mask) + 1u;
    byte(tex.format);
    half(width);
    half(height);
    const bool hole = tex.transparent0 && tex.format >= 2u && tex.format <= 4u; // the flag means nothing to the others
    byte(hole ? 1u : 0u);
    if (tex.format == 5u) {
        for (uint32_t block = 0u; block < width * height / 16u; ++block) {
            const uint32_t at = (tex.base + block * 4u) & 0x7FFFFu;
            for (uint32_t i = 0u; i < 4u; ++i) {
                byte(tex.tex_data[at + i]);
            }
            const uint32_t info = ReadU16(tex.tex_data + 0x20000u + ((at & 0x1FFFFu) >> 1u) + (at >= 0x40000u ? 0x10000u : 0u));
            const uint32_t mode = info >> 14u;
            const uint32_t colors = (tex.pal_base + (info & 0x3FFFu) * 4u) % 0x18000u;
            byte(mode);
            for (uint32_t i = 0u; i < (mode == 0u ? 3u : mode == 2u ? 4u : 2u); ++i) {
                half(ReadU16(tex.pal_root + colors + i * 2u));
            }
        }
        return hash;
    }
    const uint32_t bits = tex.format == 2u ? 2u : tex.format == 3u ? 4u : tex.format == 7u ? 16u : 8u; // per texel
    const uint32_t color_mask = tex.format == 1u ? 31u : tex.format == 6u ? 7u : (1u << bits) - 1u;
    std::array<bool, 256> used{};
    for (uint32_t i = 0u; i < width * height * bits / 8u; ++i) {
        const uint32_t value = tex.tex_data[(tex.base + i) & 0x7FFFFu];
        byte(value);
        for (uint32_t shift = 0u; shift < 8u; shift += bits) {
            used[(value >> shift) & color_mask & 0xFFu] = true;
        }
    }
    for (uint32_t i = hole ? 1u : 0u; tex.format != 7u && i < used.size(); ++i) {
        if (used[i]) {
            half(ReadU16(tex.pal_data + i * 2u));
        }
    }
    return hash;
}


TextureImage Gpu3d::DecodeTexture(const TexInfo& tex) {
    TextureImage image;
    image.width = static_cast<uint32_t>(tex.width_mask) + 1u;
    image.height = static_cast<uint32_t>(tex.height_mask) + 1u;
    image.rgba.reserve(static_cast<size_t>(image.width) * image.height * 4u);
    for (int32_t v = 0; v <= tex.height_mask; ++v) {
        for (int32_t u = 0; u <= tex.width_mask; ++u) {
            int32_t r = 0, g = 0, b = 0, a = 0;
            switch (tex.format) {
            case 1u: SampleTexel<1u>(tex, u, v, r, g, b, a); break;
            case 2u: SampleTexel<2u>(tex, u, v, r, g, b, a); break;
            case 3u: SampleTexel<3u>(tex, u, v, r, g, b, a); break;
            case 4u: SampleTexel<4u>(tex, u, v, r, g, b, a); break;
            case 5u: SampleTexel<5u>(tex, u, v, r, g, b, a); break;
            case 6u: SampleTexel<6u>(tex, u, v, r, g, b, a); break;
            default: SampleTexel<7u>(tex, u, v, r, g, b, a); break;
            }
            for (const int32_t c : {r, g, b}) {
                image.rgba.push_back(static_cast<uint8_t>((c << 2) | (c >> 4)));
            }
            image.rgba.push_back(static_cast<uint8_t>((a << 3) | (a >> 2)));
        }
    }
    return image;
}


void Gpu3d::ReplaceTexture(const Polygon& polygon, TexInfo& tex) {
    // All but the repeat and flip bits and the coordinate transformation, which are the polygon's own.
    const uint64_t key = (polygon.texture & 0x3FF0FFFFu) | (static_cast<uint64_t>(polygon.palette) << 32u);
    const auto [known, unhashed] = texture_hashes_.try_emplace(key, 0u);
    if (unhashed) {
        known->second = HashTexture(tex);
    }
    const uint64_t hash = known->second;
    const auto [entry, first_seen] = replacements_.try_emplace(hash);
    TextureImage& image = entry->second;
    if (first_seen) {
        try { // files the player made, on a thread that must not end
            if (texture_dumper_) {
                texture_dumper_(hash, DecodeTexture(tex));
            }
            if (!texture_loader_ || !texture_loader_(hash, image) || image.width == 0u || image.height == 0u ||
                image.rgba.size() != static_cast<size_t>(image.width) * image.height * 4u) {
                image = {};
            }
        } catch (...) {
            image = {};
        }
    }
    if (!image.rgba.empty()) {
        tex.soft_alpha = tex.format == 1u || tex.format == 6u;
        tex.format = kReplaced;
        tex.image = &image;
    }
}


// Anti-aliasing: the edges at both ends of the row pieces[0] holds. An edge flatter than 45 degrees crosses several
// columns within one row, some of them past the span at the row's middle: those become pieces of their own, with the
// attributes along the edge. Returns the number of pieces. Two polygons that share an edge get the same columns and
// coverages that add up to one, so no seam shows.
uint32_t Gpu3d::FindRowEdges(const PreparedPolygon& poly, double center, std::array<RowPiece, 3>& pieces,
    RowEdge& left, RowEdge& right) noexcept {
    RowPiece& row = pieces[0];
    left = {row.left.x, 1.0, row.first, row.first};
    right = {row.right.x, 1.0, row.last, row.last};
    if (!poly.shallow_edges) {
        return 1u;
    }
    struct Side {
        const ScreenVertex* a = nullptr;
        const ScreenVertex* b = nullptr;
        double x = 0.0, slope = 0.0;
    };
    Side sides[2];
    for (uint32_t i = 0u; i < poly.count; ++i) {
        const ScreenVertex& a = poly.screen[i];
        const ScreenVertex& b = poly.screen[i + 1u];
        // Half open, so that at a vertex every polygon looks at the edge below it.
        if (!(std::min(a.y, b.y) <= center && center < std::max(a.y, b.y))) {
            continue;
        }
        const double slope = (b.x - a.x) / (b.y - a.y);
        const Side side{&a, &b, a.x + (center - a.y) * slope, slope};
        const auto before = [](const Side& one, const Side& other) { // at the same place, the one going left below
            return std::abs(one.x - other.x) > 1e-9 ? one.x < other.x : one.slope < other.slope;
        };
        if (sides[0].a == nullptr || before(side, sides[0])) {
            sides[0] = side;
        }
        if (sides[1].a == nullptr || before(sides[1], side)) {
            sides[1] = side;
        }
    }
    if (sides[0].a == sides[1].a) {
        return 1u;
    }
    uint32_t count = 1u;
    for (uint32_t end = 0u; end < 2u; ++end) {
        const Side& side = sides[end];
        const double run = std::abs(side.slope);
        if (run <= 1.0) {
            continue;
        }
        RowEdge& edge = end == 0u ? left : right;
        const double low = std::min(side.a->x, side.b->x);
        const double high = std::max(side.a->x, side.b->x);
        edge.inv_run = 1.0 / run;
        edge.first = std::max(FastFloorToInt(std::max(edge.x - run * 0.5 - 0.5, low - 1.0)) + 1, FastFloorToInt(low));
        edge.last = std::min(FastCeilToInt(std::min(edge.x + run * 0.5 - 0.5, high + 1.0)) - 1, FastCeilToInt(high) - 1);
        const auto on_edge = [&](int32_t column) {
            const ScreenVertex& a = *side.a;
            const ScreenVertex& b = *side.b;
            const double t = Clamp01((column + 0.5 - a.x) / (b.x - a.x));
            const auto mix = [t](double from, double to) { return from + (to - from) * t; };
            return ScreenVertex{mix(a.x, b.x), center, mix(a.inv_w, b.inv_w), mix(a.depth, b.depth),
                mix(a.r, b.r), mix(a.g, b.g), mix(a.b, b.b), mix(a.s, b.s), mix(a.t, b.t)};
        };
        if (end == 0u && edge.first < row.first) {
            pieces[count++] = {on_edge(edge.first), row.left, edge.first, row.first - 1};
        } else if (end == 1u && edge.last > row.last) {
            pieces[count++] = {row.right, on_edge(edge.last), row.last + 1, edge.last};
        }
    }
    return count;
}


inline double Gpu3d::Coverage(int32_t column, const RowEdge& left, const RowEdge& right) noexcept {
    const double middle = column + 0.5;
    const double from_left = column <= left.last ? Clamp01(0.5 + (middle - left.x) * left.inv_run) : 1.0;
    const double from_right = column >= right.first ? Clamp01(0.5 + (right.x - middle) * right.inv_run) : 1.0;
    return from_left + from_right - 1.0;
}


void Gpu3d::RenderFrame(uint16_t disp3dcnt) {
    FinishRender();
    bool same = frame_current_ && frame_regs_ == render_regs_ && frame_flags_ == rendering_flags_ && frame_disp3dcnt_ == disp3dcnt;
    frame_current_ = true;
    frame_regs_ = render_regs_;
    frame_flags_ = rendering_flags_;
    frame_disp3dcnt_ = disp3dcnt;
    const bool clear_bitmap = (disp3dcnt & (1u << 14)) != 0u;
    if (rendering_.empty() && !clear_bitmap) {
        if (!same) {
            RenderEmpty(disp3dcnt);
        }
        return;
    }
    bool need_tex = clear_bitmap;
    bool need_pal = false;
    if ((disp3dcnt & 1u) != 0u) {
        for (const Polygon& polygon : rendering_) {
            const uint32_t format = (polygon.texture >> 26u) & 7u;
            if (format != 0u) {
                need_tex = true;
                if (format != 7u) {
                    need_pal = true;
                    break;
                }
            }
        }
    }
    if (need_tex) {
        if (video_.CopyArea(Area::Texture, texture_copy_)) {
            texture_hashes_.clear();
            same = false;
        }
    }
    if (need_pal) {
        if (video_.CopyArea(Area::TexturePalette, palette_copy_)) {
            texture_hashes_.clear();
            same = false;
        }
        const size_t base_size = palette_copy_.size();
        palette_copy_.resize(base_size + 512u);
        std::memcpy(palette_copy_.data() + base_size, palette_copy_.data(), 512u);
    }
    if (same) {
        return;
    }
    // On one logical CPU the worker can only take time away from the emulated CPUs.
    static const bool can_overlap = AvailableCpuCount() > 1u;
    if (!threaded_ || !can_overlap) {
        Render(disp3dcnt);
        return;
    }
    if (!worker_.joinable()) {
        worker_ = std::thread([this] {
            std::unique_lock<std::mutex> lock(worker_mutex_);
            for (;;) {
                worker_cv_.wait(lock, [this] { return worker_busy_ || worker_stop_; });
                if (worker_stop_) {
                    return;
                }
                lock.unlock();
                Render(worker_disp3dcnt_);
                lock.lock();
                worker_busy_ = false;
                worker_cv_.notify_all();
            }
        });
    }
    {
        const std::lock_guard<std::mutex> lock(worker_mutex_);
        worker_disp3dcnt_ = disp3dcnt;
        worker_busy_ = true;
    }
    worker_cv_.notify_all();
}


void Gpu3d::FinishRender() {
    if (!worker_.joinable()) {
        return;
    }
    std::unique_lock<std::mutex> lock(worker_mutex_);
    worker_cv_.wait(lock, [this] { return !worker_busy_; });
}


void Gpu3d::set_threaded(bool threaded) {
    if (threaded_ != threaded) {
        FinishRender();
        threaded_ = threaded;
    }
}


Gpu3d::~Gpu3d() {
    FinishRender();
    if (worker_.joinable()) {
        {
            const std::lock_guard<std::mutex> lock(worker_mutex_);
            worker_stop_ = true;
        }
        worker_cv_.notify_all();
        worker_.join();
    }
    {
        const std::lock_guard<std::mutex> lock(band_mutex_);
        band_stop_ = true;
    }
    band_start_.notify_all();
    for (uint32_t i = 0; i < band_workers_started_; ++i) {
        band_workers_[i].join();
    }
}


uint32_t Gpu3d::EnsureBandWorkers(uint32_t lanes) noexcept {
    while (band_workers_started_ + 1 < lanes) {
        const uint32_t lane = band_workers_started_ + 1;
        try {
            band_workers_[lane - 1] = std::thread([this, lane] {
                std::unique_lock<std::mutex> lock(band_mutex_);
                uint64_t generation = 0;
                for (;;) {
                    band_start_.wait(lock, [&] {
                        return band_stop_ || (lane < band_lanes_ && generation != band_generation_);
                    });
                    if (band_stop_) return;
                    generation = band_generation_;
                    const auto job = band_job_;
                    const auto* context = band_context_;
                    const ScanlineBand band{static_cast<int32_t>(lane), static_cast<int32_t>(band_lanes_)};
                    lock.unlock();
                    job(context, band);
                    lock.lock();
                    if (--band_pending_ == 0) band_done_.notify_one();
                }
            });
            ++band_workers_started_;
        } catch (const std::system_error&) {
            // A host thread limit still permits the frame to render with the workers we have.
            break;
        }
    }
    return std::min(lanes, band_workers_started_ + 1);
}


template <typename Job>
void Gpu3d::RunBands(uint32_t lanes, const Job& job) noexcept {
    if (lanes == 1) {
        job({0, 1});
        return;
    }

    {
        const std::lock_guard<std::mutex> lock(band_mutex_);
        band_lanes_ = lanes;
        band_pending_ = lanes - 1;
        band_context_ = &job;
        band_job_ = [](const void* context, ScanlineBand band) noexcept {
            (*static_cast<const Job*>(context))(band);
        };
        ++band_generation_;
    }
    band_start_.notify_all();
    job({0, static_cast<int32_t>(lanes)});
    std::unique_lock<std::mutex> lock(band_mutex_);
    band_done_.wait(lock, [this] { return band_pending_ == 0; });
    // Clear the publication before growing the pool for a subsequent frame.
    band_lanes_ = 0;
    band_context_ = nullptr;
}


void Gpu3d::RenderEmpty(uint16_t disp3dcnt) noexcept {
    const auto reg16 = [this](uint32_t offset) {
        return static_cast<uint32_t>(frame_regs_[offset] | (frame_regs_[offset + 1u] << 8u));
    };
    const uint32_t clear = reg16(kClearColor) | (reg16(kClearColor + 2u) << 16u);
    uint32_t rgb = PackRgb5(clear);
    uint8_t alpha = static_cast<uint8_t>((clear >> 16u) & 31u);
    if ((disp3dcnt & (1u << 7)) != 0u && (clear & 0x8000u) != 0u) {
        const uint32_t depth = Depth15(reg16(kClearDepth) & 0x7FFFu);
        const uint32_t fog_color = reg16(kFogColor);
        const int32_t fog_alpha = frame_regs_[kFogColor + 2u] & 31;
        const int32_t fog_rgb[3] = {
            kExpand5[fog_color & 31u], kExpand5[(fog_color >> 5u) & 31u], kExpand5[(fog_color >> 10u) & 31u]};
        const int32_t offset = static_cast<int32_t>(reg16(kFogOffset) & 0x7FFFu);
        const int32_t step = 0x400 >> ((disp3dcnt >> 8u) & 15u);
        const bool alpha_only = (disp3dcnt & (1u << 6)) != 0u;
        const auto density_at = [&](int32_t n) { return static_cast<int32_t>(frame_regs_[kFogTable + static_cast<uint32_t>(n)] & 0x7Fu); };
        const int32_t z = static_cast<int32_t>(depth >> 9u);
        int32_t density = density_at(31);
        if (z < offset + step) {
            density = density_at(0);
        } else if (step > 0 && z < offset + step * 32) {
            const int32_t n = (z - offset) / step - 1;
            const int32_t into = (z - offset) - step * (n + 1);
            density = density_at(n) + (density_at(n + 1) - density_at(n)) * into / step;
        }
        if (density == 127) {
            density = 128;
        }
        if (!alpha_only) {
            uint32_t fogged = 0u;
            for (uint32_t c = 0u; c < 3u; ++c) {
                const int32_t channel = static_cast<int32_t>((rgb >> (c * 8u)) & 0x3Fu);
                fogged |= static_cast<uint32_t>((fog_rgb[c] * density + channel * (128 - density)) / 128) << (c * 8u);
            }
            rgb = fogged;
        }
        alpha = static_cast<uint8_t>((fog_alpha * density + alpha * (128 - density)) / 128);
    }
    const uint16_t color15 = static_cast<uint16_t>(
        ((rgb & 0x3Eu) >> 1u) | ((rgb & 0x3E00u) >> 4u) | ((rgb & 0x3E0000u) >> 7u));
    color_.fill(color15);
    alpha_.fill(alpha);
    std::fill(hd_color_.begin(), hd_color_.end(), color15);
    std::fill(hd_alpha_.begin(), hd_alpha_.end(), alpha);
}


template <uint32_t Scale>
bool Gpu3d::PreparePolygon(const Polygon& polygon, uint16_t disp3dcnt, int32_t alpha_ref, PreparedPolygon& out) const noexcept {
    constexpr uint32_t kWidth = Gpu3d::kWidth * Scale;
    constexpr uint32_t kHeight = Gpu3d::kHeight * Scale;
    const uint32_t attr = polygon.attr;
    const uint32_t mode = (attr >> 4u) & 3u;
    const bool shadow = mode == 3u;
    if (!shadow && alpha_ref == 31) {
        return false;
    }
    const double x1 = polygon.viewport[0];
    const double y1 = polygon.viewport[1];
    const double width = static_cast<double>(polygon.viewport[2]) - polygon.viewport[0] + 1.0;
    const double height = static_cast<double>(polygon.viewport[3]) - polygon.viewport[1] + 1.0;
    double top = 1e30;
    double bottom = -1e30;
    const Vertex& v0 = polygon.vertices[0];
    bool flat_color = true;
    double lowest_y = -1e30;
    for (uint32_t i = 0u; i < polygon.count; ++i) {
        const Vertex& v = polygon.vertices[i];
        const double w = v.w > 0 ? v.w : 1.0;
        ScreenVertex& p = out.screen[i];
        p.x = ((v.x + w) * width / (2.0 * w) + x1) * Scale;
        p.y = static_cast<double>(kHeight) - ((v.y + w) * height / (2.0 * w) + y1) * Scale; // viewport y counts from the bottom
        p.inv_w = 1.0 / w;
        p.depth = std::clamp((static_cast<double>(v.z) / w * 0x4000 + 0x3FFF) * 0x200, 0.0, 16777215.0);
        p.r = v.r * p.inv_w;
        p.g = v.g * p.inv_w;
        p.b = v.b * p.inv_w;
        p.s = v.s * p.inv_w;
        p.t = v.t * p.inv_w;
        top = std::min(top, p.y);
        bottom = std::max(bottom, p.y);
        if (v.r != v0.r || v.g != v0.g || v.b != v0.b) {
            flat_color = false;
        }
        if (polygon.translucent) {
            lowest_y = std::max(lowest_y, -static_cast<double>(v.y) / std::max(v.w, 1));
        }
    }
    int32_t first_row = FastCeilToInt(top - 0.5);
    int32_t last_row = FastCeilToInt(bottom - 0.5) - 1;
    if (last_row < first_row) {
        first_row = last_row = FastFloorToInt((top + bottom) / 2.0);
    }
    const int32_t row_min = std::max(first_row, 0);
    const int32_t row_max = std::min(last_row, static_cast<int32_t>(kHeight) - 1);
    if (row_min > row_max) {
        return false;
    }

    out.screen[polygon.count] = out.screen[0];
    out.count = polygon.count;
    out.top = top;
    out.bottom = bottom;
    out.first_row = first_row;
    out.last_row = last_row;
    out.row_min = row_min;
    out.row_max = row_max;

    const int32_t polygon_alpha = static_cast<int32_t>((attr >> 16u) & 31u);
    out.wireframe = polygon_alpha == 0;
    out.vertex_alpha = out.wireframe ? 31 : polygon_alpha;
    out.id = static_cast<int8_t>((attr >> 24u) & 63u);
    out.mode = mode;
    out.depth_equal = (attr & (1u << 14)) != 0u;
    out.update_translucent_depth = (attr & (1u << 11)) != 0u;
    out.shadow = shadow;
    out.fog = (attr & (1u << 15)) != 0u ? kFog : 0u;
    out.antialias = (disp3dcnt & (1u << 4)) != 0u && !out.wireframe && !polygon.translucent;
    out.shallow_edges = false;
    const bool has_middle = top <= first_row + 0.5 && first_row + 0.5 < bottom; // not if it lies between two rows' middles
    for (uint32_t i = 0u; out.antialias && has_middle && i < out.count; ++i) {
        const ScreenVertex& a = out.screen[i];
        const ScreenVertex& b = out.screen[i + 1u];
        out.shallow_edges |= a.y != b.y && std::abs(b.x - a.x) > std::abs(b.y - a.y);
    }
    out.translucent = polygon.translucent;
    out.flat_color = flat_color;
    out.flat_r = v0.r;
    out.flat_g = v0.g;
    out.flat_b = v0.b;
    out.flat_white = flat_color && v0.r == 63 && v0.g == 63 && v0.b == 63;
    out.sort_key = lowest_y;

    const uint32_t param = polygon.texture;
    const uint32_t format = (disp3dcnt & 1u) != 0u ? ((param >> 26u) & 7u) : 0u;
    out.tex.format = format;
    if (format != 0u) {
        const uint32_t width_shift = 3u + ((param >> 20u) & 7u);
        const uint32_t height_shift = 3u + ((param >> 23u) & 7u);
        out.tex.tex_data = texture_copy_.data();
        out.tex.base = (param & 0xFFFFu) * 8u;
        out.tex.width_shift = width_shift;
        out.tex.width_mask = (1 << width_shift) - 1;
        out.tex.height_mask = (1 << height_shift) - 1;
        out.tex.wrap_s = (param & (1u << 16)) == 0u ? 0u : ((param & (1u << 18)) == 0u ? 1u : 2u);
        out.tex.wrap_t = (param & (1u << 17)) == 0u ? 0u : ((param & (1u << 19)) == 0u ? 1u : 2u);
        out.tex.transparent0 = (param & (1u << 29)) != 0u;
        if (format != 7u) {
            const uint32_t pal_base = (polygon.palette * (format == 2u ? 8u : 16u)) % 0x18000u;
            out.tex.pal_base = pal_base;
            out.tex.pal_root = palette_copy_.data();
            out.tex.pal_data = palette_copy_.data() + pal_base;
        }
    }
    return true;
}


template <uint32_t Scale, bool Filter>
void Gpu3d::RenderBand(ScanlineBand band, uint16_t disp3dcnt, bool w_buffer, bool frame_aa, bool frame_edges,
    bool frame_fog, bool has_translucent, bool need_opaque_id, bool need_flags, bool do_post) noexcept {
    constexpr uint32_t kWidth = Gpu3d::kWidth * Scale;
    constexpr uint32_t kHeight = Gpu3d::kHeight * Scale;
    ClearBand<Scale>(band, disp3dcnt, has_translucent, need_opaque_id, need_flags, frame_aa);
    const bool opaque_write_flags = frame_fog || frame_edges;
    for (uint32_t index : opaque_indices_) {
        DrawPreparedPolygon<Scale, Filter>(
            prepared_[index], disp3dcnt, w_buffer, frame_aa, frame_edges, need_opaque_id, opaque_write_flags, band);
    }
    if (frame_aa) {
        ResolveAntialiasingBand<Scale>(band);
    }
    if (has_translucent) {
        for (uint32_t index : translucent_indices_) {
            DrawPreparedPolygon<Scale, Filter>(
                prepared_[index], disp3dcnt, w_buffer, false, frame_edges, need_opaque_id, need_flags, band);
        }
    }
    if (do_post) {
        if (frame_fog) {
            ApplyFogBand<Scale>(disp3dcnt, band);
        }
        ConvertColorBand<Scale>(band);
    }
}


template <uint32_t Scale, bool Filter>
void Gpu3d::RenderScaled(uint16_t disp3dcnt) noexcept {
    const bool w_buffer = (frame_flags_ & 2u) != 0u;
    const bool frame_aa = (disp3dcnt & (1u << 4)) != 0u;
    const bool frame_edges = (disp3dcnt & (1u << 5)) != 0u;
    const bool frame_fog = (disp3dcnt & (1u << 7)) != 0u;
    const int32_t alpha_ref = (disp3dcnt & 4u) != 0u ? frame_regs_[kAlphaTestRef] & 31 : 0;

    prepared_.clear();
    opaque_indices_.clear();
    translucent_indices_.clear();
    bool has_shadow = false;
    uint32_t total_rows = 0u;
    for (const Polygon& polygon : rendering_) {
        prepared_.emplace_back();
        if (!PreparePolygon<Scale>(polygon, disp3dcnt, alpha_ref, prepared_.back())) {
            prepared_.pop_back();
            continue;
        }
        PreparedPolygon& p = prepared_.back();
        if (p.tex.format != 0u && (texture_loader_ || texture_dumper_)) {
            ReplaceTexture(polygon, p.tex);
        }
        total_rows += static_cast<uint32_t>(p.row_max - p.row_min + 1);
        const uint32_t index = static_cast<uint32_t>(prepared_.size() - 1u);
        if (p.translucent) {
            translucent_indices_.push_back(index);
            if (p.shadow) {
                has_shadow = true;
            }
        } else {
            opaque_indices_.push_back(index);
        }
    }

    const bool has_translucent = !translucent_indices_.empty();
    if (has_translucent && (frame_flags_ & 1u) == 0u) { // auto-sort translucent polygons by their screen position
        std::stable_sort(translucent_indices_.begin(), translucent_indices_.end(),
            [this](uint32_t a, uint32_t b) { return prepared_[a].sort_key < prepared_[b].sort_key; });
    }
    const bool need_opaque_id = frame_edges || has_shadow;
    const bool need_flags = frame_fog || frame_edges || has_shadow;
    static const uint32_t kAvailableCpus = AvailableCpuCount();
    const uint32_t lanes = threaded_ && kAvailableCpus >= 4u && total_rows >= 48u
        ? EnsureBandWorkers(std::min({Scale * 2u, kAvailableCpus - 1u, kMaxBands}))
        : 1u;

    RunBands(lanes, [&](ScanlineBand band) noexcept {
        RenderBand<Scale, Filter>(band, disp3dcnt, w_buffer, frame_aa, frame_edges, frame_fog, has_translucent,
            need_opaque_id, need_flags, !frame_edges);
    });
    if (frame_edges) {
        // Edge marking reads depth and polygon IDs in adjacent strips after every strip has finished geometry.
        RunBands(lanes, [&](ScanlineBand band) noexcept {
            MarkEdges<Scale>(band);
            if (frame_fog) ApplyFogBand<Scale>(disp3dcnt, band);
            ConvertColorBand<Scale>(band);
        });
    }
}


template <uint32_t Scale>
void Gpu3d::ClearBand(ScanlineBand band, uint16_t disp3dcnt, bool need_translucent_id, bool need_opaque_id,
    bool need_flags, bool need_coverage) noexcept {
    constexpr uint32_t kWidth = Gpu3d::kWidth * Scale;
    constexpr uint32_t kHeight = Gpu3d::kHeight * Scale;
    const auto reg16 = [this](uint32_t offset) {
        return static_cast<uint32_t>(frame_regs_[offset] | (frame_regs_[offset + 1u] << 8u));
    };
    const uint32_t clear = reg16(kClearColor) | (reg16(kClearColor + 2u) << 16u);
    const uint8_t clear_opaque_id = static_cast<uint8_t>((clear >> 24u) & 63u);
    const bool bitmap_mode = (disp3dcnt & (1u << 14)) != 0u;
    const uint32_t strip_rows = band.count == 1 ? kHeight : ScanlineBand::kStripRows;
    const uint32_t strip_step = strip_rows * band.count;
    const uint32_t first_strip = strip_rows * band.lane;
    const uint32_t clear_rgb = PackRgb5(clear);
    const uint8_t clear_alpha = static_cast<uint8_t>((clear >> 16u) & 31u);
    const uint32_t clear_depth = Depth15(reg16(kClearDepth) & 0x7FFFu);
    const uint8_t clear_fog = (clear & 0x8000u) != 0u ? kFog : 0u;

    for (uint32_t y0 = first_strip; y0 < kHeight; y0 += strip_step) {
        const uint32_t off = y0 * kWidth;
        const uint32_t count = strip_rows * kWidth;
        if (need_translucent_id) {
            std::memset(translucent_id_.data() + off, 0xFF, count);
        }
        if (need_coverage) {
            std::memset(coverage_.data() + off, 0, count);
        }
        if (need_opaque_id) {
            std::memset(opaque_id_.data() + off, clear_opaque_id, count);
        }
        if (!bitmap_mode) {
            if (need_flags) {
                std::memset(pixel_flags_.data() + off, clear_fog, count);
            }
            std::fill_n(rgb6_.data() + off, count, clear_rgb);
            std::memset(RenderAlpha<Scale>().data() + off, clear_alpha, count);
            std::fill_n(depth_.data() + off, count, clear_depth);
        } else {
            const uint32_t offset = reg16(kClearImageOffset);
            const uint8_t* tex = texture_copy_.data();
            for (uint32_t y = y0; y < y0 + strip_rows; ++y) {
                const uint32_t src_row = ((y / Scale + (offset >> 8u)) & 0xFFu) * 256u;
                const uint32_t dst_row = y * kWidth;
                for (uint32_t x = 0u; x < kWidth; ++x) {
                    const uint32_t texel = (src_row + ((x / Scale + offset) & 0xFFu)) * 2u;
                    const uint16_t color = ReadU16(tex + 0x40000u + texel);
                    const uint16_t depth = ReadU16(tex + 0x60000u + texel);
                    const uint32_t pixel = dst_row + x;
                    rgb6_[pixel] = PackRgb5(color);
                    RenderAlpha<Scale>()[pixel] = (color & 0x8000u) != 0u ? 31u : 0u;
                    depth_[pixel] = Depth15(depth & 0x7FFFu);
                    if (need_flags) {
                        pixel_flags_[pixel] = (depth & 0x8000u) != 0u ? kFog : 0u;
                    }
                }
            }
        }
    }
}


template <uint32_t Scale, bool Filter>
void Gpu3d::DrawPreparedPolygon(const PreparedPolygon& poly, uint16_t disp3dcnt, bool w_buffer, bool frame_aa, bool frame_edges,
    bool need_opaque_id, bool need_flags, ScanlineBand band) noexcept {
    constexpr uint32_t kWidth = Gpu3d::kWidth * Scale;
    constexpr uint32_t kHeight = Gpu3d::kHeight * Scale;
    if (!Filter && !poly.translucent && !poly.wireframe && !w_buffer && !poly.depth_equal && poly.mode == 0u) {
        if (!frame_aa) {
            switch (poly.tex.format) {
            case 0u: DrawOpaquePolygon<0u, false, Scale>(poly, frame_edges, need_opaque_id, need_flags, band); return;
            case 2u: DrawOpaquePolygon<2u, false, Scale>(poly, frame_edges, need_opaque_id, need_flags, band); return;
            case 3u: DrawOpaquePolygon<3u, false, Scale>(poly, frame_edges, need_opaque_id, need_flags, band); return;
            case 4u: DrawOpaquePolygon<4u, false, Scale>(poly, frame_edges, need_opaque_id, need_flags, band); return;
            case 5u: DrawOpaquePolygon<5u, false, Scale>(poly, frame_edges, need_opaque_id, need_flags, band); return;
            case 7u: DrawOpaquePolygon<7u, false, Scale>(poly, frame_edges, need_opaque_id, need_flags, band); return;
            default: break;
            }
        } else {
            switch (poly.tex.format) {
            case 0u: DrawOpaquePolygon<0u, true, Scale>(poly, frame_edges, need_opaque_id, need_flags, band); return;
            case 2u: DrawOpaquePolygon<2u, true, Scale>(poly, frame_edges, need_opaque_id, need_flags, band); return;
            case 3u: DrawOpaquePolygon<3u, true, Scale>(poly, frame_edges, need_opaque_id, need_flags, band); return;
            case 4u: DrawOpaquePolygon<4u, true, Scale>(poly, frame_edges, need_opaque_id, need_flags, band); return;
            case 5u: DrawOpaquePolygon<5u, true, Scale>(poly, frame_edges, need_opaque_id, need_flags, band); return;
            case 7u: DrawOpaquePolygon<7u, true, Scale>(poly, frame_edges, need_opaque_id, need_flags, band); return;
            default: break;
            }
        }
    }
    switch (poly.tex.format) {
    case 0u: DrawGeneralPolygon<0u, Scale, Filter>(poly, disp3dcnt, w_buffer, frame_aa, frame_edges, need_opaque_id, need_flags, band); return;
    case 1u: DrawGeneralPolygon<1u, Scale, Filter>(poly, disp3dcnt, w_buffer, frame_aa, frame_edges, need_opaque_id, need_flags, band); return;
    case 2u: DrawGeneralPolygon<2u, Scale, Filter>(poly, disp3dcnt, w_buffer, frame_aa, frame_edges, need_opaque_id, need_flags, band); return;
    case 3u: DrawGeneralPolygon<3u, Scale, Filter>(poly, disp3dcnt, w_buffer, frame_aa, frame_edges, need_opaque_id, need_flags, band); return;
    case 4u: DrawGeneralPolygon<4u, Scale, Filter>(poly, disp3dcnt, w_buffer, frame_aa, frame_edges, need_opaque_id, need_flags, band); return;
    case 5u: DrawGeneralPolygon<5u, Scale, Filter>(poly, disp3dcnt, w_buffer, frame_aa, frame_edges, need_opaque_id, need_flags, band); return;
    case 6u: DrawGeneralPolygon<6u, Scale, Filter>(poly, disp3dcnt, w_buffer, frame_aa, frame_edges, need_opaque_id, need_flags, band); return;
    case 7u: DrawGeneralPolygon<7u, Scale, Filter>(poly, disp3dcnt, w_buffer, frame_aa, frame_edges, need_opaque_id, need_flags, band); return;
    case kReplaced: DrawGeneralPolygon<kReplaced, Scale, false>(poly, disp3dcnt, w_buffer, frame_aa, frame_edges, need_opaque_id, need_flags, band); return;
    default: return;
    }
}


template <uint32_t Format, bool FrameAa, uint32_t Scale>
void Gpu3d::DrawOpaquePolygon(const PreparedPolygon& poly, bool frame_edges, bool need_opaque_id, bool need_flags,
    ScanlineBand band) noexcept {
    constexpr uint32_t kWidth = Gpu3d::kWidth * Scale;
    constexpr uint32_t kHeight = Gpu3d::kHeight * Scale;
    const uint8_t uid = static_cast<uint8_t>(poly.id);
    const uint32_t flat_rgb = static_cast<uint32_t>(poly.flat_r) | (static_cast<uint32_t>(poly.flat_g) << 8u) |
        (static_cast<uint32_t>(poly.flat_b) << 16u);
    const int32_t flat_r1 = poly.flat_r + 1;
    const int32_t flat_g1 = poly.flat_g + 1;
    const int32_t flat_b1 = poly.flat_b + 1;

    uint32_t* const rgb6_base = rgb6_.data();
    uint8_t* const alpha_base = RenderAlpha<Scale>().data();
    uint32_t* const depth_base = depth_.data();
    uint8_t* const opaque_id_base = opaque_id_.data();
    uint8_t* const flags_base = pixel_flags_.data();
    uint8_t* const coverage_base = coverage_.data();
    uint32_t* const behind_rgb_base = behind_rgb_.data();
    uint32_t* const behind_depth_base = behind_depth_.data();
    uint8_t* const behind_alpha_base = behind_alpha_.data();

    constexpr uint32_t kPalCount = Format == 2u ? 4u : (Format == 3u ? 16u : (Format == 4u ? 256u : 1u));
    uint32_t pal_rgb[kPalCount];
    bool use_pal_lut = false;
    if constexpr (Format == 2u || Format == 3u || Format == 4u) {
        if (poly.flat_color && (Format != 4u || (poly.row_max - poly.row_min) >= 8)) {
            use_pal_lut = true;
            const uint8_t* const pal_data = poly.tex.pal_data;
            if (poly.flat_white) {
                for (uint32_t i = 0u; i < kPalCount; ++i) {
                    pal_rgb[i] = PackRgb5(ReadU16(pal_data + i * 2u));
                }
            } else {
                for (uint32_t i = 0u; i < kPalCount; ++i) {
                    const uint16_t c = ReadU16(pal_data + i * 2u);
                    const uint32_t r = static_cast<uint32_t>(((static_cast<int32_t>(kExpand5[c & 31u]) + 1) * flat_r1 - 1) >> 6);
                    const uint32_t g = static_cast<uint32_t>(((static_cast<int32_t>(kExpand5[(c >> 5u) & 31u]) + 1) * flat_g1 - 1) >> 6);
                    const uint32_t b = static_cast<uint32_t>(((static_cast<int32_t>(kExpand5[(c >> 10u) & 31u]) + 1) * flat_b1 - 1) >> 6);
                    pal_rgb[i] = r | (g << 8u) | (b << 16u);
                }
            }
        }
    }

    LastTexel last_texel;
    std::array<RowPiece, 3> pieces; // out here so that rows do not clear it
    int32_t row = band.FirstRow(poly.row_min);
    while (row <= poly.row_max) {
        const int32_t strip_end = band.LastRow(row, poly.row_max);
        for (; row <= strip_end; ++row) {
        const double center = std::clamp(row + 0.5, poly.top, poly.bottom);
        if (!FindSpanEndpoints<Format>(poly.screen.data(), poly.count, center, poly.flat_color, false, pieces[0].left, pieces[0].right)) {
            continue;
        }
        const bool blend_edges = FrameAa && poly.antialias;
        pieces[0].first = blend_edges ? FastFloorToInt(pieces[0].left.x) : FastCeilToInt(pieces[0].left.x - 0.5);
        pieces[0].last = std::max(
            (blend_edges ? FastCeilToInt(pieces[0].right.x) : FastCeilToInt(pieces[0].right.x - 0.5)) - 1, pieces[0].first);
        RowEdge left_edge;
        RowEdge right_edge;
        const uint32_t piece_count = blend_edges ? FindRowEdges(poly, center, pieces, left_edge, right_edge) : 1u;
        for (uint32_t piece = 0u; piece < piece_count; ++piece) {
        const ScreenVertex left = pieces[piece].left;
        const ScreenVertex right = pieces[piece].right;
        const int32_t first_column = pieces[piece].first;
        const int32_t last_column = pieces[piece].last;
        // The outline's columns: up to the first of these, and from the second on.
        const int32_t outline_left = piece != 0u ? last_column : blend_edges ? std::max(left_edge.last, first_column) : first_column;
        const int32_t outline_right = blend_edges ? std::min(right_edge.first, last_column) : last_column;
        const int32_t col_start = std::max(first_column, 0);
        const int32_t col_end = std::min(last_column, static_cast<int32_t>(kWidth) - 1);
        if (col_start > col_end) {
            continue;
        }

        const double span = right.x - left.x;
        const double inv_span = span > 1e-9 ? 1.0 / span : 0.0;
        const bool const_w = left.inv_w == right.inv_w;
        const double span_w = const_w ? 1.0 / left.inv_w : 0.0;
        const double d_inv_w = right.inv_w - left.inv_w;
        const double d_depth = right.depth - left.depth;
        const double d_r = right.r - left.r;
        const double d_g = right.g - left.g;
        const double d_b = right.b - left.b;
        const double d_s = right.s - left.s;
        const double d_t = right.t - left.t;

        const uint32_t row_offset = static_cast<uint32_t>(row) * kWidth;
        uint32_t* const rgb6_row = rgb6_base + row_offset;
        uint8_t* const alpha_row = alpha_base + row_offset;
        uint32_t* const depth_row = depth_base + row_offset;
        uint8_t* const opaque_id_row = opaque_id_base + row_offset;
        uint8_t* const flags_row = flags_base + row_offset;
        uint8_t* const coverage_row = coverage_base + row_offset;
        uint32_t* const behind_rgb_row = behind_rgb_base + row_offset;
        uint32_t* const behind_depth_row = behind_depth_base + row_offset;
        uint8_t* const behind_alpha_row = behind_alpha_base + row_offset;

        const bool row_outline = frame_edges && (row == poly.first_row || row == poly.last_row);
#ifdef EMUGBDS_GPU3D_SSE2
        const __m128d v_left_st = _mm_set_pd(left.t, left.s);
        const __m128d v_d_st = _mm_set_pd(d_t, d_s);
#endif
        if constexpr (Format == 2u || Format == 3u || Format == 4u) {
            if (use_pal_lut && !need_opaque_id && !need_flags) {
                const uint8_t* const tex_data = poly.tex.tex_data;
                const uint32_t tex_base = poly.tex.base;
                const uint32_t width_shift = poly.tex.width_shift;
                const int32_t width_mask = poly.tex.width_mask;
                const int32_t height_mask = poly.tex.height_mask;
                const uint8_t wrap_s = poly.tex.wrap_s;
                const uint8_t wrap_t = poly.tex.wrap_t;
                const bool transparent0 = poly.tex.transparent0;
                const auto sample_idx = [&](int32_t u, int32_t v) noexcept -> uint32_t {
                    const uint32_t texel = static_cast<uint32_t>((v << width_shift) + u);
                    if constexpr (Format == 2u) {
                        return (tex_data[(tex_base + (texel >> 2u)) & 0x7FFFFu] >> ((texel & 3u) * 2u)) & 3u;
                    } else if constexpr (Format == 3u) {
                        return (tex_data[(tex_base + (texel >> 1u)) & 0x7FFFFu] >> ((texel & 1u) * 4u)) & 15u;
                    } else {
                        return tex_data[(tex_base + texel) & 0x7FFFFu];
                    }
                };
                const auto draw_edge = [&](int32_t column) noexcept {
                    double coverage = 1.0;
                    if (blend_edges) {
                        coverage = Coverage(column, left_edge, right_edge);
                        if (piece != 0u && coverage <= 0.0) {
                            return;
                        }
                    }
                    const double t = Clamp01((static_cast<double>(column) + 0.5 - left.x) * inv_span);
                    const uint32_t depth = static_cast<uint32_t>(left.depth + d_depth * t);
                    const bool depth_ok = depth < depth_row[column];
                    bool behind_edge = false;
                    if (!depth_ok) {
                        if constexpr (!FrameAa) {
                            return;
                        } else {
                            if (coverage_row[column] == 0u || depth >= behind_depth_row[column]) {
                                return;
                            }
                            behind_edge = true;
                        }
                    }
                    const double w = const_w ? span_w : 1.0 / (left.inv_w + d_inv_w * t);
                    int32_t fs, ft;
#ifdef EMUGBDS_GPU3D_SSE2
                    FloorPair(v_left_st, v_d_st, t, w, fs, ft);
#else
                    fs = FastFloorToInt((left.s + d_s * t) * w);
                    ft = FastFloorToInt((left.t + d_t * t) * w);
#endif
                    const int32_t u = WrapCoord(fs >> 4, width_mask, wrap_s);
                    const int32_t v = WrapCoord(ft >> 4, height_mask, wrap_t);
                    const uint32_t index = sample_idx(u, v);
                    if (transparent0 && index == 0u) {
                        return;
                    }
                    const uint32_t rgb = pal_rgb[index];
                    if constexpr (FrameAa) {
                        if (behind_edge) {
                            behind_rgb_row[column] = rgb;
                            behind_depth_row[column] = depth;
                            behind_alpha_row[column] = 31u;
                            return;
                        }
                        if (coverage < 1.0) {
                            behind_rgb_row[column] = rgb6_row[column];
                            behind_depth_row[column] = depth_row[column];
                            behind_alpha_row[column] = alpha_row[column];
                            coverage_row[column] = CoverageByte(coverage);
                        } else {
                            coverage_row[column] = 0u;
                        }
                    }
                    rgb6_row[column] = rgb;
                    alpha_row[column] = 31u;
                    depth_row[column] = depth;
                };
                for (int32_t column = col_start; column <= std::min(outline_left, col_end); ++column) {
                    draw_edge(column);
                }
                const int32_t in_start = std::max(col_start, outline_left + 1);
                const int32_t in_end = std::min(col_end, outline_right - 1);
                if (in_start <= in_end) {
                    const bool both_repeat = wrap_s == 1u && wrap_t == 1u;
                    int32_t column = in_start;
#ifdef EMUGBDS_GPU3D_SSE2
                    if (column + 1 <= in_end) {
                        const __m128d v_left_x = _mm_set1_pd(left.x);
                        const __m128d v_inv_span = _mm_set1_pd(inv_span);
                        const __m128d v_left_depth = _mm_set1_pd(left.depth);
                        const __m128d v_d_depth = _mm_set1_pd(d_depth);
                        const __m128d v_left_inv_w = _mm_set1_pd(left.inv_w);
                        const __m128d v_d_inv_w = _mm_set1_pd(d_inv_w);
                        const __m128d v_left_s = _mm_set1_pd(left.s);
                        const __m128d v_d_s = _mm_set1_pd(d_s);
                        const __m128d v_left_t = _mm_set1_pd(left.t);
                        const __m128d v_d_t = _mm_set1_pd(d_t);
                        const __m128d v_one = _mm_set1_pd(1.0);
                        const __m128d v_two = _mm_set1_pd(2.0);
                        const __m128d v_span_w = _mm_set1_pd(span_w);
                        __m128d v_col = _mm_set_pd(static_cast<double>(column) + 1.5, static_cast<double>(column) + 0.5);
                        const auto write_pix = [&](int32_t col, uint32_t d, int32_t fs, int32_t ft, bool ok, bool beh) noexcept {
                            if (ok) {
                                const int32_t u = both_repeat ? ((fs >> 4) & width_mask) : WrapCoord(fs >> 4, width_mask, wrap_s);
                                const int32_t v = both_repeat ? ((ft >> 4) & height_mask) : WrapCoord(ft >> 4, height_mask, wrap_t);
                                const uint32_t index = sample_idx(u, v);
                                if (!(transparent0 && index == 0u)) {
                                    rgb6_row[col] = pal_rgb[index];
                                    alpha_row[col] = 31u;
                                    depth_row[col] = d;
                                    if constexpr (FrameAa) {
                                        coverage_row[col] = 0u;
                                    }
                                }
                            } else if constexpr (FrameAa) {
                                if (beh) {
                                    const int32_t u = both_repeat ? ((fs >> 4) & width_mask) : WrapCoord(fs >> 4, width_mask, wrap_s);
                                    const int32_t v = both_repeat ? ((ft >> 4) & height_mask) : WrapCoord(ft >> 4, height_mask, wrap_t);
                                    const uint32_t index = sample_idx(u, v);
                                    if (!(transparent0 && index == 0u)) {
                                        behind_rgb_row[col] = pal_rgb[index];
                                        behind_depth_row[col] = d;
                                        behind_alpha_row[col] = 31u;
                                    }
                                }
                            }
                        };
                        for (; column + 1 <= in_end; column += 2, v_col = _mm_add_pd(v_col, v_two)) {
                            const __m128d vt = _mm_mul_pd(_mm_sub_pd(v_col, v_left_x), v_inv_span);
                            const __m128i vd = _mm_cvttpd_epi32(_mm_add_pd(v_left_depth, _mm_mul_pd(v_d_depth, vt)));
                            const uint32_t d0 = static_cast<uint32_t>(_mm_cvtsi128_si32(vd));
                            const uint32_t d1 = static_cast<uint32_t>(_mm_cvtsi128_si32(_mm_srli_si128(vd, 4)));
                            const bool ok0 = d0 < depth_row[column];
                            const bool ok1 = d1 < depth_row[column + 1];
                            const bool beh0 = FrameAa && !ok0 && coverage_row[column] != 0u && d0 < behind_depth_row[column];
                            const bool beh1 = FrameAa && !ok1 && coverage_row[column + 1] != 0u && d1 < behind_depth_row[column + 1];
                            if (!(ok0 || ok1 || beh0 || beh1)) {
                                continue;
                            }
                            const __m128d vw = const_w ? v_span_w : _mm_div_pd(v_one, _mm_add_pd(v_left_inv_w, _mm_mul_pd(v_d_inv_w, vt)));
                            const __m128d vs = _mm_mul_pd(_mm_add_pd(v_left_s, _mm_mul_pd(v_d_s, vt)), vw);
                            const __m128d vtv = _mm_mul_pd(_mm_add_pd(v_left_t, _mm_mul_pd(v_d_t, vt)), vw);
                            int32_t fs0, fs1, ft0, ft1;
                            Floor2(vs, fs0, fs1);
                            Floor2(vtv, ft0, ft1);
                            write_pix(column, d0, fs0, ft0, ok0, beh0);
                            write_pix(column + 1, d1, fs1, ft1, ok1, beh1);
                        }
                    }
#endif
                    double col_center = static_cast<double>(column) + 0.5;
                    for (; column <= in_end; ++column, col_center += 1.0) {
                        const double t = (col_center - left.x) * inv_span;
                        const uint32_t depth = static_cast<uint32_t>(left.depth + d_depth * t);
                        if (depth >= depth_row[column]) {
                            if constexpr (FrameAa) {
                                if (coverage_row[column] != 0u && depth < behind_depth_row[column]) {
                                    const double w = const_w ? span_w : 1.0 / (left.inv_w + d_inv_w * t);
                                    int32_t fs, ft;
#ifdef EMUGBDS_GPU3D_SSE2
                                    FloorPair(v_left_st, v_d_st, t, w, fs, ft);
#else
                                    fs = FastFloorToInt((left.s + d_s * t) * w);
                                    ft = FastFloorToInt((left.t + d_t * t) * w);
#endif
                                    const int32_t u = both_repeat ? ((fs >> 4) & width_mask) : WrapCoord(fs >> 4, width_mask, wrap_s);
                                    const int32_t v = both_repeat ? ((ft >> 4) & height_mask) : WrapCoord(ft >> 4, height_mask, wrap_t);
                                    const uint32_t index = sample_idx(u, v);
                                    if (!(transparent0 && index == 0u)) {
                                        behind_rgb_row[column] = pal_rgb[index];
                                        behind_depth_row[column] = depth;
                                        behind_alpha_row[column] = 31u;
                                    }
                                }
                            }
                            continue;
                        }
                        const double w = const_w ? span_w : 1.0 / (left.inv_w + d_inv_w * t);
                        int32_t fs, ft;
#ifdef EMUGBDS_GPU3D_SSE2
                        FloorPair(v_left_st, v_d_st, t, w, fs, ft);
#else
                        fs = FastFloorToInt((left.s + d_s * t) * w);
                        ft = FastFloorToInt((left.t + d_t * t) * w);
#endif
                        const int32_t u = both_repeat ? ((fs >> 4) & width_mask) : WrapCoord(fs >> 4, width_mask, wrap_s);
                        const int32_t v = both_repeat ? ((ft >> 4) & height_mask) : WrapCoord(ft >> 4, height_mask, wrap_t);
                        const uint32_t index = sample_idx(u, v);
                        if (transparent0 && index == 0u) {
                            continue;
                        }
                        rgb6_row[column] = pal_rgb[index];
                        alpha_row[column] = 31u;
                        depth_row[column] = depth;
                        if constexpr (FrameAa) {
                            coverage_row[column] = 0u;
                        }
                    }
                }
                for (int32_t column = std::max(in_start, outline_right); column <= col_end; ++column) { // not already drawn as the left edge
                    draw_edge(column);
                }
                continue;
            }
        }
        double col_center = static_cast<double>(col_start) + 0.5;
        for (int32_t column = col_start; column <= col_end; ++column, col_center += 1.0) {
            const bool on_outline = column <= outline_left || column >= outline_right;
            const double coverage = blend_edges && on_outline ? Coverage(column, left_edge, right_edge) : 1.0;
            if (piece != 0u && coverage <= 0.0) {
                continue;
            }
            const double t = Clamp01((col_center - left.x) * inv_span);
            const uint32_t depth = static_cast<uint32_t>(left.depth + d_depth * t);
            const bool depth_ok = depth < depth_row[column];
            bool behind_edge = false;
            if (!depth_ok) {
                if constexpr (!FrameAa) {
                    continue;
                } else {
                    if (coverage_row[column] == 0u || depth >= behind_depth_row[column]) {
                        continue;
                    }
                    behind_edge = true;
                }
            }

            uint32_t rgb;
            if constexpr (Format == 0u) {
                if (poly.flat_color) {
                    rgb = flat_rgb;
                } else {
                    const double w = const_w ? span_w : 1.0 / (left.inv_w + d_inv_w * t);
                    const int32_t red = Clamp63(static_cast<int32_t>((left.r + d_r * t) * w + 0.5));
                    const int32_t green = Clamp63(static_cast<int32_t>((left.g + d_g * t) * w + 0.5));
                    const int32_t blue = Clamp63(static_cast<int32_t>((left.b + d_b * t) * w + 0.5));
                    rgb = static_cast<uint32_t>(red) | (static_cast<uint32_t>(green) << 8u) | (static_cast<uint32_t>(blue) << 16u);
                }
            } else {
                const double w = const_w ? span_w : 1.0 / (left.inv_w + d_inv_w * t);
                int32_t fs, ft;
#ifdef EMUGBDS_GPU3D_SSE2
                FloorPair(v_left_st, v_d_st, t, w, fs, ft);
#else
                fs = FastFloorToInt((left.s + d_s * t) * w);
                ft = FastFloorToInt((left.t + d_t * t) * w);
#endif
                const int32_t u = WrapCoord(fs >> 4, poly.tex.width_mask, poly.tex.wrap_s);
                const int32_t v = WrapCoord(ft >> 4, poly.tex.height_mask, poly.tex.wrap_t);
                int32_t tr, tg, tb, ta;
                SampleNearest<Format, Scale>(poly.tex, u, v, last_texel, tr, tg, tb, ta);
                if (ta == 0) {
                    continue;
                }
                int32_t red, green, blue;
                if (poly.flat_white) {
                    red = tr;
                    green = tg;
                    blue = tb;
                } else if (poly.flat_color) {
                    red = ((tr + 1) * flat_r1 - 1) >> 6;
                    green = ((tg + 1) * flat_g1 - 1) >> 6;
                    blue = ((tb + 1) * flat_b1 - 1) >> 6;
                } else {
                    const int32_t vr = Clamp63(static_cast<int32_t>((left.r + d_r * t) * w + 0.5));
                    const int32_t vg = Clamp63(static_cast<int32_t>((left.g + d_g * t) * w + 0.5));
                    const int32_t vb = Clamp63(static_cast<int32_t>((left.b + d_b * t) * w + 0.5));
                    red = ((tr + 1) * (vr + 1) - 1) >> 6;
                    green = ((tg + 1) * (vg + 1) - 1) >> 6;
                    blue = ((tb + 1) * (vb + 1) - 1) >> 6;
                }
                rgb = static_cast<uint32_t>(red) | (static_cast<uint32_t>(green) << 8u) | (static_cast<uint32_t>(blue) << 16u);
            }

            if constexpr (FrameAa) {
                if (behind_edge) {
                    behind_rgb_row[column] = rgb;
                    behind_depth_row[column] = depth;
                    behind_alpha_row[column] = 31u;
                    continue;
                }
                if (coverage < 1.0) {
                    behind_rgb_row[column] = rgb6_row[column];
                    behind_depth_row[column] = depth_row[column];
                    behind_alpha_row[column] = alpha_row[column];
                    coverage_row[column] = CoverageByte(coverage);
                } else {
                    coverage_row[column] = 0u;
                }
            }
            rgb6_row[column] = rgb;
            alpha_row[column] = 31u;
            depth_row[column] = depth;
            if (need_opaque_id) {
                opaque_id_row[column] = uid;
            }
            if (need_flags) {
                const bool outline = frame_edges && (row_outline || on_outline);
                flags_row[column] = static_cast<uint8_t>(poly.fog | (outline ? kEdge : 0u));
            }
        }
        }
        }
        row += (band.count - 1) * ScanlineBand::kStripRows;
    }
}


template <uint32_t Format, uint32_t Scale, bool Filter>
void Gpu3d::DrawGeneralPolygon(const PreparedPolygon& poly, uint16_t disp3dcnt, bool w_buffer, bool frame_aa, bool frame_edges,
    bool need_opaque_id, bool need_flags, ScanlineBand band) noexcept {
    constexpr uint32_t kWidth = Gpu3d::kWidth * Scale;
    constexpr uint32_t kHeight = Gpu3d::kHeight * Scale;
    const bool highlight = (disp3dcnt & 2u) != 0u;
    const int32_t alpha_ref = (disp3dcnt & 4u) != 0u ? frame_regs_[kAlphaTestRef] & 31 : 0;
    const bool blending = (disp3dcnt & 8u) != 0u;
    const uint8_t uid = static_cast<uint8_t>(poly.id);

    uint32_t* const rgb6_base = rgb6_.data();
    uint8_t* const alpha_base = RenderAlpha<Scale>().data();
    uint32_t* const depth_base = depth_.data();
    int8_t* const translucent_id_base = translucent_id_.data();
    uint8_t* const opaque_id_base = opaque_id_.data();
    uint8_t* const flags_base = pixel_flags_.data();
    uint8_t* const coverage_base = coverage_.data();
    uint32_t* const behind_rgb_base = behind_rgb_.data();
    uint32_t* const behind_depth_base = behind_depth_.data();
    uint8_t* const behind_alpha_base = behind_alpha_.data();

    LastTexel last_texel;
    std::array<RowPiece, 3> pieces; // out here so that rows do not clear it
    int32_t row = band.FirstRow(poly.row_min);
    while (row <= poly.row_max) {
        const int32_t strip_end = band.LastRow(row, poly.row_max);
        for (; row <= strip_end; ++row) {
        const double center = std::clamp(row + 0.5, poly.top, poly.bottom);
        if (!FindSpanEndpoints<Format>(poly.screen.data(), poly.count, center, poly.flat_color, w_buffer, pieces[0].left, pieces[0].right)) {
            continue;
        }
        const bool blend_edges = poly.antialias;
        pieces[0].first = blend_edges ? FastFloorToInt(pieces[0].left.x) : FastCeilToInt(pieces[0].left.x - 0.5);
        pieces[0].last = std::max(
            (blend_edges ? FastCeilToInt(pieces[0].right.x) : FastCeilToInt(pieces[0].right.x - 0.5)) - 1, pieces[0].first);
        RowEdge left_edge;
        RowEdge right_edge;
        const uint32_t piece_count = blend_edges ? FindRowEdges(poly, center, pieces, left_edge, right_edge) : 1u;
        for (uint32_t piece = 0u; piece < piece_count; ++piece) {
        const ScreenVertex left = pieces[piece].left;
        const ScreenVertex right = pieces[piece].right;
        const int32_t first_column = pieces[piece].first;
        const int32_t last_column = pieces[piece].last;
        const int32_t outline_left = piece != 0u ? last_column : blend_edges ? std::max(left_edge.last, first_column) : first_column;
        const int32_t outline_right = blend_edges ? std::min(right_edge.first, last_column) : last_column;
        const int32_t col_start = std::max(first_column, 0);
        const int32_t col_end = std::min(last_column, static_cast<int32_t>(kWidth) - 1);
        if (col_start > col_end) {
            continue;
        }

        const double span = right.x - left.x;
        const double inv_span = span > 1e-9 ? 1.0 / span : 0.0;
        const bool const_w = left.inv_w == right.inv_w;
        const double span_w = const_w ? 1.0 / left.inv_w : 0.0;
        const double d_inv_w = right.inv_w - left.inv_w;
        const double d_depth = right.depth - left.depth;
        const double d_r = right.r - left.r;
        const double d_g = right.g - left.g;
        const double d_b = right.b - left.b;
        const double d_s = right.s - left.s;
        const double d_t = right.t - left.t;

        const uint32_t row_offset = static_cast<uint32_t>(row) * kWidth;
        uint32_t* const rgb6_row = rgb6_base + row_offset;
        uint8_t* const alpha_row = alpha_base + row_offset;
        uint32_t* const depth_row = depth_base + row_offset;
        int8_t* const translucent_id_row = translucent_id_base + row_offset;
        uint8_t* const opaque_id_row = opaque_id_base + row_offset;
        uint8_t* const flags_row = flags_base + row_offset;
        uint8_t* const coverage_row = coverage_base + row_offset;
        uint32_t* const behind_rgb_row = behind_rgb_base + row_offset;
        uint32_t* const behind_depth_row = behind_depth_base + row_offset;
        uint8_t* const behind_alpha_row = behind_alpha_base + row_offset;

        const bool row_outline = row == poly.first_row || row == poly.last_row;
        const bool early_translucent_id = poly.vertex_alpha < 31 && poly.mode == 0u && !poly.shadow;
#ifdef EMUGBDS_GPU3D_SSE2
        const __m128d v_left_st = _mm_set_pd(left.t, left.s);
        const __m128d v_d_st = _mm_set_pd(d_t, d_s);
#endif
        double col_center = static_cast<double>(col_start) + 0.5;
        for (int32_t column = col_start; column <= col_end; ++column, col_center += 1.0) {
            if (poly.wireframe && !row_outline && column != first_column && column != last_column) {
                continue;
            }
            const bool on_outline = column <= outline_left || column >= outline_right;
            const double coverage = blend_edges && on_outline ? Coverage(column, left_edge, right_edge) : 1.0;
            if (piece != 0u && coverage <= 0.0) {
                continue;
            }
            if (early_translucent_id && translucent_id_row[column] == poly.id) {
                continue;
            }
            const double t = Clamp01((col_center - left.x) * inv_span);
            double w = 0.0;
            uint32_t depth;
            if (w_buffer) {
                w = const_w ? span_w : 1.0 / (left.inv_w + d_inv_w * t);
                depth = static_cast<uint32_t>(std::clamp(w, 0.0, 16777215.0));
            } else {
                depth = static_cast<uint32_t>(left.depth + d_depth * t);
            }
            const uint32_t cur_depth = depth_row[column];
            const bool depth_ok = poly.depth_equal
                ? (depth > cur_depth ? depth - cur_depth : cur_depth - depth) <= 0x200u
                : depth < cur_depth;
            if (poly.shadow) {
                uint8_t& flags = flags_row[column];
                if (poly.id == 0) {
                    if (depth_ok) {
                        flags = static_cast<uint8_t>(flags | kStencil);
                    }
                    continue;
                }
                if ((flags & kStencil) != 0u) {
                    flags = static_cast<uint8_t>(flags & ~kStencil);
                    continue;
                }
                if (opaque_id_row[column] == uid) {
                    continue;
                }
            }
            const bool behind_edge = !depth_ok && frame_aa && !poly.translucent && !poly.shadow &&
                coverage_row[column] != 0u && depth < behind_depth_row[column];
            if (!depth_ok && !behind_edge) {
                continue;
            }

            if (!w_buffer && (!poly.flat_color || Format != 0u)) {
                w = const_w ? span_w : 1.0 / (left.inv_w + d_inv_w * t);
            }
            int32_t red, green, blue;
            if (poly.flat_color) {
                red = poly.flat_r;
                green = poly.flat_g;
                blue = poly.flat_b;
            } else {
                red = Clamp63(static_cast<int32_t>((left.r + d_r * t) * w + 0.5));
                green = Clamp63(static_cast<int32_t>((left.g + d_g * t) * w + 0.5));
                blue = Clamp63(static_cast<int32_t>((left.b + d_b * t) * w + 0.5));
            }
            int32_t alpha = poly.vertex_alpha;
            int32_t toon_r = 0, toon_g = 0, toon_b = 0;
            if (poly.mode == 2u) {
                const uint32_t entry = kToonTable + static_cast<uint32_t>(red >> 1) * 2u;
                const uint32_t toon = frame_regs_[entry] | (frame_regs_[entry + 1u] << 8u);
                toon_r = kExpand5[toon & 31u];
                toon_g = kExpand5[(toon >> 5u) & 31u];
                toon_b = kExpand5[(toon >> 10u) & 31u];
                // Highlight shades the texture with the red component as a grey and adds the table colour below.
                // GBATEK has it multiply by the table colour too, but Golden Sun Dark Dawn's title logo has a
                // black table, and would be a black hole.
                green = highlight ? red : toon_g;
                blue = highlight ? red : toon_b;
                red = highlight ? red : toon_r;
            }
            if constexpr (Format != 0u) {
                int32_t tr, tg, tb, ta;
                if constexpr (Format == kReplaced) {
                    SampleImage(poly.tex, (left.s + d_s * t) * w / 16.0, (left.t + d_t * t) * w / 16.0, tr, tg, tb, ta);
                } else if constexpr (Filter) {
                    const double ss = (left.s + d_s * t) * w / 16.0 - 0.5;
                    const double tt = (left.t + d_t * t) * w / 16.0 - 0.5;
                    const int32_t su = FastFloorToInt(ss), tv = FastFloorToInt(tt);
                    const double fx = ss - su, fy = tt - tv;
                    double aa = 0, rr = 0, gg = 0, bb = 0;
                    for (int j = 0; j < 2; ++j) for (int i = 0; i < 2; ++i) {
                        int32_t r, g, b, a;
                        SampleTexel<Format>(poly.tex,
                            WrapCoord(su + i, poly.tex.width_mask, poly.tex.wrap_s),
                            WrapCoord(tv + j, poly.tex.height_mask, poly.tex.wrap_t), r, g, b, a);
                        const double weight = (i ? fx : 1 - fx) * (j ? fy : 1 - fy) * a;
                        aa += weight; rr += r * weight; gg += g * weight; bb += b * weight;
                    }
                    // Premultiplied interpolation prevents transparent texels bleeding their RGB into edges.
                    ta = static_cast<int32_t>(aa + 0.5);
                    tr = aa > 0 ? static_cast<int32_t>(rr / aa + 0.5) : 0;
                    tg = aa > 0 ? static_cast<int32_t>(gg / aa + 0.5) : 0;
                    tb = aa > 0 ? static_cast<int32_t>(bb / aa + 0.5) : 0;
                } else {
                    int32_t fs, ft;
#ifdef EMUGBDS_GPU3D_SSE2
                    FloorPair(v_left_st, v_d_st, t, w, fs, ft);
#else
                    fs = FastFloorToInt((left.s + d_s * t) * w);
                    ft = FastFloorToInt((left.t + d_t * t) * w);
#endif
                    const int32_t u = WrapCoord(fs >> 4, poly.tex.width_mask, poly.tex.wrap_s);
                    const int32_t v = WrapCoord(ft >> 4, poly.tex.height_mask, poly.tex.wrap_t);
                    SampleNearest<Format, Scale>(poly.tex, u, v, last_texel, tr, tg, tb, ta);
                }
                if (poly.mode == 1u) { // decal
                    if (ta == 31) {
                        red = tr;
                        green = tg;
                        blue = tb;
                    } else if (ta != 0) {
                        const int32_t ratio = ta * 2 + 1; // the texel's alpha in 6 bits
                        red = (tr * ratio + red * (63 - ratio)) >> 6;
                        green = (tg * ratio + green * (63 - ratio)) >> 6;
                        blue = (tb * ratio + blue * (63 - ratio)) >> 6;
                    }
                } else {
                    if (poly.mode == 0u && poly.flat_white) {
                        red = tr;
                        green = tg;
                        blue = tb;
                    } else {
                        red = ((tr + 1) * (red + 1) - 1) >> 6;
                        green = ((tg + 1) * (green + 1) - 1) >> 6;
                        blue = ((tb + 1) * (blue + 1) - 1) >> 6;
                    }
                    alpha = ((ta + 1) * (alpha + 1) - 1) >> 5;
                }
            }
            if (poly.mode == 2u && highlight) {
                red = std::min(red + toon_r, 63);
                green = std::min(green + toon_g, 63);
                blue = std::min(blue + toon_b, 63);
            }
            if (alpha <= alpha_ref || alpha == 0) {
                continue;
            }
            const uint32_t rgb = static_cast<uint32_t>(red) | (static_cast<uint32_t>(green) << 8u) | (static_cast<uint32_t>(blue) << 16u);
            if (behind_edge) {
                if (alpha == 31) {
                    behind_rgb_row[column] = rgb;
                    behind_depth_row[column] = depth;
                    behind_alpha_row[column] = 31u;
                }
                continue;
            }
            if (alpha < 31) {
                if (translucent_id_row[column] == poly.id) {
                    continue;
                }
                const uint32_t old_alpha = alpha_row[column];
                if (blending && old_alpha != 0u) {
                    const uint32_t old = rgb6_row[column];
                    const uint32_t a1 = static_cast<uint32_t>(alpha + 1);
                    const uint32_t a2 = static_cast<uint32_t>(31 - alpha);
                    const uint32_t mr = (static_cast<uint32_t>(red) * a1 + (old & 0x3Fu) * a2) >> 5u;
                    const uint32_t mg = (static_cast<uint32_t>(green) * a1 + ((old >> 8u) & 0x3Fu) * a2) >> 5u;
                    const uint32_t mb = (static_cast<uint32_t>(blue) * a1 + ((old >> 16u) & 0x3Fu) * a2) >> 5u;
                    rgb6_row[column] = mr | (mg << 8u) | (mb << 16u);
                    alpha_row[column] = static_cast<uint8_t>(std::max<uint32_t>(static_cast<uint32_t>(alpha), old_alpha));
                } else {
                    rgb6_row[column] = rgb;
                    alpha_row[column] = static_cast<uint8_t>(alpha);
                }
                if (poly.update_translucent_depth) {
                    depth_row[column] = depth;
                }
                translucent_id_row[column] = poly.id;
                if (need_flags) {
                    flags_row[column] = static_cast<uint8_t>(flags_row[column] & (poly.fog | kEdge | kStencil));
                }
            } else {
                if (frame_aa) {
                    if (coverage < 1.0) {
                        behind_rgb_row[column] = rgb6_row[column];
                        behind_depth_row[column] = depth_row[column];
                        behind_alpha_row[column] = alpha_row[column];
                        coverage_row[column] = CoverageByte(coverage);
                    } else {
                        coverage_row[column] = 0u;
                    }
                }
                rgb6_row[column] = rgb;
                alpha_row[column] = 31u;
                depth_row[column] = depth;
                if (poly.translucent) {
                    translucent_id_row[column] = -1;
                }
                if (need_opaque_id) {
                    opaque_id_row[column] = uid;
                }
                if (need_flags) {
                    const bool outline = frame_edges && (row_outline || on_outline);
                    flags_row[column] = static_cast<uint8_t>((flags_row[column] & kStencil) | poly.fog | (outline ? kEdge : 0u));
                }
            }
        }
        }
        }
        row += (band.count - 1) * ScanlineBand::kStripRows;
    }
}


template <uint32_t Scale>
void Gpu3d::ResolveAntialiasingBand(ScanlineBand band) noexcept {
    constexpr uint32_t kWidth = Gpu3d::kWidth * Scale;
    constexpr uint32_t kHeight = Gpu3d::kHeight * Scale;
    const uint8_t* const cov = coverage_.data();
    const uint8_t* const behind_alpha = behind_alpha_.data();
    const uint32_t* const behind_rgb = behind_rgb_.data();
    uint32_t* const rgb6 = rgb6_.data();
    uint8_t* const alpha = RenderAlpha<Scale>().data();
    const uint32_t strip_rows = band.count == 1 ? kHeight : ScanlineBand::kStripRows;
    const uint32_t strip_step = strip_rows * band.count;
    const uint32_t first_strip = strip_rows * band.lane;
    for (uint32_t y0 = first_strip; y0 < kHeight; y0 += strip_step) {
        const uint32_t start = y0 * kWidth;
        const uint32_t end = start + strip_rows * kWidth;
        for (uint32_t pixel = start; pixel < end; ++pixel) {
            const uint32_t coverage = cov[pixel];
            if (coverage == 0u) {
                continue;
            }
            if (behind_alpha[pixel] == 0u) { // nothing behind: the edge becomes translucent
                alpha[pixel] = static_cast<uint8_t>(std::max<uint32_t>(1u, (coverage * 31u + 127u) / 255u));
                continue;
            }
            const uint32_t front = rgb6[pixel];
            const uint32_t back = behind_rgb[pixel];
            const uint32_t inv = 255u - coverage;
            const uint32_t mr = ((front & 0x3Fu) * coverage + (back & 0x3Fu) * inv + 127u) / 255u;
            const uint32_t mg = (((front >> 8u) & 0x3Fu) * coverage + ((back >> 8u) & 0x3Fu) * inv + 127u) / 255u;
            const uint32_t mb = (((front >> 16u) & 0x3Fu) * coverage + ((back >> 16u) & 0x3Fu) * inv + 127u) / 255u;
            rgb6[pixel] = mr | (mg << 8u) | (mb << 16u);
        }
    }
}


template <uint32_t Scale>
void Gpu3d::MarkEdges(ScanlineBand band) noexcept {
    constexpr uint32_t kWidth = Gpu3d::kWidth * Scale;
    constexpr uint32_t kHeight = Gpu3d::kHeight * Scale;
    // An outline pixel takes its ID's edge colour when a neighbour (up, down, left, right) has
    // another ID and is farther away; beyond the screen the neighbour is the rear plane.
    const uint32_t clear_id = frame_regs_[kClearColor + 3u] & 63u; // CLEAR_COLOR bits 24-29
    const uint32_t clear_depth = Depth15((frame_regs_[kClearDepth] | (frame_regs_[kClearDepth + 1u] << 8u)) & 0x7FFFu);
    uint32_t edge_colors[8];
    for (uint32_t i = 0u; i < 8u; ++i) {
        const uint32_t entry = kEdgeColor + i * 2u;
        edge_colors[i] = PackRgb5(frame_regs_[entry] | (frame_regs_[entry + 1u] << 8u));
    }
    const uint8_t* const flags = pixel_flags_.data();
    const uint8_t* const opaque_id = opaque_id_.data();
    const uint32_t* const depth = depth_.data();
    uint32_t* const rgb6 = rgb6_.data();
    const uint32_t strip_rows = band.count == 1 ? kHeight : ScanlineBand::kStripRows;
    for (uint32_t first = strip_rows * band.lane; first < kHeight; first += strip_rows * band.count) {
        for (uint32_t y = first; y < first + strip_rows; ++y) {
            const uint32_t row_base = y * kWidth;
            for (uint32_t x = 0u; x < kWidth; ++x) {
                const uint32_t pixel = row_base + x;
                if ((flags[pixel] & kEdge) == 0u) {
                    continue;
                }
                const uint8_t pid = opaque_id[pixel];
                const uint32_t pd = depth[pixel];
                const bool mark =
                    ((x > 0u ? opaque_id[pixel - 1u] : clear_id) != pid && pd < (x > 0u ? depth[pixel - 1u] : clear_depth)) ||
                    ((x + 1u < kWidth ? opaque_id[pixel + 1u] : clear_id) != pid && pd < (x + 1u < kWidth ? depth[pixel + 1u] : clear_depth)) ||
                    ((y > 0u ? opaque_id[pixel - kWidth] : clear_id) != pid && pd < (y > 0u ? depth[pixel - kWidth] : clear_depth)) ||
                    ((y + 1u < kHeight ? opaque_id[pixel + kWidth] : clear_id) != pid && pd < (y + 1u < kHeight ? depth[pixel + kWidth] : clear_depth));
                if (mark) {
                    rgb6[pixel] = edge_colors[pid >> 3u];
                }
            }
        }
    }
}


template <uint32_t Scale>
void Gpu3d::ApplyFogBand(uint16_t disp3dcnt, ScanlineBand band) noexcept {
    constexpr uint32_t kWidth = Gpu3d::kWidth * Scale;
    constexpr uint32_t kHeight = Gpu3d::kHeight * Scale;
    // Density from the 32-entry table at FOG_OFFSET + FOG_STEP * (n + 1), linear in between, then
    // (fog * density + pixel * (128 - density)) / 128 (GBATEK "Toon, Edge, Fog, Alpha-Blending").
    const uint32_t fog_color = frame_regs_[kFogColor] | (frame_regs_[kFogColor + 1u] << 8u);
    const int32_t fog_alpha = frame_regs_[kFogColor + 2u] & 31;
    const int32_t fog_r = kExpand5[fog_color & 31u];
    const int32_t fog_g = kExpand5[(fog_color >> 5u) & 31u];
    const int32_t fog_b = kExpand5[(fog_color >> 10u) & 31u];
    const int32_t offset = (frame_regs_[kFogOffset] | (frame_regs_[kFogOffset + 1u] << 8u)) & 0x7FFF;
    const uint32_t fog_shift = (disp3dcnt >> 8u) & 15u;
    const int32_t step = 0x400 >> fog_shift;
    const bool alpha_only = (disp3dcnt & (1u << 6)) != 0u;
    int32_t table[32];
    for (uint32_t i = 0u; i < 32u; ++i) {
        table[i] = static_cast<int32_t>(frame_regs_[kFogTable + i] & 0x7Fu);
    }
    const int32_t min_z = offset + step;
    const int32_t max_z = offset + step * 32;
    const uint32_t step_shift = 10u - fog_shift;
    const int32_t step_mask = step - 1;
    const uint8_t* const flags = pixel_flags_.data();
    const uint32_t* const depth = depth_.data();
    uint32_t* const rgb6 = rgb6_.data();
    uint8_t* const alpha = RenderAlpha<Scale>().data();
    const uint32_t strip_rows = band.count == 1 ? kHeight : ScanlineBand::kStripRows;
    const uint32_t strip_step = strip_rows * band.count;
    const uint32_t first_strip = strip_rows * band.lane;
    for (uint32_t y0 = first_strip; y0 < kHeight; y0 += strip_step) {
        const uint32_t start = y0 * kWidth;
        const uint32_t end = start + strip_rows * kWidth;
        for (uint32_t pixel = start; pixel < end; ++pixel) {
            if ((flags[pixel] & kFog) == 0u) {
                continue;
            }
            const int32_t z = static_cast<int32_t>(depth[pixel] >> 9u); // the 15-bit scale of FOG_OFFSET
            int32_t density = table[31];
            if (z < min_z) {
                density = table[0];
            } else if (step > 0 && z < max_z) {
                const int32_t rel = z - offset;
                const int32_t n = (rel >> step_shift) - 1;
                const int32_t into = rel & step_mask;
                density = table[n] + (table[n + 1] - table[n]) * into / step;
            }
            if (density == 127) {
                density = 128;
            }
            const int32_t inv = 128 - density;
            if (!alpha_only) {
                const uint32_t rgb = rgb6[pixel];
                const uint32_t r = static_cast<uint32_t>((fog_r * density + static_cast<int32_t>(rgb & 0x3Fu) * inv) >> 7);
                const uint32_t g = static_cast<uint32_t>((fog_g * density + static_cast<int32_t>((rgb >> 8u) & 0x3Fu) * inv) >> 7);
                const uint32_t b = static_cast<uint32_t>((fog_b * density + static_cast<int32_t>((rgb >> 16u) & 0x3Fu) * inv) >> 7);
                rgb6[pixel] = r | (g << 8u) | (b << 16u);
            }
            alpha[pixel] = static_cast<uint8_t>((fog_alpha * density + static_cast<int32_t>(alpha[pixel]) * inv) >> 7);
        }
    }
}


template <uint32_t Scale>
void Gpu3d::ConvertColorBand(ScanlineBand band) noexcept {
    constexpr uint32_t kWidth = Gpu3d::kWidth * Scale;
    constexpr uint32_t kHeight = Gpu3d::kHeight * Scale;
    const uint32_t* const rgb_src = rgb6_.data();
    uint16_t* const color_dst = RenderColor<Scale>().data();
    const uint32_t strip_rows = band.count == 1 ? kHeight : ScanlineBand::kStripRows;
    const uint32_t strip_step = strip_rows * band.count;
    const uint32_t first_strip = strip_rows * band.lane;
    for (uint32_t y0 = first_strip; y0 < kHeight; y0 += strip_step) {
        const uint32_t start = y0 * kWidth;
        const uint32_t end = start + strip_rows * kWidth;
        for (uint32_t i = start; i < end; ++i) {
            const uint32_t rgb = rgb_src[i];
            color_dst[i] = static_cast<uint16_t>(
                ((rgb & 0x3Eu) >> 1u) | ((rgb & 0x3E00u) >> 4u) | ((rgb & 0x3E0000u) >> 7u));
        }
        if constexpr (Scale > 1) {
            // Each native row is written by the strip that owns its center sample.
            constexpr uint32_t center = Scale / 2;
            for (uint32_t y = (y0 + Scale - 1 - center) / Scale; y * Scale + center < y0 + strip_rows; ++y) {
                const uint32_t src = (y * Scale + center) * kWidth + center;
                const uint32_t dst = y * Gpu3d::kWidth;
                for (uint32_t x = 0; x < Gpu3d::kWidth; ++x) {
                    color_[dst + x] = hd_color_[src + x * Scale];
                    alpha_[dst + x] = hd_alpha_[src + x * Scale];
                }
            }
        }
    }
}

void Gpu3d::Render(uint16_t disp3dcnt) noexcept {
    if (texture_filter_) {
        switch (scale_) {
        case 2: RenderScaled<2, true>(disp3dcnt); break;
        case 3: RenderScaled<3, true>(disp3dcnt); break;
        case 4: RenderScaled<4, true>(disp3dcnt); break;
        default: RenderScaled<1, true>(disp3dcnt); break;
        }
    } else {
        switch (scale_) {
        case 2: RenderScaled<2, false>(disp3dcnt); break;
        case 3: RenderScaled<3, false>(disp3dcnt); break;
        case 4: RenderScaled<4, false>(disp3dcnt); break;
        default: RenderScaled<1, false>(disp3dcnt); break;
        }
    }
}

} // namespace emugbds::inds
