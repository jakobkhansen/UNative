/* Wwise Vorbis -> standard Vorbis, decoded by stb_vorbis (public domain) through its pushdata API.
 *
 * A Wwise Vorbis WEM (fmt 0xFFFF, the 0x42-byte fmt of Wwise 2016+) holds a stripped setup header
 * (codebooks named by index into an external library: aoTuV 6.03's, embedded from ww2ogg) and audio
 * packets with 2-byte size headers and, when "modified", without the packet type / window flag
 * bits. The method is ww2ogg's (Copyright (c) 2002 Xiph.org Foundation, (c) 2009-2016 Adam Gashlin,
 * BSD-3, see third_party/ww2ogg/COPYING), reimplemented in C: the three Vorbis headers are rebuilt
 * once per media; each audio packet is rebuilt on the fly as it plays, wrapped in an Ogg page and
 * handed to stb_vorbis. Nothing is converted ahead of time. */
#include "decode.h"

#include <stdlib.h>
#include <string.h>

#define STB_VORBIS_HEADER_ONLY
#define STB_VORBIS_NO_STDIO
#define STB_VORBIS_NO_PULLDATA_API
#include "../third_party/stb/stb_vorbis.c"

extern const unsigned char ak_codebooks_aotuv603[];
extern const size_t ak_codebooks_aotuv603_size;

/* ---------------------------------------------------------------- bits (LSB first) */
typedef struct { const uint8_t *b; size_t n; size_t bit; int err; } bitr;

static uint32_t getb(bitr *r, int nbits)
{
    uint32_t v = 0;
    for (int i = 0; i < nbits; i++) {
        size_t byte = r->bit >> 3;
        if (byte >= r->n) { r->err = 1; return 0; }
        v |= (uint32_t)((r->b[byte] >> (r->bit & 7)) & 1) << i;
        r->bit++;
    }
    return v;
}

typedef struct { uint8_t *b; size_t len, cap; int nbits; int err; } bitw;

static void putb(bitw *w, uint32_t v, int nbits)
{
    for (int i = 0; i < nbits; i++) {
        if ((w->nbits & 7) == 0) {
            if (w->len >= w->cap) {
                size_t nc = w->cap ? w->cap * 2 : 1024;
                uint8_t *nb = (uint8_t *)realloc(w->b, nc);
                if (!nb) { w->err = 1; return; }
                w->b = nb;
                w->cap = nc;
            }
            w->b[w->len++] = 0;
        }
        if ((v >> i) & 1) w->b[w->len - 1] |= (uint8_t)(1 << (w->nbits & 7));
        w->nbits++;
    }
}

static int ilog(uint32_t v)
{
    int r = 0;
    while (v) { r++; v >>= 1; }
    return r;
}

static uint32_t maptype1_quantvals(uint32_t entries, uint32_t dims)
{
    int bits = ilog(entries);
    int vals = (int)(entries >> ((bits - 1) * (dims - 1) / dims));
    for (int guard = 0; guard < 100000; guard++) {
        uint64_t acc = 1, acc1 = 1;
        for (uint32_t i = 0; i < dims; i++) { acc *= (uint64_t)vals; acc1 *= (uint64_t)(vals + 1); }
        if (acc <= entries && acc1 > entries) return (uint32_t)vals;
        if (acc > entries) vals--; else vals++;
    }
    return 0;
}

/* ---------------------------------------------------------------- Ogg pages */
static uint32_t g_crc[256];
static void crc_init(void)
{
    if (g_crc[1]) return;
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t r = i << 24;
        for (int k = 0; k < 8; k++) r = r & 0x80000000u ? (r << 1) ^ 0x04c11db7u : r << 1;
        g_crc[i] = r;
    }
}
static uint32_t ogg_crc(const uint8_t *p, size_t n)
{
    uint32_t c = 0;
    for (size_t i = 0; i < n; i++) c = (c << 8) ^ g_crc[((c >> 24) & 0xff) ^ p[i]];
    return c;
}
static void w32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

