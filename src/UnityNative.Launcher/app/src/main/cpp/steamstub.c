// An offline stand-in for Valve's Steam API library, written for this
// project; nothing of the Steamworks SDK is in it.
//
// Built as libunsteamstub.so, a name no game P/Invokes, so that it never
// answers for a game that did not ask for it: the APK's lib directory is on
// every game's library path, and Silksong, for one, must keep finding no Steam
// library at all. The launcher's steam-stub step copies it into the game's
// own pkg/lib/arm64/ under the name the game imports. Steamworks.NET (Cult of
// the Lamb's com.steamworks.net.dll) imports "steam_api", which IL2CPP loads
// as libsteam_api.so.
//
// The game sees the API initialised, the game owned, no achievements, no
// cloud, and only the DLC listed in owned-dlc.txt.
#include <dlfcn.h>
#include <limits.h>
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define EXPORT __attribute__((visibility("default")))

static uint64_t interface_object[8];
#define INTERFACE ((void*)interface_object)

// The DLC that the signed-in account owns, as the launcher last confirmed with
// Steam: one app id per line, among lines of its own. It is in the game's own
// internal files, $UNITYNATIVE_GAME_FILES/owned-dlc.txt, which the game's
// shell names before the engine loads. No file -- signed out, or never
// confirmed -- means no DLC.
#define OWNED_DLC_FILE "owned-dlc.txt"
#define MAX_OWNED_DLC 256

// The game's own app id, in steam_appid.txt like the real library reads it:
// beside this library (where the steam-stub step writes it), or in
// $UNITYNATIVE_GAME_FILES. Without one the app id is 0, and the game is still
// told that it is owned (BIsSubscribed).
#define APP_ID_FILE "steam_appid.txt"

static uint32_t owned_dlc[MAX_OWNED_DLC];
static size_t owned_dlc_count;
static uint32_t app_id;
static pthread_once_t load_once = PTHREAD_ONCE_INIT;

static size_t read_text(const char* path, char* text, size_t size)
{
    FILE* f = fopen(path, "re");
    if (!f) return 0;
    size_t n = fread(text, 1, size - 1, f);
    fclose(f);
    text[n] = 0;
    return n;
}

// Whole lines of digits only: a line cut short by the buffer is never read as
// a shorter id, and nothing else in the file is read as one.
static bool parse_id(const char* line, const char* end, uint32_t* out)
{
    uint64_t id = 0;
    const char* p = line;
    while (p < end && *p >= '0' && *p <= '9' && id <= UINT32_MAX)
        id = id * 10 + (uint64_t)(*p++ - '0');
    if (p != end || p == line || id == 0 || id > UINT32_MAX) return false;
    *out = (uint32_t)id;
    return true;
}

static void read_owned_dlc(const char* path)
{
    static char text[8192];
    if (!read_text(path, text, sizeof text)) return;
    char* end;
    for (char* line = text; (end = strchr(line, '\n')) && owned_dlc_count < MAX_OWNED_DLC; line = end + 1) {
        uint32_t id;
        if (parse_id(line, end, &id)) owned_dlc[owned_dlc_count++] = id;
    }
}

static bool read_app_id(const char* path)
{
    char text[64];
    size_t n = read_text(path, text, sizeof text);
    if (!n) return false;
    const char* end = text;
    while (*end >= '0' && *end <= '9') end++;
    return parse_id(text, end, &app_id);
}

static void load(void)
{
    char path[PATH_MAX];
    const char* files = getenv("UNITYNATIVE_GAME_FILES");

    Dl_info self;
    bool found = false;
    if (dladdr((void*)&load, &self) && self.dli_fname) {
        const char* slash = strrchr(self.dli_fname, '/');
        if (slash) {
            snprintf(path, sizeof path, "%.*s/" APP_ID_FILE, (int)(slash - self.dli_fname), self.dli_fname);
            found = read_app_id(path);
        }
    }
    if (!found && files && *files) {
        snprintf(path, sizeof path, "%s/" APP_ID_FILE, files);
        read_app_id(path);
    }

    if (files && *files) {
        snprintf(path, sizeof path, "%s/" OWNED_DLC_FILE, files);
        read_owned_dlc(path);
    }
}

static uint32_t game_app_id(void)
{
    pthread_once(&load_once, load);
    return app_id;
}

static bool owns_dlc(uint32_t app)
{
    pthread_once(&load_once, load);
    for (size_t i = 0; i < owned_dlc_count; i++)
        if (owned_dlc[i] == app) return true;
    return false;
}

EXPORT bool SteamAPI_RestartAppIfNecessary(uint32_t app) { (void)app; return false; }
EXPORT bool SteamAPI_Init(void) { return true; }
EXPORT bool SteamAPI_IsSteamRunning(void) { return true; }
EXPORT void SteamAPI_Shutdown(void) {}
EXPORT void SteamAPI_RunCallbacks(void) {}
EXPORT void SteamAPI_ReleaseCurrentThreadMemory(void) {}
EXPORT const char* SteamAPI_GetSteamInstallPath(void) { return ""; }
EXPORT int32_t SteamAPI_GetHSteamPipe(void) { return 1; }
EXPORT int32_t SteamAPI_GetHSteamUser(void) { return 1; }

