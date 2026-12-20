/* Soundbank reader (BKHD v128 = Wwise 2017.2): chunks, HIRC objects, STMG, media index, WEM headers.
 *
 * HIRC layouts ported from portmaster-unity-toolkit setup-rs/crates/wwise/src/hirc.rs and bnk.rs
 * (MIT, Copyright (c) 2026 wild1walker); attenuation and action details from knowledge of
 * Wwise's bank format. Every object must read to exactly its size, else it is counted as an error
 * and left out (a layout this reader has wrong). */
#include "bank.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------- arena */
typedef struct arena_blk { struct arena_blk *next; size_t used, cap; } arena_blk;

static void *arena_alloc(ak_bank *b, size_t n)
{
    n = (n + 15) & ~(size_t)15;
    if (!n) n = 16;
    arena_blk *a = (arena_blk *)b->arena;
    if (!a || a->used + n > a->cap) {
        size_t cap = n > 65536 ? n : 65536;
        arena_blk *na = (arena_blk *)malloc(sizeof(arena_blk) + 16 + cap);
        if (!na) return NULL;
        na->next = a;
        na->used = 0;
        na->cap = cap;
        b->arena = na;
        a = na;
    }
    void *p = (uint8_t *)(a + 1) + 16 + a->used;
    a->used += n;
    memset(p, 0, n);
    return p;
}

static void arena_free(ak_bank *b)
{
    arena_blk *a = (arena_blk *)b->arena;
    while (a) {
        arena_blk *n = a->next;
        free(a);
        a = n;
    }
    b->arena = NULL;
}

/* ---------------------------------------------------------------- reader */
typedef struct { const uint8_t *b; size_t n, p; int err; } rd;

static int left(rd *r) { return r->err ? 0 : (int)(r->n - r->p); }
static const uint8_t *take(rd *r, size_t n)
{
    if (r->err || n > r->n - r->p) { r->err = 1; r->p = r->n; return NULL; }
    const uint8_t *s = r->b + r->p;
    r->p += n;
    return s;
}
static void skip(rd *r, size_t n) { take(r, n); }
static uint8_t u8(rd *r) { const uint8_t *s = take(r, 1); return s ? s[0] : 0; }
static uint16_t u16(rd *r) { const uint8_t *s = take(r, 2); return s ? (uint16_t)(s[0] | s[1] << 8) : 0; }
static uint32_t u32(rd *r) { const uint8_t *s = take(r, 4); return s ? (uint32_t)s[0] | (uint32_t)s[1] << 8 | (uint32_t)s[2] << 16 | (uint32_t)s[3] << 24 : 0; }
static int32_t i32(rd *r) { return (int32_t)u32(r); }
static float f32(rd *r) { uint32_t v = u32(r); float f; memcpy(&f, &v, 4); return f; }
static double f64(rd *r)
{
    const uint8_t *s = take(r, 8);
    if (!s) return 0;
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) v = v << 8 | s[i];
    double d;
    memcpy(&d, &v, 8);
    return d;
}
static uint32_t var(rd *r)
{
    uint32_t v = 0;
    for (int i = 0; i < 5; i++) {
        uint8_t c = u8(r);
        v = (v << 7) | (c & 0x7f);
        if (!(c & 0x80)) return v;
    }
    r->err = 1;
    return 0;
}
/* a count of items of at least `min` bytes each that must fit in what is left */
static uint32_t count(rd *r, uint32_t n, size_t min)
{
    if (r->err) return 0;
    if ((uint64_t)n * min > r->n - r->p) { r->err = 1; return 0; }
    return n;
}
static uint32_t *ids(ak_bank *b, rd *r, uint32_t n)
{
    n = count(r, n, 4);
    if (!n) return NULL;
    uint32_t *v = (uint32_t *)arena_alloc(b, n * 4);
    for (uint32_t i = 0; i < n; i++) v[i] = u32(r);
    return v;
}

/* ---------------------------------------------------------------- props */
static int prop_is_int(uint8_t id)
{
    return id == 0x07 || id == 0x0F || id == 0x10 || (id >= 0x2D && id <= 0x35) || (id >= 0x37 && id <= 0x39) || id == 0x3A || id == 0x46;
}

typedef struct { int n, nr; uint8_t id[64]; float v[64]; uint8_t rid[64]; float lo[64], hi[64]; } props_t;

static float pval(uint8_t id, uint32_t raw)
{
    if (prop_is_int(id)) return (float)(int32_t)raw;
    float f;
    memcpy(&f, &raw, 4);
    return f;
}

static void read_props(rd *r, props_t *p, int ranged)
{
    p->n = p->nr = 0;
    int n = u8(r);
    const uint8_t *idv = take(r, n);
    for (int i = 0; i < n && idv; i++) {
        uint32_t raw = u32(r);
        if (p->n < 64) { p->id[p->n] = idv[i]; p->v[p->n] = pval(idv[i], raw); p->n++; }
    }
    if (ranged) {
        n = u8(r);
        idv = take(r, n);
        for (int i = 0; i < n && idv; i++) {
            uint32_t lo = u32(r), hi = u32(r);
            if (p->nr < 64) { p->rid[p->nr] = idv[i]; p->lo[p->nr] = pval(idv[i], lo); p->hi[p->nr] = pval(idv[i], hi); p->nr++; }
        }
    }
}
static int pget(const props_t *p, uint8_t id, float *out)
{
    for (int i = 0; i < p->n; i++) if (p->id[i] == id) { *out = p->v[i]; return 1; }
    return 0;
}
static float pf(const props_t *p, uint8_t id, float d) { float v; return pget(p, id, &v) ? v : d; }
static int prange(const props_t *p, uint8_t id, float *lo, float *hi)
{
    for (int i = 0; i < p->nr; i++) if (p->rid[i] == id) { *lo = p->lo[i]; *hi = p->hi[i]; return 1; }
    return 0;
}

