// win_d3d9.cpp -- Direct3D 9, drawn with Vulkan by DXVK.
//
// DXVK (libdxvk_d3d9.so: Direct3D 9 on Vulkan, a host library built with
// its window system on the host's ANativeWindow) does the work. The
// program's Direct3D objects are COM objects in its own memory (win.h)
// whose methods forward to DXVK's, converting what crosses from a 32-bit x86
// program to the host:
//   * a pointer to plain data becomes a host pointer to the same memory;
//   * an object is unwrapped going in, and wrapped coming out -- each host
//     object has one guest object, so the program sees the same pointer for
//     the same object, as Direct3D promises;
//   * a structure holding a pointer or a window (D3DPRESENT_PARAMETERS, the
//     creation parameters, a lock's result) is rewritten field by field;
//   * memory the program writes through a lock must be in its own 4 GB, so a
//     lock hands it a staging copy, written back to DXVK's on unlock.
// Each method's arguments are described by letters (fwd<slot, kind, ...>):
// u a value, p a pointer, o an object, f a float, n a null handle, O where
// an object comes out.

#include "win.h"
#include "../src/rt_host.h"

#include <dlfcn.h>
#include <stdlib.h>
#include <unistd.h>

#include <algorithm>
#include <deque>
#include <map>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

enum : uint32_t {
    D3D_OK = 0, D3DERR_NOTAVAILABLE = 0x8876086Au, D3DERR_INVALIDCALL = 0x8876086Cu,
    E_NOINTERFACE = 0x80004002u, E_POINTER = 0x80004003u,
    D3DUSAGE_DYNAMIC = 0x200, D3DLOCK_DISCARD = 0x2000, D3DLOCK_READONLY = 0x10,
};

/* ── DXVK ─────────────────────────────────────────────────────────────── */

typedef void* (*PfnCreate9)(uint32_t);

PfnCreate9 dxvk() {
    static PfnCreate9 create = []() -> PfnCreate9 {
        // Its display is the screen the program sees; its pipeline cache
        // lives with the program's own local data.
        int w, h;
        win_screen_size(&w, &h);
        char display[32];
        snprintf(display, sizeof display, "%dx%d@60", w, h);
        setenv("DXVK_WSI_DRIVER", "Android", 0);
        setenv("DXVK_ANDROID_DISPLAY", display, 1);
        setenv("DXVK_LOG_PATH", "none", 0);
        setenv("DXVK_LOG_LEVEL", "warn", 0);
        std::string cache = win_host_path(win_profile16() + u"\\AppData\\Local");
        setenv("DXVK_STATE_CACHE_PATH", cache.c_str(), 0);
        // Beside the runner (adb), else among the app's libraries.
        std::string path = "libdxvk_d3d9.so";
        if (const char* p = getenv("RECOMP_D3D9_LIBRARY")) {
            path = p;
        } else {
            char exe[4096];
            ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
            if (n > 0) {
                exe[n] = 0;
                std::string beside = std::string(exe, strrchr(exe, '/') - exe) + "/libdxvk_d3d9.so";
                if (access(beside.c_str(), R_OK) == 0) path = beside;
            }
        }
        void* lib = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!lib) {
            rt_log("windows: Direct3D 9: no DXVK (%s)", dlerror());
            return nullptr;
        }
        rt_log("windows: Direct3D 9 is DXVK (%s), display %s", path.c_str(), display);
        return (PfnCreate9)dlsym(lib, "Direct3DCreate9");
    }();
    return create;
}

/* Calls method [slot] of a host COM object (the host's C++ ABI: `this` first). */
template <typename R = uint32_t, typename... A>
R hcall(void* obj, int slot, A... args) {
    return ((R(*)(void*, A...))((*(void***)obj)[slot]))(obj, args...);
}

void* hp(uint32_t p) { return p ? G2H(p) : nullptr; }
float as_float(uint32_t bits) { float f; memcpy(&f, &bits, 4); return f; }

/* ── objects ──────────────────────────────────────────────────────────── */

enum Kind : int {
    kD3D9, kDevice, kSwapChain, kTexture, kCubeTexture, kVolumeTexture, kSurface, kVolume,
    kVertexBuffer, kIndexBuffer, kVertexDecl, kVertexShader, kPixelShader, kStateBlock, kQuery,
    kKinds,
    kByType = kKinds,   // a resource, whose kind its GetType says
};

uint32_t vtable(Kind k);

std::mutex g_lock;                                 // guards everything below it
std::unordered_map<void*, uint32_t> g_guest;       // host object -> its guest object

/* A guest object: [0] its vtable, [4] its kind, [8] the host object. */
void* hobj(uint32_t g) { return g ? (void*)(uintptr_t)LD64(g + 8) : nullptr; }

Kind resource_kind(void* h) {
    switch (hcall(h, 10)) {   // IDirect3DResource9::GetType
    case 1: return kSurface;
    case 2: return kVolume;
    case 4: return kVolumeTexture;
    case 5: return kCubeTexture;
    case 6: return kVertexBuffer;
    case 7: return kIndexBuffer;
    default: return kTexture;
    }
}

uint32_t wrap(void* h, Kind k) {
    if (!h) return 0;
    if (k == kByType) k = resource_kind(h);
    uint32_t vt = vtable(k);
    std::lock_guard<std::mutex> l(g_lock);
    auto it = g_guest.find(h);
    if (it != g_guest.end() && LD32(it->second + 4) == (uint32_t)k) return it->second;
    // A new object, or one at an address an object of another kind had.
    uint32_t g = win_alloc(16);
    ST32(g, vt);
    ST32(g + 4, (uint32_t)k);
    ST64(g + 8, (uint64_t)(uintptr_t)h);
    g_guest[h] = g;
    return g;
}

/* ── interface ids ────────────────────────────────────────────────────── */