EXPORT void SteamAPI_ManualDispatch_Init(void) {}
EXPORT void SteamAPI_ManualDispatch_RunFrame(int32_t pipe) { (void)pipe; }
EXPORT bool SteamAPI_ManualDispatch_GetNextCallback(int32_t pipe, void* message) { (void)pipe; (void)message; return false; }
EXPORT void SteamAPI_ManualDispatch_FreeLastCallback(int32_t pipe) { (void)pipe; }
EXPORT bool SteamAPI_ManualDispatch_GetAPICallResult(int32_t pipe, uint64_t call, void* result, int32_t size, int32_t expected, bool* failed)
{
    (void)pipe; (void)call; (void)result; (void)size; (void)expected;
    if (failed) *failed = true;
    return false;
}

EXPORT void SteamAPI_RegisterCallback(void* callback, int32_t id) { (void)callback; (void)id; }
EXPORT void SteamAPI_UnregisterCallback(void* callback) { (void)callback; }
EXPORT void SteamAPI_RegisterCallResult(void* callback, uint64_t call) { (void)callback; (void)call; }
EXPORT void SteamAPI_UnregisterCallResult(void* callback, uint64_t call) { (void)callback; (void)call; }
EXPORT void SteamAPI_SetTryCatchCallbacks(bool enabled) { (void)enabled; }
EXPORT void SteamAPI_UseBreakpadCrashHandler(const char* version, const char* date, const char* time, bool full, void* context, void* callback)
{
    (void)version; (void)date; (void)time; (void)full; (void)context; (void)callback;
}
EXPORT void SteamAPI_SetBreakpadAppID(uint32_t app) { (void)app; }
EXPORT void SteamAPI_SetMiniDumpComment(const char* comment) { (void)comment; }
EXPORT void SteamAPI_WriteMiniDump(uint32_t code, void* info, uint32_t build) { (void)code; (void)info; (void)build; }

EXPORT void* SteamInternal_ContextInit(void* context) { (void)context; return NULL; }
EXPORT void* SteamInternal_CreateInterface(const char* version) { (void)version; return INTERFACE; }
EXPORT void* SteamInternal_FindOrCreateUserInterface(int32_t user, const char* version) { (void)user; (void)version; return INTERFACE; }
EXPORT void* SteamInternal_FindOrCreateGameServerInterface(int32_t user, const char* version) { (void)user; (void)version; return INTERFACE; }
EXPORT bool SteamInternal_GameServer_Init(uint32_t ip, uint16_t port, uint16_t gamePort, uint16_t queryPort, int32_t mode, const char* version)
{
    (void)ip; (void)port; (void)gamePort; (void)queryPort; (void)mode; (void)version;
    return false;
}

EXPORT void SteamGameServer_Shutdown(void) {}
EXPORT void SteamGameServer_RunCallbacks(void) {}
EXPORT void SteamGameServer_ReleaseCurrentThreadMemory(void) {}
EXPORT int32_t SteamGameServer_GetHSteamPipe(void) { return 0; }
EXPORT int32_t SteamGameServer_GetHSteamUser(void) { return 0; }

#define CLIENT_GETTER(name) \
    EXPORT void* SteamAPI_ISteamClient_##name(void* self, int32_t user, int32_t pipe, const char* version) \
    { (void)self; (void)user; (void)pipe; (void)version; return INTERFACE; }

CLIENT_GETTER(GetISteamUser)
CLIENT_GETTER(GetISteamGameServer)
CLIENT_GETTER(GetISteamFriends)
CLIENT_GETTER(GetISteamMatchmaking)
CLIENT_GETTER(GetISteamMatchmakingServers)
CLIENT_GETTER(GetISteamGenericInterface)
CLIENT_GETTER(GetISteamUserStats)
CLIENT_GETTER(GetISteamGameServerStats)
CLIENT_GETTER(GetISteamApps)
CLIENT_GETTER(GetISteamNetworking)
CLIENT_GETTER(GetISteamRemoteStorage)
CLIENT_GETTER(GetISteamScreenshots)
CLIENT_GETTER(GetISteamGameSearch)
CLIENT_GETTER(GetISteamHTTP)
CLIENT_GETTER(GetISteamController)
CLIENT_GETTER(GetISteamUGC)
CLIENT_GETTER(GetISteamAppList)
CLIENT_GETTER(GetISteamMusic)
CLIENT_GETTER(GetISteamMusicRemote)
CLIENT_GETTER(GetISteamHTMLSurface)
CLIENT_GETTER(GetISteamInventory)
CLIENT_GETTER(GetISteamVideo)
CLIENT_GETTER(GetISteamParentalSettings)
CLIENT_GETTER(GetISteamInput)
CLIENT_GETTER(GetISteamParties)
CLIENT_GETTER(GetISteamRemotePlay)

