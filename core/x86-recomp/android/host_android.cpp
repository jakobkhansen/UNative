// host_android.cpp -- hosting a lifted program in an Android activity.
//
// The activity (dev.unative.shell.NativeGameActivity) owns the window and the
// input; this side runs the program on a thread of its own and connects it
// to them:
//
//   * the program's X window is the activity's Surface, sized to the window
//     the program asked for (the compositor scales it to the screen);
//   * touches, mice and keys become X events, in the window's coordinates;
//   * what the program writes to ALSA plays through AAudio;
//   * when the Surface goes away (the app is backgrounded) rendering stops
//     until a new one arrives, and the program's frame resumes into it.

#include "../src/rt.h"
#include "../src/rt_host.h"
#include "dualscreen.h"

#include <aaudio/AAudio.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <jni.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <vector>

namespace {

std::mutex g_lock;
std::condition_variable g_cv;
ANativeWindow* g_window;         // the activity's surface, or null while there is none
bool g_window_changed;           // a new surface (or none) the game thread has not taken up yet
EGLDisplay g_dpy = EGL_NO_DISPLAY;
EGLConfig g_egl_config;
EGLSurface g_surface = EGL_NO_SURFACE;
int g_game_w = 1280, g_game_h = 720;   // the program's window
std::atomic<int> g_view_w{1}, g_view_h{1};

/* Pointer events from a touch screen arrive in bursts a mouse never makes: a
 * finger lands somewhere new and presses at once, or taps and lifts within a
 * frame. Programs update hover state from motion once a frame and only take
 * a click on what is hovered, and sample buttons once a frame, so events are
 * spread over frames: a press is delivered a frame after the motion that
 * brought the pointer there, and a release at least a frame after its press. */
long g_frame;                    // frames ended, under g_lock
struct Pending { long due; int kind, x, y, button; };   // kind: 0 motion, 1 press, 2 release
std::vector<Pending> g_pending;

void deliver(const Pending& p) {
    if (p.kind == 0) rt_input_motion(p.x, p.y);
    else rt_input_button(p.x, p.y, p.button, p.kind == 1);
}

/* Queues behind anything still pending, never sooner than [min_due]; a press or
 * release comes at least a frame after the event before it. */
void queue(int kind, int x, int y, int button, long min_due) {
    long due = min_due;
    if (!g_pending.empty()) {
        long after = g_pending.back().due + (kind != 0 ? 1 : 0);
        if (after > due) due = after;
    }
    if (due <= g_frame && g_pending.empty()) { deliver({due, kind, x, y, button}); return; }
    g_pending.push_back({due, kind, x, y, button});
}

/* A pointer action in the program's window coordinates (under g_lock).
 * action: 0 down, 1 up, 2 move, 3 wheel. */
void pointer_event(int action, int gx, int gy, int button) {
    switch (action) {
    case 0:   // down: get there, then press a frame later
        queue(0, gx, gy, 0, g_frame);
        queue(1, gx, gy, button, g_frame + 1);
        break;
    case 1:   // up: at least a frame after the press
        queue(0, gx, gy, 0, g_frame);
        queue(2, gx, gy, button, g_frame + 1);
        break;
    case 2: queue(0, gx, gy, 0, g_frame); break;   // move
    case 3:   // the wheel: a click with nothing to hold
        queue(1, gx, gy, button, g_frame);
        queue(2, gx, gy, button, g_frame + 1);
        break;
    }
}

/* Touches the second screen forwards (core/dualscreen), already in the program's coordinates. */
void second_screen_pointer(int action, float x, float y, int button) {
    std::lock_guard<std::mutex> l(g_lock);
    pointer_event(action, (int)x, (int)y, button);
}

/* ── audio ─────────────────────────────────────────────────────────────── */

struct Audio {
    AAudioStream* stream = nullptr;
    int rate = 0, channels = 0;
    std::vector<int16_t> ring;          // interleaved samples
    std::atomic<size_t> read{0}, write{0};
    bool paused = false;
} g_audio;

aaudio_data_callback_result_t audio_cb(AAudioStream*, void*, void* data, int32_t frames) {
    Audio& a = g_audio;
    int16_t* out = (int16_t*)data;
    size_t want = (size_t)frames * a.channels, cap = a.ring.size();
    size_t r = a.read.load(std::memory_order_relaxed), w = a.write.load(std::memory_order_acquire);
    size_t have = w - r, n = have < want ? have : want;
    for (size_t i = 0; i < n; i++) out[i] = a.ring[(r + i) % cap];
    for (size_t i = n; i < want; i++) out[i] = 0;
    a.read.store(r + n, std::memory_order_release);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

void audio_open(int rate, int channels) {
    AAudioStreamBuilder* b = nullptr;
    if (AAudio_createStreamBuilder(&b) != AAUDIO_OK) return;
    AAudioStreamBuilder_setSampleRate(b, rate);
    AAudioStreamBuilder_setChannelCount(b, channels);
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStreamBuilder_setUsage(b, AAUDIO_USAGE_GAME);
    AAudioStreamBuilder_setDataCallback(b, audio_cb, nullptr);
    g_audio.ring.assign((size_t)rate / 4 * channels, 0);   // a quarter second
    g_audio.rate = rate;
    g_audio.channels = channels;
    if (AAudioStreamBuilder_openStream(b, &g_audio.stream) == AAUDIO_OK) {
        AAudioStream_requestStart(g_audio.stream);
        rt_log("host: audio %d Hz, %d channels", rate, channels);
    } else {
        g_audio.stream = nullptr;
        rt_log("host: could not open an audio stream");
    }
    AAudioStreamBuilder_delete(b);
}

/* ── the program's thread ──────────────────────────────────────────────── */

struct StartArgs { std::string exe, home, cwd; };

void* program_main(void* p) {
    StartArgs* a = (StartArgs*)p;
    setenv("HOME", a->home.c_str(), 1);
    mkdir(a->home.c_str(), 0700);
    if (chdir(a->cwd.c_str()) != 0) rt_log("host: cannot enter %s", a->cwd.c_str());
    g_config.exe_path = strdup(a->exe.c_str());
    if (!rt_load_image(g_config.exe_path)) {
        rt_log("host: cannot load %s", g_config.exe_path);
        _exit(1);
    }
    static char* argv[] = {(char*)g_config.exe_path, nullptr};
    rt_start(1, argv, environ);
}

std::string jstr(JNIEnv* env, jstring s) {
    if (!s) return {};
    const char* c = env->GetStringUTFChars(s, nullptr);
    std::string r(c);
    env->ReleaseStringUTFChars(s, c);
    return r;
}

/* View coordinates to the program's window. */
void to_game(float x, float y, int* gx, int* gy) {
    *gx = (int)(x * g_game_w / g_view_w.load());
    *gy = (int)(y * g_game_h / g_view_h.load());
}

/* Android key codes to Linux evdev codes (X keycode = evdev + 8). */
int evdev_for(int k) {
    if (k >= 29 && k <= 54) {   // KEYCODE_A..Z
        static const int letters[] = {30, 48, 46, 32, 18, 33, 34, 35, 23, 36, 37, 38, 50, 49, 24, 25, 16, 19, 31, 20, 22, 47, 17, 45, 21, 44};
        return letters[k - 29];
    }
    if (k >= 7 && k <= 16) return k == 7 ? 11 : k - 6;   // KEYCODE_0..9
    switch (k) {
    case 111: case 4: return 1;          // ESCAPE, BACK
    case 62: return 57;                  // SPACE
    case 66: return 28;                  // ENTER
    case 61: return 15;                  // TAB
    case 67: return 14;                  // DEL (backspace)
    case 59: return 42; case 60: return 54;   // shifts
    case 113: return 29; case 114: return 97; // ctrls
    case 57: return 56; case 58: return 100;  // alts
    case 19: return 103; case 20: return 108; case 21: return 105; case 22: return 106;   // arrows
    case 131: return 59; case 132: return 60; case 133: return 61; case 134: return 62;   // F1..
    case 135: return 63; case 136: return 64; case 137: return 65; case 138: return 66;
    case 139: return 67; case 140: return 68; case 141: return 87; case 142: return 88;
    case 69: return 12; case 70: return 13; case 71: return 26; case 72: return 27;
    case 74: return 39; case 75: return 40; case 68: return 41; case 73: return 43;
    case 55: return 51; case 56: return 52; case 76: return 53;
    default: return 0;
    }
}

} // namespace

/* ── what the runtime asks of its host ──────────────────────────────────── */

EGLDisplay rt_host_egl_display() { return eglGetDisplay(EGL_DEFAULT_DISPLAY); }

EGLSurface rt_host_egl_surface(EGLDisplay dpy, EGLConfig config, int w, int h) {
    std::unique_lock<std::mutex> l(g_lock);
    g_dpy = dpy;
    g_egl_config = config;
    g_game_w = w;
    g_game_h = h;
    g_cv.wait(l, [] { return g_window != nullptr; });
    ANativeWindow_setBuffersGeometry(g_window, w, h, WINDOW_FORMAT_RGBA_8888);
    g_surface = eglCreateWindowSurface(dpy, config, g_window, nullptr);
    g_window_changed = false;
    return g_surface;
}

/* A frame ended: the input due by now goes to the program. With g_lock held. */
static void frame_ended() {
    g_frame++;
    size_t n = 0;
    while (n < g_pending.size() && g_pending[n].due <= g_frame) deliver(g_pending[n++]);
    g_pending.erase(g_pending.begin(), g_pending.begin() + n);
}

EGLSurface rt_host_frame_done(int, int, EGLSurface current) {
    std::unique_lock<std::mutex> l(g_lock);
    frame_ended();
    if (!g_window_changed) return current;
    // The surface went away (or a new one came): let go of the old one, wait
    // for a window, and carry on in a surface made for it.
    EGLContext ctx = eglGetCurrentContext();
    eglMakeCurrent(g_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx);
    if (current != EGL_NO_SURFACE) eglDestroySurface(g_dpy, current);
    g_surface = EGL_NO_SURFACE;
    g_window_changed = false;
    g_cv.notify_all();
    g_cv.wait(l, [] { return g_window != nullptr; });
    ANativeWindow_setBuffersGeometry(g_window, g_game_w, g_game_h, WINDOW_FORMAT_RGBA_8888);
    g_surface = eglCreateWindowSurface(g_dpy, g_egl_config, g_window, nullptr);
    g_window_changed = false;
    eglMakeCurrent(g_dpy, g_surface, g_surface, ctx);
    rt_log("host: rendering into a new surface");
    return g_surface;
}

/* A Vulkan program's window is the Surface itself, its buffers the size of
 * the program's frames (the compositor scales them). It does not yet carry
 * on into a new Surface after the app comes back from the background. */
ANativeWindow* rt_host_window(int w, int h) {
    std::unique_lock<std::mutex> l(g_lock);
    g_game_w = w;
    g_game_h = h;
    g_cv.wait(l, [] { return g_window != nullptr; });
    ANativeWindow_setBuffersGeometry(g_window, w, h, WINDOW_FORMAT_RGBA_8888);
    return g_window;
}

void rt_host_presented(int, int) {
    std::lock_guard<std::mutex> l(g_lock);
    frame_ended();
}

void rt_host_audio(const int16_t* frames, int count, int channels, int rate) {
    Audio& a = g_audio;
    if (!a.stream) {
        if (a.rate) return;           // opening failed once already
        audio_open(rate, channels);
        if (!a.stream) return;
    }
    size_t cap = a.ring.size(), n = (size_t)count * channels;
    size_t r = a.read.load(std::memory_order_acquire), w = a.write.load(std::memory_order_relaxed);
    if (w - r + n > cap) return;      // the device is behind: drop rather than block the program
    for (size_t i = 0; i < n; i++) a.ring[(w + i) % cap] = frames[i];
    a.write.store(w + n, std::memory_order_release);
}

int rt_host_audio_queued() {
    Audio& a = g_audio;
    if (!a.stream || !a.channels) return 0;
    size_t r = a.read.load(std::memory_order_acquire), w = a.write.load(std::memory_order_acquire);
    return (int)((w - r) / (size_t)a.channels);
}

/* ── JNI: dev.unative.shell.NativeGameActivity ─────────────────────────── */

extern "C" JNIEXPORT void JNICALL
Java_dev_unative_shell_NativeGameActivity_nativeStart(JNIEnv* env, jclass, jstring exe, jstring home, jstring cwd,
                                                      jstring log, jint screen_w, jint screen_h) {
    static bool started;
    if (started) return;
    started = true;
    std::string logp = jstr(env, log);
    if (!logp.empty()) rt_set_log_file(logp.c_str());
    rt_screen_size(screen_w, screen_h);
    ds_set_pointer_sink(second_screen_pointer);
    auto* a = new StartArgs{jstr(env, exe), jstr(env, home), jstr(env, cwd)};
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    // Lifted calls nest as deeply on the host stack as the program's do on its own.
    pthread_attr_setstacksize(&attr, 64u << 20);
    pthread_t t;
    pthread_create(&t, &attr, program_main, a);
    pthread_attr_destroy(&attr);
}

extern "C" JNIEXPORT void JNICALL
Java_dev_unative_shell_NativeGameActivity_nativeSurface(JNIEnv* env, jclass, jobject surface, jint w, jint h) {
    std::unique_lock<std::mutex> l(g_lock);
    ANativeWindow* old = g_window;
    g_window = surface ? ANativeWindow_fromSurface(env, surface) : nullptr;
    if (w > 0 && h > 0) { g_view_w = w; g_view_h = h; }
    if (g_surface != EGL_NO_SURFACE || old) {
        // The game thread is rendering into the old surface: have it let go
        // before Android takes the surface back (bounded, in case it is busy
        // loading and not swapping at all).
        g_window_changed = true;
        if (!surface) g_cv.wait_for(l, std::chrono::seconds(2), [] { return g_surface == EGL_NO_SURFACE; });
    }
    if (old) ANativeWindow_release(old);
    g_cv.notify_all();
}

extern "C" JNIEXPORT void JNICALL
Java_dev_unative_shell_NativeGameActivity_nativePointer(JNIEnv*, jclass, jint action, jfloat x, jfloat y, jint button) {
    int gx, gy;
    to_game(x, y, &gx, &gy);
    std::lock_guard<std::mutex> l(g_lock);
    pointer_event(action, gx, gy, button);
}

extern "C" JNIEXPORT void JNICALL
Java_dev_unative_shell_NativeGameActivity_nativeKey(JNIEnv*, jclass, jint keycode, jboolean down) {
    int code = evdev_for(keycode);
    if (code) rt_input_key((unsigned)code, down);
}

/* A game controller's whole state (RT_PAD_* buttons, triggers 0..255, sticks
 * -32768..32767 with y up), whenever it changes. */
extern "C" JNIEXPORT void JNICALL
Java_dev_unative_shell_NativeGameActivity_nativePad(JNIEnv*, jclass, jint index, jboolean connected, jint buttons,
                                                    jint lt, jint rt, jint lx, jint ly, jint rx, jint ry) {
    RtPad p{(uint16_t)buttons, (uint8_t)lt, (uint8_t)rt, (int16_t)lx, (int16_t)ly, (int16_t)rx, (int16_t)ry};
    rt_input_pad(index, &p, connected);
}

extern "C" JNIEXPORT void JNICALL
Java_dev_unative_shell_NativeGameActivity_nativeFocus(JNIEnv*, jclass, jboolean focused) {
    rt_input_focus(focused);
    if (g_audio.stream) {
        if (focused) AAudioStream_requestStart(g_audio.stream);
        else AAudioStream_requestPause(g_audio.stream);
    }
}
