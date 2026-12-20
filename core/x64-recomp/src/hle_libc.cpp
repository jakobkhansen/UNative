// hle_libc.cpp -- glibc (x86-64) as the program sees it, answered by the host's libc.
//
// Most calls pass straight through: both sides are LP64 Linux, so integer
// and pointer arguments mean the same thing and most structures have the
// same layout. The functions here that do more are the ones where glibc's
// x86-64 ABI and the host's differ: struct stat, sysconf and open() flag
// values, the size of pthread attribute objects, glibc's locale objects
// (which libstdc++'s "gnu" locale model reads directly), long double
// results (returned on the x87 stack), and anything that calls back into
// the program.

#include "rt.h"

#include <ctype.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <locale.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>
#include <utime.h>
#include <wchar.h>
#include <wctype.h>

#include <mutex>

/* ── memory and strings: straight through ─────────────────────────────── */

HLE(malloc) { RET(malloc(A0)); }
HLE(free) { free(PTR(A0)); }
HLE(realloc) { RET(realloc(PTR(A0), A1)); }
HLE(memcpy) { RET(memcpy(PTR(A0), PTR(A1), A2)); }
HLE(memmove) { RET(memmove(PTR(A0), PTR(A1), A2)); }
HLE(memset) { RET(memset(PTR(A0), (int)A1, A2)); }
HLE(memcmp) { RET((int64_t)memcmp(PTR(A0), PTR(A1), A2)); }
HLE(memchr) { RET(memchr(PTR(A0), (int)A1, A2)); }
HLE(__memcpy_chk) { RET(memcpy(PTR(A0), PTR(A1), A2)); }
HLE(__memmove_chk) { RET(memmove(PTR(A0), PTR(A1), A2)); }
HLE(__memset_chk) { RET(memset(PTR(A0), (int)A1, A2)); }
HLE(strlen) { RET(strlen(CSTR(A0))); }
HLE(strcmp) { RET((int64_t)strcmp(CSTR(A0), CSTR(A1))); }
HLE(strncmp) { RET((int64_t)strncmp(CSTR(A0), CSTR(A1), A2)); }
HLE(strcasecmp) { RET((int64_t)strcasecmp(CSTR(A0), CSTR(A1))); }
HLE(strncasecmp) { RET((int64_t)strncasecmp(CSTR(A0), CSTR(A1), A2)); }
HLE(strcpy) { RET(strcpy((char*)PTR(A0), CSTR(A1))); }
HLE(strncpy) { RET(strncpy((char*)PTR(A0), CSTR(A1), A2)); }
HLE(strchr) { RET(strchr(CSTR(A0), (int)A1)); }
HLE(strrchr) { RET(strrchr(CSTR(A0), (int)A1)); }
HLE(strstr) { RET(strstr(CSTR(A0), CSTR(A1))); }
HLE(strspn) { RET(strspn(CSTR(A0), CSTR(A1))); }
HLE(strcspn) { RET(strcspn(CSTR(A0), CSTR(A1))); }
HLE(strerror) { RET(strerror((int)A0)); }
HLE(strsignal) { RET(strsignal((int)A0)); }
HLE(strtol) { RET(strtol(CSTR(A0), (char**)PTR(A1), (int)A2)); }
HLE(strtoul) { RET(strtoul(CSTR(A0), (char**)PTR(A1), (int)A2)); }
HLE(strtod) { RETD(strtod(CSTR(A0), (char**)PTR(A1))); }
HLE(strtof) { RETF(strtof(CSTR(A0), (char**)PTR(A1))); }
HLE(__strtod_l) { RETD(strtod(CSTR(A0), (char**)PTR(A1))); }
HLE(__strtof_l) { RETF(strtof(CSTR(A0), (char**)PTR(A1))); }
/* long double comes back on the x87 stack. */
HLE(strtold_l) { x87_push(c, strtod(CSTR(A0), (char**)PTR(A1))); }
HLE(__strcoll_l) { RET((int64_t)strcmp(CSTR(A0), CSTR(A1))); }
HLE(__strxfrm_l) {
    size_t n = strlen(CSTR(A1));
    if (A2 > n) memcpy(PTR(A0), PTR(A1), n + 1);
    RET(n);
}
HLE(tolower) { RET((int64_t)tolower((int)A0)); }
HLE(toupper) { RET((int64_t)toupper((int)A0)); }
HLE(qsort) {
    // The comparator is guest code: sort here, calling back into the program.
    uint64_t base = A0, n = A1, size = A2, cmp = A3;
    static thread_local Ctx* qctx;
    static thread_local uint64_t qcmp;
    Ctx* saved_ctx = qctx;
    uint64_t saved_cmp = qcmp;
    qctx = c;
    qcmp = cmp;
    qsort(PTR(base), n, size, [](const void* a, const void* b) -> int {
        return (int)(int32_t)rt_guest_call2(qctx, qcmp, (uint64_t)(uintptr_t)a, (uint64_t)(uintptr_t)b);
    });
    qctx = saved_ctx;
    qcmp = saved_cmp;
}

