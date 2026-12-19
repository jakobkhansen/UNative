#include "darwin.h"

#include <android/log.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

void fmodbridge_log(int prio, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    if (getenv("UNITYNATIVE_FMOD_STDERR")) {
        va_list copy;
        va_copy(copy, ap);
        vfprintf(stderr, fmt, copy);
        fputc('\n', stderr);
        va_end(copy);
    }
    __android_log_vprint(prio, "UnityNativeFmod", fmt, ap);
    va_end(ap);
}

#define WARN_ONCE(what)                                                                                                \
    do {                                                                                                               \
        static int warned;                                                                                             \
        if (!__atomic_exchange_n(&warned, 1, __ATOMIC_RELAXED)) fmodbridge_log(ANDROID_LOG_WARN, "fmodstudio called %s", what); \
    } while (0)

typedef struct {
    void *stack;
    void *gr_top;
    void *vr_top;
    int gr_offs;
    int vr_offs;
} aapcs_va_list;

_Static_assert(sizeof(va_list) == sizeof(aapcs_va_list), "unexpected va_list layout");

static void darwin_va(va_list *out, void *args) {
    aapcs_va_list v = {args, NULL, NULL, 0, 0};
    memcpy(out, &v, sizeof v);
}

int darwin_sprintf_impl(char *buf, const char *fmt, void *args) {
    va_list ap;
    darwin_va(&ap, args);
    return vsprintf(buf, fmt, ap);
}

int darwin_sscanf_impl(const char *str, const char *fmt, void *args) {
    va_list ap;
    darwin_va(&ap, args);
    return vsscanf(str, fmt, ap);
}

static int d_vsnprintf(char *buf, size_t size, const char *fmt, void *args) {
    va_list ap;
    darwin_va(&ap, args);
    return vsnprintf(buf, size, fmt, ap);
}

#define DARWIN_O_NONBLOCK 0x4

int darwin_fcntl_impl(int fd, int cmd, void *args) {
    long arg = *(long *)args;
    switch (cmd) {
    case F_GETFD:
    case F_SETFD:
        return fcntl(fd, cmd, (int)arg);
    case F_GETFL: {
        int flags = fcntl(fd, F_GETFL);
        if (flags < 0) return flags;
        return (flags & O_NONBLOCK) ? (flags & ~O_NONBLOCK) | DARWIN_O_NONBLOCK : flags;
    }
    case F_SETFL: {
        int flags = (int)arg;
        if (flags & DARWIN_O_NONBLOCK) flags = (flags & ~DARWIN_O_NONBLOCK) | O_NONBLOCK;
        return fcntl(fd, F_SETFL, flags);
    }
    default:
        WARN_ONCE("fcntl with an unsupported command");
        errno = EINVAL;
        return -1;
    }
}

extern int darwin_sprintf(char *, const char *, ...);
extern int darwin_sscanf(const char *, const char *, ...);
extern int darwin_fcntl(int, int, ...);

static int *d___error(void) { return &errno; }

static uintptr_t d_stack_chk_guard;
static FILE *d_stdinp;

static void d___stack_chk_fail(void) {
    fmodbridge_log(ANDROID_LOG_FATAL, "stack corruption detected in fmodstudio");
    abort();
}

static void d___assert_rtn(const char *func, const char *file, int line, const char *expr) {
    fmodbridge_log(ANDROID_LOG_FATAL, "fmodstudio assertion failed: %s (%s:%d, %s)", expr, file, line, func);
    abort();
}

static int d___darwin_check_fd_set_overflow(int fd, const void *set, int unlimited) {
    (void)set;
    (void)unlimited;
    return fd >= 0 && fd < FD_SETSIZE;
}

static void d_dyld_stub_binder(void) {
    fmodbridge_log(ANDROID_LOG_FATAL, "fmodstudio reached a lazy binding stub");
    abort();
}

static void d___cxa_pure_virtual(void) {
    fmodbridge_log(ANDROID_LOG_FATAL, "fmodstudio called a pure virtual function");
    abort();
}

static void d_operator_delete(void *p) { free(p); }

extern int __cxa_atexit(void (*fn)(void *), void *arg, void *dso);

static pthread_mutex_t guard_lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;

static int d___cxa_guard_acquire(uint64_t *guard) {
    if (__atomic_load_n((uint8_t *)guard, __ATOMIC_ACQUIRE)) return 0;
    pthread_mutex_lock(&guard_lock);
    if (*(uint8_t *)guard) {
        pthread_mutex_unlock(&guard_lock);
        return 0;
    }
    return 1;
}