/* ---------------------------------------------------------------- shared parts */
static ak_curve_pt *read_points(ak_bank *b, rd *r, uint32_t n)
{
    n = count(r, n, 12);
    if (!n) return NULL;
    ak_curve_pt *p = (ak_curve_pt *)arena_alloc(b, n * sizeof *p);
    for (uint32_t i = 0; i < n; i++) { p[i].x = f32(r); p[i].y = f32(r); p[i].interp = u32(r); }
    return p;
}

static void read_rtpcs(ak_bank *b, rd *r, int *nout, ak_rtpc **out)
{
    uint32_t n = count(r, u16(r), 12);
    *nout = 0;
    *out = n ? (ak_rtpc *)arena_alloc(b, n * sizeof(ak_rtpc)) : NULL;
    for (uint32_t i = 0; i < n && !r->err; i++) {
        ak_rtpc *x = &(*out)[i];
        x->rtpc_id = u32(r);
        x->kind = u8(r);
        u8(r); /* accumulation */
        uint32_t param = var(r);
        x->param = (uint8_t)(param > 255 ? 255 : param);
        u32(r); /* curve id */
        x->scaling = u8(r);
        x->npts = u16(r);
        x->pts = read_points(b, r, x->npts);
        if (!x->pts) x->npts = 0;
    }
    if (!r->err) *nout = (int)n;
}

static void read_states(ak_bank *b, rd *r, int *nout, ak_nstate **out)
{
    *nout = 0;
    *out = NULL;
    uint32_t n = count(r, var(r), 3);
    for (uint32_t i = 0; i < n; i++) { var(r); u8(r); u8(r); }  /* state props: id, accumulation, in dB */
    n = count(r, var(r), 6);
    /* gather (group, state, state object) */
    ak_nstate tmp[256];
    int k = 0;
    for (uint32_t i = 0; i < n && !r->err; i++) {
        uint32_t g = u32(r);
        u8(r); /* sync type */
        uint32_t ns = count(r, var(r), 8);
        for (uint32_t j = 0; j < ns; j++) {
            uint32_t s = u32(r), obj = u32(r);
            if (k < 256) { tmp[k].group = g; tmp[k].state = s; tmp[k].obj = obj; tmp[k].vol = 0; tmp[k].pitch = 0; k++; }
        }
    }
    if (k && !r->err) {
        *out = (ak_nstate *)arena_alloc(b, k * sizeof(ak_nstate));
        memcpy(*out, tmp, k * sizeof(ak_nstate));
        *nout = k;
    }
}

/* positioning (v128): uBitsPositioning, then Gen3DParams when overriding and 3D */
static void read_positioning(rd *r, ak_node *n)
{
    uint8_t bits = u8(r);
    n->pos_override = bits & 1;
    if ((bits & 1) && ((bits >> 4) & 1)) {
        uint8_t bits3d = u8(r);
        n->attenuation = u32(r);
        /* e3DPositionType (bit 6): 1 game-defined (the emitter's position), 0 user-defined (an
         * authored path around the listener: played as 2D here) */
        n->pos_3d = ((bits3d >> 6) & 1) ? 1 : 2;
        if (((bits3d >> 6) & 1) != 1) { /* an automated 3D path */
            u8(r);
            i32(r);
            uint32_t nv = count(r, u32(r), 16);
            skip(r, (size_t)nv * 16);
            uint32_t ni = count(r, u32(r), 20);
            skip(r, (size_t)ni * 20);
        }
    }
}

static void read_aux(rd *r)
{
    uint8_t bits = u8(r);
    if ((bits >> 3) & 1) skip(r, 16);
}

static void read_fx(rd *r)
{
    u8(r);
    int n = u8(r);
    if (n > 0) { u8(r); skip(r, (size_t)n * 7); }
}

static void read_base(ak_bank *b, rd *r, ak_node *n)
{
    props_t p;
    read_fx(r);
    u8(r); /* override attachment params */
    n->bus = u32(r);
    n->parent = u32(r);
    u8(r); /* priority bits */
    read_props(r, &p, 1);
    n->vol = pf(&p, PROP_VOLUME, 0) + pf(&p, PROP_MAKEUP_GAIN, 0) + pf(&p, PROP_OUTPUT_BUS_VOLUME, 0);
    n->pitch = pf(&p, PROP_PITCH, 0);
    n->lpf = pf(&p, PROP_LPF, 0);
    float lo, hi;
    if (prange(&p, PROP_VOLUME, &lo, &hi)) { n->rv_lo = lo; n->rv_hi = hi; }
    if (prange(&p, PROP_PITCH, &lo, &hi)) { n->rp_lo = lo; n->rp_hi = hi; }
    float v;
    if (pget(&p, PROP_PAN_LR, &v)) { n->pan_lr = v; n->has_pan = 1; }
    if (pget(&p, PROP_PAN_FR, &v)) { n->pan_fr = v; n->has_pan = 1; }
    n->prob = pf(&p, PROP_PROBABILITY, 100);
    n->loop = (int)pf(&p, PROP_LOOP, 1);
    n->delay_ms = pf(&p, PROP_INITIAL_DELAY, 0) * 1000.0f;
    read_positioning(r, n);
    read_aux(r);
    /* AdvSettingsParams */
    uint8_t adv = u8(r);
    n->kill_newest = adv & 1;
    n->adv_bits = adv;   /* 0 kill newest, 1 use virtual, 2 global limit, 3 overrides the parent's limit */
    u8(r);
    n->limit = u16(r);
    u8(r);
    u8(r);
    read_states(b, r, &n->nstates, &n->states);
    read_rtpcs(b, r, &n->nrtpcs, &n->rtpcs);
}

