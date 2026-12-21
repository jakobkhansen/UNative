// win_kernel32.cpp -- the rest of kernel32: the process (its PEB, command
// line, environment), strings and code pages, locale, time, system and
// version information, errors, debugging and the console.

#include "win.h"

#include <algorithm>
#include <sys/sysinfo.h>
#include <time.h>
#include <unistd.h>

/* ── strings ─────────────────────────────────────────────────────────────── */

namespace {
// Windows-1252's 0x80-0x9F; the rest of its upper half is Latin-1.
const char16_t kCp1252[32] = {
    0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008D, 0x017D, 0x008F,
    0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178,
};
char16_t from1252(uint8_t b) { return b >= 0x80 && b < 0xA0 ? kCp1252[b - 0x80] : (char16_t)b; }
int to1252(char16_t ch) {
    if (ch < 0x80 || (ch >= 0xA0 && ch <= 0xFF)) return ch;
    for (int i = 0; i < 32; i++) if (kCp1252[i] == ch) return 0x80 + i;
    return -1;
}
} // namespace

std::u16string win_read16(uint32_t p, int max) {
    std::u16string s;
    if (!p) return s;
    for (int i = 0; max < 0 || i < max; i++) {
        char16_t ch = LD16(p + 2 * (uint32_t)i);
        if (!ch && max < 0) break;
        s += ch;
    }
    return s;
}

std::string win_read8(uint32_t p, int max) {
    std::string s;
    if (!p) return s;
    for (int i = 0; max < 0 || i < max; i++) {
        char ch = (char)LD8(p + (uint32_t)i);
        if (!ch && max < 0) break;
        s += ch;
    }
    return s;
}

std::string win_utf8(const std::u16string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); i++) {
        uint32_t cp = s[i];
        if (cp >= 0xD800 && cp < 0xDC00 && i + 1 < s.size() && s[i + 1] >= 0xDC00 && s[i + 1] < 0xE000)
            cp = 0x10000 + ((cp - 0xD800) << 10) + (s[++i] - 0xDC00);
        if (cp < 0x80) out += (char)cp;
        else if (cp < 0x800) { out += (char)(0xC0 | (cp >> 6)); out += (char)(0x80 | (cp & 0x3F)); }
        else if (cp < 0x10000) { out += (char)(0xE0 | (cp >> 12)); out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F)); }
        else { out += (char)(0xF0 | (cp >> 18)); out += (char)(0x80 | ((cp >> 12) & 0x3F)); out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F)); }
    }
    return out;
}

std::u16string win_utf16(const std::string& s) {
    std::u16string out;
    for (size_t i = 0; i < s.size();) {
        uint8_t b = (uint8_t)s[i];
        uint32_t cp;
        int n;
        if (b < 0x80) { cp = b; n = 1; }
        else if ((b >> 5) == 6 && i + 1 < s.size()) { cp = ((b & 0x1F) << 6) | (s[i + 1] & 0x3F); n = 2; }
        else if ((b >> 4) == 14 && i + 2 < s.size()) { cp = ((b & 0x0F) << 12) | ((s[i + 1] & 0x3F) << 6) | (s[i + 2] & 0x3F); n = 3; }
        else if ((b >> 3) == 30 && i + 3 < s.size()) { cp = ((b & 0x07) << 18) | ((s[i + 1] & 0x3F) << 12) | ((s[i + 2] & 0x3F) << 6) | (s[i + 3] & 0x3F); n = 4; }
        else { cp = 0xFFFD; n = 1; }
        if (cp >= 0x10000) { cp -= 0x10000; out += (char16_t)(0xD800 + (cp >> 10)); out += (char16_t)(0xDC00 + (cp & 0x3FF)); }
        else out += (char16_t)cp;
        i += n;
    }
    return out;
}

std::u16string win_ansi_to16(const std::string& s) {
    std::u16string out;
    for (char ch : s) out += from1252((uint8_t)ch);
    return out;
}
std::string win_16_to_ansi(const std::u16string& s) {
    std::string out;
    for (char16_t ch : s) { int b = to1252(ch); out += b < 0 ? '?' : (char)b; }
    return out;
}
std::string win_ansi_to_utf8(const std::string& s) { return win_utf8(win_ansi_to16(s)); }
std::string win_utf8_to_ansi(const std::string& s) { return win_16_to_ansi(win_utf16(s)); }

uint32_t win_write16(uint32_t p, uint32_t cap, const std::u16string& s) {
    if (!p || s.size() + 1 > cap) return 0;
    for (size_t i = 0; i < s.size(); i++) ST16(p + 2 * (uint32_t)i, s[i]);
    ST16(p + 2 * (uint32_t)s.size(), 0);
    return (uint32_t)s.size();
}
uint32_t win_write8(uint32_t p, uint32_t cap, const std::string& s) {
    if (!p || s.size() + 1 > cap) return 0;
    memcpy(G2H(p), s.data(), s.size());
    ST8(p + (uint32_t)s.size(), 0);
    return (uint32_t)s.size();
}
uint32_t win_strdup8(const std::string& s) {
    uint32_t p = win_alloc((uint32_t)s.size() + 1);
    win_write8(p, (uint32_t)s.size() + 1, s);
    return p;
}
uint32_t win_strdup16(const std::u16string& s) {
    uint32_t p = win_alloc(2 * ((uint32_t)s.size() + 1));
    win_write16(p, (uint32_t)s.size() + 1, s);
    return p;
}
std::string win_lower(std::string s) {
    for (auto& ch : s) if (ch >= 'A' && ch <= 'Z') ch = ch - 'A' + 'a';
    return s;
}

void win_note(const char* what) {
    static std::mutex lock;
    static std::map<std::string, bool> seen;
    std::lock_guard<std::mutex> l(lock);
    if (seen[what]) return;
    seen[what] = true;
    rt_log("windows: %s", what);
}

WINAPI_(kernel32, lstrlenA, 1) { return a[0] ? (uint32_t)strlen((const char*)G2H(a[0])) : 0; }
WINAPI_(kernel32, lstrlenW, 1) { return a[0] ? (uint32_t)win_read16(a[0]).size() : 0; }

/* Code pages: 1252 is the ANSI code page, 437 the OEM one (treated as 1252). */
WINAPI_(kernel32, GetACP, 0) { return 1252; }
WINAPI_(kernel32, GetOEMCP, 0) { return 437; }
WINAPI_(kernel32, IsValidCodePage, 1) { return a[0] == 1252 || a[0] == 437 || a[0] == 65001 || a[0] == 20127 || a[0] == 28591; }
WINAPI_(kernel32, IsDBCSLeadByteEx, 2) { return 0; }
WINAPI_(kernel32, GetCPInfo, 2) {
    uint32_t p = a[1];
    ST32(p, a[0] == 65001 ? 4 : 1);   // MaxCharSize
    ST8(p + 4, '?'); ST8(p + 5, 0);  // DefaultChar
    for (int i = 0; i < 12; i++) ST8(p + 6 + i, 0);   // no lead bytes
    return 1;
}

