// win_steam.cpp -- Steamworks for a recompiled Windows program: the
// interface objects its steam_api.dll hands out, answered from core/steam.
//
// An SDK of before 1.42 exports an accessor per interface (SteamUser(), ...)
// that returns the version compiled into the game's own steam_api.dll; the
// versions are read from that file. Each object is a vtable laid out as that
// version has its methods under MSVC (core/steam/steam_signatures.inc).
// MSVC's thiscall passes `this` in ecx and has the method pop its arguments,
// so every slot knows its method's argument sizes and what it returns -- 32
// bits in eax, 64 in edx:eax, a float in st(0), a class through a hidden
// pointer -- whether or not anything answers it: a method core/steam answers
// is bound by name, any other answers 0 and says once which it was.
//
// Callbacks: the program registers CCallbackBase objects, and
// SteamAPI_RunCallbacks calls Run(param) on each -- vtable slot 1, as MSVC
// puts Run's overloads in reverse -- with the callback laid out with 8-byte
// packing (the launcher's game.txt says so for a Windows build). No call is
// ever made asynchronously, so no call result is ever due.
//
// Without the launcher's game.txt SteamAPI_Init fails, as where Steam is not
// running.

#include "win.h"
// core/steam, beside core/x86-recomp in the repository and in the staged build.
#include "../../steam/steam_core.h"

#include <algorithm>
#include <array>
#include <string>
#include <sys/stat.h>
#include <time.h>
#include <unordered_map>
#include <utility>
#include <vector>

struct SteamInterfaceSignatures {
    const char* version;
    const char* family;
    const char* const* methods;
    size_t count;
};
#include "../../steam/steam_signatures.inc"

namespace {

/* A method's arguments on the program's stack, by its parameter letters. */
struct Args {
    uint32_t at;   // the first argument
    const char* kinds;

