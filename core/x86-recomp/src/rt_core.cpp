// rt_core.cpp -- loading the program, dispatching calls, guest threads.

#include "rt.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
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

RtImage g_image;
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
               c->rsp ? (unsigned long long)LD64(c->rsp) : 0ull);
        rt_log("  rax=%llx rbx=%llx rcx=%llx rdx=%llx rsi=%llx rdi=%llx rbp=%llx",
               (unsigned long long)c->rax, (unsigned long long)c->rbx, (unsigned long long)c->rcx,
               (unsigned long long)c->rdx, (unsigned long long)c->rsi, (unsigned long long)c->rdi,
               (unsigned long long)c->rbp);
        // The guest stack holds the real return addresses; name the ones that are code.
        uint64_t sp = c->rsp;
        RtThread* t = c->thread;
        int shown = 0;
        for (int i = 0; i < 4096 && shown < 24 && t && sp + 8 <= t->stack_hi; i++, sp += 8) {
            uint64_t v = LD64(sp);
            if (g_prog && v >= g_prog->code_lo && v < g_prog->code_hi) {
                const char* n = rt_func_name(v);
                if (n) { rt_log("  #%d 0x%llx %s", shown++, (unsigned long long)v, n); }
            }
        }
    }
    abort();
}

/* ── the image ───────────────────────────────────────────────────────────── */

struct Elf64Ehdr { uint8_t ident[16]; uint16_t type, machine; uint32_t version; uint64_t entry, phoff, shoff;
                   uint32_t flags; uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx; };
struct Elf64Phdr { uint32_t type, flags; uint64_t offset, vaddr, paddr, filesz, memsz, align; };

bool rt_load_image(const char* path) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) { rt_log("cannot open %s: %s", path, strerror(errno)); return false; }
    Elf64Ehdr eh;
    if (pread(fd, &eh, sizeof eh, 0) != (ssize_t)sizeof eh || memcmp(eh.ident, "\177ELF", 4) != 0 || eh.machine != 62) {
        rt_log("%s is not an x86-64 ELF", path);
        close(fd);
        return false;
    }
    Elf64Phdr ph[32];
    if (eh.phnum > 32 || pread(fd, ph, sizeof(Elf64Phdr) * eh.phnum, eh.phoff) != (ssize_t)(sizeof(Elf64Phdr) * eh.phnum)) {
        rt_log("%s: bad program headers", path);
        close(fd);
        return false;
    }
    uint64_t page = (uint64_t)sysconf(_SC_PAGESIZE);
    g_image.lo = ~0ull;
    g_image.hi = 0;
    // Map the union of the loadable segments' pages once, read-write: the
    // lifted code never executes guest bytes, so nothing here needs exec.
    for (int i = 0; i < eh.phnum; i++) {
        if (ph[i].type != 1) continue;
        uint64_t lo = ph[i].vaddr & ~(page - 1), hi = (ph[i].vaddr + ph[i].memsz + page - 1) & ~(page - 1);
        if (lo < g_image.lo) g_image.lo = lo;
        if (hi > g_image.hi) g_image.hi = hi;
    }
    for (int i = 0; i < eh.phnum; i++) {
        if (ph[i].type != 1) continue;
        uint64_t lo = ph[i].vaddr & ~(page - 1), hi = (ph[i].vaddr + ph[i].memsz + page - 1) & ~(page - 1);
        for (uint64_t p = lo; p < hi; p += page) {
            void* want = (void*)(uintptr_t)p;
            // Skip pages a previous segment already mapped (segments may share a page).
            unsigned char vec;
            if (mincore(want, page, &vec) == 0) continue;
            void* got = mmap(want, page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
            if (got != want) {
                rt_log("cannot map the program at 0x%llx (%s): the address is taken",
                       (unsigned long long)p, got == MAP_FAILED ? strerror(errno) : "elsewhere");
                close(fd);
                return false;
            }
        }
        if (ph[i].filesz && pread(fd, (void*)(uintptr_t)ph[i].vaddr, ph[i].filesz, ph[i].offset) != (ssize_t)ph[i].filesz) {
            rt_log("%s: short read of segment %d", path, i);
            close(fd);
            return false;
        }
    }
    for (int i = 0; i < eh.phnum; i++) {
        if (ph[i].type == 6) { g_image.phdr = ph[i].vaddr; g_image.phnum = eh.phnum; }        // PT_PHDR
        if (ph[i].type == 7) {                                                                   // PT_TLS
            g_image.tls_image = ph[i].vaddr; g_image.tls_filesz = ph[i].filesz;
            g_image.tls_memsz = ph[i].memsz; g_image.tls_align = ph[i].align ? ph[i].align : 1;
        }
        if (ph[i].type == 4) {                                                                   // PT_NOTE: the build id
            char note[256];
            uint64_t n = ph[i].filesz < sizeof note ? ph[i].filesz : sizeof note;
            memcpy(note, (void*)(uintptr_t)ph[i].vaddr, n);
            for (uint64_t o = 0; o + 12 <= n;) {
                uint32_t namesz, descsz, type;
                memcpy(&namesz, note + o, 4); memcpy(&descsz, note + o + 4, 4); memcpy(&type, note + o + 8, 4);
                uint64_t desc = o + 12 + ((namesz + 3) & ~3u);
                if (type == 3 && desc + descsz <= n) {
                    char hex[129] = {0};
                    for (uint32_t k = 0; k < descsz && k < 64; k++) snprintf(hex + 2 * k, 3, "%02x", (unsigned char)note[desc + k]);
                    if (strcmp(hex, g_prog->build_id) != 0) {
                        rt_log("%s has build id %s but the code was lifted from %s", path, hex, g_prog->build_id);
                        close(fd);
                        return false;
                    }
                }
                o = desc + ((descsz + 3) & ~3u);
            }
        }
    }
    if (!g_image.phdr) { g_image.phdr = g_image.lo + eh.phoff; g_image.phnum = eh.phnum; }
    close(fd);
    g_image.path = path;
    rt_log("mapped %s at 0x%llx-0x%llx", path, (unsigned long long)g_image.lo, (unsigned long long)g_image.hi);
    return true;
}

