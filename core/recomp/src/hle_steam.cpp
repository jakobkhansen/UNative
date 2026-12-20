// hle_steam.cpp -- the Steamworks API with no Steam: initialisation fails.
//
// A program built against Steamworks has to cope with Steam not running
// (that is what SteamAPI_Init returning false means), so the honest answer
// on a device with no Steam client is exactly that.

#include "rt.h"

HLE(SteamAPI_Init) { RET(0); }
HLE(SteamAPI_Shutdown) {}
HLE(SteamAPI_RunCallbacks) {}
HLE(SteamAPI_RegisterCallback) {}
HLE(SteamAPI_UnregisterCallback) {}
HLE(SteamAPI_GetHSteamUser) { RET(0); }
HLE(SteamInternal_CreateInterface) { RET(0); }
HLE(SteamInternal_FindOrCreateUserInterface) { RET(0); }
HLE(SteamInternal_ContextInit) {
    // The accessor's context block: { void (*init)(void* ctx); uintptr counter; ctx... }.
    // With no Steam every interface pointer in it stays null.
    RET(A0 + 16);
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
