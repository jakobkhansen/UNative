// hle_x11.cpp -- Xlib for a program with no X server: a one-screen,
// one-window server inside the process.
//
// Programs read Xlib's structures directly through its macros
// (ScreenCount, RootWindow, DisplayWidth, BlackPixel...), so the Display,
// Screen, Visual and XEvent handed to the program are laid out exactly as
// Xlib lays them out on x86-64. Windows, atoms and properties are kept just
// well enough for a game's window handling: windows map at once (MapNotify,
// VisibilityNotify, Expose, FocusIn), there is no window manager, and no X
// extension is present. Input comes from the host (x11_push_*), which turns
// touches, mice and keys into X events.

#include "rt.h"
#include "rt_x11.h"

#include <fcntl.h>
#include <unistd.h>

#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace {

/* Offsets in Xlib's x86-64 _XPrivDisplay and Screen. */
constexpr size_t kDpyFd = 16, kDpyProtoMajor = 24, kDpyVendor = 32, kDpyByteOrder = 80, kDpyBitmapUnit = 84,
                 kDpyBitmapPad = 88, kDpyRelease = 116, kDpyDisplayName = 216, kDpyDefaultScreen = 224,
                 kDpyNScreens = 228, kDpyScreens = 232, kDpyMinKeycode = 256, kDpyMaxKeycode = 260;
constexpr size_t kScrDisplay = 8, kScrRoot = 16, kScrWidth = 24, kScrHeight = 28, kScrMWidth = 32, kScrMHeight = 36,
                 kScrNDepths = 40, kScrDepths = 48, kScrRootDepth = 56, kScrRootVisual = 64, kScrDefaultGc = 72,
                 kScrCmap = 80, kScrWhite = 88, kScrBlack = 96, kScrMaxMaps = 104, kScrMinMaps = 108;

constexpr uint64_t kRoot = 0x100, kFirstWindow = 0x400001;

struct Window {
    uint64_t id;
    int x, y, w, h;
    long mask = 0;
    bool mapped = false;
};

struct State {
    std::mutex lock;
    std::condition_variable cv;
    std::deque<XEventBlob> queue;
    uint8_t* display = nullptr;
    uint8_t* screen = nullptr;
    uint8_t* visual = nullptr;
    uint8_t* depth = nullptr;
    int screen_w = 1280, screen_h = 720;
    std::map<uint64_t, Window> windows;
    uint64_t next_window = kFirstWindow;
    std::map<std::string, uint64_t> atoms;
    std::map<uint64_t, std::string> atom_names;
    uint64_t next_atom = 0x1000;
    unsigned long serial = 1;
    int pointer_x = 0, pointer_y = 0;
    unsigned button_state = 0;
    uint64_t focus_window = 0;
    int pipe_r = -1, pipe_w = -1;
    uint64_t wm_protocols = 0, wm_delete = 0;
};
State g;

uint64_t now_ms() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

void put32(uint8_t* p, size_t o, uint32_t v) { memcpy(p + o, &v, 4); }
void put64(uint8_t* p, size_t o, uint64_t v) { memcpy(p + o, &v, 8); }

uint64_t game_window() {
    for (auto& [id, w] : g.windows) if (w.mapped) return id;
    return g.windows.empty() ? 0 : g.windows.begin()->first;
}

/* Common header: type, serial, send_event, display, window. */
XEventBlob header(int type, uint64_t window) {
    XEventBlob e = {};
    put32(e.b, 0, (uint32_t)type);
    put64(e.b, 8, g.serial++);
    put64(e.b, 24, (uint64_t)(uintptr_t)g.display);
    put64(e.b, 32, window);
    return e;
}

void enqueue_locked(const XEventBlob& e) {
    g.queue.push_back(e);
    if (g.pipe_w >= 0) { char ch = 1; (void)!write(g.pipe_w, &ch, 1); }
    g.cv.notify_all();
}

void drain_pipe_locked() {
    if (g.pipe_r < 0 || !g.queue.empty()) return;
    char buf[64];
    while (read(g.pipe_r, buf, sizeof buf) > 0) {}
}