/* wide characters: wchar_t, wint_t and mbstate_t have the same size on both sides. */
HLE(wcslen) { RET(wcslen((const wchar_t*)PTR(A0))); }
HLE(wcscmp) { RET((int64_t)wcscmp((const wchar_t*)PTR(A0), (const wchar_t*)PTR(A1))); }
HLE(wmemchr) { RET(wmemchr((const wchar_t*)PTR(A0), (wchar_t)A1, A2)); }
HLE(wmemcmp) { RET((int64_t)wmemcmp((const wchar_t*)PTR(A0), (const wchar_t*)PTR(A1), A2)); }
HLE(wmemcpy) { RET(wmemcpy((wchar_t*)PTR(A0), (const wchar_t*)PTR(A1), A2)); }
HLE(wmemmove) { RET(wmemmove((wchar_t*)PTR(A0), (const wchar_t*)PTR(A1), A2)); }
HLE(wmemset) { RET(wmemset((wchar_t*)PTR(A0), (wchar_t)A1, A2)); }
HLE(btowc) { RET((int64_t)(int32_t)btowc((int)A0)); }
HLE(wctob) { RET((int64_t)wctob((wint_t)A0)); }
HLE(mbrtowc) { RET(mbrtowc((wchar_t*)PTR(A0), CSTR(A1), A2, (mbstate_t*)PTR(A3))); }
HLE(wcrtomb) { RET(wcrtomb((char*)PTR(A0), (wchar_t)A1, (mbstate_t*)PTR(A2))); }
HLE(mbsrtowcs) { RET(mbsrtowcs((wchar_t*)PTR(A0), (const char**)PTR(A1), A2, (mbstate_t*)PTR(A3))); }
HLE(mbsnrtowcs) { RET(mbsnrtowcs((wchar_t*)PTR(A0), (const char**)PTR(A1), A2, A3, (mbstate_t*)PTR(A4))); }
HLE(wcsnrtombs) { RET(wcsnrtombs((char*)PTR(A0), (const wchar_t**)PTR(A1), A2, A3, (mbstate_t*)PTR(A4))); }
HLE(__ctype_get_mb_cur_max) { RET(1); }
HLE(__towlower_l) { RET((int64_t)towlower((wint_t)A0)); }
HLE(__towupper_l) { RET((int64_t)towupper((wint_t)A0)); }
HLE(__wctype_l) { RET((uint64_t)wctype(CSTR(A0))); }
HLE(__iswctype_l) { RET((int64_t)iswctype((wint_t)A0, (wctype_t)A1)); }
HLE(__wcscoll_l) { RET((int64_t)wcscmp((const wchar_t*)PTR(A0), (const wchar_t*)PTR(A1))); }
HLE(__wcsxfrm_l) {
    size_t n = wcslen((const wchar_t*)PTR(A1));
    if (A2 > n) wmemcpy((wchar_t*)PTR(A0), (const wchar_t*)PTR(A1), n + 1);
    RET(n);
}

/* ── locales ──────────────────────────────────────────────────────────────
 * libstdc++'s gnu locale model reads glibc's struct __locale_struct
 * directly (its ctype tables), so a locale handed to the program has to be
 * one, laid out as glibc lays it out on x86-64. Only "C" is offered. */

