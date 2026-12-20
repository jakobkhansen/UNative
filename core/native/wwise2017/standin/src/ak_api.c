/* The hand-written CSharp_* exports: the AK::SoundEngine calls the game (and the Wwise Unity
 * integration's init path) makes. Every other export is generated (gen/ak_generated.c): struct
 * accessors, or safe stubs. Strings arrive as UTF-16 (C# LPWStr under IL2CPP). */
#include "ak_common.h"
#include "ak_structs.h"
#include "ak_exports.h"
#include "engine.h"
#include "output.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dirent.h>
#endif

#define MAXPATHS 8
static char g_base[1024];
static char g_paths[MAXPATHS][1024];
static int g_npaths;
static char g_lang[64] = "English(US)";
static ak_wchar g_lang_w[64];
static void (*g_error_logger)(const char *);
static int g_inited;

static char *u8(const ak_wchar *s, char *buf, size_t cap)
{
    if (!s) { buf[0] = 0; return buf; }
    return ak_wstr_to_utf8(s, buf, cap);
}

static void game_log_error(const char *msg)
{
    AKLOGE("%s", msg);
    if (g_error_logger) g_error_logger(msg);
}

static void join(char *out, size_t cap, const char *dir, const char *name)
{
    size_t n = strlen(dir);
    if (n && (dir[n - 1] == '/' || dir[n - 1] == '\\')) snprintf(out, cap, "%s%s", dir, name);
    else if (n) snprintf(out, cap, "%s/%s", dir, name);
    else snprintf(out, cap, "%s", name);
}

/* a bank file by name: <path>/<language>/<name>, then <path>/<name>, over the base path and the
 * added paths; also with ".bnk" appended */
static int find_bank(const char *name, char *out, size_t cap)
{
    if (ak_file_exists(name)) { snprintf(out, cap, "%s", name); return 1; }
    const char *dirs[MAXPATHS + 1];
    int nd = 0;
    if (g_base[0]) dirs[nd++] = g_base;
    for (int i = 0; i < g_npaths; i++) dirs[nd++] = g_paths[i];
    for (int ext = 0; ext < 2; ext++) {
        char nm[512];
        snprintf(nm, sizeof nm, ext ? "%s.bnk" : "%s", name);
        for (int i = 0; i < nd; i++) {
            char sub[1024];
            join(sub, sizeof sub, dirs[i], g_lang);
            join(out, cap, sub, nm);
            if (ak_file_exists(out)) return 1;
            join(out, cap, dirs[i], nm);
            if (ak_file_exists(out)) return 1;
            if (ak_find_file_nocase(sub, nm, out, cap) || ak_find_file_nocase(dirs[i], nm, out, cap)) return 1;
        }
    }
    return 0;
}

/* a bank file by its id: the *.bnk files of the base paths whose BKHD has it */
static int find_bank_by_id(uint32_t id, char *out, size_t cap)
{
    const char *dirs[MAXPATHS + 1];
    int nd = 0;
    if (g_base[0]) dirs[nd++] = g_base;
    for (int i = 0; i < g_npaths; i++) dirs[nd++] = g_paths[i];
    for (int i = 0; i < nd; i++) {
#if defined(_WIN32)
        char pat[1100];
        join(pat, sizeof pat, dirs[i], "*.bnk");
        WIN32_FIND_DATAA fd;
        HANDLE h = FindFirstFileA(pat, &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            const char *fname = fd.cFileName;
#else
        DIR *d = opendir(dirs[i]);
        if (!d) continue;
        struct dirent *de;
        while ((de = readdir(d))) {
            const char *fname = de->d_name;
            size_t l = strlen(fname);
            if (l < 4 || strcmp(fname + l - 4, ".bnk")) continue;
#endif
            join(out, cap, dirs[i], fname);
            FILE *f = fopen(out, "rb");
            if (f) {
                uint8_t h8[16];
                size_t got = fread(h8, 1, 16, f);
                fclose(f);
                uint32_t bid = got >= 16 ? (uint32_t)h8[12] | (uint32_t)h8[13] << 8 | (uint32_t)h8[14] << 16 | (uint32_t)h8[15] << 24 : 0;
                if (got >= 16 && !memcmp(h8, "BKHD", 4) && bid == id) {
#if defined(_WIN32)
                    FindClose(h);
#else
                    closedir(d);
#endif
                    return 1;
                }
            }
#if defined(_WIN32)
        } while (FindNextFileA(h, &fd));
        FindClose(h);
#else
        }
        closedir(d);
#endif
    }
    return 0;
}

static int load_bank_name(const ak_wchar *wname, uint32_t *out_id)
{
    char name[512], path[1200];
    u8(wname, name, sizeof name);
    if (out_id) *out_id = ak_hash_name(name); /* Wwise gives the id of the name even on failure */
    if (!find_bank(name, path, sizeof path)) {
        char msg[1700];
        snprintf(msg, sizeof msg, "Could not find bank file %s (base path %s)", name, g_base);
        game_log_error(msg);
        return AK_FileNotFound;
    }
    double t0 = ak_now_sec();
    int r = eng_load_bank_file(path, out_id);
    if (r != AK_Success) {
        char msg[1400];
        snprintf(msg, sizeof msg, "LoadBank %s failed (%d)", path, r);
        game_log_error(msg);
    } else
        AKLOGI("LoadBank %s: %.1f ms", path, (ak_now_sec() - t0) * 1000);
    return r;
}

