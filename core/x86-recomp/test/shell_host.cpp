// shell_host.cpp -- hosting a lifted program from an adb shell, with no UI.
//
// The program's window is an offscreen EGL surface. What it draws can be
// dumped to images and its input scripted, so a port's rendering and menus
// can be brought up and checked without an APK:
//
//   RECOMP_SCREEN=1280x720     the X screen size the program sees
//   RECOMP_DUMP_EVERY=N        write every Nth frame to frames/fNNNNNN.ppm
//   RECOMP_INPUT=...           ';'-separated <frame>:<action> items, actions:
//                              click:x,y  rclick:x,y  move:x,y  key:<evdev code>
//   RECOMP_MAX_FRAMES=N        exit after N frames

#include "../src/rt.h"
#include "../src/rt_host.h"
#include "../linux/rt_x11.h"

#include <GLES3/gl3.h>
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

double now_s() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + ts.tv_nsec * 1e-9;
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

void dump(int w, int h) {
    std::vector<uint8_t> px((size_t)w * h * 4);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    mkdir("frames", 0755);
    char path[64];
    snprintf(path, sizeof path, "frames/f%06ld.ppm", g_frame);
    FILE* f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int y = h - 1; y >= 0; y--)
        for (int x = 0; x < w; x++) fwrite(&px[((size_t)y * w + x) * 4], 1, 3, f);
    fclose(f);
}
} // namespace

void shell_host_init() {
    int w = 1280, h = 720;
    if (const char* s = getenv("RECOMP_SCREEN")) sscanf(s, "%dx%d", &w, &h);
    x11_set_screen_size(w, h);
    if (const char* s = getenv("RECOMP_DUMP_EVERY")) g_dump_every = atol(s);
    if (const char* s = getenv("RECOMP_MAX_FRAMES")) g_max_frames = atol(s);
    if (const char* s = getenv("RECOMP_INPUT")) parse_input(s);
}

EGLDisplay rt_host_egl_display() { return eglGetDisplay(EGL_DEFAULT_DISPLAY); }

EGLSurface rt_host_egl_surface(EGLDisplay dpy, EGLConfig config, int w, int h) {
    const EGLint attribs[] = {EGL_WIDTH, w, EGL_HEIGHT, h, EGL_NONE};
    return eglCreatePbufferSurface(dpy, config, attribs);
}

EGLSurface rt_host_frame_done(int w, int h, EGLSurface current) {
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
            x11_push_motion(a.a, a.b);
            x11_push_button(a.a, a.b, button, true);
            g_actions.push_back({g_frame + 4, button == 1 ? "release" : "rrelease", a.a, a.b});
        } else if (a.what == "release" || a.what == "rrelease") {
            x11_push_button(a.a, a.b, a.what == "release" ? 1 : 3, false);
        } else if (a.what == "move") {
            x11_push_motion(a.a, a.b);
        } else if (a.what == "key") {
            x11_push_key((unsigned)a.a + 8, true, 0);
            x11_push_key((unsigned)a.a + 8, false, 0);
        } else if (a.what == "dump") {
            dump(w, h);
        }
    }
    if (g_max_frames > 0 && g_frame >= g_max_frames) {
        rt_log("host: %ld frames done", g_frame);
        fflush(nullptr);
        _exit(0);
    }
    return current;
}

void rt_host_audio(const int16_t*, int, int, int) {}
