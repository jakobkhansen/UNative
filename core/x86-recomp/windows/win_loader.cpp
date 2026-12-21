// win_loader.cpp -- what the Windows loader does for a lifted program: maps
// each module from its file at the base it was lifted for (relocating it from
// its preferred base, as the lifter did), binds every import slot, runs the
// DLLs' entry points in dependency order and starts the program. And the
// module APIs: GetModuleHandle, GetProcAddress, LoadLibrary, resources.
//
// An import from another lifted module gets that module's export; one the
// runtime answers gets its import's address (the plt the lifter assigned),
// which the dispatch table maps to the answer. A DLL the runtime answers but
// does not lift has a small stand-in image so its handle looks like a module.

#include "win.h"

#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <limits.h>
#include <unistd.h>

namespace {

std::vector<WinModule*> g_modules;   // lifted ones in the program's order, then stand-ins
std::mutex g_modules_lock;
std::map<uint32_t, bool> g_no_thread_calls;
std::string g_exe_host_dir;

/* ── reading a mapped image ── */

uint32_t nt(uint32_t base) { return base + LD32(base + 0x3c); }
void dir(uint32_t base, int k, uint32_t* rva, uint32_t* size) {
    uint32_t n = nt(base), opt = n + 24;
    uint32_t count = LD32(opt + 92);
    if ((uint32_t)k >= count) { *rva = *size = 0; return; }
    *rva = LD32(opt + 96 + 8 * k);
    *size = LD32(opt + 96 + 8 * k + 4);
}

std::string dll_key(std::string name) {
    name = win_lower(name);
    size_t slash = name.find_last_of("\\/");
    if (slash != std::string::npos) name = name.substr(slash + 1);
    if (name.find('.') == std::string::npos) name += ".dll";
    return name;
}

/* An export of a mapped module, through forwarders; 0 when it has none. */
uint32_t export_of(Ctx* c, WinModule* m, const char* name, uint32_t ord, int depth = 0);

uint32_t resolve(Ctx* c, const std::string& dll, const char* name, uint32_t ord, int depth = 0) {
    WinModule* target = win_module_by_name(dll);
    if (target && target->desc) return export_of(c, target, name, ord, depth);
    std::string key = dll + "!" + (name ? std::string(name) : "#" + std::to_string(ord));
    for (size_t i = 0; i < g_prog->import_count; i++)
        if (key == g_prog->imports[i].name) return (uint32_t)g_prog->imports[i].plt;
    return 0;
}

uint32_t export_of(Ctx* c, WinModule* m, const char* name, uint32_t ord, int depth) {
    uint32_t rva, size;
    dir(m->base, 0, &rva, &size);
    if (!rva) return 0;
    uint32_t ed = m->base + rva;
    uint32_t ord_base = LD32(ed + 16), nfuncs = LD32(ed + 20), nnames = LD32(ed + 24);
    uint32_t funcs = m->base + LD32(ed + 28), names = m->base + LD32(ed + 32), ords = m->base + LD32(ed + 36);
    uint32_t idx = 0xFFFFFFFFu;
    if (name) {
        // The name table is sorted: a binary search, as the loader does.
        uint32_t lo = 0, hi = nnames;
        while (lo < hi) {
            uint32_t mid = (lo + hi) / 2;
            int cmp = strcmp((const char*)G2H(m->base + LD32(names + 4 * mid)), name);
            if (cmp == 0) { idx = LD16(ords + 2 * mid); break; }
            if (cmp < 0) lo = mid + 1; else hi = mid;
        }
    } else if (ord >= ord_base) {
        idx = ord - ord_base;
    }
    if (idx >= nfuncs) return 0;
    uint32_t f = LD32(funcs + 4 * idx);
    if (!f) return 0;
    if (f >= rva && f < rva + size) {
        // A forwarder: "DLL.Name" or "DLL.#ordinal".
        if (depth > 4) return 0;
        std::string fwd = (const char*)G2H(m->base + f);
        size_t dot = fwd.find('.');
        if (dot == std::string::npos) return 0;
        std::string target = dll_key(fwd.substr(0, dot)), sym = fwd.substr(dot + 1);
        if (!sym.empty() && sym[0] == '#') return resolve(c, target, nullptr, (uint32_t)atoi(sym.c_str() + 1), depth + 1);
        return resolve(c, target, sym.c_str(), 0, depth + 1);
    }
    return m->base + f;
}

/* ── mapping ── */

bool map_module(WinModule* m, const std::string& host_path) {
    int fd = open(host_path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) { rt_log("windows: cannot open %s: %s", host_path.c_str(), strerror(errno)); return false; }
    uint8_t hdr[4096];
    ssize_t n = pread(fd, hdr, sizeof hdr, 0);
    uint32_t lfanew;
    if (n < 0x40 || hdr[0] != 'M' || hdr[1] != 'Z' || (memcpy(&lfanew, hdr + 0x3c, 4), lfanew + 0xf8 > (uint32_t)n)) {
        rt_log("windows: %s is not a PE file", host_path.c_str());
        close(fd);
        return false;
    }
    uint32_t pe = lfanew, opt = pe + 24;
    uint16_t nsec, optsize;
    memcpy(&nsec, hdr + pe + 6, 2);
    memcpy(&optsize, hdr + pe + 20, 2);
    uint32_t preferred, image_size, headers_size;
    memcpy(&preferred, hdr + opt + 28, 4);
    memcpy(&image_size, hdr + opt + 56, 4);
    memcpy(&headers_size, hdr + opt + 60, 4);
    if (preferred != m->desc->preferred_base || image_size != m->desc->size) {
        rt_log("windows: %s is not the file the program was lifted from (base 0x%x size 0x%x, expected 0x%llx 0x%llx)",
               host_path.c_str(), preferred, image_size, (unsigned long long)m->desc->preferred_base, (unsigned long long)m->desc->size);
        close(fd);
        return false;
    }
    if (win_vreserve(m->base, image_size) != m->base || !win_vcommit(m->base, image_size)) {
        rt_log("windows: cannot map %s at 0x%x", host_path.c_str(), m->base);
        close(fd);
        return false;
    }
    win_mark_image(m->base);
    if (pread(fd, G2H(m->base), headers_size < image_size ? headers_size : image_size, 0) < 0) { close(fd); return false; }
    uint32_t sec = opt + optsize;
    for (uint32_t k = 0; k < nsec; k++) {
        uint32_t s = sec + 40 * k;
        uint32_t vsize, rva, rawsize, rawoff;
        memcpy(&vsize, hdr + s + 8, 4); memcpy(&rva, hdr + s + 12, 4);
        memcpy(&rawsize, hdr + s + 16, 4); memcpy(&rawoff, hdr + s + 20, 4);
        uint32_t len = rawsize < (vsize ? vsize : rawsize) ? rawsize : (vsize ? vsize : rawsize);
        if (rva >= image_size) continue;
        if (len > image_size - rva) len = image_size - rva;
        if (len && pread(fd, G2H(m->base + rva), len, rawoff) != (ssize_t)len) {
            rt_log("windows: short read of %s", host_path.c_str());
            close(fd);
            return false;
        }
    }
    close(fd);
    // Relocate from the preferred base, exactly as the lifter did.
    int64_t delta = (int64_t)m->base - (int64_t)preferred;
    uint32_t rrva, rsize;
    dir(m->base, 5, &rrva, &rsize);
    if (delta && rrva) {
        for (uint32_t o = m->base + rrva, end = o + rsize; o + 8 <= end;) {
            uint32_t page = LD32(o), block = LD32(o + 4);
            if (block < 8) break;
            for (uint32_t e = o + 8; e + 2 <= o + block; e += 2) {
                uint16_t entry = LD16(e);
                uint32_t at = m->base + page + (entry & 0xfff);
                if ((entry >> 12) == 3) ST32(at, (uint32_t)(LD32(at) + delta));
            }
            o += block;
        }
    }
    // The build the code was lifted from: the CodeView record's GUID and age.
    uint32_t drva, dsize;
    dir(m->base, 6, &drva, &dsize);
    char id[64] = {0};
    for (uint32_t d = m->base + drva; drva && d + 28 <= m->base + drva + dsize; d += 28) {
        if (LD32(d + 12) != 2) continue;
        uint32_t data = LD32(d + 20);
        if (!data || LD32(m->base + data) != 0x53445352) continue;
        for (int i = 0; i < 16; i++) snprintf(id + 2 * i, 3, "%02x", LD8(m->base + data + 4 + i));
        snprintf(id + 32, sizeof id - 32, "%x", LD32(m->base + data + 20));
    }
    if (id[0] && strcmp(id, m->desc->build_id) != 0) {
        rt_log("windows: %s has build %s, but the code was lifted from %s", host_path.c_str(), id, m->desc->build_id);
        return false;
    }
    return true;
}

void bind_table(Ctx* c, WinModule* m, uint32_t names, uint32_t iat, const std::string& dll) {
    for (uint32_t k = 0;; k++) {
        uint32_t thunk = LD32(names + 4 * k);
        if (!thunk) break;
        uint32_t v;
        if (thunk & 0x80000000u) v = resolve(c, dll, nullptr, thunk & 0xffff);
        else v = resolve(c, dll, (const char*)G2H(m->base + thunk + 2), 0);
        if (!v) rt_log("windows: %s imports %s!%s, which nothing provides", m->name.c_str(), dll.c_str(),
                       thunk & 0x80000000u ? ("#" + std::to_string(thunk & 0xffff)).c_str() : (const char*)G2H(m->base + thunk + 2));
        ST32(iat + 4 * k, v);
    }
}

void bind_module(Ctx* c, WinModule* m) {
    uint32_t rva, size;
    dir(m->base, 1, &rva, &size);
    for (uint32_t d = m->base + rva; rva; d += 20) {
        uint32_t ilt = LD32(d), name = LD32(d + 12), iat = LD32(d + 16);
        if (!name && !iat) break;
        bind_table(c, m, m->base + (ilt ? ilt : iat), m->base + iat, dll_key((const char*)G2H(m->base + name)));
    }
    // Delay-loaded imports are bound now too: the lifted code calls them directly.
    dir(m->base, 13, &rva, &size);
    for (uint32_t d = m->base + rva; rva && d + 32 <= m->base + rva + size; d += 32) {
        uint32_t attrs = LD32(d), name = LD32(d + 4), hmod = LD32(d + 8), iat = LD32(d + 12), intt = LD32(d + 16);
        if (!name) break;
        auto R = [&](uint32_t v) { return (attrs & 1) ? m->base + v : v - (uint32_t)m->desc->preferred_base + m->base; };
        std::string dll = dll_key((const char*)G2H(R(name)));
        bind_table(c, m, R(intt), R(iat), dll);
        if (hmod) {
            WinModule* t = win_module_by_name(dll);
            ST32(R(hmod), t ? t->base : 0);
        }
    }
}

/* The DLLs a module imports (and delay-loads), by file name. */
std::vector<std::string> imports_of(WinModule* m) {
    std::vector<std::string> out;
    uint32_t rva, size;
    dir(m->base, 1, &rva, &size);
    for (uint32_t d = m->base + rva; rva; d += 20) {
        uint32_t name = LD32(d + 12), iat = LD32(d + 16);
        if (!name && !iat) break;
        out.push_back(dll_key((const char*)G2H(m->base + name)));
    }
    dir(m->base, 13, &rva, &size);
    for (uint32_t d = m->base + rva; rva && d + 32 <= m->base + rva + size; d += 32) {
        uint32_t attrs = LD32(d), name = LD32(d + 4);
        if (!name) break;
        uint32_t at = (attrs & 1) ? m->base + name : name - (uint32_t)m->desc->preferred_base + m->base;
        out.push_back(dll_key((const char*)G2H(at)));
    }
    return out;
}

void initialize(Ctx* c, WinModule* m, uint32_t reserved, int depth = 0) {
    if (m->initialized || !m->desc || depth > 64) return;
    m->initialized = true;   // first, so an import cycle ends here
    for (const std::string& dll : imports_of(m))
        if (WinModule* dep = win_module_by_name(dll)) initialize(c, dep, reserved, depth + 1);
    if (m->is_dll && m->entry) {
        rt_log("windows: DllMain of %s", m->name.c_str());
        uint32_t ok = win_call3(c, m->entry, m->base, 1, reserved);   // DLL_PROCESS_ATTACH
        if (!ok) rt_log("windows: %s refused to load (DllMain returned FALSE)", m->name.c_str());
    }
}

/* A stand-in for a DLL the runtime answers: 64 KB with a minimal PE header. */
WinModule* stand_in(const std::string& dll) {
    uint32_t base = win_valloc(0x10000);
    if (!base) return nullptr;
    ST16(base, 0x5a4d);
    ST32(base + 0x3c, 0x40);
    ST32(base + 0x40, 0x4550);
    ST16(base + 0x44, 0x14c);
    ST16(base + 0x54, 0xe0);
    ST16(base + 0x56, 0x2102);         // executable, 32-bit, DLL
    ST16(base + 0x58, 0x10b);
    ST32(base + 0x58 + 28, base);      // ImageBase
    ST32(base + 0x58 + 56, 0x10000);   // SizeOfImage
    ST32(base + 0x58 + 92, 16);        // NumberOfRvaAndSizes (all empty)
    WinModule* m = new WinModule{nullptr, dll, u8"", base, 0x10000, 0, true, true};
    m->guest_path = "C:\\Windows\\System32\\" + dll;
    g_modules.push_back(m);
    return m;
}

std::map<std::string, uint32_t> g_proc_thunks;

} // namespace