static int load_bank_id(uint32_t id)
{
    char path[1200];
    if (eng_bank_loaded(id)) return AK_Success;
    if (!find_bank_by_id(id, path, sizeof path)) return AK_FileNotFound;
    return eng_load_bank_file(path, NULL);
}

/* ================================================================ init / term */
AKAPI(int32_t) CSharp_Init(void *a0, void *a1, void *a2, void *a3, void *a4, void *a5, void *a6, uint32_t a7)
{
    (void)a0; (void)a1; (void)a2; (void)a4; (void)a5; (void)a6; (void)a7;
    if (g_inited) return AK_Success;
    int rate = 48000;
    if (out_open(&rate) != 0) {
        AKLOGE("audio output (%s) could not be opened: running silent", out_name());
        rate = 48000;
    }
    eng_init(rate);
    if (a3) {
        ak_AkInitSettings *is = (ak_AkInitSettings *)a3;
        if (is->settingsMainOutput.ePanningRule) eng_set_panning_rule(is->settingsMainOutput.ePanningRule);
    }
    out_start();
    g_inited = 1;
    AKLOGI("AkStandin (Wwise 2017.2 stand-in) initialized: %d Hz, output %s", rate, out_name());
    return AK_Success;
}

AKAPI(void) CSharp_Term(void)
{
    if (!g_inited) return;
    out_close();
    eng_term();
    g_inited = 0;
    AKLOGI("AkStandin terminated");
}

AKAPI(int32_t) CSharp_IsInitialized(void) { return g_inited; }

AKAPI(void) CSharp_GetDefaultInitSettings(void *a0)
{
    ak_AkInitSettings *s = (ak_AkInitSettings *)a0;
    if (!s) return;
    s->uMaxNumPaths = 255;
    s->uDefaultPoolSize = 16 * 1024 * 1024;
    s->fDefaultPoolRatioThreshold = 1.0f;
    s->uCommandQueueSize = 256 * 1024;
    s->uPrepareEventMemoryPoolID = -1;
    s->bEnableGameSyncPreparation = 0;
    s->uContinuousPlaybackLookAhead = 1;
    s->uNumSamplesPerFrame = 1024;
    s->uMonitorPoolSize = 256 * 1024;
    s->uMonitorQueuePoolSize = 64 * 1024;
    s->settingsMainOutput.channelConfig.uNumChannels = 2;
    s->settingsMainOutput.channelConfig.eConfigType = 1;
    s->settingsMainOutput.channelConfig.uChannelMask = 3;
    s->uMaxHardwareTimeoutMs = 1000;
    s->bUseSoundBankMgrThread = 1;
    s->bUseLEngineThread = 1;
}

AKAPI(void) CSharp_GetDefaultPlatformInitSettings(void *a0)
{
    ak_AkPlatformInitSettings *s = (ak_AkPlatformInitSettings *)a0;
    if (!s) return;
    s->uLEngineDefaultPoolSize = 16 * 1024 * 1024;
    s->fLEngineDefaultPoolRatioThreshold = 1.0f;
    s->uNumRefillsInVoice = 4;
    s->uSampleRate = 48000;
    s->eAudioAPI = 3;
    s->bGlobalFocus = 1;
}

AKAPI(void) CSharp_GetDefaultDeviceSettings(void *a0)
{
    ak_AkDeviceSettings *s = (ak_AkDeviceSettings *)a0;
    if (!s) return;
    s->uIOMemorySize = 2 * 1024 * 1024;
    s->uIOMemoryAlignment = 4096;
    s->uGranularity = 32 * 1024;
    s->uSchedulerTypeFlags = 1;
    s->fTargetAutoStmBufferLength = 380.0f;
    s->uMaxConcurrentIO = 8;
}

AKAPI(void) CSharp_GetDefaultStreamSettings(void *a0)
{
    ak_AkStreamMgrSettings *s = (ak_AkStreamMgrSettings *)a0;
    if (s) s->uMemorySize = 64 * 1024;
}

AKAPI(void) CSharp_GetDefaultMusicSettings(void *a0)
{
    ak_AkMusicSettings *s = (ak_AkMusicSettings *)a0;
    if (s) s->fStreamingLookAheadRatio = 1.0f;
}

AKAPI(int32_t) CSharp_SetGameName(const ak_wchar *a0)
{
    char n[256];
    AKLOGI("SetGameName: %s", u8(a0, n, sizeof n));
    return AK_Success;
}

AKAPI(uint32_t) CSharp_AK_SOUNDBANK_VERSION_get(void) { return 128; }
AKAPI(uint32_t) CSharp_GetMajorMinorVersion(void) { return (2017u << 16) | 2u; }
AKAPI(uint32_t) CSharp_GetSubminorBuildVersion(void) { return (5u << 16) | 6562u; }

/* ================================================================ paths */
static void norm_dir(char *p)
{
    size_t n = strlen(p);
    while (n > 1 && (p[n - 1] == '/' || p[n - 1] == '\\')) p[--n] = 0;
}

AKAPI(int32_t) CSharp_SetBasePath(const ak_wchar *a0)
{
    u8(a0, g_base, sizeof g_base);
    norm_dir(g_base);
    AKLOGI("SetBasePath: %s", g_base);
    return AK_Success;
}

