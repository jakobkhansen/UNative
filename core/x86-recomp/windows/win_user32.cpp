// win_user32.cpp -- windows and their messages.
//
// The program's windows are bookkeeping: the screen is the host's surface,
// and its top-level window is what the program draws into with Direct3D.
// Messages are queued per thread and delivered to the window procedure by the
// program's own message loop (DispatchMessage); the host's touches and keys
// arrive as mouse and keyboard messages.

#include "win.h"

#include <time.h>
#include <unistd.h>

namespace {

enum : uint32_t {
    WM_CREATE = 0x01, WM_DESTROY = 0x02, WM_MOVE = 0x03, WM_SIZE = 0x05, WM_ACTIVATE = 0x06, WM_SETFOCUS = 0x07,
    WM_KILLFOCUS = 0x08, WM_CLOSE = 0x10, WM_QUIT = 0x12, WM_ERASEBKGND = 0x14, WM_SHOWWINDOW = 0x18, WM_ACTIVATEAPP = 0x1C,
    WM_SETCURSOR = 0x20, WM_NCCREATE = 0x81, WM_NCDESTROY = 0x82, WM_NCHITTEST = 0x84, WM_NCACTIVATE = 0x86,
    WM_KEYDOWN = 0x100, WM_KEYUP = 0x101, WM_CHAR = 0x102, WM_SYSKEYDOWN = 0x104, WM_SYSKEYUP = 0x105, WM_SYSCOMMAND = 0x112,
    WM_MOUSEMOVE = 0x200, WM_LBUTTONDOWN = 0x201, WM_LBUTTONUP = 0x202, WM_RBUTTONDOWN = 0x204, WM_RBUTTONUP = 0x205,
    WM_MBUTTONDOWN = 0x207, WM_MBUTTONUP = 0x208,
};

struct Msg { uint32_t hwnd, message, wparam, lparam, time; int32_t x, y; };

struct Queue {
    std::mutex lock;
    std::condition_variable cv;
    std::vector<Msg> msgs;
    bool quit = false;
    uint32_t quit_code = 0;
};

struct Wnd {
    uint32_t hwnd, proc, style, exstyle, parent, tid, cls;
    int32_t x, y, w, h;
    bool visible = false, unicode = true;
    std::u16string title;
    std::map<int32_t, uint32_t> longs;
};

struct Class { std::u16string name; uint32_t proc, style, extra, instance, cursor, icon, brush; bool unicode; };

std::mutex g_lock;
std::map<uint32_t, Queue*> g_queues;   // by thread id
std::map<uint32_t, Wnd*> g_wnds;
std::vector<Class> g_classes;
uint32_t g_next_hwnd = 0x00010010;
uint32_t g_main_wnd, g_focus, g_capture;
int32_t g_screen_w = 1280, g_screen_h = 720;
int32_t g_cursor_x, g_cursor_y;
int g_show_cursor = 0;
uint8_t g_keys[256];
std::atomic<uint32_t> g_next_handle{0x00020000};

Queue* queue_of(uint32_t tid) {
    std::lock_guard<std::mutex> l(g_lock);
    Queue*& q = g_queues[tid];
    if (!q) q = new Queue();
    return q;
}

Wnd* wnd(uint32_t h) {
    std::lock_guard<std::mutex> l(g_lock);
    auto it = g_wnds.find(h);
    return it == g_wnds.end() ? nullptr : it->second;
}

uint32_t now_ms() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

void post(uint32_t tid, uint32_t hwnd, uint32_t msg, uint32_t w, uint32_t l) {
    Queue* q = queue_of(tid);
    {
        std::lock_guard<std::mutex> g(q->lock);
        q->msgs.push_back({hwnd, msg, w, l, now_ms(), g_cursor_x, g_cursor_y});
    }
    q->cv.notify_all();
}

/* Delivers a message to the window's procedure now, as SendMessage does. */
uint32_t send(Ctx* c, uint32_t hwnd, uint32_t msg, uint32_t w, uint32_t l) {
    Wnd* win = wnd(hwnd);
    if (!win || !win->proc) return 0;
    return win_call4(c, win->proc, hwnd, msg, w, l);
}

Class* find_class(uint32_t name_or_atom, bool wide) {
    if (name_or_atom < 0x10000) {
        uint32_t k = name_or_atom - 0xC000;
        return k < g_classes.size() ? &g_classes[k] : nullptr;
    }
    std::u16string n = wide ? win_read16(name_or_atom) : win_ansi_to16(win_read8(name_or_atom));
    for (auto& cl : g_classes) if (win_lower(win_utf8(cl.name)) == win_lower(win_utf8(n))) return &cl;
    return nullptr;
}

uint32_t register_class(uint32_t wc, bool ex, bool wide) {
    uint32_t p = ex ? wc + 4 : wc;   // WNDCLASSEX starts with cbSize
    Class cl;
    cl.style = LD32(p);
    cl.proc = LD32(p + 4);
    cl.extra = LD32(p + 12);
    cl.instance = LD32(p + 16);
    cl.icon = LD32(p + 20);
    cl.cursor = LD32(p + 24);
    cl.brush = LD32(p + 28);
    uint32_t name = LD32(p + 36);
    cl.name = name < 0x10000 ? win_utf16("#" + std::to_string(name)) : wide ? win_read16(name) : win_ansi_to16(win_read8(name));
    cl.unicode = wide;
    std::lock_guard<std::mutex> l(g_lock);
    g_classes.push_back(cl);
    return 0xC000 + (uint32_t)g_classes.size() - 1;
}

uint32_t create_window(Ctx* c, const uint32_t* a, bool wide) {
    Class* cl;
    {
        std::lock_guard<std::mutex> l(g_lock);
        cl = find_class(a[1], wide);
    }
    if (!cl) { win_set_last_error(c, 1407); return 0; }   // ERROR_CANNOT_FIND_WND_CLASS
    Wnd* w = new Wnd();
    w->proc = cl->proc;
    w->exstyle = a[0];
    w->style = a[3];
    w->parent = a[8];
    w->tid = win_tid(c);
    w->unicode = wide;
    w->title = a[2] ? (wide ? win_read16(a[2]) : win_ansi_to16(win_read8(a[2]))) : u"";
    const int32_t def = (int32_t)0x80000000;
    w->x = (int32_t)a[4] == def ? 0 : (int32_t)a[4];
    w->y = (int32_t)a[5] == def ? 0 : (int32_t)a[5];
    w->w = (int32_t)a[6] == def ? g_screen_w : (int32_t)a[6];
    w->h = (int32_t)a[7] == def ? g_screen_h : (int32_t)a[7];
    {
        std::lock_guard<std::mutex> l(g_lock);
        w->hwnd = g_next_hwnd;
        g_next_hwnd += 4;
        w->cls = (uint32_t)(cl - &g_classes[0]);
        g_wnds[w->hwnd] = w;
        if (!w->parent && !g_main_wnd) g_main_wnd = w->hwnd;
    }
    rt_log("windows: window 0x%x \"%s\" %dx%d at %d,%d", w->hwnd, win_utf8(w->title).c_str(), w->w, w->h, w->x, w->y);
    // CREATESTRUCT, as WM_NCCREATE and WM_CREATE carry it.
    uint32_t cs = win_alloc(48);
    ST32(cs + 0, a[11]); ST32(cs + 4, a[10]); ST32(cs + 8, a[9]); ST32(cs + 12, a[8]);
    ST32(cs + 16, (uint32_t)w->h); ST32(cs + 20, (uint32_t)w->w); ST32(cs + 24, (uint32_t)w->y); ST32(cs + 28, (uint32_t)w->x);
    ST32(cs + 32, w->style); ST32(cs + 36, a[2]); ST32(cs + 40, a[1]); ST32(cs + 44, w->exstyle);
    if (!send(c, w->hwnd, WM_NCCREATE, 0, cs)) { rt_log("windows: window 0x%x refused WM_NCCREATE", w->hwnd); }
    if ((int32_t)send(c, w->hwnd, WM_CREATE, 0, cs) == -1) {
        std::lock_guard<std::mutex> l(g_lock);
        g_wnds.erase(w->hwnd);
        return 0;
    }
    win_free(cs);
    send(c, w->hwnd, WM_SIZE, 0, ((uint32_t)w->h << 16) | (uint32_t)(w->w & 0xFFFF));
    if (w->style & 0x10000000u) {   // WS_VISIBLE
        w->visible = true;
        send(c, w->hwnd, WM_SHOWWINDOW, 1, 0);
    }
    return w->hwnd;
}

/* A Linux evdev key code to a Windows virtual key. */
uint32_t vk_for(unsigned evdev) {
    static const uint8_t letters[] = {16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 30, 31, 32, 33, 34, 35, 36, 37, 38, 44, 45, 46, 47, 48, 49, 50};
    static const char order[] = "QWERTYUIOPASDFGHJKLZXCVBNM";
    for (int i = 0; i < 26; i++) if (letters[i] == evdev) return (uint32_t)order[i];
    if (evdev >= 2 && evdev <= 10) return '1' + (evdev - 2);
    if (evdev == 11) return '0';
    switch (evdev) {
    case 1: return 0x1B;   // Escape
    case 14: return 0x08;  // Backspace
    case 15: return 0x09;  // Tab
    case 28: return 0x0D;  // Enter
    case 29: return 0x11;  // Ctrl
    case 42: case 54: return 0x10;   // Shift
    case 56: return 0x12;  // Alt
    case 57: return 0x20;  // Space
    case 103: return 0x26; case 108: return 0x28; case 105: return 0x25; case 106: return 0x27;   // arrows
    case 59: case 60: case 61: case 62: case 63: case 64: case 65: case 66: case 67: case 68: return 0x70 + (evdev - 59);   // F1-F10
    case 87: return 0x7A; case 88: return 0x7B;
    default: return 0;
    }
}

} // namespace

