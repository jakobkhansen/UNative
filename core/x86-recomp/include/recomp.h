// recomp.h -- what code lifted by tools/x86-recomp compiles against.
//
// The guest is an x86 program (an x86-64 Linux program, or a 32- or 64-bit
// Windows one) whose machine code has been translated to C++ ahead of time.
// Its memory is the host's own: the image is mapped at the addresses it was
// linked (or lifted) for, so a guest pointer is a host pointer -- a 32-bit
// guest's memory lies in the host's low 4 GB, and its 32-bit values are kept
// zero-extended in the registers. What the guest has that the host does not
// is its register file, which lives in a Ctx, one per guest thread.
//
// Everything here is generic: nothing names a game.

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* What the lifter wrote about the program, beside its code: RECOMP_GUEST32
 * for a 32-bit program. */
#if __has_include("program.h")
#include "program.h"
#endif
#ifndef RECOMP_GUEST32
#define RECOMP_GUEST32 0
#endif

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
    uint16_t fsw;             // x87 condition codes (C0-C3); TOP is ftop
    alignas(16) Xmm mmx[8];   // MMX registers, in the low 8 bytes (kept apart from st[])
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

/* A module of a program the runtime loads itself (a Windows program and the
 * DLLs lifted with it): its file, relative to the program's folder; the base
 * it was lifted for, which is where the runtime maps it (relocating it from
 * its preferred base, as the Windows loader would); its entry point (0 when
 * it has none); and the build it was lifted from. */
struct RecompModule { const char* path; uint64_t base, preferred_base, size, entry; const char* build_id; };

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
    /* A Windows program (zero for an ELF): its word size, its modules (the
     * program first), and the range its imports' addresses (each import's
     * plt) are in -- the runtime writes those into the import slots. */
    uint32_t bits;
    const RecompModule* modules;
    size_t module_count;
    uint64_t thunk_lo, thunk_hi;
};
void rt_register_program(const RecompProgram* p);

/* Thrown to leave guest frames for a resume point further up the guest
 * stack (a longjmp): caught by the lifted function whose frame [rsp] is in
 * and which has [target] as a resume point. */
struct GuestUnwind { uint64_t target, rsp; };
RECOMP_NORETURN void rt_fatal_resume(Ctx* c, uint64_t target);

/* ── guest memory ─────────────────────────────────────────────────────────
 * A 64-bit program's addresses are the host's. A 32-bit program's 4 GB
 * address space is a window at a fixed host address (an Android app's own
 * low 4 GB holds its Java runtime): a guest address becomes a host one by
 * adding the window's base, which arm64 does in the load itself.
 * Unaligned access is legal on x86, so every access goes through memcpy,
 * which clang turns into a single load or store on arm64. */

#if RECOMP_GUEST32
#define RECOMP_GUEST_BASE 0x1000000000ull
#define G2H(a) ((void*)(uintptr_t)(RECOMP_GUEST_BASE + (uint32_t)(a)))
#define H2G(p) ((uint64_t)((uintptr_t)(p) - RECOMP_GUEST_BASE))
#else
#define G2H(a) ((void*)(uintptr_t)(a))
#define H2G(p) ((uint64_t)(uintptr_t)(p))
#endif

template <typename T>
RECOMP_INLINE T rd(uint64_t a) { T v; __builtin_memcpy(&v, (const void*)G2H(a), sizeof v); return v; }
template <typename T>
RECOMP_INLINE void wr(uint64_t a, T v) { __builtin_memcpy(G2H(a), &v, sizeof v); }

#define LD8(a) rd<uint8_t>(a)
#define LD16(a) rd<uint16_t>(a)
#define LD32(a) rd<uint32_t>(a)
#define LD64(a) rd<uint64_t>(a)
#define LDF(a) rd<float>(a)
#define LDD(a) rd<double>(a)
#define LDX(a) rd<Xmm>(a)
RECOMP_INLINE Xmm ldq_x(uint64_t a) { Xmm t = {}; t.u64[0] = rd<uint64_t>(a); return t; }
#define LDQX(a) ldq_x(a)
RECOMP_INLINE Xmm ldd_x(uint64_t a) { Xmm t = {}; t.u32[0] = rd<uint32_t>(a); return t; }
#define LDDX(a) ldd_x(a)
#define ST8(a, v) wr<uint8_t>((a), (v))
#define ST16(a, v) wr<uint16_t>((a), (v))
#define ST32(a, v) wr<uint32_t>((a), (v))
#define ST64(a, v) wr<uint64_t>((a), (v))
#define STF(a, v) wr<float>((a), (v))
#define STD(a, v) wr<double>((a), (v))
#define STX(a, v) wr<Xmm>((a), (v))

/* x86 keeps loads and stores in order (TSO: no load or store passes an
 * earlier load, no store passes an earlier store) and programs count on it:
 * data published with plain stores and a flag or pointer after, read the
 * other way round (volatile in MSVC's x86 meaning, C++ acquire/release,
 * hand-written ring buffers). arm64 reorders them all. A program lifted
 * keeping x86's order makes its integer loads and stores load-acquire and
 * store-release (ldapr/stlr with +rcpc), except those of its thread's own
 * stack and TEB, which no other thread watches. Those need natural
 * alignment, which x86 does not: an unaligned access stays plain, with a
 * barrier on the side that keeps the order. */
