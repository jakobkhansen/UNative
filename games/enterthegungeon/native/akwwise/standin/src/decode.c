/* Media decoding: Wwise IMA ADPCM and PCM here; Wwise Vorbis in wvorbis.c. */
#include "decode.h"

#include <stdlib.h>
#include <string.h>

static const int16_t IMA_STEP[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118,
    130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060,
    1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484,
    7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767 };
static const int8_t IMA_INDEX[16] = { -1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8 };

/* one channel's 36-byte part of a Wwise IMA block: s16 sample, u8 step index, u8 reserved, then 32
 * bytes of 4-bit codes, low nibble first. 64 frames: the header sample then 63 codes (the last
 * nibble is unused). Expansion: delta = ((2 * (code & 7) + 1) * step) >> 3. */
static int ima_block(const uint8_t *b, int bytes, int16_t *out)
{
    if (bytes < 4) return 0;
    int s = (int16_t)(b[0] | b[1] << 8), ix = b[2] > 88 ? 88 : b[2];
    int n = 1 + (bytes - 4) * 2;
    if (n > 64) n = 64;
    out[0] = (int16_t)s;
    const uint8_t *d = b + 4;
    for (int i = 1; i < n; i++) {
        int code = (d[(i - 1) >> 1] >> (((i - 1) & 1) * 4)) & 15;
        int step = IMA_STEP[ix];
        int delta = ((2 * (code & 7) + 1) * step) >> 3;
        s += (code & 8) ? -delta : delta;
        s = s > 32767 ? 32767 : s < -32768 ? -32768 : s;
        ix += IMA_INDEX[code];
        ix = ix < 0 ? 0 : ix > 88 ? 88 : ix;
        out[i] = (int16_t)s;
    }
    return n;
}

static int adpcm_load(ak_decoder *d, uint32_t blk)
{
    ak_media *m = d->m;
    uint32_t ba = m->block_align, ch = m->channels, sub = ba / ch;
    size_t off = (size_t)blk * ba;
    if (off >= m->data_size) return 0;
    uint32_t bsub = sub;
    if (off + ba > m->data_size) bsub = (uint32_t)((m->data_size - off) / ch); /* a short last block */
    int n = 0;
    for (uint32_t c = 0; c < ch && c < 2; c++) n = ima_block(m->data + off + (size_t)c * bsub, (int)bsub, d->cache[c]);
    d->blk = blk + 1;
    d->cache_n = n;
    return n;
}

static int adpcm_read(ak_decoder *d, float *L, float *R, int n)
{
    ak_media *m = d->m;
    int got = 0;
    const float k = 1.0f / 32768.0f;
    while (got < n && d->pos < m->samples) {
        uint32_t blk = d->pos / 64, in = d->pos % 64;
        if (d->blk != blk + 1 && !adpcm_load(d, blk)) break;
        if ((int)in >= d->cache_n) break;
        int take = d->cache_n - (int)in;
        if (take > n - got) take = n - got;
        if ((uint32_t)take > m->samples - d->pos) take = (int)(m->samples - d->pos);
        for (int i = 0; i < take; i++) L[got + i] = d->cache[0][in + i] * k;
        if (R && m->channels > 1)
            for (int i = 0; i < take; i++) R[got + i] = d->cache[1][in + i] * k;
        got += take;
        d->pos += take;
    }
    return got;
}

static int pcm_read(ak_decoder *d, float *L, float *R, int n)
{
    ak_media *m = d->m;
    int ch = m->channels;
    if (d->pos >= m->samples) return 0;
    if ((uint32_t)n > m->samples - d->pos) n = (int)(m->samples - d->pos);
    const uint8_t *s = m->data + (size_t)d->pos * 2 * ch;
    for (int i = 0; i < n; i++) {
        L[i] = (int16_t)(s[i * 2 * ch] | s[i * 2 * ch + 1] << 8) / 32768.0f;
        if (R && ch > 1) R[i] = (int16_t)(s[i * 2 * ch + 2] | s[i * 2 * ch + 3] << 8) / 32768.0f;
    }
    d->pos += n;
    return n;
}

int ak_media_prepare(ak_media *m)
{
    if (!m) return -1;
    if (!m->parsed) {
        m->parsed = 1;
        if (ak_wem_parse(m) != 0) { m->bad = 1; AKLOGW("media %u: unreadable WEM", m->id); }
    }
    if (m->bad || m->codec == CODEC_NONE || !m->samples) return -1;
    if (m->codec == CODEC_VORBIS && !m->vsetup) {
        if (ak_vorbis_prepare(m) != 0) { m->bad = 1; return -1; }
    }
    return 0;
}

void ak_media_release(ak_media *m)
{
    if (m && m->codec == CODEC_VORBIS) ak_vorbis_purge(m);
    if (m && m->vsetup) {
        free(m->vsetup->hdr);
        free(m->vsetup);
        m->vsetup = NULL;
    }
}

int ak_dec_open(ak_decoder *d, ak_media *m, uint32_t start)
{
    memset(d, 0, sizeof *d);
    d->m = m;
    if (ak_media_prepare(m) != 0) return -1;
    if (m->codec == CODEC_VORBIS && ak_vorbis_open(d) != 0) { d->error = 1; return -1; }
    if (start) return ak_dec_seek(d, start);
    return 0;
}

int ak_dec_read(ak_decoder *d, float *L, float *R, int n)
{
    if (!d->m || d->error) return -1;
    switch (d->m->codec) {
    case CODEC_ADPCM: return adpcm_read(d, L, R, n);
    case CODEC_PCM: return pcm_read(d, L, R, n);
    case CODEC_VORBIS: return ak_vorbis_read(d, L, R, n);
    }
    return -1;
}

int ak_dec_seek(ak_decoder *d, uint32_t frame)
{
    ak_media *m = d->m;
    if (frame > m->samples) frame = m->samples;
    if (m->codec != CODEC_VORBIS) { d->pos = frame; return 0; }
    /* Vorbis: by the packets' sizes, else from the start, decoding and dropping up to the frame */
    if (!d->error && frame > 4096 && ak_vorbis_seek(d, frame) == 0) return 0;
    if (frame < d->pos || d->error) {
        if (ak_vorbis_restart(d) != 0) {
            ak_vorbis_close(d);
            d->eof = d->error = 0;
            if (ak_vorbis_open(d) != 0) { d->error = 1; return -1; }
        }
    }
    float tmp[2][512];
    while (d->pos < frame) {
        int want = frame - d->pos > 512 ? 512 : (int)(frame - d->pos);
        int k = ak_vorbis_read(d, tmp[0], tmp[1], want);
        if (k <= 0) return k < 0 ? -1 : 0;
    }
    return 0;
}

void ak_dec_close(ak_decoder *d)
{
    if (d->m && d->m->codec == CODEC_VORBIS) ak_vorbis_close(d);
    d->m = NULL;
}
