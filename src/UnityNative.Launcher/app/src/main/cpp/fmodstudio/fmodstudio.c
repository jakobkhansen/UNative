#include <android/log.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "darwin.h"
#include "macho.h"
#include "output.h"

#define FMOD_OK 0
#define FMOD_ERR_FILE_NOTFOUND 18
#define FMOD_OUTPUTTYPE_NOSOUND 2
#define FMOD_OUTPUTTYPE_WAVWRITER_NRT 5

typedef int (*set_output_fn)(void *system, int type);
typedef int (*register_output_fn)(void *system, const void *description, unsigned int *handle);
typedef int (*set_output_by_plugin_fn)(void *system, unsigned int handle);

static macho_image *image;
static set_output_fn real_set_output;
static register_output_fn real_register_output;
static set_output_by_plugin_fn real_set_output_by_plugin;
static pthread_once_t load_once = PTHREAD_ONCE_INIT;

// The depot's arm64 fmodstudio Mach-O, which the launcher's fmod-bridge step
// copies into the game's own files: $UNITYNATIVE_GAME_FILES/fmod/fmodstudio.
// The game's shell sets UNITYNATIVE_GAME_FILES before the engine loads.
// UNITYNATIVE_FMOD_MACHO names another file instead, for testing a library
// by hand.
static int find_macho(char *path, size_t size) {
    const char *env = getenv("UNITYNATIVE_FMOD_MACHO");
    if (env && *env) {
        snprintf(path, size, "%s", env);
        return 0;
    }
    const char *files = getenv("UNITYNATIVE_GAME_FILES");
    if (!files || !*files) {
        fmodbridge_log(ANDROID_LOG_ERROR, "UNITYNATIVE_GAME_FILES is not set");
        return -1;
    }
    snprintf(path, size, "%s/fmod/fmodstudio", files);
    return access(path, R_OK);
}

static void load_fmodstudio(void) {
    char path[PATH_MAX] = "", err[512] = "";
    if (find_macho(path, sizeof path)) {
        fmodbridge_log(ANDROID_LOG_ERROR, "no macOS fmodstudio found%s%s", path[0] ? " at " : "", path);
        return;
    }
    darwin_set_bundle_path(path);
    image = macho_load(path, darwin_resolve, NULL, err, sizeof err);
    if (!image) {
        fmodbridge_log(ANDROID_LOG_ERROR, "cannot load %s: %s", path, err);
        return;
    }
    if (macho_initialize(image, err, sizeof err)) {
        fmodbridge_log(ANDROID_LOG_ERROR, "cannot initialise %s: %s", path, err);
        image = NULL;
        return;
    }

    real_set_output = (set_output_fn)macho_find(image, "FMOD5_System_SetOutput");
    real_register_output = (register_output_fn)macho_find(image, "FMOD5_System_RegisterOutput");
    real_set_output_by_plugin = (set_output_by_plugin_fn)macho_find(image, "FMOD5_System_SetOutputByPlugin");
    if (!real_set_output || !real_register_output || !real_set_output_by_plugin) {
        fmodbridge_log(ANDROID_LOG_ERROR, "FMOD library lacks required output interfaces");
        image = NULL;
        return;
    }
    fmodbridge_log(ANDROID_LOG_INFO, "loaded %s at %p (%zu bytes)", path, (void *)macho_base(image), macho_size(image));
}

static int set_output(void *system, int type) {
    if (!real_set_output) return FMOD_ERR_FILE_NOTFOUND;
    if (type >= FMOD_OUTPUTTYPE_NOSOUND && type <= FMOD_OUTPUTTYPE_WAVWRITER_NRT) return real_set_output(system, type);
    unsigned int handle = 0;
    int r = real_register_output(system, fmodbridge_output_description(), &handle);
    if (r != FMOD_OK) {
        fmodbridge_log(ANDROID_LOG_ERROR, "registering the AAudio output failed (%d)", r);
        return r;
    }
    return real_set_output_by_plugin(system, handle);
}

__attribute__((visibility("default"))) void *unitynative_fmod_resolve(const char *name) {
    pthread_once(&load_once, load_fmodstudio);
    if (!image) return NULL;
    if (!strcmp(name, "FMOD5_System_SetOutput") || !strcmp(name, "FMOD_System_SetOutput"))
        return (void *)set_output;
    void *symbol = macho_find(image, name);
    if (!symbol) fmodbridge_log(ANDROID_LOG_ERROR, "FMOD library has no entry point %s", name);
    return symbol;
}
