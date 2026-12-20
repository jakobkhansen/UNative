// hle_gl.cpp -- desktop OpenGL, as a Linux program calls it, on OpenGL ES 3.2.
//
// Every entry point the program can look up is a thunk that takes its
// arguments from the guest's registers (integers in rdi..r9 then the stack,
// floats in xmm0..7, independently) and calls the host's GLES. Where
// desktop GL and GLES differ the difference is bridged here:
//
//   * version strings: the program is told "3.0" with GLSL 1.30, a level
//     whose features GLES 3 has, and no extensions;
//   * shaders: desktop GLSL 1.30/1.50 sources get a GLSL ES 3.00 header;
//   * GL_QUADS, which GLES lacks, is drawn as triangles;
//   * BGRA pixel data is swizzled, desktop-only formats and enums mapped;
//   * glGetTexImage (absent from GLES) reads through a framebuffer;
//   * desktop-only state (multisample enable, raster position...) is dropped.
//
// Nothing here knows which program it serves.

#include "rt.h"

#include <GLES3/gl32.h>
#include <GLES2/gl2ext.h>

#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace {

inline uint64_t ia(Ctx* c, int n) {
    switch (n) {
    case 0: return c->rdi; case 1: return c->rsi; case 2: return c->rdx;
    case 3: return c->rcx; case 4: return c->r8; case 5: return c->r9;
    default: return LD64(c->rsp + 8 + 8 * (n - 6));
    }
}
inline float fa(Ctx* c, int n) { return c->xmm[n].f32[0]; }
inline double da(Ctx* c, int n) { return c->xmm[n].f64[0]; }

#define E(n) ((GLenum)ia(c, n))
#define I(n) ((GLint)(int32_t)ia(c, n))
#define U(n) ((GLuint)ia(c, n))
#define P(n) ((void*)(uintptr_t)ia(c, n))
#define L(n) ((GLsizeiptr)ia(c, n))

// Each bridge pops its return address, as the function it stands in for would.
#define GLB(name) \
    static void name##_body(Ctx* c); \
    static void b_##name(Ctx* c) { name##_body(c); c->rsp += 8; } \
    static void name##_body(Ctx* c)

constexpr GLenum kQuads = 0x0007, kBgra = 0x80E1, kClamp = 0x2900, kUnsignedInt8888Rev = 0x8367;

int g_unpack_alignment = 4, g_unpack_row_length = 0;
GLuint g_quad_buffer;
GLenum g_pending_error;

/* Logs a GL error raised by a bridged call, and keeps it for the program's
 * own glGetError, which would otherwise never see it. */
void check(const char* what, GLenum a, GLenum b, GLenum d) {
    GLenum e = glGetError();
    if (e == GL_NO_ERROR) return;
    if (g_pending_error == GL_NO_ERROR) g_pending_error = e;
    static int logged;
    if (logged++ < 64) rt_log("gl: %s(0x%x, 0x%x, 0x%x) raised 0x%x", what, a, b, d, e);
}

/* ── GL_QUADS ─────────────────────────────────────────────────────────── */

template <typename T>
std::vector<uint32_t> quads_to_triangles(const T* idx, GLsizei count, uint32_t base) {
    std::vector<uint32_t> out;
    out.reserve((size_t)count / 4 * 6);
    for (GLsizei q = 0; q + 3 < count; q += 4) {
        uint32_t a = (idx ? idx[q] : base + q), b = (idx ? idx[q + 1] : base + q + 1);
        uint32_t c2 = (idx ? idx[q + 2] : base + q + 2), d = (idx ? idx[q + 3] : base + q + 3);
        out.insert(out.end(), {a, b, c2, a, c2, d});
    }
    return out;
}

void draw_triangle_list(const std::vector<uint32_t>& tri) {
    if (tri.empty()) return;
    GLint old = 0;
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &old);
    if (!g_quad_buffer) glGenBuffers(1, &g_quad_buffer);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g_quad_buffer);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(tri.size() * 4), tri.data(), GL_STREAM_DRAW);
    glDrawElements(GL_TRIANGLES, (GLsizei)tri.size(), GL_UNSIGNED_INT, nullptr);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, (GLuint)old);
}

/* ── pixels ───────────────────────────────────────────────────────────── */