/* ── lookups ─────────────────────────────────────────────────────────────── */

WinModule* win_exe() { return g_modules.empty() ? nullptr : g_modules[0]; }

WinModule* win_module_by_handle(uint32_t h) {
    std::lock_guard<std::mutex> l(g_modules_lock);
    if (!h) return win_exe();
    for (WinModule* m : g_modules) if (m->base == h) return m;
    return nullptr;
}

WinModule* win_module_by_name(const std::string& name) {
    std::string key = dll_key(name);
    std::lock_guard<std::mutex> l(g_modules_lock);
    for (WinModule* m : g_modules) if (m->name == key) return m;
    if (win_answers_dll(key)) return stand_in(key);
    return nullptr;
}

uint32_t win_get_proc(Ctx* c, uint32_t module, const char* name, uint32_t ordinal) {
    WinModule* m = win_module_by_handle(module);
    if (!m) return 0;
    if (m->desc) return export_of(c, m, name, ordinal);
    uint32_t v = resolve(c, m->name, name, ordinal);
    if (v) return v;
    std::string key = m->name + "!" + (name ? std::string(name) : "#" + std::to_string(ordinal));
    std::lock_guard<std::mutex> l(g_modules_lock);
    auto it = g_proc_thunks.find(key);
    if (it != g_proc_thunks.end()) return it->second;
    RecompFn fn = win_callable(key.c_str());
    if (!fn) return 0;
    uint32_t t = (uint32_t)rt_thunk(fn, strdup(key.c_str()));
    g_proc_thunks[key] = t;
    return t;
}

