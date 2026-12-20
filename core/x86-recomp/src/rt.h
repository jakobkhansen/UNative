// rt.h -- the recomp runtime's internal interface (not seen by lifted code).

#pragma once

#include "recomp.h"

#include <stdarg.h>
#include <stdio.h>

struct RtThread {
    Ctx ctx;
    uint64_t stack_lo, stack_hi;
    void* tls_alloc;
};

/* Integer arguments of the call being answered (System V AMD64), and the
 * stack arguments after them: the return address is at [rsp]. */
#define A0 (c->rdi)
#define A1 (c->rsi)
#define A2 (c->rdx)
#define A3 (c->rcx)
#define A4 (c->r8)
#define A5 (c->r9)
#define STK(n) LD64(c->rsp + 8 + 8 * (n))
#define PTR(x) ((void*)(uintptr_t)(x))
#define CSTR(x) ((const char*)(uintptr_t)(x))
#define RET(v) (c->rax = (uint64_t)(v))
#define RETF(v) (c->xmm[0].f32[0] = (float)(v))
#define RETD(v) (c->xmm[0].f64[0] = (double)(v))
#define F0 (c->xmm[0].f32[0])
#define F1 (c->xmm[1].f32[0])
#define D0 (c->xmm[0].f64[0])
#define D1 (c->xmm[1].f64[0])

#define HLE(name) \
    static void hle_##name(Ctx* c); \
    static RtRegistration reg_hle_##name(rt_hle_registry(), #name, hle_##name); \
    static void hle_##name(Ctx* c)

/* A replacement for a lifted function, bound to the functions a replacement
 * manifest names (see tools/x86-recomp). It is entered as the function would
 * be -- return address on the guest stack -- and pops it, or tail-calls the
 * original (rt_original), which does. */
#define REPLACEMENT(cname, symbol) \
    static void rp_##cname(Ctx* c); \
    static RtRegistration reg_rp_##cname(rt_replacement_registry(), symbol, rp_##cname); \
    static void rp_##cname(Ctx* c)

struct RtRegistry;
RtRegistry* rt_hle_registry();
RtRegistry* rt_replacement_registry();
void rt_registry_add(RtRegistry* r, const char* name, RecompFn fn);
RecompFn rt_registry_find(RtRegistry* r, const char* name);
struct RtRegistration {
    RtRegistration(RtRegistry* r, const char* name, RecompFn fn) { rt_registry_add(r, name, fn); }
};

/* The lifted original of a replaced function, by symbol name. */
RecompFn rt_original(const char* symbol);
/* The program, as registered. */
extern const RecompProgram* g_prog;

/* Logging: logcat on Android, stderr elsewhere, and the log file if one is open. */
void rt_log(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
RECOMP_NORETURN void rt_fatal(Ctx* c, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
void rt_set_log_file(const char* path);

/* Dispatch: the host function for a guest code address. */
RecompFn rt_lookup(uint64_t va);
/* A guest-callable address for host code (a vtable slot, a GL entry point). */
uint64_t rt_thunk(RecompFn fn, const char* name);
const char* rt_func_name(uint64_t va);

/* Guest threads. */
Ctx* rt_ctx_create(size_t stack_size);
void rt_ctx_destroy(Ctx* c);
Ctx* rt_current();
void rt_set_current(Ctx* c);

/* Calls a guest function from host code with up to six integer arguments. */
uint64_t rt_guest_call(Ctx* c, uint64_t fn, int n, const uint64_t* args);
static inline uint64_t rt_guest_call0(Ctx* c, uint64_t fn) { return rt_guest_call(c, fn, 0, nullptr); }
static inline uint64_t rt_guest_call1(Ctx* c, uint64_t fn, uint64_t a) { return rt_guest_call(c, fn, 1, &a); }
static inline uint64_t rt_guest_call2(Ctx* c, uint64_t fn, uint64_t a, uint64_t b) { uint64_t v[2] = {a, b}; return rt_guest_call(c, fn, 2, v); }
static inline uint64_t rt_guest_call3(Ctx* c, uint64_t fn, uint64_t a, uint64_t b, uint64_t d) { uint64_t v[3] = {a, b, d}; return rt_guest_call(c, fn, 3, v); }

/* The program image, as the loader mapped it. */
struct RtImage {
    uint64_t lo, hi;               // mapped range
    uint64_t phdr, phnum;          // program headers, in guest memory
    uint64_t tls_image, tls_filesz, tls_memsz, tls_align;
    const char* path;
};
extern RtImage g_image;

bool rt_load_image(const char* path);
void rt_apply_relocs();
RECOMP_NORETURN void rt_start(int argc, char** argv, char** envp);

/* Configuration the host sets before rt_start. */
struct RtConfig {
    const char* exe_path;          // what /proc/self/exe reports to the guest
    const char* cwd;
};
extern RtConfig g_config;

/* Data objects the program expects a shared library to define (stdin,
 * C++ ABI vtables...): returns the address to use, or 0. */
uint64_t hle_data_symbol(const char* name);
/* Fills an object the program copied out of a shared library (R_X86_64_COPY). */
bool hle_copy_symbol(const char* name, uint64_t addr, uint64_t size);
void hle_init();