/* A tightly packed RGBA copy of BGRA pixels laid out per the unpack state. */
std::vector<uint8_t> bgra_to_rgba(const void* src, GLsizei w, GLsizei h) {
    std::vector<uint8_t> out((size_t)w * h * 4);
    if (!src) return out;
    int row_px = g_unpack_row_length > 0 ? g_unpack_row_length : w;
    size_t stride = ((size_t)row_px * 4 + g_unpack_alignment - 1) / g_unpack_alignment * g_unpack_alignment;
    for (GLsizei y = 0; y < h; y++) {
        const uint8_t* s = (const uint8_t*)src + stride * y;
        uint8_t* d = out.data() + (size_t)w * 4 * y;
        for (GLsizei x = 0; x < w; x++) {
            d[4 * x] = s[4 * x + 2]; d[4 * x + 1] = s[4 * x + 1];
            d[4 * x + 2] = s[4 * x]; d[4 * x + 3] = s[4 * x + 3];
        }
    }
    return out;
}

GLenum es_internal_format(GLint internal, GLenum format) {
    switch ((GLenum)internal) {
    case 0x803C: return GL_ALPHA;                 // GL_ALPHA8
    case 0x8040: return GL_LUMINANCE;             // GL_LUMINANCE8
    case 0x8045: return GL_LUMINANCE_ALPHA;       // GL_LUMINANCE8_ALPHA8
    case GL_RGBA: case GL_RGBA8: return format == GL_RGBA ? (GLenum)internal : GL_RGBA8;
    case 4: return GL_RGBA8;                      // legacy component count
    case 3: return GL_RGB8;
    default: return (GLenum)internal;
    }
}

/* The pixel format GLES requires with a sized internal format; 0 for an
 * unsized one (which takes its format as given). */
GLenum base_format(GLenum internal) {
    switch (internal) {
    case GL_R8: case GL_R16F: case GL_R32F: case GL_R8_SNORM: return GL_RED;
    case GL_RG8: case GL_RG16F: case GL_RG32F: return GL_RG;
    case GL_RGB8: case GL_RGB565: case GL_SRGB8: case GL_RGB16F: return GL_RGB;
    case GL_RGBA8: case GL_RGBA4: case GL_RGB5_A1: case GL_SRGB8_ALPHA8: case GL_RGBA16F: return GL_RGBA;
    default: return 0;
    }
}

int channels_of(GLenum format) {
    switch (format) {
    case GL_RED: case GL_ALPHA: case GL_LUMINANCE: return 1;
    case GL_RG: case GL_LUMINANCE_ALPHA: return 2;
    case GL_RGB: return 3;
    default: return 4;
    }
}

/* Desktop GL converts pixel data to the internal format on upload; GLES does
 * not. Converts 8-bit-per-channel [from] data to [to], as desktop GL would:
 * a missing colour channel is 0, a missing alpha 1, luminance spreads to RGB. */
std::vector<uint8_t> convert_pixels(const uint8_t* src, GLsizei w, GLsizei h, GLenum from, GLenum to) {
    int sc = channels_of(from), dc = channels_of(to);
    int row_px = g_unpack_row_length > 0 ? g_unpack_row_length : w;
    size_t stride = ((size_t)row_px * sc + g_unpack_alignment - 1) / g_unpack_alignment * g_unpack_alignment;
    std::vector<uint8_t> out((size_t)w * h * dc);
    for (GLsizei y = 0; y < h; y++) {
        const uint8_t* s = src + stride * y;
        uint8_t* d = out.data() + (size_t)w * dc * y;
        for (GLsizei x = 0; x < w; x++, s += sc, d += dc) {
            uint8_t rgba[4] = {0, 0, 0, 255};
            switch (from) {
            case GL_ALPHA: rgba[3] = s[0]; break;
            case GL_LUMINANCE: rgba[0] = rgba[1] = rgba[2] = s[0]; break;
            case GL_LUMINANCE_ALPHA: rgba[0] = rgba[1] = rgba[2] = s[0]; rgba[3] = s[1]; break;
            default: for (int k = 0; k < sc && k < 4; k++) rgba[k] = s[k]; break;
            }
            for (int k = 0; k < dc; k++) d[k] = rgba[k];
        }
    }
    return out;
}

/* Uploads with the format GLES needs for [internal], converting when the
 * program's data is in another format. */
void tex_image(GLenum target, GLint level, GLenum internal, GLsizei w, GLsizei h, GLenum format, GLenum type,
               const void* pixels) {
    GLenum need = base_format(internal);
    if (need && need != format && type == GL_UNSIGNED_BYTE) {
        if (!pixels) {
            glTexImage2D(target, level, (GLint)internal, w, h, 0, need, type, nullptr);
            return;
        }
        auto px = convert_pixels((const uint8_t*)pixels, w, h, format, need);
        GLint align = g_unpack_alignment, row = g_unpack_row_length;
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glTexImage2D(target, level, (GLint)internal, w, h, 0, need, type, px.data());
        glPixelStorei(GL_UNPACK_ALIGNMENT, align);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, row);
        return;
    }
    glTexImage2D(target, level, (GLint)internal, w, h, 0, format, type, pixels);
}