struct IidKind { const char* iid; Kind kind; };
const IidKind kIids[] = {
    {"{81BDCBCA-64D4-426D-AE8D-AD0147F4275C}", kD3D9},
    {"{D0223B96-BF7A-43FD-92BD-A43B0D82B9EB}", kDevice},
    {"{794950F2-ADFC-458A-905E-10A10B0B503B}", kSwapChain},
    {"{85C31227-3DE5-4F00-9B3A-F11AC38C18B5}", kTexture},
    {"{FFF32F81-D953-473A-9223-93D652ABA93F}", kCubeTexture},
    {"{2518526C-E789-4111-A7B9-47EF328D13E6}", kVolumeTexture},
    {"{0CFBAF3A-9FF6-429A-99B3-A2796AF8B89B}", kSurface},
    {"{24F416E6-1F67-4AA7-B88E-D33F6F3128A1}", kVolume},
    {"{B64BB1B5-FD70-4DF6-BF91-19D0A12455E3}", kVertexBuffer},
    {"{7C9DD65E-D3F7-4529-ACEE-785830ACDE35}", kIndexBuffer},
    {"{DD13C59C-36FA-4098-A8FB-C7ED39DC8546}", kVertexDecl},
    {"{EFC5557E-6265-4613-8A94-43857889EB36}", kVertexShader},
    {"{6D3BDBDC-5B02-4415-B852-CE5E8BCCB289}", kPixelShader},
    {"{B07C4FE5-310D-4BA8-A23C-4F0F206F218B}", kStateBlock},
    {"{D9771460-A695-4F26-BBD3-27B840B541CC}", kQuery},
};
const char kIUnknown[] = "{00000000-0000-0000-C000-000000000046}";
const char kIResource[] = "{05EEC05D-8F7D-4362-B999-D1BAF357C704}";
const char kIBaseTexture[] = "{580CA87E-1D3C-4D54-991D-B7D3E3C298CE}";

/* The kind of object an interface id asks for; [self] answers for the
 * interfaces every object has (-1 when the program cannot be given it). */
int kind_of_iid(uint32_t riid, int self) {
    for (const auto& e : kIids)
        if (win_guid_is(riid, e.iid)) return e.kind;
    if (win_guid_is(riid, kIUnknown) || win_guid_is(riid, kIResource) || win_guid_is(riid, kIBaseTexture)) return self;
    return -1;
}

/* ── forwarding ───────────────────────────────────────────────────────── */

template <char K>
auto cv(uint32_t v, void** out) {
    if constexpr (K == 'u') return v;
    else if constexpr (K == 'p') return hp(v);
    else if constexpr (K == 'o') return hobj(v);
    else if constexpr (K == 'f') return as_float(v);
    else if constexpr (K == 'n') return (void*)nullptr;
    else if constexpr (K == 'O') return v ? out : (void**)nullptr;
}

template <char... S>
constexpr int out_at() {
    constexpr char s[] = {S..., 0};
    for (int i = 0; i < (int)sizeof...(S); i++)
        if (s[i] == 'O') return i;
    return -1;
}

template <int Slot, int K, char... S, size_t... I>
uint32_t fwd_impl(const uint32_t* a, std::index_sequence<I...>) {
    void* out = nullptr;
    uint32_t hr = hcall(hobj(a[0]), Slot, cv<S>(a[1 + I], &out)...);
    if constexpr (out_at<S...>() >= 0) {
        uint32_t dst = a[1 + out_at<S...>()];
        if (dst) ST32(dst, hr == D3D_OK && out ? wrap(out, (Kind)K) : 0);
    }
    return hr;
}
template <int Slot, int K, char... S>
uint32_t fwd_body(Ctx*, const uint32_t* a) { return fwd_impl<Slot, K, S...>(a, std::make_index_sequence<sizeof...(S)>()); }
/* Method [Slot] with the arguments S; an object that comes out is a K. */
template <int Slot, int K, char... S>
void fwd(Ctx* c) { win_adapter<1 + sizeof...(S), fwd_body<Slot, K, S...>, true, true>(c); }
template <int N, WinBody F>
void own(Ctx* c) { win_adapter<N, F, true, true>(c); }

/* ── staging for locks ────────────────────────────────────────────────── */

struct Staged { uint32_t guest; void* host; uint32_t size; bool write_back, pooled; };
std::map<std::pair<void*, uint32_t>, std::vector<Staged>> g_locks;   // (resource, subresource): its open locks
std::unordered_map<void*, std::pair<uint32_t, uint32_t>> g_mirror;   // a dynamic buffer's copy, and its size
std::multimap<uint32_t, uint32_t> g_pool;                            // free staging blocks by size
uint64_t g_pooled_bytes;

uint32_t staging_get(uint32_t size) {
    size = (std::max(size, 1u) + 4095) & ~4095u;
    std::lock_guard<std::mutex> l(g_lock);
    auto it = g_pool.find(size);
    if (it != g_pool.end()) {
        uint32_t b = it->second;
        g_pool.erase(it);
        g_pooled_bytes -= size;
        return b;
    }
    return win_alloc(size);
}
void staging_put(uint32_t block, uint32_t size) {   // with g_lock held
    size = (std::max(size, 1u) + 4095) & ~4095u;
    if (g_pooled_bytes + size > (64u << 20)) { win_free(block); return; }
    g_pool.emplace(size, block);
    g_pooled_bytes += size;
}

void lock_open(void* res, uint32_t sub, const Staged& s) {
    std::lock_guard<std::mutex> l(g_lock);
    g_locks[{res, sub}].push_back(s);
}
/* An unlock: what every open lock of the subresource wrote goes to DXVK
 * (which lock an unlock ends is not said), then the last one closes. */
void lock_close(void* res, uint32_t sub) {
    std::lock_guard<std::mutex> l(g_lock);
    auto it = g_locks.find({res, sub});
    if (it == g_locks.end()) return;
    for (const Staged& s : it->second)
        if (s.write_back && s.size) memcpy(s.host, G2H(s.guest), s.size);
    Staged last = it->second.back();
    it->second.pop_back();
    if (last.pooled) staging_put(last.guest, last.size);
    if (it->second.empty()) g_locks.erase(it);
}

/* The bytes of a row and the rows of a [w] x [h] rect of a format (rows of
 * 4x4 blocks for a block-compressed one). */
constexpr uint32_t fourcc(char a, char b, char c, char d) {
    return (uint32_t)(uint8_t)a | (uint32_t)(uint8_t)b << 8 | (uint32_t)(uint8_t)c << 16 | (uint32_t)(uint8_t)d << 24;
}
void span(uint32_t fmt, uint32_t w, uint32_t h, uint32_t* row, uint32_t* rows) {
    uint32_t block = 0;
    switch (fmt) {
    case fourcc('D', 'X', 'T', '1'): case fourcc('A', 'T', 'I', '1'): block = 8; break;
    case fourcc('D', 'X', 'T', '2'): case fourcc('D', 'X', 'T', '3'): case fourcc('D', 'X', 'T', '4'):
    case fourcc('D', 'X', 'T', '5'): case fourcc('A', 'T', 'I', '2'): block = 16; break;
    }
    if (block) {
        *row = (w + 3) / 4 * block;
        *rows = (h + 3) / 4;
        return;
    }
    uint32_t bpp;
    switch (fmt) {
    case 20: bpp = 3; break;                                          // R8G8B8
    case 27: case 28: case 41: case 50: case 52: bpp = 1; break;      // R3G3B2, A8, P8, L8, A4L4
    case 23: case 24: case 25: case 26: case 29: case 30: case 40: case 51: case 60: case 61: case 70: case 73:
    case 80: case 81: case 111: case 117:
    case fourcc('U', 'Y', 'V', 'Y'): case fourcc('Y', 'U', 'Y', '2'): bpp = 2; break;
    case 36: case 110: case 113: case 115: bpp = 8; break;           // 16-bit x4, 32-bit x2
    case 116: bpp = 16; break;                                        // A32B32G32R32F
    default: bpp = 4; break;
    }
    *row = w * bpp;
    *rows = h;
}