WINAPI_(kernel32, MultiByteToWideChar, 6) {
    uint32_t cp = a[0], src = a[2], dst = a[4], cap = a[5];
    int32_t n = (int32_t)a[3];
    std::string in = n < 0 ? win_read8(src) + std::string(1, '\0') : win_read8(src, n);
    std::u16string out = cp == 65001 ? win_utf16(in) : win_ansi_to16(in);
    if (cap == 0) return (uint32_t)out.size();
    if (out.size() > cap) { win_set_last_error(c, ERROR_INSUFFICIENT_BUFFER); return 0; }
    for (size_t i = 0; i < out.size(); i++) ST16(dst + 2 * (uint32_t)i, out[i]);
    return (uint32_t)out.size();
}

WINAPI_(kernel32, WideCharToMultiByte, 8) {
    uint32_t cp = a[0], src = a[2], dst = a[4], cap = a[5], used = a[7];
    int32_t n = (int32_t)a[3];
    std::u16string in = n < 0 ? win_read16(src) + std::u16string(1, u'\0') : win_read16(src, n);
    std::string out = cp == 65001 ? win_utf8(in) : win_16_to_ansi(in);
    if (used) {
        bool lossy = false;
        if (cp != 65001) for (char16_t ch : in) if (to1252(ch) < 0) lossy = true;
        ST32(used, lossy);
    }
    if (cap == 0) return (uint32_t)out.size();
    if (out.size() > cap) { win_set_last_error(c, ERROR_INSUFFICIENT_BUFFER); return 0; }
    memcpy(G2H(dst), out.data(), out.size());
    return (uint32_t)out.size();
}

/* ── locale: English (United States) ─────────────────────────────────────── */

static std::string locale_info(uint32_t type) {
    switch (type & 0xFFFF) {
    case 0x01: return "0409";                      // LOCALE_ILANGUAGE
    case 0x02: return "English (United States)";   // LOCALE_SLANGUAGE
    case 0x03: return "ENU";                       // LOCALE_SABBREVLANGNAME
    case 0x06: return "United States";             // LOCALE_SCOUNTRY
    case 0x07: return "USA";                       // LOCALE_SABBREVCTRYNAME
    case 0x0B: return "437";                       // LOCALE_IDEFAULTCODEPAGE
    case 0x0E: return ".";                         // LOCALE_SDECIMAL
    case 0x0F: return ",";                         // LOCALE_STHOUSAND
    case 0x10: return "3;0";                       // LOCALE_SGROUPING
    case 0x14: return "$";                         // LOCALE_SCURRENCY
    case 0x1F: return "M/d/yyyy";                  // LOCALE_SSHORTDATE
    case 0x20: return "dddd, MMMM d, yyyy";        // LOCALE_SLONGDATE
    case 0x59: return "en";                        // LOCALE_SISO639LANGNAME
    case 0x5A: return "US";                        // LOCALE_SISO3166CTRYNAME
    case 0x5C: return "en-US";                     // LOCALE_SNAME
    case 0x1001: return "English";                 // LOCALE_SENGLANGUAGE
    case 0x1002: return "United States";           // LOCALE_SENGCOUNTRY
    case 0x1004: return "1252";                    // LOCALE_IDEFAULTANSICODEPAGE
    case 0x1009: return "0";                       // LOCALE_IFIRSTDAYOFWEEK... (Monday = 0)
    default: return "";
    }
}
WINAPI_(kernel32, GetUserDefaultLCID, 0) { return 0x0409; }
WINAPI_(kernel32, GetSystemDefaultLCID, 0) { return 0x0409; }
WINAPI_(kernel32, GetUserDefaultLangID, 0) { return 0x0409; }
WINAPI_(kernel32, GetSystemDefaultLangID, 0) { return 0x0409; }
WINAPI_(kernel32, GetUserDefaultUILanguage, 0) { return 0x0409; }
WINAPI_(kernel32, GetThreadLocale, 0) { return 0x0409; }
WINAPI_(kernel32, IsValidLocale, 2) { return 1; }
WINAPI_(kernel32, GetLocaleInfoA, 4) {
    std::string v = locale_info(a[1]);
    if (a[3] == 0) return (uint32_t)v.size() + 1;
    if (!win_write8(a[2], a[3], v) && !v.empty()) { win_set_last_error(c, ERROR_INSUFFICIENT_BUFFER); return 0; }
    if (v.empty()) ST8(a[2], 0);
    return (uint32_t)v.size() + 1;
}
WINAPI_(kernel32, GetLocaleInfoW, 4) {
    std::u16string v = win_utf16(locale_info(a[1]));
    if (a[3] == 0) return (uint32_t)v.size() + 1;
    if (!win_write16(a[2], a[3], v) && !v.empty()) { win_set_last_error(c, ERROR_INSUFFICIENT_BUFFER); return 0; }
    if (v.empty()) ST16(a[2], 0);
    return (uint32_t)v.size() + 1;
}
WINAPI_(kernel32, EnumSystemLocalesA, 2) {
    uint32_t s = win_strdup8("00000409");
    win_call1(c, a[0], s);
    return 1;
}