/* ── shaders ──────────────────────────────────────────────────────────── */

std::string to_glsl_es(std::string s) {
    // Desktop GLSL 1.30/1.50 -> GLSL ES 3.00. The program's precision
    // macros (defined empty for desktop GL) would redefine keywords in ES.
    auto drop_line = [&](const std::string& line) {
        size_t at;
        while ((at = s.find(line)) != std::string::npos) s.erase(at, line.size());
    };
    drop_line("#define lowp\n");
    drop_line("#define mediump\n");
    drop_line("#define highp\n");
    size_t at = s.find("#define texp\n");
    if (at != std::string::npos) s.replace(at, 13, "#define texp highp\n");
    drop_line("#extension GL_ARB_separate_shader_objects : require\n");
    const char* header = "#version 300 es\nprecision highp float;\nprecision highp int;\n";
    size_t v = s.find("#version");
    if (v != std::string::npos) {
        size_t eol = s.find('\n', v);
        s.replace(v, eol == std::string::npos ? s.size() - v : eol - v + 1, header);
    } else {
        s = std::string("#version 100\nprecision highp float;\n") + s;
    }
    return s;
}

/* ── the bridges ──────────────────────────────────────────────────────── */

GLB(glGetString) {
    GLenum name = E(0);
    static const char* version = "3.0 UNative (OpenGL ES 3.2)";
    switch (name) {
    case GL_VERSION: c->rax = (uint64_t)(uintptr_t)version; break;
    case GL_SHADING_LANGUAGE_VERSION: c->rax = (uint64_t)(uintptr_t)"1.30"; break;
    case GL_EXTENSIONS: c->rax = (uint64_t)(uintptr_t)""; break;
    default: c->rax = (uint64_t)(uintptr_t)glGetString(name); break;
    }
}
GLB(glGetStringi) { c->rax = 0; }
GLB(glGetIntegerv) {
    GLenum p = E(0);
    GLint* out = (GLint*)P(1);
    switch (p) {
    case GL_NUM_EXTENSIONS: *out = 0; return;
    case GL_MAJOR_VERSION: *out = 3; return;
    case GL_MINOR_VERSION: *out = 0; return;
    case 0x0D32: *out = 0; return;   // GL_MAX_CLIP_PLANES
    default: glGetIntegerv(p, out); return;
    }
}
GLB(glGetFloatv) { glGetFloatv(E(0), (GLfloat*)P(1)); }
GLB(glGetError) {
    GLenum e = g_pending_error != GL_NO_ERROR ? g_pending_error : glGetError();
    g_pending_error = GL_NO_ERROR;
    c->rax = e;
}
GLB(glEnable) {
    GLenum cap = E(0);
    if (cap == 0x809D || cap == 0x0DE1 || cap == 0x8861 || cap == 0x8642 || cap == 0x0B20 || cap == 0x8DB9 || cap == 0x0BC0) return;
    glEnable(cap);
}
GLB(glDisable) {
    GLenum cap = E(0);
    if (cap == 0x809D || cap == 0x0DE1 || cap == 0x8861 || cap == 0x8642 || cap == 0x0B20 || cap == 0x8DB9 || cap == 0x0BC0) return;
    glDisable(cap);
}
GLB(glIsEnabled) { c->rax = (E(0) == 0x809D) ? 0 : glIsEnabled(E(0)); }
GLB(glFinish) { glFinish(); }
GLB(glFlush) { glFlush(); }
GLB(glViewport) { glViewport(I(0), I(1), I(2), I(3)); }
GLB(glScissor) { glScissor(I(0), I(1), I(2), I(3)); }
GLB(glClear) { glClear((GLbitfield)ia(c, 0)); }
GLB(glClearColor) { glClearColor(fa(c, 0), fa(c, 1), fa(c, 2), fa(c, 3)); }
GLB(glClearDepth) { glClearDepthf((GLfloat)da(c, 0)); }
GLB(glClearStencil) { glClearStencil(I(0)); }
GLB(glColorMask) { glColorMask((GLboolean)ia(c, 0), (GLboolean)ia(c, 1), (GLboolean)ia(c, 2), (GLboolean)ia(c, 3)); }
GLB(glDepthFunc) { glDepthFunc(E(0)); }
GLB(glDepthMask) { glDepthMask((GLboolean)ia(c, 0)); }
GLB(glDepthRange) { glDepthRangef((GLfloat)da(c, 0), (GLfloat)da(c, 1)); }
GLB(glCullFace) { glCullFace(E(0)); }
GLB(glFrontFace) { glFrontFace(E(0)); }
GLB(glBlendColor) { glBlendColor(fa(c, 0), fa(c, 1), fa(c, 2), fa(c, 3)); }
GLB(glBlendEquation) { glBlendEquation(E(0)); }
GLB(glBlendFunc) { glBlendFunc(E(0), E(1)); }
GLB(glBlendFuncSeparate) { glBlendFuncSeparate(E(0), E(1), E(2), E(3)); }
GLB(glStencilFunc) { glStencilFunc(E(0), I(1), U(2)); }
GLB(glStencilOp) { glStencilOp(E(0), E(1), E(2)); }
GLB(glPixelStorei) {
    GLenum p = E(0);
    GLint v = I(1);
    if (p == GL_UNPACK_ALIGNMENT) g_unpack_alignment = v;
    if (p == GL_UNPACK_ROW_LENGTH) g_unpack_row_length = v;
    if (p == 0x0CF0 || p == 0x0CF1 || p == 0x0D00 || p == 0x0D01) return;   // swap bytes / lsb first
    glPixelStorei(p, v);
}
GLB(glRasterPos2i) {}
GLB(glReadPixels) {
    GLint x = I(0), y = I(1);
    GLsizei w = I(2), h = I(3);
    GLenum format = E(4), type = E(5);
    void* out = P(6);
    if (format == kBgra) {
        std::vector<uint8_t> tmp((size_t)w * h * 4);
        glReadPixels(x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, tmp.data());
        uint8_t* d = (uint8_t*)out;
        for (size_t i = 0; i < (size_t)w * h; i++) {
            d[4 * i] = tmp[4 * i + 2]; d[4 * i + 1] = tmp[4 * i + 1]; d[4 * i + 2] = tmp[4 * i]; d[4 * i + 3] = tmp[4 * i + 3];
        }
        return;
    }
    glReadPixels(x, y, w, h, format, type == kUnsignedInt8888Rev ? GL_UNSIGNED_BYTE : type, out);
}