/* one packet as one page; returns the page size (written at out, which holds 27 + 255 + len) */
static int make_page(uint8_t *out, const uint8_t *pkt, int len, uint32_t seq, int flags, uint32_t granule)
{
    int segs = len / 255 + 1;
    if (segs > 255) return -1;
    memcpy(out, "OggS", 4);
    out[4] = 0;
    out[5] = (uint8_t)flags;
    w32(out + 6, granule);
    w32(out + 10, 0);
    w32(out + 14, 1);
    w32(out + 18, seq);
    w32(out + 22, 0);
    out[26] = (uint8_t)segs;
    for (int i = 0; i < segs - 1; i++) out[27 + i] = 255;
    out[27 + segs - 1] = (uint8_t)(len % 255);
    memcpy(out + 27 + segs, pkt, len);
    int total = 27 + segs + len;
    w32(out + 22, ogg_crc(out, total));
    return total;
}

/* ---------------------------------------------------------------- codebooks */
static int cb_count(void)
{
    size_t sz = ak_codebooks_aotuv603_size;
    const uint8_t *d = ak_codebooks_aotuv603;
    uint32_t off_off = d[sz - 4] | d[sz - 3] << 8 | d[sz - 2] << 16 | (uint32_t)d[sz - 1] << 24;
    return (int)((sz - off_off) / 4);
}
static int cb_get(int i, const uint8_t **p, size_t *size)
{
    size_t sz = ak_codebooks_aotuv603_size;
    const uint8_t *d = ak_codebooks_aotuv603;
    uint32_t off_off = d[sz - 4] | d[sz - 3] << 8 | d[sz - 2] << 16 | (uint32_t)d[sz - 1] << 24;
    int n = (int)((sz - off_off) / 4);
    if (i < 0 || i >= n - 1) return -1;
    const uint8_t *t = d + off_off;
    uint32_t a = t[i * 4] | t[i * 4 + 1] << 8 | t[i * 4 + 2] << 16 | (uint32_t)t[i * 4 + 3] << 24;
    uint32_t b = t[i * 4 + 4] | t[i * 4 + 5] << 8 | t[i * 4 + 6] << 16 | (uint32_t)t[i * 4 + 7] << 24;
    if (b < a || b > off_off) return -1;
    *p = d + a;
    *size = b - a;
    return 0;
}

/* a packed codebook -> a standard Vorbis codebook */
static int cb_rebuild(bitr *r, bitw *w, size_t cb_size)
{
    uint32_t dims = getb(r, 4), entries = getb(r, 14);
    putb(w, 0x564342, 24);
    putb(w, dims, 16);
    putb(w, entries, 24);
    uint32_t ordered = getb(r, 1);
    putb(w, ordered, 1);
    if (ordered) {
        putb(w, getb(r, 5), 5);
        uint32_t cur = 0;
        while (cur < entries && !r->err) {
            int nb = ilog(entries - cur);
            uint32_t num = getb(r, nb);
            putb(w, num, nb);
            cur += num;
        }
        if (cur > entries) return -1;
    } else {
        uint32_t cwll = getb(r, 3), sparse = getb(r, 1);
        if (cwll == 0 || cwll > 5) return -1;
        putb(w, sparse, 1);
        for (uint32_t i = 0; i < entries && !r->err; i++) {
            int present = 1;
            if (sparse) { present = (int)getb(r, 1); putb(w, (uint32_t)present, 1); }
            if (present) putb(w, getb(r, (int)cwll), 5);
        }
    }
    uint32_t lookup = getb(r, 1);
    putb(w, lookup, 4);
    if (lookup == 1) {
        uint32_t mn = getb(r, 32), mx = getb(r, 32), vlen = getb(r, 4), seqf = getb(r, 1);
        putb(w, mn, 32);
        putb(w, mx, 32);
        putb(w, vlen, 4);
        putb(w, seqf, 1);
        uint32_t q = maptype1_quantvals(entries, dims);
        for (uint32_t i = 0; i < q && !r->err; i++) putb(w, getb(r, (int)vlen + 1), (int)vlen + 1);
    }
    if (r->err) return -1;
    if (cb_size && r->bit / 8 + 1 != cb_size) return -1;
    return 0;
}

static void put_vorbis_hdr(bitw *w, int type)
{
    putb(w, (uint32_t)type, 8);
    const char *s = "vorbis";
    for (int i = 0; i < 6; i++) putb(w, (uint8_t)s[i], 8);
}

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

