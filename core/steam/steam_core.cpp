// steam_core.cpp -- see steam_core.h.
//
// Written without the C++ library (no STL, no exceptions): the same file is
// compiled into the APK's Steam API stand-in, which a game loads on its own,
// and into a recompiled game by its on-device build.

#include "steam_core.h"

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifdef __ANDROID__
#include <android/log.h>
#define SC_LOG(...) __android_log_print(ANDROID_LOG_INFO, "UNativeSteam", __VA_ARGS__)
#else
#define SC_LOG(...) (fprintf(stderr, "UNativeSteam: " __VA_ARGS__), fputc('\n', stderr))
#endif

namespace {

struct Achievement {
    char* name;
    char* display;
    char* desc;
    bool hidden;
    bool unlocked;
    // A UserAchievementStored_t has gone out for this unlock (or it was unlocked at start).
    bool reported;
    uint32_t time;
    char* progress_stat;
    float progress_min, progress_max;
};

enum StatType { STAT_INT, STAT_FLOAT, STAT_AVGRATE };

struct Stat {
    char* name;
    StatType type;
    double value;
};

struct Callback {
    int32_t id;
    uint32_t size;
    uint8_t* data;
};

const size_t kMaxCallbacks = 64;
const int kEResultOK = 1;

pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
pthread_once_t g_once = PTHREAD_ONCE_INIT;

bool g_available;
bool g_has_schema;
uint32_t g_app;
int g_pack = 4;
char* g_account;
char* g_persona;
uint64_t g_steam_id;
uint32_t* g_dlc;
size_t g_dlc_n, g_dlc_cap;
char g_dir[PATH_MAX];
char g_remote[PATH_MAX];   // Steam Cloud's files (ISteamRemoteStorage)

Achievement* g_ach;
size_t g_ach_n, g_ach_cap;
Stat* g_stat;
size_t g_stat_n, g_stat_cap;
Callback g_cb[kMaxCallbacks];
size_t g_cb_head, g_cb_n;

char* dup(const char* s) {
    size_t n = strlen(s);
    char* d = (char*)malloc(n + 1);
    memcpy(d, s, n + 1);
    return d;
}

template <typename T>
T* append(T** items, size_t* n, size_t* cap) {
    if (*n == *cap) {
        *cap = *cap ? *cap * 2 : 32;
        *items = (T*)realloc(*items, *cap * sizeof(T));
    }
    T* item = &(*items)[(*n)++];
    memset(item, 0, sizeof(T));
    return item;
}

Achievement* find_achievement(const char* name) {
    if (!name) return nullptr;
    for (size_t i = 0; i < g_ach_n; i++)
        if (!strcmp(g_ach[i].name, name)) return &g_ach[i];
    return nullptr;
}

Stat* find_stat(const char* name) {
    if (!name) return nullptr;
    for (size_t i = 0; i < g_stat_n; i++)
        if (!strcasecmp(g_stat[i].name, name)) return &g_stat[i];
    return nullptr;
}

// ── game.txt ───────────────────────────────────────────────────────────────
// A header line "unative-steam 1", then one record per line, fields split by
// tabs (the launcher keeps tabs and line breaks out of every field):
//   app <id> | pack <4|8> | account <name> | schema <0|1>
//   steamid <id> | persona <name>
//   a <name> <unlocked 0|1> <unix time> <hidden 0|1> <display> <desc> [<stat> <min> <max>]
//   s <name> <i|f|a> <value>

int split(char* line, char** fields, int max) {
    int n = 0;
    fields[n++] = line;
    for (char* p = line; *p && n < max; p++) {
        if (*p == '\t') {
            *p = 0;
            fields[n++] = p + 1;
        }
    }
    return n;
}

// owned-dlc.txt, beside achievements/ (DlcOwnership.kt, the launcher): the DLC
// the signed-in account owns, as the launcher last confirmed with Steam from
// the account's own licences. Whole lines of digits, among lines of its own;
// no file -- signed out, never confirmed -- means no DLC.
void load_owned_dlc(const char* files) {
    char path[PATH_MAX];
    snprintf(path, sizeof path, "%s/owned-dlc.txt", files);
    FILE* f = fopen(path, "re");
    if (!f) return;
    char* line = nullptr;
    size_t cap = 0;
    ssize_t len;
    while ((len = getline(&line, &cap, f)) > 0) {
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = 0;
        uint64_t id = 0;
        ssize_t i = 0;
        for (; i < len && line[i] >= '0' && line[i] <= '9' && id <= UINT32_MAX; i++) id = id * 10 + (uint64_t)(line[i] - '0');
        if (len > 0 && i == len && id != 0 && id <= UINT32_MAX) *append(&g_dlc, &g_dlc_n, &g_dlc_cap) = (uint32_t)id;
    }
    free(line);
    fclose(f);
}

void load() {
    const char* files = getenv("UNATIVE_GAME_FILES");
    if (!files || !*files) {
        SC_LOG("UNATIVE_GAME_FILES is not set: Steam is not available");
        return;
    }
    snprintf(g_dir, sizeof g_dir, "%s/achievements", files);
    snprintf(g_remote, sizeof g_remote, "%s/remote", files);
    char path[PATH_MAX];
    snprintf(path, sizeof path, "%s/game.txt", g_dir);
    FILE* f = fopen(path, "re");
    if (!f) {
        SC_LOG("no %s: Steam is not available", path);
        return;
    }
    char* line = nullptr;
    size_t cap = 0;
    ssize_t len;
    bool header = false;
    while ((len = getline(&line, &cap, f)) > 0) {
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = 0;
        char* field[12];
        int n = split(line, field, 12);
        if (!header) {
            header = n >= 2 && !strcmp(field[0], "unative-steam") && atoi(field[1]) == 1;
            if (!header) break;
            continue;
        }
        if (!strcmp(field[0], "app") && n >= 2) {
            g_app = (uint32_t)strtoul(field[1], nullptr, 10);
        } else if (!strcmp(field[0], "pack") && n >= 2) {
            g_pack = atoi(field[1]) == 8 ? 8 : 4;
        } else if (!strcmp(field[0], "account") && n >= 2) {
            if (*field[1]) g_account = dup(field[1]);
        } else if (!strcmp(field[0], "steamid") && n >= 2) {
            g_steam_id = strtoull(field[1], nullptr, 10);
        } else if (!strcmp(field[0], "persona") && n >= 2) {
            if (*field[1]) g_persona = dup(field[1]);
        } else if (!strcmp(field[0], "schema") && n >= 2) {
            g_has_schema = atoi(field[1]) != 0;
        } else if (!strcmp(field[0], "a") && n >= 7 && *field[1]) {
            Achievement* a = append(&g_ach, &g_ach_n, &g_ach_cap);
            a->name = dup(field[1]);
            a->unlocked = atoi(field[2]) != 0;
            a->reported = a->unlocked;
            a->time = (uint32_t)strtoul(field[3], nullptr, 10);
            a->hidden = atoi(field[4]) != 0;
            a->display = dup(field[5]);
            a->desc = dup(field[6]);
            if (n >= 10 && *field[7]) {
                a->progress_stat = dup(field[7]);
                a->progress_min = (float)atof(field[8]);
                a->progress_max = (float)atof(field[9]);
            }
        } else if (!strcmp(field[0], "s") && n >= 4 && *field[1]) {
            Stat* s = append(&g_stat, &g_stat_n, &g_stat_cap);
            s->name = dup(field[1]);
            s->type = field[2][0] == 'f' ? STAT_FLOAT : field[2][0] == 'a' ? STAT_AVGRATE : STAT_INT;
            s->value = atof(field[3]);
        }
    }
    free(line);
    fclose(f);
    g_available = header;
    if (header) load_owned_dlc(files);
    if (header) {
        SC_LOG("app %u: %zu achievements, %zu stats%s", g_app, g_has_schema ? g_ach_n : 0, g_stat_n,
               g_has_schema ? "" : " (no schema yet: every name is taken)");
    } else {
        SC_LOG("%s is not a game file this version reads", path);
    }
}

void ensure() { pthread_once(&g_once, load); }

// ── local.json ─────────────────────────────────────────────────────────────

struct Buf {
    char* p;
    size_t n, cap;
};

void put(Buf* b, const char* s, size_t len) {
    if (b->n + len + 1 > b->cap) {
        b->cap = (b->n + len + 1) * 2;
        b->p = (char*)realloc(b->p, b->cap);
    }
    memcpy(b->p + b->n, s, len);
    b->n += len;
    b->p[b->n] = 0;
}

void puts_(Buf* b, const char* s) { put(b, s, strlen(s)); }

void put_json_string(Buf* b, const char* s) {
    puts_(b, "\"");
    for (const unsigned char* p = (const unsigned char*)s; *p; p++) {
        char esc[8];
        if (*p == '"' || *p == '\\') {
            esc[0] = '\\';
            esc[1] = (char)*p;
            put(b, esc, 2);
        } else if (*p < 0x20) {
            snprintf(esc, sizeof esc, "\\u%04x", *p);
            puts_(b, esc);
        } else {
            put(b, (const char*)p, 1);
        }
    }
    puts_(b, "\"");
}

// Every unlock and every stat, so the file is the device's whole state.
bool save_locked() {
    if (!g_available || !*g_dir) return false;
    Buf b = {};
    char num[64];
    puts_(&b, "{");
    if (g_account) {
        puts_(&b, "\"account\":");
        put_json_string(&b, g_account);
        puts_(&b, ",");
    }
    puts_(&b, "\"unlocked\":{");
    bool first = true;
    for (size_t i = 0; i < g_ach_n; i++) {
        if (!g_ach[i].unlocked) continue;
        if (!first) puts_(&b, ",");
        first = false;
        put_json_string(&b, g_ach[i].name);
        snprintf(num, sizeof num, ":%u", g_ach[i].time);
        puts_(&b, num);
    }
    puts_(&b, "},\"stats\":{");
    first = true;
    for (size_t i = 0; i < g_stat_n; i++) {
        double v = g_stat[i].value;
        if (v != v || v > 1e300 || v < -1e300) continue;
        if (!first) puts_(&b, ",");
        first = false;
        put_json_string(&b, g_stat[i].name);
        if (g_stat[i].type == STAT_INT) snprintf(num, sizeof num, ":%lld", (long long)v);
        else snprintf(num, sizeof num, ":%.9g", v);
        puts_(&b, num);
    }
    puts_(&b, "}}\n");

    char path[PATH_MAX], part[PATH_MAX];
    snprintf(path, sizeof path, "%s/local.json", g_dir);
    snprintf(part, sizeof part, "%s/local.json.part", g_dir);
    FILE* f = fopen(part, "we");
    bool ok = f && fwrite(b.p, 1, b.n, f) == b.n;
    if (f && fclose(f) != 0) ok = false;
    if (ok && rename(part, path) != 0) ok = false;
    if (!ok) SC_LOG("could not write %s", path);
    free(b.p);
    return ok;
}

// ── callbacks ──────────────────────────────────────────────────────────────
// Laid out as the game's Steamworks headers lay them out: 4-byte packing on
// Linux and macOS, 8 on Windows (VALVE_CALLBACK_PACK_SMALL / _LARGE).

void push_locked(int32_t id, const uint8_t* data, uint32_t size) {
    if (g_cb_n == kMaxCallbacks) {
        free(g_cb[g_cb_head].data);
        g_cb_head = (g_cb_head + 1) % kMaxCallbacks;
        g_cb_n--;
    }
    Callback* c = &g_cb[(g_cb_head + g_cb_n) % kMaxCallbacks];
    c->id = id;
    c->size = size;
    c->data = (uint8_t*)malloc(size);
    memcpy(c->data, data, size);
    g_cb_n++;
}

void put_u64(uint8_t* p, uint64_t v) { memcpy(p, &v, 8); }
void put_u32(uint8_t* p, uint32_t v) { memcpy(p, &v, 4); }

// UserStatsReceived_t { uint64 m_nGameID; EResult m_eResult; CSteamID m_steamIDUser; }
void queue_stats_received_locked() {
    uint8_t d[24] = {};
    put_u64(d, g_app);
    put_u32(d + 8, kEResultOK);
    put_u64(d + (g_pack == 8 ? 16 : 12), 0);
    push_locked(SC_USER_STATS_RECEIVED, d, g_pack == 8 ? 24 : 20);
}

// UserStatsStored_t { uint64 m_nGameID; EResult m_eResult; }
void queue_stats_stored_locked() {
    uint8_t d[16] = {};
    put_u64(d, g_app);
    put_u32(d + 8, kEResultOK);
    push_locked(SC_USER_STATS_STORED, d, g_pack == 8 ? 16 : 12);
}

// UserAchievementStored_t { uint64 m_nGameID; bool m_bGroupAchievement;
//   char m_rgchAchievementName[128]; uint32 m_nCurProgress; uint32 m_nMaxProgress; }
void queue_achievement_stored_locked(const char* name, uint32_t current, uint32_t max) {
    uint8_t d[152] = {};
    put_u64(d, g_app);
    strncpy((char*)d + 9, name, 127);
    put_u32(d + 140, current);
    put_u32(d + 144, max);
    push_locked(SC_USER_ACHIEVEMENT_STORED, d, g_pack == 8 ? 152 : 148);
}

struct Lock {
    Lock() {
        ensure();
        pthread_mutex_lock(&g_lock);
    }
    ~Lock() { pthread_mutex_unlock(&g_lock); }
};

// ── Steam Cloud's files ────────────────────────────────────────────────────
// Kept as plain files under g_remote, by their lower-cased names.

struct RemoteFile {
    char* name;
    int32_t size;
};
RemoteFile* g_files;
size_t g_files_n, g_files_cap;
bool g_files_listed;

bool remote_path(const char* name, char* out, size_t cap) {
    if (!g_available || !*g_remote || !name || !*name || strstr(name, "..")) return false;
    int n = snprintf(out, cap, "%s/", g_remote);
    for (const char* p = name; *p && n + 1 < (int)cap; p++) {
        char ch = *p == '\\' ? '/' : *p;
        out[n++] = ch >= 'A' && ch <= 'Z' ? (char)(ch - 'A' + 'a') : ch;
    }
    out[n] = 0;
    return n + 1 < (int)cap;
}

void make_parents(char* path) {
    for (char* p = path + 1; *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        mkdir(path, 0700);
        *p = '/';
    }
}

void forget_listing() {
    for (size_t i = 0; i < g_files_n; i++) free(g_files[i].name);
    g_files_n = 0;
    g_files_listed = false;
}

void list_dir(const char* dir, const char* prefix) {
    DIR* d = opendir(dir);
    if (!d) return;
    while (struct dirent* e = readdir(d)) {
        if (e->d_name[0] == '.') continue;
        char path[PATH_MAX], name[PATH_MAX];
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        snprintf(name, sizeof name, "%s%s", prefix, e->d_name);
        struct stat st;
        if (stat(path, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            char sub[PATH_MAX];
            snprintf(sub, sizeof sub, "%s/", name);
            list_dir(path, sub);
        } else if (S_ISREG(st.st_mode) && !strstr(e->d_name, ".part")) {
            RemoteFile* f = append(&g_files, &g_files_n, &g_files_cap);
            f->name = dup(name);
            f->size = (int32_t)st.st_size;
        }
    }
    closedir(d);
}

void ensure_listing() {
    if (g_files_listed) return;
    forget_listing();
    if (g_available && *g_remote) list_dir(g_remote, "");
    g_files_listed = true;
}

}  // namespace

extern "C" {

bool sc_available(void) {
    ensure();
    return g_available;
}

uint32_t sc_app_id(void) {
    ensure();
    return g_app;
}

bool sc_logged_on(void) {
    ensure();
    return g_available && g_account != nullptr;
}

uint64_t sc_steam_id(void) {
    ensure();
    return g_available ? g_steam_id : 0;
}

const char* sc_persona_name(void) {
    ensure();
    return g_persona ? g_persona : g_account ? g_account : "";
}

bool sc_owns_app(uint32_t app) {
    Lock l;
    if (!g_available) return false;
    if (app == g_app) return true;
    for (size_t i = 0; i < g_dlc_n; i++)
        if (g_dlc[i] == app) return true;
    return false;
}

uint32_t sc_dlc_count(void) {
    Lock l;
    return g_available ? (uint32_t)g_dlc_n : 0;
}

uint32_t sc_dlc_at(uint32_t index) {
    Lock l;
    return g_available && index < g_dlc_n ? g_dlc[index] : 0;
}

bool sc_file_write(const char* name, const void* data, int32_t size) {
    Lock l;
    char path[PATH_MAX], part[PATH_MAX + 8];
    if (size < 0 || !remote_path(name, path, sizeof path)) return false;
    make_parents(path);
    snprintf(part, sizeof part, "%s.part", path);
    FILE* f = fopen(part, "we");
    if (!f) return false;
    bool ok = fwrite(data, 1, (size_t)size, f) == (size_t)size;
    ok = fclose(f) == 0 && ok;
    ok = ok && rename(part, path) == 0;
    if (!ok) unlink(part);
    forget_listing();
    return ok;
}

int32_t sc_file_read(const char* name, void* data, int32_t size) {
    Lock l;
    char path[PATH_MAX];
    if (size < 0 || !remote_path(name, path, sizeof path)) return 0;
    FILE* f = fopen(path, "re");
    if (!f) return 0;
    size_t n = fread(data, 1, (size_t)size, f);
    fclose(f);
    return (int32_t)n;
}

bool sc_file_exists(const char* name) {
    Lock l;
    char path[PATH_MAX];
    struct stat st;
    return remote_path(name, path, sizeof path) && stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

int32_t sc_file_size(const char* name) {
    Lock l;
    char path[PATH_MAX];
    struct stat st;
    return remote_path(name, path, sizeof path) && stat(path, &st) == 0 ? (int32_t)st.st_size : 0;
}

int64_t sc_file_timestamp(const char* name) {
    Lock l;
    char path[PATH_MAX];
    struct stat st;
    return remote_path(name, path, sizeof path) && stat(path, &st) == 0 ? (int64_t)st.st_mtime : 0;
}

bool sc_file_delete(const char* name) {
    Lock l;
    char path[PATH_MAX];
    bool ok = remote_path(name, path, sizeof path) && unlink(path) == 0;
    forget_listing();
    return ok;
}

int32_t sc_file_count(void) {
    Lock l;
    ensure_listing();
    return (int32_t)g_files_n;
}

const char* sc_file_name(int32_t index, int32_t* size) {
    Lock l;
    ensure_listing();
    if (index < 0 || (size_t)index >= g_files_n) {
        if (size) *size = 0;
        return "";
    }
    if (size) *size = g_files[index].size;
    return g_files[index].name;
}

bool sc_request_current_stats(void) {
    Lock l;
    if (!g_available) return false;
    queue_stats_received_locked();
    return true;
}

uint32_t sc_num_achievements(void) {
    Lock l;
    return g_has_schema ? (uint32_t)g_ach_n : 0;
}

const char* sc_achievement_name(uint32_t index) {
    Lock l;
    return g_has_schema && index < g_ach_n ? g_ach[index].name : nullptr;
}

const char* sc_achievement_attribute(const char* name, const char* key) {
    Lock l;
    Achievement* a = find_achievement(name);
    if (!a || !key) return "";
    if (!strcmp(key, "name")) return a->display;
    if (!strcmp(key, "desc")) return a->desc;
    if (!strcmp(key, "hidden")) return a->hidden ? "1" : "0";
    return "";
}

bool sc_get_achievement(const char* name, bool* achieved, uint32_t* unlock_time) {
    Lock l;
    if (!g_available || !name) return false;
    Achievement* a = find_achievement(name);
    if (!a && g_has_schema) return false;
    if (achieved) *achieved = a && a->unlocked;
    if (unlock_time) *unlock_time = a && a->unlocked ? a->time : 0;
    return true;
}

bool sc_set_achievement(const char* name) {
    Lock l;
    if (!g_available || !name || !*name) return false;
    Achievement* a = find_achievement(name);
    if (!a) {
        // Before the launcher has the schema, every name is taken: the sync
        // keeps those Steam knows and drops the rest.
        if (g_has_schema) return false;
        a = append(&g_ach, &g_ach_n, &g_ach_cap);
        a->name = dup(name);
        a->display = dup("");
        a->desc = dup("");
    }
    if (!a->unlocked) {
        a->unlocked = true;
        a->reported = false;
        a->time = (uint32_t)time(nullptr);
        SC_LOG("unlocked %s", name);
        save_locked();
    }
    return true;
}

bool sc_clear_achievement(const char* name) {
    Lock l;
    if (!g_available) return false;
    Achievement* a = find_achievement(name);
    if (!a) return !g_has_schema;
    if (a->unlocked) {
        a->unlocked = false;
        a->time = 0;
        save_locked();
    }
    return true;
}

bool sc_indicate_progress(const char* name, uint32_t current, uint32_t max) {
    Lock l;
    if (!g_available || !name) return false;
    if (!find_achievement(name) && g_has_schema) return false;
    queue_achievement_stored_locked(name, current, max);
    return true;
}

bool sc_progress_limits(const char* name, float* min, float* max) {
    Lock l;
    Achievement* a = find_achievement(name);
    if (!a || !a->progress_stat) return false;
    if (min) *min = a->progress_min;
    if (max) *max = a->progress_max;
    return true;
}

static bool get_stat(const char* name, double* value) {
    Lock l;
    if (!g_available || !name) return false;
    Stat* s = find_stat(name);
    if (!s) {
        if (g_has_schema) return false;
        *value = 0;
        return true;
    }
    *value = s->value;
    return true;
}

static bool set_stat(const char* name, double value, StatType type) {
    Lock l;
    if (!g_available || !name || !*name) return false;
    Stat* s = find_stat(name);
    if (!s) {
        if (g_has_schema) return false;
        s = append(&g_stat, &g_stat_n, &g_stat_cap);
        s->name = dup(name);
        s->type = type;
    }
    if (s->type == STAT_AVGRATE) return false;
    s->value = s->type == STAT_INT ? (double)(int32_t)value : value;
    return true;
}

bool sc_get_stat_int(const char* name, int32_t* value) {
    double v;
    if (!value || !get_stat(name, &v)) return false;
    *value = (int32_t)v;
    return true;
}

bool sc_get_stat_float(const char* name, float* value) {
    double v;
    if (!value || !get_stat(name, &v)) return false;
    *value = (float)v;
    return true;
}

bool sc_set_stat_int(const char* name, int32_t value) { return set_stat(name, value, STAT_INT); }
bool sc_set_stat_float(const char* name, float value) { return set_stat(name, value, STAT_FLOAT); }

bool sc_update_avg_rate(const char* name, float count_this_session, double session_length) {
    (void)count_this_session;
    (void)session_length;
    Lock l;
    return g_available && find_stat(name) != nullptr;
}

bool sc_store_stats(void) {
    Lock l;
    if (!g_available) return false;
    save_locked();
    for (size_t i = 0; i < g_ach_n; i++) {
        Achievement* a = &g_ach[i];
        if (a->unlocked && !a->reported) {
            a->reported = true;
            queue_achievement_stored_locked(a->name, 0, 0);
        }
    }
    queue_stats_stored_locked();
    return true;
}

bool sc_peek_callback(int32_t* id, const void** data, uint32_t* size) {
    Lock l;
    if (!g_cb_n) return false;
    Callback* c = &g_cb[g_cb_head];
    if (id) *id = c->id;
    if (data) *data = c->data;
    if (size) *size = c->size;
    return true;
}

void sc_pop_callback(void) {
    Lock l;
    if (!g_cb_n) return;
    free(g_cb[g_cb_head].data);
    g_cb[g_cb_head].data = nullptr;
    g_cb_head = (g_cb_head + 1) % kMaxCallbacks;
    g_cb_n--;
}

}  // extern "C"