/* A rect lock DXVK made ([hl]: its pitch and memory) handed to the program as a staging copy. */
struct HostRect { int32_t pitch; uint32_t pad; void* bits; };
struct HostBox { int32_t row, slice; void* bits; };

uint32_t stage_rect(void* res, uint32_t sub, const uint32_t* desc, uint32_t rect, uint32_t flags, const HostRect& hl, uint32_t out) {
    uint32_t w = desc[6], h = desc[7];   // D3DSURFACE_DESC: Width, Height
    if (rect) {
        w = LD32(rect + 8) - LD32(rect);
        h = LD32(rect + 12) - LD32(rect + 4);
    }
    uint32_t row, rows;
    span(desc[0], w, h, &row, &rows);
    uint32_t size = rows ? (uint32_t)hl.pitch * (rows - 1) + row : 0;
    uint32_t g = staging_get(size);
    if (!(flags & D3DLOCK_DISCARD) && size) memcpy(G2H(g), hl.bits, size);
    lock_open(res, sub, {g, hl.bits, size, !(flags & D3DLOCK_READONLY), true});
    ST32(out, (uint32_t)hl.pitch);
    ST32(out + 4, g);
    return D3D_OK;
}
uint32_t stage_box(void* res, uint32_t sub, const uint32_t* desc, uint32_t box, uint32_t flags, const HostBox& hl, uint32_t out) {
    uint32_t w = desc[4], h = desc[5], d = desc[6];   // D3DVOLUME_DESC: Width, Height, Depth
    if (box) {
        w = LD32(box + 8) - LD32(box);
        h = LD32(box + 12) - LD32(box + 4);
        d = LD32(box + 20) - LD32(box + 16);
    }
    uint32_t row, rows;
    span(desc[0], w, h, &row, &rows);
    uint32_t size = rows && d ? (uint32_t)hl.slice * (d - 1) + (uint32_t)hl.row * (rows - 1) + row : 0;
    uint32_t g = staging_get(size);
    if (!(flags & D3DLOCK_DISCARD) && size) memcpy(G2H(g), hl.bits, size);
    lock_open(res, sub, {g, hl.bits, size, !(flags & D3DLOCK_READONLY), true});
    ST32(out, (uint32_t)hl.row);
    ST32(out + 4, (uint32_t)hl.slice);
    ST32(out + 8, g);
    return D3D_OK;
}

/* ── methods every object has ─────────────────────────────────────────── */

uint32_t m_query_interface(Ctx*, const uint32_t* a) {
    if (!a[2]) return E_POINTER;
    void* res = nullptr;
    uint32_t hr = hcall(hobj(a[0]), 0, hp(a[1]), &res);
    int k = hr == D3D_OK && res ? kind_of_iid(a[1], (int)LD32(a[0] + 4)) : -1;
    if (k < 0) {
        if (res) hcall(res, 2);
        ST32(a[2], 0);
        return hr == D3D_OK ? E_NOINTERFACE : hr;
    }
    ST32(a[2], wrap(res, (Kind)k));
    return D3D_OK;
}
uint32_t m_add_ref(Ctx*, const uint32_t* a) { return hcall(hobj(a[0]), 1); }
uint32_t m_release(Ctx*, const uint32_t* a) {
    void* h = hobj(a[0]);
    uint32_t n = hcall(h, 2);
    if (n == 0) {
        // Gone, as far as the program is concerned: so is its guest object.
        std::lock_guard<std::mutex> l(g_lock);
        auto it = g_guest.find(h);
        if (it != g_guest.end() && it->second == a[0]) g_guest.erase(it);
        auto m = g_mirror.find(h);
        if (m != g_mirror.end()) {
            win_free(m->second.first);
            g_mirror.erase(m);
        }
        win_free(a[0]);
    }
    return n;
}
template <int Slot>
uint32_t m_set_private(Ctx*, const uint32_t* a) {
    // An IUnknown kept as private data (D3DSPD_IUNKNOWN) is kept as its pointer.
    if (a[4] & 1) {
        uint32_t v = a[2];
        return hcall(hobj(a[0]), Slot, hp(a[1]), (void*)&v, 4u, 0u);
    }
    return hcall(hobj(a[0]), Slot, hp(a[1]), hp(a[2]), a[3], a[4]);
}
uint32_t m_get_container(Ctx*, const uint32_t* a, int slot) {
    if (!a[2]) return E_POINTER;
    void* res = nullptr;
    uint32_t hr = hcall(hobj(a[0]), slot, hp(a[1]), &res);
    int k = hr == D3D_OK && res ? kind_of_iid(a[1], kByType) : -1;
    if (k < 0) {
        if (res) hcall(res, 2);
        ST32(a[2], 0);
        return hr == D3D_OK ? E_NOINTERFACE : hr;
    }
    ST32(a[2], wrap(res, (Kind)k));
    return D3D_OK;
}
uint32_t surf_get_container(Ctx* c, const uint32_t* a) { return m_get_container(c, a, 11); }
uint32_t vol_get_container(Ctx* c, const uint32_t* a) { return m_get_container(c, a, 7); }
uint32_t m_invalid(Ctx*, const uint32_t*) { return D3DERR_INVALIDCALL; }

/* ── the window, and presenting ───────────────────────────────────────── */

uint32_t g_focus_window;           // the program's window the device was made for
int g_frame_w = 1280, g_frame_h = 720;

/* D3DPRESENT_PARAMETERS as the host has it: the window is a pointer. */
struct HostPresent {
    uint32_t width, height, format, count, ms_type, ms_quality, swap_effect, pad;
    void* window;
    uint32_t windowed, auto_depth, depth_format, flags, refresh, interval;
};
static_assert(sizeof(HostPresent) == 64, "D3DPRESENT_PARAMETERS");

