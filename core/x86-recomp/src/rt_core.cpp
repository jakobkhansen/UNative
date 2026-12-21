// rt_core.cpp -- the CPU core: dispatching calls, the registries, logging, and
// what lifted instructions call. Loading and starting a program, its threads'
// TLS and its calling convention belong to the platform layer (linux/, windows/).

#include "rt.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

extern char** environ;

#include <atomic>
#include <mutex>
#include <string>
#include <vector>

#ifdef __ANDROID__
#include <android/log.h>
#endif

RtConfig g_config;

/* ── logging ─────────────────────────────────────────────────────────────── */

static FILE* g_log_file;
static std::mutex g_log_lock;

void rt_set_log_file(const char* path) {
    std::lock_guard<std::mutex> l(g_log_lock);
    if (g_log_file) fclose(g_log_file);
    g_log_file = fopen(path, "w");
}

static void vlog(const char* fmt, va_list ap) {
    char buf[2048];
    vsnprintf(buf, sizeof buf, fmt, ap);
#ifdef __ANDROID__
    __android_log_write(ANDROID_LOG_INFO, "recomp", buf);
    static const bool echo = getenv("RECOMP_STDERR") != nullptr;
    if (echo) fprintf(stderr, "recomp: %s\n", buf);
#else
    fprintf(stderr, "recomp: %s\n", buf);
#endif
    std::lock_guard<std::mutex> l(g_log_lock);
    if (g_log_file) { fprintf(g_log_file, "%s\n", buf); fflush(g_log_file); }
}

void rt_log(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vlog(fmt, ap);
    va_end(ap);
}

void rt_fatal(Ctx* c, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vlog(fmt, ap);
    va_end(ap);
    if (c) {
        rt_log("  in %s (0x%llx); rsp=0x%llx rip-ish return=0x%llx", rt_func_name(c->cur_fn),
               (unsigned long long)c->cur_fn, (unsigned long long)c->rsp,
               c->rsp ? (unsigned long long)(g_prog && g_prog->bits == 32 ? LD32(c->rsp) : LD64(c->rsp)) : 0ull);
        rt_log("  rax=%llx rbx=%llx rcx=%llx rdx=%llx rsi=%llx rdi=%llx rbp=%llx",
               (unsigned long long)c->rax, (unsigned long long)c->rbx, (unsigned long long)c->rcx,
               (unsigned long long)c->rdx, (unsigned long long)c->rsi, (unsigned long long)c->rdi,
               (unsigned long long)c->rbp);
        rt_log_backtrace(c);
    }
    abort();
}

/* A fault in lifted code (or the runtime): what the program was doing, then
 * the default action. Best effort: logging is not async-signal-safe. */
static void on_fault(int sig, siginfo_t* si, void*) {
    static std::atomic<int> once{0};
    if (once.fetch_add(1) == 0) {
        uint64_t addr = (uint64_t)(uintptr_t)si->si_addr;
        Ctx* c = rt_current();
#if RECOMP_GUEST32
        bool guest = addr >= RECOMP_GUEST_BASE && addr < RECOMP_GUEST_BASE + (1ull << 32);
#else
        bool guest = false;   // a 64-bit program's addresses are the host's own
#endif
        rt_log("signal %d (%s) at host 0x%llx%s%llx", sig, sig == SIGSEGV ? "segmentation fault" : sig == SIGBUS ? "bus error" : "fault",
               (unsigned long long)addr, guest ? ", guest 0x" : "", (unsigned long long)(guest ? H2G(addr) : 0));
        if (c) {
            rt_log("  in %s (0x%llx)", rt_func_name(c->cur_fn), (unsigned long long)c->cur_fn);
            rt_log("  rax=%llx rbx=%llx rcx=%llx rdx=%llx rsi=%llx rdi=%llx rbp=%llx rsp=%llx",
                   (unsigned long long)c->rax, (unsigned long long)c->rbx, (unsigned long long)c->rcx, (unsigned long long)c->rdx,
                   (unsigned long long)c->rsi, (unsigned long long)c->rdi, (unsigned long long)c->rbp, (unsigned long long)c->rsp);
            rt_log_backtrace(c);
            // The whole guest stack, for reading offline (RECOMP_DUMP_STACK=<file>).
            if (const char* path = getenv("RECOMP_DUMP_STACK")) {
                RtThread* t = c->thread;
                int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
                if (fd >= 0 && t) {
                    uint64_t lo = t->stack_lo, hi = t->stack_hi;
                    (void)!write(fd, &lo, 8);
                    (void)!write(fd, &hi, 8);
                    (void)!write(fd, G2H(lo), hi - lo);
                    close(fd);
                }
            }
        }
    }
    signal(sig, SIG_DFL);
    raise(sig);
}