static void d___cxa_guard_release(uint64_t *guard) {
    __atomic_store_n((uint8_t *)guard, 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&guard_lock);
}

static void d_bzero(void *p, size_t n) { memset(p, 0, n); }

static void d_memset_pattern16(void *dst, const void *pattern, size_t len) {
    uint8_t *d = dst;
    while (len >= 16) {
        memcpy(d, pattern, 16);
        d += 16;
        len -= 16;
    }
    memcpy(d, pattern, len);
}

struct sincos_d {
    double s, c;
};
struct sincos_f {
    float s, c;
};

static struct sincos_d d___sincos_stret(double x) {
    struct sincos_d r = {sin(x), cos(x)};
    return r;
}

static struct sincos_f d___sincosf_stret(float x) {
    struct sincos_f r = {sinf(x), cosf(x)};
    return r;
}

struct darwin_timespec {
    int64_t tv_sec;
    int64_t tv_nsec;
};

struct darwin_stat {
    int32_t st_dev;
    uint16_t st_mode;
    uint16_t st_nlink;
    uint64_t st_ino;
    uint32_t st_uid;
    uint32_t st_gid;
    int32_t st_rdev;
    int32_t pad;
    struct darwin_timespec st_atim, st_mtim, st_ctim, st_birthtim;
    int64_t st_size;
    int64_t st_blocks;
    int32_t st_blksize;
    uint32_t st_flags;
    uint32_t st_gen;
    int32_t st_lspare;
    int64_t st_qspare[2];
};

_Static_assert(sizeof(struct darwin_stat) == 144, "Darwin struct stat is 144 bytes");

static int d_stat(const char *path, struct darwin_stat *out) {
    struct stat s;
    if (stat(path, &s)) return -1;
    memset(out, 0, sizeof *out);
    out->st_dev = (int32_t)s.st_dev;
    out->st_mode = (uint16_t)s.st_mode;
    out->st_nlink = (uint16_t)s.st_nlink;
    out->st_ino = s.st_ino;
    out->st_uid = s.st_uid;
    out->st_gid = s.st_gid;
    out->st_rdev = (int32_t)s.st_rdev;
    out->st_atim.tv_sec = s.st_atim.tv_sec;
    out->st_atim.tv_nsec = s.st_atim.tv_nsec;
    out->st_mtim.tv_sec = s.st_mtim.tv_sec;
    out->st_mtim.tv_nsec = s.st_mtim.tv_nsec;
    out->st_ctim.tv_sec = s.st_ctim.tv_sec;
    out->st_ctim.tv_nsec = s.st_ctim.tv_nsec;
    out->st_birthtim = out->st_ctim;
    out->st_size = s.st_size;
    out->st_blocks = s.st_blocks;
    out->st_blksize = (int32_t)s.st_blksize;
    return 0;
}

struct darwin_timeval {
    int64_t tv_sec;
    int32_t tv_usec;
};

static int d_select(int n, fd_set *r, fd_set *w, fd_set *e, struct darwin_timeval *tv) {
    struct timeval t, *tp = NULL;
    if (tv) {
        t.tv_sec = tv->tv_sec;
        t.tv_usec = tv->tv_usec;
        tp = &t;
    }
    return select(n, r, w, e, tp);
}

static int d_pthread_attr_setdetachstate(pthread_attr_t *attr, int state) {
    return pthread_attr_setdetachstate(attr, state == 2 ? PTHREAD_CREATE_DETACHED : PTHREAD_CREATE_JOINABLE);
}

static int d_pthread_attr_ignore(pthread_attr_t *attr, const void *value) {
    (void)attr;
    (void)value;
    return 0;
}

static int d_pthread_mutexattr_settype(pthread_mutexattr_t *attr, int type) {
    int t = type == 2 ? PTHREAD_MUTEX_RECURSIVE : type == 1 ? PTHREAD_MUTEX_ERRORCHECK : PTHREAD_MUTEX_NORMAL;
    return pthread_mutexattr_settype(attr, t);
}

#define KERN_SUCCESS 0
#define KERN_INVALID_ARGUMENT 4
#define KERN_RESOURCE_SHORTAGE 6
#define MAX_SEMAPHORES 4096

static sem_t *semaphores[MAX_SEMAPHORES];
static pthread_mutex_t semaphore_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t d_mach_task_self_ = 0x103;

