#pragma once

// The DS 3D engine (GBATEK "DS 3D Video"): the geometry engine (command FIFO, matrices, lighting,
// vertices, polygon setup and clipping, box/position/vector tests) and the rendering engine (a
// whole-frame rasterizer with depth buffer, textures, blending, shadow polygons, anti-aliasing,
// edge marking, fog, and the rear plane), whose picture engine A shows as BG0.
// The renderer can run on a worker thread (set_threaded): it renders from a copy of the render
// registers and texture memory taken at line 214, so the picture is the same either way.
// Commands take GBATEK's cycle counts and queue in the 256-entry FIFO (plus the 4-entry PIPE) meanwhile;
// a program that overfills it is held until there is room (Core::RunCpu).
// shortcut: wire-frame polygons draw a one-pixel outline; anti-aliasing keeps one surface behind each edge
// pixel and leaves edges that lie exactly level hard, and edge marking does not enlarge polygons.

#include "emugbds/inds/VideoMemory.h"

#include <algorithm>
#include <array>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

namespace emugbds::core {
class StateStream;
}

namespace emugbds::inds {

// A texture as a picture: R, G, B, A bytes per pixel, top line first.
struct TextureImage {
    uint32_t width = 0u;
    uint32_t height = 0u;
    std::vector<uint8_t> rgba;
};
// Both are asked once per texture, by its hash, on the thread that renders.
using TextureLoader = std::function<bool(uint64_t hash, TextureImage& out)>; // false: there is no replacement
using TextureDumper = std::function<void(uint64_t hash, const TextureImage& original)>;

class Gpu3d {
public:
    // Saves or loads this part of a save state (see core/StateStream.h).
    void SyncState(core::StateStream& s);
    static constexpr uint32_t kWidth = 256u;
    static constexpr uint32_t kHeight = 192u;
    static constexpr uint32_t kRegistersFirst = 0x04000320u;
    static constexpr uint32_t kRegistersLast = 0x040006A3u;

    explicit Gpu3d(const VideoMemory& video) : video_(video) { Reset(); }
    ~Gpu3d();
    Gpu3d(const Gpu3d&) = delete;
    Gpu3d& operator=(const Gpu3d&) = delete;
    void Reset();
    void SetVideoOptions(int scale, bool texture_filter, bool widescreen = false);
    // Replacement textures and texture dumps; empty functions switch them off.
    void SetTextureHooks(TextureLoader loader, TextureDumper dumper);
    uint32_t scale() const noexcept { return scale_; }
    bool texture_filter() const noexcept { return texture_filter_; }
    bool widescreen() const noexcept { return widescreen_; }
    uint16_t hd_color(uint32_t x, uint32_t y) const noexcept { return hd_color_[y * kWidth * scale_ + x]; }
    uint8_t hd_alpha(uint32_t x, uint32_t y) const noexcept { return hd_alpha_[y * kWidth * scale_ + x]; }
    const uint16_t* hd_color_row(uint32_t y) const noexcept { return hd_color_.data() + y * kWidth * scale_; }
    const uint8_t* hd_alpha_row(uint32_t y) const noexcept { return hd_alpha_.data() + y * kWidth * scale_; }

    // 4000320h-40006A3h (word aligned; mask selects byte lanes).
    uint32_t ReadWord(uint32_t address) const noexcept;
    void WriteWord(uint32_t address, uint32_t value, uint32_t mask) noexcept;

    // Runs the geometry engine for `cycles` of the 33.51 MHz bus clock.
    void Advance(uint32_t cycles) noexcept;
    // Commands are executing or ready to: Advance has work to do.
    bool working() const noexcept { return busy_ > 0 || (!fifo_.empty() && !swap_pending_); }
    // More entries were written than fit, which freezes the ARM9 until the engine takes some.
    bool fifo_overfull() const noexcept { return fifo_size_ > kFifoEntries + kPipeEntries; }

    // Line 192: a pending SWAP_BUFFERS hands the new polygon list to the renderer.
    // `on_touch_screen`: POWCNT1 shows this engine's picture on the bottom screen.
    void StartVBlank(bool on_touch_screen = false);
    // Line 214: the next frame's picture is rendered (`disp3dcnt` is DISP3DCNT, 4000060h). Without a
    // new list, the same polygons are drawn again (or kept, when nothing they are drawn from changed:
    // a game that runs at 30 frames per second hands over a list every other frame).
    void RenderFrame(uint16_t disp3dcnt);
    // Render on a worker thread; the picture is then ready after FinishRender.
    void set_threaded(bool threaded);
    // Waits for a frame being rendered on the worker (no-op otherwise). Call before reading the
    // picture: the next frame's line 0, save states, and resets do.
    void FinishRender();