void rt_install_fault_handler() {
    static char alt[64 * 1024];
    stack_t ss = {};
    ss.ss_sp = alt;
    ss.ss_size = sizeof alt;
    sigaltstack(&ss, nullptr);
    struct sigaction sa = {};
    sa.sa_sigaction = on_fault;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGSEGV, &sa, nullptr);
    sigaction(SIGBUS, &sa, nullptr);
    sigaction(SIGILL, &sa, nullptr);
    sigaction(SIGFPE, &sa, nullptr);
}

void rt_log_backtrace(Ctx* c) {
    // The guest stack holds the real return addresses; name the ones that are code.
    const uint64_t w = g_prog && g_prog->bits == 32 ? 4 : 8;
    uint64_t sp = c->rsp;
    RtThread* t = c->thread;
    if (t && sp < t->stack_lo) sp = t->stack_lo;   // overflowed: what is still on the stack
    int shown = 0;
    for (int i = 0; i < 4096 && shown < 24 && t && sp + w <= t->stack_hi; i++, sp += w) {
        uint64_t v = w == 4 ? LD32(sp) : LD64(sp);
        if (g_prog && v >= g_prog->code_lo && v < g_prog->code_hi) {
            const char* n = rt_func_name(v);
            if (n) { rt_log("  #%d 0x%llx %s (at sp+0x%llx)", shown++, (unsigned long long)v, n, (unsigned long long)(sp - c->rsp)); }
        }
    }
}

/* ── dispatch ────────────────────────────────────────────────────────────── */

namespace {
// Open addressing, sized for the program (at least twice its entries) when it
// starts, before another thread can look anything up.
struct Slot { std::atomic<uint64_t> va; RecompFn fn; };
Slot* g_slots;
size_t g_bits, g_mask;
std::mutex g_insert_lock;
// Thunks: guest-callable addresses for host code. A 32-bit program's must be
// inside its address space, so the platform layer may move the range.
uint64_t g_thunk_lo = 0x7e0000000000ull, g_thunk_hi = 0x7f0000000000ull;
std::atomic<uint64_t> g_next_thunk{0x7e0000000000ull};

struct Named { uint64_t va; const char* name; };
Named g_thunk_names[4096];
std::atomic<int> g_thunk_name_count{0};

inline size_t hash(uint64_t va) { return (size_t)((va * 0x9E3779B97F4A7C15ull) >> (64 - g_bits)); }

void insert_locked(uint64_t va, RecompFn fn);

void ensure_table(size_t entries) {
    size_t bits = 16;
    while (((size_t)1 << bits) < entries * 2 + 8192) bits++;
    if (g_slots && bits <= g_bits) return;
    Slot* old = g_slots;
    size_t old_size = old ? g_mask + 1 : 0;
    g_slots = new Slot[(size_t)1 << bits]();
    g_bits = bits;
    g_mask = ((size_t)1 << bits) - 1;
    for (size_t i = 0; i < old_size; i++)
        if (uint64_t va = old[i].va.load(std::memory_order_relaxed)) insert_locked(va, old[i].fn);
    delete[] old;
}

void insert_locked(uint64_t va, RecompFn fn) {
    for (size_t i = hash(va);; i = (i + 1) & g_mask) {
        uint64_t cur = g_slots[i].va.load(std::memory_order_relaxed);
        if (cur == va) { g_slots[i].fn = fn; return; }
        if (cur == 0) {
            g_slots[i].fn = fn;
            g_slots[i].va.store(va, std::memory_order_release);
            return;
        }
    }
}

void insert(uint64_t va, RecompFn fn) {
    std::lock_guard<std::mutex> l(g_insert_lock);
    if (!g_slots) ensure_table(0);
    for (size_t i = hash(va);; i = (i + 1) & g_mask) {
        uint64_t cur = g_slots[i].va.load(std::memory_order_relaxed);
        if (cur == va) { g_slots[i].fn = fn; return; }
        if (cur == 0) {
            g_slots[i].fn = fn;
            g_slots[i].va.store(va, std::memory_order_release);
            return;
        }
    }
}
} // namespace

RecompFn rt_lookup(uint64_t va) {
    if (!g_slots) return nullptr;
    for (size_t i = hash(va);; i = (i + 1) & g_mask) {
        uint64_t cur = g_slots[i].va.load(std::memory_order_acquire);
        if (cur == va) return g_slots[i].fn;
        if (cur == 0) return nullptr;
    }
}