/* rebuilds the setup packet; fills the mode table */
static int rebuild_setup(ak_media *m, ak_vorbis_setup *vs, bitw *os)
{
    const uint8_t *data = m->data;
    uint32_t off = m->vorb_setup_off;
    if (off + 2 > m->data_size) return -1;
    uint32_t size = rd16(data + off);
    if (off + 2 + size > m->data_size) return -1;
    bitr ss = { data + off + 2, size, 0, 0 };
    int ch = m->channels;

    put_vorbis_hdr(os, 5);
    uint32_t cbc1 = getb(&ss, 8), cbc = cbc1 + 1;
    putb(os, cbc1, 8);
    for (uint32_t i = 0; i < cbc; i++) {
        int id = (int)getb(&ss, 10);
        const uint8_t *cb;
        size_t cbsz;
        if (cb_get(id, &cb, &cbsz) != 0) return -1;
        bitr cr = { cb, cbsz, 0, 0 };
        if (cb_rebuild(&cr, os, cbsz) != 0) return -1;
    }
    putb(os, 0, 6);  /* time domain transforms */
    putb(os, 0, 16);

    uint32_t floors = getb(&ss, 6) + 1;
    putb(os, floors - 1, 6);
    for (uint32_t i = 0; i < floors && !ss.err; i++) {
        putb(os, 1, 16); /* floor type 1 */
        uint32_t parts = getb(&ss, 5);
        putb(os, parts, 5);
        uint32_t pcl[32], maxc = 0;
        for (uint32_t j = 0; j < parts; j++) {
            pcl[j] = getb(&ss, 4);
            putb(os, pcl[j], 4);
            if (pcl[j] > maxc) maxc = pcl[j];
        }
        uint32_t cdim[16];
        for (uint32_t j = 0; j <= maxc; j++) {
            uint32_t d1 = getb(&ss, 3);
            putb(os, d1, 3);
            cdim[j] = d1 + 1;
            uint32_t sub = getb(&ss, 2);
            putb(os, sub, 2);
            if (sub) {
                uint32_t mb = getb(&ss, 8);
                putb(os, mb, 8);
                if (mb >= cbc) return -1;
            }
            for (uint32_t k = 0; k < (1u << sub); k++) {
                uint32_t sb = getb(&ss, 8);
                putb(os, sb, 8);
                if ((int)sb - 1 >= (int)cbc) return -1;
            }
        }
        putb(os, getb(&ss, 2), 2); /* multiplier */
        uint32_t rb = getb(&ss, 4);
        putb(os, rb, 4);
        for (uint32_t j = 0; j < parts; j++)
            for (uint32_t k = 0; k < cdim[pcl[j]]; k++) putb(os, getb(&ss, (int)rb), (int)rb);
    }

    uint32_t residues = getb(&ss, 6) + 1;
    putb(os, residues - 1, 6);
    for (uint32_t i = 0; i < residues && !ss.err; i++) {
        uint32_t rt = getb(&ss, 2);
        putb(os, rt, 16);
        if (rt > 2) return -1;
        uint32_t rbeg = getb(&ss, 24), rend = getb(&ss, 24), rps = getb(&ss, 24), rcl = getb(&ss, 6), rcb = getb(&ss, 8);
        putb(os, rbeg, 24);
        putb(os, rend, 24);
        putb(os, rps, 24);
        putb(os, rcl, 6);
        putb(os, rcb, 8);
        uint32_t ncls = rcl + 1;
        if (rcb >= cbc) return -1;
        uint32_t casc[64];
        for (uint32_t j = 0; j < ncls; j++) {
            uint32_t lo = getb(&ss, 3), hi = 0;
            putb(os, lo, 3);
            uint32_t flag = getb(&ss, 1);
            putb(os, flag, 1);
            if (flag) { hi = getb(&ss, 5); putb(os, hi, 5); }
            casc[j] = hi * 8 + lo;
        }
        for (uint32_t j = 0; j < ncls; j++)
            for (int k = 0; k < 8; k++)
                if (casc[j] & (1u << k)) {
                    uint32_t book = getb(&ss, 8);
                    putb(os, book, 8);
                    if (book >= cbc) return -1;
                }
    }

    uint32_t mappings = getb(&ss, 6) + 1;
    putb(os, mappings - 1, 6);
    for (uint32_t i = 0; i < mappings && !ss.err; i++) {
        putb(os, 0, 16);
        uint32_t smf = getb(&ss, 1);
        putb(os, smf, 1);
        uint32_t submaps = 1;
        if (smf) { uint32_t s1 = getb(&ss, 4); putb(os, s1, 4); submaps = s1 + 1; }
        uint32_t spf = getb(&ss, 1);
        putb(os, spf, 1);
        if (spf) {
            uint32_t steps = getb(&ss, 8) + 1;
            putb(os, steps - 1, 8);
            int nb = ilog((uint32_t)ch - 1);
            for (uint32_t j = 0; j < steps; j++) {
                uint32_t mag = getb(&ss, nb), ang = getb(&ss, nb);
                putb(os, mag, nb);
                putb(os, ang, nb);
                if (ang == mag || mag >= (uint32_t)ch || ang >= (uint32_t)ch) return -1;
            }
        }
        uint32_t resv = getb(&ss, 2);
        putb(os, resv, 2);
        if (resv) return -1;
        if (submaps > 1)
            for (int j = 0; j < ch; j++) {
                uint32_t mux = getb(&ss, 4);
                putb(os, mux, 4);
                if (mux >= submaps) return -1;
            }
        for (uint32_t j = 0; j < submaps; j++) {
            putb(os, getb(&ss, 8), 8);
            uint32_t fl = getb(&ss, 8), re = getb(&ss, 8);
            putb(os, fl, 8);
            putb(os, re, 8);
            if (fl >= floors || re >= residues) return -1;
        }
    }

    uint32_t modes = getb(&ss, 6) + 1;
    putb(os, modes - 1, 6);
    if (modes > 64) return -1;
    vs->mode_count = (int)modes;
    vs->mode_bits = ilog(modes - 1);
    for (uint32_t i = 0; i < modes; i++) {
        uint32_t bf = getb(&ss, 1);
        putb(os, bf, 1);
        vs->mode_blockflag[i] = (uint8_t)bf;
        putb(os, 0, 16);
        putb(os, 0, 16);
        uint32_t mp = getb(&ss, 8);
        putb(os, mp, 8);
        if (mp >= mappings) return -1;
    }
    putb(os, 1, 1); /* framing */
    if (ss.err || os->err) return -1;
    if ((ss.bit + 7) / 8 != size) return -1;
    if (off + 2 + size != m->vorb_audio_off) return -1;
    return 0;
}