namespace {
struct GlibcLocale {
    uint64_t locales[13];
    const uint16_t* ctype_b;
    const int32_t* ctype_tolower;
    const int32_t* ctype_toupper;
    const char* names[13];
};
uint16_t g_ctype_b[384];
int32_t g_ctype_lower[384], g_ctype_upper[384];
GlibcLocale g_c_locale;

void init_locale() {
    // glibc's ctype bits, little-endian order (_ISbit): upper 0x100, lower 0x200,
    // alpha 0x400, digit 0x800, xdigit 0x1000, space 0x2000, print 0x4000,
    // graph 0x8000, blank 0x1, cntrl 0x2, punct 0x4, alnum 0x8.
    for (int i = -128; i < 256; i++) {
        int ch = i < 0 ? i + 256 : i;
        uint16_t b = 0;
        if (ch < 128) {
            if (isupper(ch)) b |= 0x100;
            if (islower(ch)) b |= 0x200;
            if (isalpha(ch)) b |= 0x400;
            if (isdigit(ch)) b |= 0x800;
            if (isxdigit(ch)) b |= 0x1000;
            if (isspace(ch)) b |= 0x2000;
            if (isprint(ch)) b |= 0x4000;
            if (isgraph(ch)) b |= 0x8000;
            if (ch == ' ' || ch == '\t') b |= 0x1;
            if (iscntrl(ch)) b |= 0x2;
            if (ispunct(ch)) b |= 0x4;
            if (isalnum(ch)) b |= 0x8;
        }
        g_ctype_b[i + 128] = b;
        g_ctype_lower[i + 128] = ch < 128 && i >= 0 ? tolower(ch) : i;
        g_ctype_upper[i + 128] = ch < 128 && i >= 0 ? toupper(ch) : i;
    }
    g_c_locale.ctype_b = g_ctype_b + 128;
    g_c_locale.ctype_tolower = g_ctype_lower + 128;
    g_c_locale.ctype_toupper = g_ctype_upper + 128;
    for (auto& n : g_c_locale.names) n = "C";
}
} // namespace

HLE(__newlocale) { RET(&g_c_locale); }
HLE(__duplocale) { RET(&g_c_locale); }
HLE(__freelocale) {}
HLE(__uselocale) { RET(&g_c_locale); }
HLE(setlocale) { RET("C"); }
HLE(__nl_langinfo_l) {
    // glibc's item numbers: (category << 16) | index.
    switch ((uint32_t)A0) {
    case 0x10000: RET("."); return;             // RADIXCHAR
    case 0x10001: RET(""); return;              // THOUSEP
    case 0x0000e: RET("ANSI_X3.4-1968"); return; // CODESET
    default: RET(""); return;
    }
}
HLE(gettext) { RET(A0); }
HLE(bindtextdomain) { RET(A1); }
HLE(textdomain) { RET(A0 ? A0 : (uint64_t)(uintptr_t)"messages"); }

/* ── stdio ─────────────────────────────────────────────────────────────── */

HLE(fopen) { RET(fopen(CSTR(A0), CSTR(A1))); }
HLE(fopen64) { RET(fopen(CSTR(A0), CSTR(A1))); }
HLE(fdopen) { RET(fdopen((int)A0, CSTR(A1))); }
HLE(fclose) { RET((int64_t)fclose((FILE*)PTR(A0))); }
HLE(fread) { RET(fread(PTR(A0), A1, A2, (FILE*)PTR(A3))); }
HLE(fwrite) { RET(fwrite(PTR(A0), A1, A2, (FILE*)PTR(A3))); }
HLE(fseek) { RET((int64_t)fseek((FILE*)PTR(A0), (long)A1, (int)A2)); }
HLE(fseeko64) { RET((int64_t)fseeko((FILE*)PTR(A0), (off_t)A1, (int)A2)); }
HLE(ftell) { RET((int64_t)ftell((FILE*)PTR(A0))); }
HLE(ftello64) { RET((int64_t)ftello((FILE*)PTR(A0))); }
HLE(fflush) { RET((int64_t)fflush((FILE*)PTR(A0))); }
HLE(fputs) { RET((int64_t)fputs(CSTR(A0), (FILE*)PTR(A1))); }
HLE(fputc) { RET((int64_t)fputc((int)A0, (FILE*)PTR(A1))); }
HLE(putc) { RET((int64_t)putc((int)A0, (FILE*)PTR(A1))); }
HLE(getc) { RET((int64_t)getc((FILE*)PTR(A0))); }
HLE(ungetc) { RET((int64_t)ungetc((int)A0, (FILE*)PTR(A1))); }
HLE(getwc) { RET((int64_t)getwc((FILE*)PTR(A0))); }
HLE(putwc) { RET((int64_t)putwc((wchar_t)A0, (FILE*)PTR(A1))); }
HLE(ungetwc) { RET((int64_t)ungetwc((wint_t)A0, (FILE*)PTR(A1))); }
HLE(setvbuf) { RET((int64_t)setvbuf((FILE*)PTR(A0), (char*)PTR(A1), (int)A2, A3)); }
HLE(fileno) { RET((int64_t)fileno((FILE*)PTR(A0))); }
HLE(perror) { rt_log("perror: %s: %s", A0 ? CSTR(A0) : "", strerror(errno)); }
HLE(remove) { RET((int64_t)remove(CSTR(A0))); }
HLE(rename) { RET((int64_t)rename(CSTR(A0), CSTR(A1))); }