/* Pointer and key events share a layout up to same_screen. */
XEventBlob input_event(int type, uint64_t window, int x, int y, unsigned state, unsigned detail) {
    XEventBlob e = header(type, window);
    put64(e.b, 40, kRoot);              // root
    put64(e.b, 48, 0);                  // subwindow
    put64(e.b, 56, now_ms());           // time
    put32(e.b, 64, (uint32_t)x);
    put32(e.b, 68, (uint32_t)y);
    put32(e.b, 72, (uint32_t)x);        // x_root
    put32(e.b, 76, (uint32_t)y);        // y_root
    put32(e.b, 80, state);
    put32(e.b, 84, detail);             // keycode / button / is_hint
    put32(e.b, 88, 1);                  // same_screen
    return e;
}

void configure_locked(Window& w) {
    XEventBlob e = header(22, w.id);    // ConfigureNotify
    put64(e.b, 32, w.id);               // event
    put64(e.b, 40, w.id);               // window
    put32(e.b, 48, (uint32_t)w.x);
    put32(e.b, 52, (uint32_t)w.y);
    put32(e.b, 56, (uint32_t)w.w);
    put32(e.b, 60, (uint32_t)w.h);
    enqueue_locked(e);
}

void map_locked(Window& w) {
    w.mapped = true;
    XEventBlob m = header(19, w.id);    // MapNotify: event, window
    put64(m.b, 40, w.id);
    enqueue_locked(m);
    XEventBlob v = header(15, w.id);    // VisibilityNotify: state Unobscured
    put32(v.b, 40, 0);
    enqueue_locked(v);
    configure_locked(w);
    XEventBlob x = header(12, w.id);    // Expose
    put32(x.b, 48, (uint32_t)w.w);
    put32(x.b, 52, (uint32_t)w.h);
    enqueue_locked(x);
    XEventBlob f = header(9, w.id);     // FocusIn
    enqueue_locked(f);
    g.focus_window = w.id;
}

