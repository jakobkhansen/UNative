#pragma once

#include <stddef.h>
#include <stdint.h>

typedef void *(*macho_resolver)(const char *name, void *ctx);

typedef struct macho_image macho_image;

macho_image *macho_load(const char *path, macho_resolver resolve, void *ctx, char *err, size_t errlen);
int macho_initialize(macho_image *image, char *err, size_t errlen);
void *macho_find(const macho_image *image, const char *name);
uintptr_t macho_base(const macho_image *image);
size_t macho_size(const macho_image *image);