static char16_t fold(char16_t ch, bool upper) {
    if (upper) return (ch >= u'a' && ch <= u'z') || (ch >= 0xE0 && ch <= 0xFE && ch != 0xF7) ? ch - 32 : ch;
    return (ch >= u'A' && ch <= u'Z') || (ch >= 0xC0 && ch <= 0xDE && ch != 0xD7) ? ch + 32 : ch;
}
static uint32_t map_string(Ctx* c, uint32_t flags, std::u16string s, uint32_t dst, uint32_t cap, bool wide) {
    if (flags & 0x100) for (auto& ch : s) ch = fold(ch, false);    // LCMAP_LOWERCASE
    if (flags & 0x200) for (auto& ch : s) ch = fold(ch, true);     // LCMAP_UPPERCASE
    if (wide) {
        if (cap == 0) return (uint32_t)s.size();
        if (s.size() > cap) { win_set_last_error(c, ERROR_INSUFFICIENT_BUFFER); return 0; }
        for (size_t i = 0; i < s.size(); i++) ST16(dst + 2 * (uint32_t)i, s[i]);
        return (uint32_t)s.size();
    }
    std::string b = win_16_to_ansi(s);
    if (cap == 0) return (uint32_t)b.size();
    if (b.size() > cap) { win_set_last_error(c, ERROR_INSUFFICIENT_BUFFER); return 0; }
    memcpy(G2H(dst), b.data(), b.size());
    return (uint32_t)b.size();
}
WINAPI_(kernel32, LCMapStringW, 6) {
    int32_t n = (int32_t)a[3];
    std::u16string s = n < 0 ? win_read16(a[2]) + std::u16string(1, u'\0') : win_read16(a[2], n);
    return map_string(c, a[1], s, a[4], a[5], true);
}
WINAPI_(kernel32, LCMapStringA, 6) {
    int32_t n = (int32_t)a[3];
    std::string s = n < 0 ? win_read8(a[2]) + std::string(1, '\0') : win_read8(a[2], n);
    return map_string(c, a[1], win_ansi_to16(s), a[4], a[5], false);
}
static uint32_t compare(std::u16string x, std::u16string y, uint32_t flags) {
    if (flags & 1) { for (auto& ch : x) ch = fold(ch, false); for (auto& ch : y) ch = fold(ch, false); }   // NORM_IGNORECASE
    int r = x.compare(y);
    return r < 0 ? 1 : r == 0 ? 2 : 3;   // CSTR_LESS_THAN, CSTR_EQUAL, CSTR_GREATER_THAN
}
WINAPI_(kernel32, CompareStringW, 6) {
    int32_t n1 = (int32_t)a[3], n2 = (int32_t)a[5];
    return compare(n1 < 0 ? win_read16(a[2]) : win_read16(a[2], n1), n2 < 0 ? win_read16(a[4]) : win_read16(a[4], n2), a[1]);
}
WINAPI_(kernel32, CompareStringA, 6) {
    int32_t n1 = (int32_t)a[3], n2 = (int32_t)a[5];
    return compare(win_ansi_to16(n1 < 0 ? win_read8(a[2]) : win_read8(a[2], n1)),
                   win_ansi_to16(n2 < 0 ? win_read8(a[4]) : win_read8(a[4], n2)), a[1]);
}
static uint16_t ctype1(char16_t ch) {
    uint16_t t = 0;
    if ((ch >= u'A' && ch <= u'Z') || (ch >= 0xC0 && ch <= 0xDE && ch != 0xD7)) t |= 0x1 | 0x100;
    if ((ch >= u'a' && ch <= u'z') || (ch >= 0xDF && ch <= 0xFF && ch != 0xF7)) t |= 0x2 | 0x100;
    if (ch >= u'0' && ch <= u'9') t |= 0x4 | 0x80;
    if ((ch >= u'a' && ch <= u'f') || (ch >= u'A' && ch <= u'F')) t |= 0x80;
    if (ch == u' ' || (ch >= 9 && ch <= 13)) t |= 0x8;
    if (ch == u' ' || ch == u'\t') t |= 0x40;
    if (ch < 32 || ch == 127) t |= 0x20;
    if ((ch >= 33 && ch <= 47) || (ch >= 58 && ch <= 64) || (ch >= 91 && ch <= 96) || (ch >= 123 && ch <= 126)) t |= 0x10;
    if (ch > 0x7F && !(t & 0x103)) t |= 0x10;
    return t;
}
WINAPI_(kernel32, GetStringTypeW, 4) {
    if (a[0] != 1) return 0;   // only CT_CTYPE1
    int32_t n = (int32_t)a[2];
    std::u16string s = n < 0 ? win_read16(a[1]) + std::u16string(1, u'\0') : win_read16(a[1], n);
    for (size_t i = 0; i < s.size(); i++) ST16(a[3] + 2 * (uint32_t)i, ctype1(s[i]));
    return 1;
}
WINAPI_(kernel32, GetStringTypeA, 5) {
    if (a[1] != 1) return 0;
    int32_t n = (int32_t)a[3];
    std::string s = n < 0 ? win_read8(a[2]) + std::string(1, '\0') : win_read8(a[2], n);
    for (size_t i = 0; i < s.size(); i++) ST16(a[4] + 2 * (uint32_t)i, ctype1(from1252((uint8_t)s[i])));
    return 1;
}

/* ── time ────────────────────────────────────────────────────────────────── */

static int64_t now_ns(clockid_t clk) {
    struct timespec ts;
    clock_gettime(clk, &ts);
    return (int64_t)ts.tv_sec * 1000000000ll + ts.tv_nsec;
}
static void put64(uint32_t p, uint64_t v) { ST32(p, (uint32_t)v); ST32(p + 4, (uint32_t)(v >> 32)); }
static uint64_t get64(uint32_t p) { return ((uint64_t)LD32(p + 4) << 32) | LD32(p); }

WINAPI_(kernel32, QueryPerformanceFrequency, 1) { put64(a[0], 10000000ull); return 1; }
WINAPI_(kernel32, QueryPerformanceCounter, 1) { put64(a[0], (uint64_t)(now_ns(CLOCK_MONOTONIC) / 100)); return 1; }
WINAPI_(kernel32, GetTickCount, 0) { return (uint32_t)(now_ns(CLOCK_MONOTONIC) / 1000000); }
WINAPI_(kernel32, GetTickCount64, 0) { uint64_t t = (uint64_t)(now_ns(CLOCK_MONOTONIC) / 1000000); c->rdx = (uint32_t)(t >> 32); return (uint32_t)t; }
WINAPI_(kernel32, GetSystemTimeAsFileTime, 1) { put64(a[0], win_filetime_from_unix_ns(now_ns(CLOCK_REALTIME))); return 0; }

