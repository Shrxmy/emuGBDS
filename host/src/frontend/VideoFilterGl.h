#pragma once

#include "emugbds/frontend/Settings.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_opengl.h>

#include <array>
#include <cstdint>

namespace emugbds::frontend {

struct ScreenQuad {
    SDL_Rect src{};
    SDL_Rect dst{};
    int rotation = 0; // clockwise degrees
};

// Destination position -> source position, shared by all renderers and touch input.
inline std::pair<float, float> ScreenUv(float x, float y, int rotation) noexcept {
    switch (rotation) {
    case 90: return {y, 1.0f - x};
    case 180: return {1.0f - x, 1.0f - y};
    case 270: return {1.0f - y, x};
    default: return {x, y};
    }
}

struct FilterUniforms {
    VideoFilter filter = VideoFilter::Nearest;
    float strength = 0.5f;
    bool color_correction = false;
    bool lcd_ghosting = false;
    int console_type = 0; // 0 = GB/GBC, 1 = GBA, 2 = DS/DSi
};

// OpenGL 3.0+ post-processing shader pass for emulator screen quads.
// Loads GL shader entry points dynamically via SDL_GL_GetProcAddress (no extra loader library).
class VideoFilterGl {
public:
    bool Init();
    void Shutdown();
    bool ready() const noexcept { return program_ != 0u; }

    void Draw(
        GLuint curr_tex,
        GLuint prev_tex,
        bool has_prev,
        uint32_t tex_w,
        uint32_t tex_h,
        int fb_w,
        int fb_h,
        const std::array<ScreenQuad, 2>& quads,
        int count,
        const FilterUniforms& params);

private:
    GLuint CompileShader(GLenum type, const char* source);

    GLuint program_ = 0u;
    GLuint vao_ = 0u;
    GLuint vbo_ = 0u;
    GLint loc_tex_ = -1;
    GLint loc_prev_tex_ = -1;
    GLint loc_tex_size_ = -1;
    GLint loc_dst_size_ = -1;
    GLint loc_src_size_ = -1;
    GLint loc_uv_min_ = -1;
    GLint loc_uv_max_ = -1;
    GLint loc_filter_ = -1;
    GLint loc_strength_ = -1;
    GLint loc_color_correct_ = -1;
    GLint loc_ghosting_ = -1;
    GLint loc_console_type_ = -1;

    // Dynamically loaded GL 3.0 entry points.
    PFNGLCREATESHADERPROC glCreateShader_ = nullptr;
    PFNGLSHADERSOURCEPROC glShaderSource_ = nullptr;
    PFNGLCOMPILESHADERPROC glCompileShader_ = nullptr;
    PFNGLGETSHADERIVPROC glGetShaderiv_ = nullptr;
    PFNGLDELETESHADERPROC glDeleteShader_ = nullptr;
    PFNGLCREATEPROGRAMPROC glCreateProgram_ = nullptr;
    PFNGLATTACHSHADERPROC glAttachShader_ = nullptr;
    PFNGLBINDATTRIBLOCATIONPROC glBindAttribLocation_ = nullptr;
    PFNGLLINKPROGRAMPROC glLinkProgram_ = nullptr;
    PFNGLGETPROGRAMIVPROC glGetProgramiv_ = nullptr;
    PFNGLDELETEPROGRAMPROC glDeleteProgram_ = nullptr;
    PFNGLUSEPROGRAMPROC glUseProgram_ = nullptr;
    PFNGLGETUNIFORMLOCATIONPROC glGetUniformLocation_ = nullptr;
    PFNGLUNIFORM1IPROC glUniform1i_ = nullptr;
    PFNGLUNIFORM1FPROC glUniform1f_ = nullptr;
    PFNGLUNIFORM2FPROC glUniform2f_ = nullptr;
    PFNGLGENVERTEXARRAYSPROC glGenVertexArrays_ = nullptr;
    PFNGLBINDVERTEXARRAYPROC glBindVertexArray_ = nullptr;
    PFNGLDELETEVERTEXARRAYSPROC glDeleteVertexArrays_ = nullptr;
    PFNGLGENBUFFERSPROC glGenBuffers_ = nullptr;
    PFNGLBINDBUFFERPROC glBindBuffer_ = nullptr;
    PFNGLBUFFERDATAPROC glBufferData_ = nullptr;
    PFNGLDELETEBUFFERSPROC glDeleteBuffers_ = nullptr;
    PFNGLENABLEVERTEXATTRIBARRAYPROC glEnableVertexAttribArray_ = nullptr;
    PFNGLVERTEXATTRIBPOINTERPROC glVertexAttribPointer_ = nullptr;
    PFNGLACTIVETEXTUREPROC glActiveTexture_ = nullptr;
};

} // namespace emugbds::frontend