/* ── what the host gives: the screen and its input ───────────────────────── */

void rt_screen_size(int w, int h) { g_screen_w = w; g_screen_h = h; }
void win_screen_size(int* w, int* h) { *w = g_screen_w; *h = g_screen_h; }

bool rt_window_size(int* w, int* h) {
    Wnd* m = wnd(g_main_wnd);
    if (!m) return false;
    *w = m->w;
    *h = m->h;
    return true;
}

static void input_to_main(uint32_t msg, uint32_t w, uint32_t l) {
    Wnd* m = wnd(g_main_wnd);
    if (m) post(m->tid, m->hwnd, msg, w, l);
}

void rt_input_motion(int x, int y) {
    g_cursor_x = x;
    g_cursor_y = y;
    input_to_main(WM_MOUSEMOVE, 0, ((uint32_t)(y & 0xFFFF) << 16) | (uint32_t)(x & 0xFFFF));
}
void rt_input_button(int x, int y, int button, bool down) {
    g_cursor_x = x;
    g_cursor_y = y;
    uint32_t msg = button == 1 ? (down ? WM_LBUTTONDOWN : WM_LBUTTONUP) : button == 3 ? (down ? WM_RBUTTONDOWN : WM_RBUTTONUP)
                                                                                     : (down ? WM_MBUTTONDOWN : WM_MBUTTONUP);
    uint8_t vk = button == 1 ? 1 : button == 3 ? 2 : 4;
    g_keys[vk] = down ? 0x80 : 0;
    input_to_main(msg, down ? (button == 1 ? 1 : button == 3 ? 2 : 0x10) : 0, ((uint32_t)(y & 0xFFFF) << 16) | (uint32_t)(x & 0xFFFF));
}
void rt_input_key(unsigned evdev, bool down) {
    uint32_t vk = vk_for(evdev);
    if (!vk) return;
    g_keys[vk] = down ? 0x80 : 0;
    uint32_t l = 1 | (evdev << 16) | (down ? 0 : 0xC0000000u);
    input_to_main(down ? WM_KEYDOWN : WM_KEYUP, vk, l);
}
void rt_input_focus(bool focused) {
    input_to_main(WM_ACTIVATEAPP, focused, 0);
    input_to_main(focused ? WM_SETFOCUS : WM_KILLFOCUS, 0, 0);
}
void rt_input_close() { input_to_main(WM_CLOSE, 0, 0); }