void build_display() {
    g.display = (uint8_t*)calloc(1, 4096);
    g.screen = (uint8_t*)calloc(1, 256);
    g.visual = (uint8_t*)calloc(1, 64);
    g.depth = (uint8_t*)calloc(1, 32);
    // Visual: ext_data, visualid, class, red/green/blue masks, bits_per_rgb, map_entries.
    put64(g.visual, 8, 0x21);
    put32(g.visual, 16, 4);             // TrueColor
    put64(g.visual, 24, 0xff0000);
    put64(g.visual, 32, 0x00ff00);
    put64(g.visual, 40, 0x0000ff);
    put32(g.visual, 48, 8);
    put32(g.visual, 52, 256);
    // Depth: depth, nvisuals, visuals.
    put32(g.depth, 0, 24);
    put32(g.depth, 4, 1);
    put64(g.depth, 8, (uint64_t)(uintptr_t)g.visual);

    put64(g.screen, kScrDisplay, (uint64_t)(uintptr_t)g.display);
    put64(g.screen, kScrRoot, kRoot);
    put32(g.screen, kScrWidth, (uint32_t)g.screen_w);
    put32(g.screen, kScrHeight, (uint32_t)g.screen_h);
    put32(g.screen, kScrMWidth, (uint32_t)(g.screen_w * 254 / 960));   // ~96 dpi
    put32(g.screen, kScrMHeight, (uint32_t)(g.screen_h * 254 / 960));
    put32(g.screen, kScrNDepths, 1);
    put64(g.screen, kScrDepths, (uint64_t)(uintptr_t)g.depth);
    put32(g.screen, kScrRootDepth, 24);
    put64(g.screen, kScrRootVisual, (uint64_t)(uintptr_t)g.visual);
    put64(g.screen, kScrDefaultGc, 0x40);
    put64(g.screen, kScrCmap, 0x20);
    put64(g.screen, kScrWhite, 0xffffff);
    put64(g.screen, kScrBlack, 0);
    put32(g.screen, kScrMaxMaps, 1);
    put32(g.screen, kScrMinMaps, 1);

    int fds[2];
    if (pipe2(fds, O_CLOEXEC | O_NONBLOCK) == 0) { g.pipe_r = fds[0]; g.pipe_w = fds[1]; }
    put32(g.display, kDpyFd, (uint32_t)g.pipe_r);
    put32(g.display, kDpyProtoMajor, 11);
    put64(g.display, kDpyVendor, (uint64_t)(uintptr_t)"UNative");
    put32(g.display, kDpyByteOrder, 0);  // LSBFirst
    put32(g.display, kDpyBitmapUnit, 32);
    put32(g.display, kDpyBitmapPad, 32);
    put32(g.display, kDpyRelease, 12000000);
    put64(g.display, kDpyDisplayName, (uint64_t)(uintptr_t)":0");
    put32(g.display, kDpyDefaultScreen, 0);
    put32(g.display, kDpyNScreens, 1);
    put64(g.display, kDpyScreens, (uint64_t)(uintptr_t)g.screen);
    put32(g.display, kDpyMinKeycode, 8);
    put32(g.display, kDpyMaxKeycode, 255);

    static const char* predefined[] = {nullptr, "PRIMARY", "SECONDARY", "ARC", "ATOM", "BITMAP", "CARDINAL", "COLORMAP",
        "CURSOR", "CUT_BUFFER0", "CUT_BUFFER1", "CUT_BUFFER2", "CUT_BUFFER3", "CUT_BUFFER4", "CUT_BUFFER5", "CUT_BUFFER6",
        "CUT_BUFFER7", "DRAWABLE", "FONT", "INTEGER", "PIXMAP", "POINT", "RECTANGLE", "RESOURCE_MANAGER",
        "RGB_COLOR_MAP", "RGB_BEST_MAP", "RGB_BLUE_MAP", "RGB_DEFAULT_MAP", "RGB_GRAY_MAP", "RGB_GREEN_MAP",
        "RGB_RED_MAP", "STRING", "VISUALID", "WINDOW", "WM_COMMAND", "WM_HINTS", "WM_CLIENT_MACHINE",
        "WM_ICON_NAME", "WM_ICON_SIZE", "WM_NAME", "WM_NORMAL_HINTS", "WM_SIZE_HINTS", "WM_ZOOM_HINTS",
        "MIN_SPACE", "NORM_SPACE", "MAX_SPACE", "END_SPACE", "SUPERSCRIPT_X", "SUPERSCRIPT_Y", "SUBSCRIPT_X",
        "SUBSCRIPT_Y", "UNDERLINE_POSITION", "UNDERLINE_THICKNESS", "STRIKEOUT_ASCENT", "STRIKEOUT_DESCENT",
        "ITALIC_ANGLE", "X_HEIGHT", "QUAD_WIDTH", "WEIGHT", "POINT_SIZE", "RESOLUTION", "COPYRIGHT", "NOTICE",
        "FONT_NAME", "FAMILY_NAME", "FULL_NAME", "CAP_HEIGHT", "WM_CLASS", "WM_TRANSIENT_FOR"};
    for (uint64_t i = 1; i < sizeof predefined / sizeof *predefined; i++) {
        g.atoms[predefined[i]] = i;
        g.atom_names[i] = predefined[i];
    }
}

uint64_t intern_locked(const char* name, bool only_if_exists) {
    auto it = g.atoms.find(name);
    if (it != g.atoms.end()) return it->second;
    if (only_if_exists) return 0;
    uint64_t a = g.next_atom++;
    g.atoms[name] = a;
    g.atom_names[a] = name;
    return a;
}

bool event_window_matches(const XEventBlob& e, uint64_t w) {
    uint64_t ew;
    memcpy(&ew, e.b + 32, 8);
    return ew == w;
}