uint32_t win_load_library(Ctx* c, const std::string& name) {
    WinModule* m = win_module_by_name(name);
    if (!m) {
        rt_log("windows: LoadLibrary(%s): no such module here", name.c_str());
        win_set_last_error(c, ERROR_MOD_NOT_FOUND);
        return 0;
    }
    if (m->desc && !m->initialized) initialize(c, m, 0);
    return m->base;
}

void win_thread_attach(Ctx* c, bool attach) {
    std::vector<WinModule*> mods;
    {
        std::lock_guard<std::mutex> l(g_modules_lock);
        for (WinModule* m : g_modules)
            if (m->desc && m->is_dll && m->initialized && m->entry && !g_no_thread_calls[m->base]) mods.push_back(m);
    }
    for (WinModule* m : mods) win_call3(c, m->entry, m->base, attach ? 2 : 3, 0);
}

/* ── start ───────────────────────────────────────────────────────────────── */

bool rt_load_image(const char* path) {
    if (!g_prog || g_prog->bits != 32 || !g_prog->modules) {
        rt_log("windows: the lifted program is not a 32-bit Windows program");
        return false;
    }
    if (!win_mem_init()) return false;
    char dirbuf[PATH_MAX];
    snprintf(dirbuf, sizeof dirbuf, "%s", path);
    g_exe_host_dir = dirname(dirbuf);
    win_files_init(path);
    // The imports' addresses, and the runtime's own thunks after them: readable memory.
    uint32_t tlo = (uint32_t)g_prog->thunk_lo, thi = (uint32_t)((g_prog->thunk_hi + 0xFFFF) & ~0xFFFFull);
    if (win_vreserve(tlo, thi - tlo + 0x100000) != tlo || !win_vcommit(tlo, thi - tlo + 0x100000)) {
        rt_log("windows: cannot reserve the imports' addresses at 0x%x", tlo);
        return false;
    }
    memset(G2H(tlo), 0xCC, thi - tlo + 0x100000);
    rt_set_thunk_range(thi, thi + 0x100000);
    for (size_t i = 0; i < g_prog->module_count; i++) {
        const RecompModule* d = &g_prog->modules[i];
        WinModule* m = new WinModule{d, dll_key(d->path), "", (uint32_t)d->base, (uint32_t)d->size, (uint32_t)d->entry, false, i != 0};
        std::string host = i == 0 ? std::string(path) : g_exe_host_dir + "/" + d->path;
        if (!map_module(m, host)) return false;
        g_modules.push_back(m);
        rt_log("windows: mapped %s at 0x%x", d->path, m->base);
    }
    g_image.path = path;
    return true;
}