/* ── classes and windows ─────────────────────────────────────────────────── */

WINAPI_(user32, RegisterClassW, 1) { return register_class(a[0], false, true); }
WINAPI_(user32, RegisterClassA, 1) { return register_class(a[0], false, false); }
WINAPI_(user32, RegisterClassExW, 1) { return register_class(a[0], true, true); }
WINAPI_(user32, RegisterClassExA, 1) { return register_class(a[0], true, false); }
WINAPI_(user32, UnregisterClassW, 2) { return 1; }
WINAPI_(user32, UnregisterClassA, 2) { return 1; }
WINAPI_(user32, CreateWindowExW, 12) { return create_window(c, a, true); }
WINAPI_(user32, CreateWindowExA, 12) { return create_window(c, a, false); }

WINAPI_(user32, DestroyWindow, 1) {
    if (!wnd(a[0])) return 0;
    send(c, a[0], WM_DESTROY, 0, 0);
    send(c, a[0], WM_NCDESTROY, 0, 0);
    std::lock_guard<std::mutex> l(g_lock);
    g_wnds.erase(a[0]);
    if (g_main_wnd == a[0]) g_main_wnd = 0;
    return 1;
}

WINAPI_(user32, ShowWindow, 2) {
    Wnd* w = wnd(a[0]);
    if (!w) return 0;
    bool was = w->visible;
    w->visible = a[1] != 0;
    if (w->visible && !was) {
        send(c, a[0], WM_SHOWWINDOW, 1, 0);
        send(c, a[0], WM_ACTIVATEAPP, 1, 0);
        send(c, a[0], WM_NCACTIVATE, 1, 0);
        send(c, a[0], WM_ACTIVATE, 1, 0);   // WA_ACTIVE
        g_focus = a[0];
        send(c, a[0], WM_SETFOCUS, 0, 0);
        send(c, a[0], WM_SIZE, 0, ((uint32_t)w->h << 16) | (uint32_t)(w->w & 0xFFFF));
    }
    return was;
}
WINAPI_(user32, UpdateWindow, 1) { return 1; }
WINAPI_(user32, IsWindowVisible, 1) { Wnd* w = wnd(a[0]); return w && w->visible; }
WINAPI_(user32, IsIconic, 1) { return 0; }
WINAPI_(user32, IsWindow, 1) { return wnd(a[0]) != nullptr; }
WINAPI_(user32, GetWindow, 2) { return 0; }
WINAPI_(user32, GetTopWindow, 1) { return g_main_wnd; }
WINAPI_(user32, GetForegroundWindow, 0) { return g_main_wnd; }
WINAPI_(user32, GetActiveWindow, 0) { return g_main_wnd; }
WINAPI_(user32, SetActiveWindow, 1) { uint32_t old = g_main_wnd; return old; }
WINAPI_(user32, SetForegroundWindow, 1) { return 1; }
WINAPI_(user32, GetFocus, 0) { return g_focus; }
WINAPI_(user32, SetFocus, 1) { uint32_t old = g_focus; g_focus = a[0]; return old; }
WINAPI_(user32, GetWindowThreadProcessId, 2) {
    Wnd* w = wnd(a[0]);
    if (a[1]) ST32(a[1], (uint32_t)getpid());
    return w ? w->tid : 0;
}
WINAPI_(user32, SetWindowTextW, 2) { if (Wnd* w = wnd(a[0])) w->title = win_read16(a[1]); return 1; }
WINAPI_(user32, SetWindowTextA, 2) { if (Wnd* w = wnd(a[0])) w->title = win_ansi_to16(win_read8(a[1])); return 1; }