static void read_children(ak_bank *b, rd *r, ak_node *n)
{
    uint32_t c = u32(r);
    n->children = ids(b, r, c);
    n->nchildren = n->children ? (int)c : 0;
}

static void read_source(rd *r, uint32_t *plugin, uint32_t *media)
{
    *plugin = u32(r);
    u8(r);  /* stream type */
    *media = u32(r);
    u32(r); /* size */
    u8(r);  /* source bits */
    if ((*plugin & 0x0f) == 2) skip(r, u32(r));
}

static ak_rule *read_rules(ak_bank *b, rd *r, int *nrules)
{
    uint32_t n = count(r, u32(r), 8);
    *nrules = 0;
    if (!n) return NULL;
    ak_rule *v = (ak_rule *)arena_alloc(b, n * sizeof *v);
    for (uint32_t i = 0; i < n && !r->err; i++) {
        ak_rule *x = &v[i];
        uint32_t ns = u32(r);
        x->src = ids(b, r, ns);
        x->nsrc = (uint16_t)(x->src ? ns : 0);
        uint32_t nd = u32(r);
        x->dst = ids(b, r, nd);
        x->ndst = (uint16_t)(x->dst ? nd : 0);
        x->fade_out = i32(r);
        u32(r); /* curve */
        x->fade_out_offset = i32(r);
        x->sync = u32(r);
        u32(r); /* cue filter */
        x->play_post_exit = u8(r);
        x->fade_in = i32(r);
        u32(r); /* curve */
        x->fade_in_offset = i32(r);
        u32(r); /* cue filter */
        u32(r); /* jump to */
        x->entry_type = (uint8_t)u16(r);
        u8(r); /* play pre-entry */
        u8(r); /* match source cue name */
        if (u8(r)) { /* a transition segment */
            x->segment = u32(r);
            skip(r, 24 + 2);
        }
    }
    if (!r->err) *nrules = (int)n;
    return v;
}

/* MusicNodeParams (+ the transition rules) */
static void read_music(ak_bank *b, rd *r, ak_node *n, int trans)
{
    u8(r); /* flags */
    read_base(b, r, n);
    read_children(b, r, n);
    n->grid_period = f64(r);
    n->grid_offset = f64(r);
    n->tempo = f32(r);
    n->beats_per_bar = u8(r);
    n->beat_value = u8(r);
    u8(r); /* meter info flag */
    uint32_t ns = count(r, u32(r), 24);
    skip(r, (size_t)ns * 24); /* stingers */
    if (trans) n->rules = read_rules(b, r, &n->nrules);
}

/* a playlist item tree, flattened breadth-first into n->items */
typedef struct { ak_item it; int nkids; } raw_item;

static int read_items(ak_bank *b, rd *r, ak_node *n, uint32_t total)
{
    total = count(r, total, 30);
    if (!total) return 0;
    raw_item *raw = (raw_item *)malloc(total * sizeof *raw);
    if (!raw) return -1;
    /* depth-first order in the bank; each item says how many children follow (recursively) */
    for (uint32_t i = 0; i < total && !r->err; i++) {
        raw[i].it.segment = u32(r);
        u32(r); /* playlist item id */
        raw[i].nkids = (int)u32(r);
        raw[i].it.kind = u32(r);
        raw[i].it.loop = (int16_t)u16(r);
        u16(r); u16(r); /* loop min, max */
        raw[i].it.weight = u32(r);
        raw[i].it.avoid = u16(r);
        u8(r); /* using weight */
        raw[i].it.shuffle = u8(r);
    }
    if (r->err) { free(raw); return -1; }
    /* rebuild: items[i]'s children are contiguous after a pre-order walk, so index them */
    n->items = (ak_item *)arena_alloc(b, total * sizeof(ak_item));
    n->nitems = (int)total;
    /* pre-order: child list of item i starts at i+1 and each child's subtree is consecutive */
    int *sub = (int *)malloc(total * sizeof(int)); /* subtree sizes */
    if (!sub) { free(raw); return -1; }
    for (int i = (int)total - 1; i >= 0; i--) {
        int s = 1, j = i + 1;
        for (int k = 0; k < raw[i].nkids && j < (int)total; k++) { s += sub[j]; j += sub[j]; }
        sub[i] = s;
    }
    /* children indices are not contiguous in pre-order; store them in a side array after the items */
    int nkid_total = 0;
    for (uint32_t i = 0; i < total; i++) nkid_total += raw[i].nkids;
    int *kids = nkid_total ? (int *)arena_alloc(b, nkid_total * sizeof(int)) : NULL;
    int kpos = 0;
    for (uint32_t i = 0; i < total; i++) {
        n->items[i] = raw[i].it;
        n->items[i].first_child = kpos;
        n->items[i].nchildren = 0;
        int j = (int)i + 1;
        for (int k = 0; k < raw[i].nkids && j < (int)total; k++) {
            kids[kpos++] = j;
            n->items[i].nchildren++;
            j += sub[j];
        }
    }
    free(sub);
    free(raw);
    n->item_kids = kids;
    return 0;
}