RtImage g_image;

void rt_apply_relocs() {}

extern void win_process_init(Ctx* c, int argc, char** argv);

void rt_start(int argc, char** argv, char** envp) {
    rt_install_fault_handler();
    rt_dispatch_init();
    rt_bind_imports();
    WinModule* exe = win_exe();
    g_win_stack_reserve = LD32(nt(exe->base) + 24 + 72);   // SizeOfStackReserve
    Ctx* c = win_main_thread(g_win_stack_reserve);
    win_process_init(c, argc, argv);
    for (WinModule* m : std::vector<WinModule*>(g_modules)) if (m->desc) bind_module(c, m);
    // The DLLs the program loads at start (and those it delay-loads, which
    // the lifted code calls directly), dependencies first.
    initialize(c, exe, 1);
    rt_log("windows: starting the program at 0x%x", exe->entry);
    uint32_t code = 0;
    try {
        code = win_call0(c, exe->entry);
    } catch (const GuestUnwind& u) {
        rt_fatal(c, "a jump to 0x%llx, which is no function's start, and no function resumes there", (unsigned long long)u.target);
    }
    rt_log("windows: the program's entry point returned %u", code);
    fflush(nullptr);
    _exit((int)code);
}

/* ── module APIs ─────────────────────────────────────────────────────────── */