static void put_rect(uint32_t p, int32_t l, int32_t t, int32_t r, int32_t b) {
    ST32(p, (uint32_t)l); ST32(p + 4, (uint32_t)t); ST32(p + 8, (uint32_t)r); ST32(p + 12, (uint32_t)b);
}
WINAPI_(user32, GetClientRect, 2) {
    Wnd* w = wnd(a[0]);
    if (!w) return 0;
    put_rect(a[1], 0, 0, w->w, w->h);
    return 1;
}
WINAPI_(user32, GetWindowRect, 2) {
    Wnd* w = wnd(a[0]);
    if (!w) { put_rect(a[1], 0, 0, g_screen_w, g_screen_h); return a[0] == 0; }
    put_rect(a[1], w->x, w->y, w->x + w->w, w->y + w->h);
    return 1;
}
WINAPI_(user32, AdjustWindowRect, 3) { return 1; }     // no frame: the client area is the window
WINAPI_(user32, AdjustWindowRectEx, 4) { return 1; }
WINAPI_(user32, SetWindowPos, 7) {
    Wnd* w = wnd(a[0]);
    if (!w) return 0;
    uint32_t flags = a[6];
    bool resized = false;
    if (!(flags & 2)) { w->x = (int32_t)a[2]; w->y = (int32_t)a[3]; }   // SWP_NOMOVE
    if (!(flags & 1) && ((int32_t)a[4] != w->w || (int32_t)a[5] != w->h)) { w->w = (int32_t)a[4]; w->h = (int32_t)a[5]; resized = true; }
    if (flags & 0x40) w->visible = true;    // SWP_SHOWWINDOW
    if (flags & 0x80) w->visible = false;   // SWP_HIDEWINDOW
    if (resized) send(c, a[0], WM_SIZE, 0, ((uint32_t)w->h << 16) | (uint32_t)(w->w & 0xFFFF));
    return 1;
}
WINAPI_(user32, MoveWindow, 6) {
    Wnd* w = wnd(a[0]);
    if (!w) return 0;
    w->x = (int32_t)a[1]; w->y = (int32_t)a[2]; w->w = (int32_t)a[3]; w->h = (int32_t)a[4];
    send(c, a[0], WM_SIZE, 0, ((uint32_t)w->h << 16) | (uint32_t)(w->w & 0xFFFF));
    return 1;
}
WINAPI_(user32, GetWindowPlacement, 2) {
    Wnd* w = wnd(a[0]);
    if (!w) return 0;
    uint32_t p = a[1];
    ST32(p, 44); ST32(p + 4, 0); ST32(p + 8, 1);   // SW_SHOWNORMAL
    put_rect(p + 12, 0, 0, 0, 0);
    put_rect(p + 28, w->x, w->y, w->x + w->w, w->y + w->h);
    return 1;
}
WINAPI_(user32, SetWindowPlacement, 2) { return 1; }
static uint32_t window_long(uint32_t h, int32_t index) {
    Wnd* w = wnd(h);
    if (!w) return 0;
    switch (index) {
    case -4: return w->proc;       // GWL_WNDPROC
    case -16: return w->style;     // GWL_STYLE
    case -20: return w->exstyle;   // GWL_EXSTYLE
    case -8: return w->parent;     // GWL_HWNDPARENT
    default: return w->longs[index];
    }
}
static uint32_t set_window_long(Ctx* c, uint32_t h, int32_t index, uint32_t v) {
    Wnd* w = wnd(h);
    if (!w) return 0;
    uint32_t old = window_long(h, index);
    switch (index) {
    case -4: w->proc = v; break;
    case -16: w->style = v; break;
    case -20: w->exstyle = v; break;
    case -8: w->parent = v; break;
    default: w->longs[index] = v;
    }
    win_set_last_error(c, ERROR_SUCCESS);
    return old;
}
WINAPI_(user32, GetWindowLongW, 2) { return window_long(a[0], (int32_t)a[1]); }
WINAPI_(user32, GetWindowLongA, 2) { return window_long(a[0], (int32_t)a[1]); }
WINAPI_(user32, SetWindowLongW, 3) { return set_window_long(c, a[0], (int32_t)a[1], a[2]); }
WINAPI_(user32, SetWindowLongA, 3) { return set_window_long(c, a[0], (int32_t)a[1], a[2]); }
WINAPI_(user32, GetClassLongA, 2) {
    Wnd* w = wnd(a[0]);
    if (!w) return 0;
    std::lock_guard<std::mutex> l(g_lock);
    const Class& cl = g_classes[w->cls];
    switch ((int32_t)a[1]) {
    case -24: return cl.proc;      // GCL_WNDPROC
    case -12: return cl.cursor;    // GCL_HCURSOR
    case -14: return cl.icon;      // GCL_HICON
    case -26: return cl.style;     // GCL_STYLE
    case -10: return cl.brush;     // GCL_HBRBACKGROUND
    default: return 0;
    }
}
WINAPI_(user32, CallWindowProcW, 5) { return win_call4(c, a[0], a[1], a[2], a[3], a[4]); }
WINAPI_(user32, CallWindowProcA, 5) { return win_call4(c, a[0], a[1], a[2], a[3], a[4]); }