/* a music switch's decision tree: 12-byte nodes (key, child index or node id, count) */
static int read_tree(ak_bank *b, rd *r, ak_node *n, uint32_t depth, uint32_t size)
{
    const uint8_t *d = take(r, size);
    if (!d) return -1;
    uint32_t cnt = size / 12;
    if (!cnt) return -1;
    n->dec = (ak_dec *)arena_alloc(b, cnt * sizeof(ak_dec));
    n->ndec = (int)cnt;
    /* breadth-first array: node 0 is the root; at depth d < depth, a node's word 2 is
     * (first child index u16, count u16); at depth == depth it is the audio node id */
    int *lvl = (int *)calloc(cnt, sizeof(int));
    if (!lvl) return -1;
    for (uint32_t i = 0; i < cnt; i++) {
        const uint8_t *e = d + i * 12;
        uint32_t key = e[0] | e[1] << 8 | e[2] << 16 | (uint32_t)e[3] << 24;
        uint32_t w = e[4] | e[5] << 8 | e[6] << 16 | (uint32_t)e[7] << 24;
        n->dec[i].key = key;
        if ((uint32_t)lvl[i] >= depth) {
            n->dec[i].leaf = w;
            n->dec[i].n = 0;
        } else {
            int first = (int)(w & 0xffff), c = (int)(w >> 16);
            if (first + c > (int)cnt || (c && first <= (int)i)) { free(lvl); return -1; }
            n->dec[i].first = first;
            n->dec[i].n = c;
            for (int k = first; k < first + c; k++) lvl[k] = lvl[i] + 1;
            if (!c) n->dec[i].leaf = 0;
        }
    }
    free(lvl);
    return 0;
}

/* ---------------------------------------------------------------- objects */
static int parse_node(ak_bank *b, uint8_t t, rd *r, ak_node *n)
{
    n->hirc_type = t;
    switch (t) {
    case HT_SOUND:
        n->type = NT_SOUND;
        read_source(r, &n->plugin, &n->media_id);
        read_base(b, r, n);
        break;
    case HT_RANSEQ: {
        read_base(b, r, n);
        n->rs_loop = u16(r);
        skip(r, 4);           /* loop mod min, max */
        n->rs_trans_ms = f32(r);
        skip(r, 8);           /* transition time mod */
        n->rs_avoid = u16(r);
        n->rs_trans_mode = u8(r);
        n->rs_random_mode = u8(r);
        n->rs_mode = u8(r);
        n->rs_bits = u8(r);
        read_children(b, r, n);
        uint32_t np = count(r, u16(r), 8);
        n->type = n->rs_mode == 0 ? NT_RANDOM : NT_SEQUENCE;
        if (np) {
            /* the playlist (play order and weights) replaces the children list */
            uint32_t *order = (uint32_t *)arena_alloc(b, np * 4);
            float *w = (float *)arena_alloc(b, np * sizeof(float));
            for (uint32_t i = 0; i < np; i++) { order[i] = u32(r); w[i] = (float)i32(r) / 1000.0f; }
            n->children = order;
            n->nchildren = (int)np;
            if (n->type == NT_RANDOM && (n->rs_bits & 1)) n->weights = w;
        }
        break;
    }
    case HT_SWITCH: {
        n->type = NT_SWITCH;
        read_base(b, r, n);
        n->sw_is_state = u8(r) == 1;
        n->sw_group = u32(r);
        n->sw_default = u32(r);
        n->sw_continuous = u8(r) != 0;
        read_children(b, r, n);
        uint32_t ng = count(r, u32(r), 8);
        if (ng) {
            n->map_vals = (uint32_t *)arena_alloc(b, ng * 4);
            n->map_first = (int *)arena_alloc(b, ng * sizeof(int));
            n->map_n = (int *)arena_alloc(b, ng * sizeof(int));
            /* the children lists follow one another; gather them in map_kids */
            uint32_t cap = 0, used = 0;
            uint32_t *kids = NULL;
            for (uint32_t i = 0; i < ng && !r->err; i++) {
                n->map_vals[i] = u32(r);
                uint32_t k = count(r, u32(r), 4);
                if (used + k > cap) {
                    uint32_t nc = (used + k) * 2 + 8;
                    uint32_t *nk = (uint32_t *)arena_alloc(b, nc * 4);
                    if (kids) memcpy(nk, kids, used * 4);
                    kids = nk;
                    cap = nc;
                }
                n->map_first[i] = (int)used;
                n->map_n[i] = (int)k;
                for (uint32_t j = 0; j < k; j++) kids[used++] = u32(r);
            }
            n->map_kids = kids;
            n->nmap = (int)ng;
        }
        uint32_t np = count(r, u32(r), 14);
        skip(r, (size_t)np * 14); /* per-child switch params */
        break;
    }
    case HT_MIXER:
        n->type = NT_MIXER;
        read_base(b, r, n);
        read_children(b, r, n);
        break;
    case HT_LAYER: {
        n->type = NT_LAYER;
        read_base(b, r, n);
        read_children(b, r, n);
        uint32_t nl = count(r, u32(r), 15);
        for (uint32_t i = 0; i < nl && !r->err; i++) {
            int nr;
            ak_rtpc *rt;
            u32(r);
            read_rtpcs(b, r, &nr, &rt);
            u32(r);
            u8(r);
            uint32_t na = count(r, u32(r), 8);
            for (uint32_t j = 0; j < na && !r->err; j++) {
                u32(r);
                read_points(b, r, u32(r));
            }
        }
        u8(r);
        break;
    }
    case HT_SEGMENT: {
        n->type = NT_SEGMENT;
        read_music(b, r, n, 0);
        n->duration = f64(r);
        uint32_t nm = count(r, u32(r), 16);
        double first = -1, last = -1, entry = -1, exitc = -1;
        for (uint32_t i = 0; i < nm && !r->err; i++) {
            uint32_t id = u32(r);
            double pos = f64(r);
            skip(r, u32(r)); /* marker name */
            if (first < 0) first = pos;
            last = pos;
            if (id == 43573010u) entry = pos;
            if (id == 1539036744u) exitc = pos;
        }
        n->entry = entry >= 0 ? entry : first >= 0 ? first : 0;
        n->exit = exitc >= 0 ? exitc : nm ? last : n->duration;
        break;
    }
    case HT_TRACK: {
        n->type = NT_TRACK;
        u8(r);
        uint32_t ns = count(r, u32(r), 14);
        for (uint32_t i = 0; i < ns && !r->err; i++) {
            uint32_t plugin, media;
            read_source(r, &plugin, &media);
            if (!n->media_id) n->media_id = media;
        }
        uint32_t np = u32(r);
        if (np) {
            np = count(r, np, 40);
            n->clips = (ak_clip *)arena_alloc(b, (np ? np : 1) * sizeof(ak_clip));
            for (uint32_t i = 0; i < np && !r->err; i++) {
                ak_clip *c = &n->clips[i];
                c->sub = u32(r);
                c->media = u32(r);
                c->at = f64(r);
                c->begin = f64(r);
                c->end = f64(r);
                c->src = f64(r);
            }
            n->nclips = (int)np;
            n->subtracks = u32(r);
        }
        uint32_t na = count(r, u32(r), 12);
        for (uint32_t i = 0; i < na && !r->err; i++) {
            skip(r, 8);
            read_points(b, r, u32(r));
        }
        read_base(b, r, n);
        n->track_kind = u8(r);
        if (n->track_kind == 3) {
            n->sw_is_state = u8(r) == 1;
            n->sw_group = u32(r);
            n->sw_default = u32(r);
            uint32_t k = u32(r);
            n->map_vals = ids(b, r, k);
            n->nmap = n->map_vals ? (int)k : 0;
            skip(r, 12 + 8 + 12);
        }
        i32(r); /* look-ahead */
        break;
    }
    case HT_MSWITCH: {
        n->type = NT_MSWITCH;
        read_music(b, r, n, 1);
        n->ms_continue = u8(r) != 0;
        uint32_t depth = u32(r);
        uint32_t d = count(r, depth, 5);
        n->arg_group = d ? (uint32_t *)arena_alloc(b, d * 4) : NULL;
        n->arg_is_state = d ? (uint8_t *)arena_alloc(b, d) : NULL;
        for (uint32_t i = 0; i < d; i++) n->arg_group[i] = u32(r);
        for (uint32_t i = 0; i < d; i++) n->arg_is_state[i] = u8(r) == 1;
        n->nargs = (int)d;
        uint32_t size = u32(r);
        u8(r); /* mode */
        if (!r->err && read_tree(b, r, n, depth, size) != 0) return -1;
        break;
    }
    case HT_PLAYLIST: {
        n->type = NT_PLAYLIST;
        read_music(b, r, n, 1);
        uint32_t ni = u32(r);
        if (ni && read_items(b, r, n, ni) != 0) return -1;
        break;
    }
    default:
        return -1;
    }
    return r->err ? -1 : 0;
}