WINAPI_(kernel32, GetModuleHandleA, 1) {
    if (!a[0]) return win_exe()->base;
    WinModule* m = win_module_by_name(win_read8(a[0]));
    if (!m) win_set_last_error(c, ERROR_MOD_NOT_FOUND);
    return m ? m->base : 0;
}
WINAPI_(kernel32, GetModuleHandleW, 1) {
    if (!a[0]) return win_exe()->base;
    WinModule* m = win_module_by_name(win_utf8(win_read16(a[0])));
    if (!m) win_set_last_error(c, ERROR_MOD_NOT_FOUND);
    return m ? m->base : 0;
}
WINAPI_(kernel32, GetModuleHandleExW, 3) {
    WinModule* m = nullptr;
    if (a[0] & 4) {   // FROM_ADDRESS
        std::lock_guard<std::mutex> l(g_modules_lock);
        for (WinModule* x : g_modules) if (a[1] - x->base < x->size) m = x;
    } else {
        m = a[1] ? win_module_by_name(win_utf8(win_read16(a[1]))) : win_exe();
    }
    if (a[2]) ST32(a[2], m ? m->base : 0);
    return m != nullptr;
}

static std::u16string module_path16(WinModule* m) {
    if (m == win_exe()) return win_exe_path16();
    if (!m->desc) return win_utf16(m->guest_path);
    std::u16string dir = win_exe_path16();
    dir = dir.substr(0, dir.find_last_of(u'\\') + 1);
    std::u16string rel = win_utf16(m->desc->path);
    for (auto& ch : rel) if (ch == u'/') ch = u'\\';
    return dir + rel;
}
WINAPI_(kernel32, GetModuleFileNameW, 3) {
    WinModule* m = win_module_by_handle(a[0]);
    if (!m) { win_set_last_error(c, ERROR_MOD_NOT_FOUND); return 0; }
    std::u16string p = module_path16(m);
    if (a[2] == 0) return 0;
    uint32_t n = p.size() < a[2] ? (uint32_t)p.size() : a[2] - 1;
    for (uint32_t i = 0; i < n; i++) ST16(a[1] + 2 * i, p[i]);
    ST16(a[1] + 2 * n, 0);
    if (n < p.size()) { win_set_last_error(c, ERROR_INSUFFICIENT_BUFFER); return a[2]; }
    return n;
}
WINAPI_(kernel32, GetModuleFileNameA, 3) {
    WinModule* m = win_module_by_handle(a[0]);
    if (!m) { win_set_last_error(c, ERROR_MOD_NOT_FOUND); return 0; }
    std::string p = win_16_to_ansi(module_path16(m));
    if (a[2] == 0) return 0;
    uint32_t n = p.size() < a[2] ? (uint32_t)p.size() : a[2] - 1;
    memcpy(G2H(a[1]), p.data(), n);
    ST8(a[1] + n, 0);
    if (n < p.size()) { win_set_last_error(c, ERROR_INSUFFICIENT_BUFFER); return a[2]; }
    return n;
}

