// recomp.h -- what code lifted by tools/x64-recomp compiles against.
//
// The guest is an x86-64 Linux program whose machine code has been
// translated to C++ ahead of time. Its memory is the host's own: the image is
// mapped at the addresses it was linked for and its heap comes from the
// host's malloc, so a guest pointer is a host pointer (both are LP64 and
// little-endian). What the guest has that the host does not is its register
// file, which lives in a Ctx, one per guest thread.
//
// Everything here is generic: nothing names a game.

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define RECOMP_INLINE static inline __attribute__((always_inline))
#define RECOMP_NORETURN __attribute__((noreturn))

union Xmm {
    uint8_t u8[16];
    int8_t i8[16];
    uint16_t u16[8];
    int16_t i16[8];
    uint32_t u32[4];
    int32_t i32[4];
    uint64_t u64[2];
    int64_t i64[2];
    float f32[4];
    double f64[2];
};

struct RtThread;

struct Ctx {
    uint64_t rax, rcx, rdx, rbx, rsp, rbp, rsi, rdi;
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
    alignas(16) Xmm xmm[16];
    uint64_t fs_base;
    uint32_t mxcsr;
    uint16_t fcw;
    uint32_t ftop;
    double st[8];
    /* Runtime-private from here on. */
    uint64_t cur_fn;          // the lifted function last entered, for crash reports
    RtThread* thread;
};

typedef void (*RecompFn)(Ctx*);

struct RecompFunc { uint64_t va; RecompFn fn; };
/* An import: its PLT stub (what the program calls), the slot its stub calls
 * through (bound by name at start), and what the slot holds when nothing
 * answers the name. */
struct RecompImport { uint64_t plt, got; const char* name; RecompFn fn; RecompFn* slot; RecompFn missing; };
struct RecompReloc { uint64_t addr; uint32_t type; uint64_t value; uint64_t size; const char* name; };
/* A function the program's callers reach through [slot]: bound by name to a
 * registered replacement, or to the lifted original. */
struct RecompReplacement { const char* name; uint64_t va; RecompFn* slot; RecompFn original; };

/* Everything the lifter knows about the program, registered by the library
 * holding its lifted code when it is loaded. */
struct RecompProgram {
    const RecompFunc* funcs;
    const char* const* names;
    size_t func_count;
    const RecompImport* imports;
    size_t import_count;
    const RecompReloc* relocs;
    size_t reloc_count;
    const uint64_t* landing_pads;
    const RecompReplacement* replacements;
    uint64_t entry;
    const char* build_id;
    uint64_t code_lo, code_hi;
};
void rt_register_program(const RecompProgram* p);

/* Thrown to leave guest frames for a resume point further up the guest
 * stack (a longjmp): caught by the lifted function whose frame [rsp] is in
 * and which has [target] as a resume point. */
struct GuestUnwind { uint64_t target, rsp; };
RECOMP_NORETURN void rt_fatal_resume(Ctx* c, uint64_t target);

/* ── guest memory ─────────────────────────────────────────────────────────
 * Unaligned access is legal on x86, so every access goes through memcpy,
 * which clang turns into a single load or store on arm64. */

template <typename T>
RECOMP_INLINE T rd(uint64_t a) { T v; __builtin_memcpy(&v, (const void*)(uintptr_t)a, sizeof v); return v; }
template <typename T>
RECOMP_INLINE void wr(uint64_t a, T v) { __builtin_memcpy((void*)(uintptr_t)a, &v, sizeof v); }

#define LD8(a) rd<uint8_t>(a)
#define LD16(a) rd<uint16_t>(a)
#define LD32(a) rd<uint32_t>(a)
#define LD64(a) rd<uint64_t>(a)
#define LDF(a) rd<float>(a)
#define LDD(a) rd<double>(a)
#define LDX(a) rd<Xmm>(a)
#define ST8(a, v) wr<uint8_t>((a), (v))
#define ST16(a, v) wr<uint16_t>((a), (v))
#define ST32(a, v) wr<uint32_t>((a), (v))
#define ST64(a, v) wr<uint64_t>((a), (v))
#define STF(a, v) wr<float>((a), (v))
#define STD(a, v) wr<double>((a), (v))
#define STX(a, v) wr<Xmm>((a), (v))

/* ── flags ────────────────────────────────────────────────────────────────
 * cf/zf/sf/of/pf are locals of every lifted function; these write them.
 * a, b and r are of the operation's unsigned type; ST is its signed type. */

#define PF8(r) ((uint8_t)!__builtin_parity((unsigned)(uint8_t)(r)))
#define FL_LOGIC(ST, r) do { cf = 0; of = 0; zf = (r) == 0; sf = (ST)(r) < 0; pf = PF8(r); } while (0)
#define FL_ADD(ST, a, b, r) do { cf = (r) < (a); zf = (r) == 0; sf = (ST)(r) < 0; \
    of = (ST)(((a) ^ (r)) & ((b) ^ (r))) < 0; pf = PF8(r); } while (0)