/* ── files, directories, processes ─────────────────────────────────────── */

namespace {
/* glibc's x86-64 struct stat. */
struct GuestStat {
    uint64_t dev, ino, nlink;
    uint32_t mode, uid, gid, pad0;
    uint64_t rdev;
    int64_t size, blksize, blocks;
    int64_t atime, atime_ns, mtime, mtime_ns, ctime, ctime_ns;
    int64_t reserved[3];
};
static_assert(sizeof(GuestStat) == 144, "glibc x86-64 struct stat is 144 bytes");

int put_stat(int r, const struct stat& st, uint64_t out) {
    if (r != 0) return r;
    GuestStat g = {};
    g.dev = st.st_dev; g.ino = st.st_ino; g.nlink = st.st_nlink;
    g.mode = st.st_mode; g.uid = st.st_uid; g.gid = st.st_gid;
    g.rdev = st.st_rdev; g.size = st.st_size; g.blksize = st.st_blksize; g.blocks = st.st_blocks;
    g.atime = st.st_atim.tv_sec; g.atime_ns = st.st_atim.tv_nsec;
    g.mtime = st.st_mtim.tv_sec; g.mtime_ns = st.st_mtim.tv_nsec;
    g.ctime = st.st_ctim.tv_sec; g.ctime_ns = st.st_ctim.tv_nsec;
    memcpy(PTR(out), &g, sizeof g);
    return 0;
}

/* open() flags whose values differ between x86-64 and arm64. */
int open_flags(uint64_t f) {
    int r = (int)(f & ~(0200000 | 0400000 | 040000 | 0100000));
    if (f & 0200000) r |= O_DIRECTORY;
    if (f & 0400000) r |= O_NOFOLLOW;
    if (f & 040000) r |= O_DIRECT;
    return r;
}
} // namespace

