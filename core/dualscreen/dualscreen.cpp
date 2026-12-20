// dualscreen.cpp -- the native side of the shell's DualScreenPanel (see dualscreen.h).

#include "dualscreen.h"

#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <android/log.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <jni.h>
#include <stdio.h>
#include <string.h>

#include <atomic>
#include <deque>
#include <mutex>
#include <string>

namespace {

std::atomic<bool> g_wanted{false};
std::mutex g_lock;                 // the description and the taps
std::string g_description;
uint64_t g_version;                // bumped by each description that differs
uint64_t g_taken;                  // the version the shell has; 0 = none yet
std::deque<std::string> g_taps;
std::atomic<DsPointerSink> g_sink{nullptr};

// The second screen's window and the EGL surface on it. g_surface_lock is
// held from ds_render_begin to ds_render_end, so the shell never takes the
// window away in the middle of a frame.
std::mutex g_surface_lock;
ANativeWindow* g_window;
EGLDisplay g_egl_dpy = EGL_NO_DISPLAY;
EGLSurface g_egl_surface = EGL_NO_SURFACE;

// What ds_render_begin found current, for ds_render_end to put back.
struct Saved {
    EGLDisplay dpy;
    EGLSurface draw, read;
    EGLContext ctx;
    GLint draw_fb, read_fb, viewport[4], scissor[4], stencil_mask;
    GLboolean scissor_on, color_mask[4], depth_mask;
    GLfloat clear[4];
} g_saved;

void log(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void log(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    __android_log_vprint(ANDROID_LOG_INFO, "dualscreen", fmt, ap);
    va_end(ap);
}

void color(std::string& s, uint32_t argb) {
    char b[12];
    snprintf(b, sizeof b, " #%08x", argb);
    s += b;
}

void num(std::string& s, float v) {
    char b[24];
    snprintf(b, sizeof b, " %.1f", v);
    s += b;
}

/* The config a context was made with: a window surface for it must match. */
bool context_config(EGLDisplay dpy, EGLContext ctx, EGLConfig* out) {
    EGLint id = 0, n = 0;
    if (!eglQueryContext(dpy, ctx, EGL_CONFIG_ID, &id)) return false;
    const EGLint attribs[] = {EGL_CONFIG_ID, id, EGL_NONE};
    return eglChooseConfig(dpy, attribs, out, 1, &n) && n == 1;
}

void drop_surface() {   // under g_surface_lock, never current on any thread
    if (g_egl_surface != EGL_NO_SURFACE) eglDestroySurface(g_egl_dpy, g_egl_surface);
    g_egl_surface = EGL_NO_SURFACE;
}

} // namespace

/* ── the description ─────────────────────────────────────────────────────── */

DsPanel::DsPanel(int w, int h, uint32_t background) {
    s.reserve(4096);
    s += "panel";
    num(s, (float)w);
    num(s, (float)h);
    color(s, background);
    s += '\n';
}

void DsPanel::rect(float x, float y, float w, float h, uint32_t c) {
    s += "rect";
    num(s, x); num(s, y); num(s, w); num(s, h);
    color(s, c);
    s += '\n';
}

void DsPanel::frame(float x, float y, float w, float h, uint32_t c, float stroke) {
    s += "frame";
    num(s, x); num(s, y); num(s, w); num(s, h);
    color(s, c);
    num(s, stroke);
    s += '\n';
}

/* The rest of a line: printf'd, on one line. */
void DsPanel::line_text(const char* fmt, va_list ap) {
    char b[256];
    vsnprintf(b, sizeof b, fmt, ap);
    s += ' ';
    for (char* p = b; *p; p++) s += (*p == '\n' || *p == '\r') ? ' ' : *p;
    s += '\n';
}

void DsPanel::text(float x, float baseline, float size, uint32_t c, char align, const char* fmt, ...) {
    s += "text";
    num(s, x); num(s, baseline); num(s, size);
    color(s, c);
    s += ' ';
    s += (align == 'c' || align == 'r') ? align : 'l';
    va_list ap;
    va_start(ap, fmt);
    line_text(fmt, ap);
    va_end(ap);
}

void DsPanel::button(const char* id, float x, float y, float w, float h, uint32_t background, uint32_t foreground,
                     float size, const char* fmt, ...) {
    s += "button ";
    for (const char* p = id; *p; p++) s += (*p == ' ' || *p == '\n') ? '_' : *p;
    num(s, x); num(s, y); num(s, w); num(s, h);
    color(s, background);
    color(s, foreground);
    num(s, size);
    va_list ap;
    va_start(ap, fmt);
    line_text(fmt, ap);
    va_end(ap);
}

void DsPanel::pointer(float x, float y, float w, float h, float game_x, float game_y, float game_w, float game_h) {
    s += "pointer";
    num(s, x); num(s, y); num(s, w); num(s, h);
    num(s, game_x); num(s, game_y); num(s, game_w); num(s, game_h);
    s += '\n';
}

bool ds_wanted(void) { return g_wanted.load(std::memory_order_relaxed); }

void ds_publish(const char* description, size_t length) {
    std::lock_guard<std::mutex> l(g_lock);
    if (g_description.size() == length && !memcmp(g_description.data(), description, length)) return;
    g_description.assign(description, length);
    g_version++;
}

bool ds_next_tap(char* id, size_t capacity) {
    std::lock_guard<std::mutex> l(g_lock);
    if (g_taps.empty() || capacity == 0) return false;
    snprintf(id, capacity, "%s", g_taps.front().c_str());
    g_taps.pop_front();
    return true;
}

void ds_set_pointer_sink(DsPointerSink sink) { g_sink.store(sink); }

/* ── the engine drawing on the second screen ─────────────────────────────── */

bool ds_render_available(void) {
    std::lock_guard<std::mutex> l(g_surface_lock);
    return g_window != nullptr;
}

bool ds_render_begin(int* w, int* h) {
    EGLDisplay dpy = eglGetCurrentDisplay();
    EGLContext ctx = eglGetCurrentContext();
    if (dpy == EGL_NO_DISPLAY || ctx == EGL_NO_CONTEXT) return false;
    g_surface_lock.lock();
    if (!g_window) {
        g_surface_lock.unlock();
        return false;
    }
    bool made = false;
    if (g_egl_surface == EGL_NO_SURFACE || g_egl_dpy != dpy) {
        drop_surface();
        EGLConfig config;
        if (context_config(dpy, ctx, &config)) g_egl_surface = eglCreateWindowSurface(dpy, config, g_window, nullptr);
        g_egl_dpy = dpy;
        if (g_egl_surface == EGL_NO_SURFACE) {
            log("cannot make a surface on the second screen: 0x%x", eglGetError());
            g_surface_lock.unlock();
            return false;
        }
        made = true;
    }
    Saved& s = g_saved;
    s.dpy = dpy;
    s.ctx = ctx;
    s.draw = eglGetCurrentSurface(EGL_DRAW);
    s.read = eglGetCurrentSurface(EGL_READ);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &s.draw_fb);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &s.read_fb);
    glGetIntegerv(GL_VIEWPORT, s.viewport);
    glGetIntegerv(GL_SCISSOR_BOX, s.scissor);
    s.scissor_on = glIsEnabled(GL_SCISSOR_TEST);
    glGetBooleanv(GL_COLOR_WRITEMASK, s.color_mask);
    glGetBooleanv(GL_DEPTH_WRITEMASK, &s.depth_mask);
    glGetIntegerv(GL_STENCIL_WRITEMASK, &s.stencil_mask);
    glGetFloatv(GL_COLOR_CLEAR_VALUE, s.clear);
    if (!eglMakeCurrent(dpy, g_egl_surface, g_egl_surface, ctx)) {
        log("cannot draw on the second screen: 0x%x", eglGetError());
        g_surface_lock.unlock();
        return false;
    }
    if (made) eglSwapInterval(dpy, 0);   // the second screen never holds the game's frame back
    EGLint sw = 0, sh = 0;
    eglQuerySurface(dpy, g_egl_surface, EGL_WIDTH, &sw);
    eglQuerySurface(dpy, g_egl_surface, EGL_HEIGHT, &sh);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, sw, sh);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_TRUE);
    glStencilMask(0xff);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    *w = sw;
    *h = sh;
    return true;
}

