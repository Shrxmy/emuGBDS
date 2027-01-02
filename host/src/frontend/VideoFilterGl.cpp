#include "VideoFilterGl.h"

#include <algorithm>
#include <iostream>

namespace emugbds::frontend {
namespace {

#if defined(__APPLE__)
#define EMUGBDS_GLSL_HEADER "#version 150\n"
#else
#define EMUGBDS_GLSL_HEADER "#version 130\n"
#endif

constexpr const char* kVertexShaderSrc = EMUGBDS_GLSL_HEADER R"GLSL(
in vec2 aPos;
in vec2 aUv;
out vec2 vUv;
void main() {
    vUv = aUv;
    gl_Position = vec4(aPos, 0.0, 1.0);
}
)GLSL";

constexpr const char* kFragmentShaderSrc = EMUGBDS_GLSL_HEADER R"GLSL(
uniform sampler2D uTex;
uniform sampler2D uPrevTex;
uniform vec2 uTexSize;
uniform vec2 uSrcSize;
uniform vec2 uDstSize;
uniform vec2 uUvMin;
uniform vec2 uUvMax;
uniform int uFilter;
uniform float uStrength;
uniform int uColorCorrect;
uniform int uGhosting;
uniform int uConsoleType;

in vec2 vUv;
out vec4 FragColor;

vec3 SampleTex(sampler2D s, vec2 uv) {
    return texture(s, clamp(uv, uUvMin, uUvMax)).rgb;
}

vec3 SampleNearest(sampler2D s, vec2 uv) {
    vec2 p = (floor(uv * uTexSize) + 0.5) / uTexSize;
    return SampleTex(s, p);
}

vec3 SampleBilinear(sampler2D s, vec2 uv) {
    vec2 f = uv * uTexSize - 0.5;
    vec2 base = floor(f);
    vec2 t = fract(f);
    vec2 p00 = (base + vec2(0.5, 0.5)) / uTexSize;
    vec2 p10 = (base + vec2(1.5, 0.5)) / uTexSize;
    vec2 p01 = (base + vec2(0.5, 1.5)) / uTexSize;
    vec2 p11 = (base + vec2(1.5, 1.5)) / uTexSize;
    vec3 c0 = mix(SampleTex(s, p00), SampleTex(s, p10), t.x);
    vec3 c1 = mix(SampleTex(s, p01), SampleTex(s, p11), t.x);
    return mix(c0, c1, t.y);
}

vec3 SampleSharpBilinear(sampler2D s, vec2 uv) {
    vec2 scale = max(vec2(1.0), uDstSize / max(uSrcSize, vec2(1.0)));
    vec2 f = uv * uTexSize - 0.5;
    vec2 base = floor(f);
    vec2 t = fract(f);
    vec2 sharp = clamp((t - 0.5) * scale + 0.5, 0.0, 1.0);
    vec2 p00 = (base + vec2(0.5, 0.5)) / uTexSize;
    vec2 p10 = (base + vec2(1.5, 0.5)) / uTexSize;
    vec2 p01 = (base + vec2(0.5, 1.5)) / uTexSize;
    vec2 p11 = (base + vec2(1.5, 1.5)) / uTexSize;
    vec3 c0 = mix(SampleTex(s, p00), SampleTex(s, p10), sharp.x);
    vec3 c1 = mix(SampleTex(s, p01), SampleTex(s, p11), sharp.x);
    return mix(c0, c1, sharp.y);
}

bool Similar(vec3 a, vec3 b) {
    vec3 d = abs(a - b);
    return (d.r + d.g + d.b) < 0.14;
}

vec3 SampleEdgeSmooth(sampler2D s, vec2 uv) {
    vec2 p = uv * uTexSize;
    vec2 base = floor(p);
    vec2 f = fract(p);
    vec2 inv = 1.0 / uTexSize;
    vec2 cUv = (base + 0.5) * inv;
    vec3 C = SampleTex(s, cUv);
    vec3 N = SampleTex(s, cUv + vec2(0.0, -inv.y));
    vec3 S = SampleTex(s, cUv + vec2(0.0,  inv.y));
    vec3 W = SampleTex(s, cUv + vec2(-inv.x, 0.0));
    vec3 E = SampleTex(s, cUv + vec2( inv.x, 0.0));
    if (Similar(N, S) || Similar(W, E)) {
        return C;
    }
    vec3 outCol = C;
    if (f.x < 0.5 && f.y < 0.5 && Similar(N, W)) {
        float w = clamp((1.0 - (f.x + f.y) * 1.4), 0.0, 1.0);
        outCol = mix(C, 0.5 * (N + W), w);
    } else if (f.x >= 0.5 && f.y < 0.5 && Similar(N, E)) {
        float w = clamp((1.0 - ((1.0 - f.x) + f.y) * 1.4), 0.0, 1.0);
        outCol = mix(C, 0.5 * (N + E), w);
    } else if (f.x < 0.5 && f.y >= 0.5 && Similar(S, W)) {
        float w = clamp((1.0 - (f.x + (1.0 - f.y)) * 1.4), 0.0, 1.0);
        outCol = mix(C, 0.5 * (S + W), w);
    } else if (f.x >= 0.5 && f.y >= 0.5 && Similar(S, E)) {
        float w = clamp((1.0 - ((1.0 - f.x) + (1.0 - f.y)) * 1.4), 0.0, 1.0);
        outCol = mix(C, 0.5 * (S + E), w);
    }
    return outCol;
}

vec3 SampleFiltered(sampler2D s, vec2 uv) {
    if (uFilter == 1) return SampleBilinear(s, uv);
    if (uFilter == 2) return SampleSharpBilinear(s, uv);
    if (uFilter == 6) return SampleEdgeSmooth(s, uv);
    if (uFilter == 5) return SampleSharpBilinear(s, uv);
    return SampleNearest(s, uv);
}

vec3 ApplyColorCorrection(vec3 c) {
    // Handheld LCD gamut + gamma curve (GBA/GBC/DS transmissive/reflective LCD).
    vec3 lin = pow(clamp(c, 0.0, 1.0), vec3(2.2));
    mat3 m;
    if (uConsoleType == 2) {
        // DS/DSi slight warmth and gamut compression
        m = mat3(
            0.88, 0.08, 0.04,
            0.06, 0.86, 0.08,
            0.04, 0.10, 0.86
        );
    } else {
        // GBC/GBA classic reflective LCD color matrix
        m = mat3(
            0.82, 0.12, 0.06,
            0.10, 0.78, 0.12,
            0.06, 0.16, 0.78
        );
    }
    vec3 outLin = clamp(m * lin, 0.0, 1.0);
    return pow(outLin, vec3(1.0 / 2.2));
}

void main() {
    vec3 color = SampleFiltered(uTex, vUv);
    if (uGhosting != 0) {
        vec3 prev = SampleFiltered(uPrevTex, vUv);
        color = mix(prev, color, 0.55);
    }
    if (uColorCorrect != 0) {
        color = ApplyColorCorrection(color);
    }

    vec2 scale = uDstSize / max(uSrcSize, vec2(1.0));
    vec2 cell = fract(vUv * uTexSize);

    if (uFilter == 3) {
        // Fade the trailing edge over one output pixel, including at 2x.
        float vis = clamp((min(scale.x, scale.y) - 1.5) * 0.5, 0.0, 1.0) * uStrength;
        vec2 interior = smoothstep(0.5, 1.5, (1.0 - cell) * scale);
        float grid = mix(1.0, 0.35 + 0.65 * interior.x * interior.y, vis);
        color *= grid;
    } else if (uFilter == 4) {
        // Subpixel LCD (RGB triad + subtle row gap).
        float vis = clamp((min(scale.x, scale.y) - 1.5) * 0.5, 0.0, 1.0) * uStrength;
        vec3 triad = vec3(
            smoothstep(0.0, 0.35, 1.0 - abs(cell.x - 0.18) * 2.4),
            smoothstep(0.0, 0.35, 1.0 - abs(cell.x - 0.50) * 2.4),
            smoothstep(0.0, 0.35, 1.0 - abs(cell.x - 0.82) * 2.4)
        );
        float rowGap = 0.72 + 0.28 * smoothstep(0.0, 0.15, cell.y) * smoothstep(0.0, 0.15, 1.0 - cell.y);
        vec3 mask = mix(vec3(1.0), (0.55 + 0.65 * triad) * rowGap, vis);
        color = clamp(color * mask, 0.0, 1.0);
    } else if (uFilter == 5) {
        // Lightweight CRT Scanlines.
        float vis = clamp((scale.y - 1.2) * 0.5, 0.0, 1.0) * uStrength;
        float scan = 0.65 + 0.35 * sin(cell.y * 3.14159265);
        color *= mix(1.0, scan, vis);
    }

    FragColor = vec4(color, 1.0);
}
)GLSL";