int ak_vorbis_prepare(ak_media *m)
{
    crc_init();
    if (cb_count() < 2) return -1;
    ak_vorbis_setup *vs = (ak_vorbis_setup *)calloc(1, sizeof *vs);
    if (!vs) return -1;
    bitw idw = { 0 }, cmw = { 0 }, stw = { 0 };
    int ok = 0;
    /* identification */
    put_vorbis_hdr(&idw, 1);
    putb(&idw, 0, 32);
    putb(&idw, m->channels, 8);
    putb(&idw, m->rate, 32);
    putb(&idw, 0, 32);
    putb(&idw, m->avg_bytes_per_sec * 8, 32);
    putb(&idw, 0, 32);
    putb(&idw, m->vorb_bs0, 4);
    putb(&idw, m->vorb_bs1, 4);
    putb(&idw, 1, 1);
    /* comment */
    put_vorbis_hdr(&cmw, 3);
    const char *vendor = "AkStandin (ww2ogg method)";
    putb(&cmw, (uint32_t)strlen(vendor), 32);
    for (const char *p = vendor; *p; p++) putb(&cmw, (uint8_t)*p, 8);
    putb(&cmw, 0, 32);
    putb(&cmw, 1, 1);
    /* setup */
    if (rebuild_setup(m, vs, &stw) == 0 && !idw.err && !cmw.err) {
        size_t cap = idw.len + cmw.len + stw.len + 3 * (27 + 255 + 8);
        vs->hdr = (uint8_t *)malloc(cap);
        if (vs->hdr) {
            int n = 0, k;
            k = make_page(vs->hdr + n, idw.b, (int)idw.len, 0, 2, 0); n += k > 0 ? k : 0;
            int k2 = make_page(vs->hdr + n, cmw.b, (int)cmw.len, 1, 0, 0); n += k2 > 0 ? k2 : 0;
            int k3 = make_page(vs->hdr + n, stw.b, (int)stw.len, 2, 0, 0); n += k3 > 0 ? k3 : 0;
            vs->hdr_len = n;
            ok = k > 0 && k2 > 0 && k3 > 0;
        }
    }
    free(idw.b);
    free(cmw.b);
    free(stw.b);
    if (!ok) {
        free(vs->hdr);
        free(vs);
        AKLOGW("media %u: Wwise Vorbis setup could not be rebuilt", m->id);
        return -1;
    }
    m->vsetup = vs;
    return 0;
}