long event_mask_for(int type) {
    switch (type) {
    case 2: return 1L << 0;   // KeyPress
    case 3: return 1L << 1;   // KeyRelease
    case 4: return 1L << 2;   // ButtonPress
    case 5: return 1L << 3;   // ButtonRelease
    case 6: return 1L << 6;   // MotionNotify (PointerMotionMask)
    case 9: case 10: return 1L << 21;     // FocusChange
    case 12: return 1L << 15;             // Exposure
    case 15: return 1L << 16;             // VisibilityChange
    case 18: case 19: case 22: return 1L << 17;   // StructureNotify
    default: return 0;
    }
}

} // namespace

/* ── the host's side ─────────────────────────────────────────────────────── */

void x11_set_screen_size(int w, int h) {
    std::lock_guard<std::mutex> l(g.lock);
    g.screen_w = w;
    g.screen_h = h;
    if (g.screen) { put32(g.screen, kScrWidth, (uint32_t)w); put32(g.screen, kScrHeight, (uint32_t)h); }
}

bool x11_game_window_size(int* w, int* h) {
    std::lock_guard<std::mutex> l(g.lock);
    uint64_t id = game_window();
    if (!id) return false;
    *w = g.windows[id].w;
    *h = g.windows[id].h;
    return true;
}

void x11_push_motion(int x, int y) {
    std::lock_guard<std::mutex> l(g.lock);
    uint64_t w = game_window();
    if (!w) return;
    g.pointer_x = x; g.pointer_y = y;
    enqueue_locked(input_event(6, w, x, y, g.button_state, 0));
}

void x11_push_button(int x, int y, int button, bool down) {
    std::lock_guard<std::mutex> l(g.lock);
    uint64_t w = game_window();
    if (!w) return;
    g.pointer_x = x; g.pointer_y = y;
    unsigned bit = button >= 1 && button <= 5 ? (1u << (7 + button)) : 0;   // Button1Mask = 1<<8
    // The state field is the state *before* the event, as X reports it.
    enqueue_locked(input_event(down ? 4 : 5, w, x, y, g.button_state, (unsigned)button));
    if (down) g.button_state |= bit; else g.button_state &= ~bit;
}

void x11_push_key(unsigned keycode, bool down, unsigned modifiers) {
    std::lock_guard<std::mutex> l(g.lock);
    uint64_t w = game_window();
    if (!w) return;
    enqueue_locked(input_event(down ? 2 : 3, w, g.pointer_x, g.pointer_y, modifiers | g.button_state, keycode));
}

void x11_push_focus(bool focused) {
    std::lock_guard<std::mutex> l(g.lock);
    uint64_t w = game_window();
    if (!w) return;
    enqueue_locked(header(focused ? 9 : 10, w));
}

void x11_push_close() {
    std::lock_guard<std::mutex> l(g.lock);
    uint64_t w = game_window();
    if (!w || !g.wm_protocols || !g.wm_delete) return;
    XEventBlob e = header(33, w);                     // ClientMessage
    put64(e.b, 40, g.wm_protocols);                   // message_type
    put32(e.b, 48, 32);                               // format
    put64(e.b, 56, g.wm_delete);                      // data.l[0]
    enqueue_locked(e);
}

/* ── Xlib ────────────────────────────────────────────────────────────────── */

HLE(XInitThreads) { RET(1); }
HLE(XSetErrorHandler) { RET(0); }
HLE(XSetLocaleModifiers) { RET(""); }
HLE(XOpenDisplay) {
    std::lock_guard<std::mutex> l(g.lock);
    if (!g.display) build_display();
    rt_log("x11: display open, screen %dx%d", g.screen_w, g.screen_h);
    RET(g.display);
}
HLE(XCloseDisplay) { RET(0); }
HLE(XLockDisplay) {}
HLE(XUnlockDisplay) {}
HLE(XSync) { RET(1); }
HLE(XFlush) { RET(1); }
HLE(XFree) { free(PTR(A0)); RET(1); }
HLE(XGrabServer) { RET(1); }
HLE(XUngrabServer) { RET(1); }
HLE(XResetScreenSaver) { RET(1); }
HLE(XQueryExtension) {
    // No X extension is present (XInput, XRandR, ...).
    if (A2) ST32(A2, 0);
    if (A3) ST32(A3, 0);
    if (A4) ST32(A4, 0);
    RET(0);
}
HLE(XListExtensions) { if (A1) ST32(A1, 0); RET(calloc(1, 8)); }
HLE(XFreeExtensionList) { free(PTR(A0)); RET(1); }
HLE(XGetErrorText) { snprintf((char*)PTR(A2), (size_t)(int)A3, "X error %d", (int)A1); RET(0); }
HLE(XGetErrorDatabaseText) { snprintf((char*)PTR(A4), (size_t)(int)A5, "%s", CSTR(A3)); RET(0); }

