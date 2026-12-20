// steam_flat.cpp -- Steam's flat C API for achievements, stats and callbacks,
// answered from steam_core. For any runtime that loads a native
// libsteam_api.so: IL2CPP (Steamworks.NET, Facepunch), a native port.
//
// Both generations of the flat API are here: the one with SDK 1.48+ names
// (GetStatInt32, ...), and the earlier one Steamworks.NET up to 13 imports
// (GetStat for int32, GetStat0 for float). The interface pointer every call
// takes is not read: there is one game and one user.
//
// Callbacks reach the game one of two ways, as with Steam:
//   * ManualDispatch (Steamworks.NET 14+): the game pulls them;
//   * SteamAPI_RegisterCallback + SteamAPI_RunCallbacks: each registered
//     CCallbackBase has Run(param) called through its vtable (slot 0).

#include "steam_core.h"

#include <pthread.h>
#include <stdint.h>
#include <string.h>

#define EXPORT extern "C" __attribute__((visibility("default")))

typedef uint64_t SteamAPICall_t;
typedef uint64_t SteamLeaderboard_t;

namespace {

uint64_t g_user_stats_object[4];

pthread_mutex_t g_callbacks_lock = PTHREAD_MUTEX_INITIALIZER;
bool g_manual_dispatch;
struct Registered {
    void* object;
    int32_t id;
};
Registered g_registered[256];
int g_registered_n;

}  // namespace

// ── ISteamUserStats ─────────────────────────────────────────────────────────

EXPORT void* SteamAPI_SteamUserStats_v011(void) { return g_user_stats_object; }
EXPORT void* SteamAPI_SteamUserStats_v012(void) { return g_user_stats_object; }
EXPORT void* SteamAPI_SteamUserStats_v013(void) { return g_user_stats_object; }

EXPORT bool SteamAPI_ISteamUserStats_RequestCurrentStats(void*) { return sc_request_current_stats(); }

EXPORT bool SteamAPI_ISteamUserStats_GetStatInt32(void*, const char* name, int32_t* data) { return sc_get_stat_int(name, data); }
EXPORT bool SteamAPI_ISteamUserStats_GetStatFloat(void*, const char* name, float* data) { return sc_get_stat_float(name, data); }
EXPORT bool SteamAPI_ISteamUserStats_SetStatInt32(void*, const char* name, int32_t data) { return sc_set_stat_int(name, data); }
EXPORT bool SteamAPI_ISteamUserStats_SetStatFloat(void*, const char* name, float data) { return sc_set_stat_float(name, data); }
EXPORT bool SteamAPI_ISteamUserStats_GetStat(void*, const char* name, int32_t* data) { return sc_get_stat_int(name, data); }
EXPORT bool SteamAPI_ISteamUserStats_GetStat0(void*, const char* name, float* data) { return sc_get_stat_float(name, data); }
EXPORT bool SteamAPI_ISteamUserStats_SetStat(void*, const char* name, int32_t data) { return sc_set_stat_int(name, data); }
EXPORT bool SteamAPI_ISteamUserStats_SetStat0(void*, const char* name, float data) { return sc_set_stat_float(name, data); }
EXPORT bool SteamAPI_ISteamUserStats_UpdateAvgRateStat(void*, const char* name, float count, double length)
{
    return sc_update_avg_rate(name, count, length);
}

EXPORT bool SteamAPI_ISteamUserStats_GetAchievement(void*, const char* name, bool* achieved)
{
    return sc_get_achievement(name, achieved, nullptr);
}
EXPORT bool SteamAPI_ISteamUserStats_SetAchievement(void*, const char* name) { return sc_set_achievement(name); }
EXPORT bool SteamAPI_ISteamUserStats_ClearAchievement(void*, const char* name) { return sc_clear_achievement(name); }
EXPORT bool SteamAPI_ISteamUserStats_GetAchievementAndUnlockTime(void*, const char* name, bool* achieved, uint32_t* time)
{
    return sc_get_achievement(name, achieved, time);
}
EXPORT bool SteamAPI_ISteamUserStats_StoreStats(void*) { return sc_store_stats(); }
EXPORT int32_t SteamAPI_ISteamUserStats_GetAchievementIcon(void*, const char*) { return 0; }
EXPORT const char* SteamAPI_ISteamUserStats_GetAchievementDisplayAttribute(void*, const char* name, const char* key)
{
    return sc_achievement_attribute(name, key);
}
EXPORT bool SteamAPI_ISteamUserStats_IndicateAchievementProgress(void*, const char* name, uint32_t current, uint32_t max)
{
    return sc_indicate_progress(name, current, max);
}
EXPORT uint32_t SteamAPI_ISteamUserStats_GetNumAchievements(void*) { return sc_num_achievements(); }
EXPORT const char* SteamAPI_ISteamUserStats_GetAchievementName(void*, uint32_t index) { return sc_achievement_name(index); }
EXPORT bool SteamAPI_ISteamUserStats_GetAchievementProgressLimitsInt32(void*, const char* name, int32_t* min, int32_t* max)
{
    float lo, hi;
    if (!sc_progress_limits(name, &lo, &hi)) return false;
    if (min) *min = (int32_t)lo;
    if (max) *max = (int32_t)hi;
    return true;
}
EXPORT bool SteamAPI_ISteamUserStats_GetAchievementProgressLimitsFloat(void*, const char* name, float* min, float* max)
{
    return sc_progress_limits(name, min, max);
}

