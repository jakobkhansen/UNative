#pragma once

#include <stdarg.h>

void *darwin_resolve(const char *name, void *ctx);
void darwin_set_bundle_path(const char *executable);
void fmodbridge_log(int prio, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

typedef void *(*darwin_dlopen_hook)(const char *path);
typedef void *(*darwin_dlsym_hook)(void *handle, const char *name);
void darwin_set_plugin_hooks(darwin_dlopen_hook open, darwin_dlsym_hook sym);
