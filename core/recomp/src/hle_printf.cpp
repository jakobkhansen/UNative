// hle_printf.cpp -- printf for a program whose varargs are x86-64's.
//
// The host's vsnprintf cannot read the guest's arguments: in a variadic
// call they are in the guest's registers and stack, and a guest va_list is
// glibc's x86-64 struct (gp_offset, fp_offset, overflow area, register save
// area), not the host's. So the format is parsed here, each argument is
// fetched from wherever the guest put it, and each conversion is handed to
// the host's snprintf on its own.

#include "rt.h"

#include <string>

namespace {

struct GuestArgs {
    Ctx* c = nullptr;
    // A variadic call: the next integer register, the next xmm register, the next stack slot.
    int gp = 0, fp = 0;
    uint64_t stack = 0;
    // A va_list.
    bool va = false;
    uint32_t gp_off = 0, fp_off = 0;
    uint64_t overflow = 0, save = 0;

    static GuestArgs call(Ctx* c, int fixed) {
        GuestArgs a;
        a.c = c;
        a.gp = fixed;
        a.stack = c->rsp + 8;
        return a;
    }

    static GuestArgs list(uint64_t ap) {
        GuestArgs a;
        a.va = true;
        a.gp_off = LD32(ap);
        a.fp_off = LD32(ap + 4);
        a.overflow = LD64(ap + 8);
        a.save = LD64(ap + 16);
        return a;
    }

    uint64_t next_int() {
        if (va) {
            if (gp_off < 48) { uint64_t v = LD64(save + gp_off); gp_off += 8; return v; }
            uint64_t v = LD64(overflow); overflow += 8; return v;
        }
        if (gp < 6) {
            uint64_t regs[6] = {c->rdi, c->rsi, c->rdx, c->rcx, c->r8, c->r9};
            return regs[gp++];
        }
        uint64_t v = LD64(stack); stack += 8; return v;
    }

    double next_double() {
        if (va) {
            if (fp_off < 176) { double v = LDD(save + fp_off); fp_off += 16; return v; }
            double v = LDD(overflow); overflow += 8; return v;
        }
        if (fp < 8) return c->xmm[fp++].f64[0];
        double v = LDD(stack); stack += 8; return v;
    }

