// steam_core.h -- a game's Steam achievements and stats, the same in every runtime.
//
// A game asks Steam about its achievements through one of Steam's ABIs, and a
// runtime answers that ABI with an adapter: the flat C exports (steam_flat.cpp,
// for code that loads a native libsteam_api.so: IL2CPP, a native port), or the
// C++ interface objects (core/x64-recomp/src/hle_steam.cpp, for a recompiled
// program). Every adapter answers from here, so achievements behave the same
// whatever runs the game.
//
// What it reads and writes is the launcher's contract (Achievements.kt), in
// $UNATIVE_GAME_FILES/achievements:
//
//   game.txt    written by the launcher before every launch: the app, the
//               callback packing of the game's ABI, the account, and the
//               schema with what Steam and this device already have.
//   local.json  written here, whole and atomically, whenever the game unlocks
//               an achievement or stores its stats: every achievement unlocked
//               (with its time) and every stat's value. The launcher sends what
//               Steam does not have yet.
//
// Without game.txt (a game that is not on Steam) nothing is available and
// every call answers as Steam does when it is not running.
//
// Not thread-safe across calls that return pointers: a string returned here
// lives as long as the process, a callback until sc_pop_callback.

#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The callbacks this produces (their k_iCallback). */
enum {
    SC_USER_STATS_RECEIVED = 1101,
    SC_USER_STATS_STORED = 1102,
    SC_USER_ACHIEVEMENT_STORED = 1103,
};

/* Whether the launcher prepared this game for Steam: Steam is "running". */
bool sc_available(void);
uint32_t sc_app_id(void);
/* Whether a Steam account is signed in for this game. */
bool sc_logged_on(void);
/* The signed-in account: its SteamID (0 when the launcher gave none), and the
 * name its friends see (the account's name when none was given). */
uint64_t sc_steam_id(void);
const char* sc_persona_name(void);
/* Whether the account owns an app: this game, or one of its DLC that the
 * launcher confirmed from the account's own licences (owned-dlc.txt, see
 * DlcOwnership.kt) -- nothing else is assumed. */
bool sc_owns_app(uint32_t app);
uint32_t sc_dlc_count(void);
uint32_t sc_dlc_at(uint32_t index);

/* Steam Cloud's files for this game (ISteamRemoteStorage), kept in
 * $UNATIVE_GAME_FILES/remote. Names are case-insensitive and stored in lower
 * case, as Steam does; a name may hold '/'. A name returned by
 * sc_file_name lives until the next write or delete. */
bool sc_file_write(const char* name, const void* data, int32_t size);
int32_t sc_file_read(const char* name, void* data, int32_t size);
bool sc_file_exists(const char* name);
int32_t sc_file_size(const char* name);
int64_t sc_file_timestamp(const char* name);
bool sc_file_delete(const char* name);
int32_t sc_file_count(void);
const char* sc_file_name(int32_t index, int32_t* size);

/* Queues UserStatsReceived_t: the stats are on hand from the start. */
bool sc_request_current_stats(void);

uint32_t sc_num_achievements(void);
const char* sc_achievement_name(uint32_t index);
/* "name", "desc" or "hidden" ("0"/"1"); "" for anything else. */
const char* sc_achievement_attribute(const char* name, const char* key);
bool sc_get_achievement(const char* name, bool* achieved, uint32_t* unlock_time);
bool sc_set_achievement(const char* name);
bool sc_clear_achievement(const char* name);
/* Queues UserAchievementStored_t with the progress, as Steam's overlay shows it. */
bool sc_indicate_progress(const char* name, uint32_t current, uint32_t max);
bool sc_progress_limits(const char* name, float* min, float* max);

bool sc_get_stat_int(const char* name, int32_t* value);
bool sc_get_stat_float(const char* name, float* value);
bool sc_set_stat_int(const char* name, int32_t value);
bool sc_set_stat_float(const char* name, float value);
bool sc_update_avg_rate(const char* name, float count_this_session, double session_length);

/* Writes local.json; queues UserStatsStored_t and a UserAchievementStored_t per new unlock. */
bool sc_store_stats(void);

/* The oldest queued callback, laid out for the game's ABI; valid until sc_pop_callback. */
bool sc_peek_callback(int32_t* id, const void** data, uint32_t* size);
void sc_pop_callback(void);

#ifdef __cplusplus
}
#endif
