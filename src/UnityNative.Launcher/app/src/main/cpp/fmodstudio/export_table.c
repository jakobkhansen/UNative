// libfmodstudio.so's export table, compiled ON THE DEVICE, never here.
//
// This file and exports.S are staged into the APK as assets/ondevice/fmod/.
// The launcher's fmod-bridge step generates fmod_exports.inc beside them with
// `bundle-surgery native-exports <asm-dir> fmodstudio fmod_exports.inc` -- the
// game's own P/Invokes of "fmodstudio", as X(name, index) lines -- and links
// the three into libfmodstudio.so against libfmodbridge.so. Each export is a
// branch through a slot that the constructor below fills from the Mach-O that
// libfmodbridge.so loaded. No export list is committed or shipped.
#include <android/log.h>
#include <stddef.h>
#include <stdlib.h>

extern void *unitynative_fmod_resolve(const char *name);

#define X(name, index) #name,
static const char *const names[] = {
#include "fmod_exports.inc"
};
#undef X

__attribute__((visibility("hidden"))) void *unitynative_fmod_slots[sizeof names / sizeof names[0]];

__attribute__((constructor)) static void bind_exports(void)
{
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        unitynative_fmod_slots[i] = unitynative_fmod_resolve(names[i]);
        if (!unitynative_fmod_slots[i]) {
            __android_log_print(ANDROID_LOG_FATAL, "UnityNativeFmod", "Cannot bind required audio entry point %s", names[i]);
            abort();
        }
    }
}