/* ---------------------------------------------------------------- decoding */
static int in_reserve(ak_decoder *d, int extra)
{
    if (d->in_len + extra <= d->in_cap) return 0;
    int nc = d->in_cap ? d->in_cap : 8192;
    while (nc < d->in_len + extra) nc *= 2;
    uint8_t *n = (uint8_t *)realloc(d->in, nc);
    if (!n) return -1;
    d->in = n;
    d->in_cap = nc;
    return 0;
}

/* Decoders of ended voices are kept (with their state at the start of the audio) to play the same
 * media again without reading its headers. Called under the engine's lock. */
size_t akstb_state_size(void);
void akstb_save(const stb_vorbis *f, void *snap);
void akstb_restore(stb_vorbis *f, const void *snap);
void akstb_clear_deferred_discard(stb_vorbis *f);

#define VPOOL 16
static struct { ak_media *m; stb_vorbis *v; void *snap; unsigned age; } g_vpool[VPOOL];
static unsigned g_vpool_clock;

static void vpool_put(ak_media *m, stb_vorbis *v, void *snap)
{
    int k = 0;
    for (int i = 0; i < VPOOL; i++) {
        if (!g_vpool[i].v) { k = i; break; }
        if (g_vpool[i].age < g_vpool[k].age) k = i;
    }
    if (g_vpool[k].v) { stb_vorbis_close(g_vpool[k].v); free(g_vpool[k].snap); }
    g_vpool[k].m = m;
    g_vpool[k].v = v;
    g_vpool[k].snap = snap;
    g_vpool[k].age = ++g_vpool_clock;
}

static int vpool_get(ak_media *m, stb_vorbis **v, void **snap)
{
    for (int i = 0; i < VPOOL; i++)
        if (g_vpool[i].v && g_vpool[i].m == m) {
            *v = g_vpool[i].v;
            *snap = g_vpool[i].snap;
            g_vpool[i].v = NULL;
            g_vpool[i].snap = NULL;
            g_vpool[i].m = NULL;
            return 1;
        }
    return 0;
}

void ak_vorbis_purge(ak_media *m)
{
    for (int i = 0; i < VPOOL; i++)
        if (g_vpool[i].v && (!m || g_vpool[i].m == m)) {
            stb_vorbis_close(g_vpool[i].v);
            free(g_vpool[i].snap);
            g_vpool[i].v = NULL;
            g_vpool[i].snap = NULL;
            g_vpool[i].m = NULL;
        }
}

static void reset_stream(ak_decoder *d)
{
    d->pkt = d->m->vorb_audio_off;
    d->prev_blockflag = 0;
    d->seq = 3;
    d->in_len = 0;
    d->pend_n = d->pend_off = 0;
    d->produced = 0;
    d->pos = 0;
    d->eof = 0;
    d->primed_seek = 0;
}

int ak_vorbis_open(ak_decoder *d)
{
    ak_media *m = d->m;
    if (!m->vsetup && ak_vorbis_prepare(m) != 0) return -1;
    stb_vorbis *v = NULL;
    void *snap = NULL;
    if (vpool_get(m, &v, &snap)) {
        akstb_restore(v, snap);
    } else {
        int used = 0, err = 0;
        v = stb_vorbis_open_pushdata(m->vsetup->hdr, m->vsetup->hdr_len, &used, &err, NULL);
        if (!v) { AKLOGW("media %u: stb_vorbis_open_pushdata error %d", m->id, err); return -1; }
        snap = malloc(akstb_state_size());
        if (!snap) { stb_vorbis_close(v); return -1; }
        akstb_save(v, snap);
    }
    d->stb = v;
    d->snap = snap;
    reset_stream(d);
    return 0;
}

int ak_vorbis_restart(ak_decoder *d)
{
    if (!d->stb || !d->snap) return -1;
    akstb_restore((stb_vorbis *)d->stb, d->snap);
    reset_stream(d);
    d->error = 0;
    return 0;
}