static int parse_action(ak_bank *b, rd *r, ak_action *a)
{
    props_t p;
    a->type = u16(r);
    a->target = u32(r);
    a->is_bus = u8(r) & 1;
    read_props(r, &p, 1);
    a->delay_ms = pf(&p, PROP_DELAY_TIME, 0);
    a->fade_ms = pf(&p, PROP_TRANSITION_TIME, 0);
    a->prob = pf(&p, PROP_PROBABILITY, 100);
    a->curve = 4;
    float lo, hi;
    if (prange(&p, PROP_DELAY_TIME, &lo, &hi)) { a->rand_lo = lo; a->rand_hi = hi; }
    int hi8 = a->type >> 8;
    int except = 0;
    switch (hi8) {
    case 0x01: case 0x02: case 0x03: case 0x06: case 0x07:
        a->curve = u8(r) & 0x1f;
        if (hi8 <= 0x03) u8(r);   /* stop / pause / resume bits */
        except = 1;
        break;
    case 0x04:
        a->curve = u8(r) & 0x1f;
        a->bank = u32(r);
        break;
    case 0x08: case 0x09: case 0x0A: case 0x0B: case 0x0C: case 0x0D: case 0x0E: case 0x0F: case 0x20: case 0x30:
        a->curve = u8(r) & 0x1f;
        a->meaning = u8(r);
        a->amount = f32(r);
        skip(r, 8);
        except = 1;
        break;
    case 0x12: case 0x19:
        a->group = u32(r);
        a->value = u32(r);
        break;
    case 0x13: case 0x14:
        a->curve = u8(r) & 0x1f;
        u8(r);               /* bypass transition */
        a->meaning = u8(r);
        a->amount = f32(r);
        skip(r, 8);
        except = 1;
        a->group = a->target;
        break;
    case 0x1C: case 0x21: case 0x22:   /* Break, PlayEvent, Release: no params */
        break;
    default:
        r->p = r->n;           /* not played: the rest is not read */
        return 0;
    }
    if (except) {
        uint32_t n = count(r, var(r), 5);
        if (n) {
            a->except = (uint32_t *)arena_alloc(b, n * 4);
            a->except_bus = (uint8_t *)arena_alloc(b, n);
            for (uint32_t i = 0; i < n; i++) { a->except[i] = u32(r); a->except_bus[i] = u8(r); }
            a->nexcept = (int)n;
        }
    }
    return r->err ? -1 : 0;
}