#define FL_SUB(ST, a, b, r) do { cf = (a) < (b); zf = (r) == 0; sf = (ST)(r) < 0; \
    of = (ST)(((a) ^ (b)) & ((a) ^ (r))) < 0; pf = PF8(r); } while (0)
/* ucomiss/comisd/fucomi: unordered sets all three. */
#define FL_FCMP(a, b) do { if ((a) != (a) || (b) != (b)) { zf = pf = cf = 1; } \
    else { zf = (a) == (b); cf = (a) < (b); pf = 0; } of = sf = 0; } while (0)

template <typename F>
RECOMP_INLINE bool fcmp_pred(F a, F b, uint64_t p) {
    bool un = a != a || b != b;
    switch (p & 7) {
    case 0: return !un && a == b;
    case 1: return !un && a < b;
    case 2: return !un && a <= b;
    case 3: return un;
    case 4: return un || a != b;
    case 5: return un || !(a < b);
    case 6: return un || !(a <= b);
    default: return !un;
    }
}
#define FCMP_PRED(a, b, p) fcmp_pred((a), (b), (p))

/* ── conversions with x86's answers ───────────────────────────────────────
 * Out of range or NaN gives the "integer indefinite" value, not C's UB nor
 * arm64's saturation. */

RECOMP_INLINE uint32_t cvtt32(double v) {
    if (!(v > -2147483649.0 && v < 2147483648.0)) return 0x80000000u;
    return (uint32_t)(int32_t)v;
}
RECOMP_INLINE uint64_t cvtt64(double v) {
    if (!(v >= -9223372036854775808.0 && v < 9223372036854775808.0)) return 0x8000000000000000ull;
    return (uint64_t)(int64_t)v;
}
RECOMP_INLINE uint32_t cvtr32(double v) { return cvtt32(__builtin_rint(v)); }
RECOMP_INLINE uint64_t cvtr64(double v) { return cvtt64(__builtin_rint(v)); }

RECOMP_INLINE uint8_t SATU8(int16_t v) { return v < 0 ? 0 : v > 255 ? 255 : (uint8_t)v; }
RECOMP_INLINE int8_t SATI8(int16_t v) { return v < -128 ? -128 : v > 127 ? 127 : (int8_t)v; }
RECOMP_INLINE int16_t SATI16(int32_t v) { return v < -32768 ? -32768 : v > 32767 ? 32767 : (int16_t)v; }

/* ── x87, on host doubles (only long-double library code uses it) ───────── */

#define X87(c, i) ((c)->st[((c)->ftop + (i)) & 7])
RECOMP_INLINE void x87_push(Ctx* c, double v) { c->ftop = (c->ftop - 1) & 7; c->st[c->ftop] = v; }
RECOMP_INLINE void x87_pop(Ctx* c) { c->ftop = (c->ftop + 1) & 7; }
double rt_ld80(uint64_t a);
void rt_st80(uint64_t a, double v);
uint64_t x87_round(Ctx* c, double v, int size);
uint64_t x87_trunc(Ctx* c, double v, int size);

/* ── the runtime's side of the contract ─────────────────────────────────── */

void rt_call(Ctx* c, uint64_t target);
RECOMP_NORETURN void rt_bad_jump(Ctx* c, uint64_t at, uint64_t index);
RECOMP_NORETURN void rt_fell_off(Ctx* c, uint64_t at);
RECOMP_NORETURN void rt_trap(Ctx* c, uint64_t at);
RECOMP_NORETURN void rt_divide_error(Ctx* c, uint64_t at);
RECOMP_NORETURN void rt_missing_import(Ctx* c, const char* name);
RECOMP_NORETURN void rt_unimpl(Ctx* c, uint64_t at);
void rt_movs(Ctx* c, int size, int rep);
void rt_stos(Ctx* c, int size, int rep);
int rt_repe_cmpsb(Ctx* c, uint8_t* a, uint8_t* b);
int rt_repne_scasb(Ctx* c, uint8_t* a, uint8_t* b);

#define UNIMPL(va) rt_unimpl(c, (va))

#ifdef RECOMP_TRACE
void rt_trace_enter(Ctx* c, uint64_t va);
#define ENTER(va) rt_trace_enter(c, (va))
#else
#define ENTER(va) (c->cur_fn = (va))
#endif
/* Diagnostics the lifter emits for functions named with --trace. */
void rt_trace_in(Ctx* c, const char* name);
void rt_trace_out(Ctx* c, const char* name);
