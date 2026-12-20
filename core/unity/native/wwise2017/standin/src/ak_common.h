/* Common definitions of the Wwise stand-in (libAkSoundEngine). */
#ifndef AK_COMMON_H
#define AK_COMMON_H

#include <stddef.h>
#include <stdint.h>

#if defined(_MSC_VER)
#define AKAPI(ret) ret
#define AK_UNUSED
#else
#define AKAPI(ret) __attribute__((visibility("default"))) ret
#define AK_UNUSED __attribute__((unused))
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef uint16_t ak_wchar;

/* logging: logcat (tag AkStandin) on Android, stderr elsewhere */
enum { AKLOG_DEBUG, AKLOG_INFO, AKLOG_WARN, AKLOG_ERROR };
void ak_log(int level, const char *fmt, ...)
#if !defined(_MSC_VER)
    __attribute__((format(printf, 2, 3)))
#endif
    ;
extern int ak_log_level; /* messages below it are dropped (env AKSTANDIN_LOG: 0 debug .. 3 error) */
#define AKLOGD(...) do { if (ak_log_level <= AKLOG_DEBUG) ak_log(AKLOG_DEBUG, __VA_ARGS__); } while (0)
#define AKLOGI(...) ak_log(AKLOG_INFO, __VA_ARGS__)
#define AKLOGW(...) ak_log(AKLOG_WARN, __VA_ARGS__)
#define AKLOGE(...) ak_log(AKLOG_ERROR, __VA_ARGS__)

void ak_stub_called(const char *name);   /* logs the first call of each unimplemented export */

void *ak_calloc(size_t n);
ak_wchar *ak_wstr_dup(const ak_wchar *s);
ak_wchar *ak_wstr_from_utf8(const char *s);
/* UTF-16 -> UTF-8 into buf (always NUL-terminated); returns buf */
char *ak_wstr_to_utf8(const ak_wchar *s, char *buf, size_t cap);

/* Wwise's FNV-1 32-bit hash of the lower-cased name (AK::SoundEngine::GetIDFromString) */
uint32_t ak_hash_name(const char *s);

/* ---- platform: mutex, monotonic clock, file mapping */
typedef struct ak_mutex { void *impl; } ak_mutex;
void ak_mutex_init(ak_mutex *m);
void ak_mutex_destroy(ak_mutex *m);
void ak_mutex_lock(ak_mutex *m);
void ak_mutex_unlock(ak_mutex *m);
double ak_now_sec(void);

typedef struct ak_mapping {
    const uint8_t *data;
    size_t size;
    void *h1, *h2;
} ak_mapping;
int ak_map_file(const char *path, ak_mapping *out);   /* 0 on success */
void ak_unmap_file(ak_mapping *m);
int ak_file_exists(const char *path);
/* asks the OS to read a mapped range ahead (madvise WILLNEED): keeps page faults off the audio thread */
void ak_prefetch(const void *p, size_t n);
/* a file of dir whose name matches 
ame ignoring case; 1 when found (full path in out) */
int ak_find_file_nocase(const char *dir, const char *name, char *out, size_t cap);

#ifdef __cplusplus
}
#endif
#endif