static int parse_bus(ak_bank *b, rd *r, ak_busobj *x)
{
    props_t p;
    ak_node tmp;
    memset(&tmp, 0, sizeof tmp);
    x->parent = u32(r);
    if (x->parent == 0) u32(r); /* audio device share set */
    read_props(r, &p, 0);
    x->vol = pf(&p, PROP_VOLUME, 0) + pf(&p, PROP_BUS_VOLUME, 0) + pf(&p, PROP_MAKEUP_GAIN, 0);
    x->pitch = pf(&p, PROP_PITCH, 0);
    read_positioning(r, &tmp);
    read_aux(r);
    skip(r, 1 + 2 + 4 + 1);
    x->recovery_ms = (float)i32(r);
    f32(r); /* max duck volume */
    uint32_t nd = count(r, u32(r), 18);
    if (nd) x->ducks = (ak_duck *)arena_alloc(b, nd * sizeof(ak_duck));
    for (uint32_t i = 0; i < nd; i++) {
        x->ducks[i].bus = u32(r);
        x->ducks[i].vol = f32(r);
        x->ducks[i].fade_out = i32(r);
        x->ducks[i].fade_in = i32(r);
        x->ducks[i].curve = u8(r);
        x->ducks[i].prop = u8(r);
    }
    x->nducks = (int)nd;
    int nfx = u8(r);
    if (nfx > 0) { u8(r); skip(r, (size_t)nfx * 7); }
    skip(r, 5);
    u8(r);
    read_rtpcs(b, r, &x->nrtpcs, &x->rtpcs);
    read_states(b, r, &x->nstates, &x->states);
    return r->err ? -1 : 0;
}

/* CAkAttenuation (v128): cone, 7 curve slots, the curves, RTPCs */
static int parse_attenuation(ak_bank *b, rd *r, ak_attenuation *a)
{
    if (u8(r) & 1) skip(r, 5 * 4);
    int8_t use[7];
    for (int i = 0; i < 7; i++) use[i] = (int8_t)u8(r);
    int n = u8(r);
    a->ncurves = 0;
    a->curve_vol = -1;
    for (int i = 0; i < n && !r->err; i++) {
        uint8_t sc = u8(r);
        uint16_t np = u16(r);
        ak_curve_pt *pts = read_points(b, r, np);
        if (i < 8) {
            a->curves[i].scaling = sc;
            a->curves[i].npts = pts ? np : 0;
            a->curves[i].pts = pts;
            a->ncurves = i + 1;
        }
    }
    int nr;
    ak_rtpc *rt;
    read_rtpcs(b, r, &nr, &rt);
    if (use[0] >= 0 && use[0] < a->ncurves) a->curve_vol = use[0];
    a->max_dist = 0;
    for (int i = 0; i < a->ncurves; i++)
        if (a->curves[i].npts && a->curves[i].pts[a->curves[i].npts - 1].x > a->max_dist)
            a->max_dist = a->curves[i].pts[a->curves[i].npts - 1].x;
    return r->err ? -1 : 0;
}

/* ---------------------------------------------------------------- STMG */
static void parse_stmg(ak_bank *b, rd *r)
{
    f32(r);
    u16(r);
    u16(r);
    uint32_t n = count(r, u32(r), 12);
    if (n) b->sgroups = (ak_stmg_group *)arena_alloc(b, n * sizeof(ak_stmg_group));
    for (uint32_t i = 0; i < n && !r->err; i++) {
        ak_stmg_group *g = &b->sgroups[i];
        g->id = u32(r);
        g->default_ms = u32(r);
        uint32_t nt = count(r, u32(r), 12);
        g->trans = nt ? (uint32_t *)arena_alloc(b, nt * 12) : NULL;
        for (uint32_t j = 0; j < nt; j++) { g->trans[j * 3] = u32(r); g->trans[j * 3 + 1] = u32(r); g->trans[j * 3 + 2] = u32(r); }
        g->ntrans = (int)nt;
    }
    if (!r->err) b->nsgroups = (int)n;
    n = count(r, u32(r), 13);
    if (n) b->swrtpc = (ak_switch_rtpc *)arena_alloc(b, n * sizeof(ak_switch_rtpc));
    for (uint32_t i = 0; i < n && !r->err; i++) {
        ak_switch_rtpc *s = &b->swrtpc[i];
        s->group = u32(r);
        s->rtpc = u32(r);
        u8(r);
        uint32_t np = count(r, u32(r), 12);
        s->x = np ? (float *)arena_alloc(b, np * 4) : NULL;
        s->sw = np ? (uint32_t *)arena_alloc(b, np * 4) : NULL;
        for (uint32_t j = 0; j < np; j++) { s->x[j] = f32(r); s->sw[j] = u32(r); u32(r); }
        s->npts = (int)np;
    }
    if (!r->err) b->nswrtpc = (int)n;
    n = count(r, u32(r), 21);
    if (n) { b->rtpcdef_id = (uint32_t *)arena_alloc(b, n * 4); b->rtpcdef_val = (float *)arena_alloc(b, n * 4); }
    for (uint32_t i = 0; i < n && !r->err; i++) {
        b->rtpcdef_id[i] = u32(r);
        b->rtpcdef_val[i] = f32(r);
        skip(r, 13);
    }
    if (!r->err) b->nrtpcdef = (int)n;
}

/* ---------------------------------------------------------------- WEM */
static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