AKAPI(int32_t) CSharp_AddBasePath(const ak_wchar *a0)
{
    if (g_npaths >= MAXPATHS) return AK_Fail;
    u8(a0, g_paths[g_npaths], sizeof g_paths[0]);
    norm_dir(g_paths[g_npaths]);
    AKLOGI("AddBasePath: %s", g_paths[g_npaths]);
    g_npaths++;
    return AK_Success;
}

AKAPI(int32_t) CSharp_SetDecodedBankPath(const ak_wchar *a0)
{
    char p[1024];
    AKLOGD("SetDecodedBankPath: %s (not used)", u8(a0, p, sizeof p));
    return AK_Success;
}

AKAPI(int32_t) CSharp_SetCurrentLanguage(const ak_wchar *a0)
{
    u8(a0, g_lang, sizeof g_lang);
    return AK_Success;
}

AKAPI(void *) CSharp_GetCurrentLanguage(void)
{
    /* an OS string (UTF-16) that the C# side copies */
    size_t i = 0;
    for (; g_lang[i] && i < 63; i++) g_lang_w[i] = (ak_wchar)(unsigned char)g_lang[i];
    g_lang_w[i] = 0;
    return g_lang_w;
}

/* ================================================================ banks */
AKAPI(int32_t) CSharp_LoadBank__SWIG_0(const ak_wchar *a0, int32_t a1, uint32_t *a2)
{
    (void)a1;
    uint32_t id = 0;
    int r = load_bank_name(a0, &id);
    if (a2) *a2 = id;
    return r;
}

AKAPI(int32_t) CSharp_LoadBank__SWIG_1(uint32_t a0, int32_t a1)
{
    (void)a1;
    return load_bank_id(a0);
}

AKAPI(int32_t) CSharp_LoadBank__SWIG_2(void *a0, uint32_t a1, uint32_t *a2)
{
    uint32_t id = 0;
    int r = a0 ? eng_load_bank_memory(a0, a1, 1, &id) : AK_InvalidParameter;
    if (a2) *a2 = id;
    return r;
}

AKAPI(int32_t) CSharp_LoadBank__SWIG_3(void *a0, uint32_t a1, int32_t a2, uint32_t *a3)
{
    (void)a2;
    return CSharp_LoadBank__SWIG_2(a0, a1, a3);
}

/* the async loads: done at once; the result goes out as an AK_Bank callback */
AKAPI(int32_t) CSharp_LoadBank__SWIG_4(const ak_wchar *a0, void *a1, void *a2, int32_t a3, uint32_t *a4)
{
    (void)a1;
    (void)a3;
    uint32_t id = 0;
    int r = load_bank_name(a0, &id);
    if (a4) *a4 = id;
    cb_post_bank(a2, id, r);
    return AK_Success;
}

AKAPI(int32_t) CSharp_LoadBank__SWIG_5(uint32_t a0, void *a1, void *a2, int32_t a3)
{
    (void)a1;
    (void)a3;
    cb_post_bank(a2, a0, load_bank_id(a0));
    return AK_Success;
}

AKAPI(int32_t) CSharp_LoadBank__SWIG_6(void *a0, uint32_t a1, void *a2, void *a3, uint32_t *a4)
{
    (void)a2;
    uint32_t id = 0;
    int r = a0 ? eng_load_bank_memory(a0, a1, 1, &id) : AK_InvalidParameter;
    if (a4) *a4 = id;
    cb_post_bank(a3, id, r);
    return AK_Success;
}

AKAPI(int32_t) CSharp_LoadBank__SWIG_7(void *a0, uint32_t a1, void *a2, void *a3, int32_t a4, uint32_t *a5)
{
    (void)a4;
    return CSharp_LoadBank__SWIG_6(a0, a1, a2, a3, a5);
}

static int unload_name(const ak_wchar *a0)
{
    char name[512];
    u8(a0, name, sizeof name);
    /* the bank's id: its name's hash (Wwise's default), else the BKHD of its file */
    uint32_t id = ak_hash_name(name);
    char *dot = strrchr(name, '.');
    if (dot && (!strcmp(dot, ".bnk") || !strcmp(dot, ".BNK"))) { *dot = 0; id = ak_hash_name(name); *dot = '.'; }
    if (eng_bank_loaded(id)) return eng_unload_bank(id);
    char path[1200];
    if (find_bank(name, path, sizeof path)) {
        FILE *f = fopen(path, "rb");
        uint8_t h[16];
        if (f) {
            if (fread(h, 1, 16, f) == 16 && !memcmp(h, "BKHD", 4))
                id = (uint32_t)h[12] | (uint32_t)h[13] << 8 | (uint32_t)h[14] << 16 | (uint32_t)h[15] << 24;
            fclose(f);
        }
    }
    return eng_unload_bank(id);
}

AKAPI(int32_t) CSharp_UnloadBank__SWIG_0(const ak_wchar *a0, void *a1, int32_t *a2)
{
    (void)a1;
    if (a2) *a2 = -1;
    return unload_name(a0);
}
AKAPI(int32_t) CSharp_UnloadBank__SWIG_1(const ak_wchar *a0, void *a1) { (void)a1; return unload_name(a0); }
AKAPI(int32_t) CSharp_UnloadBank__SWIG_4(uint32_t a0, void *a1, int32_t *a2)
{
    (void)a1;
    if (a2) *a2 = -1;
    return eng_unload_bank(a0);
}
AKAPI(int32_t) CSharp_UnloadBank__SWIG_5(uint32_t a0, void *a1) { (void)a1; return eng_unload_bank(a0); }
AKAPI(int32_t) CSharp_UnloadBank__SWIG_6(const ak_wchar *a0, void *a1, void *a2, void *a3)
{
    (void)a1;
    (void)a2;
    char name[512];
    int r = unload_name(a0);
    cb_post_bank(a3, ak_hash_name(u8(a0, name, sizeof name)), r);
    return AK_Success;
}
AKAPI(int32_t) CSharp_UnloadBank__SWIG_8(uint32_t a0, void *a1, void *a2, void *a3)
{
    (void)a1;
    (void)a2;
    cb_post_bank(a3, a0, eng_unload_bank(a0));
    return AK_Success;
}