WINAPI_(kernel32, GetProcAddress, 2) {
    uint32_t v;
    if (a[1] < 0x10000) v = win_get_proc(c, a[0], nullptr, a[1]);
    else v = win_get_proc(c, a[0], win_read8(a[1]).c_str(), 0);
    if (!v) win_set_last_error(c, ERROR_PROC_NOT_FOUND);
    return v;
}

WINAPI_(kernel32, LoadLibraryA, 1) { return win_load_library(c, win_read8(a[0])); }
WINAPI_(kernel32, LoadLibraryW, 1) { return win_load_library(c, win_utf8(win_read16(a[0]))); }
WINAPI_(kernel32, LoadLibraryExA, 3) { return win_load_library(c, win_read8(a[0])); }
WINAPI_(kernel32, LoadLibraryExW, 3) { return win_load_library(c, win_utf8(win_read16(a[0]))); }
WINAPI_(kernel32, FreeLibrary, 1) { return 1; }   // modules stay: their code is linked in
WINAPI_(kernel32, DisableThreadLibraryCalls, 1) {
    std::lock_guard<std::mutex> l(g_modules_lock);
    g_no_thread_calls[a[0]] = true;
    return 1;
}

/* Resources: the module's resource directory, three levels (type, name,
 * language); a resource's handle is its data entry. */