int ak_wem_parse(ak_media *m)
{
    const uint8_t *w = m->wem;
    uint32_t n = m->wem_size;
    m->codec = CODEC_NONE;
    if (n < 12 || memcmp(w, "RIFF", 4) || memcmp(w + 8, "WAVE", 4)) return -1;
    uint32_t pos = 12, fmt_off = 0, fmt_size = 0, vorb_off = 0, vorb_size = 0, smpl_off = 0, smpl_size = 0;
    int have_data = 0;
    while (pos + 8 <= n) {
        uint32_t size = rd32(w + pos + 4), body = pos + 8;
        if (!memcmp(w + pos, "fmt ", 4)) { fmt_off = body; fmt_size = size; }
        else if (!memcmp(w + pos, "vorb", 4)) { vorb_off = body; vorb_size = size; }
        else if (!memcmp(w + pos, "smpl", 4)) { smpl_off = body; smpl_size = size; }
        else if (!memcmp(w + pos, "data", 4)) {
            if (size > n - body) return -1;
            m->data = w + body;
            m->data_size = size;
            have_data = 1;
        }
        if (size > n - body) break;
        pos = body + size + (size & 1 && 0);
    }
    if (!fmt_off || !have_data || fmt_size < 16 || fmt_off + fmt_size > n) return -1;
    const uint8_t *f = w + fmt_off;
    uint16_t format = rd16(f);
    m->channels = (uint8_t)rd16(f + 2);
    m->rate = rd32(f + 4);
    m->avg_bytes_per_sec = rd32(f + 8);
    m->block_align = rd16(f + 12);
    uint16_t bits = rd16(f + 14);
    if (!m->channels || !m->rate) return -1;
    if (smpl_off && smpl_size >= 0x34 && smpl_off + 0x34 <= n) {
        const uint8_t *s = w + smpl_off;
        uint32_t nl = rd32(s + 0x1c), kind = rd32(s + 0x28), a = rd32(s + 0x2c), e = rd32(s + 0x30);
        if (nl == 1 && kind == 0) { m->loop_start = a; m->loop_end = e + 1; }
    }
    if (format == 0xFFFF) {
        const uint8_t *v;
        if (vorb_off && vorb_size >= 0x2A) v = w + vorb_off;
        else if (fmt_size == 0x42) { v = f + 0x18; vorb_size = 0x2A; }
        else return -1;
        if (vorb_size != 0x2A) return -1; /* only the 2-byte packet header layout (no granule) */
        m->samples = rd32(v);
        uint32_t mod_signal = rd32(v + 4);
        m->vorb_mod_packets = !(mod_signal == 0x4A || mod_signal == 0x4B || mod_signal == 0x69 || mod_signal == 0x70);
        m->vorb_setup_off = rd32(v + 0x10);
        m->vorb_audio_off = rd32(v + 0x14);
        m->vorb_bs0 = v[0x28];
        m->vorb_bs1 = v[0x29];
        if (m->vorb_setup_off >= m->data_size || m->vorb_audio_off > m->data_size) return -1;
        m->codec = CODEC_VORBIS;
    } else if (format == 0x0002 && bits == 4 && m->block_align == 0x24 * m->channels) {
        uint32_t ba = m->block_align, sz = m->data_size, ch = m->channels;
        uint32_t s = sz / ba * 64, rest = sz % ba;
        if (rest > 4 * ch) s += (rest - 4 * ch) * 2 / ch;
        m->samples = s;
        m->codec = CODEC_ADPCM;
    } else if ((format == 0x0001 || format == 0xFFFE) && bits == 16) {
        m->samples = m->data_size / (2u * m->channels);
        m->codec = CODEC_PCM;
    } else
        return -1;
    if (m->loop_end > m->samples || m->loop_start >= m->loop_end) m->loop_start = m->loop_end = 0;
    return 0;
}