HLE(__xstat) { struct stat st; int r = stat(CSTR(A1), &st); RET((int64_t)put_stat(r, st, A2)); }
HLE(__lxstat) { struct stat st; int r = lstat(CSTR(A1), &st); RET((int64_t)put_stat(r, st, A2)); }
HLE(__fxstat) { struct stat st; int r = fstat((int)A1, &st); RET((int64_t)put_stat(r, st, A2)); }
HLE(__fxstat64) { struct stat st; int r = fstat((int)A1, &st); RET((int64_t)put_stat(r, st, A2)); }
HLE(open) { RET((int64_t)open(CSTR(A0), open_flags(A1), (mode_t)A2)); }
HLE(close) { RET((int64_t)close((int)A0)); }
HLE(read) { RET((int64_t)read((int)A0, PTR(A1), A2)); }
HLE(__read_chk) { RET((int64_t)read((int)A0, PTR(A1), A2)); }
HLE(write) { RET((int64_t)write((int)A0, PTR(A1), A2)); }
HLE(writev) { RET((int64_t)writev((int)A0, (const struct iovec*)PTR(A1), (int)A2)); }
HLE(pread) { RET((int64_t)pread((int)A0, PTR(A1), A2, (off_t)A3)); }
HLE(lseek) { RET((int64_t)lseek((int)A0, (off_t)A1, (int)A2)); }
HLE(lseek64) { RET((int64_t)lseek((int)A0, (off_t)A1, (int)A2)); }
HLE(fcntl) { RET((int64_t)fcntl((int)A0, (int)A1, A2)); }
HLE(ioctl) { RET((int64_t)ioctl((int)A0, (int)A1, A2)); }
HLE(dup) { RET((int64_t)dup((int)A0)); }
HLE(pipe) { RET((int64_t)pipe((int*)PTR(A0))); }
HLE(poll) { RET((int64_t)poll((struct pollfd*)PTR(A0), (nfds_t)A1, (int)A2)); }
HLE(select) { RET((int64_t)select((int)A0, (fd_set*)PTR(A1), (fd_set*)PTR(A2), (fd_set*)PTR(A3), (struct timeval*)PTR(A4))); }
HLE(__fdelt_chk) { RET(A0 / (8 * sizeof(long))); }
HLE(access) { RET((int64_t)access(CSTR(A0), (int)A1)); }
HLE(mkdir) { RET((int64_t)mkdir(CSTR(A0), (mode_t)A1)); }
HLE(rmdir) { RET((int64_t)rmdir(CSTR(A0))); }
HLE(unlink) { RET((int64_t)unlink(CSTR(A0))); }
HLE(utime) { RET((int64_t)utime(CSTR(A0), (const struct utimbuf*)PTR(A1))); }
HLE(fdatasync) { RET((int64_t)fdatasync((int)A0)); }
HLE(opendir) { RET(opendir(CSTR(A0))); }
HLE(readdir) { RET(readdir((DIR*)PTR(A0))); }     /* struct dirent matches: both are the kernel's dirent64 */
HLE(closedir) { RET((int64_t)closedir((DIR*)PTR(A0))); }
HLE(readlink) {
    // The program finds its own directory through /proc/self/exe.
    if (strcmp(CSTR(A0), "/proc/self/exe") == 0 && g_config.exe_path) {
        size_t n = strlen(g_config.exe_path);
        if (n > A2) n = A2;
        memcpy(PTR(A1), g_config.exe_path, n);
        RET(n);
        return;
    }
    RET((int64_t)readlink(CSTR(A0), (char*)PTR(A1), A2));
}
HLE(getenv) { RET(getenv(CSTR(A0))); }
HLE(getpid) { RET((int64_t)getpid()); }
HLE(kill) { RET((int64_t)kill((pid_t)A0, (int)A1)); }
HLE(fork) { errno = ENOSYS; RET(-1); }
HLE(execv) { errno = ENOSYS; RET(-1); }
HLE(inotify_init) { RET((int64_t)inotify_init()); }
HLE(inotify_add_watch) { RET((int64_t)inotify_add_watch((int)A0, CSTR(A1), (uint32_t)A2)); }
HLE(getrlimit) { RET((int64_t)getrlimit((int)A0, (struct rlimit*)PTR(A1))); }
HLE(getpriority) { RET((int64_t)getpriority((int)A0, (id_t)A1)); }
HLE(setpriority) { RET((int64_t)setpriority((int)A0, (id_t)A1, (int)A2)); }
HLE(sched_yield) { RET((int64_t)sched_yield()); }
HLE(sched_getaffinity) { RET((int64_t)sched_getaffinity((pid_t)A0, A1, (cpu_set_t*)PTR(A2))); }
HLE(sched_setaffinity) { RET((int64_t)sched_setaffinity((pid_t)A0, A1, (const cpu_set_t*)PTR(A2))); }
HLE(sysconf) {
    // glibc's _SC_ numbers are not bionic's.
    switch ((int)A0) {
    case 2: RET(sysconf(_SC_CLK_TCK)); return;
    case 30: RET(sysconf(_SC_PAGESIZE)); return;
    case 83: RET(sysconf(_SC_NPROCESSORS_CONF)); return;
    case 84: RET(sysconf(_SC_NPROCESSORS_ONLN)); return;
    case 85: RET(sysconf(_SC_PHYS_PAGES)); return;
    case 86: RET(sysconf(_SC_AVPHYS_PAGES)); return;
    default: rt_log("sysconf(%d): not translated", (int)A0); RET(-1); return;
    }
}
HLE(syscall) {
    // x86-64 syscall numbers, for the few a program makes directly.
    switch ((int)A0) {
    case 186: RET((int64_t)gettid()); return;                                   // gettid
    case 202: RET(syscall(SYS_futex, A1, A2, A3, A4, A5, STK(0))); return;     // futex
    default: rt_log("syscall(%d): not translated", (int)A0); errno = ENOSYS; RET(-1); return;
    }
}
HLE(__errno_location) { RET(&errno); }
HLE(__libc_start_main) {
    // main, argc, argv, init, fini, rtld_fini, stack_end
    uint64_t main_fn = A0, argc = (uint32_t)A1, argv = A2, init = A3;
    uint64_t envp = argv + 8 * (argc + 1);
    if (init) rt_guest_call3(c, init, argc, argv, envp);
    uint64_t r = rt_guest_call3(c, main_fn, argc, argv, envp);
    rt_log("main returned %d", (int)r);
    fflush(nullptr);
    exit((int)r);
}
HLE(abort) { rt_fatal(c, "the program called abort()"); }
HLE(exit) {
    rt_log("the program exited with status %d", (int)A0);
    fflush(nullptr);
    exit((int)A0);
}
HLE(__assert_fail) { rt_fatal(c, "assertion failed: %s (%s:%d, %s)", CSTR(A0), CSTR(A1), (int)A2, A3 ? CSTR(A3) : ""); }
HLE(__stack_chk_fail) { rt_fatal(c, "stack smashing detected"); }
HLE(__cxa_atexit) { RET(0); }
HLE(backtrace) { RET(0); }
HLE(backtrace_symbols) { RET(0); }
HLE(sigemptyset) { memset(PTR(A0), 0, 128); RET(0); }
HLE(sigaction) { if (A2) memset(PTR(A2), 0, 152); RET(0); }      /* the program's handlers are not installed */
HLE(__sysv_signal) { RET(0); }