void rt_apply_relocs() {
    for (size_t i = 0; i < g_prog->reloc_count; i++) {
        const RecompReloc& r = g_prog->relocs[i];
        switch (r.type) {
        case 6: { // R_X86_64_GLOB_DAT
            uint64_t v = r.value ? r.value : hle_data_symbol(r.name);
            if (!v && strcmp(r.name, "__gmon_start__") != 0) rt_log("relocation: nothing defines %s", r.name);
            ST64(r.addr, v);
            break;
        }
        case 5: // R_X86_64_COPY
            if (!hle_copy_symbol(r.name, r.addr, r.size)) rt_log("relocation: cannot provide copied object %s", r.name);
            break;
        case 1: // R_X86_64_64
            ST64(r.addr, r.value ? r.value : hle_data_symbol(r.name));
            break;
        default:
            rt_log("relocation: type %u for %s at 0x%llx not handled", r.type, r.name, (unsigned long long)r.addr);
        }
    }
}

/* ── dispatch ────────────────────────────────────────────────────────────── */

namespace {
constexpr size_t kSlots = 1 << 16;
struct Slot { std::atomic<uint64_t> va; RecompFn fn; };
Slot g_slots[kSlots];
std::mutex g_insert_lock;
std::atomic<uint64_t> g_next_thunk{0x7e0000000000ull};

struct Named { uint64_t va; const char* name; };
Named g_thunk_names[4096];
std::atomic<int> g_thunk_name_count{0};

inline size_t hash(uint64_t va) { return (size_t)((va * 0x9E3779B97F4A7C15ull) >> 48) & (kSlots - 1); }

void insert(uint64_t va, RecompFn fn) {
    std::lock_guard<std::mutex> l(g_insert_lock);
    for (size_t i = hash(va);; i = (i + 1) & (kSlots - 1)) {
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
    for (size_t i = hash(va);; i = (i + 1) & (kSlots - 1)) {
        uint64_t cur = g_slots[i].va.load(std::memory_order_acquire);
        if (cur == va) return g_slots[i].fn;
        if (cur == 0) return nullptr;
    }
}

uint64_t rt_thunk(RecompFn fn, const char* name) {
    uint64_t va = g_next_thunk.fetch_add(16);
    insert(va, fn);
    int k = g_thunk_name_count.fetch_add(1);
    if (k < 4096) g_thunk_names[k] = {va, name};
    return va;
}

const char* rt_func_name(uint64_t va) {
    if (va >= 0x7e0000000000ull) {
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

static void dispatch_init() {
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
static void bind() {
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

/* ── setjmp/longjmp ───────────────────────────────────────────────────────
 * The jmp_buf (in guest memory) keeps the callee-saved registers, the stack
 * pointer after setjmp returns, and the address it returns to. longjmp
 * restores them and unwinds the host stack to the lifted function that
 * called setjmp, which resumes at that address with rax = the value. */

static void save_jmp(Ctx* c, uint64_t env) {
    ST64(env + 0, c->rbx); ST64(env + 8, c->rbp); ST64(env + 16, c->r12);
    ST64(env + 24, c->r13); ST64(env + 32, c->r14); ST64(env + 40, c->r15);
    ST64(env + 48, c->rsp + 8);        // after the return
    ST64(env + 56, LD64(c->rsp));      // the return address
}

RECOMP_NORETURN static void do_longjmp(Ctx* c, uint64_t env, int val) {
    c->rbx = LD64(env + 0); c->rbp = LD64(env + 8); c->r12 = LD64(env + 16);
    c->r13 = LD64(env + 24); c->r14 = LD64(env + 32); c->r15 = LD64(env + 40);
    c->rsp = LD64(env + 48);
    c->rax = (uint32_t)(val ? val : 1);
    throw GuestUnwind{LD64(env + 56), c->rsp};
}

HLE(_setjmp) { save_jmp(c, c->rdi); c->rax = 0; }
HLE(setjmp) { save_jmp(c, c->rdi); c->rax = 0; }
HLE(__sigsetjmp) { save_jmp(c, c->rdi); c->rax = 0; }
HLE(longjmp) { do_longjmp(c, c->rdi, (int)c->rsi); }
HLE(__longjmp_chk) { do_longjmp(c, c->rdi, (int)c->rsi); }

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
Ctx* rt_current() { return tl_ctx; }
void rt_set_current(Ctx* c) { tl_ctx = c; }

Ctx* rt_ctx_create(size_t stack_size) {
    RtThread* t = new RtThread();
    memset(&t->ctx, 0, sizeof t->ctx);
    if (stack_size < (64u << 10)) stack_size = 64u << 10;
    void* stk = mmap(nullptr, stack_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (stk == MAP_FAILED) rt_fatal(nullptr, "cannot allocate a %zu byte guest stack", stack_size);
    t->stack_lo = (uint64_t)(uintptr_t)stk;
    t->stack_hi = t->stack_lo + stack_size;

    // x86-64 TLS (variant II): the thread pointer (fs) points at the TCB, and
    // the program's TLS block sits immediately below it. The TCB's first word
    // points to itself, and the stack-protector canary lives at fs:0x28.
    uint64_t align = g_image.tls_align > 64 ? g_image.tls_align : 64;
    uint64_t tls = (g_image.tls_memsz + align - 1) & ~(align - 1);
    size_t total = tls + 0x200 + align;
    uint8_t* block = (uint8_t*)calloc(1, total);
    uint64_t tcb = ((uint64_t)(uintptr_t)block + tls + align - 1) & ~(align - 1);
    if (g_image.tls_filesz) memcpy((void*)(uintptr_t)(tcb - tls), (void*)(uintptr_t)g_image.tls_image, g_image.tls_filesz);
    ST64(tcb + 0x00, tcb);
    ST64(tcb + 0x10, tcb);
    uint64_t canary;
    arc4random_buf(&canary, sizeof canary);
    canary &= ~0xffull;                       // glibc keeps the low byte zero
    ST64(tcb + 0x28, canary);
    ST64(tcb + 0x30, 0);
    t->tls_alloc = block;

    Ctx* c = &t->ctx;
    c->thread = t;
    c->fs_base = tcb;
    c->rsp = (t->stack_hi - 64) & ~15ull;
    c->mxcsr = 0x1f80;
    c->fcw = 0x037f;
    return c;
}

void rt_ctx_destroy(Ctx* c) {
    RtThread* t = c->thread;
    munmap((void*)(uintptr_t)t->stack_lo, t->stack_hi - t->stack_lo);
    free(t->tls_alloc);
    delete t;
}

static constexpr uint64_t kReturnSentinel = 0x7dfffffffff0ull;

uint64_t rt_guest_call(Ctx* c, uint64_t fn, int n, const uint64_t* args) {
    // A callback runs below the caller's frame on the same guest stack, and
    // leaves the registers the caller's own call may still read as they were.
    uint64_t saved[9] = {c->rdi, c->rsi, c->rdx, c->rcx, c->r8, c->r9, c->r10, c->r11, c->cur_fn};
    uint64_t* regs[6] = {&c->rdi, &c->rsi, &c->rdx, &c->rcx, &c->r8, &c->r9};
    for (int i = 0; i < n && i < 6; i++) *regs[i] = args[i];
    c->rax = 0;
    uint64_t sp = c->rsp;
    c->rsp = (sp - 8) & ~15ull;   // the callee sees a 16-byte aligned stack before the push
    uint64_t base = c->rsp;
    c->rsp -= 8;
    ST64(c->rsp, kReturnSentinel);
    rt_call(c, fn);
    if (c->rsp != base) rt_fatal(c, "guest callback 0x%llx returned with an unbalanced stack", (unsigned long long)fn);
    c->rsp = sp;
    c->rdi = saved[0]; c->rsi = saved[1]; c->rdx = saved[2]; c->rcx = saved[3];
    c->r8 = saved[4]; c->r9 = saved[5]; c->r10 = saved[6]; c->r11 = saved[7]; c->cur_fn = saved[8];
    return c->rax;
}

/* ── start ───────────────────────────────────────────────────────────────── */

void rt_start(int argc, char** argv, char** envp) {
    if (!g_prog) rt_fatal(nullptr, "no lifted program was loaded");
    dispatch_init();
    bind();
    hle_init();
    rt_apply_relocs();
    // What any Linux desktop session has: the emulated X server is display :0,
    // and the home directory has the XDG base directories, which programs
    // create their own folders inside without creating the parents.
    setenv("DISPLAY", ":0", 0);
    if (const char* home = getenv("HOME")) {
        static const char* const dirs[] = {"", "/.local", "/.local/share", "/.config", "/.cache"};
        for (const char* d : dirs) {
            char path[4096];
            snprintf(path, sizeof path, "%s%s", home, d);
            mkdir(path, 0700);
        }
    }
    envp = environ;
    Ctx* c = rt_ctx_create(16u << 20);
    rt_set_current(c);

    // The initial stack, as the kernel builds it: argc, argv, envp, auxv.
    int envc = 0;
    while (envp && envp[envc]) envc++;
    static uint8_t random_bytes[16];
    arc4random_buf(random_bytes, sizeof random_bytes);
    uint64_t words = 1 + (uint64_t)argc + 1 + (uint64_t)envc + 1 + 6;
    uint64_t sp = (c->rsp - words * 8) & ~15ull;
    c->rsp = sp;
    uint64_t p = sp;
    ST64(p, (uint64_t)argc); p += 8;
    for (int i = 0; i < argc; i++) { ST64(p, (uint64_t)(uintptr_t)argv[i]); p += 8; }
    ST64(p, 0); p += 8;
    for (int i = 0; i < envc; i++) { ST64(p, (uint64_t)(uintptr_t)envp[i]); p += 8; }
    ST64(p, 0); p += 8;
    ST64(p, 6); ST64(p + 8, (uint64_t)sysconf(_SC_PAGESIZE)); p += 16;            // AT_PAGESZ
    ST64(p, 25); ST64(p + 8, (uint64_t)(uintptr_t)random_bytes); p += 16;         // AT_RANDOM
    ST64(p, 0); ST64(p + 8, 0);                                                   // AT_NULL
    c->rdx = 0;   // no rtld_fini

    rt_log("starting the program at 0x%llx", (unsigned long long)g_prog->entry);
    RecompFn entry = rt_lookup(g_prog->entry);
    if (!entry) rt_fatal(c, "the entry point 0x%llx was not lifted", (unsigned long long)g_prog->entry);
    entry(c);
    rt_fatal(c, "the program's entry point returned");
}
