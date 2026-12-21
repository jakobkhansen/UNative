// shell_host.cpp -- hosting a lifted program from an adb shell, with no UI.
//
// The program's window is offscreen: an EGL surface for a GL program, an
// image reader for a Vulkan one (its frames scaled to the screen). What it
// draws can be dumped to images and its input scripted, so a port's
// rendering and menus can be brought up and checked without an APK:
//
//   RECOMP_SCREEN=1280x720     the screen size the program sees
//   RECOMP_DUMP_EVERY=N        write every Nth frame to frames/fNNNNNN.ppm
//   RECOMP_INPUT=...           ';'-separated <frame>:<action> items, actions:
//                              click:x,y  rclick:x,y  move:x,y  key:<evdev code>
//                              pad:<RT_PAD_* buttons>,<frames held>
//                              stick:x,y  rstick:x,y (a controller's sticks, held)
//   RECOMP_PAD=1               a controller connected from the start (else at
//                              the first pad or stick action)
//   RECOMP_MAX_FRAMES=N        exit after N frames
//   RECOMP_AUDIO=<file>        write what the program plays there (raw S16)
//
// Audio goes nowhere (or to RECOMP_AUDIO), but is taken at the rate a device
// would play it.
//
// kill -QUIT <pid> logs what every guest thread is doing, and the program
// goes on: for a hang.

#include "../src/rt.h"
#include "../src/rt_host.h"

#include <GLES3/gl3.h>
#include <signal.h>
#include <android/hardware_buffer.h>
#include <media/NdkImageReader.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <string>
#include <vector>

namespace {
long g_frame;
long g_dump_every, g_max_frames;
struct Action { long frame; std::string what; int a, b; };
std::vector<Action> g_actions;
double g_fps_t0;
int g_screen_w = 1280, g_screen_h = 720;
AImageReader* g_reader;          // a Vulkan program's window
ANativeWindow* g_window;
RtPad g_pad;
bool g_pad_connected;
double g_audio_t0, g_audio_frames;   // what was given, against the clock

double now_s() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + ts.tv_nsec * 1e-9;
}

void send_pad() {
    g_pad_connected = true;
    rt_input_pad(0, &g_pad, true);
}

void parse_input(const char* s) {
    std::string all(s);
    size_t at = 0;
    while (at < all.size()) {
        size_t end = all.find(';', at);
        std::string item = all.substr(at, end == std::string::npos ? std::string::npos : end - at);
        at = end == std::string::npos ? all.size() : end + 1;
        Action a = {};
        char what[32] = {0};
        if (sscanf(item.c_str(), "%ld:%31[a-z]:%d,%d", &a.frame, what, &a.a, &a.b) >= 3) {
            a.what = what;
            g_actions.push_back(a);
        }
    }
}

/* Writes RGBA rows (bottom-up for GL) to frames/fNNNNNN.ppm. */
void write_frame(const uint8_t* px, int w, int h, size_t stride, bool bottom_up) {
    mkdir("frames", 0755);
    char path[64];
    snprintf(path, sizeof path, "frames/f%06ld.ppm", g_frame);
    FILE* f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int r = 0; r < h; r++) {
        const uint8_t* row = px + (size_t)(bottom_up ? h - 1 - r : r) * stride;
        for (int x = 0; x < w; x++) fwrite(row + (size_t)x * 4, 1, 3, f);
    }
    fclose(f);
}

void dump_gl(int w, int h) {
    std::vector<uint8_t> px((size_t)w * h * 4);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    write_frame(px.data(), w, h, (size_t)w * 4, true);
}

/* The newest frame a Vulkan program presented: written when asked, and
 * taken either way, so the window never runs out of buffers. */
void take_image(bool write) {
    AImage* img = nullptr;
    if (!g_reader || AImageReader_acquireLatestImage(g_reader, &img) != AMEDIA_OK || !img) return;
    uint8_t* data = nullptr;
    int len = 0, stride = 0, w = 0, h = 0;
    if (write && AImage_getPlaneData(img, 0, &data, &len) == AMEDIA_OK && AImage_getPlaneRowStride(img, 0, &stride) == AMEDIA_OK &&
        AImage_getWidth(img, &w) == AMEDIA_OK && AImage_getHeight(img, &h) == AMEDIA_OK)
        write_frame(data, w, h, (size_t)stride, false);
    AImage_delete(img);
}
void dump_image(int, int) { take_image(true); }