static int32_t wx(uint32_t h) { Wnd* w = wnd(h); return w ? w->x : 0; }
static int32_t wy(uint32_t h) { Wnd* w = wnd(h); return w ? w->y : 0; }
WINAPI_(user32, ClientToScreen, 2) {
    ST32(a[1], LD32(a[1]) + (uint32_t)wx(a[0]));
    ST32(a[1] + 4, LD32(a[1] + 4) + (uint32_t)wy(a[0]));
    return 1;
}
WINAPI_(user32, ScreenToClient, 2) {
    ST32(a[1], LD32(a[1]) - (uint32_t)wx(a[0]));
    ST32(a[1] + 4, LD32(a[1] + 4) - (uint32_t)wy(a[0]));
    return 1;
}
WINAPI_(user32, MapWindowPoints, 4) {
    int32_t dx = wx(a[0]) - wx(a[1]), dy = wy(a[0]) - wy(a[1]);
    for (uint32_t i = 0; i < a[3]; i++) {
        ST32(a[2] + 8 * i, LD32(a[2] + 8 * i) + (uint32_t)dx);
        ST32(a[2] + 8 * i + 4, LD32(a[2] + 8 * i + 4) + (uint32_t)dy);
    }
    return ((uint32_t)(dy & 0xFFFF) << 16) | (uint32_t)(dx & 0xFFFF);
}

/* ── messages ────────────────────────────────────────────────────────────── */