/* buffers and vertex state */
GLB(glGenBuffers) { glGenBuffers(I(0), (GLuint*)P(1)); }
GLB(glDeleteBuffers) { glDeleteBuffers(I(0), (const GLuint*)P(1)); }
GLB(glBindBuffer) { glBindBuffer(E(0), U(1)); }
GLB(glBufferData) { glBufferData(E(0), L(1), P(2), E(3)); }
GLB(glBufferSubData) { glBufferSubData(E(0), (GLintptr)ia(c, 1), L(2), P(3)); }
GLB(glGenVertexArrays) { glGenVertexArrays(I(0), (GLuint*)P(1)); }
GLB(glDeleteVertexArrays) { glDeleteVertexArrays(I(0), (const GLuint*)P(1)); }
GLB(glBindVertexArray) { glBindVertexArray(U(0)); }
GLB(glEnableVertexAttribArray) { glEnableVertexAttribArray(U(0)); }
GLB(glDisableVertexAttribArray) { glDisableVertexAttribArray(U(0)); }
GLB(glVertexAttribPointer) { glVertexAttribPointer(U(0), I(1), E(2), (GLboolean)ia(c, 3), I(4), P(5)); }
GLB(glVertexAttribIPointer) { glVertexAttribIPointer(U(0), I(1), E(2), I(3), P(4)); }
GLB(glDrawArrays) {
    GLenum mode = E(0);
    GLint first = I(1);
    GLsizei count = I(2);
    if (mode == kQuads) { draw_triangle_list(quads_to_triangles<uint32_t>(nullptr, count, (uint32_t)first)); return; }
    glDrawArrays(mode, first, count);
}
GLB(glDrawElements) {
    GLenum mode = E(0), type = E(2);
    GLsizei count = I(1);
    void* indices = P(3);
    if (mode != kQuads) { glDrawElements(mode, count, type, indices); return; }
    size_t size = type == GL_UNSIGNED_BYTE ? 1 : type == GL_UNSIGNED_SHORT ? 2 : 4;
    GLint bound = 0;
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &bound);
    const void* src = indices;
    void* mapped = nullptr;
    if (bound) {
        mapped = glMapBufferRange(GL_ELEMENT_ARRAY_BUFFER, (GLintptr)(uintptr_t)indices, (GLsizeiptr)(size * count), GL_MAP_READ_BIT);
        src = mapped;
    }
    std::vector<uint32_t> tri;
    if (src) {
        if (size == 1) tri = quads_to_triangles((const uint8_t*)src, count, 0);
        else if (size == 2) tri = quads_to_triangles((const uint16_t*)src, count, 0);
        else tri = quads_to_triangles((const uint32_t*)src, count, 0);
    }
    if (mapped) glUnmapBuffer(GL_ELEMENT_ARRAY_BUFFER);
    draw_triangle_list(tri);
}