void rt_set_thunk_range(uint64_t lo, uint64_t hi) {
    g_thunk_lo = lo;
    g_thunk_hi = hi;
    g_next_thunk = lo;
}

uint64_t rt_thunk(RecompFn fn, const char* name) {
    uint64_t va = g_next_thunk.fetch_add(16);
    if (va + 16 > g_thunk_hi) rt_fatal(nullptr, "out of thunk addresses (%s)", name);
    insert(va, fn);
    int k = g_thunk_name_count.fetch_add(1);
    if (k < 4096) g_thunk_names[k] = {va, name};
    return va;
}

const char* rt_func_name(uint64_t va) {
    if (va >= g_thunk_lo && va < g_thunk_hi) {
        int n = g_thunk_name_count.load();
        for (int i = 0; i < n && i < 4096; i++) if (g_thunk_names[i].va == va) return g_thunk_names[i].name;
        return "(thunk)";
    }
    // The function containing va: the table is sorted by address.
    if (!g_prog) return nullptr;
    size_t lo = 0, hi = g_prog->func_count;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (g_prog->funcs[mid].va <= va) lo = mid + 1; else hi = mid;
    }
    if (lo == 0) return nullptr;
    return g_prog->names[lo - 1];
}

void rt_dispatch_init() {
    {
        std::lock_guard<std::mutex> l(g_insert_lock);
        ensure_table(g_prog->func_count + g_prog->import_count);
    }
    for (size_t i = 0; i < g_prog->func_count; i++) insert(g_prog->funcs[i].va, g_prog->funcs[i].fn);
    for (size_t i = 0; i < g_prog->import_count; i++) insert(g_prog->imports[i].plt, g_prog->imports[i].fn);
}

/* ── registries: what the runtime and host modules answer, by name ───────── */

struct RtRegistry {
    std::mutex lock;
    std::vector<std::pair<std::string, RecompFn>> entries;
};

RtRegistry* rt_hle_registry() { static RtRegistry r; return &r; }
RtRegistry* rt_replacement_registry() { static RtRegistry r; return &r; }

void rt_registry_add(RtRegistry* r, const char* name, RecompFn fn) {
    std::lock_guard<std::mutex> l(r->lock);
    r->entries.emplace_back(name, fn);
}

RecompFn rt_registry_find(RtRegistry* r, const char* name) {
    std::lock_guard<std::mutex> l(r->lock);
    for (auto& [n, fn] : r->entries) if (n == name) return fn;
    return nullptr;
}

const RecompProgram* g_prog;

void rt_register_program(const RecompProgram* p) { g_prog = p; }

RecompFn rt_original(const char* symbol) {
    for (const RecompReplacement* r = g_prog->replacements; r && r->name; r++)
        if (!strcmp(r->name, symbol)) return r->original;
    return nullptr;
}

/* Binds every import to the runtime's answer for its name, and every replaced
 * function to its registered replacement. */
void rt_bind_imports() {
    int missing = 0;
    for (size_t i = 0; i < g_prog->import_count; i++) {
        const RecompImport& imp = g_prog->imports[i];
        RecompFn fn = rt_registry_find(rt_hle_registry(), imp.name);
        *imp.slot = fn ? fn : imp.missing;
        if (!fn) { missing++; rt_log("import %s: no answer here", imp.name); }
    }
    if (missing) rt_log("%d of the program's %zu imports have no answer here; calling one stops the program", missing, g_prog->import_count);
    for (const RecompReplacement* r = g_prog->replacements; r && r->name; r++) {
        RecompFn fn = rt_registry_find(rt_replacement_registry(), r->name);
        *r->slot = fn ? fn : r->original;
        rt_log("replacement for %s: %s", r->name, fn ? "bound" : "none registered, keeping the original");
    }
}

void rt_call(Ctx* c, uint64_t target) {
    RecompFn fn = rt_lookup(target);
    if (__builtin_expect(fn == nullptr, 0)) {
        if (target == 0) rt_fatal(c, "call through a null function pointer");
        // A Windows program's exception handling jumps into the middle of a
        // function (a catch's continuation, an __except block), the stack
        // already its frame's: the lifted function that resumes there takes it.
        if (g_prog && g_prog->module_count) {
            static std::atomic<int> jumps{0};
            if (jumps.fetch_add(1) < 20) rt_log("non-local jump to 0x%llx, stack 0x%llx", (unsigned long long)target, (unsigned long long)c->rsp);
            throw GuestUnwind{target, c->rsp};
        }
        rt_fatal(c, "call to 0x%llx, which is not the start of any lifted function", (unsigned long long)target);
    }
    fn(c);
}