static bool take(Queue* q, uint32_t hwnd, uint32_t lo, uint32_t hi, bool remove, Msg* out) {
    for (size_t i = 0; i < q->msgs.size(); i++) {
        const Msg& m = q->msgs[i];
        if (hwnd && hwnd != 0xFFFFFFFFu && m.hwnd != hwnd) continue;
        if ((lo || hi) && (m.message < lo || m.message > hi)) continue;
        *out = m;
        if (remove) q->msgs.erase(q->msgs.begin() + i);
        return true;
    }
    if (q->quit && (!lo && !hi || (WM_QUIT >= lo && WM_QUIT <= hi))) {
        *out = {0, WM_QUIT, q->quit_code, 0, now_ms(), g_cursor_x, g_cursor_y};
        if (remove) q->quit = false;
        return true;
    }
    return false;
}
static void put_msg(uint32_t p, const Msg& m) {
    ST32(p, m.hwnd); ST32(p + 4, m.message); ST32(p + 8, m.wparam); ST32(p + 12, m.lparam);
    ST32(p + 16, m.time); ST32(p + 20, (uint32_t)m.x); ST32(p + 24, (uint32_t)m.y);
}
static uint32_t peek(Ctx* c, const uint32_t* a) {
    Queue* q = queue_of(win_tid(c));
    Msg m;
    bool got;
    {
        std::lock_guard<std::mutex> l(q->lock);
        got = take(q, a[1], a[2], a[3], (a[4] & 1) != 0, &m);   // PM_REMOVE
    }
    if (got) put_msg(a[0], m);
    return got;
}
static uint32_t get(Ctx* c, const uint32_t* a) {
    Queue* q = queue_of(win_tid(c));
    Msg m;
    {
        std::unique_lock<std::mutex> l(q->lock);
        q->cv.wait(l, [&] { return take(q, a[1], a[2], a[3], true, &m); });
    }
    put_msg(a[0], m);
    return m.message != WM_QUIT;
}
WINAPI_(user32, PeekMessageW, 5) { return peek(c, a); }
WINAPI_(user32, PeekMessageA, 5) { return peek(c, a); }
WINAPI_(user32, GetMessageW, 4) { return get(c, a); }
WINAPI_(user32, GetMessageA, 4) { return get(c, a); }
WINAPI_(user32, TranslateMessage, 1) {
    uint32_t msg = LD32(a[0] + 4), vk = LD32(a[0] + 8);
    if (msg != WM_KEYDOWN) return 0;
    uint32_t ch = vk >= 'A' && vk <= 'Z' ? vk + 32 : (vk >= '0' && vk <= '9') || vk == ' ' || vk == 0x0D || vk == 0x08 || vk == 0x1B || vk == 0x09 ? vk : 0;
    if (!ch) return 0;
    if (g_keys[0x10] & 0x80) ch = ch >= 'a' && ch <= 'z' ? ch - 32 : ch;
    post(win_tid(c), LD32(a[0]), WM_CHAR, ch, LD32(a[0] + 12));
    return 1;
}
WINAPI_(user32, DispatchMessageW, 1) {
    uint32_t hwnd = LD32(a[0]);
    return hwnd ? send(c, hwnd, LD32(a[0] + 4), LD32(a[0] + 8), LD32(a[0] + 12)) : 0;
}
WINAPI_(user32, DispatchMessageA, 1) { return w_user32_DispatchMessageW(c, a); }
WINAPI_(user32, PostMessageW, 4) {
    Wnd* w = wnd(a[0]);
    post(w ? w->tid : win_tid(c), a[0], a[1], a[2], a[3]);
    return 1;
}
WINAPI_(user32, PostMessageA, 4) { return w_user32_PostMessageW(c, a); }
WINAPI_(user32, SendMessageW, 4) { return send(c, a[0], a[1], a[2], a[3]); }
WINAPI_(user32, SendMessageA, 4) { return send(c, a[0], a[1], a[2], a[3]); }
WINAPI_(user32, PostThreadMessageW, 4) { post(a[0], 0, a[1], a[2], a[3]); return 1; }
WINAPI_(user32, PostQuitMessage, 1) {
    Queue* q = queue_of(win_tid(c));
    {
        std::lock_guard<std::mutex> l(q->lock);
        q->quit = true;
        q->quit_code = a[0];
    }
    q->cv.notify_all();
    return 0;
}

static uint32_t def_proc(Ctx* c, const uint32_t* a) {
    switch (a[1]) {
    case WM_NCCREATE: return 1;
    case WM_CLOSE: return w_user32_DestroyWindow(c, a);
    case WM_ERASEBKGND: return 1;
    case WM_NCHITTEST: return 1;   // HTCLIENT
    case WM_NCACTIVATE: return 1;
    case WM_SYSKEYDOWN:
        if (a[2] == 0x73 && (a[3] & 0x20000000u)) { uint32_t cl[4] = {a[0], WM_CLOSE, 0, 0}; return send(c, a[0], cl[1], 0, 0); }   // Alt+F4
        return 0;
    default: return 0;
    }
}
WINAPI_(user32, DefWindowProcW, 4) { return def_proc(c, a); }
WINAPI_(user32, DefWindowProcA, 4) { return def_proc(c, a); }

/* ── the screen, the cursor and the keyboard ─────────────────────────────── */