    uint32_t off(int n) const {
        uint32_t o = at;
        for (int j = 0; j < n && kinds[j]; j++) o += kinds[j] == 'q' || kinds[j] == 'd' ? 8 : 4;
        return o;
    }
    uint32_t i(int n) const { return LD32(off(n)); }
    uint64_t q(int n) const { return LD64(off(n)); }
    float f(int n) const { return LDF(off(n)); }
    double d(int n) const { return LDD(off(n)); }
    const char* s(int n) const { uint32_t p = i(n); return p ? (const char*)G2H(p) : nullptr; }
    template <typename T> T* p(int n) const { uint32_t v = i(n); return v ? (T*)G2H(v) : nullptr; }
};

typedef uint64_t (*MethodFn)(const Args&);
struct Method {
    const char* family;
    const char* name;
    MethodFn fn;
};

uint64_t ok(bool v) { return v ? 1 : 0; }

/* Whether the account owns an app, logged the first times it is asked. */
uint64_t owns(uint32_t app) {
    static std::atomic<int> asked{0};
    bool yes = sc_owns_app(app);
    if (asked.fetch_add(1) < 32) rt_log("Steam: does the account own app %u? %s", app, yes ? "yes" : "no");
    return ok(yes);
}

/* A string the program keeps: one guest copy per text. */
std::mutex g_strings_lock;
std::unordered_map<std::string, uint32_t> g_strings;
uint64_t gstr(const char* s) {
    if (!s) return 0;
    std::lock_guard<std::mutex> l(g_strings_lock);
    auto it = g_strings.find(s);
    if (it != g_strings.end()) return it->second;
    uint32_t g = win_strdup8(s);
    g_strings.emplace(s, g);
    return g;
}

const time_t g_started = time(nullptr);

const Method kMethods[] = {
    {"ISteamUser", "GetHSteamUser", [](const Args&) -> uint64_t { return 1; }},
    {"ISteamUser", "BLoggedOn", [](const Args&) { return ok(sc_logged_on()); }},
    {"ISteamUser", "GetSteamID", [](const Args&) -> uint64_t { return sc_steam_id(); }},
    // Steam's folder for this user's own files of the game, where a PC with
    // Steam has it: userdata\<account id>\<app>\local, on the program's C:.
    {"ISteamUser", "GetUserDataFolder", [](const Args& a) -> uint64_t {
        char path[128];
        snprintf(path, sizeof path, "C:\\Program Files (x86)\\Steam\\userdata\\%u\\%u\\local", (uint32_t)sc_steam_id(), sc_app_id());
        std::string host = win_host_path(win_utf16(path));
        for (size_t i = 1; i <= host.size(); i++)
            if (i == host.size() || host[i] == '/') mkdir(host.substr(0, i).c_str(), 0700);
        return ok(win_write8(a.i(0), a.i(1), path) != 0);
    }},

    {"ISteamFriends", "GetPersonaName", [](const Args&) { return gstr(sc_persona_name()); }},
    {"ISteamFriends", "GetPersonaState", [](const Args&) -> uint64_t { return 1; }},   // online
    {"ISteamFriends", "GetFriendPersonaName", [](const Args&) { return gstr(""); }},
    {"ISteamFriends", "SetRichPresence", [](const Args&) { return ok(true); }},

    {"ISteamUtils", "GetAppID", [](const Args&) -> uint64_t { return sc_app_id(); }},
    {"ISteamUtils", "GetConnectedUniverse", [](const Args&) -> uint64_t { return 1; }},
    {"ISteamUtils", "GetServerRealTime", [](const Args&) -> uint64_t { return (uint32_t)time(nullptr); }},
    {"ISteamUtils", "GetSecondsSinceAppActive", [](const Args&) -> uint64_t { return (uint32_t)(time(nullptr) - g_started); }},
    {"ISteamUtils", "GetSecondsSinceComputerActive", [](const Args&) -> uint64_t { return (uint32_t)(time(nullptr) - g_started); }},
    {"ISteamUtils", "GetIPCountry", [](const Args&) { return gstr("US"); }},
    {"ISteamUtils", "GetCurrentBatteryPower", [](const Args&) -> uint64_t { return 255; }},
    {"ISteamUtils", "GetSteamUILanguage", [](const Args&) { return gstr("english"); }},
    // No call is ever made, so none completes: its handle is not one.
    {"ISteamUtils", "IsAPICallCompleted", [](const Args& a) {
        if (bool* failed = a.p<bool>(1)) *failed = true;
        return ok(false);
    }},
    {"ISteamUtils", "GetAPICallFailureReason", [](const Args&) -> uint64_t { return 2; }},   // k_ESteamAPICallFailureInvalidHandle
    {"ISteamUtils", "GetAPICallResult", [](const Args& a) {
        if (bool* failed = a.p<bool>(4)) *failed = true;
        return ok(false);
    }},

    // The game is the account's (the launcher only builds what it owns); a
    // DLC is only when the launcher listed it from the account's licences.
    {"ISteamApps", "BIsSubscribed", [](const Args&) { return ok(true); }},
    {"ISteamApps", "BIsSubscribedApp", [](const Args& a) { return owns(a.i(0)); }},
    {"ISteamApps", "BIsDlcInstalled", [](const Args& a) { return owns(a.i(0)); }},
    {"ISteamApps", "BIsAppInstalled", [](const Args& a) { return owns(a.i(0)); }},
    {"ISteamApps", "GetDLCCount", [](const Args&) -> uint64_t { return sc_dlc_count(); }},
    {"ISteamApps", "BGetDLCDataByIndex", [](const Args& a) {
        uint32_t index = a.i(0);
        if (index >= sc_dlc_count()) return ok(false);
        if (uint32_t* app = a.p<uint32_t>(1)) *app = sc_dlc_at(index);
        if (bool* available = a.p<bool>(2)) *available = true;
        if (char* name = a.p<char>(3)) if ((int32_t)a.i(4) > 0) *name = 0;
        return ok(true);
    }},
    {"ISteamApps", "GetCurrentGameLanguage", [](const Args&) { return gstr("english"); }},
    {"ISteamApps", "GetAvailableGameLanguages", [](const Args&) { return gstr("english"); }},
    {"ISteamApps", "GetAppInstallDir", [](const Args& a) -> uint64_t {
        if (!sc_owns_app(a.i(0))) return 0;
        return win_write8(a.i(1), a.i(2), "C:\\Game");
    }},

    {"ISteamUserStats", "RequestCurrentStats", [](const Args&) { return ok(sc_request_current_stats()); }},
    {"ISteamUserStats", "GetStatInt32", [](const Args& a) { return ok(sc_get_stat_int(a.s(0), a.p<int32_t>(1))); }},
    {"ISteamUserStats", "GetStatFloat", [](const Args& a) { return ok(sc_get_stat_float(a.s(0), a.p<float>(1))); }},
    {"ISteamUserStats", "SetStatInt32", [](const Args& a) { return ok(sc_set_stat_int(a.s(0), (int32_t)a.i(1))); }},
    {"ISteamUserStats", "SetStatFloat", [](const Args& a) { return ok(sc_set_stat_float(a.s(0), a.f(1))); }},
    {"ISteamUserStats", "UpdateAvgRateStat", [](const Args& a) { return ok(sc_update_avg_rate(a.s(0), a.f(1), a.d(2))); }},
    {"ISteamUserStats", "GetAchievement", [](const Args& a) { return ok(sc_get_achievement(a.s(0), a.p<bool>(1), nullptr)); }},
    {"ISteamUserStats", "SetAchievement", [](const Args& a) { return ok(sc_set_achievement(a.s(0))); }},
    {"ISteamUserStats", "ClearAchievement", [](const Args& a) { return ok(sc_clear_achievement(a.s(0))); }},
    {"ISteamUserStats", "GetAchievementAndUnlockTime",
     [](const Args& a) { return ok(sc_get_achievement(a.s(0), a.p<bool>(1), a.p<uint32_t>(2))); }},
    {"ISteamUserStats", "StoreStats", [](const Args&) { return ok(sc_store_stats()); }},
    {"ISteamUserStats", "GetAchievementDisplayAttribute",
     [](const Args& a) { return gstr(sc_achievement_attribute(a.s(0), a.s(1))); }},
    {"ISteamUserStats", "IndicateAchievementProgress",
     [](const Args& a) { return ok(sc_indicate_progress(a.s(0), a.i(1), a.i(2))); }},
    {"ISteamUserStats", "GetNumAchievements", [](const Args&) -> uint64_t { return sc_num_achievements(); }},
    {"ISteamUserStats", "GetAchievementName", [](const Args& a) { return gstr(sc_achievement_name(a.i(0))); }},

    {"ISteamRemoteStorage", "FileWrite", [](const Args& a) { return ok(sc_file_write(a.s(0), a.p<void>(1), (int32_t)a.i(2))); }},
    {"ISteamRemoteStorage", "FileRead", [](const Args& a) -> uint64_t {
        return (uint32_t)sc_file_read(a.s(0), a.p<void>(1), (int32_t)a.i(2));
    }},
    {"ISteamRemoteStorage", "FileForget", [](const Args&) { return ok(true); }},
    {"ISteamRemoteStorage", "FileDelete", [](const Args& a) { return ok(sc_file_delete(a.s(0))); }},
    {"ISteamRemoteStorage", "FileExists", [](const Args& a) { return ok(sc_file_exists(a.s(0))); }},
    {"ISteamRemoteStorage", "FilePersisted", [](const Args& a) { return ok(sc_file_exists(a.s(0))); }},
    {"ISteamRemoteStorage", "GetFileSize", [](const Args& a) -> uint64_t { return (uint32_t)sc_file_size(a.s(0)); }},
    {"ISteamRemoteStorage", "GetFileTimestamp", [](const Args& a) -> uint64_t { return (uint64_t)sc_file_timestamp(a.s(0)); }},
    {"ISteamRemoteStorage", "SetSyncPlatforms", [](const Args&) { return ok(true); }},
    {"ISteamRemoteStorage", "GetSyncPlatforms", [](const Args&) -> uint64_t { return 0xFFFFFFFFu; }},   // all
    {"ISteamRemoteStorage", "GetFileCount", [](const Args&) -> uint64_t { return (uint32_t)sc_file_count(); }},
    {"ISteamRemoteStorage", "GetFileNameAndSize", [](const Args& a) {
        int32_t size = 0;
        uint64_t name = gstr(sc_file_name((int32_t)a.i(0), &size));
        if (int32_t* p = a.p<int32_t>(1)) *p = size;
        return name;
    }},
    {"ISteamRemoteStorage", "GetQuota", [](const Args& a) {
        if (int32_t* total = a.p<int32_t>(0)) *total = 100 << 20;
        if (int32_t* available = a.p<int32_t>(1)) *available = 100 << 20;
        return ok(true);
    }},
    {"ISteamRemoteStorage", "IsCloudEnabledForAccount", [](const Args&) { return ok(true); }},
    {"ISteamRemoteStorage", "IsCloudEnabledForApp", [](const Args&) { return ok(true); }},
};

const Method* method_named(const char* family, const std::string& name) {
    for (const Method& m : kMethods)
        if (!strcmp(m.family, family) && name == m.name) return &m;
    return nullptr;
}

/* ── the objects ──────────────────────────────────────────────────────────
 * In the program's memory: [0] the vtable, [4] the host object's index. */

const size_t kMaxSlots = 160, kMaxObjects = 64;

struct Slot {
    std::string name;
    char ret;
    std::string params;
    uint32_t bytes;
    const Method* bound;
    bool reported;
};
struct Object {
    std::string version;
    std::vector<Slot> slots;
};
std::mutex g_objects_lock;
Object* g_objects[kMaxObjects];
std::atomic<uint32_t> g_object_count{0};
std::unordered_map<std::string, uint32_t> g_object_of;   // version -> the program's object

template <size_t S>
void slot(Ctx* c) {
    uint32_t self = (uint32_t)c->rcx;
    Object* o = g_objects[LD32(self + 4)];
    if (S >= o->slots.size()) rt_fatal(c, "Steam: %s has no method %zu", o->version.c_str(), S);
    Slot& s = o->slots[S];
    uint32_t sp = (uint32_t)c->rsp, hidden = s.ret == 's' ? 4 : 0;
    Args a{sp + 4 + hidden, s.params.c_str()};
    uint64_t r = 0;
    if (s.bound) {
        r = s.bound->fn(a);
    } else if (!s.reported) {
        s.reported = true;
        rt_log("Steam: %s::%s is not provided; answering 0", o->version.c_str(), s.name.c_str());
    }
    switch (s.ret) {
    case 'i': c->rax = (uint32_t)r; break;
    case 'q': c->rax = (uint32_t)r; c->rdx = (uint32_t)(r >> 32); break;
    case 'f': case 'd': x87_push(c, 0.0); break;
    case 's': ST64(LD32(sp + 4), r); c->rax = LD32(sp + 4); break;
    default: break;
    }
    c->rsp = sp + 4 + hidden + s.bytes;
}

template <size_t... I>
constexpr std::array<RecompFn, sizeof...(I)> make_slots(std::index_sequence<I...>) {
    return {{&slot<I>...}};
}
const std::array<RecompFn, kMaxSlots> kSlots = make_slots(std::make_index_sequence<kMaxSlots>{});

/* The interface versions compiled into the game's own steam_api.dll. */
std::string version_in_library(const char* prefix) {
    static std::string text = [] {
        std::u16string exe = win_exe_path16();
        std::string host = win_host_path(exe.substr(0, exe.find_last_of(u'\\') + 1) + u"steam_api.dll");
        std::string s;
        if (FILE* f = fopen(host.c_str(), "rb")) {
            char buf[65536];
            size_t n;
            while ((n = fread(buf, 1, sizeof buf, f)) > 0) s.append(buf, n);
            fclose(f);
        }
        return s;
    }();
    for (size_t at = text.find(prefix); at != std::string::npos; at = text.find(prefix, at + 1)) {
        size_t end = at + strlen(prefix);
        while (end < text.size() && text[end] >= '0' && text[end] <= '9') end++;
        if (end - at - strlen(prefix) == 3 && (end == text.size() || text[end] == 0)) return text.substr(at, end - at);
    }
    return "";
}

uint32_t object_for(const char* prefix) {
    if (!sc_available()) return 0;
    std::string version = version_in_library(prefix);
    std::lock_guard<std::mutex> l(g_objects_lock);
    auto known = g_object_of.find(version.empty() ? prefix : version);
    if (known != g_object_of.end()) return known->second;
    const SteamInterfaceSignatures* iface = nullptr;
    for (const SteamInterfaceSignatures& v : k_steam_signatures)
        if (version == v.version) iface = &v;
    uint32_t index = g_object_count.load();
    if (!iface || index >= kMaxObjects) {
        rt_log("Steam: no %s interface here (%s)", prefix, version.empty() ? "not in the game's steam_api.dll" : version.c_str());
        g_object_of[version.empty() ? prefix : version] = 0;
        return 0;
    }
    Object* o = new Object{version, {}};
    int bound = 0;
    for (size_t k = 0; k < iface->count && k < kMaxSlots; k++) {
        std::string sig = iface->methods[k];
        size_t c1 = sig.find(':'), c2 = sig.find(':', c1 + 1);
        Slot s{sig.substr(0, c1), sig[c1 + 1], sig.substr(c2 + 1), 0, nullptr, false};
        for (char ch : s.params) s.bytes += ch == 'q' || ch == 'd' ? 8 : 4;
        s.bound = method_named(iface->family, s.name);
        if (s.bound) bound++;
        o->slots.push_back(s);
    }
    uint32_t vt = win_alloc(4 * (uint32_t)o->slots.size());
    for (size_t k = 0; k < o->slots.size(); k++) {
        std::string* name = new std::string(version + "::" + o->slots[k].name);
        ST32(vt + 4 * (uint32_t)k, (uint32_t)rt_thunk(kSlots[k], name->c_str()));
    }
    g_objects[index] = o;
    g_object_count = index + 1;
    uint32_t g = win_alloc(8);
    ST32(g, vt);
    ST32(g + 4, index);
    g_object_of[version] = g;
    rt_log("Steam: %s (%s), %d of %zu methods answered", version.c_str(), iface->family, bound, o->slots.size());
    return g;
}

/* ── callbacks ────────────────────────────────────────────────────────────
 * CCallbackBase: [0] the vtable, [4] uint8 m_nCallbackFlags (bit 0:
 * registered), [8] int m_iCallback. */

std::mutex g_callbacks_lock;
std::vector<std::pair<uint32_t, int32_t>> g_callbacks;

} // namespace