void rt_bad_jump(Ctx* c, uint64_t at, uint64_t index) {
    rt_fatal(c, "switch at 0x%llx: index %llu is outside its jump table", (unsigned long long)at, (unsigned long long)index);
}
void rt_fell_off(Ctx* c, uint64_t at) { rt_fatal(c, "execution ran off the end of a function at 0x%llx", (unsigned long long)at); }
void rt_trap(Ctx* c, uint64_t at) { rt_fatal(c, "trap instruction at 0x%llx", (unsigned long long)at); }
void rt_divide_error(Ctx* c, uint64_t at) { rt_fatal(c, "division by zero at 0x%llx", (unsigned long long)at); }
void rt_missing_import(Ctx* c, const char* name) { rt_fatal(c, "the program called %s, which the runtime does not provide", name); }
void rt_unimpl(Ctx* c, uint64_t at) { rt_fatal(c, "instruction at 0x%llx has no lifted semantics", (unsigned long long)at); }
void rt_fatal_resume(Ctx* c, uint64_t target) { rt_fatal(c, "resume at 0x%llx, which is no resume point", (unsigned long long)target); }

#ifdef RECOMP_TRACE
void rt_trace_enter(Ctx* c, uint64_t va) {
    c->cur_fn = va;
    rt_log("> %s", rt_func_name(va));
}
#endif

void rt_trace_in(Ctx* c, const char* name) {
    rt_log("> %s(%llx, %llx, %llx, %llx, %llx, %llx) xmm0=%g", name, (unsigned long long)c->rdi,
           (unsigned long long)c->rsi, (unsigned long long)c->rdx, (unsigned long long)c->rcx,
           (unsigned long long)c->r8, (unsigned long long)c->r9, (double)c->xmm[0].f32[0]);
}

void rt_trace_out(Ctx* c, const char* name) {
    rt_log("< %s = %llx (%lld) xmm0=%g", name, (unsigned long long)c->rax, (long long)c->rax, (double)c->xmm[0].f32[0]);
}

/* ── string instructions ─────────────────────────────────────────────────── */

void rt_movs(Ctx* c, int size, int rep) {
    uint64_t n = rep ? c->rcx : 1, bytes = n * (uint64_t)size;
    uint8_t* d = (uint8_t*)PTR(c->rdi);
    const uint8_t* s = (const uint8_t*)PTR(c->rsi);
    if (d + bytes <= s || s + bytes <= d) memcpy(d, s, bytes);
    else for (uint64_t i = 0; i < bytes; i++) d[i] = s[i];   // forward, as the CPU copies
    c->rsi += bytes;
    c->rdi += bytes;
    if (rep) c->rcx = 0;
}

void rt_stos(Ctx* c, int size, int rep) {
    uint64_t n = rep ? c->rcx : 1;
    uint8_t* d = (uint8_t*)PTR(c->rdi);
    if (size == 1) memset(d, (int)(uint8_t)c->rax, n);
    else for (uint64_t i = 0; i < n; i++) memcpy(d + i * size, &c->rax, size);
    c->rdi += n * (uint64_t)size;
    if (rep) c->rcx = 0;
}

void rt_movs_down(Ctx* c, int size, int rep) {
    uint64_t n = rep ? c->rcx : 1;
    for (uint64_t i = 0; i < n; i++) {
        uint8_t v[8];
        memcpy(v, PTR(c->rsi), size);
        memcpy(PTR(c->rdi), v, size);
        c->rsi -= size;
        c->rdi -= size;
    }
    if (rep) c->rcx = 0;
}

void rt_stos_down(Ctx* c, int size, int rep) {
    uint64_t n = rep ? c->rcx : 1;
    for (uint64_t i = 0; i < n; i++) {
        memcpy(PTR(c->rdi), &c->rax, size);
        c->rdi -= size;
    }
    if (rep) c->rcx = 0;
}

int rt_repe_cmpsb(Ctx* c, uint8_t* a, uint8_t* b) {
    if (c->rcx == 0) return 0;
    do {
        *a = LD8(c->rsi++);
        *b = LD8(c->rdi++);
        c->rcx--;
    } while (*a == *b && c->rcx != 0);
    return 1;
}

int rt_repne_scasb(Ctx* c, uint8_t* a, uint8_t* b) {
    if (c->rcx == 0) return 0;
    *a = (uint8_t)c->rax;
    do {
        *b = LD8(c->rdi++);
        c->rcx--;
    } while (*a != *b && c->rcx != 0);
    return 1;
}

/* ── processor identification ─────────────────────────────────────────────── */