/* Seeks without decoding what precedes: the audio packets' sizes are walked and each one's output
 * computed as stb_vorbis computes it (from its own, the previous and the next block sizes: the
 * frames between the start of its left and of its right overlap; the first packet makes none and
 * may make the second drop some); the decoder then restarts one packet before the one holding the
 * target (that packet only primes the overlap, as at the start of a stream) and drops the frames
 * before the target. */
static int pkt_flag(const ak_media *m, const ak_vorbis_setup *vs, uint32_t off, uint32_t *next)
{
    const uint8_t *data = m->data;
    if (off + 2 > m->data_size) return -1;
    uint32_t size = rd16(data + off);
    if (!size || off + 2 + size > m->data_size) return -1;
    uint32_t mask = (1u << vs->mode_bits) - 1;
    uint32_t mode = m->vorb_mod_packets ? data[off + 2] & mask : (data[off + 2] >> 1) & mask;
    *next = off + 2 + size;
    return mode < (uint32_t)vs->mode_count ? vs->mode_blockflag[mode] : 0;
}

int ak_vorbis_seek(ak_decoder *d, uint32_t frame)
{
    ak_media *m = d->m;
    ak_vorbis_setup *vs = m->vsetup;
    if (!d->stb || !d->snap || !vs) return -1;
    int64_t N = (int64_t)1 << m->vorb_bs1, S = (int64_t)1 << m->vorb_bs0;
    uint32_t off = m->vorb_audio_off, noff = 0, nnoff = 0;
    int cur = pkt_flag(m, vs, off, &noff);
    if (cur < 0) return -1;
    int prev = 0, prev2 = 0;
    uint32_t off_prev = 0;
    int64_t cum = 0, discard = 0;
    for (int k = 0; cur >= 0; k++) {
        int next = pkt_flag(m, vs, noff, &nnoff);
        int next_long = next < 0 ? 1 : next;
        int64_t n = cur ? N : S;
        int64_t left = (cur && !prev) ? (N - S) / 4 : 0;
        int64_t right = (cur && !next_long) ? (3 * N - S) / 4 : n / 2;
        int64_t out;
        if (k == 0) {
            int64_t right_end = (cur && !next_long) ? (3 * N + S) / 4 : n;
            discard = n - right_end;
            out = 0;
        } else {
            out = right - left;
            if (discard) {
                if (discard >= out) { discard -= out; out = 0; }
                else { out -= discard; discard = 0; }
            }
        }
        if (k >= 2 && !discard && cum + out > frame) {
            akstb_restore((stb_vorbis *)d->stb, d->snap);
            reset_stream(d);
            d->pkt = off_prev;          /* the priming packet */
            d->prev_blockflag = prev2;  /* its previous block, for the rebuilt window flags */
            d->pos = (uint32_t)cum;
            d->produced = (uint32_t)cum;
            d->primed_seek = 1;
            float tmp[2][512];
            while (d->pos < frame) {
                int want = frame - d->pos > 512 ? 512 : (int)(frame - d->pos);
                int got = ak_vorbis_read(d, tmp[0], tmp[1], want);
                if (got <= 0) return got < 0 ? -1 : 0;
            }
            return 0;
        }
        cum += out;
        prev2 = prev;
        prev = cur;
        off_prev = off;
        off = noff;
        noff = nnoff;
        cur = next;
    }
    return -1; /* near the start or past the end: the caller decodes from the start */
}
void ak_vorbis_close(ak_decoder *d)
{
    if (d->stb) {
        if (d->snap && !d->error) vpool_put(d->m, (stb_vorbis *)d->stb, d->snap);
        else { stb_vorbis_close((stb_vorbis *)d->stb); free(d->snap); }
    }
    d->stb = NULL;
    d->snap = NULL;
    free(d->in);
    d->in = NULL;
    d->in_len = d->in_cap = 0;
    free(d->pend[0]);
    d->pend[0] = d->pend[1] = NULL;
    d->pend_cap = d->pend_n = d->pend_off = 0;
}
/* the next audio packet, rebuilt and paged into d->in; 0 at the end of the data */
static int next_page(ak_decoder *d)
{
    ak_media *m = d->m;
    ak_vorbis_setup *vs = m->vsetup;
    const uint8_t *data = m->data;
    uint32_t end = m->data_size;
    if (d->pkt + 2 > end) return 0;
    uint32_t size = rd16(data + d->pkt);
    uint32_t pay = d->pkt + 2, next = pay + size;
    if (next > end || size == 0) return 0;
    bitw w = { 0 };
    const uint8_t *pkt = data + pay;
    int plen = (int)size;
    if (m->vorb_mod_packets) {
        uint8_t first = pkt[0];
        int mb = vs->mode_bits;
        uint32_t mode = first & ((1u << mb) - 1);
        uint32_t rem = first >> mb;
        if ((int)mode >= vs->mode_count) return -1;
        /* rebuild: packet type 0, the mode, the window flags of a long block, then the rest */
        putb(&w, 0, 1);
        putb(&w, mode, mb);
        if (vs->mode_blockflag[mode]) {
            int next_bf = 0;
            if (next + 2 <= end) {
                uint32_t nsize = rd16(data + next);
                if (nsize > 0 && next + 2 + nsize <= end) {
                    uint32_t nm = data[next + 2] & ((1u << mb) - 1);
                    next_bf = nm < (uint32_t)vs->mode_count ? vs->mode_blockflag[nm] : 0;
                }
            }
            putb(&w, (uint32_t)d->prev_blockflag, 1);
            putb(&w, (uint32_t)next_bf, 1);
        }
        d->prev_blockflag = vs->mode_blockflag[mode];
        putb(&w, rem, 8 - mb);
        for (uint32_t i = 1; i < size; i++) putb(&w, pkt[i], 8);
        if (w.err) { free(w.b); return -1; }
        plen = (int)w.len;
        pkt = w.b;
    }
    if (in_reserve(d, 27 + 256 + plen) != 0) { free(w.b); return -1; }
    int k = make_page(d->in + d->in_len, pkt, plen, d->seq++, 0, 0);
    free(w.b);
    if (k < 0) return -1;
    d->in_len += k;
    d->pkt = next;
    return 1;
}