EXPORT void* SteamAPI_ISteamClient_GetISteamUtils(void* self, int32_t pipe, const char* version)
{
    (void)self; (void)pipe; (void)version;
    return INTERFACE;
}

EXPORT void SteamAPI_ISteamClient_SetWarningMessageHook(void* self, void* hook) { (void)self; (void)hook; }

EXPORT uint32_t SteamAPI_ISteamUtils_GetAppID(void* self) { (void)self; return game_app_id(); }
EXPORT bool SteamAPI_ISteamUtils_IsSteamInBigPictureMode(void* self) { (void)self; return false; }
EXPORT bool SteamAPI_ISteamUtils_IsSteamRunningOnSteamDeck(void* self) { (void)self; return false; }
EXPORT bool SteamAPI_ISteamUtils_IsOverlayEnabled(void* self) { (void)self; return false; }
EXPORT uint8_t SteamAPI_ISteamUtils_GetCurrentBatteryPower(void* self) { (void)self; return 255; }
EXPORT bool SteamAPI_ISteamUtils_ShowGamepadTextInput(void* self, int32_t mode, int32_t lineMode, const char* description, uint32_t max, const char* existing)
{
    (void)self; (void)mode; (void)lineMode; (void)description; (void)max; (void)existing;
    return false;
}
EXPORT bool SteamAPI_ISteamUtils_ShowFloatingGamepadTextInput(void* self, int32_t mode, int32_t x, int32_t y, int32_t width, int32_t height)
{
    (void)self; (void)mode; (void)x; (void)y; (void)width; (void)height;
    return false;
}
EXPORT bool SteamAPI_ISteamUtils_GetEnteredGamepadTextInput(void* self, char* text, uint32_t size)
{
    (void)self;
    if (text && size) text[0] = 0;
    return false;
}

EXPORT const char* SteamAPI_ISteamFriends_GetPersonaName(void* self) { (void)self; return "Player"; }
EXPORT void SteamAPI_ISteamFriends_ActivateGameOverlayToWebPage(void* self, const char* url, int32_t mode) { (void)self; (void)url; (void)mode; }

EXPORT uint64_t SteamAPI_ISteamUser_GetSteamID(void* self) { (void)self; return 0; }
EXPORT bool SteamAPI_ISteamUser_BLoggedOn(void* self) { (void)self; return false; }

EXPORT bool SteamAPI_ISteamApps_BIsSubscribed(void* self) { (void)self; return true; }
EXPORT bool SteamAPI_ISteamApps_BIsSubscribedApp(void* self, uint32_t app) { (void)self; return (app != 0 && app == game_app_id()) || owns_dlc(app); }
// DLC is taken to ship inside the game's depot: owning it is having it installed.
EXPORT bool SteamAPI_ISteamApps_BIsDlcInstalled(void* self, uint32_t app) { (void)self; return owns_dlc(app); }
EXPORT const char* SteamAPI_ISteamApps_GetCurrentGameLanguage(void* self) { (void)self; return "english"; }

EXPORT bool SteamAPI_ISteamUserStats_RequestCurrentStats(void* self) { (void)self; return true; }
EXPORT bool SteamAPI_ISteamUserStats_GetAchievement(void* self, const char* name, bool* achieved)
{
    (void)self; (void)name;
    if (achieved) *achieved = false;
    return true;
}
EXPORT bool SteamAPI_ISteamUserStats_SetAchievement(void* self, const char* name) { (void)self; (void)name; return true; }
EXPORT bool SteamAPI_ISteamUserStats_ClearAchievement(void* self, const char* name) { (void)self; (void)name; return true; }
EXPORT bool SteamAPI_ISteamUserStats_StoreStats(void* self) { (void)self; return true; }

EXPORT bool SteamAPI_ISteamInput_Init(void* self, bool explicitRunFrame) { (void)self; (void)explicitRunFrame; return true; }
EXPORT bool SteamAPI_ISteamInput_Shutdown(void* self) { (void)self; return true; }
EXPORT void SteamAPI_ISteamInput_RunFrame(void* self, bool reserved) { (void)self; (void)reserved; }
EXPORT int32_t SteamAPI_ISteamInput_GetConnectedControllers(void* self, uint64_t* handles) { (void)self; (void)handles; return 0; }
EXPORT uint64_t SteamAPI_ISteamInput_GetControllerForGamepadIndex(void* self, int32_t index) { (void)self; (void)index; return 0; }
EXPORT int32_t SteamAPI_ISteamInput_GetInputTypeForHandle(void* self, uint64_t handle) { (void)self; (void)handle; return 0; }

EXPORT bool SteamAPI_ISteamRemoteStorage_IsCloudEnabledForAccount(void* self) { (void)self; return false; }
EXPORT bool SteamAPI_ISteamRemoteStorage_IsCloudEnabledForApp(void* self) { (void)self; return false; }