HostPresent present_in(uint32_t p) {
    HostPresent h = {};
    h.width = LD32(p);
    h.height = LD32(p + 4);
    h.format = LD32(p + 8);
    h.count = LD32(p + 12);
    h.ms_type = LD32(p + 16);
    h.ms_quality = LD32(p + 20);
    h.swap_effect = LD32(p + 24);
    h.windowed = LD32(p + 32);
    h.auto_depth = LD32(p + 36);
    h.depth_format = LD32(p + 40);
    h.flags = LD32(p + 44);
    h.refresh = LD32(p + 48);
    h.interval = LD32(p + 52);
    int w = (int)h.width, hh = (int)h.height;
    if (!w || !hh) rt_window_size(&w, &hh);
    g_frame_w = w;
    g_frame_h = hh;
    h.window = rt_host_window(w, hh);
    return h;
}
void present_out(uint32_t p, const HostPresent& h) {
    ST32(p, h.width);
    ST32(p + 4, h.height);
    ST32(p + 8, h.format);
    ST32(p + 12, h.count);
    ST32(p + 16, h.ms_type);
    ST32(p + 20, h.ms_quality);
    ST32(p + 24, h.swap_effect);
    ST32(p + 32, h.windowed);
    ST32(p + 36, h.auto_depth);
    ST32(p + 40, h.depth_format);
    ST32(p + 44, h.flags);
    ST32(p + 48, h.refresh);
    ST32(p + 52, h.interval);
    if (h.width && h.height) {
        g_frame_w = (int)h.width;
        g_frame_h = (int)h.height;
    }
}

/* ── IDirect3D9 ───────────────────────────────────────────────────────── */

uint32_t d3d_adapter_identifier(Ctx*, const uint32_t* a) {
    alignas(8) uint8_t id[1104] = {};
    uint32_t hr = hcall(hobj(a[0]), 5, a[1], a[2], (void*)id);
    if (hr != D3D_OK) return hr;
    memcpy(G2H(a[3]), id, 1100);
    // A vendor whose drivers games of Direct3D 9's day know (NVIDIA), as
    // they choose their paths and workarounds by it.
    uint32_t p = a[3];
    win_write8(p + 512, 512, "NVIDIA GeForce GTX 660");
    ST32(p + 1064, 0x10DE);
    ST32(p + 1068, 0x11C0);
    return D3D_OK;
}
uint32_t d3d_adapter_monitor(Ctx*, const uint32_t*) { return 0x00010001; }
uint32_t d3d_create_device(Ctx*, const uint32_t* a) {
    uint32_t pp = a[5], out = a[6];
    if (!pp || !out) return D3DERR_INVALIDCALL;
    HostPresent h = present_in(pp);
    if (!h.window) return D3DERR_NOTAVAILABLE;
    void* dev = nullptr;
    uint32_t hr = hcall(hobj(a[0]), 16, a[1], a[2], h.window, a[4], (void*)&h, (void**)&dev);
    present_out(pp, h);
    rt_log("windows: CreateDevice %ux%u format %u, %s, behavior 0x%x: 0x%x", h.width, h.height, h.format,
           h.windowed ? "windowed" : "full screen", a[4], hr);
    g_focus_window = a[3];
    ST32(out, hr == D3D_OK ? wrap(dev, kDevice) : 0);
    return hr;
}

/* ── IDirect3DDevice9 ─────────────────────────────────────────────────── */

uint32_t dev_creation_parameters(Ctx*, const uint32_t* a) {
    struct { uint32_t adapter, type; void* focus; uint32_t behavior, pad; } h = {};
    uint32_t hr = hcall(hobj(a[0]), 9, (void*)&h);
    if (hr != D3D_OK) return hr;
    ST32(a[1], h.adapter);
    ST32(a[1] + 4, h.type);
    ST32(a[1] + 8, g_focus_window);
    ST32(a[1] + 12, h.behavior);
    return D3D_OK;
}
uint32_t dev_additional_swap_chain(Ctx*, const uint32_t* a) {
    HostPresent h = present_in(a[1]);
    void* sc = nullptr;
    uint32_t hr = hcall(hobj(a[0]), 13, (void*)&h, (void**)&sc);
    present_out(a[1], h);
    if (a[2]) ST32(a[2], hr == D3D_OK ? wrap(sc, kSwapChain) : 0);
    return hr;
}
uint32_t dev_reset(Ctx*, const uint32_t* a) {
    HostPresent h = present_in(a[1]);
    uint32_t hr = hcall(hobj(a[0]), 16, (void*)&h);
    present_out(a[1], h);
    rt_log("windows: Reset %ux%u format %u, %s: 0x%x", h.width, h.height, h.format, h.windowed ? "windowed" : "full screen", hr);
    return hr;
}
uint32_t dev_present(Ctx*, const uint32_t* a) {
    uint32_t hr = hcall(hobj(a[0]), 17, hp(a[1]), hp(a[2]), (void*)nullptr, hp(a[4]));
    rt_host_presented(g_frame_w, g_frame_h);
    return hr;
}
uint32_t dev_npatch_mode(Ctx* c, const uint32_t* a) {
    x87_push(c, hcall<float>(hobj(a[0]), 80));   // a float comes back in st(0)
    return 0;
}
uint32_t dev_stream_source(Ctx*, const uint32_t* a) {
    void* vb = nullptr;
    uint32_t hr = hcall(hobj(a[0]), 101, a[1], (void**)&vb, hp(a[3]), hp(a[4]));
    if (a[2]) ST32(a[2], hr == D3D_OK ? wrap(vb, kVertexBuffer) : 0);
    return hr;
}

/* ── swap chains ──────────────────────────────────────────────────────── */

uint32_t sc_present(Ctx*, const uint32_t* a) {
    uint32_t hr = hcall(hobj(a[0]), 3, hp(a[1]), hp(a[2]), (void*)nullptr, hp(a[4]), a[5]);
    rt_host_presented(g_frame_w, g_frame_h);
    return hr;
}
uint32_t sc_present_parameters(Ctx*, const uint32_t* a) {
    HostPresent h = {};
    uint32_t hr = hcall(hobj(a[0]), 9, (void*)&h);
    if (hr == D3D_OK) {
        present_out(a[1], h);
        ST32(a[1] + 28, g_focus_window);
    }
    return hr;
}

/* ── buffers ──────────────────────────────────────────────────────────── */

/* Lock(OffsetToLock, SizeToLock, ppbData, Flags). A dynamic buffer keeps one
 * copy in the program's memory for its life, which only the program writes:
 * it needs no reading in. Any other gets a staging block per lock. */