static int pend_reserve(ak_decoder *d, int n)
{
    if (n <= d->pend_cap) return 0;
    float *b = (float *)malloc(sizeof(float) * 2 * (size_t)n);
    if (!b) return -1;
    free(d->pend[0]);
    d->pend[0] = b;
    d->pend[1] = b + n;
    d->pend_cap = n;
    return 0;
}

int ak_vorbis_read(ak_decoder *d, float *L, float *R, int n)
{
    ak_media *m = d->m;
    int got = 0;
    if (!d->stb) return -1;
    while (got < n) {
        if (d->pend_off < d->pend_n) {
            int k = d->pend_n - d->pend_off;
            if (k > n - got) k = n - got;
            memcpy(L + got, d->pend[0] + d->pend_off, k * sizeof(float));
            if (R && m->channels > 1) memcpy(R + got, d->pend[1] + d->pend_off, k * sizeof(float));
            d->pend_off += k;
            got += k;
            d->pos += k;
            continue;
        }
        if (d->eof || d->produced >= m->samples) break;
        /* decode one frame */
        int chans = 0, samples = 0;
        float **out = NULL;
        int used = 0;
        for (int guard = 0; guard < 4; guard++) {
            used = d->in_len ? stb_vorbis_decode_frame_pushdata((stb_vorbis *)d->stb, d->in, d->in_len, &chans, &out, &samples) : 0;
            if (used > 0) break;
            int r = next_page(d);
            if (r < 0) { d->error = 1; return got ? got : -1; }
            if (r == 0) { d->eof = 1; break; }
        }
        if (d->eof && used <= 0) break;
        if (used <= 0) { d->error = 1; return got ? got : -1; }
        memmove(d->in, d->in + used, d->in_len - used);
        d->in_len -= used;
        if (d->primed_seek) { akstb_clear_deferred_discard((stb_vorbis *)d->stb); d->primed_seek = 0; }
        if (samples > 0 && out) {
            uint32_t keep = (uint32_t)samples;
            if (d->produced + keep > m->samples) keep = m->samples - d->produced;
            d->produced += (uint32_t)samples;
            if (pend_reserve(d, samples) != 0) { d->error = 1; return got ? got : -1; }
            memcpy(d->pend[0], out[0], keep * sizeof(float));
            if (chans > 1) memcpy(d->pend[1], out[1], keep * sizeof(float));
            else memcpy(d->pend[1], out[0], keep * sizeof(float));
            d->pend_n = (int)keep;
            d->pend_off = 0;
        }
    }
    return got;
}