void ds_render_end(void) {
    Saved& s = g_saved;
    eglSwapBuffers(s.dpy, g_egl_surface);
    eglMakeCurrent(s.dpy, s.draw, s.read, s.ctx);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s.draw_fb);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, s.read_fb);
    glViewport(s.viewport[0], s.viewport[1], s.viewport[2], s.viewport[3]);
    glScissor(s.scissor[0], s.scissor[1], s.scissor[2], s.scissor[3]);
    if (s.scissor_on) glEnable(GL_SCISSOR_TEST);
    else glDisable(GL_SCISSOR_TEST);
    glColorMask(s.color_mask[0], s.color_mask[1], s.color_mask[2], s.color_mask[3]);
    glDepthMask(s.depth_mask);
    glStencilMask((GLuint)s.stencil_mask);
    glClearColor(s.clear[0], s.clear[1], s.clear[2], s.clear[3]);
    g_surface_lock.unlock();
}

/* ── JNI: dev.unative.shell.DualScreenPanel ──────────────────────────────── */

extern "C" JNIEXPORT void JNICALL
Java_dev_unative_shell_DualScreenPanel_nativeSetWanted(JNIEnv*, jclass, jboolean wanted) {
    g_wanted.store(wanted, std::memory_order_relaxed);
    if (wanted) {
        // A panel that starts has nothing yet: it may be a new one, from an
        // activity recreated while the game kept running, and a description
        // that never changes (a menu) would otherwise never reach it.
        std::lock_guard<std::mutex> l(g_lock);
        g_taken = 0;
    }
}