static void put_systemtime(uint32_t p, const struct tm& t, int ms) {
    ST16(p + 0, (uint16_t)(t.tm_year + 1900)); ST16(p + 2, (uint16_t)(t.tm_mon + 1)); ST16(p + 4, (uint16_t)t.tm_wday);
    ST16(p + 6, (uint16_t)t.tm_mday); ST16(p + 8, (uint16_t)t.tm_hour); ST16(p + 10, (uint16_t)t.tm_min);
    ST16(p + 12, (uint16_t)t.tm_sec); ST16(p + 14, (uint16_t)ms);
}
static struct tm get_systemtime(uint32_t p, int* ms) {
    struct tm t = {};
    t.tm_year = LD16(p) - 1900; t.tm_mon = LD16(p + 2) - 1; t.tm_mday = LD16(p + 6);
    t.tm_hour = LD16(p + 8); t.tm_min = LD16(p + 10); t.tm_sec = LD16(p + 12);
    *ms = LD16(p + 14);
    return t;
}
static void systemtime_at(uint32_t p, int64_t ns, bool local) {
    time_t s = (time_t)(ns / 1000000000ll);
    struct tm t;
    if (local) localtime_r(&s, &t); else gmtime_r(&s, &t);
    put_systemtime(p, t, (int)((ns / 1000000) % 1000));
}
WINAPI_(kernel32, GetSystemTime, 1) { systemtime_at(a[0], now_ns(CLOCK_REALTIME), false); return 0; }
WINAPI_(kernel32, GetLocalTime, 1) { systemtime_at(a[0], now_ns(CLOCK_REALTIME), true); return 0; }
WINAPI_(kernel32, SetLocalTime, 1) { win_set_last_error(c, ERROR_ACCESS_DENIED); return 0; }
WINAPI_(kernel32, FileTimeToSystemTime, 2) { systemtime_at(a[1], win_unix_ns_from_filetime(get64(a[0])), false); return 1; }
WINAPI_(kernel32, SystemTimeToFileTime, 2) {
    int ms;
    struct tm t = get_systemtime(a[0], &ms);
    put64(a[1], win_filetime_from_unix_ns((int64_t)timegm(&t) * 1000000000ll + ms * 1000000ll));
    return 1;
}
static int64_t utc_offset_s() {
    time_t now = time(nullptr);
    struct tm lt;
    localtime_r(&now, &lt);
    return lt.tm_gmtoff;
}
WINAPI_(kernel32, FileTimeToLocalFileTime, 2) { put64(a[1], get64(a[0]) + (uint64_t)(utc_offset_s() * 10000000ll)); return 1; }
WINAPI_(kernel32, LocalFileTimeToFileTime, 2) { put64(a[1], get64(a[0]) - (uint64_t)(utc_offset_s() * 10000000ll)); return 1; }
WINAPI_(kernel32, GetTimeZoneInformation, 1) {
    uint32_t p = a[0];
    memset(G2H(p), 0, 172);
    ST32(p, (uint32_t)(int32_t)(-utc_offset_s() / 60));   // Bias: UTC = local + bias
    win_write16(p + 4, 32, u"Coordinated Universal Time");
    return 0;   // TIME_ZONE_ID_UNKNOWN: no daylight saving rules
}
static std::string fmt_date(const struct tm& t) {
    char b[32];
    snprintf(b, sizeof b, "%d/%d/%04d", t.tm_mon + 1, t.tm_mday, t.tm_year + 1900);
    return b;
}
static std::string fmt_time(const struct tm& t) {
    char b[32];
    int h = t.tm_hour % 12;
    snprintf(b, sizeof b, "%d:%02d:%02d %s", h ? h : 12, t.tm_min, t.tm_sec, t.tm_hour < 12 ? "AM" : "PM");
    return b;
}
static struct tm date_arg(uint32_t st) {
    if (st) { int ms; struct tm t = get_systemtime(st, &ms); return t; }
    time_t s = time(nullptr);
    struct tm t;
    localtime_r(&s, &t);
    return t;
}
WINAPI_(kernel32, GetDateFormatA, 6) {
    std::string v = fmt_date(date_arg(a[2]));
    if (a[5] == 0) return (uint32_t)v.size() + 1;
    return win_write8(a[4], a[5], v) ? (uint32_t)v.size() + 1 : 0;
}
WINAPI_(kernel32, GetTimeFormatA, 6) {
    std::string v = fmt_time(date_arg(a[2]));
    if (a[5] == 0) return (uint32_t)v.size() + 1;
    return win_write8(a[4], a[5], v) ? (uint32_t)v.size() + 1 : 0;
}

/* ── the system ──────────────────────────────────────────────────────────── */

static uint32_t cpus() { long n = sysconf(_SC_NPROCESSORS_ONLN); return n < 1 ? 1 : n > 32 ? 32 : (uint32_t)n; }

static void system_info(uint32_t p) {
    ST16(p + 0, 0);                 // PROCESSOR_ARCHITECTURE_INTEL
    ST16(p + 2, 0);
    ST32(p + 4, 0x1000);            // dwPageSize
    ST32(p + 8, 0x10000);           // lpMinimumApplicationAddress
    ST32(p + 12, 0xFFFEFFFF);       // lpMaximumApplicationAddress: large-address-aware on 64-bit Windows
    uint32_t n = cpus();
    ST32(p + 16, n >= 32 ? 0xFFFFFFFFu : (1u << n) - 1);
    ST32(p + 20, n);
    ST32(p + 24, 586);              // PROCESSOR_INTEL_PENTIUM
    ST32(p + 28, 0x10000);          // dwAllocationGranularity
    ST16(p + 32, 6);                // wProcessorLevel
    ST16(p + 34, 0x0f06);
}
WINAPI_(kernel32, GetSystemInfo, 1) { system_info(a[0]); return 0; }
WINAPI_(kernel32, GetNativeSystemInfo, 1) { system_info(a[0]); return 0; }
WINAPI_(kernel32, IsWow64Process, 2) { if (a[1]) ST32(a[1], 1); return 1; }

WINAPI_(kernel32, GlobalMemoryStatusEx, 1) {
    struct sysinfo si;
    sysinfo(&si);
    uint64_t total = (uint64_t)si.totalram * si.mem_unit, avail = ((uint64_t)si.freeram + si.bufferram) * si.mem_unit;
    // What a 32-bit program's sums can hold, as a PC of its day had.
    const uint64_t cap = 4ull << 30;
    if (total > cap) total = cap;
    if (avail > total * 3 / 4) avail = total * 3 / 4;
    uint32_t p = a[0];
    ST32(p + 4, (uint32_t)(100 - avail * 100 / total));
    put64(p + 8, total); put64(p + 16, avail);
    put64(p + 24, total * 2); put64(p + 32, avail * 2);
    put64(p + 40, 0xFFFE0000ull); put64(p + 48, 0xC0000000ull);
    put64(p + 56, 0);
    return 1;
}
WINAPI_(kernel32, GlobalMemoryStatus, 1) {
    uint32_t p = a[0];
    ST32(p + 4, 50); ST32(p + 8, 0x7FFFFFFF); ST32(p + 12, 0x60000000); ST32(p + 16, 0x7FFFFFFF);
    ST32(p + 20, 0x60000000); ST32(p + 24, 0x7FFE0000); ST32(p + 28, 0x60000000);
    return 0;
}

WINAPI_(kernel32, IsProcessorFeaturePresent, 1) {
    switch (a[0]) {
    case 2: case 3: case 6: case 8: case 9: case 10: case 12: return 1;   // CX8, MMX, SSE, RDTSC, PAE, SSE2, NX
    default: return 0;                                                     // 3DNow!, SSE3 and later: what cpuid says
    }
}