CDECL_(steam_api, SteamAPI_Init, 0) {
    bool up = sc_available();
    if (up) rt_log("windows: SteamAPI_Init: Steam for app %u, offline (core/steam)", sc_app_id());
    else rt_log("windows: SteamAPI_Init: no Steam client here (the launcher did not prepare this game)");
    return up;
}
CDECL_(steam_api, SteamAPI_Shutdown, 0) { return 0; }
CDECL_(steam_api, SteamGameServer_Shutdown, 0) { return 0; }

CDECL_(steam_api, SteamUser, 0) { return object_for("SteamUser"); }
CDECL_(steam_api, SteamFriends, 0) { return object_for("SteamFriends"); }
CDECL_(steam_api, SteamUtils, 0) { return object_for("SteamUtils"); }
CDECL_(steam_api, SteamApps, 0) { return object_for("STEAMAPPS_INTERFACE_VERSION"); }
CDECL_(steam_api, SteamUserStats, 0) { return object_for("STEAMUSERSTATS_INTERFACE_VERSION"); }
CDECL_(steam_api, SteamRemoteStorage, 0) { return object_for("STEAMREMOTESTORAGE_INTERFACE_VERSION"); }
CDECL_(steam_api, SteamMatchmaking, 0) { return object_for("SteamMatchMaking"); }
CDECL_(steam_api, SteamMatchmakingServers, 0) { return object_for("SteamMatchMakingServers"); }
CDECL_(steam_api, SteamNetworking, 0) { return object_for("SteamNetworking"); }
CDECL_(steam_api, SteamScreenshots, 0) { return object_for("STEAMSCREENSHOTS_INTERFACE_VERSION"); }
CDECL_(steam_api, SteamHTTP, 0) { return object_for("STEAMHTTP_INTERFACE_VERSION"); }
// A game server only exists once SteamGameServer_Init makes one.
CDECL_(steam_api, SteamGameServer, 0) { return 0; }