uint32_t buf_lock(Ctx*, const uint32_t* a) {
    void* o = hobj(a[0]);
    void* data = nullptr;
    uint32_t hr = hcall(o, 11, a[1], a[2], (void**)&data, a[4]);
    if (hr != D3D_OK || !data) {
        if (a[3]) ST32(a[3], 0);
        return hr != D3D_OK ? hr : D3DERR_INVALIDCALL;
    }
    uint32_t desc[6] = {};
    hcall(o, 13, (void*)desc);   // Format, Type, Usage, Pool, Size
    uint32_t total = desc[4], off = std::min(a[1], total);
    uint32_t len = a[2] ? std::min(a[2], total - off) : total - off;
    bool write_back = !(a[4] & D3DLOCK_READONLY);
    uint32_t g;
    if (desc[2] & D3DUSAGE_DYNAMIC) {
        {
            std::lock_guard<std::mutex> l(g_lock);
            auto it = g_mirror.find(o);
            if (it == g_mirror.end() || it->second.second < total) {
                if (it != g_mirror.end()) win_free(it->second.first);
                uint32_t m = win_alloc(std::max(total, 1u));
                g_mirror[o] = {m, total};
            }
            g = g_mirror[o].first + off;
        }
        lock_open(o, 0, {g, data, len, write_back, false});
    } else {
        g = staging_get(len);
        if (!(a[4] & D3DLOCK_DISCARD) && len) memcpy(G2H(g), data, len);
        lock_open(o, 0, {g, data, len, write_back, true});
    }
    ST32(a[3], g);
    return D3D_OK;
}
uint32_t buf_unlock(Ctx*, const uint32_t* a) {
    void* o = hobj(a[0]);
    lock_close(o, 0);
    return hcall(o, 12);
}

/* ── textures, surfaces and volumes ───────────────────────────────────── */

uint32_t tex_lock(Ctx*, const uint32_t* a) {   // LockRect(Level, pLockedRect, pRect, Flags)
    void* o = hobj(a[0]);
    HostRect hl = {};
    uint32_t hr = hcall(o, 19, a[1], (void*)&hl, hp(a[3]), a[4]);
    if (hr != D3D_OK) return hr;
    uint32_t desc[8] = {};
    hcall(o, 17, a[1], (void*)desc);
    return stage_rect(o, a[1], desc, a[3], a[4], hl, a[2]);
}
uint32_t tex_unlock(Ctx*, const uint32_t* a) {
    void* o = hobj(a[0]);
    lock_close(o, a[1]);
    return hcall(o, 20, a[1]);
}
uint32_t cube_lock(Ctx*, const uint32_t* a) {   // LockRect(Face, Level, pLockedRect, pRect, Flags)
    void* o = hobj(a[0]);
    HostRect hl = {};
    uint32_t hr = hcall(o, 19, a[1], a[2], (void*)&hl, hp(a[4]), a[5]);
    if (hr != D3D_OK) return hr;
    uint32_t desc[8] = {};
    hcall(o, 17, a[2], (void*)desc);
    return stage_rect(o, a[1] << 16 | a[2], desc, a[4], a[5], hl, a[3]);
}
uint32_t cube_unlock(Ctx*, const uint32_t* a) {
    void* o = hobj(a[0]);
    lock_close(o, a[1] << 16 | a[2]);
    return hcall(o, 20, a[1], a[2]);
}
uint32_t surf_lock(Ctx*, const uint32_t* a) {   // LockRect(pLockedRect, pRect, Flags)
    void* o = hobj(a[0]);
    HostRect hl = {};
    uint32_t hr = hcall(o, 13, (void*)&hl, hp(a[2]), a[3]);
    if (hr != D3D_OK) return hr;
    uint32_t desc[8] = {};
    hcall(o, 12, (void*)desc);
    return stage_rect(o, 0, desc, a[2], a[3], hl, a[1]);
}
uint32_t surf_unlock(Ctx*, const uint32_t* a) {
    void* o = hobj(a[0]);
    lock_close(o, 0);
    return hcall(o, 14);
}
uint32_t voltex_lock(Ctx*, const uint32_t* a) {   // LockBox(Level, pLockedVolume, pBox, Flags)
    void* o = hobj(a[0]);
    HostBox hl = {};
    uint32_t hr = hcall(o, 19, a[1], (void*)&hl, hp(a[3]), a[4]);
    if (hr != D3D_OK) return hr;
    uint32_t desc[7] = {};
    hcall(o, 17, a[1], (void*)desc);
    return stage_box(o, a[1], desc, a[3], a[4], hl, a[2]);
}
uint32_t voltex_unlock(Ctx*, const uint32_t* a) {
    void* o = hobj(a[0]);
    lock_close(o, a[1]);
    return hcall(o, 20, a[1]);
}
uint32_t vol_lock(Ctx*, const uint32_t* a) {   // LockBox(pLockedVolume, pBox, Flags)
    void* o = hobj(a[0]);
    HostBox hl = {};
    uint32_t hr = hcall(o, 9, (void*)&hl, hp(a[2]), a[3]);
    if (hr != D3D_OK) return hr;
    uint32_t desc[7] = {};
    hcall(o, 8, (void*)desc);
    return stage_box(o, 0, desc, a[2], a[3], hl, a[1]);
}
uint32_t vol_unlock(Ctx*, const uint32_t* a) {
    void* o = hobj(a[0]);
    lock_close(o, 0);
    return hcall(o, 10);
}

/* ── the vtables ──────────────────────────────────────────────────────── */

struct Table {
    const char* iface;
    std::vector<WinMethod> m;
    Table(const char* name, int n) : iface(name), m((size_t)n, WinMethod{nullptr, nullptr}) {}
    void set(int slot, RecompFn fn, const char* method) {
        static std::deque<std::string> names;
        names.push_back(std::string(iface) + "::" + method);
        m[(size_t)slot] = {fn, names.back().c_str()};
    }
    uint32_t build() { return win_com_vtable(m.data(), (int)m.size()); }
};

void unknown(Table& t) {
    t.set(0, &own<3, m_query_interface>, "QueryInterface");
    t.set(1, &own<1, m_add_ref>, "AddRef");
    t.set(2, &own<1, m_release>, "Release");
}
/* IDirect3DResource9's methods, 3-10. */
void resource(Table& t) {
    unknown(t);
    t.set(3, &fwd<3, kDevice, 'O'>, "GetDevice");
    t.set(4, &own<5, m_set_private<4>>, "SetPrivateData");
    t.set(5, &fwd<5, -1, 'p', 'p', 'p'>, "GetPrivateData");
    t.set(6, &fwd<6, -1, 'p'>, "FreePrivateData");
    t.set(7, &fwd<7, -1, 'u'>, "SetPriority");
    t.set(8, &fwd<8, -1>, "GetPriority");
    t.set(9, &fwd<9, -1>, "PreLoad");
    t.set(10, &fwd<10, -1>, "GetType");
}
/* IDirect3DBaseTexture9's, 11-16. */
void base_texture(Table& t) {
    resource(t);
    t.set(11, &fwd<11, -1, 'u'>, "SetLOD");
    t.set(12, &fwd<12, -1>, "GetLOD");
    t.set(13, &fwd<13, -1>, "GetLevelCount");
    t.set(14, &fwd<14, -1, 'u'>, "SetAutoGenFilterType");
    t.set(15, &fwd<15, -1>, "GetAutoGenFilterType");
    t.set(16, &fwd<16, -1>, "GenerateMipSubLevels");
}