/* ---------------------------------------------------------------- the bank */
int ak_bank_parse(ak_bank *b, const uint8_t *data, size_t size)
{
    size_t pos = 0;
    const uint8_t *didx = NULL, *dat = NULL, *hirc = NULL, *stmg = NULL;
    uint32_t didx_size = 0, dat_size = 0, hirc_size = 0, stmg_size = 0;
    while (pos + 8 <= size) {
        const uint8_t *tag = data + pos;
        uint32_t csz = rd32(data + pos + 4);
        size_t body = pos + 8;
        if (csz > size - body) { AKLOGE("bank: chunk %.4s past the end", (const char *)tag); return -1; }
        if (pos == 0 && memcmp(tag, "BKHD", 4)) { AKLOGE("bank: no BKHD"); return -1; }
        if (!memcmp(tag, "BKHD", 4) && csz >= 8) { b->version = rd32(data + body); b->id = rd32(data + body + 4); }
        else if (!memcmp(tag, "DIDX", 4)) { didx = data + body; didx_size = csz; }
        else if (!memcmp(tag, "DATA", 4)) { dat = data + body; dat_size = csz; }
        else if (!memcmp(tag, "HIRC", 4)) { hirc = data + body; hirc_size = csz; }
        else if (!memcmp(tag, "STMG", 4)) { stmg = data + body; stmg_size = csz; }
        pos = body + csz;
    }
    if (b->version != 128) AKLOGW("bank %u: version %u (the stand-in reads 128 = Wwise 2017.2)", b->id, b->version);

    /* media */
    if (didx && dat) {
        uint32_t nm = didx_size / 12;
        b->media = (ak_media *)arena_alloc(b, (nm ? nm : 1) * sizeof(ak_media));
        int bad = 0;
        for (uint32_t i = 0; i < nm; i++) {
            const uint8_t *e = didx + i * 12;
            uint32_t id = rd32(e), off = rd32(e + 4), sz = rd32(e + 8);
            ak_media *m = &b->media[b->nmedia];
            m->id = id;
            if ((uint64_t)off + sz > dat_size) { bad++; continue; }
            m->wem = dat + off;
            m->wem_size = sz;
            /* the WEM header is read when the media first plays (ak_media_prepare): no page of
             * the 177 MB mapping is touched at load time but the index's */
            b->nmedia++;
        }
        if (bad) AKLOGW("bank %u: %d media unreadable", b->id, bad);
    }

    if (stmg) {
        rd r = { stmg, stmg_size, 0, 0 };
        parse_stmg(b, &r);
        if (r.err) AKLOGW("bank %u: STMG read error", b->id);
    }

    if (hirc) {
        rd r = { hirc, hirc_size, 0, 0 };
        uint32_t n = count(&r, u32(&r), 9);
        /* first pass: count by kind */
        size_t p0 = r.p;
        int nn = 0, na = 0, ne = 0, nb = 0, nat = 0, ns = 0;
        for (uint32_t i = 0; i < n && !r.err; i++) {
            uint8_t t = u8(&r);
            uint32_t sz = u32(&r);
            skip(&r, sz);
            switch (t) {
            case HT_SOUND: case HT_RANSEQ: case HT_SWITCH: case HT_MIXER: case HT_LAYER: case HT_SEGMENT:
            case HT_TRACK: case HT_MSWITCH: case HT_PLAYLIST: nn++; break;
            case HT_ACTION: na++; break;
            case HT_EVENT: ne++; break;
            case HT_BUS: case HT_AUXBUS: nb++; break;
            case HT_ATTENUATION: nat++; break;
            case HT_STATE: ns++; break;
            }
        }
        if (r.err) { AKLOGE("bank %u: HIRC truncated", b->id); return -1; }
        b->nodes = (ak_node *)arena_alloc(b, (nn + 1) * sizeof(ak_node));
        b->actions = (ak_action *)arena_alloc(b, (na + 1) * sizeof(ak_action));
        b->events = (ak_event *)arena_alloc(b, (ne + 1) * sizeof(ak_event));
        b->buses = (ak_busobj *)arena_alloc(b, (nb + 1) * sizeof(ak_busobj));
        b->atts = (ak_attenuation *)arena_alloc(b, (nat + 1) * sizeof(ak_attenuation));
        b->stateobjs = (ak_stateobj *)arena_alloc(b, (ns + 1) * sizeof(ak_stateobj));
        r.p = p0;
        for (uint32_t i = 0; i < n; i++) {
            uint8_t t = u8(&r);
            uint32_t sz = u32(&r);
            const uint8_t *body = take(&r, sz);
            if (!body || sz < 4) break;
            uint32_t id = rd32(body);
            rd o = { body + 4, sz - 4, 0, 0 };
            int err = 0;
            b->hirc_objects++;
            switch (t) {
            case HT_SOUND: case HT_RANSEQ: case HT_SWITCH: case HT_MIXER: case HT_LAYER: case HT_SEGMENT:
            case HT_TRACK: case HT_MSWITCH: case HT_PLAYLIST: {
                ak_node *x = &b->nodes[b->nnodes];
                memset(x, 0, sizeof *x);
                x->id = id;
                err = parse_node(b, t, &o, x);
                if (!err && left(&o)) err = 1;
                if (!err) b->nnodes++;
                break;
            }
            case HT_ACTION: {
                ak_action *x = &b->actions[b->nactions];
                memset(x, 0, sizeof *x);
                x->id = id;
                err = parse_action(b, &o, x);
                if (!err && left(&o)) err = 1;
                if (!err) b->nactions++;
                break;
            }
            case HT_EVENT: {
                ak_event *x = &b->events[b->nevents];
                x->id = id;
                uint32_t k = var(&o);
                x->actions = ids(b, &o, k);
                x->nactions = x->actions ? (int)k : 0;
                err = o.err || left(&o);
                if (!err) b->nevents++;
                break;
            }
            case HT_BUS: case HT_AUXBUS: {
                ak_busobj *x = &b->buses[b->nbuses];
                memset(x, 0, sizeof *x);
                x->id = id;
                err = parse_bus(b, &o, x);
                if (!err && left(&o)) err = 1;
                if (!err) b->nbuses++;
                break;
            }
            case HT_ATTENUATION: {
                ak_attenuation *x = &b->atts[b->natts];
                memset(x, 0, sizeof *x);
                x->id = id;
                err = parse_attenuation(b, &o, x);
                if (!err && left(&o)) err = 1;
                if (!err) b->natts++;
                break;
            }
            case HT_STATE: {
                ak_stateobj *x = &b->stateobjs[b->nstateobjs];
                x->id = id;
                x->vol = x->pitch = 0;
                uint16_t np = u16(&o);
                uint16_t pid[64];
                for (int k = 0; k < np; k++) { uint16_t v = u16(&o); if (k < 64) pid[k] = v; }
                for (int k = 0; k < np; k++) {
                    float v = f32(&o);
                    if (k < 64) {
                        if (pid[k] == 0 || pid[k] == 5 || pid[k] == 7) x->vol += v;
                        else if (pid[k] == 2) x->pitch += v;
                    }
                }
                err = o.err || left(&o);
                if (!err) b->nstateobjs++;
                break;
            }
            default:
                b->hirc_skipped++;
                break;
            }
            if (err) {
                b->hirc_errors++;
                AKLOGD("bank %u: HIRC object %u (type %d, %u bytes) does not read", b->id, id, t, sz);
            }
        }
    }
    return 0;
}

void ak_bank_free(ak_bank *b)
{
    arena_free(b);
}