HLE(XInternAtom) {
    std::lock_guard<std::mutex> l(g.lock);
    uint64_t a = intern_locked(CSTR(A1), A2 != 0);
    const char* n = CSTR(A1);
    if (!strcmp(n, "WM_PROTOCOLS")) g.wm_protocols = a;
    if (!strcmp(n, "WM_DELETE_WINDOW")) g.wm_delete = a;
    RET(a);
}

HLE(XCreateColormap) { RET(0x30); }
HLE(XFreeColormap) { RET(1); }
HLE(XCreateWindow) {
    // display, parent, x, y, width, height, border_width, depth, class, visual, valuemask, attributes
    std::lock_guard<std::mutex> l(g.lock);
    Window w;
    w.id = g.next_window++;
    w.x = (int)(int32_t)A2;
    w.y = (int)(int32_t)A3;
    w.w = (int)(uint32_t)A4;
    w.h = (int)(uint32_t)A5;
    g.windows[w.id] = w;
    rt_log("x11: window 0x%llx %dx%d", (unsigned long long)w.id, w.w, w.h);
    RET(w.id);
}
HLE(XDestroyWindow) {
    std::lock_guard<std::mutex> l(g.lock);
    g.windows.erase(A1);
    RET(1);
}
HLE(XMapRaised) {
    std::lock_guard<std::mutex> l(g.lock);
    auto it = g.windows.find(A1);
    if (it != g.windows.end()) map_locked(it->second);
    RET(1);
}
HLE(XUnmapWindow) {
    std::lock_guard<std::mutex> l(g.lock);
    auto it = g.windows.find(A1);
    if (it != g.windows.end() && it->second.mapped) {
        it->second.mapped = false;
        XEventBlob e = header(18, A1);   // UnmapNotify: event, window
        put64(e.b, 40, A1);
        enqueue_locked(e);
    }
    RET(1);
}
HLE(XMoveWindow) {
    std::lock_guard<std::mutex> l(g.lock);
    auto it = g.windows.find(A1);
    if (it != g.windows.end()) { it->second.x = (int)(int32_t)A2; it->second.y = (int)(int32_t)A3; configure_locked(it->second); }
    RET(1);
}
HLE(XResizeWindow) {
    std::lock_guard<std::mutex> l(g.lock);
    auto it = g.windows.find(A1);
    if (it != g.windows.end()) { it->second.w = (int)(uint32_t)A2; it->second.h = (int)(uint32_t)A3; configure_locked(it->second); }
    RET(1);
}
HLE(XMoveResizeWindow) {
    std::lock_guard<std::mutex> l(g.lock);
    auto it = g.windows.find(A1);
    if (it != g.windows.end()) {
        it->second.x = (int)(int32_t)A2; it->second.y = (int)(int32_t)A3;
        it->second.w = (int)(uint32_t)A4; it->second.h = (int)(uint32_t)A5;
        configure_locked(it->second);
    }
    RET(1);
}
HLE(XIconifyWindow) { RET(1); }
HLE(XSelectInput) {
    std::lock_guard<std::mutex> l(g.lock);
    auto it = g.windows.find(A1);
    if (it != g.windows.end()) it->second.mask = (long)A2;
    RET(1);
}
HLE(XChangeProperty) { RET(1); }
HLE(XGetWindowProperty) {
    // display, w, property, offset, length, delete, req_type, *actual_type, *actual_format, *nitems, *bytes_after, **prop
    // No window manager, no properties: every property is absent.
    ST64(STK(1), 0);
    ST32(STK(2), 0);
    ST64(STK(3), 0);
    ST64(STK(4), 0);
    ST64(STK(5), 0);
    RET(0);   // Success
}
HLE(XQueryTree) {
    // display, w, *root, *parent, **children, *nchildren
    ST64(A2, kRoot);
    ST64(A3, A1 == kRoot ? 0 : kRoot);
    ST64(A4, 0);
    ST32(A5, 0);
    RET(1);
}
HLE(XTranslateCoordinates) {
    // display, src, dst, src_x, src_y, *dst_x, *dst_y, *child
    ST32(STK(0), (uint32_t)A3);
    ST32(STK(1), (uint32_t)A4);
    ST64(STK(2), 0);
    RET(1);
}
HLE(XQueryPointer) {
    // display, w, *root, *child, *root_x, *root_y, *win_x, *win_y, *mask
    std::lock_guard<std::mutex> l(g.lock);
    ST64(A2, kRoot);
    ST64(A3, 0);
    ST32(A4, (uint32_t)g.pointer_x);
    ST32(A5, (uint32_t)g.pointer_y);
    ST32(STK(0), (uint32_t)g.pointer_x);
    ST32(STK(1), (uint32_t)g.pointer_y);
    ST32(STK(2), g.button_state);
    RET(1);
}
HLE(XWarpPointer) {
    // display, src_w, dest_w, src_x, src_y, src_width, src_height, dest_x, dest_y
    std::lock_guard<std::mutex> l(g.lock);
    g.pointer_x = (int)(int32_t)STK(1);
    g.pointer_y = (int)(int32_t)STK(2);
    RET(1);
}
HLE(XGrabPointer) { RET(0); }   // GrabSuccess
HLE(XUngrabPointer) { RET(1); }
HLE(XDefineCursor) { RET(1); }
HLE(XCreatePixmapCursor) { RET(0x50); }
HLE(XFreeCursor) { RET(1); }
HLE(XCreateBitmapFromData) { RET(0x60); }
HLE(XCreatePixmap) { RET(0x61); }
HLE(XFreePixmap) { RET(1); }
HLE(XCreateGC) { RET(0x70); }
HLE(XFreeGC) { RET(1); }
HLE(XFillRectangle) { RET(1); }
HLE(XGetImage) { RET(0); }
HLE(XLoadQueryFont) { RET(0); }
HLE(XFreeFont) { RET(1); }
HLE(XDrawString16) { RET(0); }
HLE(XTextExtents16) { RET(0); }
HLE(XSetWMProtocols) { RET(1); }
HLE(XSetWMNormalHints) {}
HLE(Xutf8SetWMProperties) {}
HLE(XSetTransientForHint) { RET(1); }
HLE(XSendEvent) { RET(1); }
HLE(XFilterEvent) { RET(0); }
HLE(XGetEventData) { RET(0); }
HLE(XFreeEventData) {}
HLE(XOpenIM) { RET(0); }      // no input method: keys go through XLookupString
HLE(XCloseIM) { RET(0); }
HLE(XCreateIC) { RET(0); }
HLE(XDestroyIC) {}
HLE(XSetICFocus) {}
HLE(XGetICValues) { RET(0); }