/* ── time ──────────────────────────────────────────────────────────────── */

HLE(time) { RET((int64_t)time((time_t*)PTR(A0))); }
HLE(gettimeofday) { RET((int64_t)gettimeofday((struct timeval*)PTR(A0), nullptr)); }
HLE(clock_gettime) { RET((int64_t)clock_gettime((clockid_t)A0, (struct timespec*)PTR(A1))); }
HLE(nanosleep) { RET((int64_t)nanosleep((const struct timespec*)PTR(A0), (struct timespec*)PTR(A1))); }
HLE(localtime) { RET(localtime((const time_t*)PTR(A0))); }
HLE(localtime_r) { RET(localtime_r((const time_t*)PTR(A0), (struct tm*)PTR(A1))); }
HLE(gmtime_r) { RET(gmtime_r((const time_t*)PTR(A0), (struct tm*)PTR(A1))); }
HLE(strftime) { RET(strftime((char*)PTR(A0), A1, CSTR(A2), (const struct tm*)PTR(A3))); }
HLE(__strftime_l) { RET(strftime((char*)PTR(A0), A1, CSTR(A2), (const struct tm*)PTR(A3))); }
HLE(__wcsftime_l) { RET(wcsftime((wchar_t*)PTR(A0), A1, (const wchar_t*)PTR(A2), (const struct tm*)PTR(A3))); }
HLE(rand) { RET((int64_t)rand()); }
HLE(srand) { srand((unsigned)A0); }

/* ── libm: floating-point arguments and results are in xmm registers ───── */

HLE(acosf) { RETF(acosf(F0)); }
HLE(asinf) { RETF(asinf(F0)); }
HLE(atanf) { RETF(atanf(F0)); }
HLE(atan2f) { RETF(atan2f(F0, F1)); }
HLE(cosf) { RETF(cosf(F0)); }
HLE(sinf) { RETF(sinf(F0)); }
HLE(tanf) { RETF(tanf(F0)); }
HLE(sincosf) { float s, co; sincosf(F0, &s, &co); STF(A0, s); STF(A1, co); }
HLE(expf) { RETF(expf(F0)); }
HLE(logf) { RETF(logf(F0)); }
HLE(log10) { RETD(log10(D0)); }
HLE(pow) { RETD(pow(D0, D1)); }
HLE(powf) { RETF(powf(F0, F1)); }
HLE(sqrtf) { RETF(sqrtf(F0)); }
HLE(ceil) { RETD(ceil(D0)); }
HLE(ceilf) { RETF(ceilf(F0)); }
HLE(floor) { RETD(floor(D0)); }
HLE(floorf) { RETF(floorf(F0)); }
HLE(roundf) { RETF(roundf(F0)); }
HLE(truncf) { RETF(truncf(F0)); }
HLE(fmod) { RETD(fmod(D0, D1)); }
HLE(fmodf) { RETF(fmodf(F0, F1)); }
HLE(frexp) { int e; RETD(frexp(D0, &e)); ST32(A0, (uint32_t)e); }
HLE(ldexpf) { RETF(ldexpf(F0, (int)A0)); }
HLE(modf) { double ip; RETD(modf(D0, &ip)); STD(A0, ip); }
HLE(__isinf) { RET((int64_t)(isinf(D0) ? (D0 > 0 ? 1 : -1) : 0)); }
HLE(__isnan) { RET((int64_t)(isnan(D0) ? 1 : 0)); }

/* ── threads ───────────────────────────────────────────────────────────── */