/* Windows 7 Service Pack 1. */
static uint32_t version_info(uint32_t p, bool wide) {
    uint32_t size = LD32(p);
    ST32(p + 4, 6); ST32(p + 8, 1); ST32(p + 12, 7601); ST32(p + 16, 2);
    uint32_t csd = p + 20, after;
    if (wide) { win_write16(csd, 128, u"Service Pack 1"); after = csd + 256; }
    else { win_write8(csd, 128, "Service Pack 1"); after = csd + 128; }
    if (size >= after - p + 8) {   // the EX form
        ST16(after, 1); ST16(after + 2, 0); ST16(after + 4, 0x100); ST8(after + 6, 1); ST8(after + 7, 0);
    }
    return 1;
}
WINAPI_(kernel32, GetVersionExA, 1) { return version_info(a[0], false); }
WINAPI_(kernel32, GetVersionExW, 1) { return version_info(a[0], true); }
WINAPI_(kernel32, GetVersion, 0) { return 6 | (1 << 8) | (7601u << 16); }
WINAPI_(kernel32, VerSetConditionMask, 4) {
    uint64_t mask = ((uint64_t)a[1] << 32) | a[0];
    uint32_t type = a[2], cond = a[3] & 7;
    for (int i = 0; i < 8; i++)
        if (type & (1u << i)) mask = (mask & ~(7ull << (i * 3))) | ((uint64_t)cond << (i * 3));
    c->rdx = (uint32_t)(mask >> 32);
    return (uint32_t)mask;
}
static uint32_t verify_version(Ctx* c, const uint32_t* a, bool wide) {
    uint32_t p = a[0], type = a[1];
    uint64_t mask = ((uint64_t)a[3] << 32) | a[2];
    uint32_t after = p + 20 + (wide ? 256 : 128);
    struct Field { uint32_t bit; uint64_t have, want; } fields[] = {
        {1, 1, LD32(p + 8)}, {2, 6, LD32(p + 4)}, {4, 7601, LD32(p + 12)}, {8, 2, LD32(p + 16)},
        {0x10, 0, LD16(after + 2)}, {0x20, 1, LD16(after)},
    };
    // Major, minor and service pack compare as one version, as Windows does.
    for (auto& f : fields) {
        if (!(type & f.bit)) continue;
        int idx = __builtin_ctz(f.bit);
        uint32_t cond = (uint32_t)(mask >> (idx * 3)) & 7;
        bool ok = cond == 1 ? f.have == f.want : cond == 2 ? f.have > f.want : cond == 3 ? f.have >= f.want
                : cond == 4 ? f.have < f.want : cond == 5 ? f.have <= f.want : true;
        if (f.bit == 1 && (type & 2) && 6 != LD32(p + 4)) continue;   // the minor counts only when the majors are equal
        if (!ok) { win_set_last_error(c, 1150); return 0; }          // ERROR_OLD_WIN_VERSION
    }
    return 1;
}
WINAPI_(kernel32, VerifyVersionInfoA, 4) { return verify_version(c, a, false); }
WINAPI_(kernel32, VerifyVersionInfoW, 4) { return verify_version(c, a, true); }

WINAPI_(kernel32, GetComputerNameW, 2) {
    std::u16string n = u"UNATIVE";
    if (LD32(a[1]) < n.size() + 1) { ST32(a[1], (uint32_t)n.size() + 1); win_set_last_error(c, ERROR_INSUFFICIENT_BUFFER); return 0; }
    win_write16(a[0], LD32(a[1]), n);
    ST32(a[1], (uint32_t)n.size());
    return 1;
}
WINAPI_(kernel32, GetComputerNameA, 2) {
    std::string n = "UNATIVE";
    if (LD32(a[1]) < n.size() + 1) { ST32(a[1], (uint32_t)n.size() + 1); return 0; }
    win_write8(a[0], LD32(a[1]), n);
    ST32(a[1], (uint32_t)n.size());
    return 1;
}

/* ── the process ─────────────────────────────────────────────────────────── */

namespace {
std::u16string g_cmdline16;
uint32_t g_cmdline_a, g_cmdline_w;
std::mutex g_env_lock;
std::vector<std::pair<std::string, std::string>> g_env;   // in the order a block lists them
uint32_t g_error_mode;
uint32_t g_unhandled_filter;

std::string env_get(const std::string& name, bool* found) {
    std::lock_guard<std::mutex> l(g_env_lock);
    for (auto& [k, v] : g_env) if (win_lower(k) == win_lower(name)) { *found = true; return v; }
    *found = false;
    return "";
}
void env_set(const std::string& name, const std::string* value) {
    std::lock_guard<std::mutex> l(g_env_lock);
    for (size_t i = 0; i < g_env.size(); i++)
        if (win_lower(g_env[i].first) == win_lower(name)) {
            if (value) g_env[i].second = *value; else g_env.erase(g_env.begin() + i);
            return;
        }
    if (value) g_env.emplace_back(name, *value);
}
} // namespace

void win_process_init(Ctx* c, int argc, char** argv) {
    // The command line: the program as Windows names it, then the arguments.
    g_cmdline16 = u"\"" + win_exe_path16() + u"\"";
    for (int i = 1; i < argc; i++) {
        std::u16string arg = win_utf16(argv[i]);
        g_cmdline16 += arg.find(u' ') != std::u16string::npos ? u" \"" + arg + u"\"" : u" " + arg;
    }
    g_cmdline_w = win_strdup16(g_cmdline16);
    g_cmdline_a = win_strdup8(win_16_to_ansi(g_cmdline16));
    std::string profile = win_utf8(win_profile16());
    g_env = {
        {"ALLUSERSPROFILE", "C:\\ProgramData"}, {"APPDATA", profile + "\\AppData\\Roaming"},
        {"COMPUTERNAME", "UNATIVE"}, {"HOMEDRIVE", "C:"}, {"HOMEPATH", profile.substr(2)},
        {"LOCALAPPDATA", profile + "\\AppData\\Local"}, {"NUMBER_OF_PROCESSORS", std::to_string(cpus())},
        {"OS", "Windows_NT"}, {"PATH", "C:\\Windows\\system32;C:\\Windows"}, {"PROCESSOR_ARCHITECTURE", "x86"},
        {"PROCESSOR_ARCHITEW6432", "AMD64"}, {"ProgramData", "C:\\ProgramData"}, {"ProgramFiles", "C:\\Program Files (x86)"},
        {"SystemDrive", "C:"}, {"SystemRoot", "C:\\Windows"}, {"TEMP", profile + "\\AppData\\Local\\Temp"},
        {"TMP", profile + "\\AppData\\Local\\Temp"}, {"USERNAME", "Player"}, {"USERPROFILE", profile}, {"windir", "C:\\Windows"},
    };
    // The PEB, with what programs read of it.
    g_peb = win_valloc(0x1000);
    uint32_t ldr = win_valloc(0x1000), params = win_valloc(0x1000);
    ST32(g_peb + 0x08, win_exe()->base);
    ST32(g_peb + 0x0C, ldr);
    ST32(g_peb + 0x10, params);
    ST32(g_peb + 0x18, win_process_heap());
    ST32(g_peb + 0x64, cpus());
    ST32(g_peb + 0xA4, 6); ST32(g_peb + 0xA8, 1); ST16(g_peb + 0xAC, 7601); ST32(g_peb + 0xB0, 2);
    // PEB_LDR_DATA: its module lists empty (each list head points at itself).
    ST32(ldr, 0x30); ST8(ldr + 4, 1);
    for (uint32_t l = ldr + 0x0C; l < ldr + 0x24; l += 8) { ST32(l, l); ST32(l + 4, l); }
    // RTL_USER_PROCESS_PARAMETERS: ImagePathName and CommandLine.
    std::u16string image = win_exe_path16();
    ST16(params + 0x38, (uint16_t)(2 * image.size())); ST16(params + 0x3A, (uint16_t)(2 * image.size() + 2));
    ST32(params + 0x3C, win_strdup16(image));
    ST16(params + 0x40, (uint16_t)(2 * g_cmdline16.size())); ST16(params + 0x42, (uint16_t)(2 * g_cmdline16.size() + 2));
    ST32(params + 0x44, g_cmdline_w);
    ST32(win_teb(c) + 0x30, g_peb);
    rt_log("windows: command line %s", win_utf8(g_cmdline16).c_str());
}