/* A frame done: counting, the frame rate, dumps, scripted input, the end. */
void frame(int w, int h, void (*dump)(int, int)) {
    g_frame++;
    if (g_frame == 1) g_fps_t0 = now_s();
    if (g_frame % 300 == 0) {
        double t = now_s();
        rt_log("host: frame %ld, %.1f fps", g_frame, 299.0 / (t - g_fps_t0));
        g_fps_t0 = t;
    }
    if (g_dump_every > 0 && g_frame % g_dump_every == 0) dump(w, h);
    for (size_t i = 0; i < g_actions.size(); i++) {
        const Action a = g_actions[i];
        if (a.frame != g_frame) continue;
        rt_log("host: frame %ld: %s %d,%d", g_frame, a.what.c_str(), a.a, a.b);
        if (a.what == "click" || a.what == "rclick") {
            // Held for a few frames, as a real click is: a game that samples
            // the button once per frame would miss a press and release that
            // arrive together.
            int button = a.what == "click" ? 1 : 3;
            rt_input_motion(a.a, a.b);
            rt_input_button(a.a, a.b, button, true);
            g_actions.push_back({g_frame + 4, button == 1 ? "release" : "rrelease", a.a, a.b});
        } else if (a.what == "release" || a.what == "rrelease") {
            rt_input_button(a.a, a.b, a.what == "release" ? 1 : 3, false);
        } else if (a.what == "move") {
            rt_input_motion(a.a, a.b);
        } else if (a.what == "key") {
            rt_input_key((unsigned)a.a, true);
            rt_input_key((unsigned)a.a, false);
        } else if (a.what == "pad") {
            g_pad.buttons |= (uint16_t)a.a;
            send_pad();
            g_actions.push_back({g_frame + (a.b > 0 ? a.b : 4), "padup", a.a, 0});
        } else if (a.what == "padup") {
            g_pad.buttons &= (uint16_t)~a.a;
            send_pad();
        } else if (a.what == "stick" || a.what == "rstick") {
            (a.what == "stick" ? g_pad.lx : g_pad.rx) = (int16_t)a.a;
            (a.what == "stick" ? g_pad.ly : g_pad.ry) = (int16_t)a.b;
            send_pad();
        } else if (a.what == "dump") {
            dump(w, h);
        }
    }
    if (g_max_frames > 0 && g_frame >= g_max_frames) {
        rt_log("host: %ld frames done", g_frame);
        fflush(nullptr);
        _exit(0);
    }
}
} // namespace

void shell_host_init() {
    int w = 1280, h = 720;
    if (const char* s = getenv("RECOMP_SCREEN")) sscanf(s, "%dx%d", &w, &h);
    rt_screen_size(w, h);
    g_screen_w = w;
    g_screen_h = h;
    if (const char* s = getenv("RECOMP_DUMP_EVERY")) g_dump_every = atol(s);
    if (const char* s = getenv("RECOMP_MAX_FRAMES")) g_max_frames = atol(s);
    if (const char* s = getenv("RECOMP_INPUT")) parse_input(s);
    if (getenv("RECOMP_PAD")) send_pad();
    signal(SIGQUIT, [](int) { rt_log_threads(); });
}

EGLDisplay rt_host_egl_display() { return eglGetDisplay(EGL_DEFAULT_DISPLAY); }

EGLSurface rt_host_egl_surface(EGLDisplay dpy, EGLConfig config, int w, int h) {
    const EGLint attribs[] = {EGL_WIDTH, w, EGL_HEIGHT, h, EGL_NONE};
    return eglCreatePbufferSurface(dpy, config, attribs);
}

EGLSurface rt_host_frame_done(int w, int h, EGLSurface current) {
    frame(w, h, dump_gl);
    return current;
}

ANativeWindow* rt_host_window(int, int) {
    if (!g_window) {
        AImageReader_newWithUsage(g_screen_w, g_screen_h, AIMAGE_FORMAT_RGBA_8888,
                                  AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT | AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN, 4, &g_reader);
        if (g_reader) AImageReader_getWindow(g_reader, &g_window);
        rt_log("host: offscreen window %dx%d%s", g_screen_w, g_screen_h, g_window ? "" : " could not be made");
    }
    return g_window;
}

void rt_host_presented(int w, int h) {
    frame(w, h, dump_image);
    take_image(false);
}

/* No speaker: the audio is dropped, at the rate a device would play it (a
 * quarter second's worth at most is taken ahead), or with RECOMP_AUDIO
 * written to that file as it is taken (raw interleaved S16, at the rate and
 * channels the program first gives). */
static int g_audio_rate;
static FILE* g_audio_file;
void rt_host_audio(const int16_t* frames, int count, int channels, int rate) {
    double t = now_s();
    if (g_audio_rate != rate || g_audio_t0 == 0) {
        if (!g_audio_rate) {
            if (const char* path = getenv("RECOMP_AUDIO")) {
                g_audio_file = fopen(path, "wb");
                rt_log("host: audio %d Hz, %d channels, to %s", rate, channels, path);
            }
        }
        g_audio_rate = rate;
        g_audio_t0 = t;
        g_audio_frames = 0;
    }
    if (rt_host_audio_queued() + count > rate / 4) return;
    g_audio_frames += count;
    if (g_audio_file) {
        fwrite(frames, sizeof(int16_t) * channels, count, g_audio_file);
        fflush(g_audio_file);   // the program is usually ended by a signal
    }
}
int rt_host_audio_queued() {
    if (!g_audio_rate) return 0;
    double played = (now_s() - g_audio_t0) * g_audio_rate;
    if (played > g_audio_frames) {   // ran dry: start counting again from now
        g_audio_t0 = now_s();
        g_audio_frames = 0;
        return 0;
    }
    return (int)(g_audio_frames - played);
}