uint32_t make_d3d9() {
    Table t("IDirect3D9", 17);
    unknown(t);
    t.set(3, &fwd<3, -1, 'p'>, "RegisterSoftwareDevice");
    t.set(4, &fwd<4, -1>, "GetAdapterCount");
    t.set(5, &own<4, d3d_adapter_identifier>, "GetAdapterIdentifier");
    t.set(6, &fwd<6, -1, 'u', 'u'>, "GetAdapterModeCount");
    t.set(7, &fwd<7, -1, 'u', 'u', 'u', 'p'>, "EnumAdapterModes");
    t.set(8, &fwd<8, -1, 'u', 'p'>, "GetAdapterDisplayMode");
    t.set(9, &fwd<9, -1, 'u', 'u', 'u', 'u', 'u'>, "CheckDeviceType");
    t.set(10, &fwd<10, -1, 'u', 'u', 'u', 'u', 'u', 'u'>, "CheckDeviceFormat");
    t.set(11, &fwd<11, -1, 'u', 'u', 'u', 'u', 'u', 'p'>, "CheckDeviceMultiSampleType");
    t.set(12, &fwd<12, -1, 'u', 'u', 'u', 'u', 'u'>, "CheckDepthStencilMatch");
    t.set(13, &fwd<13, -1, 'u', 'u', 'u', 'u'>, "CheckDeviceFormatConversion");
    t.set(14, &fwd<14, -1, 'u', 'u', 'p'>, "GetDeviceCaps");
    t.set(15, &own<2, d3d_adapter_monitor>, "GetAdapterMonitor");
    t.set(16, &own<7, d3d_create_device>, "CreateDevice");
    return t.build();
}