WINAPI_(user32, GetSystemMetrics, 1) {
    switch (a[0]) {
    case 0: case 16: case 78: return (uint32_t)g_screen_w;   // SM_CXSCREEN, SM_CXFULLSCREEN, SM_CXVIRTUALSCREEN
    case 1: case 17: case 79: return (uint32_t)g_screen_h;
    case 80: return 1;                                         // SM_CMONITORS
    case 43: return 3;                                         // SM_CMOUSEBUTTONS
    case 19: return 1;                                         // SM_MOUSEPRESENT
    case 13: case 14: return 32;                               // cursor size
    default: return 0;
    }
}
WINAPI_(user32, MonitorFromWindow, 2) { return 0x00010001; }
WINAPI_(user32, MonitorFromPoint, 3) { return 0x00010001; }
WINAPI_(user32, GetMonitorInfoW, 2) {
    uint32_t p = a[1];
    put_rect(p + 4, 0, 0, g_screen_w, g_screen_h);
    put_rect(p + 20, 0, 0, g_screen_w, g_screen_h);
    ST32(p + 36, 1);   // MONITORINFOF_PRIMARY
    if (LD32(p) >= 104) win_write16(p + 40, 32, u"\\\\.\\DISPLAY1");
    return 1;
}
WINAPI_(user32, SystemParametersInfoW, 4) {
    switch (a[0]) {
    case 0x30: put_rect(a[2], 0, 0, g_screen_w, g_screen_h); return 1;   // SPI_GETWORKAREA
    case 0x34: case 0x32: case 0x3A:                                     // SPI_GETFILTERKEYS, STICKYKEYS, TOGGLEKEYS
        if (a[2]) { uint32_t n = LD32(a[2]); memset(G2H(a[2] + 4), 0, n > 4 ? n - 4 : 0); }
        return 1;
    default:
        if (a[2] && a[0] < 0x1000 && (a[0] & 1) == 0) ST32(a[2], 0);   // a GET: nothing set
        return 1;
    }
}
WINAPI_(user32, ChangeDisplaySettingsA, 2) { return 0; }   // DISP_CHANGE_SUCCESSFUL
WINAPI_(user32, ChangeDisplaySettingsW, 2) { return 0; }

WINAPI_(user32, GetCursorPos, 1) { ST32(a[0], (uint32_t)g_cursor_x); ST32(a[0] + 4, (uint32_t)g_cursor_y); return 1; }
WINAPI_(user32, SetCursorPos, 2) { g_cursor_x = (int32_t)a[0]; g_cursor_y = (int32_t)a[1]; return 1; }
WINAPI_(user32, GetCursorInfo, 1) {
    ST32(a[0] + 4, g_show_cursor >= 0 ? 1 : 0);
    ST32(a[0] + 8, 0x00030001);
    ST32(a[0] + 12, (uint32_t)g_cursor_x);
    ST32(a[0] + 16, (uint32_t)g_cursor_y);
    return 1;
}
WINAPI_(user32, SetCursor, 1) { return 0x00030001; }
WINAPI_(user32, ShowCursor, 1) { g_show_cursor += a[0] ? 1 : -1; return (uint32_t)g_show_cursor; }
WINAPI_(user32, ClipCursor, 1) { return 1; }
WINAPI_(user32, GetClipCursor, 1) { put_rect(a[0], 0, 0, g_screen_w, g_screen_h); return 1; }
WINAPI_(user32, SetCapture, 1) { uint32_t old = g_capture; g_capture = a[0]; return old; }
WINAPI_(user32, ReleaseCapture, 0) { g_capture = 0; return 1; }
WINAPI_(user32, GetCapture, 0) { return g_capture; }
WINAPI_(user32, LoadCursorW, 2) { return g_next_handle.fetch_add(4); }
WINAPI_(user32, LoadCursorA, 2) { return g_next_handle.fetch_add(4); }
WINAPI_(user32, LoadIconW, 2) { return g_next_handle.fetch_add(4); }
WINAPI_(user32, LoadIconA, 2) { return g_next_handle.fetch_add(4); }
WINAPI_(user32, LoadImageW, 6) { return g_next_handle.fetch_add(4); }
WINAPI_(user32, LoadImageA, 6) { return g_next_handle.fetch_add(4); }
WINAPI_(user32, DestroyIcon, 1) { return 1; }

WINAPI_(user32, GetKeyState, 1) { return (uint32_t)(int16_t)(g_keys[a[0] & 0xFF] & 0x80 ? 0x8000 : 0); }
WINAPI_(user32, GetAsyncKeyState, 1) { return (uint32_t)(int16_t)(g_keys[a[0] & 0xFF] & 0x80 ? 0x8000 : 0); }
WINAPI_(user32, GetKeyboardState, 1) { memcpy(G2H(a[0]), g_keys, 256); return 1; }
WINAPI_(user32, GetKeyboardLayout, 1) { return 0x04090409; }
WINAPI_(user32, LoadKeyboardLayoutW, 2) { return 0x04090409; }
WINAPI_(user32, UnloadKeyboardLayout, 1) { return 1; }
static uint32_t map_vk(uint32_t code, uint32_t type) {
    // US layout: virtual key <-> scan code for the letters, digits and common keys.
    static const struct { uint8_t vk, sc; } map[] = {
        {0x1B, 1}, {'1', 2}, {'2', 3}, {'3', 4}, {'4', 5}, {'5', 6}, {'6', 7}, {'7', 8}, {'8', 9}, {'9', 10}, {'0', 11},
        {0x08, 14}, {0x09, 15}, {'Q', 16}, {'W', 17}, {'E', 18}, {'R', 19}, {'T', 20}, {'Y', 21}, {'U', 22}, {'I', 23}, {'O', 24},
        {'P', 25}, {0x0D, 28}, {0x11, 29}, {'A', 30}, {'S', 31}, {'D', 32}, {'F', 33}, {'G', 34}, {'H', 35}, {'J', 36}, {'K', 37},
        {'L', 38}, {0x10, 42}, {'Z', 44}, {'X', 45}, {'C', 46}, {'V', 47}, {'B', 48}, {'N', 49}, {'M', 50}, {0x12, 56}, {0x20, 57},
        {0x70, 59}, {0x71, 60}, {0x72, 61}, {0x73, 62}, {0x74, 63}, {0x75, 64}, {0x76, 65}, {0x77, 66}, {0x78, 67}, {0x79, 68},
    };
    for (auto& m : map) {
        if ((type == 0 || type == 4) && m.vk == code) return m.sc;
        if ((type == 1 || type == 3) && m.sc == code) return m.vk;
        if (type == 2 && m.vk == code) return (code >= 'A' && code <= 'Z') ? code : (code >= '0' && code <= '9') || code == ' ' ? code : 0;
    }
    return 0;
}
WINAPI_(user32, MapVirtualKeyW, 2) { return map_vk(a[0], a[1]); }
WINAPI_(user32, MapVirtualKeyA, 2) { return map_vk(a[0], a[1]); }
WINAPI_(user32, MapVirtualKeyExW, 3) { return map_vk(a[0], a[1]); }
WINAPI_(user32, SendInput, 3) { return a[0]; }