AKAPI(int32_t) CSharp_ClearBanks(void) { return eng_clear_banks(); }
AKAPI(int32_t) CSharp_ClearPreparedEvents(void) { return AK_Success; }

/* ================================================================ events */
static uint32_t wid(const ak_wchar *s)
{
    char b[512];
    return ak_hash_name(u8(s, b, sizeof b));
}

static uint32_t post(uint32_t ev, uint64_t obj, uint32_t flags, void *cb, void *cookie, uint32_t pid)
{
    /* a callback only when C# registered a package for it (else PostCallbacks aborts on it) */
    if (!cb || !cookie) flags = 0;
    return eng_post_event(ev, obj, flags & AK_EndOfEvent, cookie, pid);
}

static uint32_t post_name(const ak_wchar *name, uint64_t obj, uint32_t flags, void *cb, void *cookie, uint32_t pid)
{
    char b[512];
    u8(name, b, sizeof b);
    uint32_t r = post(ak_hash_name(b), obj, flags, cb, cookie, pid);
    if (!r) AKLOGD("PostEvent %s: unknown event", b);
    return r;
}

AKAPI(uint32_t) CSharp_PostEvent__SWIG_0(uint32_t a0, uint64_t a1, uint32_t a2, void *a3, void *a4, uint32_t a5, void *a6, uint32_t a7)
{ (void)a5; (void)a6; return post(a0, a1, a2, a3, a4, a7); }
AKAPI(uint32_t) CSharp_PostEvent__SWIG_1(uint32_t a0, uint64_t a1, uint32_t a2, void *a3, void *a4, uint32_t a5, void *a6)
{ (void)a5; (void)a6; return post(a0, a1, a2, a3, a4, 0); }
AKAPI(uint32_t) CSharp_PostEvent__SWIG_2(uint32_t a0, uint64_t a1, uint32_t a2, void *a3, void *a4, uint32_t a5)
{ (void)a5; return post(a0, a1, a2, a3, a4, 0); }
AKAPI(uint32_t) CSharp_PostEvent__SWIG_3(uint32_t a0, uint64_t a1, uint32_t a2, void *a3, void *a4) { return post(a0, a1, a2, a3, a4, 0); }
AKAPI(uint32_t) CSharp_PostEvent__SWIG_4(uint32_t a0, uint64_t a1, uint32_t a2) { return post(a0, a1, a2, NULL, NULL, 0); }
AKAPI(uint32_t) CSharp_PostEvent__SWIG_5(uint32_t a0, uint64_t a1) { return post(a0, a1, 0, NULL, NULL, 0); }
AKAPI(uint32_t) CSharp_PostEvent__SWIG_6(const ak_wchar *a0, uint64_t a1, uint32_t a2, void *a3, void *a4, uint32_t a5, void *a6, uint32_t a7)
{ (void)a5; (void)a6; return post_name(a0, a1, a2, a3, a4, a7); }
AKAPI(uint32_t) CSharp_PostEvent__SWIG_7(const ak_wchar *a0, uint64_t a1, uint32_t a2, void *a3, void *a4, uint32_t a5, void *a6)
{ (void)a5; (void)a6; return post_name(a0, a1, a2, a3, a4, 0); }
AKAPI(uint32_t) CSharp_PostEvent__SWIG_8(const ak_wchar *a0, uint64_t a1, uint32_t a2, void *a3, void *a4, uint32_t a5)
{ (void)a5; return post_name(a0, a1, a2, a3, a4, 0); }
AKAPI(uint32_t) CSharp_PostEvent__SWIG_9(const ak_wchar *a0, uint64_t a1, uint32_t a2, void *a3, void *a4) { return post_name(a0, a1, a2, a3, a4, 0); }
AKAPI(uint32_t) CSharp_PostEvent__SWIG_10(const ak_wchar *a0, uint64_t a1, uint32_t a2) { return post_name(a0, a1, a2, NULL, NULL, 0); }
AKAPI(uint32_t) CSharp_PostEvent__SWIG_11(const ak_wchar *a0, uint64_t a1) { return post_name(a0, a1, 0, NULL, NULL, 0); }

AKAPI(uint32_t) CSharp_GetIDFromString__SWIG_0(const ak_wchar *a0) { return wid(a0); }