WINAPI_(kernel32, GetCommandLineA, 0) { return g_cmdline_a; }
WINAPI_(kernel32, GetCommandLineW, 0) { return g_cmdline_w; }

WINAPI_(kernel32, GetStartupInfoA, 1) {
    memset(G2H(a[0]), 0, 68);
    ST32(a[0], 68);
    return 0;
}
WINAPI_(kernel32, GetStartupInfoW, 1) {
    memset(G2H(a[0]), 0, 68);
    ST32(a[0], 68);
    return 0;
}

static uint32_t env_block(bool wide) {
    std::u16string block;
    {
        std::lock_guard<std::mutex> l(g_env_lock);
        for (auto& [k, v] : g_env) block += win_utf16(k + "=" + v) + u'\0';
    }
    block += u'\0';
    if (wide) {
        uint32_t p = win_alloc(2 * (uint32_t)block.size());
        for (size_t i = 0; i < block.size(); i++) ST16(p + 2 * (uint32_t)i, block[i]);
        return p;
    }
    std::string b = win_16_to_ansi(block);
    uint32_t p = win_alloc((uint32_t)b.size());
    memcpy(G2H(p), b.data(), b.size());
    return p;
}
WINAPI_(kernel32, GetEnvironmentStrings, 0) { return env_block(false); }
WINAPI_(kernel32, GetEnvironmentStringsA, 0) { return env_block(false); }
WINAPI_(kernel32, GetEnvironmentStringsW, 0) { return env_block(true); }
WINAPI_(kernel32, FreeEnvironmentStringsA, 1) { win_free(a[0]); return 1; }
WINAPI_(kernel32, FreeEnvironmentStringsW, 1) { win_free(a[0]); return 1; }
WINAPI_(kernel32, GetEnvironmentVariableA, 3) {
    bool found;
    std::string v = win_utf8_to_ansi(env_get(win_ansi_to_utf8(win_read8(a[0])), &found));
    if (!found) { win_set_last_error(c, ERROR_ENVVAR_NOT_FOUND); return 0; }
    if (v.size() + 1 > a[2]) return (uint32_t)v.size() + 1;
    win_write8(a[1], a[2], v);
    return (uint32_t)v.size();
}
WINAPI_(kernel32, GetEnvironmentVariableW, 3) {
    bool found;
    std::u16string v = win_utf16(env_get(win_utf8(win_read16(a[0])), &found));
    if (!found) { win_set_last_error(c, ERROR_ENVVAR_NOT_FOUND); return 0; }
    if (v.size() + 1 > a[2]) return (uint32_t)v.size() + 1;
    win_write16(a[1], a[2], v);
    return (uint32_t)v.size();
}
WINAPI_(kernel32, SetEnvironmentVariableA, 2) {
    std::string v = a[1] ? win_ansi_to_utf8(win_read8(a[1])) : "";
    env_set(win_ansi_to_utf8(win_read8(a[0])), a[1] ? &v : nullptr);
    return 1;
}
WINAPI_(kernel32, SetEnvironmentVariableW, 2) {
    std::string v = a[1] ? win_utf8(win_read16(a[1])) : "";
    env_set(win_utf8(win_read16(a[0])), a[1] ? &v : nullptr);
    return 1;
}

WINAPI_(kernel32, ExitProcess, 1) {
    rt_log("windows: the program exits with code %u", a[0]);
    fflush(nullptr);
    _exit((int)a[0]);
}
WINAPI_(kernel32, TerminateProcess, 2) {
    if (a[0] == kCurrentProcess) {
        rt_log("windows: the program terminates itself with code %u", a[1]);
        fflush(nullptr);
        _exit((int)a[1]);
    }
    return 0;
}
WINAPI_(kernel32, GetExitCodeProcess, 2) { if (a[1]) ST32(a[1], 259); return 1; }
static uint32_t no_process(Ctx* c, const std::string& what) {
    rt_log("windows: the program asked to start a process (%s); there are no others here", what.c_str());
    win_set_last_error(c, ERROR_ACCESS_DENIED);
    return 0;
}
WINAPI_(kernel32, CreateProcessA, 10) { return no_process(c, win_read8(a[0] ? a[0] : a[1])); }
WINAPI_(kernel32, CreateProcessW, 10) { return no_process(c, win_utf8(win_read16(a[0] ? a[0] : a[1]))); }

WINAPI_(kernel32, SetHandleCount, 1) { return a[0]; }
WINAPI_(kernel32, GetLastError, 0) { return win_last_error(c); }
WINAPI_(kernel32, SetLastError, 1) { win_set_last_error(c, a[0]); return 0; }
WINAPI_(kernel32, SetErrorMode, 1) { uint32_t old = g_error_mode; g_error_mode = a[0]; return old; }
WINAPI_(kernel32, GetErrorMode, 0) { return g_error_mode; }
WINAPI_(kernel32, EncodePointer, 1) { return a[0]; }
WINAPI_(kernel32, DecodePointer, 1) { return a[0]; }

WINAPI_(kernel32, FormatMessageW, 7) {
    uint32_t flags = a[0], id = a[2], buf = a[4], size = a[5];
    std::u16string msg = win_utf16("Error " + std::to_string(id) + ".\r\n");
    if (!(flags & 0x1000)) msg = a[1] ? win_read16(a[1]) : u"";   // FORMAT_MESSAGE_FROM_STRING: as given
    if (flags & 0x100) {   // FORMAT_MESSAGE_ALLOCATE_BUFFER
        uint32_t p = win_strdup16(msg);
        ST32(buf, p);
        return (uint32_t)msg.size();
    }
    if (msg.size() + 1 > size) { win_set_last_error(c, ERROR_INSUFFICIENT_BUFFER); return 0; }
    win_write16(buf, size, msg);
    return (uint32_t)msg.size();
}
WINAPI_(kernel32, FormatMessageA, 7) {
    uint32_t flags = a[0], id = a[2], buf = a[4], size = a[5];
    std::string msg = "Error " + std::to_string(id) + ".\r\n";
    if (!(flags & 0x1000)) msg = a[1] ? win_read8(a[1]) : "";
    if (flags & 0x100) { ST32(buf, win_strdup8(msg)); return (uint32_t)msg.size(); }
    if (msg.size() + 1 > size) { win_set_last_error(c, ERROR_INSUFFICIENT_BUFFER); return 0; }
    win_write8(buf, size, msg);
    return (uint32_t)msg.size();
}

/* ── debugging and exceptions ────────────────────────────────────────────── */