WINAPI_(user32, SetWindowsHookExW, 4) { return g_next_handle.fetch_add(4); }   // never called: no other program's input
WINAPI_(user32, SetWindowsHookExA, 4) { return g_next_handle.fetch_add(4); }
WINAPI_(user32, UnhookWindowsHookEx, 1) { return 1; }
WINAPI_(user32, CallNextHookEx, 4) { return 0; }
WINAPI_(user32, RegisterHotKey, 4) { return 1; }
WINAPI_(user32, UnregisterHotKey, 2) { return 1; }
WINAPI_(user32, RegisterDeviceNotificationW, 3) { return g_next_handle.fetch_add(4); }
WINAPI_(user32, UnregisterDeviceNotification, 1) { return 1; }

/* ── painting, dialogs and the clipboard ─────────────────────────────────── */

WINAPI_(user32, GetDC, 1) { return 0x00050001; }
WINAPI_(user32, ReleaseDC, 2) { return 1; }
WINAPI_(user32, BeginPaint, 2) {
    memset(G2H(a[1]), 0, 64);
    ST32(a[1], 0x00050001);
    Wnd* w = wnd(a[0]);
    if (w) put_rect(a[1] + 8, 0, 0, w->w, w->h);
    return 0x00050001;
}
WINAPI_(user32, EndPaint, 2) { return 1; }
WINAPI_(user32, InvalidateRect, 3) { return 1; }
WINAPI_(user32, ValidateRect, 2) { return 1; }
WINAPI_(user32, DrawStateW, 10) { return 1; }

static uint32_t message_box(Ctx* c, uint32_t text, uint32_t caption, uint32_t type, bool wide) {
    std::string t = wide ? win_utf8(win_read16(text)) : win_ansi_to_utf8(win_read8(text));
    std::string cap = caption ? (wide ? win_utf8(win_read16(caption)) : win_ansi_to_utf8(win_read8(caption))) : "";
    rt_log("windows: message box \"%s\": %s", cap.c_str(), t.c_str());
    rt_log_backtrace(c);   // a program's message box is mostly a report of what went wrong
    // The first button, as pressing Enter would choose.
    switch (type & 0xF) {
    case 2: return 3;   // MB_ABORTRETRYIGNORE: IDABORT
    case 3: case 4: return 6;   // MB_YESNOCANCEL, MB_YESNO: IDYES
    case 5: return 4;   // MB_RETRYCANCEL: IDRETRY
    default: return 1;  // IDOK
    }
}
WINAPI_(user32, MessageBoxW, 4) { return message_box(c, a[1], a[2], a[3], true); }
WINAPI_(user32, MessageBoxA, 4) { return message_box(c, a[1], a[2], a[3], false); }
WINAPI_(user32, DialogBoxParamW, 5) { rt_log("windows: a dialog box was asked for (none shown)"); return 0xFFFFFFFFu; }
WINAPI_(user32, EndDialog, 2) { return 1; }
WINAPI_(user32, GetDlgItem, 2) { return 0; }
WINAPI_(user32, SetDlgItemTextW, 3) { return 1; }

WINAPI_(user32, OpenClipboard, 1) { return 1; }
WINAPI_(user32, CloseClipboard, 0) { return 1; }
WINAPI_(user32, EmptyClipboard, 0) { return 1; }
WINAPI_(user32, SetClipboardData, 2) { return a[1]; }
WINAPI_(user32, GetClipboardData, 1) { return 0; }