AKAPI(int32_t) CSharp_ExecuteActionOnEvent__SWIG_0(uint32_t a0, int32_t a1, uint64_t a2, int32_t a3, int32_t a4, uint32_t a5)
{ return eng_execute_action_on_event(a0, a1, a2, a3, a4, a5); }
AKAPI(int32_t) CSharp_ExecuteActionOnEvent__SWIG_1(uint32_t a0, int32_t a1, uint64_t a2, int32_t a3, int32_t a4)
{ return eng_execute_action_on_event(a0, a1, a2, a3, a4, 0); }
AKAPI(int32_t) CSharp_ExecuteActionOnEvent__SWIG_2(uint32_t a0, int32_t a1, uint64_t a2, int32_t a3)
{ return eng_execute_action_on_event(a0, a1, a2, a3, 4, 0); }
AKAPI(int32_t) CSharp_ExecuteActionOnEvent__SWIG_3(uint32_t a0, int32_t a1, uint64_t a2)
{ return eng_execute_action_on_event(a0, a1, a2, 0, 4, 0); }
AKAPI(int32_t) CSharp_ExecuteActionOnEvent__SWIG_4(uint32_t a0, int32_t a1)
{ return eng_execute_action_on_event(a0, a1, AK_INVALID_GAME_OBJECT, 0, 4, 0); }
AKAPI(int32_t) CSharp_ExecuteActionOnEvent__SWIG_5(const ak_wchar *a0, int32_t a1, uint64_t a2, int32_t a3, int32_t a4, uint32_t a5)
{ return eng_execute_action_on_event(wid(a0), a1, a2, a3, a4, a5); }
AKAPI(int32_t) CSharp_ExecuteActionOnEvent__SWIG_6(const ak_wchar *a0, int32_t a1, uint64_t a2, int32_t a3, int32_t a4)
{ return eng_execute_action_on_event(wid(a0), a1, a2, a3, a4, 0); }
AKAPI(int32_t) CSharp_ExecuteActionOnEvent__SWIG_7(const ak_wchar *a0, int32_t a1, uint64_t a2, int32_t a3)
{ return eng_execute_action_on_event(wid(a0), a1, a2, a3, 4, 0); }
AKAPI(int32_t) CSharp_ExecuteActionOnEvent__SWIG_8(const ak_wchar *a0, int32_t a1, uint64_t a2)
{ return eng_execute_action_on_event(wid(a0), a1, a2, 0, 4, 0); }
AKAPI(int32_t) CSharp_ExecuteActionOnEvent__SWIG_9(const ak_wchar *a0, int32_t a1)
{ return eng_execute_action_on_event(wid(a0), a1, AK_INVALID_GAME_OBJECT, 0, 4, 0); }

AKAPI(void) CSharp_StopAll__SWIG_0(uint64_t a0) { eng_stop_all(a0); }
AKAPI(void) CSharp_StopAll__SWIG_1(void) { eng_stop_all(AK_INVALID_GAME_OBJECT); }
AKAPI(void) CSharp_StopPlayingID__SWIG_0(uint32_t a0, int32_t a1, int32_t a2) { (void)a2; eng_stop_playing_id(a0, a1); }
AKAPI(void) CSharp_StopPlayingID__SWIG_1(uint32_t a0, int32_t a1) { eng_stop_playing_id(a0, a1); }
AKAPI(void) CSharp_StopPlayingID__SWIG_2(uint32_t a0) { eng_stop_playing_id(a0, 0); }

/* ================================================================ game syncs */
AKAPI(int32_t) CSharp_SetSwitch__SWIG_0(uint32_t a0, uint32_t a1, uint64_t a2) { return eng_set_switch(a0, a1, a2); }
AKAPI(int32_t) CSharp_SetSwitch__SWIG_1(const ak_wchar *a0, const ak_wchar *a1, uint64_t a2) { return eng_set_switch(wid(a0), wid(a1), a2); }
AKAPI(int32_t) CSharp_SetState__SWIG_0(uint32_t a0, uint32_t a1) { return eng_set_state(a0, a1); }
AKAPI(int32_t) CSharp_SetState__SWIG_1(const ak_wchar *a0, const ak_wchar *a1) { return eng_set_state(wid(a0), wid(a1)); }

AKAPI(int32_t) CSharp_SetRTPCValue__SWIG_0(uint32_t a0, float a1, uint64_t a2, int32_t a3, int32_t a4, int32_t a5)
{ (void)a4; (void)a5; return eng_set_rtpc(a0, a1, a2, 0, a3); }
AKAPI(int32_t) CSharp_SetRTPCValue__SWIG_1(uint32_t a0, float a1, uint64_t a2, int32_t a3, int32_t a4)
{ (void)a4; return eng_set_rtpc(a0, a1, a2, 0, a3); }
AKAPI(int32_t) CSharp_SetRTPCValue__SWIG_2(uint32_t a0, float a1, uint64_t a2, int32_t a3) { return eng_set_rtpc(a0, a1, a2, 0, a3); }
AKAPI(int32_t) CSharp_SetRTPCValue__SWIG_3(uint32_t a0, float a1, uint64_t a2) { return eng_set_rtpc(a0, a1, a2, 0, 0); }
AKAPI(int32_t) CSharp_SetRTPCValue__SWIG_4(uint32_t a0, float a1) { return eng_set_rtpc(a0, a1, AK_INVALID_GAME_OBJECT, 0, 0); }
AKAPI(int32_t) CSharp_SetRTPCValue__SWIG_5(const ak_wchar *a0, float a1, uint64_t a2, int32_t a3, int32_t a4, int32_t a5)
{ (void)a4; (void)a5; return eng_set_rtpc(wid(a0), a1, a2, 0, a3); }
AKAPI(int32_t) CSharp_SetRTPCValue__SWIG_6(const ak_wchar *a0, float a1, uint64_t a2, int32_t a3, int32_t a4)
{ (void)a4; return eng_set_rtpc(wid(a0), a1, a2, 0, a3); }
AKAPI(int32_t) CSharp_SetRTPCValue__SWIG_7(const ak_wchar *a0, float a1, uint64_t a2, int32_t a3) { return eng_set_rtpc(wid(a0), a1, a2, 0, a3); }
AKAPI(int32_t) CSharp_SetRTPCValue__SWIG_8(const ak_wchar *a0, float a1, uint64_t a2) { return eng_set_rtpc(wid(a0), a1, a2, 0, 0); }
AKAPI(int32_t) CSharp_SetRTPCValue__SWIG_9(const ak_wchar *a0, float a1) { return eng_set_rtpc(wid(a0), a1, AK_INVALID_GAME_OBJECT, 0, 0); }