WINAPI_(kernel32, OutputDebugStringA, 1) {
    std::string s = win_ansi_to_utf8(win_read8(a[0]));
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    rt_log("debug: %s", s.c_str());
    return 0;
}
WINAPI_(kernel32, OutputDebugStringW, 1) {
    std::string s = win_utf8(win_read16(a[0]));
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    rt_log("debug: %s", s.c_str());
    return 0;
}
WINAPI_(kernel32, IsDebuggerPresent, 0) { return 0; }
WINAPI_(kernel32, DebugBreak, 0) { rt_log("windows: DebugBreak (no debugger; going on)"); return 0; }
WINAPI_(kernel32, SetUnhandledExceptionFilter, 1) { uint32_t old = g_unhandled_filter; g_unhandled_filter = a[0]; return old; }

/* What an MSVC C++ exception (0xE06D7363: _CxxThrowException's) threw: the
 * types it can be caught as, from its ThrowInfo, and a thrown string. */
static std::string describe_cxx_exception(uint32_t nargs, uint32_t args) {
    if (nargs < 3 || !args || LD32(args) != 0x19930520u) return "";
    uint32_t object = LD32(args + 4), info = LD32(args + 8);
    if (!info) return "";
    uint32_t types = LD32(info + 12), n = types ? LD32(types) : 0;
    std::string s = " thrown as";
    std::string first;
    for (uint32_t k = 0; k < n && k < 8; k++) {
        uint32_t ct = LD32(types + 4 + 4 * k), td = ct ? LD32(ct + 4) : 0;
        std::string name = td ? win_read8(td + 8) : "?";
        if (k == 0) first = name;
        s += " " + name;
    }
    uint32_t p = object ? LD32(object) : 0;
    if (p && (first == ".PA_W" || first == ".PB_W")) s += ": \"" + win_utf8(win_read16(p)) + "\"";
    else if (p && (first == ".PAD" || first == ".PBD")) s += ": \"" + win_read8(p) + "\"";
    return s;
}

static std::string describe_exception(uint32_t rec) {
    uint32_t code = LD32(rec);
    char b[48];
    snprintf(b, sizeof b, "0x%08x", code);
    return b + (code == 0xE06D7363u ? describe_cxx_exception(LD32(rec + 16), rec + 20) : std::string());
}

/* A CONTEXT (0x2CC bytes): the registers as they are, at [eip] with the stack at [esp]. */
static void fill_context(Ctx* c, uint32_t p, uint32_t eip, uint32_t esp) {
    memset(G2H(p), 0, 0x2CC);
    ST32(p, 0x10007);   // CONTEXT_FULL
    ST32(p + 0x8C, 0x2b); ST32(p + 0x90, 0x53); ST32(p + 0x94, 0x2b); ST32(p + 0x98, 0x2b);
    ST32(p + 0x9C, (uint32_t)c->rdi); ST32(p + 0xA0, (uint32_t)c->rsi); ST32(p + 0xA4, (uint32_t)c->rbx);
    ST32(p + 0xA8, (uint32_t)c->rdx); ST32(p + 0xAC, (uint32_t)c->rcx); ST32(p + 0xB0, (uint32_t)c->rax);
    ST32(p + 0xB4, (uint32_t)c->rbp); ST32(p + 0xB8, eip); ST32(p + 0xBC, 0x23);
    ST32(p + 0xC0, 0x202); ST32(p + 0xC4, esp); ST32(p + 0xC8, 0x2b);
}

/* ── structured exceptions ──────────────────────────────────────────────────
 * Dispatched as Windows does, on the raising thread's stack: each frame on
 * its chain (fs:[0], innermost first) is asked whether it takes the
 * exception. One that does unwinds the frames above its own (RtlUnwind
 * calls each again, to clean up) and goes on at its continuation: a jump
 * into the middle of its function that never comes back here, which the
 * runtime makes a GuestUnwind to the lifted function that resumes there.
 * For C++'s try/catch and __try/__except, the C runtime's own (lifted)
 * handlers do all of that; this is only Windows' part. */

enum : uint32_t {
    EXCEPTION_NONCONTINUABLE = 1, EXCEPTION_UNWINDING = 2, EXCEPTION_EXIT_UNWIND = 4, EXCEPTION_NESTED_CALL = 0x10,
    STATUS_UNWIND = 0xC0000027,
    ExceptionContinueExecution = 0, ExceptionContinueSearch = 1, ExceptionNestedException = 2, ExceptionCollidedUnwind = 3,
};

static bool on_stack(Ctx* c, uint32_t frame) {
    return frame >= c->thread->stack_lo && (uint64_t)frame + 8 <= c->thread->stack_hi;
}

/* The dispatcher's own frame, which is on the chain while a handler runs
 * (C++'s _UnwindNestedFrames and _JumpToContinuation count on it): an
 * exception raised meanwhile is nested in the one being handled, at the
 * frame it saved. */
static uint32_t nested_handler(Ctx*, const uint32_t* a) {
    if (LD32(a[0] + 4) & (EXCEPTION_UNWINDING | EXCEPTION_EXIT_UNWIND)) return ExceptionContinueSearch;
    ST32(a[3], LD32(a[1] + 8));
    return ExceptionNestedException;
}

/* handler(ExceptionRecord, EstablisherFrame, ContextRecord, DispatcherContext),
 * cdecl; while dispatching, inside a frame of the dispatcher's own. */
static uint32_t call_handler(Ctx* c, uint32_t frame, uint32_t rec, uint32_t ctx, uint32_t dc, bool dispatching) {
    ST32(dc, frame);
    uint32_t teb = win_teb(c), sp = (uint32_t)c->rsp, own = 0;
    if (dispatching) {
        static const uint32_t handler = (uint32_t)rt_thunk(&win_adapter<4, nested_handler, false, true>, "exception dispatcher");
        own = sp - 12;
        ST32(own, LD32(teb));
        ST32(own + 4, handler);
        ST32(own + 8, frame);
        ST32(teb, own);
        c->rsp = own;
    }
    uint32_t args[4] = {rec, frame, ctx, dc};
    uint32_t d = win_call(c, LD32(frame + 4), 4, args);
    if (dispatching) ST32(teb, LD32(own));
    c->rsp = sp;
    return d;
}

/* The records an exception's handlers are given, below the stack at [sp]
 * (the caller's return address there); the handlers then run below them. */
struct Records { uint32_t rec, ctx, dc; };
static Records make_records(Ctx* c, uint32_t sp, uint32_t args_bytes) {
    Records r;
    r.ctx = (sp - 0x2CC - 64) & ~15u;
    r.rec = r.ctx - 80;
    r.dc = r.rec - 16;
    memset(G2H(r.rec), 0, 80);
    ST32(r.rec + 12, LD32(sp));   // ExceptionAddress: where it was raised
    fill_context(c, r.ctx, LD32(sp), sp + 4 + args_bytes);
    c->rsp = r.dc - 16;
    return r;
}

