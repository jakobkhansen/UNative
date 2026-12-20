/* Platform layer: logging, mutexes, clock, read-only file mapping, string helpers. */
#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include "ak_common.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <fcntl.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#endif
#if defined(__ANDROID__)
#include <android/log.h>
#endif

int ak_log_level = AKLOG_INFO;
static int g_log_inited;

static void log_init(void)
{
    const char *e = getenv("AKSTANDIN_LOG");
    if (e && *e >= '0' && *e <= '3') ak_log_level = *e - '0';
    g_log_inited = 1;
}

void ak_log(int level, const char *fmt, ...)
{
    if (!g_log_inited) log_init();
    if (level < ak_log_level) return;
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
#if defined(__ANDROID__)
    static const int prio[] = { ANDROID_LOG_DEBUG, ANDROID_LOG_INFO, ANDROID_LOG_WARN, ANDROID_LOG_ERROR };
    __android_log_write(prio[level & 3], "AkStandin", buf);
#else
    static const char *tag[] = { "D", "I", "W", "E" };
    fprintf(stderr, "[AkStandin %s] %s\n", tag[level & 3], buf);
#endif
}

#define MAX_STUB_LOG 256
static const char *g_stub_seen[MAX_STUB_LOG];
static int g_nstub_seen;

void ak_stub_called(const char *name)
{
    /* racy but harmless: at worst a name is logged twice */
    for (int i = 0; i < g_nstub_seen; i++)
        if (g_stub_seen[i] == name) return;
    if (g_nstub_seen < MAX_STUB_LOG) g_stub_seen[g_nstub_seen++] = name;
    AKLOGI("stub export called: %s", name);
}

void *ak_calloc(size_t n)
{
    return calloc(1, n ? n : 1);
}

ak_wchar *ak_wstr_dup(const ak_wchar *s)
{
    if (!s) return NULL;
    size_t n = 0;
    while (s[n]) n++;
    ak_wchar *d = (ak_wchar *)malloc((n + 1) * sizeof *d);
    if (d) memcpy(d, s, (n + 1) * sizeof *d);
    return d;
}

ak_wchar *ak_wstr_from_utf8(const char *s)
{
    if (!s) return NULL;
    size_t n = strlen(s);
    ak_wchar *d = (ak_wchar *)malloc((n + 1) * sizeof *d);
    if (!d) return NULL;
    size_t o = 0;
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        uint32_t c = *p++;
        if (c >= 0xC0) {
            int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1;
            c &= 0x3F >> extra;
            while (extra-- && (*p & 0xC0) == 0x80) c = (c << 6) | (*p++ & 0x3F);
        }
        if (c >= 0x10000) {
            c -= 0x10000;
            d[o++] = (ak_wchar)(0xD800 + (c >> 10));
            d[o++] = (ak_wchar)(0xDC00 + (c & 0x3FF));
        } else
            d[o++] = (ak_wchar)c;
        if (o >= n) break;
    }
    d[o] = 0;
    return d;
}

char *ak_wstr_to_utf8(const ak_wchar *s, char *buf, size_t cap)
{
    size_t o = 0;
    if (!cap) return buf;
    while (s && *s) {
        uint32_t c = *s++;
        if (c >= 0xD800 && c < 0xDC00 && *s >= 0xDC00 && *s < 0xE000) c = 0x10000 + ((c - 0xD800) << 10) + (*s++ - 0xDC00);
        char t[4];
        int k;
        if (c < 0x80) { t[0] = (char)c; k = 1; }
        else if (c < 0x800) { t[0] = (char)(0xC0 | c >> 6); t[1] = (char)(0x80 | (c & 0x3F)); k = 2; }
        else if (c < 0x10000) { t[0] = (char)(0xE0 | c >> 12); t[1] = (char)(0x80 | ((c >> 6) & 0x3F)); t[2] = (char)(0x80 | (c & 0x3F)); k = 3; }
        else { t[0] = (char)(0xF0 | c >> 18); t[1] = (char)(0x80 | ((c >> 12) & 0x3F)); t[2] = (char)(0x80 | ((c >> 6) & 0x3F)); t[3] = (char)(0x80 | (c & 0x3F)); k = 4; }
        if (o + k >= cap) break;
        memcpy(buf + o, t, k);
        o += k;
    }
    buf[o] = 0;
    return buf;
}

uint32_t ak_hash_name(const char *s)
{
    uint32_t h = 2166136261u;
    for (; s && *s; s++) {
        h *= 16777619u;
        h ^= (uint32_t)(unsigned char)tolower((unsigned char)*s);
    }
    return h;
}