AKAPI(int32_t) CSharp_SetRTPCValueByPlayingID__SWIG_0(uint32_t a0, float a1, uint32_t a2, int32_t a3, int32_t a4, int32_t a5)
{ (void)a4; (void)a5; return eng_set_rtpc(a0, a1, AK_INVALID_GAME_OBJECT, a2, a3); }
AKAPI(int32_t) CSharp_SetRTPCValueByPlayingID__SWIG_1(uint32_t a0, float a1, uint32_t a2, int32_t a3, int32_t a4)
{ (void)a4; return eng_set_rtpc(a0, a1, AK_INVALID_GAME_OBJECT, a2, a3); }
AKAPI(int32_t) CSharp_SetRTPCValueByPlayingID__SWIG_2(uint32_t a0, float a1, uint32_t a2, int32_t a3) { return eng_set_rtpc(a0, a1, AK_INVALID_GAME_OBJECT, a2, a3); }
AKAPI(int32_t) CSharp_SetRTPCValueByPlayingID__SWIG_3(uint32_t a0, float a1, uint32_t a2) { return eng_set_rtpc(a0, a1, AK_INVALID_GAME_OBJECT, a2, 0); }
AKAPI(int32_t) CSharp_SetRTPCValueByPlayingID__SWIG_4(const ak_wchar *a0, float a1, uint32_t a2, int32_t a3, int32_t a4, int32_t a5)
{ (void)a4; (void)a5; return eng_set_rtpc(wid(a0), a1, AK_INVALID_GAME_OBJECT, a2, a3); }
AKAPI(int32_t) CSharp_SetRTPCValueByPlayingID__SWIG_5(const ak_wchar *a0, float a1, uint32_t a2, int32_t a3, int32_t a4)
{ (void)a4; return eng_set_rtpc(wid(a0), a1, AK_INVALID_GAME_OBJECT, a2, a3); }
AKAPI(int32_t) CSharp_SetRTPCValueByPlayingID__SWIG_6(const ak_wchar *a0, float a1, uint32_t a2, int32_t a3) { return eng_set_rtpc(wid(a0), a1, AK_INVALID_GAME_OBJECT, a2, a3); }
AKAPI(int32_t) CSharp_SetRTPCValueByPlayingID__SWIG_7(const ak_wchar *a0, float a1, uint32_t a2) { return eng_set_rtpc(wid(a0), a1, AK_INVALID_GAME_OBJECT, a2, 0); }

AKAPI(int32_t) CSharp_ResetRTPCValue__SWIG_0(uint32_t a0, uint64_t a1, int32_t a2, int32_t a3, int32_t a4) { (void)a3; (void)a4; return eng_reset_rtpc(a0, a1, 0, a2); }
AKAPI(int32_t) CSharp_ResetRTPCValue__SWIG_1(uint32_t a0, uint64_t a1, int32_t a2, int32_t a3) { (void)a3; return eng_reset_rtpc(a0, a1, 0, a2); }
AKAPI(int32_t) CSharp_ResetRTPCValue__SWIG_2(uint32_t a0, uint64_t a1, int32_t a2) { return eng_reset_rtpc(a0, a1, 0, a2); }
AKAPI(int32_t) CSharp_ResetRTPCValue__SWIG_3(uint32_t a0, uint64_t a1) { return eng_reset_rtpc(a0, a1, 0, 0); }
AKAPI(int32_t) CSharp_ResetRTPCValue__SWIG_4(uint32_t a0) { return eng_reset_rtpc(a0, AK_INVALID_GAME_OBJECT, 0, 0); }
AKAPI(int32_t) CSharp_ResetRTPCValue__SWIG_5(const ak_wchar *a0, uint64_t a1, int32_t a2, int32_t a3, int32_t a4) { (void)a3; (void)a4; return eng_reset_rtpc(wid(a0), a1, 0, a2); }
AKAPI(int32_t) CSharp_ResetRTPCValue__SWIG_6(const ak_wchar *a0, uint64_t a1, int32_t a2, int32_t a3) { (void)a3; return eng_reset_rtpc(wid(a0), a1, 0, a2); }
AKAPI(int32_t) CSharp_ResetRTPCValue__SWIG_7(const ak_wchar *a0, uint64_t a1, int32_t a2) { return eng_reset_rtpc(wid(a0), a1, 0, a2); }
AKAPI(int32_t) CSharp_ResetRTPCValue__SWIG_8(const ak_wchar *a0, uint64_t a1) { return eng_reset_rtpc(wid(a0), a1, 0, 0); }
AKAPI(int32_t) CSharp_ResetRTPCValue__SWIG_9(const ak_wchar *a0) { return eng_reset_rtpc(wid(a0), AK_INVALID_GAME_OBJECT, 0, 0); }