namespace {
/* glibc's x86-64 pthread_mutexattr_t and pthread_condattr_t are 4 bytes; the
 * host's are 8. The program's are emulated in place: the 4 bytes hold the
 * mutex kind, and a mutex is initialised from it. */
constexpr int kGuestRecursive = 1, kGuestErrorCheck = 2;

struct Start { uint64_t fn, arg; size_t stack; };

void* thread_main(void* p) {
    Start s = *(Start*)p;
    delete (Start*)p;
    Ctx* c = rt_ctx_create(s.stack);
    rt_set_current(c);
    uint64_t r = rt_guest_call1(c, s.fn, s.arg);
    rt_ctx_destroy(c);
    rt_set_current(nullptr);
    return PTR(r);
}

struct GuestAttr { size_t stack; int detached; };
} // namespace

HLE(pthread_mutexattr_init) { ST32(A0, 0); RET(0); }
HLE(pthread_mutexattr_destroy) { RET(0); }
HLE(pthread_mutexattr_settype) { ST32(A0, (uint32_t)A1); RET(0); }
HLE(pthread_mutex_init) {
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    if (A1) {
        uint32_t kind = LD32(A1);
        if (kind == kGuestRecursive) pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
        else if (kind == kGuestErrorCheck) pthread_mutexattr_settype(&a, PTHREAD_MUTEX_ERRORCHECK);
    }
    RET((int64_t)pthread_mutex_init((pthread_mutex_t*)PTR(A0), &a));
    pthread_mutexattr_destroy(&a);
}
HLE(pthread_mutex_destroy) { RET((int64_t)pthread_mutex_destroy((pthread_mutex_t*)PTR(A0))); }
HLE(pthread_mutex_lock) { RET((int64_t)pthread_mutex_lock((pthread_mutex_t*)PTR(A0))); }
HLE(pthread_mutex_unlock) { RET((int64_t)pthread_mutex_unlock((pthread_mutex_t*)PTR(A0))); }
HLE(pthread_mutex_timedlock) { RET((int64_t)pthread_mutex_timedlock((pthread_mutex_t*)PTR(A0), (const struct timespec*)PTR(A1))); }
HLE(pthread_cond_init) { RET((int64_t)pthread_cond_init((pthread_cond_t*)PTR(A0), nullptr)); }
HLE(pthread_cond_destroy) { RET((int64_t)pthread_cond_destroy((pthread_cond_t*)PTR(A0))); }
HLE(pthread_cond_signal) { RET((int64_t)pthread_cond_signal((pthread_cond_t*)PTR(A0))); }
HLE(pthread_cond_broadcast) { RET((int64_t)pthread_cond_broadcast((pthread_cond_t*)PTR(A0))); }
HLE(pthread_cond_wait) { RET((int64_t)pthread_cond_wait((pthread_cond_t*)PTR(A0), (pthread_mutex_t*)PTR(A1))); }
HLE(pthread_cond_timedwait) {
    RET((int64_t)pthread_cond_timedwait((pthread_cond_t*)PTR(A0), (pthread_mutex_t*)PTR(A1), (const struct timespec*)PTR(A2)));
}
/* pthread_attr_t is 56 bytes on both sides; only what create needs is kept, in its first words. */
HLE(pthread_attr_init) { memset(PTR(A0), 0, 56); ((GuestAttr*)PTR(A0))->stack = 8u << 20; RET(0); }
HLE(pthread_attr_destroy) { RET(0); }
HLE(pthread_attr_setstacksize) { ((GuestAttr*)PTR(A0))->stack = A1; RET(0); }
HLE(pthread_attr_setdetachstate) { ((GuestAttr*)PTR(A0))->detached = (int)A1; RET(0); }
HLE(pthread_attr_setschedpolicy) { RET(0); }
HLE(pthread_attr_setschedparam) { RET(0); }
HLE(pthread_getschedparam) { ST32(A2, 0); ST32(A1, 0); RET(0); }
HLE(pthread_create) {
    GuestAttr ga = {8u << 20, 0};
    if (A1) ga = *(GuestAttr*)PTR(A1);
    pthread_attr_t a;
    pthread_attr_init(&a);
    if (ga.detached) pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&a, 16u << 20);   // lifted calls nest on the host stack as the program's do on its own
    pthread_t t;
    auto* s = new Start{A2, A3, ga.stack ? ga.stack : (8u << 20)};
    int r = pthread_create(&t, &a, thread_main, s);
    pthread_attr_destroy(&a);
    if (r == 0) ST64(A0, (uint64_t)t); else delete s;
    RET((int64_t)r);
}
HLE(pthread_join) {
    void* ret = nullptr;
    int r = pthread_join((pthread_t)A0, &ret);
    if (A1) ST64(A1, (uint64_t)(uintptr_t)ret);
    RET((int64_t)r);
}
HLE(pthread_exit) {
    Ctx* cur = rt_current();
    rt_set_current(nullptr);
    if (cur) rt_ctx_destroy(cur);
    pthread_exit(PTR(A0));
}
HLE(pthread_self) { RET((uint64_t)pthread_self()); }
HLE(pthread_setname_np) { RET((int64_t)pthread_setname_np((pthread_t)A0, CSTR(A1))); }
HLE(pthread_key_create) {
    // Destructors are guest code and are not run at thread exit.
    pthread_key_t k;
    int r = pthread_key_create(&k, nullptr);
    if (r == 0) ST32(A0, (uint32_t)k);
    RET((int64_t)r);
}
HLE(__pthread_key_create) { hle_pthread_key_create(c); }
HLE(pthread_getspecific) { RET(pthread_getspecific((pthread_key_t)(uint32_t)A0)); }
HLE(pthread_setspecific) { RET((int64_t)pthread_setspecific((pthread_key_t)(uint32_t)A0, PTR(A1))); }
HLE(pthread_once) {
    // The init routine is guest code: run it here, once, under a lock.
    static std::recursive_mutex once_lock;
    std::lock_guard<std::recursive_mutex> l(once_lock);
    uint64_t once = A0, fn = A1;
    if (LD32(once) == 0) {
        ST32(once, 1);
        rt_guest_call0(c, fn);
        ST32(once, 2);
    }
    RET(0);
}
HLE(sem_init) { RET((int64_t)sem_init((sem_t*)PTR(A0), (int)A1, (unsigned)A2)); }
HLE(sem_destroy) { RET((int64_t)sem_destroy((sem_t*)PTR(A0))); }
HLE(sem_post) { RET((int64_t)sem_post((sem_t*)PTR(A0))); }
HLE(sem_wait) { RET((int64_t)sem_wait((sem_t*)PTR(A0))); }
HLE(sem_timedwait) { RET((int64_t)sem_timedwait((sem_t*)PTR(A0), (const struct timespec*)PTR(A1))); }