CDECL_(steam_api, SteamAPI_RegisterCallback, 2) {
    uint32_t object = a[0];
    if (!object) return 0;
    std::lock_guard<std::mutex> l(g_callbacks_lock);
    g_callbacks.emplace_back(object, (int32_t)a[1]);
    ST8(object + 4, LD8(object + 4) | 1);
    ST32(object + 8, a[1]);
    return 0;
}
CDECL_(steam_api, SteamAPI_UnregisterCallback, 1) {
    uint32_t object = a[0];
    std::lock_guard<std::mutex> l(g_callbacks_lock);
    g_callbacks.erase(std::remove_if(g_callbacks.begin(), g_callbacks.end(), [&](const std::pair<uint32_t, int32_t>& r) {
                          return r.first == object;
                      }),
                      g_callbacks.end());
    if (object) ST8(object + 4, LD8(object + 4) & ~1);
    return 0;
}
CDECL_(steam_api, SteamAPI_RegisterCallResult, 3) { return 0; }
CDECL_(steam_api, SteamAPI_UnregisterCallResult, 3) { return 0; }

CDECL_(steam_api, SteamAPI_RunCallbacks, 0) {
    int32_t id;
    const void* data;
    uint32_t size;
    while (sc_peek_callback(&id, &data, &size)) {
        std::vector<uint32_t> targets;
        {
            std::lock_guard<std::mutex> l(g_callbacks_lock);
            for (auto& r : g_callbacks)
                if (r.second == id) targets.push_back(r.first);
        }
        if (!targets.empty()) {
            uint32_t param = win_alloc(std::max(size, 4u));
            memcpy(G2H(param), data, size);
            for (uint32_t object : targets) {
                c->rcx = object;
                win_call(c, LD32(LD32(object) + 4), 1, &param);
            }
            win_free(param);
        }
        sc_pop_callback();
    }
    return 0;
}