AKAPI(int32_t) CSharp_GetRTPCValue__SWIG_0(uint32_t a0, uint64_t a1, uint32_t a2, float *a3, int32_t *a4)
{
    (void)a2;
    float v = 0;
    eng_get_rtpc(a0, a1, &v);
    if (a3) *a3 = v;
    if (a4) *a4 = a1 == AK_INVALID_GAME_OBJECT ? 1 /* RTPCValue_Global */ : 2 /* RTPCValue_GameObject */;
    return AK_Success;
}
AKAPI(int32_t) CSharp_GetRTPCValue__SWIG_1(const ak_wchar *a0, uint64_t a1, uint32_t a2, float *a3, int32_t *a4)
{
    return CSharp_GetRTPCValue__SWIG_0(wid(a0), a1, a2, a3, a4);
}

/* ================================================================ game objects, listeners */
AKAPI(int32_t) CSharp_RegisterGameObjInternal(uint64_t a0) { return eng_register_obj(a0); }
AKAPI(int32_t) CSharp_RegisterGameObjInternal_WithName(uint64_t a0, const ak_wchar *a1) { (void)a1; return eng_register_obj(a0); }
AKAPI(int32_t) CSharp_UnregisterGameObjInternal(uint64_t a0) { return eng_unregister_obj(a0); }
AKAPI(int32_t) CSharp_UnregisterAllGameObj(void) { eng_unregister_all(); return AK_Success; }

AKAPI(int32_t) CSharp_SetObjectPosition(uint64_t a0, float a1, float a2, float a3, float a4, float a5, float a6, float a7, float a8, float a9)
{
    float p[3] = { a1, a2, a3 }, f[3] = { a4, a5, a6 }, t[3] = { a7, a8, a9 };
    return eng_set_position(a0, p, f, t);
}

AKAPI(int32_t) CSharp_SetScalingFactor(uint64_t a0, float a1) { eng_set_scaling_factor(a0, a1); return AK_Success; }
AKAPI(int32_t) CSharp_AddDefaultListener(uint64_t a0) { return eng_listener_default(a0, 1); }
AKAPI(int32_t) CSharp_RemoveDefaultListener(uint64_t a0) { return eng_listener_default(a0, 0); }
AKAPI(int32_t) CSharp_SetDefaultListeners(uint64_t *a0, uint32_t a1)
{
    /* replace the set */
    eng_lock();
    eng_unlock();
    for (uint32_t i = 0; a0 && i < a1; i++) eng_listener_default(a0[i], 1);
    return AK_Success;
}
AKAPI(int32_t) CSharp_SetListeners(uint64_t a0, uint64_t *a1, uint32_t a2) { return eng_set_listeners(a0, a1, a2); }
AKAPI(int32_t) CSharp_AddListener(uint64_t a0, uint64_t a1) { return eng_add_listener(a0, a1, 1); }
AKAPI(int32_t) CSharp_RemoveListener(uint64_t a0, uint64_t a1) { return eng_add_listener(a0, a1, 0); }
AKAPI(int32_t) CSharp_ResetListenersToDefault(uint64_t a0) { return eng_reset_listeners(a0); }
AKAPI(int32_t) CSharp_SetListenerSpatialization__SWIG_0(uint64_t a0, int32_t a1, void *a2, float *a3) { (void)a0; (void)a1; (void)a2; (void)a3; return AK_Success; }
AKAPI(int32_t) CSharp_SetListenerSpatialization__SWIG_1(uint64_t a0, int32_t a1, void *a2) { (void)a0; (void)a1; (void)a2; return AK_Success; }
AKAPI(int32_t) CSharp_SetEmitterAuxSendValues(uint64_t a0, void *a1, uint32_t a2) { (void)a0; (void)a1; (void)a2; return AK_Success; }
AKAPI(int32_t) CSharp_SetGameObjectAuxSendValues(uint64_t a0, void *a1, uint32_t a2) { (void)a0; (void)a1; (void)a2; return AK_Success; }
AKAPI(int32_t) CSharp_SetGameObjectOutputBusVolume(uint64_t a0, uint64_t a1, float a2) { (void)a0; (void)a1; (void)a2; return AK_Success; }
AKAPI(int32_t) CSharp_SetObjectObstructionAndOcclusion(uint64_t a0, uint64_t a1, float a2, float a3) { (void)a0; (void)a1; (void)a2; (void)a3; return AK_Success; }
AKAPI(int32_t) CSharp_SetPanningRule__SWIG_0(int32_t a0, uint64_t a1) { (void)a1; eng_set_panning_rule(a0); return AK_Success; }
AKAPI(int32_t) CSharp_SetPanningRule__SWIG_1(int32_t a0) { eng_set_panning_rule(a0); return AK_Success; }
AKAPI(int32_t) CSharp_GetIsGameObjectActive(uint64_t a0) { (void)a0; return 1; }