template <typename T>
bool LoadProc(T& out, const char* name) {
    out = reinterpret_cast<T>(SDL_GL_GetProcAddress(name));
    return out != nullptr;
}

} // namespace

GLuint VideoFilterGl::CompileShader(GLenum type, const char* source) {
    GLuint shader = glCreateShader_(type);
    if (shader == 0u) {
        return 0u;
    }
    glShaderSource_(shader, 1, &source, nullptr);
    glCompileShader_(shader);
    GLint ok = 0;
    glGetShaderiv_(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        glDeleteShader_(shader);
        return 0u;
    }
    return shader;
}

bool VideoFilterGl::Init() {
    Shutdown();
    const bool loaded =
        LoadProc(glCreateShader_, "glCreateShader") &&
        LoadProc(glShaderSource_, "glShaderSource") &&
        LoadProc(glCompileShader_, "glCompileShader") &&
        LoadProc(glGetShaderiv_, "glGetShaderiv") &&
        LoadProc(glDeleteShader_, "glDeleteShader") &&
        LoadProc(glCreateProgram_, "glCreateProgram") &&
        LoadProc(glAttachShader_, "glAttachShader") &&
        LoadProc(glBindAttribLocation_, "glBindAttribLocation") &&
        LoadProc(glLinkProgram_, "glLinkProgram") &&
        LoadProc(glGetProgramiv_, "glGetProgramiv") &&
        LoadProc(glDeleteProgram_, "glDeleteProgram") &&
        LoadProc(glUseProgram_, "glUseProgram") &&
        LoadProc(glGetUniformLocation_, "glGetUniformLocation") &&
        LoadProc(glUniform1i_, "glUniform1i") &&
        LoadProc(glUniform1f_, "glUniform1f") &&
        LoadProc(glUniform2f_, "glUniform2f") &&
        LoadProc(glGenVertexArrays_, "glGenVertexArrays") &&
        LoadProc(glBindVertexArray_, "glBindVertexArray") &&
        LoadProc(glDeleteVertexArrays_, "glDeleteVertexArrays") &&
        LoadProc(glGenBuffers_, "glGenBuffers") &&
        LoadProc(glBindBuffer_, "glBindBuffer") &&
        LoadProc(glBufferData_, "glBufferData") &&
        LoadProc(glDeleteBuffers_, "glDeleteBuffers") &&
        LoadProc(glEnableVertexAttribArray_, "glEnableVertexAttribArray") &&
        LoadProc(glVertexAttribPointer_, "glVertexAttribPointer") &&
        LoadProc(glActiveTexture_, "glActiveTexture");
    if (!loaded) {
        return false;
    }

    GLuint vs = CompileShader(GL_VERTEX_SHADER, kVertexShaderSrc);
    GLuint fs = CompileShader(GL_FRAGMENT_SHADER, kFragmentShaderSrc);
    if (vs == 0u || fs == 0u) {
        if (vs != 0u) glDeleteShader_(vs);
        if (fs != 0u) glDeleteShader_(fs);
        return false;
    }

    program_ = glCreateProgram_();
    glAttachShader_(program_, vs);
    glAttachShader_(program_, fs);
    glBindAttribLocation_(program_, 0, "aPos");
    glBindAttribLocation_(program_, 1, "aUv");
    glLinkProgram_(program_);
    glDeleteShader_(vs);
    glDeleteShader_(fs);

    GLint linked = 0;
    glGetProgramiv_(program_, GL_LINK_STATUS, &linked);
    if (!linked) {
        glDeleteProgram_(program_);
        program_ = 0u;
        return false;
    }

    loc_tex_ = glGetUniformLocation_(program_, "uTex");
    loc_prev_tex_ = glGetUniformLocation_(program_, "uPrevTex");
    loc_tex_size_ = glGetUniformLocation_(program_, "uTexSize");
    loc_src_size_ = glGetUniformLocation_(program_, "uSrcSize");
    loc_dst_size_ = glGetUniformLocation_(program_, "uDstSize");
    loc_uv_min_ = glGetUniformLocation_(program_, "uUvMin");
    loc_uv_max_ = glGetUniformLocation_(program_, "uUvMax");
    loc_filter_ = glGetUniformLocation_(program_, "uFilter");
    loc_strength_ = glGetUniformLocation_(program_, "uStrength");
    loc_color_correct_ = glGetUniformLocation_(program_, "uColorCorrect");
    loc_ghosting_ = glGetUniformLocation_(program_, "uGhosting");
    loc_console_type_ = glGetUniformLocation_(program_, "uConsoleType");

    glGenVertexArrays_(1, &vao_);
    glGenBuffers_(1, &vbo_);
    glBindVertexArray_(vao_);
    glBindBuffer_(GL_ARRAY_BUFFER, vbo_);
    glBufferData_(GL_ARRAY_BUFFER, 6 * 4 * sizeof(float), nullptr, GL_STREAM_DRAW);
    glEnableVertexAttribArray_(0);
    glVertexAttribPointer_(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), reinterpret_cast<const void*>(0));
    glEnableVertexAttribArray_(1);
    glVertexAttribPointer_(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), reinterpret_cast<const void*>(2 * sizeof(float)));
    glBindVertexArray_(0);
    glBindBuffer_(GL_ARRAY_BUFFER, 0);
    return true;
}