/* textures */
GLB(glGenTextures) { glGenTextures(I(0), (GLuint*)P(1)); }
GLB(glDeleteTextures) { glDeleteTextures(I(0), (const GLuint*)P(1)); }
GLB(glBindTexture) { glBindTexture(E(0), U(1)); }
GLB(glActiveTexture) { glActiveTexture(E(0)); }
GLB(glTexParameteri) {
    GLenum p = E(1);
    GLint v = I(2);
    if (p == 0x8191 || p == 0x8501) return;   // GL_GENERATE_MIPMAP, GL_TEXTURE_LOD_BIAS
    if (v == kClamp) v = GL_CLAMP_TO_EDGE;
    glTexParameteri(E(0), p, v);
}
GLB(glTexImage2D) {
    // target, level, internalformat, width, height, border, format, type, pixels
    GLenum target = E(0), format = E(6), type = E(7);
    GLint level = I(1), internal = I(2);
    GLsizei w = I(3), h = I(4);
    const void* pixels = P(8);
    if (format == kBgra) {
        auto rgba = bgra_to_rgba(pixels, w, h);
        GLint align = g_unpack_alignment, row = g_unpack_row_length;
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glTexImage2D(target, level, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels ? rgba.data() : nullptr);
        glPixelStorei(GL_UNPACK_ALIGNMENT, align);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, row);
        return;
    }
    tex_image(target, level, es_internal_format(internal, format), w, h, format,
              type == kUnsignedInt8888Rev ? GL_UNSIGNED_BYTE : type, pixels);
    check("glTexImage2D", (GLenum)internal, format, type);
}
GLB(glTexSubImage2D) {
    // target, level, x, y, width, height, format, type, pixels
    GLenum target = E(0), format = E(6), type = E(7);
    GLsizei w = I(4), h = I(5);
    const void* pixels = P(8);
    if (format == kBgra) {
        auto rgba = bgra_to_rgba(pixels, w, h);
        GLint align = g_unpack_alignment, row = g_unpack_row_length;
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glTexSubImage2D(target, I(1), I(2), I(3), w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
        glPixelStorei(GL_UNPACK_ALIGNMENT, align);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, row);
        return;
    }
    glTexSubImage2D(target, I(1), I(2), I(3), w, h, format, type == kUnsignedInt8888Rev ? GL_UNSIGNED_BYTE : type, pixels);
    check("glTexSubImage2D", target, format, type);
}
GLB(glTexStorage2D) {
    glTexStorage2D(E(0), I(1), es_internal_format(I(2), GL_RGBA), I(3), I(4));
    check("glTexStorage2D", E(0), E(2), 0);
}
GLB(glCompressedTexImage2D) { glCompressedTexImage2D(E(0), I(1), E(2), I(3), I(4), I(5), I(6), P(7)); }
GLB(glCompressedTexSubImage2D) { glCompressedTexSubImage2D(E(0), I(1), I(2), I(3), I(4), I(5), E(6), I(7), P(8)); }
GLB(glCopyTexImage2D) { glCopyTexImage2D(E(0), I(1), E(2), I(3), I(4), I(5), I(6), I(7)); }
GLB(glCopyTexSubImage2D) { glCopyTexSubImage2D(E(0), I(1), I(2), I(3), I(4), I(5), I(6), I(7)); }
GLB(glGenerateMipmap) { glGenerateMipmap(E(0)); }
GLB(glGetTexLevelParameterfv) { glGetTexLevelParameterfv(E(0), I(1), E(2), (GLfloat*)P(3)); }
GLB(glGetTexImage) {
    // target, level, format, type, pixels: GLES has no texture readback, so
    // read the bound texture through a framebuffer.
    GLenum target = E(0), format = E(2), type = E(3);
    GLint level = I(1);
    void* out = P(4);
    GLint tex = 0, fb = 0, w = 0, h = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex);
    glGetTexLevelParameteriv(target, level, GL_TEXTURE_WIDTH, &w);
    glGetTexLevelParameteriv(target, level, GL_TEXTURE_HEIGHT, &h);
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &fb);
    GLuint tmp;
    glGenFramebuffers(1, &tmp);
    glBindFramebuffer(GL_FRAMEBUFFER, tmp);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, target, (GLuint)tex, level);
    std::vector<uint8_t> px((size_t)w * h * 4);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)fb);
    glDeleteFramebuffers(1, &tmp);
    uint8_t* d = (uint8_t*)out;
    if (format == kBgra) {
        for (size_t i = 0; i < px.size() / 4; i++) {
            d[4 * i] = px[4 * i + 2]; d[4 * i + 1] = px[4 * i + 1]; d[4 * i + 2] = px[4 * i]; d[4 * i + 3] = px[4 * i + 3];
        }
    } else if (format == GL_RGBA) {
        memcpy(d, px.data(), px.size());
    } else if (format == GL_ALPHA || format == GL_RED) {
        for (size_t i = 0; i < px.size() / 4; i++) d[i] = px[4 * i + (format == GL_ALPHA ? 3 : 0)];
    } else {
        rt_log("gl: glGetTexImage format 0x%x type 0x%x not bridged", format, type);
    }
}

