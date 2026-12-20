// hle_steam.cpp -- Steamworks for a recompiled Linux program: the C++
// interface objects it calls, answered from core/steam (steam_core).
//
// A Steamworks program reaches Steam through objects. SteamUserStats() and the
// rest are inline accessors that ask the library for an interface by its
// version string (SteamInternal_ContextInit -> SteamInternal_FindOrCreateUserInterface,
// SteamInternal_CreateInterface, ISteamClient::GetISteam*), and every call goes
// through that object's vtable. So each object handed out here is a vtable laid
// out as that version of the interface has its methods (core/steam/
// steam_interfaces.inc, generated from the versioned headers). A slot whose
// method steam_core answers is bound to it by name; every other slot answers 0
// (false, null, no call) and says once which method it was. An unknown version
// gets an object of unbound slots, and says so.
//
// Callbacks: the program registers CCallbackBase objects
// (SteamAPI_RegisterCallback), and SteamAPI_RunCallbacks calls each one's
// Run(param) -- vtable slot 0 -- with the queued callback, laid out for Linux
// (4-byte packing; the launcher's game.txt says so).
//
// Without game.txt (a game that is not on Steam, or not prepared by the
// launcher) SteamAPI_Init fails, as it does where Steam is not running, and a
// program built against Steamworks copes with that.
//
// Not yet: the exported accessors of SDKs before 1.42 (SteamUserStats(), ...),
// whose interface versions are compiled into the game's own libsteam_api.so;
// a program that imports one stops loudly when it calls it.

#include "rt.h"
// core/steam, beside core/x86-recomp in the repository and in the staged build.
#include "../../steam/steam_core.h"

#include <array>
#include <mutex>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <utility>
#include <vector>

struct SteamInterfaceVersion {
    const char* version;
    const char* family;
    const char* const* methods;
    size_t count;
};
#include "../../steam/steam_interfaces.inc"

namespace {

// ── arguments ──────────────────────────────────────────────────────────────
// A method's parameters after `this`, by position, as the System V AMD64 ABI
// passes them: integers and pointers in rsi, rdx, rcx, r8, r9 (rdi is
// `this`), then the stack; floats and doubles in xmm0-7. Each class is counted
// on its own, so a parameter's register depends on the kinds before it:
// `kinds` has one letter per parameter -- i (integer, pointer), f (float),
// d (double).

struct Args {
    Ctx* c;
    const char* kinds;