HLE(XPending) {
    std::lock_guard<std::mutex> l(g.lock);
    drain_pipe_locked();
    RET(g.queue.size());
}
HLE(XEventsQueued) {
    std::lock_guard<std::mutex> l(g.lock);
    drain_pipe_locked();
    RET(g.queue.size());
}
HLE(XNextEvent) {
    uint64_t out = A1;
    std::unique_lock<std::mutex> l(g.lock);
    g.cv.wait(l, [] { return !g.queue.empty(); });
    memcpy(PTR(out), g.queue.front().b, sizeof(XEventBlob));
    g.queue.pop_front();
    drain_pipe_locked();
    RET(0);
}
HLE(XPeekEvent) {
    uint64_t out = A1;
    std::unique_lock<std::mutex> l(g.lock);
    g.cv.wait(l, [] { return !g.queue.empty(); });
    memcpy(PTR(out), g.queue.front().b, sizeof(XEventBlob));
    RET(0);
}
HLE(XIfEvent) {
    // display, event_return, predicate(display, event, arg), arg: blocks until the
    // program's predicate accepts a queued event, which is removed.
    uint64_t dpy = A0, out = A1, pred = A2, arg = A3;
    for (;;) {
        std::vector<XEventBlob> snapshot;
        {
            std::unique_lock<std::mutex> l(g.lock);
            g.cv.wait(l, [] { return !g.queue.empty(); });
            snapshot.assign(g.queue.begin(), g.queue.end());
        }
        static thread_local XEventBlob probe;
        for (size_t i = 0; i < snapshot.size(); i++) {
            probe = snapshot[i];
            if (rt_guest_call3(c, pred, dpy, (uint64_t)(uintptr_t)&probe, arg) & 0xffffffff) {
                std::lock_guard<std::mutex> l(g.lock);
                for (auto it = g.queue.begin(); it != g.queue.end(); ++it)
                    if (memcmp(it->b, snapshot[i].b, sizeof(XEventBlob)) == 0) { g.queue.erase(it); break; }
                memcpy(PTR(out), snapshot[i].b, sizeof(XEventBlob));
                drain_pipe_locked();
                RET(0);
                return;
            }
        }
        // Nothing matched: wait for the queue to change.
        std::unique_lock<std::mutex> l(g.lock);
        size_t n = snapshot.size();
        g.cv.wait(l, [n] { return g.queue.size() != n; });
    }
}
HLE(XWindowEvent) {
    // display, w, event_mask, event_return
    uint64_t w = A1, out = A3;
    long mask = (long)A2;
    std::unique_lock<std::mutex> l(g.lock);
    for (;;) {
        for (auto it = g.queue.begin(); it != g.queue.end(); ++it) {
            int type;
            memcpy(&type, it->b, 4);
            if (event_window_matches(*it, w) && (event_mask_for(type) & mask)) {
                memcpy(PTR(out), it->b, sizeof(XEventBlob));
                g.queue.erase(it);
                drain_pipe_locked();
                RET(0);
                return;
            }
        }
        g.cv.wait(l);
    }
}

