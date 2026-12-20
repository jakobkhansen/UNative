/* stb_vorbis (public domain / MIT, Sean Barrett), pushdata API only. */
#define STB_VORBIS_NO_STDIO
#define STB_VORBIS_NO_PULLDATA_API
#if defined(_MSC_VER)
#pragma warning(disable : 4244 4245 4456 4457 4701 4702 4100 4127 4996 4334)
#endif
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wunused-value"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wsign-compare"
#endif
#include "../third_party/stb/stb_vorbis.c"

/* A decoder's state right after its headers are read can be saved and restored: stb_vorbis
 * allocates everything while it reads the setup header, and at the start of the audio the
 * previous window is unused (previous_length 0), so restoring the struct restarts the stream
 * without reading the headers again (used to reuse decoders and to loop). */
size_t akstb_state_size(void) { return sizeof(stb_vorbis); }
void akstb_save(const stb_vorbis *f, void *snap) { memcpy(snap, f, sizeof *f); }
void akstb_restore(stb_vorbis *f, const void *snap) { memcpy(f, snap, sizeof *f); }
/* after a mid-stream priming packet: no extra frames are to be dropped from the next one (stb_vorbis
 * drops them only to align a stream's very first frames) */
void akstb_clear_deferred_discard(stb_vorbis *f) { f->discard_samples_deferred = 0; }