template <typename T>
RECOMP_INLINE T rd_o(uint64_t a) {
    if (sizeof(T) > 1 && (a & (sizeof(T) - 1))) { T v = rd<T>(a); __atomic_thread_fence(__ATOMIC_ACQUIRE); return v; }
    return __atomic_load_n((const T*)G2H(a), __ATOMIC_ACQUIRE);
}
template <typename T>
RECOMP_INLINE void wr_o(uint64_t a, T v) {
    if (sizeof(T) > 1 && (a & (sizeof(T) - 1))) { __atomic_thread_fence(__ATOMIC_RELEASE); wr<T>(a, v); return; }
    __atomic_store_n((T*)G2H(a), v, __ATOMIC_RELEASE);
}
#define LDO8(a) rd_o<uint8_t>(a)
#define LDO16(a) rd_o<uint16_t>(a)
#define LDO32(a) rd_o<uint32_t>(a)
#define LDO64(a) rd_o<uint64_t>(a)
#define STO8(a, v) wr_o<uint8_t>((a), (v))
#define STO16(a, v) wr_o<uint16_t>((a), (v))
#define STO32(a, v) wr_o<uint32_t>((a), (v))
#define STO64(a, v) wr_o<uint64_t>((a), (v))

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
RECOMP_INLINE uint16_t SATU16(int32_t v) { return v < 0 ? 0 : v > 65535 ? 65535 : (uint16_t)v; }

/* ── x87, on host doubles ─────────────────────────────────────────────────
 * The 80-bit registers are kept as doubles: what an x86-64 program's long
 * double code and a 32-bit program's float returns and conversions need. */

#define X87(c, i) ((c)->st[((c)->ftop + (i)) & 7])
RECOMP_INLINE void x87_push(Ctx* c, double v) { c->ftop = (c->ftop - 1) & 7; c->st[c->ftop] = v; }
RECOMP_INLINE void x87_pop(Ctx* c) { c->ftop = (c->ftop + 1) & 7; }
/* A compare sets C3 (bit 14), C2 (bit 10) and C0 (bit 8) of the status word:
 * greater none, less C0, equal C3, unordered all three. */
RECOMP_INLINE void x87_cc(Ctx* c, double a, double b) {
    uint16_t cc = (a != a || b != b) ? 0x4500 : a < b ? 0x0100 : a == b ? 0x4000 : 0;
    c->fsw = (uint16_t)((c->fsw & ~0x4700) | cc);
}
RECOMP_INLINE uint16_t x87_sw(Ctx* c) { return (uint16_t)((c->fsw & ~0x3800) | ((c->ftop & 7) << 11)); }
/* fxam: the class of ST0 in C3, C2, C0 and its sign in C1 (no register is ever reported empty). */
RECOMP_INLINE void x87_xam(Ctx* c, double v) {
    uint16_t cc = v != v ? 0x0100 : __builtin_isinf(v) ? 0x0500 : v == 0 ? 0x4000
                : __builtin_fabs(v) < 2.2250738585072014e-308 ? 0x4400 : 0x0400;
    if (__builtin_signbit(v)) cc |= 0x0200;
    c->fsw = (uint16_t)((c->fsw & ~0x4700) | cc);
}
/* frndint: by the control word's rounding mode. */
RECOMP_INLINE double x87_rndint(Ctx* c, double v) {
    switch ((c->fcw >> 10) & 3) {
    case 0: return __builtin_rint(v);
    case 1: return __builtin_floor(v);
    case 2: return __builtin_ceil(v);
    default: return __builtin_trunc(v);
    }
}
/* fprem (truncating) and fprem1 (IEEE): the remainder, always complete (C2
 * clear), and the quotient's low bits in C0, C3, C1. */
RECOMP_INLINE void x87_prem(Ctx* c, int ieee) {
    double a = X87(c, 0), b = X87(c, 1);
    double q = ieee ? __builtin_rint(a / b) : __builtin_trunc(a / b);
    unsigned qb = (unsigned)__builtin_fmod(__builtin_fabs(q), 8.0);
    X87(c, 0) = ieee ? __builtin_remainder(a, b) : __builtin_fmod(a, b);
    c->fsw = (uint16_t)((c->fsw & ~0x4700) | ((qb & 4) ? 0x0100 : 0) | ((qb & 2) ? 0x4000 : 0) | ((qb & 1) ? 0x0200 : 0));
}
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
/* The same with the direction flag set: from high addresses down. */
void rt_movs_down(Ctx* c, int size, int rep);
void rt_stos_down(Ctx* c, int size, int rep);
/* cpuid with leaf eax: a processor with what the lifter translates -- SSE,
 * SSE2, MMX, CMOV, CX8, FXSR, TSC -- and nothing it does not. */
void rt_cpuid(Ctx* c);
/* rdtsc: a monotonic count in edx:eax. */
void rt_rdtsc(Ctx* c);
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