/* ── the dynamic loader ────────────────────────────────────────────────── */

HLE(__tls_get_addr) {
    // Module 1 is the program; its block ends at the thread pointer.
    uint64_t align = g_image.tls_align > 64 ? g_image.tls_align : 64;
    uint64_t tls = (g_image.tls_memsz + align - 1) & ~(align - 1);
    RET(c->fs_base - tls + LD64(A0 + 8));
}
HLE(dl_iterate_phdr) {
    // One object, the program: what the program's own unwinder needs to find .eh_frame_hdr.
    struct { uint64_t addr, name, phdr; uint16_t phnum; uint16_t pad[3]; uint64_t adds, subs, modid, tlsdata; } info = {};
    info.name = (uint64_t)(uintptr_t)"";
    info.phdr = g_image.phdr;
    info.phnum = (uint16_t)g_image.phnum;
    info.adds = 1;
    info.modid = 1;
    static thread_local uint8_t buf[64];
    memcpy(buf, &info, sizeof info);
    RET(rt_guest_call3(c, A0, (uint64_t)(uintptr_t)buf, sizeof info, A1));
}

/* Data objects a shared library would have defined. */
namespace {
uint64_t g_stdin_cell, g_new_handler_cell;
}

uint64_t hle_data_symbol(const char* name) {
    if (!strcmp(name, "stdin")) return (uint64_t)(uintptr_t)&g_stdin_cell;
    if (!strcmp(name, "__new_handler")) return (uint64_t)(uintptr_t)&g_new_handler_cell;
    return 0;
}

bool hle_cxxabi_copy_symbol(const char* name, uint64_t addr, uint64_t size);

bool hle_copy_symbol(const char* name, uint64_t addr, uint64_t size) {
    if (!strcmp(name, "stdout")) { ST64(addr, (uint64_t)(uintptr_t)stdout); return true; }
    if (!strcmp(name, "stderr")) { ST64(addr, (uint64_t)(uintptr_t)stderr); return true; }
    if (!strcmp(name, "stdin")) { ST64(addr, (uint64_t)(uintptr_t)stdin); return true; }
    return hle_cxxabi_copy_symbol(name, addr, size);
}

void hle_cxxabi_init();

void hle_init() {
    init_locale();
    g_stdin_cell = (uint64_t)(uintptr_t)stdin;
    hle_cxxabi_init();
}