    uint64_t i(int n) const {
        int k = 0;
        for (int j = 0; j < n; j++)
            if (kinds[j] == 'i') k++;
        switch (k) {
        case 0: return c->rsi;
        case 1: return c->rdx;
        case 2: return c->rcx;
        case 3: return c->r8;
        case 4: return c->r9;
        default: return STK(k - 5);
        }
    }
    const Xmm& x(int n) const {
        int k = 0;
        for (int j = 0; j < n; j++)
            if (kinds[j] != 'i') k++;
        return c->xmm[k];
    }
    float f(int n) const { return x(n).f32[0]; }
    double d(int n) const { return x(n).f64[0]; }
    const char* s(int n) const { return CSTR(i(n)); }
    template <typename T> T* p(int n) const { return (T*)PTR(i(n)); }
};

typedef uint64_t (*MethodFn)(const Args&);

struct Method {
    const char* family;
    int since;           // the first version of the interface with these parameters
    const char* name;
    const char* kinds;
    MethodFn fn;
};

uint64_t ok(bool v) { return v ? 1 : 0; }
uint64_t str(const char* s) { return (uint64_t)(uintptr_t)s; }

uint64_t object_for(const char* version);

const Method kMethods[] = {
    // ISteamUserStats: from 004, as today; 001-003 took the game's id first.
    {"ISteamUserStats", 4, "RequestCurrentStats", "", [](const Args&) { return ok(sc_request_current_stats()); }},
    {"ISteamUserStats", 4, "GetStatInt32", "ii", [](const Args& a) { return ok(sc_get_stat_int(a.s(0), a.p<int32_t>(1))); }},
    {"ISteamUserStats", 4, "GetStatFloat", "ii", [](const Args& a) { return ok(sc_get_stat_float(a.s(0), a.p<float>(1))); }},
    {"ISteamUserStats", 4, "SetStatInt32", "ii", [](const Args& a) { return ok(sc_set_stat_int(a.s(0), (int32_t)a.i(1))); }},
    {"ISteamUserStats", 4, "SetStatFloat", "if", [](const Args& a) { return ok(sc_set_stat_float(a.s(0), a.f(1))); }},
    {"ISteamUserStats", 4, "UpdateAvgRateStat", "ifd", [](const Args& a) { return ok(sc_update_avg_rate(a.s(0), a.f(1), a.d(2))); }},
    {"ISteamUserStats", 4, "GetAchievement", "ii", [](const Args& a) { return ok(sc_get_achievement(a.s(0), a.p<bool>(1), nullptr)); }},
    {"ISteamUserStats", 4, "SetAchievement", "i", [](const Args& a) { return ok(sc_set_achievement(a.s(0))); }},
    {"ISteamUserStats", 4, "ClearAchievement", "i", [](const Args& a) { return ok(sc_clear_achievement(a.s(0))); }},
    {"ISteamUserStats", 4, "GetAchievementAndUnlockTime", "iii",
     [](const Args& a) { return ok(sc_get_achievement(a.s(0), a.p<bool>(1), a.p<uint32_t>(2))); }},
    {"ISteamUserStats", 4, "StoreStats", "", [](const Args&) { return ok(sc_store_stats()); }},
    {"ISteamUserStats", 4, "GetAchievementDisplayAttribute", "ii", [](const Args& a) { return str(sc_achievement_attribute(a.s(0), a.s(1))); }},
    {"ISteamUserStats", 4, "IndicateAchievementProgress", "iii",
     [](const Args& a) { return ok(sc_indicate_progress(a.s(0), (uint32_t)a.i(1), (uint32_t)a.i(2))); }},
    {"ISteamUserStats", 4, "GetNumAchievements", "", [](const Args&) { return (uint64_t)sc_num_achievements(); }},
    {"ISteamUserStats", 4, "GetAchievementName", "i", [](const Args& a) { return str(sc_achievement_name((uint32_t)a.i(0))); }},
    {"ISteamUserStats", 4, "GetAchievementProgressLimitsInt32", "iii", [](const Args& a) {
        float lo, hi;
        if (!sc_progress_limits(a.s(0), &lo, &hi)) return ok(false);
        if (int32_t* p = a.p<int32_t>(1)) *p = (int32_t)lo;
        if (int32_t* p = a.p<int32_t>(2)) *p = (int32_t)hi;
        return ok(true);
    }},
    {"ISteamUserStats", 4, "GetAchievementProgressLimitsFloat", "iii",
     [](const Args& a) { return ok(sc_progress_limits(a.s(0), a.p<float>(1), a.p<float>(2))); }},
    // No global percentages to walk: -1 is "no more".
    {"ISteamUserStats", 4, "GetMostAchievedAchievementInfo", "iiii", [](const Args&) { return (uint64_t)(uint32_t)-1; }},
    {"ISteamUserStats", 4, "GetNextMostAchievedAchievementInfo", "iiiii", [](const Args&) { return (uint64_t)(uint32_t)-1; }},

    {"ISteamUser", 9, "GetHSteamUser", "", [](const Args&) { return (uint64_t)1; }},
    {"ISteamUser", 9, "BLoggedOn", "", [](const Args&) { return ok(sc_logged_on()); }},

    {"ISteamUtils", 2, "GetAppID", "", [](const Args&) { return (uint64_t)sc_app_id(); }},
    {"ISteamUtils", 2, "GetConnectedUniverse", "", [](const Args&) { return (uint64_t)1; }},
    {"ISteamUtils", 2, "GetServerRealTime", "", [](const Args&) { return (uint64_t)(uint32_t)time(nullptr); }},
    {"ISteamUtils", 2, "GetIPCountry", "", [](const Args&) { return str("US"); }},
    {"ISteamUtils", 2, "GetCurrentBatteryPower", "", [](const Args&) { return (uint64_t)255; }},
    {"ISteamUtils", 2, "GetSteamUILanguage", "", [](const Args&) { return str("english"); }},
    // No call is ever made, so none completes: it failed.
    {"ISteamUtils", 2, "IsAPICallCompleted", "ii", [](const Args& a) {
        if (bool* failed = a.p<bool>(1)) *failed = true;
        return ok(false);
    }},
    {"ISteamUtils", 2, "GetAPICallResult", "iiiii", [](const Args& a) {
        if (bool* failed = a.p<bool>(4)) *failed = true;
        return ok(false);
    }},

    {"ISteamClient", 6, "CreateSteamPipe", "", [](const Args&) { return (uint64_t)1; }},
    {"ISteamClient", 6, "BReleaseSteamPipe", "i", [](const Args&) { return ok(true); }},
    {"ISteamClient", 6, "ConnectToGlobalUser", "i", [](const Args&) { return (uint64_t)1; }},
    // GetISteamUtils(pipe, version); every other GetISteam*(user, pipe, version).
    {"ISteamClient", 6, "GetISteamUtils", "ii", [](const Args& a) { return object_for(a.s(1)); }},
    {"ISteamClient", 6, "GetISteam*", "iii", [](const Args& a) { return object_for(a.s(2)); }},

    {"ISteamApps", 3, "BIsSubscribed", "", [](const Args&) { return ok(true); }},
    {"ISteamApps", 3, "BIsSubscribedApp", "i", [](const Args& a) { return ok((uint32_t)a.i(0) == sc_app_id()); }},
    {"ISteamApps", 3, "BIsAppInstalled", "i", [](const Args& a) { return ok((uint32_t)a.i(0) == sc_app_id()); }},
    {"ISteamApps", 3, "GetCurrentGameLanguage", "", [](const Args&) { return str("english"); }},
    {"ISteamApps", 3, "GetAvailableGameLanguages", "", [](const Args&) { return str("english"); }},
};

const Method* bind(const SteamInterfaceVersion* iface, const char* method) {
    int version = 0;
    for (const char* p = iface->version; *p; p++)
        if (*p >= '0' && *p <= '9') version = version * 10 + (*p - '0');
        else version = 0;
    for (const Method& m : kMethods) {
        if (strcmp(m.family, iface->family) || version < m.since) continue;
        size_t n = strlen(m.name);
        bool wildcard = n && m.name[n - 1] == '*';
        if (wildcard ? !strncmp(m.name, method, n - 1) : !strcmp(m.name, method)) return &m;
    }
    return nullptr;
}

// ── the objects ────────────────────────────────────────────────────────────
// In host memory the program reads directly: the object is two words, its
// vtable pointer and the host Object behind it.

const size_t kMaxSlots = 128;

struct Object {
    char* version;
    const SteamInterfaceVersion* iface;   // null: a version this does not know
    size_t slots;
    const Method* bound[kMaxSlots];
    bool reported[kMaxSlots];
    uint64_t* vtable;
    uint64_t* self;
};

std::mutex g_objects_lock;
std::vector<Object*> g_objects;

template <size_t Slot>
void slot(Ctx* c) {
    Object* o = (Object*)PTR(LD64(A0 + 8));
    const Method* m = Slot < o->slots ? o->bound[Slot] : nullptr;
    if (m) {
        RET(m->fn(Args{c, m->kinds}));
    } else {
        if (!o->reported[Slot]) {
            o->reported[Slot] = true;
            rt_log("Steam: %s::%s (slot %zu) is not provided; answering 0", o->version,
                   o->iface && Slot < o->iface->count ? o->iface->methods[Slot] : "?", Slot);
        }
        RET(0);
        c->xmm[0].u64[0] = 0;
    }
    c->rsp += 8;
}

template <size_t... I>
constexpr std::array<RecompFn, sizeof...(I)> make_slots(std::index_sequence<I...>) {
    return {{&slot<I>...}};
}
const std::array<RecompFn, kMaxSlots> kSlots = make_slots(std::make_index_sequence<kMaxSlots>{});

uint64_t object_for(const char* version) {
    if (!version || !sc_available()) return 0;
    std::lock_guard<std::mutex> lock(g_objects_lock);
    for (Object* o : g_objects)
        if (!strcmp(o->version, version)) return (uint64_t)(uintptr_t)o->self;

    Object* o = (Object*)calloc(1, sizeof(Object));
    o->version = strdup(version);
    for (const SteamInterfaceVersion& v : k_steam_interfaces)
        if (!strcmp(v.version, version)) o->iface = &v;
    o->slots = o->iface ? (o->iface->count < kMaxSlots ? o->iface->count : kMaxSlots) : 64;
    o->vtable = (uint64_t*)calloc(o->slots, sizeof(uint64_t));
    int bound = 0;
    for (size_t i = 0; i < o->slots; i++) {
        if (o->iface && (o->bound[i] = bind(o->iface, o->iface->methods[i]))) bound++;
        char* name = (char*)malloc(160);
        snprintf(name, 160, "%s::%s", version, o->iface ? o->iface->methods[i] : "?");
        o->vtable[i] = rt_thunk(kSlots[i], name);
    }
    o->self = (uint64_t*)calloc(2, sizeof(uint64_t));
    o->self[0] = (uint64_t)(uintptr_t)o->vtable;
    o->self[1] = (uint64_t)(uintptr_t)o;
    g_objects.push_back(o);
    if (o->iface) rt_log("Steam: %s (%s), %d of %zu methods answered", version, o->iface->family, bound, o->slots);
    else rt_log("Steam: %s is a version this does not know; every method answers 0", version);
    return (uint64_t)(uintptr_t)o->self;
}

// ── callbacks ──────────────────────────────────────────────────────────────
// CCallbackBase: a vtable, then uint8 m_nCallbackFlags (bit 0: registered),
// then int m_iCallback. Run(void* param) is vtable slot 0.

std::mutex g_callbacks_lock;
std::vector<std::pair<uint64_t, int32_t>> g_callbacks;

// SteamInternal_ContextInit's block: { void (*init)(void* ctx); uintptr counter; ctx... }.
// The init function fills ctx when the counter is not the library's current one.
const uint64_t kContextCounter = 1;

}  // namespace

