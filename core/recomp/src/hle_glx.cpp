// hle_glx.cpp -- GLX on EGL.
//
// The program asks GLX for a framebuffer config, a context and a GLX window
// for its X window; here they become an EGL config, an OpenGL ES 3 context
// and the host's surface for that window. GL entry points come back from
// glXGetProcAddress as guest-callable thunks into hle_gl.cpp, which speaks
// desktop GL to the program and GLES to the device.

#include "rt.h"
#include "rt_host.h"
#include "rt_x11.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>

#include <mutex>

uint64_t hle_gl_proc_address(const char* name);

namespace {
struct GlxContext { EGLContext egl; };

EGLDisplay g_dpy = EGL_NO_DISPLAY;
EGLConfig g_egl_config;
EGLSurface g_surface = EGL_NO_SURFACE;
int g_surface_w, g_surface_h;
uint64_t g_surface_window;
thread_local GlxContext* tl_current;
std::mutex g_lock;

bool init_egl() {
    if (g_dpy != EGL_NO_DISPLAY) return true;
    g_dpy = rt_host_egl_display();
    if (!eglInitialize(g_dpy, nullptr, nullptr)) { rt_log("glx: eglInitialize failed 0x%x", eglGetError()); return false; }
    const EGLint attribs[] = {
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT | EGL_PBUFFER_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
        EGL_DEPTH_SIZE, 24, EGL_STENCIL_SIZE, 8,
        EGL_NONE,
    };
    EGLint n = 0;
    if (!eglChooseConfig(g_dpy, attribs, &g_egl_config, 1, &n) || n < 1) {
        rt_log("glx: no EGL config");
        return false;
    }
    eglBindAPI(EGL_OPENGL_ES_API);
    return true;
}

uint64_t thunk_glXGetProcAddress;
void glXGetProcAddress_thunk(Ctx* c) {
    c->rax = hle_gl_proc_address(CSTR(c->rdi));
    c->rsp += 8;
}
void glXSwapIntervalEXT_thunk(Ctx* c) {
    eglSwapInterval(g_dpy, (EGLint)(int32_t)c->rdx);
    c->rsp += 8;
}
} // namespace

uint64_t hle_dlsym_lookup(const char* name) {
    if (!strcmp(name, "glXGetProcAddress") || !strcmp(name, "glXGetProcAddressARB")) {
        if (!thunk_glXGetProcAddress) thunk_glXGetProcAddress = rt_thunk(glXGetProcAddress_thunk, "glXGetProcAddress");
        return thunk_glXGetProcAddress;
    }
    if (!strcmp(name, "glXSwapIntervalEXT")) {
        static uint64_t t = rt_thunk(glXSwapIntervalEXT_thunk, "glXSwapIntervalEXT");
        return t;
    }
    if (!strncmp(name, "gl", 2) && name[2] != 'X') return hle_gl_proc_address(name);
    return 0;
}