    // The rendered picture: 15-bit colour and 5-bit alpha (0 = transparent) per pixel, top line first.
    uint16_t color(uint32_t x, uint32_t y) const noexcept { return color_[y * kWidth + x]; }
    uint8_t alpha(uint32_t x, uint32_t y) const noexcept { return alpha_[y * kWidth + x]; }
    const uint16_t* color_row(uint32_t y) const noexcept { return &color_[y * kWidth]; }
    const uint8_t* alpha_row(uint32_t y) const noexcept { return &alpha_[y * kWidth]; }

    // GXSTAT FIFO state, for the geometry FIFO IRQ and DMA.
    size_t fifo_entries() const noexcept { return fifo_.size() > kPipeEntries ? fifo_.size() - kPipeEntries : 0u; }
    bool fifo_less_than_half() const noexcept { return fifo_entries() < kFifoEntries / 2u; }
    bool fifo_empty() const noexcept { return fifo_entries() == 0u; }
    uint32_t irq_mode() const noexcept { return (gxstat_control_ >> 30u) & 3u; }
    // DISP3DCNT bit 13: a polygon was dropped because polygon or vertex RAM was full.
    bool ram_overflow() const noexcept { return (gxstat_control_ & kRamOverflow) != 0u; }
    void AcknowledgeRamOverflow() noexcept { gxstat_control_ &= ~kRamOverflow; }

private:
    using Matrix = std::array<int32_t, 16>; // 4x4, row-major, 20.12 fixed point

    struct Vertex {
        int32_t x = 0, y = 0, z = 0, w = 0; // clip coordinates (20.12)
        int32_t r = 0, g = 0, b = 0;        // 6-bit colour
        int32_t s = 0, t = 0;               // texture coordinates (12.4)
    };
    struct Polygon {
        std::array<Vertex, 10> vertices{};
        uint32_t count = 0;
        uint32_t attr = 0;
        uint32_t texture = 0;  // TEXIMAGE_PARAM
        uint32_t palette = 0;  // PLTT_BASE
        std::array<uint32_t, 4> viewport{}; // x1, y1, x2, y2 when the polygon was defined
        bool translucent = false;
        std::array<uint8_t, 3> padding{}; // no gap whose leftovers would get into save states
    };
    struct FifoEntry {
        uint8_t command = 0;
        std::array<uint8_t, 3> padding{}; // as above
        uint32_t parameter = 0;
    };

    static constexpr size_t kFifoEntries = 256u;
    static constexpr size_t kPipeEntries = 4u; // taken from the FIFO first, not counted in GXSTAT

    // Geometry
    int32_t CommandCycles(uint8_t command) const noexcept;
    void PushEntry(uint8_t command, uint32_t parameter) noexcept;
    void ProcessFifo() noexcept;
    void Execute(uint8_t command, const uint32_t* parameters) noexcept;
    void MatrixCommand(uint8_t command, const uint32_t* parameters) noexcept;
    void ApplyToCurrent(const Matrix& m, bool multiply, bool vector_too) noexcept;
    void UpdateClipMatrix() noexcept;
    void SubmitVertex(int32_t x, int32_t y, int32_t z) noexcept;
    static bool Backdrop(const std::array<Vertex, 4>& corners, uint32_t count) noexcept;
    // Clips, culls and stores a polygon. In a strip, one stored whole shares two vertices with the next.
    void FinishPolygon(const std::array<Vertex, 4>& corners, uint32_t count) noexcept;
    bool HiddenDot(const std::array<Vertex, 10>& polygon, uint32_t count) const noexcept;
    void SetNormal(uint32_t parameter) noexcept;
    void BoxTest(const uint32_t* parameters) noexcept;
    static Matrix Multiply(const Matrix& a, const Matrix& b) noexcept;
    static Matrix Identity() noexcept;