/* framebuffers */
GLB(glGenFramebuffers) { glGenFramebuffers(I(0), (GLuint*)P(1)); }
GLB(glDeleteFramebuffers) { glDeleteFramebuffers(I(0), (const GLuint*)P(1)); }
GLB(glBindFramebuffer) { glBindFramebuffer(E(0), U(1)); }
GLB(glCheckFramebufferStatus) { c->rax = glCheckFramebufferStatus(E(0)); }
GLB(glFramebufferTexture2D) { glFramebufferTexture2D(E(0), E(1), E(2), U(3), I(4)); }
GLB(glFramebufferRenderbuffer) { glFramebufferRenderbuffer(E(0), E(1), E(2), U(3)); }
GLB(glGetFramebufferAttachmentParameteriv) { glGetFramebufferAttachmentParameteriv(E(0), E(1), E(2), (GLint*)P(3)); }
GLB(glGenRenderbuffers) { glGenRenderbuffers(I(0), (GLuint*)P(1)); }
GLB(glDeleteRenderbuffers) { glDeleteRenderbuffers(I(0), (const GLuint*)P(1)); }
GLB(glBindRenderbuffer) { glBindRenderbuffer(E(0), U(1)); }
GLB(glRenderbufferStorage) {
    GLenum f = E(1);
    if (f == 0x1902) f = GL_DEPTH_COMPONENT24;   // unsized GL_DEPTH_COMPONENT
    glRenderbufferStorage(E(0), f, I(2), I(3));
}
GLB(glInvalidateFramebuffer) { glInvalidateFramebuffer(E(0), I(1), (const GLenum*)P(2)); }