AKAPI(int32_t) CSharp_SetMultiplePositions__SWIG_0(uint64_t a0, void *a1, uint16_t a2, int32_t a3)
{
    (void)a3;
    /* an AkPositionArray / AkChannelEmitter buffer: the first position (9 floats) is used */
    if (a1 && a2) {
        const float *x = (const float *)a1;
        float p[3] = { x[0], x[1], x[2] }, f[3] = { x[3], x[4], x[5] }, t[3] = { x[6], x[7], x[8] };
        eng_set_position(a0, p, f, t);
    }
    return AK_Success;
}
AKAPI(int32_t) CSharp_SetMultiplePositions__SWIG_1(uint64_t a0, void *a1, uint16_t a2) { return CSharp_SetMultiplePositions__SWIG_0(a0, a1, a2, 0); }
AKAPI(int32_t) CSharp_SetMultiplePositions__SWIG_2(uint64_t a0, void *a1, uint16_t a2, int32_t a3) { return CSharp_SetMultiplePositions__SWIG_0(a0, a1, a2, a3); }
AKAPI(int32_t) CSharp_SetMultiplePositions__SWIG_3(uint64_t a0, void *a1, uint16_t a2) { return CSharp_SetMultiplePositions__SWIG_0(a0, a1, a2, 0); }

/* ================================================================ rendering, suspend */
AKAPI(int32_t) CSharp_RenderAudio__SWIG_0(int32_t a0) { (void)a0; return AK_Success; } /* the mix runs on the output's thread */
AKAPI(int32_t) CSharp_RenderAudio__SWIG_1(void) { return AK_Success; }

AKAPI(int32_t) CSharp_Suspend__SWIG_0(int32_t a0)
{
    if (!g_inited) return AK_Fail;
    if (!(a0 & 0xff)) {   /* in_bRenderAnyway (a C# bool: only its low byte is meaningful): keep mixing when set */
        eng_set_suspended(1);
        out_pause(1);
    }
    return AK_Success;
}
AKAPI(int32_t) CSharp_Suspend__SWIG_1(void) { return CSharp_Suspend__SWIG_0(0); }
AKAPI(int32_t) CSharp_WakeupFromSuspend(void)
{
    if (!g_inited) return AK_Fail;
    eng_set_suspended(0);
    out_pause(0);
    return AK_Success;
}

AKAPI(int32_t) CSharp_SetMaxNumVoicesLimit(uint16_t a0) { if (a0) eng_set_max_voices(a0); return AK_Success; }
AKAPI(int32_t) CSharp_SetVolumeThreshold(float a0) { (void)a0; return AK_Success; }

/* ================================================================ logging */
AKAPI(void) CSharp_SetErrorLogger__SWIG_0(void *a0) { g_error_logger = (void (*)(const char *))a0; }
AKAPI(void) CSharp_SetErrorLogger__SWIG_1(void) { g_error_logger = NULL; }

/* ================================================================ AkChannelConfig */
static uint32_t popcount32(uint32_t x)
{
    uint32_t n = 0;
    while (x) { n += x & 1; x >>= 1; }
    return n;
}
AKAPI(void) CSharp_AkChannelConfig_Clear(void *a0) { if (a0) memset(a0, 0, sizeof(ak_AkChannelConfig)); }
AKAPI(void) CSharp_AkChannelConfig_SetStandard(void *a0, uint32_t a1)
{
    ak_AkChannelConfig *c = (ak_AkChannelConfig *)a0;
    if (!c) return;
    c->uNumChannels = popcount32(a1);
    c->eConfigType = 1; /* AK_ChannelConfigType_Standard */
    c->uChannelMask = a1;
}
AKAPI(void) CSharp_AkChannelConfig_SetStandardOrAnonymous(void *a0, uint32_t a1, uint32_t a2)
{
    ak_AkChannelConfig *c = (ak_AkChannelConfig *)a0;
    if (!c) return;
    c->uNumChannels = a1;
    c->eConfigType = a2 ? 1 : 0;
    c->uChannelMask = a2;
}
AKAPI(void) CSharp_AkChannelConfig_SetAnonymous(void *a0, uint32_t a1)
{
    ak_AkChannelConfig *c = (ak_AkChannelConfig *)a0;
    if (!c) return;
    c->uNumChannels = a1;
    c->eConfigType = 0;
    c->uChannelMask = 0;
}
AKAPI(void) CSharp_AkChannelConfig_SetAmbisonic(void *a0, uint32_t a1)
{
    ak_AkChannelConfig *c = (ak_AkChannelConfig *)a0;
    if (!c) return;
    c->uNumChannels = a1;
    c->eConfigType = 2;
    c->uChannelMask = 0;
}
AKAPI(int32_t) CSharp_AkChannelConfig_IsValid(void *a0) { return a0 && ((ak_AkChannelConfig *)a0)->uNumChannels != 0; }
AKAPI(uint32_t) CSharp_AkChannelConfig_Serialize(void *a0)
{
    ak_AkChannelConfig *c = (ak_AkChannelConfig *)a0;
    return c ? (c->uNumChannels & 0xff) | (c->eConfigType & 0xf) << 8 | (c->uChannelMask & 0xfffff) << 12 : 0;
}
AKAPI(void) CSharp_AkChannelConfig_Deserialize(void *a0, uint32_t a1)
{
    ak_AkChannelConfig *c = (ak_AkChannelConfig *)a0;
    if (!c) return;
    c->uNumChannels = a1 & 0xff;
    c->eConfigType = (a1 >> 8) & 0xf;
    c->uChannelMask = a1 >> 12;
}
AKAPI(void *) CSharp_new_AkChannelConfig__SWIG_1(uint32_t a0, uint32_t a1)
{
    ak_AkChannelConfig *c = (ak_AkChannelConfig *)ak_calloc(sizeof *c);
    if (c) { c->uNumChannels = a0; c->uChannelMask = a1; c->eConfigType = a1 ? 1 : 0; }
    return c;
}