    // Rendering
    struct ScreenVertex {
        double x = 0.0, y = 0.0;
        double inv_w = 0.0;
        double depth = 0.0; // 24-bit Z-buffer depth (linear on screen)
        double r = 0.0, g = 0.0, b = 0.0, s = 0.0, t = 0.0;
    };
    struct TexInfo {
        const uint8_t* tex_data = nullptr;
        const uint8_t* pal_root = nullptr;
        const uint8_t* pal_data = nullptr;
        uint32_t base = 0u;
        uint32_t pal_base = 0u;
        int32_t width_mask = 0;
        int32_t height_mask = 0;
        uint32_t width_shift = 0u;
        uint32_t format = 0u;
        uint8_t wrap_s = 0u; // 0 = clamp, 1 = repeat, 2 = flip
        uint8_t wrap_t = 0u;
        bool transparent0 = false;
        bool soft_alpha = false;             // the DS format has translucent texels, so a replacement may too
        const TextureImage* image = nullptr; // with kReplaced
    };
    static constexpr uint32_t kReplaced = 8u; // TexInfo::format, after the seven of the DS
    struct PreparedPolygon {
        std::array<ScreenVertex, 11> screen{};
        uint32_t count = 0u;
        double top = 0.0;
        double bottom = 0.0;
        int32_t first_row = 0;
        int32_t last_row = 0;
        int32_t row_min = 0;
        int32_t row_max = -1;
        TexInfo tex{};
        uint32_t mode = 0u;
        int32_t vertex_alpha = 31;
        int32_t flat_r = 0;
        int32_t flat_g = 0;
        int32_t flat_b = 0;
        double sort_key = 0.0;
        int8_t id = 0;
        uint8_t fog = 0u;
        bool wireframe = false;
        bool depth_equal = false;
        bool update_translucent_depth = false;
        bool shadow = false;
        bool antialias = false;
        bool shallow_edges = false; // anti-aliased, with an edge flatter than 45 degrees
        bool translucent = false;
        bool flat_color = false;
        bool flat_white = false;
    };

    // One run of a polygon's pixels in a row, with the attributes at its ends.
    struct RowPiece {
        ScreenVertex left{}, right{};
        int32_t first = 0, last = -1;
    };
    // How much of a pixel is on the inner side of the edge at one end of a row.
    struct RowEdge {
        double x = 0.0;                // where the edge crosses the middle of the row
        double inv_run = 1.0;          // 1 / columns it crosses within the row, at least one
        int32_t first = 0, last = -1;  // columns it covers partly
    };
    static uint32_t FindRowEdges(const PreparedPolygon& poly, double center, std::array<RowPiece, 3>& pieces,
        RowEdge& left, RowEdge& right) noexcept;
    static double Coverage(int32_t column, const RowEdge& left, const RowEdge& right) noexcept;
    static uint64_t HashTexture(const TexInfo& tex) noexcept;
    static TextureImage DecodeTexture(const TexInfo& tex);
    void ReplaceTexture(const Polygon& polygon, TexInfo& tex);

    // A lane owns every count-th strip, spreading work over the full screen. A single lane owns all rows.
    struct ScanlineBand {
        static constexpr int32_t kStripRows = 16;
        int32_t lane;
        int32_t count;

        int32_t FirstRow(int32_t row) const noexcept {
            if (count == 1) return row;
            const int32_t strip = row / kStripRows;
            const int32_t delta = lane - strip % count;
            return delta == 0 ? row : (strip + delta + (delta < 0 ? count : 0)) * kStripRows;
        }
        int32_t LastRow(int32_t row, int32_t max_row) const noexcept {
            return count == 1 ? max_row : std::min(max_row, row | (kStripRows - 1));
        }
    };
    uint32_t EnsureBandWorkers(uint32_t lanes) noexcept;
    template <typename Job> void RunBands(uint32_t lanes, const Job& job) noexcept;
    void Render(uint16_t disp3dcnt) noexcept;
    template <uint32_t Scale, bool Filter> void RenderScaled(uint16_t disp3dcnt) noexcept;
    void RenderEmpty(uint16_t disp3dcnt) noexcept;
    template <uint32_t Scale, bool Filter>
    void RenderBand(ScanlineBand band, uint16_t disp3dcnt, bool w_buffer, bool frame_aa, bool frame_edges,
        bool frame_fog, bool has_translucent, bool need_opaque_id, bool need_flags, bool do_post) noexcept;
    template <uint32_t Scale>
    void ClearBand(ScanlineBand band, uint16_t disp3dcnt, bool need_translucent_id, bool need_opaque_id,
        bool need_flags, bool need_coverage) noexcept;
    template <uint32_t Scale>
    bool PreparePolygon(const Polygon& polygon, uint16_t disp3dcnt, int32_t alpha_ref, PreparedPolygon& out) const noexcept;
    template <uint32_t Scale, bool Filter>
    void DrawPreparedPolygon(const PreparedPolygon& poly, uint16_t disp3dcnt, bool w_buffer, bool frame_aa, bool frame_edges,
        bool need_opaque_id, bool need_flags, ScanlineBand band) noexcept;
    template <uint32_t Format, bool FrameAa, uint32_t Scale>
    void DrawOpaquePolygon(const PreparedPolygon& poly, bool frame_edges, bool need_opaque_id, bool need_flags,
        ScanlineBand band) noexcept;
    template <uint32_t Format, uint32_t Scale, bool Filter>
    void DrawGeneralPolygon(const PreparedPolygon& poly, uint16_t disp3dcnt, bool w_buffer, bool frame_aa, bool frame_edges,
        bool need_opaque_id, bool need_flags, ScanlineBand band) noexcept;
    template <uint32_t Scale>
    void ResolveAntialiasingBand(ScanlineBand band) noexcept;
    template <uint32_t Scale>
    void MarkEdges(ScanlineBand band) noexcept;
    template <uint32_t Scale>
    void ApplyFogBand(uint16_t disp3dcnt, ScanlineBand band) noexcept;
    template <uint32_t Scale>
    void ConvertColorBand(ScanlineBand band) noexcept;