static sem_t *semaphore(uint32_t id) {
    return id && id < MAX_SEMAPHORES ? __atomic_load_n(&semaphores[id], __ATOMIC_ACQUIRE) : NULL;
}

static int d_semaphore_create(uint32_t task, uint32_t *out, int policy, int value) {
    (void)task;
    (void)policy;
    sem_t *s = malloc(sizeof *s);
    if (!s || sem_init(s, 0, (unsigned)value)) {
        free(s);
        return KERN_RESOURCE_SHORTAGE;
    }
    pthread_mutex_lock(&semaphore_lock);
    for (uint32_t i = 1; i < MAX_SEMAPHORES; i++) {
        if (!semaphores[i]) {
            __atomic_store_n(&semaphores[i], s, __ATOMIC_RELEASE);
            pthread_mutex_unlock(&semaphore_lock);
            *out = i;
            return KERN_SUCCESS;
        }
    }
    pthread_mutex_unlock(&semaphore_lock);
    sem_destroy(s);
    free(s);
    fmodbridge_log(ANDROID_LOG_ERROR, "out of semaphores");
    return KERN_RESOURCE_SHORTAGE;
}

static int d_semaphore_destroy(uint32_t task, uint32_t id) {
    (void)task;
    pthread_mutex_lock(&semaphore_lock);
    sem_t *s = semaphore(id);
    if (s) __atomic_store_n(&semaphores[id], NULL, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&semaphore_lock);
    if (!s) return KERN_INVALID_ARGUMENT;
    sem_destroy(s);
    free(s);
    return KERN_SUCCESS;
}

static int d_semaphore_signal(uint32_t id) {
    sem_t *s = semaphore(id);
    if (!s) return KERN_INVALID_ARGUMENT;
    sem_post(s);
    return KERN_SUCCESS;
}

static int d_semaphore_wait(uint32_t id) {
    sem_t *s = semaphore(id);
    if (!s) return KERN_INVALID_ARGUMENT;
    while (sem_wait(s) && errno == EINTR) {
    }
    return KERN_SUCCESS;
}