WINAPI_(kernel32, RaiseException, 4) {
    uint32_t code = a[0];
    // A debugger's thread name: without a debugger, the program's own handler
    // just goes on, which is what returning does.
    if (code == 0x406D1388) return 0;
    uint32_t sp = (uint32_t)c->rsp, n = std::min(a[2], 15u);
    Records r = make_records(c, sp, 16);
    ST32(r.rec, code);
    ST32(r.rec + 4, a[1] & EXCEPTION_NONCONTINUABLE);
    ST32(r.rec + 16, n);
    for (uint32_t i = 0; i < n; i++) ST32(r.rec + 20 + 4 * i, LD32(a[3] + 4 * i));
    static std::atomic<int> raised{0};
    if (raised.fetch_add(1) < 20) rt_log("windows: exception %s raised at 0x%x", describe_exception(r.rec).c_str(), LD32(sp));
    uint32_t teb = win_teb(c);
    for (uint32_t frame = LD32(teb); frame != 0xFFFFFFFFu; frame = LD32(frame)) {
        if (!on_stack(c, frame)) {
            rt_log("windows: the exception chain is broken at 0x%x", frame);
            break;
        }
        uint32_t d = call_handler(c, frame, r.rec, r.ctx, r.dc, true);
        if (d == ExceptionContinueExecution) {
            if (LD32(r.rec + 4) & EXCEPTION_NONCONTINUABLE)
                rt_fatal(c, "exception %s: a handler went on after a noncontinuable exception", describe_exception(r.rec).c_str());
            c->rsp = sp;
            return 0;
        }
        if (d == ExceptionNestedException) ST32(r.rec + 4, LD32(r.rec + 4) | EXCEPTION_NESTED_CALL);
        else if (d != ExceptionContinueSearch) rt_fatal(c, "exception handler 0x%x answered %u", LD32(frame + 4), d);
    }
    // No frame took it: the program's last word, then the end.
    if (g_unhandled_filter) {
        uint32_t ptrs = r.dc - 8;
        ST32(ptrs, r.rec);
        ST32(ptrs + 4, r.ctx);
        c->rsp = ptrs - 16;
        if ((int32_t)win_call1(c, g_unhandled_filter, ptrs) == -1) { c->rsp = sp; return 0; }   // EXCEPTION_CONTINUE_EXECUTION
    }
    rt_fatal(c, "the program raised exception %s, and nothing handled it", describe_exception(r.rec).c_str());
}

/* Calls the handlers of the frames above [target] to clean up, unlinking
 * each, then goes on at the caller's return (the C runtime passes its own
 * return address as TargetIp) with eax = ReturnValue. */
WINAPI_(kernel32, RtlUnwind, 4) {
    uint32_t target = a[0], rec = a[2], sp = (uint32_t)c->rsp;
    Records r = make_records(c, sp, 16);
    if (!rec) {
        rec = r.rec;
        ST32(rec, STATUS_UNWIND);
    }
    ST32(rec + 4, LD32(rec + 4) | EXCEPTION_UNWINDING | (target ? 0 : EXCEPTION_EXIT_UNWIND));
    uint32_t teb = win_teb(c);
    for (uint32_t frame = LD32(teb); frame != 0xFFFFFFFFu && frame != target; frame = LD32(teb)) {
        if (!on_stack(c, frame) || (target && frame > target))
            rt_fatal(c, "RtlUnwind: frame 0x%x is not on the exception chain (at 0x%x)", target, frame);
        call_handler(c, frame, rec, r.ctx, r.dc, false);
        ST32(teb, LD32(frame));
    }
    c->rsp = sp;
    return a[3];
}

WINAPI_(kernel32, UnhandledExceptionFilter, 1) {
    uint32_t rec = LD32(a[0]);
    if (g_unhandled_filter) {
        uint32_t d = win_call1(c, g_unhandled_filter, a[0]);
        if (d) return d;
    }
    rt_log("windows: unhandled exception %s at 0x%x", describe_exception(rec).c_str(), LD32(rec + 12));
    return 1;   // EXCEPTION_EXECUTE_HANDLER: the program ends
}

WINAPI_(kernel32, RtlCaptureContext, 1) {
    fill_context(c, a[0], LD32(c->rsp), (uint32_t)c->rsp + 4);
    return 0;
}
WINAPI_(kernel32, RtlCaptureStackBackTrace, 4) {
    // The frames by the ebp chain, as far as it goes on the thread's stack.
    uint32_t skip = a[0], count = a[1], out = a[2], n = 0, bp = (uint32_t)c->rbp;
    RtThread* t = c->thread;
    for (uint32_t i = 0; bp && bp + 8 <= t->stack_hi && bp >= t->stack_lo && n < count && i < 256; i++) {
        uint32_t ret = LD32(bp + 4);
        if (i >= skip) ST32(out + 4 * n++, ret);
        uint32_t next = LD32(bp);
        if (next <= bp) break;
        bp = next;
    }
    if (a[3]) ST32(a[3], 0);
    return n;
}

/* ── the console: there is none ──────────────────────────────────────────── */

WINAPI_(kernel32, AllocConsole, 0) { return 1; }
WINAPI_(kernel32, FreeConsole, 0) { return 1; }
WINAPI_(kernel32, GetConsoleWindow, 0) { return 0; }
WINAPI_(kernel32, GetConsoleCP, 0) { return 437; }
WINAPI_(kernel32, GetConsoleOutputCP, 0) { return 437; }
WINAPI_(kernel32, GetConsoleMode, 2) { return 0; }
WINAPI_(kernel32, SetConsoleMode, 2) { return 1; }
WINAPI_(kernel32, GetConsoleScreenBufferInfo, 2) { return 0; }
WINAPI_(kernel32, SetConsoleScreenBufferSize, 2) { return 1; }
WINAPI_(kernel32, SetConsoleTextAttribute, 2) { return 1; }
WINAPI_(kernel32, SetConsoleTitleW, 1) { return 1; }
WINAPI_(kernel32, SetConsoleCtrlHandler, 2) { return 1; }
WINAPI_(kernel32, GetNumberOfConsoleInputEvents, 2) { if (a[1]) ST32(a[1], 0); return 1; }
WINAPI_(kernel32, PeekConsoleInputA, 4) { if (a[3]) ST32(a[3], 0); return 1; }
WINAPI_(kernel32, ReadConsoleInputA, 4) { if (a[3]) ST32(a[3], 0); return 0; }
WINAPI_(kernel32, ReadConsoleInputW, 4) { if (a[3]) ST32(a[3], 0); return 0; }
WINAPI_(kernel32, ReadConsoleA, 5) { if (a[3]) ST32(a[3], 0); return 0; }
WINAPI_(kernel32, ReadConsoleW, 5) { if (a[3]) ST32(a[3], 0); return 0; }
WINAPI_(kernel32, Beep, 2) { return 1; }
