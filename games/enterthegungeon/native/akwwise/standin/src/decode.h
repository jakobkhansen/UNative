/* Media decoders: Wwise IMA ADPCM, PCM, Wwise Vorbis (rebuilt to standard Vorbis packets and
 * decoded by stb_vorbis). Output: float frames, one buffer per channel (at most 2 kept: a media of
 * more channels is folded into stereo). */
#ifndef AK_DECODE_H
#define AK_DECODE_H

#include "bank.h"

typedef struct ak_vorbis_setup {
    uint8_t *hdr;              /* the three header packets as Ogg pages */
    int hdr_len;
    uint8_t mode_blockflag[64];
    int mode_bits, mode_count;
} ak_vorbis_setup;

typedef struct ak_decoder {
    ak_media *m;
    uint32_t pos;              /* the next frame decode() returns (per channel) */
    /* adpcm block cache */
    uint32_t blk;              /* the block in cache, +1 (0: none) */
    int16_t cache[2][64];
    int cache_n;
    /* vorbis */
    void *stb;                 /* stb_vorbis* */
    void *snap;                /* its state at the start of the audio */
    int primed_seek;           /* the next decoded frame primes a seek */
    uint32_t pkt;              /* byte offset (in data) of the next packet */
    int prev_blockflag;
    uint32_t seq;
    uint8_t *in;               /* pending input (pages) */
    int in_len, in_cap;
    float *pend[2];            /* decoded frames not returned yet */
    int pend_n, pend_off, pend_cap;
    uint32_t produced;         /* frames the decoder made so far (for trimming to m->samples) */
    int eof, error;
} ak_decoder;

/* prepares a media for decoding (Vorbis: rebuilds its headers once); 0 when it can be played */
int ak_media_prepare(ak_media *m);
void ak_media_release(ak_media *m);

int ak_dec_open(ak_decoder *d, ak_media *m, uint32_t start);
/* up to n frames into L (and R when the media is stereo; mono media fill L only); returns the
 * frames written, 0 at the end of the media, < 0 on an error */
int ak_dec_read(ak_decoder *d, float *L, float *R, int n);
int ak_dec_seek(ak_decoder *d, uint32_t frame);
void ak_dec_close(ak_decoder *d);

/* Wwise Vorbis (wvorbis.c) */
int ak_vorbis_prepare(ak_media *m);
int ak_vorbis_open(ak_decoder *d);
int ak_vorbis_read(ak_decoder *d, float *L, float *R, int n);
void ak_vorbis_close(ak_decoder *d);
/* restarts at the first audio packet (no header parsing) */
int ak_vorbis_restart(ak_decoder *d);
/* seeks by walking the packets' sizes (no decoding of what precedes); < 0: not possible */
int ak_vorbis_seek(ak_decoder *d, uint32_t frame);
/* drops the pooled decoders of a media (its bank is going away) */
void ak_vorbis_purge(ak_media *m);

#endif