uint32_t make_device() {
    Table t("IDirect3DDevice9", 119);
    unknown(t);
    t.set(3, &fwd<3, -1>, "TestCooperativeLevel");
    t.set(4, &fwd<4, -1>, "GetAvailableTextureMem");
    t.set(5, &fwd<5, -1>, "EvictManagedResources");
    t.set(6, &fwd<6, kD3D9, 'O'>, "GetDirect3D");
    t.set(7, &fwd<7, -1, 'p'>, "GetDeviceCaps");
    t.set(8, &fwd<8, -1, 'u', 'p'>, "GetDisplayMode");
    t.set(9, &own<2, dev_creation_parameters>, "GetCreationParameters");
    t.set(10, &fwd<10, -1, 'u', 'u', 'o'>, "SetCursorProperties");
    t.set(11, &fwd<11, -1, 'u', 'u', 'u'>, "SetCursorPosition");
    t.set(12, &fwd<12, -1, 'u'>, "ShowCursor");
    t.set(13, &own<3, dev_additional_swap_chain>, "CreateAdditionalSwapChain");
    t.set(14, &fwd<14, kSwapChain, 'u', 'O'>, "GetSwapChain");
    t.set(15, &fwd<15, -1>, "GetNumberOfSwapChains");
    t.set(16, &own<2, dev_reset>, "Reset");
    t.set(17, &own<5, dev_present>, "Present");
    t.set(18, &fwd<18, kSurface, 'u', 'u', 'u', 'O'>, "GetBackBuffer");
    t.set(19, &fwd<19, -1, 'u', 'p'>, "GetRasterStatus");
    t.set(20, &fwd<20, -1, 'u'>, "SetDialogBoxMode");
    t.set(21, &fwd<21, -1, 'u', 'u', 'p'>, "SetGammaRamp");
    t.set(22, &fwd<22, -1, 'u', 'p'>, "GetGammaRamp");
    t.set(23, &fwd<23, kTexture, 'u', 'u', 'u', 'u', 'u', 'u', 'O', 'n'>, "CreateTexture");
    t.set(24, &fwd<24, kVolumeTexture, 'u', 'u', 'u', 'u', 'u', 'u', 'u', 'O', 'n'>, "CreateVolumeTexture");
    t.set(25, &fwd<25, kCubeTexture, 'u', 'u', 'u', 'u', 'u', 'O', 'n'>, "CreateCubeTexture");
    t.set(26, &fwd<26, kVertexBuffer, 'u', 'u', 'u', 'u', 'O', 'n'>, "CreateVertexBuffer");
    t.set(27, &fwd<27, kIndexBuffer, 'u', 'u', 'u', 'u', 'O', 'n'>, "CreateIndexBuffer");
    t.set(28, &fwd<28, kSurface, 'u', 'u', 'u', 'u', 'u', 'u', 'O', 'n'>, "CreateRenderTarget");
    t.set(29, &fwd<29, kSurface, 'u', 'u', 'u', 'u', 'u', 'u', 'O', 'n'>, "CreateDepthStencilSurface");
    t.set(30, &fwd<30, -1, 'o', 'p', 'o', 'p'>, "UpdateSurface");
    t.set(31, &fwd<31, -1, 'o', 'o'>, "UpdateTexture");
    t.set(32, &fwd<32, -1, 'o', 'o'>, "GetRenderTargetData");
    t.set(33, &fwd<33, -1, 'u', 'o'>, "GetFrontBufferData");
    t.set(34, &fwd<34, -1, 'o', 'p', 'o', 'p', 'u'>, "StretchRect");
    t.set(35, &fwd<35, -1, 'o', 'p', 'u'>, "ColorFill");
    t.set(36, &fwd<36, kSurface, 'u', 'u', 'u', 'u', 'O', 'n'>, "CreateOffscreenPlainSurface");
    t.set(37, &fwd<37, -1, 'u', 'o'>, "SetRenderTarget");
    t.set(38, &fwd<38, kSurface, 'u', 'O'>, "GetRenderTarget");
    t.set(39, &fwd<39, -1, 'o'>, "SetDepthStencilSurface");
    t.set(40, &fwd<40, kSurface, 'O'>, "GetDepthStencilSurface");
    t.set(41, &fwd<41, -1>, "BeginScene");
    t.set(42, &fwd<42, -1>, "EndScene");
    t.set(43, &fwd<43, -1, 'u', 'p', 'u', 'u', 'f', 'u'>, "Clear");
    t.set(44, &fwd<44, -1, 'u', 'p'>, "SetTransform");
    t.set(45, &fwd<45, -1, 'u', 'p'>, "GetTransform");
    t.set(46, &fwd<46, -1, 'u', 'p'>, "MultiplyTransform");
    t.set(47, &fwd<47, -1, 'p'>, "SetViewport");
    t.set(48, &fwd<48, -1, 'p'>, "GetViewport");
    t.set(49, &fwd<49, -1, 'p'>, "SetMaterial");
    t.set(50, &fwd<50, -1, 'p'>, "GetMaterial");
    t.set(51, &fwd<51, -1, 'u', 'p'>, "SetLight");
    t.set(52, &fwd<52, -1, 'u', 'p'>, "GetLight");
    t.set(53, &fwd<53, -1, 'u', 'u'>, "LightEnable");
    t.set(54, &fwd<54, -1, 'u', 'p'>, "GetLightEnable");
    t.set(55, &fwd<55, -1, 'u', 'p'>, "SetClipPlane");
    t.set(56, &fwd<56, -1, 'u', 'p'>, "GetClipPlane");
    t.set(57, &fwd<57, -1, 'u', 'u'>, "SetRenderState");
    t.set(58, &fwd<58, -1, 'u', 'p'>, "GetRenderState");
    t.set(59, &fwd<59, kStateBlock, 'u', 'O'>, "CreateStateBlock");
    t.set(60, &fwd<60, -1>, "BeginStateBlock");
    t.set(61, &fwd<61, kStateBlock, 'O'>, "EndStateBlock");
    t.set(62, &fwd<62, -1, 'p'>, "SetClipStatus");
    t.set(63, &fwd<63, -1, 'p'>, "GetClipStatus");
    t.set(64, &fwd<64, kByType, 'u', 'O'>, "GetTexture");
    t.set(65, &fwd<65, -1, 'u', 'o'>, "SetTexture");
    t.set(66, &fwd<66, -1, 'u', 'u', 'p'>, "GetTextureStageState");
    t.set(67, &fwd<67, -1, 'u', 'u', 'u'>, "SetTextureStageState");
    t.set(68, &fwd<68, -1, 'u', 'u', 'p'>, "GetSamplerState");
    t.set(69, &fwd<69, -1, 'u', 'u', 'u'>, "SetSamplerState");
    t.set(70, &fwd<70, -1, 'p'>, "ValidateDevice");
    t.set(71, &fwd<71, -1, 'u', 'p'>, "SetPaletteEntries");
    t.set(72, &fwd<72, -1, 'u', 'p'>, "GetPaletteEntries");
    t.set(73, &fwd<73, -1, 'u'>, "SetCurrentTexturePalette");
    t.set(74, &fwd<74, -1, 'p'>, "GetCurrentTexturePalette");
    t.set(75, &fwd<75, -1, 'p'>, "SetScissorRect");
    t.set(76, &fwd<76, -1, 'p'>, "GetScissorRect");
    t.set(77, &fwd<77, -1, 'u'>, "SetSoftwareVertexProcessing");
    t.set(78, &fwd<78, -1>, "GetSoftwareVertexProcessing");
    t.set(79, &fwd<79, -1, 'f'>, "SetNPatchMode");
    t.set(80, &own<1, dev_npatch_mode>, "GetNPatchMode");
    t.set(81, &fwd<81, -1, 'u', 'u', 'u'>, "DrawPrimitive");
    t.set(82, &fwd<82, -1, 'u', 'u', 'u', 'u', 'u', 'u'>, "DrawIndexedPrimitive");
    t.set(83, &fwd<83, -1, 'u', 'u', 'p', 'u'>, "DrawPrimitiveUP");
    t.set(84, &fwd<84, -1, 'u', 'u', 'u', 'u', 'p', 'u', 'p', 'u'>, "DrawIndexedPrimitiveUP");
    t.set(85, &fwd<85, -1, 'u', 'u', 'u', 'o', 'o', 'u'>, "ProcessVertices");
    t.set(86, &fwd<86, kVertexDecl, 'p', 'O'>, "CreateVertexDeclaration");
    t.set(87, &fwd<87, -1, 'o'>, "SetVertexDeclaration");
    t.set(88, &fwd<88, kVertexDecl, 'O'>, "GetVertexDeclaration");
    t.set(89, &fwd<89, -1, 'u'>, "SetFVF");
    t.set(90, &fwd<90, -1, 'p'>, "GetFVF");
    t.set(91, &fwd<91, kVertexShader, 'p', 'O'>, "CreateVertexShader");
    t.set(92, &fwd<92, -1, 'o'>, "SetVertexShader");
    t.set(93, &fwd<93, kVertexShader, 'O'>, "GetVertexShader");
    t.set(94, &fwd<94, -1, 'u', 'p', 'u'>, "SetVertexShaderConstantF");
    t.set(95, &fwd<95, -1, 'u', 'p', 'u'>, "GetVertexShaderConstantF");
    t.set(96, &fwd<96, -1, 'u', 'p', 'u'>, "SetVertexShaderConstantI");
    t.set(97, &fwd<97, -1, 'u', 'p', 'u'>, "GetVertexShaderConstantI");
    t.set(98, &fwd<98, -1, 'u', 'p', 'u'>, "SetVertexShaderConstantB");
    t.set(99, &fwd<99, -1, 'u', 'p', 'u'>, "GetVertexShaderConstantB");
    t.set(100, &fwd<100, -1, 'u', 'o', 'u', 'u'>, "SetStreamSource");
    t.set(101, &own<5, dev_stream_source>, "GetStreamSource");
    t.set(102, &fwd<102, -1, 'u', 'u'>, "SetStreamSourceFreq");
    t.set(103, &fwd<103, -1, 'u', 'p'>, "GetStreamSourceFreq");
    t.set(104, &fwd<104, -1, 'o'>, "SetIndices");
    t.set(105, &fwd<105, kIndexBuffer, 'O'>, "GetIndices");
    t.set(106, &fwd<106, kPixelShader, 'p', 'O'>, "CreatePixelShader");
    t.set(107, &fwd<107, -1, 'o'>, "SetPixelShader");
    t.set(108, &fwd<108, kPixelShader, 'O'>, "GetPixelShader");
    t.set(109, &fwd<109, -1, 'u', 'p', 'u'>, "SetPixelShaderConstantF");
    t.set(110, &fwd<110, -1, 'u', 'p', 'u'>, "GetPixelShaderConstantF");
    t.set(111, &fwd<111, -1, 'u', 'p', 'u'>, "SetPixelShaderConstantI");
    t.set(112, &fwd<112, -1, 'u', 'p', 'u'>, "GetPixelShaderConstantI");
    t.set(113, &fwd<113, -1, 'u', 'p', 'u'>, "SetPixelShaderConstantB");
    t.set(114, &fwd<114, -1, 'u', 'p', 'u'>, "GetPixelShaderConstantB");
    t.set(115, &fwd<115, -1, 'u', 'p', 'p'>, "DrawRectPatch");
    t.set(116, &fwd<116, -1, 'u', 'p', 'p'>, "DrawTriPatch");
    t.set(117, &fwd<117, -1, 'u'>, "DeletePatch");
    t.set(118, &fwd<118, kQuery, 'u', 'O'>, "CreateQuery");
    return t.build();
}