void VideoFilterGl::Shutdown() {
    if (vbo_ != 0u && glDeleteBuffers_ != nullptr) {
        glDeleteBuffers_(1, &vbo_);
    }
    if (vao_ != 0u && glDeleteVertexArrays_ != nullptr) {
        glDeleteVertexArrays_(1, &vao_);
    }
    if (program_ != 0u && glDeleteProgram_ != nullptr) {
        glDeleteProgram_(program_);
    }
    vbo_ = 0u;
    vao_ = 0u;
    program_ = 0u;
}

void VideoFilterGl::Draw(
    GLuint curr_tex,
    GLuint prev_tex,
    bool has_prev,
    uint32_t tex_w,
    uint32_t tex_h,
    int fb_w,
    int fb_h,
    const std::array<ScreenQuad, 2>& quads,
    int count,
    const FilterUniforms& params) {
    if (program_ == 0u || curr_tex == 0u || tex_w == 0u || tex_h == 0u || fb_w <= 0 || fb_h <= 0 || count <= 0) {
        return;
    }

    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glViewport(0, 0, fb_w, fb_h);

    glUseProgram_(program_);
    glActiveTexture_(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, curr_tex);
    glActiveTexture_(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, (has_prev && prev_tex != 0u) ? prev_tex : curr_tex);

    glUniform1i_(loc_tex_, 0);
    glUniform1i_(loc_prev_tex_, 1);
    glUniform2f_(loc_tex_size_, static_cast<float>(tex_w), static_cast<float>(tex_h));
    glUniform1i_(loc_filter_, static_cast<int>(params.filter));
    glUniform1f_(loc_strength_, std::clamp(params.strength, 0.0f, 1.0f));
    glUniform1i_(loc_color_correct_, params.color_correction ? 1 : 0);
    glUniform1i_(loc_ghosting_, (params.lcd_ghosting && has_prev) ? 1 : 0);
    glUniform1i_(loc_console_type_, params.console_type);

    glBindVertexArray_(vao_);
    glBindBuffer_(GL_ARRAY_BUFFER, vbo_);

    const float inv_w = 1.0f / static_cast<float>(tex_w);
    const float inv_h = 1.0f / static_cast<float>(tex_h);
    const float inv_fb_w = 2.0f / static_cast<float>(fb_w);
    const float inv_fb_h = 2.0f / static_cast<float>(fb_h);

    for (int i = 0; i < count; ++i) {
        const SDL_Rect& s = quads[static_cast<size_t>(i)].src;
        const SDL_Rect& d = quads[static_cast<size_t>(i)].dst;
        glUniform2f_(loc_src_size_, static_cast<float>(s.w), static_cast<float>(s.h));
        // The filters work along the source's axes, which lie across the window's on a sideways screen.
        const bool sideways = quads[static_cast<size_t>(i)].rotation == 90 || quads[static_cast<size_t>(i)].rotation == 270;
        glUniform2f_(loc_dst_size_, static_cast<float>(sideways ? d.h : d.w), static_cast<float>(sideways ? d.w : d.h));

        const float x0 = static_cast<float>(d.x) * inv_fb_w - 1.0f;
        const float x1 = static_cast<float>(d.x + d.w) * inv_fb_w - 1.0f;
        const float y0 = 1.0f - static_cast<float>(d.y) * inv_fb_h;
        const float y1 = 1.0f - static_cast<float>(d.y + d.h) * inv_fb_h;

        const float u0 = static_cast<float>(s.x) * inv_w;
        const float u1 = static_cast<float>(s.x + s.w) * inv_w;
        const float v0 = static_cast<float>(s.y) * inv_h;
        const float v1 = static_cast<float>(s.y + s.h) * inv_h;

        // Each DS screen clamps independently so interpolation cannot cross the hinge.
        glUniform2f_(loc_uv_min_, u0 + 0.5f * inv_w, v0 + 0.5f * inv_h);
        glUniform2f_(loc_uv_max_, u1 - 0.5f * inv_w, v1 - 0.5f * inv_h);
        float verts[24] = {
            x0, y0, u0, v0,
            x1, y0, u1, v0,
            x1, y1, u1, v1,
            x0, y0, u0, v0,
            x1, y1, u1, v1,
            x0, y1, u0, v1,
        };
        for (int vertex = 0; vertex < 6; ++vertex) {
            float& u = verts[vertex * 4 + 2];
            float& v = verts[vertex * 4 + 3];
            const auto uv = ScreenUv((u - u0) / (u1 - u0), (v - v0) / (v1 - v0), quads[i].rotation);
            u = u0 + uv.first * (u1 - u0);
            v = v0 + uv.second * (v1 - v0);
        }
        glBufferData_(GL_ARRAY_BUFFER, sizeof(verts), verts, GL_STREAM_DRAW);
        glDrawArrays(GL_TRIANGLES, 0, 6);
    }

    glActiveTexture_(GL_TEXTURE0);
    glBindVertexArray_(0);
    glBindBuffer_(GL_ARRAY_BUFFER, 0);
    glUseProgram_(0);
}

} // namespace emugbds::frontend