/* shaders and programs */
GLB(glCreateShader) { c->rax = glCreateShader(E(0)); }
GLB(glDeleteShader) { glDeleteShader(U(0)); }
GLB(glIsShader) { c->rax = glIsShader(U(0)); }
GLB(glShaderSource) {
    GLuint shader = U(0);
    GLsizei count = I(1);
    const char* const* strings = (const char* const*)P(2);
    const GLint* lengths = (const GLint*)P(3);
    std::string src;
    for (GLsizei i = 0; i < count; i++) {
        if (!strings[i]) continue;
        if (lengths && lengths[i] >= 0) src.append(strings[i], (size_t)lengths[i]);
        else src.append(strings[i]);
    }
    std::string es = to_glsl_es(src);
    const char* p = es.c_str();
    glShaderSource(shader, 1, &p, nullptr);
}
GLB(glGetShaderSource) { glGetShaderSource(U(0), I(1), (GLsizei*)P(2), (GLchar*)P(3)); }
GLB(glCompileShader) {
    GLuint s = U(0);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048] = {0}, src[4096] = {0};
        glGetShaderInfoLog(s, sizeof log, nullptr, log);
        glGetShaderSource(s, sizeof src, nullptr, src);
        rt_log("gl: shader compile failed: %s\n--- source:\n%s", log, src);
    }
}
GLB(glGetShaderiv) { glGetShaderiv(U(0), E(1), (GLint*)P(2)); }
GLB(glGetShaderInfoLog) { glGetShaderInfoLog(U(0), I(1), (GLsizei*)P(2), (GLchar*)P(3)); }
GLB(glCreateProgram) { c->rax = glCreateProgram(); }
GLB(glDeleteProgram) { glDeleteProgram(U(0)); }
GLB(glIsProgram) { c->rax = glIsProgram(U(0)); }
GLB(glAttachShader) { glAttachShader(U(0), U(1)); }
GLB(glDetachShader) { glDetachShader(U(0), U(1)); }
GLB(glBindAttribLocation) { glBindAttribLocation(U(0), U(1), (const GLchar*)P(2)); }
GLB(glBindFragDataLocation) {}   // one colour output: location 0 in GLES 3 anyway
GLB(glLinkProgram) {
    GLuint p = U(0);
    glLinkProgram(p);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[2048] = {0};
        glGetProgramInfoLog(p, sizeof log, nullptr, log);
        rt_log("gl: program link failed: %s", log);
    }
}
GLB(glValidateProgram) { glValidateProgram(U(0)); }
GLB(glUseProgram) { glUseProgram(U(0)); }
GLB(glGetProgramiv) { glGetProgramiv(U(0), E(1), (GLint*)P(2)); }
GLB(glGetProgramInfoLog) { glGetProgramInfoLog(U(0), I(1), (GLsizei*)P(2), (GLchar*)P(3)); }
GLB(glGetUniformLocation) { c->rax = (uint64_t)(uint32_t)glGetUniformLocation(U(0), (const GLchar*)P(1)); }
GLB(glGetProgramBinary) { glGetProgramBinary(U(0), I(1), (GLsizei*)P(2), (GLenum*)P(3), P(4)); }
GLB(glProgramBinary) { glProgramBinary(U(0), E(1), P(2), I(3)); }
GLB(glProgramParameteri) { glProgramParameteri(U(0), E(1), I(2)); }
GLB(glUniform1i) { glUniform1i(I(0), I(1)); }
GLB(glUniform2i) { glUniform2i(I(0), I(1), I(2)); }
GLB(glUniform3i) { glUniform3i(I(0), I(1), I(2), I(3)); }
GLB(glUniform4i) { glUniform4i(I(0), I(1), I(2), I(3), I(4)); }
GLB(glUniform1f) { glUniform1f(I(0), fa(c, 0)); }
GLB(glUniform2f) { glUniform2f(I(0), fa(c, 0), fa(c, 1)); }
GLB(glUniform3f) { glUniform3f(I(0), fa(c, 0), fa(c, 1), fa(c, 2)); }
GLB(glUniform4f) { glUniform4f(I(0), fa(c, 0), fa(c, 1), fa(c, 2), fa(c, 3)); }
GLB(glUniform1iv) { glUniform1iv(I(0), I(1), (const GLint*)P(2)); }
GLB(glUniform2iv) { glUniform2iv(I(0), I(1), (const GLint*)P(2)); }
GLB(glUniform3iv) { glUniform3iv(I(0), I(1), (const GLint*)P(2)); }
GLB(glUniform4iv) { glUniform4iv(I(0), I(1), (const GLint*)P(2)); }
GLB(glUniform1fv) { glUniform1fv(I(0), I(1), (const GLfloat*)P(2)); }
GLB(glUniform2fv) { glUniform2fv(I(0), I(1), (const GLfloat*)P(2)); }
GLB(glUniform3fv) { glUniform3fv(I(0), I(1), (const GLfloat*)P(2)); }
GLB(glUniform4fv) { glUniform4fv(I(0), I(1), (const GLfloat*)P(2)); }
GLB(glUniformMatrix2fv) { glUniformMatrix2fv(I(0), I(1), (GLboolean)ia(c, 2), (const GLfloat*)P(3)); }
GLB(glUniformMatrix3fv) { glUniformMatrix3fv(I(0), I(1), (GLboolean)ia(c, 2), (const GLfloat*)P(3)); }
GLB(glUniformMatrix4fv) { glUniformMatrix4fv(I(0), I(1), (GLboolean)ia(c, 2), (const GLfloat*)P(3)); }
/* separate shader objects (GLES 3.1) */
GLB(glGenProgramPipelines) { glGenProgramPipelines(I(0), (GLuint*)P(1)); }
GLB(glDeleteProgramPipelines) { glDeleteProgramPipelines(I(0), (const GLuint*)P(1)); }
GLB(glBindProgramPipeline) { glBindProgramPipeline(U(0)); }
GLB(glUseProgramStages) { glUseProgramStages(U(0), (GLbitfield)ia(c, 1), U(2)); }
GLB(glValidateProgramPipeline) { glValidateProgramPipeline(U(0)); }
GLB(glGetProgramPipelineiv) { glGetProgramPipelineiv(U(0), E(1), (GLint*)P(2)); }
GLB(glGetProgramPipelineInfoLog) { glGetProgramPipelineInfoLog(U(0), I(1), (GLsizei*)P(2), (GLchar*)P(3)); }
GLB(glProgramUniform1i) { glProgramUniform1i(U(0), I(1), I(2)); }
GLB(glProgramUniform1f) { glProgramUniform1f(U(0), I(1), fa(c, 0)); }
GLB(glProgramUniform2fv) { glProgramUniform2fv(U(0), I(1), I(2), (const GLfloat*)P(3)); }
GLB(glProgramUniform3fv) { glProgramUniform3fv(U(0), I(1), I(2), (const GLfloat*)P(3)); }
GLB(glProgramUniform4fv) { glProgramUniform4fv(U(0), I(1), I(2), (const GLfloat*)P(3)); }
GLB(glProgramUniformMatrix4fv) { glProgramUniformMatrix4fv(U(0), I(1), I(2), (GLboolean)ia(c, 3), (const GLfloat*)P(4)); }