HLE(glXQueryExtension) { if (A1) ST32(A1, 0); if (A2) ST32(A2, 0); RET(1); }
HLE(glXQueryExtensionsString) { RET("GLX_EXT_swap_control"); }
HLE(glXChooseFBConfig) {
    // display, screen, attrib_list, *nelements: one config, opaque.
    std::lock_guard<std::mutex> l(g_lock);
    if (!init_egl()) { ST32(A3, 0); RET(0); return; }
    uint64_t* list = (uint64_t*)calloc(2, 8);
    list[0] = 1;
    ST32(A3, 1);
    RET(list);
}
HLE(glXGetVisualFromFBConfig) {
    // XVisualInfo: visual, visualid, screen, depth, class, red/green/blue masks, colormap_size, bits_per_rgb.
    uint8_t* vi = (uint8_t*)calloc(1, 64);
    uint64_t dpy = A0;
    uint64_t screens = LD64(dpy + 232);
    uint64_t visual = LD64(screens + 64);
    memcpy(vi, &visual, 8);
    uint64_t id = 0x21; memcpy(vi + 8, &id, 8);
    int32_t depth = 24, cls = 4, cmap = 256, bits = 8;
    memcpy(vi + 20, &depth, 4);
    memcpy(vi + 24, &cls, 4);
    uint64_t r = 0xff0000, gr = 0xff00, b = 0xff;
    memcpy(vi + 32, &r, 8); memcpy(vi + 40, &gr, 8); memcpy(vi + 48, &b, 8);
    memcpy(vi + 56, &cmap, 4);
    memcpy(vi + 60, &bits, 4);
    RET(vi);
}
HLE(glXCreateWindow) { RET(A2 | 0x10000000ull); }   // GLXWindow for X window A2
HLE(glXDestroyWindow) {
    std::lock_guard<std::mutex> l(g_lock);
    if (g_surface != EGL_NO_SURFACE && g_surface_window == (A1 & ~0x10000000ull)) {
        eglMakeCurrent(g_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglDestroySurface(g_dpy, g_surface);
        g_surface = EGL_NO_SURFACE;
    }
}
HLE(glXCreateNewContext) {
    // display, config, render_type, share_list, direct
    std::lock_guard<std::mutex> l(g_lock);
    if (!init_egl()) { RET(0); return; }
    const EGLint attribs[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 2, EGL_NONE};
    GlxContext* share = (GlxContext*)PTR(A3);
    EGLContext ctx = eglCreateContext(g_dpy, g_egl_config, share ? share->egl : EGL_NO_CONTEXT, attribs);
    if (ctx == EGL_NO_CONTEXT) { rt_log("glx: eglCreateContext failed 0x%x", eglGetError()); RET(0); return; }
    RET(new GlxContext{ctx});
}
HLE(glXDestroyContext) {
    GlxContext* g = (GlxContext*)PTR(A1);
    if (!g) return;
    if (tl_current == g) { eglMakeCurrent(g_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT); tl_current = nullptr; }
    eglDestroyContext(g_dpy, g->egl);
    delete g;
}
HLE(glXGetCurrentContext) { RET(tl_current); }
HLE(glXMakeContextCurrent) {
    // display, draw, read, ctx
    GlxContext* ctx = (GlxContext*)PTR(A3);
    std::lock_guard<std::mutex> l(g_lock);
    if (!ctx) {
        eglMakeCurrent(g_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        tl_current = nullptr;
        RET(1);
        return;
    }
    uint64_t window = A1 & ~0x10000000ull;
    int w = 0, h = 0;
    if (!x11_game_window_size(&w, &h)) { w = 1280; h = 720; }
    if (g_surface == EGL_NO_SURFACE || g_surface_window != window) {
        if (g_surface != EGL_NO_SURFACE) eglDestroySurface(g_dpy, g_surface);
        g_surface = rt_host_egl_surface(g_dpy, g_egl_config, w, h);
        g_surface_window = window;
        g_surface_w = w;
        g_surface_h = h;
        if (g_surface == EGL_NO_SURFACE) { rt_log("glx: the host gave no surface"); RET(0); return; }
        rt_log("glx: surface %dx%d for window 0x%llx", w, h, (unsigned long long)window);
    }
    if (!eglMakeCurrent(g_dpy, g_surface, g_surface, ctx->egl)) {
        rt_log("glx: eglMakeCurrent failed 0x%x", eglGetError());
        RET(0);
        return;
    }
    tl_current = ctx;
    RET(1);
}
HLE(glXSwapBuffers) {
    EGLSurface next = rt_host_frame_done(g_surface_w, g_surface_h, g_surface);   // the frame is still in the back buffer
    if (next != g_surface) { g_surface = next; return; }
    eglSwapBuffers(g_dpy, g_surface);
}
HLE(glXWaitGL) {}
HLE(glXWaitX) {}