// Other users, leaderboards and global stats need Steam's servers: there are
// none to ask, and every answer says so.
EXPORT SteamAPICall_t SteamAPI_ISteamUserStats_RequestUserStats(void*, uint64_t) { return 0; }
EXPORT bool SteamAPI_ISteamUserStats_GetUserStatInt32(void*, uint64_t, const char*, int32_t*) { return false; }
EXPORT bool SteamAPI_ISteamUserStats_GetUserStatFloat(void*, uint64_t, const char*, float*) { return false; }
EXPORT bool SteamAPI_ISteamUserStats_GetUserStat(void*, uint64_t, const char*, int32_t*) { return false; }
EXPORT bool SteamAPI_ISteamUserStats_GetUserStat0(void*, uint64_t, const char*, float*) { return false; }
EXPORT bool SteamAPI_ISteamUserStats_GetUserAchievement(void*, uint64_t, const char*, bool*) { return false; }
EXPORT bool SteamAPI_ISteamUserStats_GetUserAchievementAndUnlockTime(void*, uint64_t, const char*, bool*, uint32_t*) { return false; }
// Never wipes the account's progress: the launcher only ever adds to Steam's.
EXPORT bool SteamAPI_ISteamUserStats_ResetAllStats(void*, bool) { return false; }
EXPORT SteamAPICall_t SteamAPI_ISteamUserStats_FindOrCreateLeaderboard(void*, const char*, int32_t, int32_t) { return 0; }
EXPORT SteamAPICall_t SteamAPI_ISteamUserStats_FindLeaderboard(void*, const char*) { return 0; }
EXPORT const char* SteamAPI_ISteamUserStats_GetLeaderboardName(void*, SteamLeaderboard_t) { return ""; }
EXPORT int32_t SteamAPI_ISteamUserStats_GetLeaderboardEntryCount(void*, SteamLeaderboard_t) { return 0; }
EXPORT int32_t SteamAPI_ISteamUserStats_GetLeaderboardSortMethod(void*, SteamLeaderboard_t) { return 0; }
EXPORT int32_t SteamAPI_ISteamUserStats_GetLeaderboardDisplayType(void*, SteamLeaderboard_t) { return 0; }
EXPORT SteamAPICall_t SteamAPI_ISteamUserStats_DownloadLeaderboardEntries(void*, SteamLeaderboard_t, int32_t, int32_t, int32_t) { return 0; }
EXPORT SteamAPICall_t SteamAPI_ISteamUserStats_DownloadLeaderboardEntriesForUsers(void*, SteamLeaderboard_t, uint64_t*, int32_t) { return 0; }
EXPORT bool SteamAPI_ISteamUserStats_GetDownloadedLeaderboardEntry(void*, uint64_t, int32_t, void*, int32_t*, int32_t) { return false; }
EXPORT SteamAPICall_t SteamAPI_ISteamUserStats_UploadLeaderboardScore(void*, SteamLeaderboard_t, int32_t, int32_t, const int32_t*, int32_t) { return 0; }
EXPORT SteamAPICall_t SteamAPI_ISteamUserStats_AttachLeaderboardUGC(void*, SteamLeaderboard_t, uint64_t) { return 0; }
EXPORT SteamAPICall_t SteamAPI_ISteamUserStats_GetNumberOfCurrentPlayers(void*) { return 0; }
EXPORT SteamAPICall_t SteamAPI_ISteamUserStats_RequestGlobalAchievementPercentages(void*) { return 0; }
EXPORT int32_t SteamAPI_ISteamUserStats_GetMostAchievedAchievementInfo(void*, char*, uint32_t, float*, bool*) { return -1; }
EXPORT int32_t SteamAPI_ISteamUserStats_GetNextMostAchievedAchievementInfo(void*, int32_t, char*, uint32_t, float*, bool*) { return -1; }
EXPORT bool SteamAPI_ISteamUserStats_GetAchievementAchievedPercent(void*, const char*, float*) { return false; }
EXPORT SteamAPICall_t SteamAPI_ISteamUserStats_RequestGlobalStats(void*, int32_t) { return 0; }
EXPORT bool SteamAPI_ISteamUserStats_GetGlobalStatInt64(void*, const char*, int64_t*) { return false; }
EXPORT bool SteamAPI_ISteamUserStats_GetGlobalStatDouble(void*, const char*, double*) { return false; }
EXPORT int32_t SteamAPI_ISteamUserStats_GetGlobalStatHistoryInt64(void*, const char*, int64_t*, uint32_t) { return 0; }
EXPORT int32_t SteamAPI_ISteamUserStats_GetGlobalStatHistoryDouble(void*, const char*, double*, uint32_t) { return 0; }