static uint64_t d_mach_absolute_time(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static int d_mach_timebase_info(uint32_t *info) {
    info[0] = 1;
    info[1] = 1;
    return KERN_SUCCESS;
}

static darwin_dlopen_hook plugin_open;
static darwin_dlsym_hook plugin_sym;

void darwin_set_plugin_hooks(darwin_dlopen_hook open, darwin_dlsym_hook sym) {
    plugin_open = open;
    plugin_sym = sym;
}

static void *d_dlopen(const char *path, int mode) {
    (void)mode;
    void *handle = plugin_open && path ? plugin_open(path) : NULL;
    if (!handle) fmodbridge_log(ANDROID_LOG_WARN, "fmodstudio dlopen(%s) is not available", path ? path : "(null)");
    return handle;
}

static void *d_dlsym(void *handle, const char *name) { return plugin_sym ? plugin_sym(handle, name) : NULL; }

static int d_dlclose(void *handle) {
    (void)handle;
    return 0;
}

enum { CF_STRING = 1, CF_URL, CF_BUNDLE };

struct cf_object {
    int kind;
    int permanent;
    char *text;
};

static void *d_kCFAllocatorDefault;
static char bundle_executable[1024];
static struct cf_object main_bundle = {CF_BUNDLE, 1, bundle_executable};

void darwin_set_bundle_path(const char *executable) {
    snprintf(bundle_executable, sizeof bundle_executable, "%s", executable ? executable : "");
}

static struct cf_object *cf_new(int kind, const char *text) {
    struct cf_object *o = calloc(1, sizeof *o);
    if (!o) return NULL;
    o->kind = kind;
    o->text = strdup(text ? text : "");
    if (!o->text) {
        free(o);
        return NULL;
    }
    return o;
}

static void d_CFRelease(struct cf_object *o) {
    if (!o || o->permanent) return;
    free(o->text);
    free(o);
}

static unsigned long d_CFHash(const struct cf_object *o) {
    unsigned long h = 5381;
    for (const char *p = o && o->text ? o->text : ""; *p; p++) h = h * 33 + (unsigned char)*p;
    return h;
}

static struct cf_object *d_CFStringCreateWithCString(void *alloc, const char *s, uint32_t encoding) {
    (void)alloc;
    (void)encoding;
    return cf_new(CF_STRING, s);
}

static uint8_t d_CFStringGetCString(const struct cf_object *o, char *buf, long size, uint32_t encoding) {
    (void)encoding;
    if (!o || !buf || size <= 0) return 0;
    snprintf(buf, (size_t)size, "%s", o->text);
    return strlen(o->text) < (size_t)size;
}

static struct cf_object *d_CFBundleGetMainBundle(void) { return &main_bundle; }

static struct cf_object *d_CFBundleCopyExecutableURL(const struct cf_object *bundle) {
    return bundle ? cf_new(CF_URL, bundle->text) : NULL;
}

static struct cf_object *d_CFBundleCopyPrivateFrameworksURL(const struct cf_object *bundle) {
    if (!bundle) return NULL;
    char path[1100];
    snprintf(path, sizeof path, "%s", bundle->text);
    char *slash = strrchr(path, '/');
    if (slash) *slash = 0;
    strncat(path, "/../Frameworks", sizeof path - strlen(path) - 1);
    return cf_new(CF_URL, path);
}

static struct cf_object *d_CFBundleCreate(void *alloc, const struct cf_object *url) {
    (void)alloc;
    return url ? cf_new(CF_BUNDLE, url->text) : NULL;
}

static struct cf_object *d_CFURLCreateWithFileSystemPath(void *alloc, const struct cf_object *path, long style,
                                                         uint8_t directory) {
    (void)alloc;
    (void)style;
    (void)directory;
    return path ? cf_new(CF_URL, path->text) : NULL;
}

static uint8_t d_CFURLGetFileSystemRepresentation(const struct cf_object *url, uint8_t resolve, char *buf, long size) {
    (void)resolve;
    if (!url || !buf || size <= 0) return 0;
    snprintf(buf, (size_t)size, "%s", url->text);
    return strlen(url->text) < (size_t)size;
}

#define kAudioHardwareUnspecifiedError 0x77686174

static int32_t d_coreaudio_unavailable(void) {
    WARN_ONCE("CoreAudio");
    return kAudioHardwareUnspecifiedError;
}

static void *d_coreaudio_none(void) {
    WARN_ONCE("AudioComponentFindNext");
    return NULL;
}

static int d_socket_unavailable(void) {
    WARN_ONCE("a socket function");
    errno = EACCES;
    return -1;
}

#define DARWIN_EAI_FAIL 4

static int d_getaddrinfo(void) {
    WARN_ONCE("getaddrinfo");
    return DARWIN_EAI_FAIL;
}

static void d_freeaddrinfo(void *p) { (void)p; }

struct import {
    const char *name;
    void *address;
};

#define FN(n) {"_" #n, (void *)n}
#define SHIM(n) {"_" #n, (void *)d_##n}

static const struct import imports[] = {
    FN(acosf), FN(asinf), FN(atan2f), FN(atoi), FN(calloc), FN(close), FN(cosf), FN(exp2f), FN(expf), FN(fclose),
    FN(feof), FN(fflush), FN(fmod), FN(fmodf), FN(fopen), FN(fread), FN(free), FN(fseek), FN(fseeko), FN(ftello),
    FN(fwrite), FN(ldexp), FN(ldexpf), FN(log), FN(log10f), FN(logf), FN(malloc), FN(memchr), FN(memcmp), FN(memcpy),
    FN(memmove), FN(memset), FN(modff), FN(pow), FN(powf), FN(qsort), FN(realloc), FN(sin), FN(sinf), FN(strcat),
    FN(strlen), FN(strncmp), FN(strncpy), FN(strtod), FN(strtoul), FN(tanf), FN(usleep),
    FN(pthread_attr_destroy), FN(pthread_attr_init), FN(pthread_attr_setstacksize), FN(pthread_create),
    FN(pthread_mutex_destroy), FN(pthread_mutex_init), FN(pthread_mutex_lock), FN(pthread_mutex_unlock),
    FN(pthread_mutexattr_init), FN(pthread_self),
    SHIM(pthread_attr_setdetachstate), SHIM(pthread_mutexattr_settype),
    {"_pthread_attr_setschedparam", (void *)d_pthread_attr_ignore},
    {"_pthread_attr_setschedpolicy", (void *)d_pthread_attr_ignore},
    SHIM(bzero), SHIM(memset_pattern16), SHIM(stat), SHIM(select), SHIM(vsnprintf),
    {"_sprintf", (void *)darwin_sprintf}, {"_sscanf", (void *)darwin_sscanf}, {"_fcntl", (void *)darwin_fcntl},
    SHIM(dlopen), SHIM(dlsym), SHIM(dlclose),
    SHIM(semaphore_create), SHIM(semaphore_destroy), SHIM(semaphore_signal), SHIM(semaphore_wait),
    SHIM(mach_absolute_time), SHIM(mach_timebase_info), {"_mach_task_self_", &d_mach_task_self_},
    {"___error", (void *)d___error}, {"___stack_chk_fail", (void *)d___stack_chk_fail},
    {"___stack_chk_guard", &d_stack_chk_guard}, {"___stdinp", &d_stdinp},
    {"___assert_rtn", (void *)d___assert_rtn},
    {"___darwin_check_fd_set_overflow", (void *)d___darwin_check_fd_set_overflow},
    {"___sincos_stret", (void *)d___sincos_stret}, {"___sincosf_stret", (void *)d___sincosf_stret},
    {"___cxa_atexit", (void *)__cxa_atexit}, {"___cxa_guard_acquire", (void *)d___cxa_guard_acquire},
    {"___cxa_guard_release", (void *)d___cxa_guard_release}, {"___cxa_pure_virtual", (void *)d___cxa_pure_virtual},
    {"__ZdlPv", (void *)d_operator_delete}, {"dyld_stub_binder", (void *)d_dyld_stub_binder},
    {"_kCFAllocatorDefault", &d_kCFAllocatorDefault},
    SHIM(CFRelease), SHIM(CFHash), SHIM(CFStringCreateWithCString), SHIM(CFStringGetCString),
    SHIM(CFBundleGetMainBundle), SHIM(CFBundleCopyExecutableURL), SHIM(CFBundleCopyPrivateFrameworksURL),
    SHIM(CFBundleCreate), SHIM(CFURLCreateWithFileSystemPath), SHIM(CFURLGetFileSystemRepresentation),
    {"_AudioComponentFindNext", (void *)d_coreaudio_none},
    {"_AudioComponentInstanceDispose", (void *)d_coreaudio_unavailable},
    {"_AudioComponentInstanceNew", (void *)d_coreaudio_unavailable},
    {"_AudioObjectAddPropertyListener", (void *)d_coreaudio_unavailable},
    {"_AudioObjectGetPropertyData", (void *)d_coreaudio_unavailable},
    {"_AudioObjectGetPropertyDataSize", (void *)d_coreaudio_unavailable},
    {"_AudioObjectRemovePropertyListener", (void *)d_coreaudio_unavailable},
    {"_AudioOutputUnitStart", (void *)d_coreaudio_unavailable},
    {"_AudioOutputUnitStop", (void *)d_coreaudio_unavailable},
    {"_AudioUnitGetProperty", (void *)d_coreaudio_unavailable},
    {"_AudioUnitInitialize", (void *)d_coreaudio_unavailable},
    {"_AudioUnitRender", (void *)d_coreaudio_unavailable},
    {"_AudioUnitSetProperty", (void *)d_coreaudio_unavailable},
    {"_AudioUnitUninitialize", (void *)d_coreaudio_unavailable},
    {"_accept", (void *)d_socket_unavailable}, {"_bind", (void *)d_socket_unavailable},
    {"_connect", (void *)d_socket_unavailable}, {"_getsockopt", (void *)d_socket_unavailable},
    {"_listen", (void *)d_socket_unavailable}, {"_recv", (void *)d_socket_unavailable},
    {"_send", (void *)d_socket_unavailable}, {"_setsockopt", (void *)d_socket_unavailable},
    {"_shutdown", (void *)d_socket_unavailable}, {"_socket", (void *)d_socket_unavailable},
    {"_getaddrinfo", (void *)d_getaddrinfo}, SHIM(freeaddrinfo),
};

void *darwin_resolve(const char *name, void *ctx) {
    (void)ctx;
    if (!d_stack_chk_guard) {
        const uintptr_t *random = (const uintptr_t *)getauxval(AT_RANDOM);
        d_stack_chk_guard = random ? random[0] ^ random[1] : (uintptr_t)0x5a17c0de5a17c0deull;
        d_stdinp = stdin;
    }
    for (size_t i = 0; i < sizeof imports / sizeof imports[0]; i++)
        if (!strcmp(imports[i].name, name)) return imports[i].address;
    return NULL;
}