struct Entry { const char* name; RecompFn fn; };
#define X(n) {#n, b_##n}
const Entry kEntries[] = {
    X(glGetString), X(glGetStringi), X(glGetIntegerv), X(glGetFloatv), X(glGetError), X(glEnable), X(glDisable),
    X(glIsEnabled), X(glFinish), X(glFlush), X(glViewport), X(glScissor), X(glClear), X(glClearColor),
    X(glClearDepth), X(glClearStencil), X(glColorMask), X(glDepthFunc), X(glDepthMask), X(glDepthRange),
    X(glCullFace), X(glFrontFace), X(glBlendColor), X(glBlendEquation), X(glBlendFunc), X(glBlendFuncSeparate),
    X(glStencilFunc), X(glStencilOp), X(glPixelStorei), X(glRasterPos2i), X(glReadPixels),
    X(glGenBuffers), X(glDeleteBuffers), X(glBindBuffer), X(glBufferData), X(glBufferSubData),
    X(glGenVertexArrays), X(glDeleteVertexArrays), X(glBindVertexArray), X(glEnableVertexAttribArray),
    X(glDisableVertexAttribArray), X(glVertexAttribPointer), X(glVertexAttribIPointer), X(glDrawArrays),
    X(glDrawElements), X(glGenTextures), X(glDeleteTextures), X(glBindTexture), X(glActiveTexture),
    X(glTexParameteri), X(glTexImage2D), X(glTexSubImage2D), X(glTexStorage2D), X(glCompressedTexImage2D),
    X(glCompressedTexSubImage2D), X(glCopyTexImage2D), X(glCopyTexSubImage2D), X(glGenerateMipmap),
    X(glGetTexLevelParameterfv), X(glGetTexImage), X(glGenFramebuffers), X(glDeleteFramebuffers),
    X(glBindFramebuffer), X(glCheckFramebufferStatus), X(glFramebufferTexture2D), X(glFramebufferRenderbuffer),
    X(glGetFramebufferAttachmentParameteriv), X(glGenRenderbuffers), X(glDeleteRenderbuffers),
    X(glBindRenderbuffer), X(glRenderbufferStorage), X(glInvalidateFramebuffer), X(glCreateShader),
    X(glDeleteShader), X(glIsShader), X(glShaderSource), X(glGetShaderSource), X(glCompileShader),
    X(glGetShaderiv), X(glGetShaderInfoLog), X(glCreateProgram), X(glDeleteProgram), X(glIsProgram),
    X(glAttachShader), X(glDetachShader), X(glBindAttribLocation), X(glBindFragDataLocation), X(glLinkProgram),
    X(glValidateProgram), X(glUseProgram), X(glGetProgramiv), X(glGetProgramInfoLog), X(glGetUniformLocation),
    X(glGetProgramBinary), X(glProgramBinary), X(glProgramParameteri), X(glUniform1i), X(glUniform2i),
    X(glUniform3i), X(glUniform4i), X(glUniform1f), X(glUniform2f), X(glUniform3f), X(glUniform4f),
    X(glUniform1iv), X(glUniform2iv), X(glUniform3iv), X(glUniform4iv), X(glUniform1fv), X(glUniform2fv),
    X(glUniform3fv), X(glUniform4fv), X(glUniformMatrix2fv), X(glUniformMatrix3fv), X(glUniformMatrix4fv),
    X(glGenProgramPipelines), X(glDeleteProgramPipelines), X(glBindProgramPipeline), X(glUseProgramStages),
    X(glValidateProgramPipeline), X(glGetProgramPipelineiv), X(glGetProgramPipelineInfoLog),
    X(glProgramUniform1i), X(glProgramUniform1f), X(glProgramUniform2fv), X(glProgramUniform3fv),
    X(glProgramUniform4fv), X(glProgramUniformMatrix4fv),
};
#undef X

std::mutex g_lock;
std::map<std::string, uint64_t> g_thunks;

} // namespace

/* The address the program gets for a GL entry point, or 0 for one this
 * bridge does not offer (as a driver without that extension would). */
uint64_t hle_gl_proc_address(const char* name) {
    std::lock_guard<std::mutex> l(g_lock);
    auto it = g_thunks.find(name);
    if (it != g_thunks.end()) return it->second;
    uint64_t t = 0;
    for (const Entry& e : kEntries)
        if (!strcmp(e.name, name)) { t = rt_thunk(e.fn, e.name); break; }
    if (!t) rt_log("gl: %s is not bridged", name);
    g_thunks[name] = t;
    return t;
}