/* Keys: keycodes are evdev codes + 8, as on any Linux X server. */
HLE(XkbKeycodeToKeysym) { RET(x11_keysym_for((unsigned)(uint8_t)A1, (int)A3)); }
HLE(XLookupString) {
    // event, buffer, bytes, *keysym, *status
    uint32_t keycode = LD32(A0 + 84), state = LD32(A0 + 80);
    bool shift = state & 1;
    uint64_t sym = x11_keysym_for(keycode, shift ? 1 : 0);
    if (A3) ST64(A3, sym);
    int n = 0;
    if (A1 && (int)A2 > 0 && sym >= 0x20 && sym < 0x7f) { ST8(A1, (uint8_t)sym); n = 1; }
    else if (A1 && (int)A2 > 0 && (sym == 0xff0d || sym == 0xff09 || sym == 0xff08 || sym == 0xff1b)) {
        ST8(A1, (uint8_t)(sym & 0x7f)); n = 1;
    }
    RET(n);
}
HLE(Xutf8LookupString) {
    // ic, event, buffer, bytes, *keysym, *status
    uint32_t keycode = LD32(A1 + 84), state = LD32(A1 + 80);
    uint64_t sym = x11_keysym_for(keycode, (state & 1) ? 1 : 0);
    if (A4) ST64(A4, sym);
    int n = 0;
    if (A2 && (int)A3 > 0 && sym >= 0x20 && sym < 0x7f) { ST8(A2, (uint8_t)sym); n = 1; }
    if (A5) ST32(A5, n ? 4 : 3);   // XLookupBoth : XLookupKeySym
    RET(n);
}