    template <uint32_t Scale> auto& RenderColor() noexcept {
        if constexpr (Scale == 1) return color_; else return hd_color_;
    }
    template <uint32_t Scale> auto& RenderAlpha() noexcept {
        if constexpr (Scale == 1) return alpha_; else return hd_alpha_;
    }
    uint32_t scale_ = 1;
    bool texture_filter_ = false;
    bool widescreen_ = false;
    bool on_touch_screen_ = false; // where the polygons being defined now will show
    std::vector<uint16_t> hd_color_;
    std::vector<uint8_t> hd_alpha_;
    const VideoMemory& video_;

    // Command FIFO and packed-command decoding
    std::deque<FifoEntry> fifo_; // FIFO and PIPE
    size_t fifo_size_ = 0; // derived; checked after every CPU instruction, rebuilt on state load
    int32_t busy_ = 0;           // cycles left of the command being executed
    uint8_t executing_ = 0u;     // that command
    std::array<uint8_t, 4> packed_{};
    uint32_t packed_count_ = 0;   // commands left in the current packed word
    uint32_t packed_params_ = 0;  // parameters still expected for packed_[0]
    bool swap_pending_ = false;
    uint32_t swap_parameter_ = 0;

    // Matrices
    uint32_t matrix_mode_ = 0;
    Matrix projection_{}, position_{}, vector_{}, texture_{}, clip_{};
    Matrix projection_stack_{};
    std::array<Matrix, 32> position_stack_{};
    std::array<Matrix, 32> vector_stack_{};
    Matrix texture_stack_{};
    uint32_t position_sp_ = 0;
    uint32_t projection_sp_ = 0;
    uint32_t texture_sp_ = 0;
    bool stack_error_ = false;
    static constexpr uint32_t kRamOverflow = 1u; // kept in an unused bit, so the state layout stays the same
    uint32_t gxstat_control_ = 0; // GXSTAT bits 30-31, and kRamOverflow

    // Vertex state
    uint32_t polygon_attr_ = 0;       // POLYGON_ATTR as written
    uint32_t active_attr_ = 0;        // latched by BEGIN_VTXS
    uint32_t primitive_ = 0;
    uint32_t texture_param_ = 0;
    uint32_t palette_base_ = 0;
    std::array<int32_t, 3> vertex_color_{};    // 6-bit
    std::array<int32_t, 2> texcoord_{};        // as given (12.4)
    std::array<int32_t, 2> texcoord_out_{};    // after the texture matrix
    std::array<int16_t, 3> last_vertex_{};     // for VTX_XY/XZ/YZ/DIFF
    std::array<Vertex, 4> strip_{};
    uint32_t strip_count_ = 0;
    static constexpr uint32_t kStripShared = 1u << 31; // the strip's previous polygon was stored unclipped
    uint32_t polygon_index_in_strip_ = 0;              // and kStripShared, for the same reason as above
    std::array<uint32_t, 4> viewport_{0u, 0u, 255u, 191u};
    // Lighting
    std::array<std::array<int32_t, 3>, 4> light_vector_{};
    std::array<std::array<int32_t, 3>, 4> half_vector_{};
    std::array<std::array<int32_t, 3>, 4> light_color_{};
    std::array<int32_t, 3> diffuse_{}, ambient_{}, specular_{}, emission_{};
    bool shininess_enabled_ = false;
    std::array<uint8_t, 128> shininess_{};
    // Tests
    std::array<int32_t, 4> position_result_{};
    std::array<int16_t, 3> vector_result_{};
    bool box_result_ = false;