/* ---------------------------------------------------------------- mutex, clock */
#if defined(_WIN32)
void ak_mutex_init(ak_mutex *m)
{
    CRITICAL_SECTION *cs = (CRITICAL_SECTION *)malloc(sizeof *cs);
    InitializeCriticalSection(cs);
    m->impl = cs;
}
void ak_mutex_destroy(ak_mutex *m)
{
    if (!m->impl) return;
    DeleteCriticalSection((CRITICAL_SECTION *)m->impl);
    free(m->impl);
    m->impl = NULL;
}
void ak_mutex_lock(ak_mutex *m) { EnterCriticalSection((CRITICAL_SECTION *)m->impl); }
void ak_mutex_unlock(ak_mutex *m) { LeaveCriticalSection((CRITICAL_SECTION *)m->impl); }
double ak_now_sec(void)
{
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)f.QuadPart;
}
#else
void ak_mutex_init(ak_mutex *m)
{
    pthread_mutex_t *p = (pthread_mutex_t *)malloc(sizeof *p);
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(p, &a);
    pthread_mutexattr_destroy(&a);
    m->impl = p;
}
void ak_mutex_destroy(ak_mutex *m)
{
    if (!m->impl) return;
    pthread_mutex_destroy((pthread_mutex_t *)m->impl);
    free(m->impl);
    m->impl = NULL;
}
void ak_mutex_lock(ak_mutex *m) { pthread_mutex_lock((pthread_mutex_t *)m->impl); }
void ak_mutex_unlock(ak_mutex *m) { pthread_mutex_unlock((pthread_mutex_t *)m->impl); }
double ak_now_sec(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}
#endif

/* ---------------------------------------------------------------- file mapping */
#if defined(_WIN32)
int ak_map_file(const char *path, ak_mapping *out)
{
    memset(out, 0, sizeof *out);
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return -1;
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(f, &sz) || sz.QuadPart == 0) { CloseHandle(f); return -1; }
    HANDLE m = CreateFileMappingA(f, NULL, PAGE_READONLY, 0, 0, NULL);
    if (!m) { CloseHandle(f); return -1; }
    void *p = MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0);
    if (!p) { CloseHandle(m); CloseHandle(f); return -1; }
    out->data = (const uint8_t *)p;
    out->size = (size_t)sz.QuadPart;
    out->h1 = f;
    out->h2 = m;
    return 0;
}
void ak_unmap_file(ak_mapping *m)
{
    if (m->data) UnmapViewOfFile((void *)m->data);
    if (m->h2) CloseHandle((HANDLE)m->h2);
    if (m->h1) CloseHandle((HANDLE)m->h1);
    memset(m, 0, sizeof *m);
}
int ak_file_exists(const char *path)
{
    DWORD a = GetFileAttributesA(path);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}
#else
int ak_map_file(const char *path, ak_mapping *out)
{
    memset(out, 0, sizeof *out);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size <= 0) { close(fd); return -1; }
    void *p = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    if (p == MAP_FAILED) {
        /* a file system without mmap: read it into memory instead */
        AKLOGW("mmap of %s failed: reading it into memory", path);
        uint8_t *buf = (uint8_t *)malloc((size_t)st.st_size);
        size_t got = 0;
        while (buf && got < (size_t)st.st_size) {
            ssize_t k = read(fd, buf + got, (size_t)st.st_size - got);
            if (k <= 0) break;
            got += (size_t)k;
        }
        close(fd);
        if (!buf || got != (size_t)st.st_size) { free(buf); return -1; }
        out->data = buf;
        out->size = got;
        out->h1 = buf; /* heap, not a mapping */
        return 0;
    }
    close(fd);
    out->data = (const uint8_t *)p;
    out->size = (size_t)st.st_size;
    return 0;
}
void ak_unmap_file(ak_mapping *m)
{
    if (m->h1) free(m->h1);
    else if (m->data) munmap((void *)m->data, m->size);
    memset(m, 0, sizeof *m);
}
int ak_file_exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}
#endif

/* ---------------------------------------------------------------- prefetch, case-insensitive lookup */
#if defined(_WIN32)
void ak_prefetch(const void *p, size_t n) { (void)p; (void)n; }

int ak_find_file_nocase(const char *dir, const char *name, char *out, size_t cap)
{
    /* the Windows file system ignores case already */
    snprintf(out, cap, "%s\\%s", dir, name);
    return ak_file_exists(out);
}
#else
#include <dirent.h>
#include <strings.h>

void ak_prefetch(const void *p, size_t n)
{
    if (!p || !n) return;
    long pg = sysconf(_SC_PAGESIZE);
    if (pg <= 0) pg = 4096;
    uintptr_t a = (uintptr_t)p & ~(uintptr_t)(pg - 1);
    uintptr_t e = (uintptr_t)p + n;
    madvise((void *)a, e - a, MADV_WILLNEED);
}

int ak_find_file_nocase(const char *dir, const char *name, char *out, size_t cap)
{
    DIR *d = opendir(dir);
    if (!d) return 0;
    struct dirent *de;
    int found = 0;
    while ((de = readdir(d))) {
        if (!strcasecmp(de->d_name, name)) {
            snprintf(out, cap, "%s/%s", dir, de->d_name);
            found = ak_file_exists(out);
            if (found) break;
        }
    }
    closedir(d);
    return found;
}
#endif