    /* long double: always passed in memory, 16-byte aligned. */
    double next_long_double() {
        uint64_t& p = va ? overflow : stack;
        p = (p + 15) & ~15ull;
        double v = rt_ld80(p);
        p += 16;
        return v;
    }
};

std::string format(const char* fmt, GuestArgs& args) {
    std::string out;
    char spec[64], buf[512];
    for (const char* p = fmt; *p;) {
        if (*p != '%') { out += *p++; continue; }
        if (p[1] == '%') { out += '%'; p += 2; continue; }
        const char* start = p++;
        size_t n = 0;
        spec[n++] = '%';
        auto take = [&](char ch) { if (n < sizeof spec - 8) spec[n++] = ch; };
        while (*p && strchr("-+ #0'", *p)) take(*p++);
        int width = -1, prec = -1;
        bool star_w = false, star_p = false;
        if (*p == '*') { star_w = true; width = (int)(int32_t)args.next_int(); p++; }
        else while (*p >= '0' && *p <= '9') take(*p++);
        if (*p == '.') {
            take(*p++);
            if (*p == '*') { star_p = true; prec = (int)(int32_t)args.next_int(); p++; }
            else while (*p >= '0' && *p <= '9') take(*p++);
        }
        // Length modifiers decide how the argument is fetched; the host spec keeps them.
        int len = 0;    // 0 int, 1 long, 2 long long, -1 short, -2 char, 3 long double, 4 size_t/ptrdiff/intmax
        for (;;) {
            if (*p == 'h') { len = len == -1 ? -2 : -1; take(*p++); }
            else if (*p == 'l') { len = len == 1 ? 2 : 1; take(*p++); }
            else if (*p == 'q') { len = 2; take('l'); take('l'); p++; }
            else if (*p == 'L') { len = 3; p++; }
            else if (*p == 'j' || *p == 'z' || *p == 't') { len = 4; take(*p++); }
            else break;
        }
        char conv = *p;
        if (!conv) { out.append(start); break; }
        p++;
        if (star_w) {
            // Put the fetched width/precision back into the spec as numbers.
            std::string s(spec, n);
            size_t dot = s.find('.');
            std::string w = std::to_string(width);
            if (dot == std::string::npos) s += w; else s.insert(dot, w);
            n = s.size();
            memcpy(spec, s.data(), n);
        }
        if (star_p) {
            std::string s(spec, n);
            size_t dot = s.find('.');
            if (dot != std::string::npos) s.insert(dot + 1, std::to_string(prec < 0 ? 0 : prec));
            n = s.size();
            memcpy(spec, s.data(), n);
        }
        int r = 0;
        switch (conv) {
        case 'd': case 'i': case 'u': case 'o': case 'x': case 'X': {
            uint64_t v = args.next_int();
            spec[n++] = conv; spec[n] = 0;
            if (len >= 1 || len == 4) r = snprintf(buf, sizeof buf, spec, v);
            else if (conv == 'd' || conv == 'i') r = snprintf(buf, sizeof buf, spec, (int)(int32_t)v);
            else r = snprintf(buf, sizeof buf, spec, (unsigned)(uint32_t)v);
            break;
        }
        case 'c': {
            uint64_t v = args.next_int();
            spec[n++] = 'c'; spec[n] = 0;
            r = snprintf(buf, sizeof buf, spec, (int)v);
            break;
        }
        case 'C': {
            uint64_t v = args.next_int();
            spec[n++] = 'l'; spec[n++] = 'c'; spec[n] = 0;
            r = snprintf(buf, sizeof buf, spec, (wint_t)v);
            break;
        }
        case 'p': {
            uint64_t v = args.next_int();
            spec[n++] = 'p'; spec[n] = 0;
            r = snprintf(buf, sizeof buf, spec, PTR(v));
            break;
        }
        case 's': case 'S': {
            uint64_t v = args.next_int();
            if (conv == 'S') { spec[n++] = 'l'; }
            spec[n++] = 's'; spec[n] = 0;
            // A string can be longer than the buffer: format it straight into the output.
            int need = snprintf(nullptr, 0, spec, PTR(v));
            if (need > 0) {
                size_t at = out.size();
                out.resize(at + need + 1);
                snprintf(&out[at], need + 1, spec, PTR(v));
                out.resize(at + need);
            }
            continue;
        }
        case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A': {
            double v = len == 3 ? args.next_long_double() : args.next_double();
            spec[n++] = conv; spec[n] = 0;
            r = snprintf(buf, sizeof buf, spec, v);
            break;
        }
        case 'n':
            args.next_int();
            continue;
        default:
            out.append(start, p - start);
            continue;
        }
        if (r > 0) out.append(buf, r < (int)sizeof buf ? r : (int)sizeof buf - 1);
    }
    return out;
}

uint64_t to_buffer(const std::string& s, uint64_t buf, uint64_t size) {
    if (size) {
        size_t k = s.size() < size - 1 ? s.size() : size - 1;
        memcpy(PTR(buf), s.data(), k);
        ST8(buf + k, 0);
    }
    return s.size();
}

} // namespace

HLE(snprintf) { auto a = GuestArgs::call(c, 3); RET(to_buffer(format(CSTR(A2), a), A0, A1)); }
HLE(__sprintf_chk) { auto a = GuestArgs::call(c, 4); RET(to_buffer(format(CSTR(A3), a), A0, A2 ? A2 : ~0ull)); }
HLE(__fprintf_chk) {
    auto a = GuestArgs::call(c, 3);
    std::string s = format(CSTR(A2), a);
    RET(fwrite(s.data(), 1, s.size(), (FILE*)PTR(A0)));
}
HLE(vsnprintf) { auto a = GuestArgs::list(A3); RET(to_buffer(format(CSTR(A2), a), A0, A1)); }
HLE(__vsnprintf_chk) { auto a = GuestArgs::list(A5); RET(to_buffer(format(CSTR(A4), a), A0, A1)); }
HLE(__vfprintf_chk) {
    auto a = GuestArgs::list(A3);
    std::string s = format(CSTR(A2), a);
    RET(fwrite(s.data(), 1, s.size(), (FILE*)PTR(A0)));
}