    // Polygon lists: the one being defined, and the one being rendered
    std::vector<Polygon> geometry_;
    std::vector<Polygon> rendering_;
    uint32_t geometry_vertices_ = 0;
    uint32_t geometry_flags_ = 0;   // swap parameter that applies to the list being defined
    uint32_t rendering_flags_ = 0;  // and to the list being rendered

    // What the renderer works from: copies taken when a frame starts rendering.
    std::array<uint8_t, 0x90> frame_regs_{};
    uint32_t frame_flags_ = 0;
    uint16_t frame_disp3dcnt_ = 0;
    bool frame_current_ = false; // the picture shows rendering_, drawn with the copies above and below
    std::vector<uint8_t> texture_copy_;
    std::vector<uint8_t> palette_copy_;
    TextureLoader texture_loader_;
    TextureDumper texture_dumper_;
    std::unordered_map<uint64_t, uint64_t> texture_hashes_;      // by TEXIMAGE_PARAM and PLTT_BASE, for the copies above
    std::unordered_map<uint64_t, TextureImage> replacements_;    // by hash; without pixels: looked for, not there
    // The render worker
    bool threaded_ = false;
    std::thread worker_;
    std::mutex worker_mutex_;
    std::condition_variable worker_cv_;
    bool worker_busy_ = false;  // a frame is waiting for or being rendered on the worker
    bool worker_stop_ = false;
    uint16_t worker_disp3dcnt_ = 0;
    // The frame worker also draws lane 0. Other lanes only synchronize between passes.
    static constexpr uint32_t kMaxBands = 8;
    std::array<std::thread, kMaxBands - 1> band_workers_;
    uint32_t band_workers_started_ = 0;
    std::mutex band_mutex_;
    std::condition_variable band_start_;
    std::condition_variable band_done_;
    bool band_stop_ = false;
    uint64_t band_generation_ = 0;
    uint32_t band_lanes_ = 0;
    uint32_t band_pending_ = 0;
    const void* band_context_ = nullptr;
    void (*band_job_)(const void*, ScanlineBand) noexcept = nullptr;

    // Rendering registers (4000330h-40003BFh), the 1-dot depth (4000610h)
    std::array<uint8_t, 0x90> render_regs_{};
    uint16_t one_dot_depth_ = 0x7FFFu;

    // Frame buffer and per-pixel attributes
    std::array<uint16_t, kWidth * kHeight> color_{};
    std::array<uint8_t, kWidth * kHeight> alpha_{};
    std::vector<uint32_t> rgb6_;      // 6-bit R, G, B packed (R | G << 8 | B << 16)
    std::vector<uint32_t> depth_;     // 24-bit
    std::vector<int8_t> translucent_id_; // polygon ID of the last translucent pixel, -1 if none
    std::vector<uint8_t> opaque_id_;     // polygon ID of the last opaque pixel (rear plane: clear ID)
    std::vector<uint8_t> pixel_flags_;   // kFog, kEdge, kStencil below
    // Anti-aliased opaque edges: coverage (0 = none), and the nearest opaque surface behind them,
    // mixed in once all opaque polygons are drawn so the drawing order does not matter.
    std::vector<uint8_t> coverage_;      // 1-255 = covered fraction of the pixel
    std::vector<uint32_t> behind_rgb_;
    std::vector<uint32_t> behind_depth_;
    std::vector<uint8_t> behind_alpha_;
    std::vector<PreparedPolygon> prepared_;
    std::vector<uint32_t> opaque_indices_;
    std::vector<uint32_t> translucent_indices_;
    static constexpr uint8_t kFog = 1u;      // fog applies to this pixel
    static constexpr uint8_t kEdge = 2u;     // on the outline of an opaque polygon (edge marking)
    static constexpr uint8_t kStencil = 4u;  // set by a shadow mask polygon
};

} // namespace emugbds::inds
