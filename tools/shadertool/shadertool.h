#ifndef SHADERTOOL_H
#define SHADERTOOL_H

#if defined(_WIN32)
#define SHADERTOOL_API __declspec(dllexport)
#else
#define SHADERTOOL_API __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

SHADERTOOL_API int shadertool_version(void);

// vs and fs are DXBC containers with an RDEF chunk. Returns 0 with a result
// record in *out, or nonzero with an error message; free *out either way.
SHADERTOOL_API int shadertool_compile(
    const unsigned char* vs, int vsSize,
    const unsigned char* fs, int fsSize,
    unsigned char** out, int* outSize);

SHADERTOOL_API void shadertool_free(unsigned char* p);
SHADERTOOL_API int shadertool_compile_hlsl(
    const unsigned char* vs, int vsSize,
    const unsigned char* fs, int fsSize,
    unsigned char** out, int* outSize);

#ifdef __cplusplus
}
#endif

#endif