HLE(SteamAPI_Init) {
    bool ok = sc_available();
    if (ok) rt_log("Steam: SteamAPI_Init succeeds (app %u)", sc_app_id());
    else rt_log("Steam: SteamAPI_Init fails: the launcher did not prepare this game");
    RET(ok);
}
HLE(SteamAPI_IsSteamRunning) { RET(sc_available()); }
HLE(SteamAPI_RestartAppIfNecessary) { RET(0); }
HLE(SteamAPI_Shutdown) {}
HLE(SteamAPI_ReleaseCurrentThreadMemory) {}
HLE(SteamAPI_GetHSteamUser) { RET(sc_available() ? 1 : 0); }
HLE(SteamAPI_GetHSteamPipe) { RET(sc_available() ? 1 : 0); }

HLE(SteamInternal_ContextInit) {
    uint64_t ctx = A0;
    if (sc_available() && LD64(ctx + 8) != kContextCounter) {
        ST64(ctx + 8, kContextCounter);
        rt_guest_call1(c, LD64(ctx), ctx + 16);
    }
    RET(ctx + 16);
}
HLE(SteamInternal_CreateInterface) { RET(object_for(CSTR(A0))); }
HLE(SteamInternal_FindOrCreateUserInterface) { RET(object_for(CSTR(A1))); }
HLE(SteamInternal_FindOrCreateGameServerInterface) { RET(0); }