// ── callbacks ──────────────────────────────────────────────────────────────

EXPORT void SteamAPI_ManualDispatch_Init(void) { g_manual_dispatch = true; }
EXPORT void SteamAPI_ManualDispatch_RunFrame(int32_t) {}

// CallbackMsg_t { HSteamUser m_hSteamUser; int m_iCallback; uint8* m_pubParam; int m_cubParam; },
// written field by field: the same offsets packed by 4 or 8, and the game's
// copy may be the smaller one.
EXPORT bool SteamAPI_ManualDispatch_GetNextCallback(int32_t, void* message)
{
    int32_t id;
    const void* data;
    uint32_t size;
    if (!message || !sc_peek_callback(&id, &data, &size)) return false;
    uint8_t* m = (uint8_t*)message;
    int32_t user = 1, length = (int32_t)size;
    memcpy(m, &user, 4);
    memcpy(m + 4, &id, 4);
    memcpy(m + 8, &data, sizeof data);
    memcpy(m + 16, &length, 4);
    return true;
}

EXPORT void SteamAPI_ManualDispatch_FreeLastCallback(int32_t) { sc_pop_callback(); }

EXPORT bool SteamAPI_ManualDispatch_GetAPICallResult(int32_t, SteamAPICall_t, void*, int32_t, int32_t, bool* failed)
{
    if (failed) *failed = true;
    return false;
}

// CCallbackBase: a vtable, then uint8 m_nCallbackFlags (bit 0: registered), then int m_iCallback.
EXPORT void SteamAPI_RegisterCallback(void* callback, int32_t id)
{
    if (!callback) return;
    pthread_mutex_lock(&g_callbacks_lock);
    if (g_registered_n < (int)(sizeof g_registered / sizeof g_registered[0])) {
        g_registered[g_registered_n++] = Registered{callback, id};
        ((uint8_t*)callback)[8] |= 1;
    }
    pthread_mutex_unlock(&g_callbacks_lock);
}

EXPORT void SteamAPI_UnregisterCallback(void* callback)
{
    pthread_mutex_lock(&g_callbacks_lock);
    for (int i = 0; i < g_registered_n; i++) {
        if (g_registered[i].object != callback) continue;
        g_registered[i--] = g_registered[--g_registered_n];
        ((uint8_t*)callback)[8] &= (uint8_t)~1;
    }
    pthread_mutex_unlock(&g_callbacks_lock);
}

EXPORT void SteamAPI_RunCallbacks(void)
{
    if (g_manual_dispatch) return;
    int32_t id;
    const void* data;
    while (sc_peek_callback(&id, &data, nullptr)) {
        Registered targets[256];
        int n = 0;
        pthread_mutex_lock(&g_callbacks_lock);
        for (int i = 0; i < g_registered_n; i++)
            if (g_registered[i].id == id) targets[n++] = g_registered[i];
        pthread_mutex_unlock(&g_callbacks_lock);
        for (int i = 0; i < n; i++) {
            typedef void (*Run)(void* self, const void* param);
            Run run = (*(Run**)targets[i].object)[0];
            run(targets[i].object, data);
        }
        sc_pop_callback();
    }
}