uint32_t make_swap_chain() {
    Table t("IDirect3DSwapChain9", 10);
    unknown(t);
    t.set(3, &own<6, sc_present>, "Present");
    t.set(4, &fwd<4, -1, 'o'>, "GetFrontBufferData");
    t.set(5, &fwd<5, kSurface, 'u', 'u', 'O'>, "GetBackBuffer");
    t.set(6, &fwd<6, -1, 'p'>, "GetRasterStatus");
    t.set(7, &fwd<7, -1, 'p'>, "GetDisplayMode");
    t.set(8, &fwd<8, kDevice, 'O'>, "GetDevice");
    t.set(9, &own<2, sc_present_parameters>, "GetPresentParameters");
    return t.build();
}

uint32_t make_texture() {
    Table t("IDirect3DTexture9", 22);
    base_texture(t);
    t.set(17, &fwd<17, -1, 'u', 'p'>, "GetLevelDesc");
    t.set(18, &fwd<18, kSurface, 'u', 'O'>, "GetSurfaceLevel");
    t.set(19, &own<5, tex_lock>, "LockRect");
    t.set(20, &own<2, tex_unlock>, "UnlockRect");
    t.set(21, &fwd<21, -1, 'p'>, "AddDirtyRect");
    return t.build();
}

uint32_t make_cube_texture() {
    Table t("IDirect3DCubeTexture9", 22);
    base_texture(t);
    t.set(17, &fwd<17, -1, 'u', 'p'>, "GetLevelDesc");
    t.set(18, &fwd<18, kSurface, 'u', 'u', 'O'>, "GetCubeMapSurface");
    t.set(19, &own<6, cube_lock>, "LockRect");
    t.set(20, &own<3, cube_unlock>, "UnlockRect");
    t.set(21, &fwd<21, -1, 'u', 'p'>, "AddDirtyRect");
    return t.build();
}

uint32_t make_volume_texture() {
    Table t("IDirect3DVolumeTexture9", 22);
    base_texture(t);
    t.set(17, &fwd<17, -1, 'u', 'p'>, "GetLevelDesc");
    t.set(18, &fwd<18, kVolume, 'u', 'O'>, "GetVolumeLevel");
    t.set(19, &own<5, voltex_lock>, "LockBox");
    t.set(20, &own<2, voltex_unlock>, "UnlockBox");
    t.set(21, &fwd<21, -1, 'p'>, "AddDirtyBox");
    return t.build();
}

uint32_t make_surface() {
    Table t("IDirect3DSurface9", 17);
    resource(t);
    t.set(11, &own<3, surf_get_container>, "GetContainer");
    t.set(12, &fwd<12, -1, 'p'>, "GetDesc");
    t.set(13, &own<4, surf_lock>, "LockRect");
    t.set(14, &own<1, surf_unlock>, "UnlockRect");
    t.set(15, &own<2, m_invalid>, "GetDC");   // no GDI on Vulkan's images
    t.set(16, &own<2, m_invalid>, "ReleaseDC");
    return t.build();
}

uint32_t make_volume() {
    Table t("IDirect3DVolume9", 11);
    unknown(t);
    t.set(3, &fwd<3, kDevice, 'O'>, "GetDevice");
    t.set(4, &own<5, m_set_private<4>>, "SetPrivateData");
    t.set(5, &fwd<5, -1, 'p', 'p', 'p'>, "GetPrivateData");
    t.set(6, &fwd<6, -1, 'p'>, "FreePrivateData");
    t.set(7, &own<3, vol_get_container>, "GetContainer");
    t.set(8, &fwd<8, -1, 'p'>, "GetDesc");
    t.set(9, &own<4, vol_lock>, "LockBox");
    t.set(10, &own<1, vol_unlock>, "UnlockBox");
    return t.build();
}

uint32_t make_buffer(const char* iface) {
    Table t(iface, 14);
    resource(t);
    t.set(11, &own<5, buf_lock>, "Lock");
    t.set(12, &own<1, buf_unlock>, "Unlock");
    t.set(13, &fwd<13, -1, 'p'>, "GetDesc");
    return t.build();
}

uint32_t make_simple(const char* iface, int n) {
    Table t(iface, n);
    unknown(t);
    t.set(3, &fwd<3, kDevice, 'O'>, "GetDevice");
    if (n == 5) t.set(4, &fwd<4, -1, 'p', 'p'>, "GetFunction");   // GetDeclaration has the same shape
    return t.build();
}

uint32_t make_state_block() {
    Table t("IDirect3DStateBlock9", 6);
    unknown(t);
    t.set(3, &fwd<3, kDevice, 'O'>, "GetDevice");
    t.set(4, &fwd<4, -1>, "Capture");
    t.set(5, &fwd<5, -1>, "Apply");
    return t.build();
}

uint32_t make_query() {
    Table t("IDirect3DQuery9", 8);
    unknown(t);
    t.set(3, &fwd<3, kDevice, 'O'>, "GetDevice");
    t.set(4, &fwd<4, -1>, "GetType");
    t.set(5, &fwd<5, -1>, "GetDataSize");
    t.set(6, &fwd<6, -1, 'u'>, "Issue");
    t.set(7, &fwd<7, -1, 'p', 'u', 'u'>, "GetData");
    return t.build();
}

uint32_t vtable(Kind k) {
    static const uint32_t vt[kKinds] = {
        make_d3d9(), make_device(), make_swap_chain(), make_texture(), make_cube_texture(), make_volume_texture(),
        make_surface(), make_volume(), make_buffer("IDirect3DVertexBuffer9"), make_buffer("IDirect3DIndexBuffer9"),
        make_simple("IDirect3DVertexDeclaration9", 5), make_simple("IDirect3DVertexShader9", 5),
        make_simple("IDirect3DPixelShader9", 5), make_state_block(), make_query(),
    };
    return vt[k];
}

} // namespace

WINAPI_(d3d9, Direct3DCreate9, 1) {
    PfnCreate9 create = dxvk();
    void* d3d = create ? create(a[0]) : nullptr;
    rt_log("windows: Direct3DCreate9(%u)%s", a[0], d3d ? "" : ": no Direct3D here");
    return wrap(d3d, kD3D9);
}
WINAPI_(d3d9, D3DPERF_BeginEvent, 2) { return 0; }
WINAPI_(d3d9, D3DPERF_EndEvent, 0) { return 0; }
WINAPI_(d3d9, D3DPERF_SetOptions, 1) { return 0; }
WINAPI_(d3d9, D3DPERF_SetMarker, 2) { return 0; }
WINAPI_(d3d9, D3DPERF_GetStatus, 0) { return 0; }