HLE(SteamAPI_RegisterCallback) {
    uint64_t object = A0;
    if (!object) return;
    std::lock_guard<std::mutex> lock(g_callbacks_lock);
    g_callbacks.emplace_back(object, (int32_t)A1);
    ST8(object + 8, LD8(object + 8) | 1);
}
HLE(SteamAPI_UnregisterCallback) {
    uint64_t object = A0;
    std::lock_guard<std::mutex> lock(g_callbacks_lock);
    for (size_t i = 0; i < g_callbacks.size();) {
        if (g_callbacks[i].first == object) g_callbacks.erase(g_callbacks.begin() + i);
        else i++;
    }
    if (object) ST8(object + 8, LD8(object + 8) & ~1);
}
HLE(SteamAPI_RegisterCallResult) {}
HLE(SteamAPI_UnregisterCallResult) {}

HLE(SteamAPI_RunCallbacks) {
    int32_t id;
    const void* data;
    while (sc_peek_callback(&id, &data, nullptr)) {
        std::vector<uint64_t> targets;
        {
            std::lock_guard<std::mutex> lock(g_callbacks_lock);
            for (auto& r : g_callbacks)
                if (r.second == id) targets.push_back(r.first);
        }
        for (uint64_t object : targets) rt_guest_call2(c, LD64(LD64(object)), object, (uint64_t)(uintptr_t)data);
        sc_pop_callback();
    }
}

/* dlopen/dlsym: nothing is loadable by name except what the runtime knows. */
uint64_t hle_dlsym_lookup(const char* name) __attribute__((weak));
uint64_t hle_dlsym_lookup(const char*) { return 0; }

HLE(dlopen) {
    // Only libraries the runtime stands in for can be opened; any other is
    // absent, as it would be on a system without it.
    static const char* const provided[] = {"libGL.so.1", "libGL.so", "libX11.so.6", "libasound.so.2",
                                           "libpthread.so.0", "libdl.so.2", "libm.so.6", "libc.so.6"};
    if (!A0) { RET(0x7d0000000008ull); return; }
    for (const char* p : provided)
        if (!strcmp(CSTR(A0), p)) { RET(0x7d0000000000ull); return; }
    RET(0);
}
HLE(dlsym) {
    uint64_t v = hle_dlsym_lookup(CSTR(A1));
    if (!v) rt_log("dlsym(%s): not provided", CSTR(A1));
    RET(v);
}