/* The newest description, as bytes (the game's text need not be valid
 * modified UTF-8), or null when the panel already has it. */
extern "C" JNIEXPORT jbyteArray JNICALL
Java_dev_unative_shell_DualScreenPanel_nativeTake(JNIEnv* env, jclass) {
    std::string s;
    {
        std::lock_guard<std::mutex> l(g_lock);
        if (g_version == g_taken) return nullptr;
        g_taken = g_version;
        s = g_description;
    }
    jbyteArray a = env->NewByteArray((jsize)s.size());
    if (a) env->SetByteArrayRegion(a, 0, (jsize)s.size(), (const jbyte*)s.data());
    return a;
}

extern "C" JNIEXPORT void JNICALL
Java_dev_unative_shell_DualScreenPanel_nativeTap(JNIEnv* env, jclass, jstring id) {
    const char* c = env->GetStringUTFChars(id, nullptr);
    {
        std::lock_guard<std::mutex> l(g_lock);
        if (g_taps.size() < 64) g_taps.emplace_back(c);
    }
    env->ReleaseStringUTFChars(id, c);
}

extern "C" JNIEXPORT void JNICALL
Java_dev_unative_shell_DualScreenPanel_nativePointer(JNIEnv*, jclass, jint action, jfloat x, jfloat y, jint button) {
    if (DsPointerSink sink = g_sink.load()) sink(action, x, y, button);
}

extern "C" JNIEXPORT void JNICALL
Java_dev_unative_shell_DualScreenPanel_nativeSurface(JNIEnv* env, jclass, jobject surface) {
    std::lock_guard<std::mutex> l(g_surface_lock);
    drop_surface();
    if (g_window) ANativeWindow_release(g_window);
    g_window = surface ? ANativeWindow_fromSurface(env, surface) : nullptr;
    log("second screen surface %s", g_window ? "ready" : "gone");
}