void rt_cpuid(Ctx* c) {
    uint32_t leaf = (uint32_t)c->rax, a = 0, b = 0, cc = 0, d = 0;
    switch (leaf) {
    case 0:              // highest leaf, "GenuineIntel"
        a = 1; b = 0x756e6547; d = 0x49656e69; cc = 0x6c65746e;
        break;
    case 1:              // family 6; FPU TSC CX8 CMOV MMX FXSR SSE SSE2
        a = 0x000006f6;
        d = (1u << 0) | (1u << 4) | (1u << 8) | (1u << 15) | (1u << 23) | (1u << 24) | (1u << 25) | (1u << 26);
        break;
    case 0x80000000u:    // extended leaves: the brand string's only
        a = 0x80000004u;
        break;
    case 0x80000002u: case 0x80000003u: case 0x80000004u: {
        static const char brand[48] = "x86 recompiled";
        uint32_t w[4];
        memcpy(w, brand + 16 * (leaf - 0x80000002u), 16);
        a = w[0]; b = w[1]; cc = w[2]; d = w[3];
        break;
    }
    }
    c->rax = a; c->rbx = b; c->rcx = cc; c->rdx = d;
}

void rt_rdtsc(Ctx* c) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    uint64_t t = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
    c->rax = (uint32_t)t;
    c->rdx = (uint32_t)(t >> 32);
}

/* ── x87 ─────────────────────────────────────────────────────────────────── */

double rt_ld80(uint64_t a) {
    uint64_t mant = LD64(a);
    uint16_t se = LD16(a + 8);
    int sign = se >> 15, exp = se & 0x7fff;
    double v;
    if (exp == 0 && mant == 0) v = 0.0;
    else if (exp == 0x7fff) v = (mant << 1) ? __builtin_nan("") : __builtin_inf();
    else v = __builtin_ldexp((double)mant, exp - 16383 - 63);
    return sign ? -v : v;
}

void rt_st80(uint64_t a, double v) {
    uint16_t sign = __builtin_signbit(v) ? 0x8000 : 0;
    uint64_t mant;
    uint16_t exp;
    if (v != v) { mant = 0xC000000000000000ull; exp = 0x7fff; }
    else if (__builtin_isinf(v)) { mant = 0x8000000000000000ull; exp = 0x7fff; }
    else if (v == 0) { mant = 0; exp = 0; }
    else {
        int e;
        double m = __builtin_frexp(__builtin_fabs(v), &e);      // m in [0.5, 1)
        mant = (uint64_t)__builtin_ldexp(m, 64);
        exp = (uint16_t)(e - 1 + 16383);
    }
    ST64(a, mant);
    ST16(a + 8, (uint16_t)(sign | exp));
}

static uint64_t x87_int(double v, int size) {
    double lim = size == 2 ? 32768.0 : size == 4 ? 2147483648.0 : 9223372036854775808.0;
    if (!(v >= -lim && v < lim)) return size == 2 ? 0x8000 : size == 4 ? 0x80000000u : 0x8000000000000000ull;
    return (uint64_t)(int64_t)v;
}

uint64_t x87_round(Ctx* c, double v, int size) {
    switch ((c->fcw >> 10) & 3) {
    case 0: v = __builtin_rint(v); break;
    case 1: v = __builtin_floor(v); break;
    case 2: v = __builtin_ceil(v); break;
    default: v = __builtin_trunc(v); break;
    }
    return x87_int(v, size);
}

uint64_t x87_trunc(Ctx*, double v, int size) { return x87_int(__builtin_trunc(v), size); }

/* ── guest threads ───────────────────────────────────────────────────────── */

static thread_local Ctx* tl_ctx;
static Ctx* g_ctxs[512];             // every thread that has run guest code, for reports
static std::atomic<int> g_nctx{0};
Ctx* rt_current() { return tl_ctx; }
void rt_set_current(Ctx* c) {
    tl_ctx = c;
    int n = std::min(g_nctx.load(), 512);
    for (int i = 0; i < n; i++)
        if (g_ctxs[i] == c) return;
    int i = g_nctx.fetch_add(1);
    if (i < 512) g_ctxs[i] = c;
}

void rt_log_threads() {
    int n = std::min(g_nctx.load(), 512);
    rt_log("threads: %d", n);
    for (int i = 0; i < n; i++) {
        Ctx* c = g_ctxs[i];
        if (!c) continue;
        rt_log("thread %d: last entered %s (0x%llx), rsp 0x%llx", i, rt_func_name(c->cur_fn), (unsigned long long)c->cur_fn,
               (unsigned long long)c->rsp);
        rt_log_backtrace(c);
    }
}