static uint32_t res_find(uint32_t base, uint32_t root, uint32_t dirp, uint32_t id) {
    uint16_t named = LD16(dirp + 12), ids = LD16(dirp + 14);
    for (uint32_t k = 0; k < (uint32_t)named + ids; k++) {
        uint32_t e = dirp + 16 + 8 * k, nm = LD32(e), off = LD32(e + 4);
        bool match;
        if (id < 0x10000) match = !(nm & 0x80000000u) && nm == id;
        else {
            if (!(nm & 0x80000000u)) continue;
            uint32_t s = root + (nm & 0x7fffffff);
            std::u16string want = win_read16(id), have;
            for (uint16_t i = 0, n = LD16(s); i < n; i++) have += (char16_t)LD16(s + 2 + 2 * i);
            match = win_lower(win_utf8(want)) == win_lower(win_utf8(have));
        }
        if (match) return off;
    }
    return 0xFFFFFFFFu;
}
static uint32_t find_resource(uint32_t module, uint32_t name, uint32_t type) {
    WinModule* m = win_module_by_handle(module);
    if (!m || !m->desc) return 0;
    uint32_t rva, size;
    dir(m->base, 2, &rva, &size);
    if (!rva) return 0;
    uint32_t root = m->base + rva;
    auto id_of = [](uint32_t v) -> uint32_t {
        // "#123" names resource 123.
        if (v >= 0x10000 && LD16(v) == '#') return (uint32_t)atoi(win_utf8(win_read16(v + 2)).c_str());
        return v;
    };
    uint32_t t = res_find(m->base, root, root, id_of(type));
    if (t == 0xFFFFFFFFu || !(t & 0x80000000u)) return 0;
    uint32_t n = res_find(m->base, root, root + (t & 0x7fffffff), id_of(name));
    if (n == 0xFFFFFFFFu || !(n & 0x80000000u)) return 0;
    uint32_t langs = root + (n & 0x7fffffff);
    if (LD16(langs + 12) + LD16(langs + 14) == 0) return 0;
    uint32_t data = LD32(langs + 16 + 4);
    return data & 0x80000000u ? 0 : root + data;
}
static std::map<uint32_t, uint32_t> g_res_module;   // a resource's handle -> its module
WINAPI_(kernel32, FindResourceW, 3) {
    uint32_t r = find_resource(a[0], a[1], a[2]);
    if (!r) win_set_last_error(c, ERROR_RESOURCE_NAME_NOT_FOUND);
    else g_res_module[r] = a[0] ? a[0] : win_exe()->base;
    return r;
}
WINAPI_(kernel32, FindResourceA, 3) {
    auto conv = [](uint32_t v) { return v < 0x10000 ? v : win_strdup16(win_ansi_to16(win_read8(v))); };
    uint32_t r = find_resource(a[0], conv(a[1]), conv(a[2]));
    if (!r) win_set_last_error(c, ERROR_RESOURCE_NAME_NOT_FOUND);
    else g_res_module[r] = a[0] ? a[0] : win_exe()->base;
    return r;
}
WINAPI_(kernel32, LoadResource, 2) {
    if (!a[1]) return 0;
    uint32_t base = a[0] ? a[0] : g_res_module[a[1]];
    return base + LD32(a[1]);
}
WINAPI_(kernel32, LockResource, 1) { return a[0]; }
WINAPI_(kernel32, SizeofResource, 2) { return a[1] ? LD32(a[1] + 4) : 0; }
WINAPI_(kernel32, FreeResource, 1) { return 0; }
