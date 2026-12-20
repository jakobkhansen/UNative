// hle_cxxabi.cpp -- the C++ ABI pieces a program expects from a shared library.
//
// A program that links libstdc++ statically can still leave the type_info
// classes' vtables to the dynamic linker (R_X86_64_COPY from whichever
// library defines them). Nothing on the host can supply GNU's
// implementation, so it is answered here, from the Itanium C++ ABI's
// description of type_info objects -- which, being LP64 Itanium on both
// sides, the program's own type_info objects already follow:
//
//   * __dynamic_cast is replaced outright (core/x86-recomp/linux/replace.txt) by a
//     walk of the program's class hierarchy;
//   * the vtables of __class_type_info, __si_class_type_info and
//     __vmi_class_type_info are filled with thunks, so the program's own
//     exception matching (__do_catch) works too.

#include "rt.h"

#include <vector>

namespace {

uint64_t g_vt_class, g_vt_si, g_vt_vmi;   // each vtable's address point (vtable + 16)

enum Kind { kUnknown, kClass, kSi, kVmi };

Kind kind_of(uint64_t ti) {
    uint64_t vp = LD64(ti);
    if (vp == g_vt_class) return kClass;
    if (vp == g_vt_si) return kSi;
    if (vp == g_vt_vmi) return kVmi;
    return kUnknown;
}

bool same_type(uint64_t a, uint64_t b) {
    if (a == b) return true;
    if (!a || !b) return false;
    const char* na = CSTR(LD64(a + 8));
    const char* nb = CSTR(LD64(b + 8));
    if (*na == '*' || *nb == '*') return na == nb;   // local types compare by identity
    return strcmp(na, nb) == 0;
}

struct Sub { uint64_t type; int64_t offset; bool is_public; };

/* Every subobject of an object of type [ti] that starts at [obj], with whether
 * the path to it from the whole object is public. */
void walk(uint64_t ti, uint64_t obj, int64_t offset, bool pub, std::vector<Sub>& out, int depth) {
    if (depth > 64 || out.size() > 4096) return;
    out.push_back({ti, offset, pub});
    switch (kind_of(ti)) {
    case kSi:
        walk(LD64(ti + 16), obj, offset, pub, out, depth + 1);
        break;
    case kVmi: {
        uint32_t count = LD32(ti + 20);
        for (uint32_t i = 0; i < count; i++) {
            uint64_t base = LD64(ti + 24 + 16 * i);
            int64_t of = (int64_t)LD64(ti + 24 + 16 * i + 8);
            int64_t boff = of >> 8;
            bool is_virtual = of & 1, is_pub = (of & 2) != 0;
            int64_t at;
            if (is_virtual) {
                uint64_t vptr = LD64(obj + offset);
                at = offset + (int64_t)LD64(vptr + boff);
            } else {
                at = offset + boff;
            }
            walk(base, obj, at, pub && is_pub, out, depth + 1);
        }
        break;
    }
    default:
        break;
    }
}

/* Is there a subobject of type [want] at [at] reachable publicly inside the
 * subobject described by [from]? */
bool contains_public(const std::vector<Sub>& from_subs, uint64_t want, int64_t at) {
    for (const Sub& s : from_subs)
        if (s.offset == at && s.is_public && same_type(s.type, want)) return true;
    return false;
}

void* dynamic_cast_impl(uint64_t sub, uint64_t src, uint64_t dst, int64_t src2dst) {
    uint64_t vptr = LD64(sub);
    int64_t to_top = (int64_t)LD64(vptr - 16);
    uint64_t whole_type = LD64(vptr - 8);
    uint64_t whole = sub + to_top;
    int64_t sub_off = -to_top;

    if (same_type(whole_type, dst)) return PTR(whole);

    std::vector<Sub> all;
    walk(whole_type, whole, 0, true, all, 0);

    // The hint: src is a unique public non-virtual base of dst at that offset.
    if (src2dst >= 0) {
        int64_t want = sub_off - src2dst;
        for (const Sub& s : all)
            if (s.offset == want && same_type(s.type, dst) && s.is_public) return PTR(whole + want);
    }

    // Downcast: the dst subobjects that contain this src subobject publicly.
    uint64_t found = 0;
    int hits = 0;
    for (const Sub& d : all) {
        if (!same_type(d.type, dst)) continue;
        std::vector<Sub> inside;
        walk(d.type, whole, d.offset, true, inside, 0);
        if (contains_public(inside, src, sub_off)) {
            if (hits == 0 || found != whole + d.offset) hits++;
            found = whole + d.offset;
        }
    }
    if (hits == 1) return PTR(found);
    if (hits > 1) return nullptr;

    // Cross-cast: src is a public base of the whole object and dst is a unique public base.
    bool src_public = false;
    for (const Sub& s : all)
        if (s.offset == sub_off && s.is_public && same_type(s.type, src)) src_public = true;
    if (!src_public) return nullptr;
    hits = 0;
    for (const Sub& d : all) {
        if (!d.is_public || !same_type(d.type, dst)) continue;
        if (hits == 0 || found != whole + d.offset) hits++;
        found = whole + d.offset;
    }
    return hits == 1 ? PTR(found) : nullptr;
}

/* type_info's virtual functions, as GNU orders them in the three vtables:
 * ~D1, ~D0, __is_pointer_p, __is_function_p, __do_catch, __do_upcast(2),
 * __do_upcast(3), __do_dyncast, __do_find_public_src. */

void ti_dtor(Ctx* c) { c->rsp += 8; }
void ti_false(Ctx* c) { c->rax = 0; c->rsp += 8; }

/* bool __do_catch(const type_info* thrown, void** obj, unsigned outer): a
 * class catch clause catches the thrown type or a public unambiguous base
 * of it, adjusting the object pointer to that base. */
void ti_do_catch(Ctx* c) {
    uint64_t self = c->rdi, thrown = c->rsi, objp = c->rdx;
    c->rax = 0;
    if (same_type(self, thrown)) c->rax = 1;
    else if (kind_of(thrown) != kUnknown && objp) {
        uint64_t obj = LD64(objp);
        std::vector<Sub> subs;
        walk(thrown, obj, 0, true, subs, 0);
        int hits = 0;
        int64_t at = 0;
        for (const Sub& s : subs)
            if (s.is_public && same_type(s.type, self)) {
                if (hits == 0 || at != s.offset) hits++;
                at = s.offset;
            }
        if (hits == 1) { ST64(objp, obj + at); c->rax = 1; }
    }
    c->rsp += 8;
}

void ti_unexpected(Ctx* c) { rt_fatal(c, "a type_info virtual the runtime does not implement was called"); }

void fill_vtable(uint64_t addr, uint64_t size) {
    static uint64_t dtor, fls, catch_, other;
    if (!dtor) {
        dtor = rt_thunk(ti_dtor, "type_info::~type_info");
        fls = rt_thunk(ti_false, "type_info::__is_pointer_p/__is_function_p");
        catch_ = rt_thunk(ti_do_catch, "type_info::__do_catch");
        other = rt_thunk(ti_unexpected, "type_info::__do_upcast/__do_dyncast/__do_find_public_src");
    }
    uint64_t slots[11] = {0, 0, dtor, dtor, fls, fls, catch_, other, other, other, other};
    for (uint64_t i = 0; i < 11 && i * 8 + 8 <= size; i++) ST64(addr + i * 8, slots[i]);
}

} // namespace

bool hle_cxxabi_copy_symbol(const char* name, uint64_t addr, uint64_t size) {
    if (!strcmp(name, "_ZTVN10__cxxabiv117__class_type_infoE")) { g_vt_class = addr + 16; fill_vtable(addr, size); return true; }
    if (!strcmp(name, "_ZTVN10__cxxabiv120__si_class_type_infoE")) { g_vt_si = addr + 16; fill_vtable(addr, size); return true; }
    if (!strcmp(name, "_ZTVN10__cxxabiv121__vmi_class_type_infoE")) { g_vt_vmi = addr + 16; fill_vtable(addr, size); return true; }
    return false;
}

void hle_cxxabi_init() {}

/* void* __dynamic_cast(const void* sub, const __class_type_info* src,
 *                      const __class_type_info* dst, ptrdiff_t src2dst) */
REPLACEMENT(dynamic_cast, "__dynamic_cast") {
    c->rax = (uint64_t)(uintptr_t)dynamic_cast_impl(c->rdi, c->rsi, c->rdx, (int64_t)c->rcx);
    c->rsp += 8;
}
