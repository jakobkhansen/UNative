/* The stand-in's sound engine. See engine.h.
 *
 * The playback model (voices with a chain of nodes for gain and pitch, continuous containers as
 * sequences, music players walking a switch's decision tree and a playlist's item tree and
 * lining segments up by their entry / exit cues) follows the design of portmaster-unity-toolkit's
 * runtime/host/wwplay.c (MIT, Copyright (c) 2026 wild1walker); this is a separate implementation
 * reading the banks directly, in float, with 3D attenuation / panning and beat-synced music
 * transitions. */
#include "engine.h"
#include "bank.h"
#include "decode.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* ================================================================ id maps */
typedef struct { uint32_t *k; void **v; uint32_t cap, n; } imap;

static void *imap_get(const imap *m, uint32_t k)
{
    if (!m->cap || !k) return NULL;
    uint32_t mask = m->cap - 1, i = (k * 2654435761u) & mask;
    for (;;) {
        if (m->k[i] == k) return m->v[i];
        if (!m->k[i]) return NULL;
        i = (i + 1) & mask;
    }
}
static void imap_grow(imap *m);
static void imap_put(imap *m, uint32_t k, void *v)   /* the first value of a key stays */
{
    if (!k) return;
    if ((m->n + 1) * 2 > m->cap) imap_grow(m);
    uint32_t mask = m->cap - 1, i = (k * 2654435761u) & mask;
    for (;;) {
        if (m->k[i] == k) return;
        if (!m->k[i]) { m->k[i] = k; m->v[i] = v; m->n++; return; }
        i = (i + 1) & mask;
    }
}
static void imap_grow(imap *m)
{
    imap o = *m;
    m->cap = o.cap ? o.cap * 2 : 64;
    m->k = (uint32_t *)calloc(m->cap, sizeof *m->k);
    m->v = (void **)calloc(m->cap, sizeof *m->v);
    m->n = 0;
    for (uint32_t i = 0; i < o.cap; i++) if (o.k[i]) imap_put(m, o.k[i], o.v[i]);
    free(o.k);
    free(o.v);
}
static void imap_free(imap *m) { free(m->k); free(m->v); memset(m, 0, sizeof *m); }

/* ================================================================ state */
#define MAXCHAIN 24
#define DECBUF 512
#define BLOCK 256

typedef struct gobj {
    uint64_t id;
    float pos[3], front[3], top[3];
    int has_pos, registered, refs;
    float scaling;
    int nsw, csw;
    uint32_t *sw_group, *sw_val;
    int nrt, crt;
    uint32_t *rt_id;
    float *rt_val;
    int nlisteners;            /* -1: the default listeners */
    uint64_t listeners[4];
    struct gobj *next;
} gobj;

typedef struct play_t {
    uint32_t id, event;
    uint64_t obj;
    uint32_t flags;
    void *cookie;
    int refs;
    int cancelled;             /* no callback any more */
    struct play_t *next;
} play_t;

struct seq_t;
struct mus_t;

typedef struct voice {
    int used;
    uint32_t serial;
    play_t *play;
    uint64_t obj;
    ak_node *node;             /* the sound or the music track */
    ak_media *media;
    ak_decoder dec;
    int nchain;
    ak_node *chain[MAXCHAIN];
    uint32_t bus;
    float base_db, base_cents; /* static + random parts */
    int loops;                 /* plays left: 0 forever */
    int clip;                  /* a music clip: plays `budget` frames, looping its media */
    int64_t budget;
    int64_t delay;             /* output frames before it starts */
    int buf_n;                 /* valid frames after index 0 */
    double pos;                /* read position in buf (frames) */
    int src_ended;
    /* gain state */
    float gl, gr;              /* the gains applied at the end of the last block */
    int have_gain;
    float fade, fade_rate;     /* fade multiplier and its change per frame */
    int stopping, paused, pause_pending;
    float pause_fade;
    float lpf_state[2], lpf_coef;
    /* 3D */
    int is3d;
    struct ak_attenuation *att;
    struct seq_t *seq;
    struct mus_t *mus;
    /* last (voice_new copies what precedes it): the decoded source frames, buf[c][0] the last
     * frame of the previous fill */
    float buf[2][DECBUF + 1];
} voice;

typedef struct seq_t {        /* a continuous random / sequence container playing */
    int used;
    ak_node *node;
    play_t *play;
    uint64_t obj;
    int left, pos, active;
    int advance;               /* the current child ended */
    int64_t next_at;           /* trigger rate / delay: when the next child starts (-1: when the current ends) */
    int stopped;
    struct mus_t *mus;
} seq_t;

typedef struct ist_t { int active, left, pos, cur, step, nhist; int hist[8]; } ist_t;

typedef struct mus_t {
    int used, ended, paused;
    play_t *play;
    uint64_t obj;
    ak_node *root;             /* the node the event played */
    ak_node *target;           /* the playlist or segment the root resolves to now */
    ist_t *ist;                /* item states of target's playlist */
    int nist;
    int lone;                  /* a lone segment target was played */
    ak_node *seg;              /* the segment playing */
    int64_t seg_origin;        /* clock frame of the segment's time 0 */
    ak_node *nseg;             /* the next segment */
    int64_t next_origin;       /* where it starts (its time 0) */
    double next_offset_ms;     /* start into the next segment (same-time transitions) */
    float fade_in_ms;
    int nvoices;
    int pending_switch;        /* a target change waiting for its sync point */
    int64_t switch_at;
    float switch_fade_out, switch_fade_in;
    uint8_t switch_entry_type;
    ak_node *switch_trans_seg;
} mus_t;

typedef struct pend_t {       /* a delayed action */
    int used;
    int64_t at;
    ak_action *a;
    play_t *play;
    uint64_t obj;
} pend_t;

typedef struct bus_rt {
    ak_busobj *b;
    float extra_db;            /* SetBusVolume */
    float lpf;                 /* SetLPF on the bus */
    unsigned gen;
    float gain_db, pitch;
    int busy;
} bus_rt;

typedef struct node_rt {       /* run-time values set by actions, per node (global) */
    uint32_t id;
    float extra_db, extra_cents, extra_lpf;
    int muted;
} node_rt;

static struct {
    int init;
    ak_mutex lock;
    int rate;
    int suspended;
    int64_t clock;             /* output frames mixed */
    uint32_t rng;
    uint32_t next_playing, serial;
    unsigned gen;
    int panning_rule;
    int max_voices;
    /* banks */
    int nbanks;
    ak_bank *banks[32];
    imap nodes, actions, events, buses, atts, media, stateobjs, node_rts;
    /* syncs */
    int nstates, cstates;
    uint32_t *st_group, *st_val;
    int nrtpc, crtpc;
    uint32_t *rt_id;
    float *rt_val;
    int glide_frames;
    int64_t glide_end;
    /* objects */
    gobj *objs[256];           /* hash buckets */
    uint64_t def_listeners[8];
    int ndef_listeners;
    /* run time */
    play_t *plays;
    voice *v;
    int nvoices_alloc;
    seq_t seq[96];
    mus_t mus[24];
    pend_t pend[512];
    eng_stats st;
    float mixL[BLOCK], mixR[BLOCK];
    float lim_gain;
} G;

static uint32_t rnd(void)
{
    G.rng ^= G.rng << 13;
    G.rng ^= G.rng >> 17;
    G.rng ^= G.rng << 5;
    return G.rng;
}
static float frand(void) { return (rnd() >> 8) * (1.0f / 16777216.0f); }
static float rrange(float lo, float hi) { return lo == hi ? lo : lo + (hi - lo) * frand(); }
static float db2lin(float db) { return db <= -96.0f ? 0.0f : powf(10.0f, db / 20.0f); }
static int64_t ms2f(double ms) { return ms <= 0 ? 0 : (int64_t)(ms * G.rate / 1000.0 + 0.5); }

void eng_lock(void) { ak_mutex_lock(&G.lock); }
void eng_unlock(void) { ak_mutex_unlock(&G.lock); }
int eng_is_init(void) { return G.init; }
int eng_out_rate(void) { return G.rate; }

/* ================================================================ curves */
static float shape(float t, uint32_t interp)
{
    switch (interp) {
    case 0: return 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t);   /* Log3 */
    case 1: return sinf(t * (float)M_PI / 2);                      /* Sine */
    case 2: return 1.0f - powf(1.0f - t, 1.41f);                   /* Log1 */
    case 3: return t < 0.5f ? 0.5f * (1.0f - (1 - 2 * t) * (1 - 2 * t)) : 0.5f + 0.5f * (2 * t - 1) * (2 * t - 1); /* InvSCurve */
    case 5: return t * t * (3 - 2 * t);                            /* SCurve */
    case 6: return powf(t, 1.41f);                                 /* Exp1 */
    case 7: return 1.0f - cosf(t * (float)M_PI / 2);               /* SineRecip */
    case 8: return t * t * t;                                      /* Exp3 */
    case 9: return 0.0f;                                           /* Constant */
    default: return t;                                             /* Linear */
    }
}

static float curve_eval(const ak_curve_pt *p, int n, float x)
{
    if (n <= 0) return 0;
    if (x <= p[0].x) return p[0].y;
    for (int i = 1; i < n; i++)
        if (x <= p[i].x) {
            float dx = p[i].x - p[i - 1].x;
            if (dx <= 0) return p[i].y;
            float t = (x - p[i - 1].x) / dx;
            return p[i - 1].y + (p[i].y - p[i - 1].y) * shape(t, p[i - 1].interp);
        }
    return p[n - 1].y;
}

/* a curve's y in dB (volume) given its scaling: 2 = dB scaling, stored as a linear amount - 1 */
static float curve_db(float y, int scaling)
{
    if (scaling == 2) {
        float lin = y + 1.0f;
        return lin <= 0.0000159f ? -96.0f : 20.0f * log10f(lin);
    }
    return y;
}

/* ================================================================ game objects, syncs */
static gobj *obj_find(uint64_t id)
{
    for (gobj *o = G.objs[(id ^ (id >> 17)) & 255]; o; o = o->next)
        if (o->id == id) return o;
    return NULL;
}
static gobj *obj_get(uint64_t id)
{
    gobj *o = obj_find(id);
    if (o) return o;
    o = (gobj *)calloc(1, sizeof *o);
    if (!o) return NULL;
    o->id = id;
    o->scaling = 1.0f;
    o->nlisteners = -1;
    o->front[2] = 1;
    o->top[1] = 1;
    uint32_t h = (uint32_t)((id ^ (id >> 17)) & 255);
    o->next = G.objs[h];
    G.objs[h] = o;
    return o;
}
/* an object the game addresses through the API: kept until UnregisterGameObj (as when registered) */
static gobj *obj_api(uint64_t id)
{
    gobj *o = obj_get(id);
    if (o) o->registered = 1;
    return o;
}

static void obj_free(gobj *o)
{
    uint32_t h = (uint32_t)((o->id ^ (o->id >> 17)) & 255);
    for (gobj **pp = &G.objs[h]; *pp; pp = &(*pp)->next)
        if (*pp == o) { *pp = o->next; break; }
    free(o->sw_group);
    free(o->sw_val);
    free(o->rt_id);
    free(o->rt_val);
    free(o);
}
static void obj_release(uint64_t id)  /* a voice / player on it ended */
{
    gobj *o = obj_find(id);
    if (o && --o->refs <= 0 && !o->registered) obj_free(o);
}
static void obj_ref(uint64_t id)
{
    gobj *o = obj_get(id);
    if (o) o->refs++;
}

static uint32_t state_get(uint32_t group)
{
    for (int i = 0; i < G.nstates; i++) if (G.st_group[i] == group) return G.st_val[i];
    return 0;
}

static uint32_t switch_get(uint32_t group, uint64_t obj)
{
    gobj *o = obj_find(obj);
    if (o) for (int i = 0; i < o->nsw; i++) if (o->sw_group[i] == group) return o->sw_val[i];
    return 0;
}

static float rtpc_default(uint32_t id, int *found)
{
    for (int b = 0; b < G.nbanks; b++)
        for (int i = 0; i < G.banks[b]->nrtpcdef; i++)
            if (G.banks[b]->rtpcdef_id[i] == id) { if (found) *found = 1; return G.banks[b]->rtpcdef_val[i]; }
    if (found) *found = 0;
    return 0;
}

static float rtpc_get(uint32_t id, uint64_t obj)
{
    gobj *o = obj != AK_INVALID_GAME_OBJECT ? obj_find(obj) : NULL;
    if (o) for (int i = 0; i < o->nrt; i++) if (o->rt_id[i] == id) return o->rt_val[i];
    for (int i = 0; i < G.nrtpc; i++) if (G.rt_id[i] == id) return G.rt_val[i];
    return rtpc_default(id, NULL);
}

/* ================================================================ banks */
static void bank_register(ak_bank *b)
{
    for (int i = 0; i < b->nnodes; i++) imap_put(&G.nodes, b->nodes[i].id, &b->nodes[i]);
    for (int i = 0; i < b->nactions; i++) imap_put(&G.actions, b->actions[i].id, &b->actions[i]);
    for (int i = 0; i < b->nevents; i++) imap_put(&G.events, b->events[i].id, &b->events[i]);
    for (int i = 0; i < b->natts; i++) imap_put(&G.atts, b->atts[i].id, &b->atts[i]);
    for (int i = 0; i < b->nmedia; i++) imap_put(&G.media, b->media[i].id, &b->media[i]);
    for (int i = 0; i < b->nstateobjs; i++) imap_put(&G.stateobjs, b->stateobjs[i].id, &b->stateobjs[i]);
    for (int i = 0; i < b->nbuses; i++) {
        if (imap_get(&G.buses, b->buses[i].id)) continue;
        bus_rt *r = (bus_rt *)calloc(1, sizeof *r);
        r->b = &b->buses[i];
        imap_put(&G.buses, b->buses[i].id, r);
    }
}

/* the state offsets of every loaded node and bus, from the State objects (any bank) */
static void resolve_states(void)
{
    for (int bi = 0; bi < G.nbanks; bi++) {
        ak_bank *b = G.banks[bi];
        for (int i = 0; i < b->nnodes + b->nbuses; i++) {
            int n = i < b->nnodes ? b->nodes[i].nstates : b->buses[i - b->nnodes].nstates;
            ak_nstate *s = i < b->nnodes ? b->nodes[i].states : b->buses[i - b->nnodes].states;
            for (int k = 0; k < n; k++) {
                ak_stateobj *so = (ak_stateobj *)imap_get(&G.stateobjs, s[k].obj);
                s[k].vol = so ? so->vol : 0;
                s[k].pitch = so ? so->pitch : 0;
            }
        }
    }
}

static void rebuild_maps(void)
{
    imap_free(&G.nodes);
    imap_free(&G.actions);
    imap_free(&G.events);
    imap_free(&G.atts);
    imap_free(&G.media);
    imap_free(&G.stateobjs);
    /* buses keep their run-time values; drop the ones whose bank went */
    imap old = G.buses;
    memset(&G.buses, 0, sizeof G.buses);
    for (int i = 0; i < G.nbanks; i++) bank_register(G.banks[i]);
    for (uint32_t i = 0; i < old.cap; i++) {
        if (!old.k[i]) continue;
        bus_rt *o = (bus_rt *)old.v[i];
        bus_rt *n = (bus_rt *)imap_get(&G.buses, old.k[i]);
        if (n && n != o) { n->extra_db = o->extra_db; n->lpf = o->lpf; }
        if (n != o) free(o);
    }
    imap_free(&old);
    resolve_states();
}

static void stop_everything_now(void);
static void scope_clear(void);

static int bank_add(ak_bank *b, uint32_t *out_id)
{
    for (int i = 0; i < G.nbanks; i++)
        if (G.banks[i]->id == b->id) {
            if (out_id) *out_id = b->id;
            return AK_BankAlreadyLoaded;
        }
    if (G.nbanks >= 32) return AK_Fail;
    G.banks[G.nbanks++] = b;
    bank_register(b);
    resolve_states();
    if (out_id) *out_id = b->id;
    AKLOGI("bank %s (%u) loaded: %d media, %d nodes, %d events, %d actions, %d buses; %d HIRC objects, %d unreadable",
           b->name, b->id, b->nmedia, b->nnodes, b->nevents, b->nactions, b->nbuses, b->hirc_objects, b->hirc_errors);
    return AK_Success;
}

int eng_load_bank_file(const char *path, uint32_t *out_id)
{
    ak_bank *b = (ak_bank *)calloc(1, sizeof *b);
    if (!b) return AK_Fail;
    if (ak_map_file(path, &b->map) != 0) { free(b); return AK_FileNotFound; }
    const char *base = strrchr(path, '/');
    const char *base2 = strrchr(path, '\\');
    if (base2 > base) base = base2;
    snprintf(b->name, sizeof b->name, "%s", base ? base + 1 : path);
    /* parse outside the lock: the bank is not visible yet */
    if (ak_bank_parse(b, b->map.data, b->map.size) != 0) {
        ak_bank_free(b);
        ak_unmap_file(&b->map);
        free(b);
        return AK_BankReadError;
    }
    eng_lock();
    int r = bank_add(b, out_id);
    eng_unlock();
    if (r != AK_Success) {
        ak_bank_free(b);
        ak_unmap_file(&b->map);
        free(b);
        if (r == AK_BankAlreadyLoaded) return AK_Success; /* Wwise reports success for a loaded bank */
    }
    return r;
}

int eng_load_bank_memory(const void *data, uint32_t size, int copy, uint32_t *out_id)
{
    ak_bank *b = (ak_bank *)calloc(1, sizeof *b);
    if (!b) return AK_Fail;
    const uint8_t *p = (const uint8_t *)data;
    if (copy) {
        b->owned = (uint8_t *)malloc(size);
        if (!b->owned) { free(b); return AK_Fail; }
        memcpy(b->owned, data, size);
        p = b->owned;
    }
    snprintf(b->name, sizeof b->name, "(memory)");
    if (ak_bank_parse(b, p, size) != 0) {
        ak_bank_free(b);
        free(b->owned);
        free(b);
        return AK_BankReadError;
    }
    eng_lock();
    int r = bank_add(b, out_id);
    eng_unlock();
    if (r != AK_Success) {
        ak_bank_free(b);
        free(b->owned);
        free(b);
        if (r == AK_BankAlreadyLoaded) return AK_Success;
    }
    return r;
}

int eng_bank_loaded(uint32_t id)
{
    for (int i = 0; i < G.nbanks; i++) if (G.banks[i]->id == id) return 1;
    return 0;
}

static void bank_destroy(ak_bank *b)
{
    for (int i = 0; i < b->nmedia; i++) ak_media_release(&b->media[i]);
    ak_bank_free(b);
    ak_unmap_file(&b->map);
    free(b->owned);
    free(b);
}

int eng_unload_bank(uint32_t id)
{
    eng_lock();
    int k = -1;
    for (int i = 0; i < G.nbanks; i++) if (G.banks[i]->id == id) k = i;
    if (k < 0) { eng_unlock(); return AK_IDNotFound; }
    /* what plays may use the bank's objects and media: stop it all (the game never unloads) */
    stop_everything_now();
    scope_clear();
    ak_bank *b = G.banks[k];
    memmove(G.banks + k, G.banks + k + 1, (G.nbanks - k - 1) * sizeof *G.banks);
    G.nbanks--;
    rebuild_maps();
    eng_unlock();
    bank_destroy(b);
    return AK_Success;
}

int eng_clear_banks(void)
{
    eng_lock();
    stop_everything_now();
    scope_clear();
    int n = G.nbanks;
    ak_bank *bs[32];
    memcpy(bs, G.banks, n * sizeof *bs);
    G.nbanks = 0;
    rebuild_maps();
    eng_unlock();
    for (int i = 0; i < n; i++) bank_destroy(bs[i]);
    return AK_Success;
}

/* ================================================================ playing instances */
static play_t *play_find(uint32_t id)
{
    for (play_t *p = G.plays; p; p = p->next) if (p->id == id) return p;
    return NULL;
}

static void play_ref(play_t *p, int d)
{
    if (!p) return;
    p->refs += d;
    if (p->refs > 0) return;
    for (play_t **pp = &G.plays; *pp; pp = &(*pp)->next)
        if (*pp == p) { *pp = p->next; break; }
    if ((p->flags & AK_EndOfEvent) && !p->cancelled) cb_post_end_of_event(p->cookie, p->obj, p->id, p->event);
    obj_release(p->obj);
    free(p);
}

uint32_t eng_playing_count(void)
{
    uint32_t n = 0;
    eng_lock();
    for (play_t *p = G.plays; p; p = p->next) n++;
    eng_unlock();
    return n;
}

int eng_is_playing_id(uint32_t pid)
{
    eng_lock();
    int r = play_find(pid) != NULL;
    eng_unlock();
    return r;
}

void eng_cancel_callbacks_cookie(void *cookie)
{
    eng_lock();
    for (play_t *p = G.plays; p; p = p->next) if (p->cookie == cookie) p->cancelled = 1;
    eng_unlock();
}

void eng_cancel_callbacks_playing(uint32_t pid)
{
    eng_lock();
    for (play_t *p = G.plays; p; p = p->next) if (p->id == pid) p->cancelled = 1;
    eng_unlock();
}

/* ================================================================ node helpers */
static ak_node *node_get(uint32_t id) { return (ak_node *)imap_get(&G.nodes, id); }

static node_rt *node_rt_get(uint32_t id, int create)
{
    node_rt *r = (node_rt *)imap_get(&G.node_rts, id);
    if (!r && create) {
        r = (node_rt *)calloc(1, sizeof *r);
        r->id = id;
        imap_put(&G.node_rts, id, r);
    }
    return r;
}

static int is_under(ak_node *n, ak_node *target)
{
    for (int d = 0; n && d < 64; d++) {
        if (n == target) return 1;
        ak_node *p = n->parent ? node_get(n->parent) : NULL;
        n = p == n ? NULL : p;
    }
    return 0;
}

static int in_chain(const voice *v, const ak_node *n)
{
    for (int i = 0; i < v->nchain; i++) if (v->chain[i] == n) return 1;
    return 0;
}

static float state_offset(const ak_nstate *s, int n, int pitch)
{
    float x = 0;
    for (int i = 0; i < n; i++)
        if (state_get(s[i].group) == s[i].state) x += pitch ? s[i].pitch : s[i].vol;
    return x;
}

/* the RTPC contributions (dB or cents) of a node's or bus's curves for an object */
static void rtpc_contrib(const ak_rtpc *r, int n, uint64_t obj, float *db, float *cents, float *lpf)
{
    for (int i = 0; i < n; i++) {
        if (r[i].kind != 0 || !r[i].npts) continue;
        float y = curve_eval(r[i].pts, r[i].npts, rtpc_get(r[i].rtpc_id, obj));
        switch (r[i].param) {
        case 0: case 5: case 7: *db += curve_db(y, r[i].scaling); break;
        case 2: *cents += y; break;
        case 3: if (lpf) *lpf += y; break;
        }
    }
}

static bus_rt *bus_get(uint32_t id) { return (bus_rt *)imap_get(&G.buses, id); }

/* a bus's gain (dB) and pitch, its parents' included; computed once per mix block */
static void bus_eval(bus_rt *r, int depth)
{
    if (r->gen == G.gen || depth > 32) return;
    r->gen = G.gen;
    float db = r->b->vol + r->extra_db + state_offset(r->b->states, r->b->nstates, 0);
    float cents = r->b->pitch + state_offset(r->b->states, r->b->nstates, 1);
    rtpc_contrib(r->b->rtpcs, r->b->nrtpcs, AK_INVALID_GAME_OBJECT, &db, &cents, NULL);
    bus_rt *p = r->b->parent && r->b->parent != r->b->id ? bus_get(r->b->parent) : NULL;
    if (p) {
        bus_eval(p, depth + 1);
        db += p->gain_db;
        cents += p->pitch;
    }
    r->gain_db = db;
    r->pitch = cents;
}

/* ================================================================ voices */
static void seq_child_done(seq_t *s);

static void voice_free(voice *v)
{
    if (!v->used) return;
    ak_dec_close(&v->dec);
    v->used = 0;
    G.st.voices_now--;
    if (!v->stopping) for (int i = 0; i < v->nchain; i++) v->chain[i]->active--;
    if (v->seq && v->seq->used && --v->seq->active <= 0) seq_child_done(v->seq);
    if (v->mus && v->mus->used) v->mus->nvoices--;
    obj_release(v->obj);
    play_ref(v->play, -1);
}

#define MIN_FADE_MS 8.0f

static void voice_stop(voice *v, float fade_ms)
{
    if (!v->used) return;
    if (v->delay > 0 || (v->paused && v->pause_fade <= 0)) { voice_free(v); return; } /* not heard: gone at once */
    if (!v->stopping) {
        v->stopping = 1;
        for (int i = 0; i < v->nchain; i++) v->chain[i]->active--;
    }
    if (fade_ms < MIN_FADE_MS) fade_ms = MIN_FADE_MS;
    float r = -1.0f / (float)ms2f(fade_ms);   /* full scale to silence over fade_ms */
    if (v->fade_rate >= 0 || r < v->fade_rate) v->fade_rate = r;
}

static float voice_target_gain_db(voice *v, float *cents_out, float *lpf_out);

/* a voice of a sound (n) or of a music track (n) playing a clip's media from frame `from` for
 * `budget` source frames */
typedef struct ctx_t {
    play_t *play;
    uint64_t obj;
    float fade_ms;
    int64_t delay;             /* output frames */
    seq_t *seq;
    mus_t *mus;
} ctx_t;

static voice *voice_new(ak_node *n, uint32_t media_id, uint32_t from, int64_t budget, const ctx_t *c)
{
    ak_media *m = (ak_media *)imap_get(&G.media, media_id ? media_id : n->media_id);
    if (!m || ak_media_prepare(m) != 0) return NULL;
    ak_prefetch(m->data, m->data_size);
    voice tmp;
    memset(&tmp, 0, offsetof(voice, buf));
    tmp.node = n;
    tmp.media = m;
    int busset = 0, posset = 0;
    for (ak_node *k = n; k && tmp.nchain < MAXCHAIN;) {
        tmp.chain[tmp.nchain++] = k;
        tmp.base_db += k->vol + rrange(k->rv_lo, k->rv_hi);
        tmp.base_cents += k->pitch + rrange(k->rp_lo, k->rp_hi);
        if (!busset && k->bus) { tmp.bus = k->bus; busset = 1; }
        if (!posset && k->pos_override) {
            posset = 1;
            if (k->pos_3d == 1) {
                tmp.is3d = 1;
                tmp.att = (ak_attenuation *)imap_get(&G.atts, k->attenuation);
            }
        }
        ak_node *p = k->parent ? node_get(k->parent) : NULL;
        k = p == k ? NULL : p;
    }
    /* playback limits (per game object, or global when the node says so): at the limit the oldest
     * instance under that node goes, or the new one does not play */
    for (int i = 0; i < tmp.nchain; i++) {
        ak_node *x = tmp.chain[i];
        if (!x->limit || (!(x->adv_bits & 8) && x->parent)) continue;
        int global = (x->adv_bits & 4) != 0, cnt = 0;
        voice *old = NULL;
        for (int k = 0; k < G.nvoices_alloc; k++) {
            voice *w = &G.v[k];
            if (!w->used || w->stopping || !in_chain(w, x) || (!global && w->obj != c->obj)) continue;
            cnt++;
            if (!old || w->serial < old->serial) old = w;
        }
        if (cnt < x->limit) continue;
        if (x->kill_newest) { G.st.voices_dropped++; return NULL; }
        if (old) voice_stop(old, 0);
    }
    /* the voice cap: the quietest (the oldest of equals) goes, or this one */
    voice *v = NULL;
    for (int i = 0; i < G.nvoices_alloc && i < G.max_voices; i++) if (!G.v[i].used) { v = &G.v[i]; break; }
    if (!v) {
        voice *q = NULL;
        float gq = 0;
        for (int i = 0; i < G.nvoices_alloc && i < G.max_voices; i++) {
            voice *x = &G.v[i];
            float gx = x->stopping ? 0 : x->have_gain ? (x->gl + x->gr) * x->fade : 1.0f;
            if (!q || gx < gq || (gx == gq && x->serial < q->serial)) { q = x; gq = gx; }
        }
        G.st.voices_dropped++;
        if (!q) return NULL;
        voice_free(q);
        v = q;
    }
    memcpy(v, &tmp, offsetof(voice, buf));
    if (ak_dec_open(&v->dec, m, 0) != 0) { G.st.decode_errors++; memset(v, 0, offsetof(voice, buf)); return NULL; }
    v->used = 1;
    v->serial = ++G.serial;
    v->play = c->play;
    v->obj = c->obj;
    v->clip = media_id != 0;
    v->loops = v->clip ? 0 : n->loop;
    v->budget = v->clip ? budget : -1;
    float chain_delay = 0;   /* initial delays add up along the hierarchy */
    for (int i = 0; !v->clip && i < v->nchain; i++) chain_delay += v->chain[i]->delay_ms;
    v->delay = c->delay + ms2f(chain_delay);
    v->seq = c->seq;
    v->mus = c->mus;
    v->fade = c->fade_ms > 0 ? 0.0f : 1.0f;
    v->fade_rate = c->fade_ms > 0 ? 1.0f / (float)ms2f(c->fade_ms) : 0.0f;
    v->buf_n = 0;
    v->pos = 1.0;
    v->buf[0][0] = v->buf[1][0] = 0;
    if (from) ak_dec_seek(&v->dec, from % m->samples);
    for (int i = 0; i < v->nchain; i++) v->chain[i]->active++;
    if (v->seq) v->seq->active++;
    if (v->mus) v->mus->nvoices++;
    obj_ref(v->obj);
    play_ref(v->play, 1);
    G.st.voices_now++;
    if (G.st.voices_now > G.st.voices_peak) G.st.voices_peak = G.st.voices_now;
    G.st.voices_started++;
    return v;
}

/* refills buf: keeps the last frame at index 0; returns 0 at the sound's end */
static int voice_refill(voice *v)
{
    ak_media *m = v->media;
    int stereo = m->channels > 1;
    v->buf[0][0] = v->buf[0][v->buf_n];
    v->buf[1][0] = v->buf[1][v->buf_n];
    v->pos -= v->buf_n;
    int got = 0, empty = 0;
    uint32_t end = (!v->clip && v->loops != 1 && m->loop_end) ? m->loop_end : m->samples;
    while (got < DECBUF) {
        if (v->budget == 0) break;
        if (v->dec.pos >= end) {
            if (!v->clip && v->loops == 1) break;
            if (empty++ > 1) break;
            if (!v->clip && v->loops > 1) v->loops--;
            uint32_t to = (!v->clip && m->loop_end) ? m->loop_start : 0;
            if (ak_dec_seek(&v->dec, to) != 0) { G.st.decode_errors++; break; }
            end = (!v->clip && v->loops != 1 && m->loop_end) ? m->loop_end : m->samples;
            continue;
        }
        int want = DECBUF - got;
        if ((uint32_t)want > end - v->dec.pos) want = (int)(end - v->dec.pos);
        if (v->budget > 0 && want > v->budget) want = (int)v->budget;
        int k = ak_dec_read(&v->dec, v->buf[0] + 1 + got, stereo ? v->buf[1] + 1 + got : NULL, want);
        if (k < 0) { G.st.decode_errors++; break; }
        if (k == 0) { end = v->dec.pos; if (v->clip || v->loops != 1) continue; break; }
        empty = 0;
        got += k;
        if (v->budget > 0) v->budget -= k;
    }
    if (!stereo) memcpy(v->buf[1] + 1, v->buf[0] + 1, got * sizeof(float));
    v->buf_n = got;
    return got > 0;
}

/* the 3D gains: attenuation (dB) and a pan (-1 left .. 1 right) from the listener */
static void voice_3d(voice *v, float *att_db, float *pan)
{
    *att_db = 0;
    *pan = 0;
    gobj *o = obj_find(v->obj);
    if (!o || !o->has_pos) return;
    gobj *l = NULL;
    if (o->nlisteners > 0) l = obj_find(o->listeners[0]);
    for (int i = 0; !l && i < G.ndef_listeners; i++) {
        gobj *x = obj_find(G.def_listeners[i]);
        if (x && x->has_pos) l = x;
    }
    if (!l || !l->has_pos || l == o) return;
    float rel[3] = { o->pos[0] - l->pos[0], o->pos[1] - l->pos[1], o->pos[2] - l->pos[2] };
    float d = sqrtf(rel[0] * rel[0] + rel[1] * rel[1] + rel[2] * rel[2]);
    if (v->att) {
        float scale = o->scaling > 0 ? o->scaling : 1.0f;
        float dd = d / scale;
        if (v->att->curve_vol >= 0) {
            int ci = v->att->curve_vol;
            *att_db = curve_db(curve_eval(v->att->curves[ci].pts, v->att->curves[ci].npts, dd), v->att->curves[ci].scaling);
        }
    }
    if (d < 1e-4f) return;
    /* listener frame (left-handed, as Unity and Wwise): right = top x front */
    const float *f = l->front, *t = l->top;
    float right[3] = { t[1] * f[2] - t[2] * f[1], t[2] * f[0] - t[0] * f[2], t[0] * f[1] - t[1] * f[0] };
    float rn = sqrtf(right[0] * right[0] + right[1] * right[1] + right[2] * right[2]);
    if (rn < 1e-6f) return;
    float x = (rel[0] * right[0] + rel[1] * right[1] + rel[2] * right[2]) / rn;
    float fn = sqrtf(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
    float z = fn > 1e-6f ? (rel[0] * f[0] + rel[1] * f[1] + rel[2] * f[2]) / fn : 0;
    float az = atan2f(x, fabsf(z) > 1e-6f ? fabsf(z) : 1e-6f); /* -pi/2 .. pi/2, sources behind fold to the front */
    float span = G.panning_rule == 1 ? (float)M_PI / 2 : (float)M_PI / 6; /* headphones: +-90 deg, speakers: +-30 deg */
    float p = az / span;
    *pan = p < -1 ? -1 : p > 1 ? 1 : p;
}

static float voice_target_gain_db(voice *v, float *cents_out, float *lpf_out)
{
    float db = v->base_db, cents = v->base_cents, lpf = 0;
    for (int i = 0; i < v->nchain; i++) {
        ak_node *n = v->chain[i];
        if (n->nstates) { db += state_offset(n->states, n->nstates, 0); cents += state_offset(n->states, n->nstates, 1); }
        if (n->nrtpcs) rtpc_contrib(n->rtpcs, n->nrtpcs, v->obj, &db, &cents, &lpf);
        lpf += n->lpf;
        node_rt *r = node_rt_get(n->id, 0);
        if (r) { db += r->extra_db; cents += r->extra_cents; lpf += r->extra_lpf; if (r->muted) db = -200; }
    }
    bus_rt *b = v->bus ? bus_get(v->bus) : NULL;
    if (b) {
        bus_eval(b, 0);
        db += b->gain_db;
        cents += b->pitch;
        lpf += b->lpf;
    }
    *cents_out = cents;
    *lpf_out = lpf;
    return db;
}

/* mixes a voice into G.mixL/R over [0, n); returns 0 when it ended */
static int voice_mix(voice *v, int n)
{
    int start = 0;
    if (v->paused && !v->pause_pending) return 1;  /* paused: time stands still for it */
    if (v->delay >= n) { v->delay -= n; return 1; }
    if (v->delay > 0) { start = (int)v->delay; v->delay = 0; }
    float cents, lpf;
    float db = voice_target_gain_db(v, &cents, &lpf);
    float pan = 0;
    int stereo = v->media->channels > 1;
    if (v->is3d) {
        float att;
        voice_3d(v, &att, &pan);
        db += att;
    } else if (v->nchain) {
        /* 2D panning of the nearest node that sets one */
        for (int i = 0; i < v->nchain; i++) if (v->chain[i]->has_pan) { pan = v->chain[i]->pan_lr / 100.0f; break; }
    }
    float g = db2lin(db);
    if (g > 30.0f) g = 30.0f;
    float tl, tr;
    float a = (pan + 1.0f) * (float)M_PI / 4;
    if (stereo) {
        /* balance: the center leaves both channels as they are */
        tl = g * (pan > 0 ? cosf(a) * 1.41421356f : 1.0f);
        tr = g * (pan < 0 ? sinf(a) * 1.41421356f : 1.0f);
    } else {
        tl = g * cosf(a);
        tr = g * sinf(a);
    }
    /* a state change glides */
    if (!v->have_gain) {
        AKLOGD("voice %u: node %u media %u (%d ch %u Hz) bus %u: %.1f dB, %.0f cents, pan %.2f, 3D %d, lpf %.0f, delay %lld",
               v->serial, v->node->id, v->media->id, v->media->channels, v->media->rate, v->bus, db, cents, pan, v->is3d, lpf, (long long)v->delay);
        v->gl = tl; v->gr = tr; v->have_gain = 1;
    }
    else if (G.glide_end > G.clock) {
        float k = (float)n / (float)(G.glide_end - G.clock);
        if (k > 1) k = 1;
        tl = v->gl + (tl - v->gl) * k;
        tr = v->gr + (tr - v->gr) * k;
    }
    double step = (double)v->media->rate / G.rate * pow(2.0, cents / 1200.0);
    if (step > 8) step = 8;
    if (step < 0.01) step = 0.01;
    /* low-pass (Wwise's 0..100 LPF value) */
    float lc = 0;
    if (lpf > 0.5f) {
        float v100 = lpf > 100 ? 100 : lpf;
        float fc = 20000.0f * powf(0.0075f, v100 / 100.0f);
        lc = expf(-2.0f * (float)M_PI * fc / (float)G.rate);
    }
    float gl0 = v->gl, gr0 = v->gr;
    float dgl = (tl - gl0) / (n - start > 0 ? (n - start) : 1), dgr = (tr - gr0) / (n - start > 0 ? (n - start) : 1);
    if (v->paused && !v->pause_pending) {
        v->gl = tl;
        v->gr = tr;
        return 1;
    }
    float *oL = G.mixL, *oR = G.mixR;
    float fade = v->fade, frate = v->fade_rate;
    float pf = v->pause_pending ? v->pause_fade : 1.0f, prate = v->pause_pending ? -1.0f / (float)ms2f(30) : 0;
    int alive = 1;
    for (int i = start; i < n; i++) {
        while (v->pos >= v->buf_n) {
            if (v->src_ended || !voice_refill(v)) { v->src_ended = 1; alive = 0; break; }
        }
        if (!alive) break;
        int ip = (int)v->pos;
        float fr = (float)(v->pos - ip);
        float sl = v->buf[0][ip] + (v->buf[0][ip + 1] - v->buf[0][ip]) * fr;
        float sr = v->buf[1][ip] + (v->buf[1][ip + 1] - v->buf[1][ip]) * fr;
        if (lc > 0) {
            v->lpf_state[0] = sl + (v->lpf_state[0] - sl) * lc;
            v->lpf_state[1] = sr + (v->lpf_state[1] - sr) * lc;
            sl = v->lpf_state[0];
            sr = v->lpf_state[1];
        }
        float gl = gl0 * fade * pf, gr = gr0 * fade * pf;
        if (stereo) { oL[i] += sl * gl; oR[i] += sr * gr; }
        else { oL[i] += sl * gl; oR[i] += sl * gr; }
        gl0 += dgl;
        gr0 += dgr;
        if (frate != 0) {
            fade += frate;
            if (fade >= 1.0f) { fade = 1.0f; frate = 0; }
            if (fade <= 0.0f) { fade = 0; alive = v->stopping ? 0 : 1; frate = 0; if (!alive) break; }
        }
        if (prate != 0) { pf += prate; if (pf <= 0) { pf = 0; prate = 0; } }
        v->pos += step;
    }
    v->fade = fade;
    v->fade_rate = frate;
    v->gl = tl;
    v->gr = tr;
    if (v->pause_pending) {
        v->pause_fade = pf;
        if (pf <= 0) v->pause_pending = 0;
    }
    if (v->stopping && v->fade <= 0) alive = 0;
    return alive;
}

/* ================================================================ containers */
static int play_node(ak_node *n, const ctx_t *c, int depth);
static int play_id(uint32_t id, const ctx_t *c, int depth)
{
    ak_node *n = node_get(id);
    return n ? play_node(n, c, depth) : 0;
}

/* a weighted pick that avoids the last `avoid` picks (hist, newest first) */
static int pick_weighted(int n, const float *w, int avoid, int *hist, int *nhist)
{
    if (n <= 0) return -1;
    if (avoid > n - 1) avoid = n - 1;
    if (avoid > 8) avoid = 8;
    for (int pass = 0; pass < 2; pass++) {
        float total = 0;
        for (int i = 0; i < n; i++) {
            int skip = 0;
            for (int h = 0; !pass && h < *nhist && h < avoid; h++) skip |= hist[h] == i;
            if (!skip) total += w ? (w[i] > 0 ? w[i] : 0) : 1;
        }
        if (total <= 0) continue;
        float r = frand() * total;
        int k = -1;
        for (int i = 0; i < n; i++) {
            int skip = 0;
            for (int h = 0; !pass && h < *nhist && h < avoid; h++) skip |= hist[h] == i;
            float wi = w ? (w[i] > 0 ? w[i] : 0) : 1;
            if (skip || wi <= 0) continue;
            k = i;
            if (r < wi) break;
            r -= wi;
        }
        if (k >= 0) {
            memmove(hist + 1, hist, 7 * sizeof *hist);
            hist[0] = k;
            if (*nhist < 8) (*nhist)++;
            return k;
        }
    }
    return -1;
}

/* where a random / sequence container keeps its position, history and shuffle: on the node when
 * its scope is global, else per game object (a table, cleared when full or when banks change) */
typedef struct pickst { ak_node *n; uint64_t obj; int seqpos, nhist, hist[8]; uint8_t *shuf; } pickst;
#define NSCOPE 4096
static pickst g_scope[NSCOPE];
static int g_nscope;

static void scope_clear(void)
{
    for (int i = 0; i < NSCOPE; i++) free(g_scope[i].shuf);
    memset(g_scope, 0, sizeof g_scope);
    g_nscope = 0;
}

static pickst *scope_get(ak_node *n, uint64_t obj)
{
    for (int pass = 0; pass < 2; pass++) {
        uint64_t h = ((uint64_t)(uintptr_t)n * 0x9E3779B97F4A7C15ull) ^ (obj * 0xC2B2AE3D27D4EB4Full);
        for (int i = 0; i < NSCOPE; i++) {
            pickst *s = &g_scope[(h + (uint64_t)i) & (NSCOPE - 1)];
            if (s->n == n && s->obj == obj) return s;
            if (!s->n) {
                if (g_nscope >= NSCOPE * 3 / 4) break;
                s->n = n;
                s->obj = obj;
                g_nscope++;
                return s;
            }
        }
        scope_clear();
    }
    return NULL;
}

static int pick_child(ak_node *n, uint64_t obj)
{
    if (!n->nchildren) return -1;
    pickst global, *ps = NULL;
    if (!(n->rs_bits & 16)) ps = scope_get(n, obj);
    if (!ps) {
        /* global scope: the node's own fields */
        global.seqpos = n->seqpos;
        global.nhist = n->nhist;
        memcpy(global.hist, n->hist, sizeof global.hist);
        global.shuf = n->shuffle_used;
        ps = &global;
    }
    int k;
    if (n->type == NT_SEQUENCE) {
        k = ps->seqpos % n->nchildren;
        ps->seqpos = (k + 1) % n->nchildren;
    } else if (n->rs_random_mode == 1 && n->nchildren > 1) {
        /* shuffle: each child once before any repeats */
        if (!ps->shuf) ps->shuf = (uint8_t *)calloc(n->nchildren, 1);
        int left = 0;
        for (int i = 0; i < n->nchildren; i++) left += !ps->shuf[i];
        if (!left) {
            memset(ps->shuf, 0, n->nchildren);
            if (ps->nhist) ps->shuf[ps->hist[0]] = 1; /* not the last one first */
        }
        float w[512];
        int cnt = n->nchildren < 512 ? n->nchildren : 512;
        for (int i = 0; i < cnt; i++) w[i] = ps->shuf[i] ? 0 : (n->weights ? n->weights[i] : 1);
        int dummy_hist[8], dn = 0;
        k = pick_weighted(cnt, w, 0, dummy_hist, &dn);
        if (k < 0) k = (int)(rnd() % (uint32_t)cnt);
        ps->shuf[k] = 1;
        memmove(ps->hist + 1, ps->hist, 7 * sizeof *ps->hist);
        ps->hist[0] = k;
        if (ps->nhist < 8) ps->nhist++;
    } else
        k = pick_weighted(n->nchildren, n->weights, n->rs_avoid, ps->hist, &ps->nhist);
    if (ps == &global) {
        n->seqpos = global.seqpos;
        n->nhist = global.nhist;
        memcpy(n->hist, global.hist, sizeof global.hist);
        n->shuffle_used = global.shuf;
    }
    return k;
}
static const uint32_t *switch_kids(const ak_node *n, uint64_t obj, int *cnt)
{
    uint32_t val = n->sw_is_state ? state_get(n->sw_group) : switch_get(n->sw_group, obj);
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < n->nmap; i++)
            if (n->map_vals[i] == val) { *cnt = n->map_n[i]; return n->map_kids + n->map_first[i]; }
        val = n->sw_default;
    }
    *cnt = 0;
    return NULL;
}

static void seq_end(seq_t *s)
{
    s->used = 0;
    for (int k = 0; k < G.nvoices_alloc; k++) if (G.v[k].seq == s) G.v[k].seq = NULL;
    obj_release(s->obj);
    play_ref(s->play, -1);
}

/* a continuous container: its children one after another, `loop` times */
static void seq_step(seq_t *s)
{
    ak_node *n = s->node;
    for (int tries = 0; tries <= n->nchildren && !s->stopped; tries++) {
        if (s->pos >= n->nchildren) {
            s->pos = 0;
            if (s->left == 1) break;
            if (s->left > 1) s->left--;
        }
        int k = n->type == NT_SEQUENCE ? s->pos : pick_child(n, s->obj);
        s->pos++;
        if (k < 0) break;
        ctx_t c = { s->play, s->obj, 0, 0, s, s->mus };
        s->advance = 0;
        if (n->rs_trans_mode == 5 && n->rs_trans_ms > 0) s->next_at = G.clock + ms2f(n->rs_trans_ms); /* trigger rate */
        else s->next_at = -1;
        if (play_id(n->children[k], &c, 1) > 0 && (s->active > 0 || s->next_at >= 0)) return;
    }
    seq_end(s);
}

static void seq_child_done(seq_t *s)
{
    if (s->next_at >= 0) return; /* trigger rate: the timer decides */
    s->advance = 1;
    ak_node *n = s->node;
    /* delay transitions wait; the others go on at once */
    s->next_at = G.clock + (n->rs_trans_mode == 3 ? ms2f(n->rs_trans_ms) : 0);
}

static int seq_new(ak_node *n, const ctx_t *c)
{
    for (int i = 0; i < (int)(sizeof G.seq / sizeof G.seq[0]); i++) {
        seq_t *s = &G.seq[i];
        if (s->used) continue;
        memset(s, 0, sizeof *s);
        s->used = 1;
        s->node = n;
        s->play = c->play;
        s->obj = c->obj;
        s->mus = c->mus;
        s->left = n->rs_loop;
        if (n->rs_bits & 2) n->seqpos = 0;
        obj_ref(s->obj);
        play_ref(s->play, 1);
        seq_step(s);
        return s->used;
    }
    return 0;
}

static void seq_tick(void)
{
    for (int i = 0; i < (int)(sizeof G.seq / sizeof G.seq[0]); i++) {
        seq_t *s = &G.seq[i];
        if (!s->used) continue;
        if (s->stopped) {
            if (s->active <= 0) seq_end(s);
            continue;
        }
        if (s->next_at >= 0 && s->next_at <= G.clock + BLOCK) {
            if (s->node->rs_trans_mode == 5 || s->advance) seq_step(s);
        }
    }
}

/* ================================================================ music */
static ak_node *music_target(ak_node *n, uint64_t obj, int depth)
{
    if (!n || n->type != NT_MSWITCH) return n;
    if (depth > 8 || !n->ndec) return NULL;
    uint32_t leaf = 0;
    if (!n->nargs)
        leaf = n->dec[0].leaf;
    else {
        /* level a + 1 of the tree holds argument a's values; the last level's nodes are leaves */
        int first = n->dec[0].first, cnt = n->dec[0].n;
        for (int a = 0; a < n->nargs; a++) {
            uint32_t val = n->arg_is_state[a] ? state_get(n->arg_group[a]) : switch_get(n->arg_group[a], obj);
            const ak_dec *hit = NULL;
            for (int i = 0; i < cnt && first + i < n->ndec; i++) if (n->dec[first + i].key == val) { hit = &n->dec[first + i]; break; }
            for (int i = 0; !hit && i < cnt && first + i < n->ndec; i++) if (n->dec[first + i].key == 0) { hit = &n->dec[first + i]; break; }
            if (!hit) return NULL;
            if (a == n->nargs - 1 || hit->n == 0) { leaf = hit->leaf; break; }
            first = hit->first;
            cnt = hit->n;
        }
    }
    if (!leaf) return NULL;
    int ok = 0; /* only one of its children (Wwise: else nothing) */
    for (int i = 0; i < n->nchildren; i++) if (n->children[i] == leaf) ok = 1;
    if (!ok) return NULL;
    ak_node *c = node_get(leaf);
    return c && c != n ? music_target(c, obj, depth + 1) : NULL;
}
static ak_node *item_next(mus_t *m, int it, int depth)
{
    ak_node *t = m->target;
    if (it < 0 || it >= t->nitems || depth > 32) return NULL;
    ak_item *x = &t->items[it];
    ist_t *s = &m->ist[it];
    if (!x->nchildren) {                 /* a segment, `loop` times (0: forever) */
        if (!s->active) { s->active = 1; s->left = x->loop; }
        else if (s->left == 1) { s->active = 0; return NULL; }
        else if (s->left > 1) s->left--;
        ak_node *sg = node_get(x->segment);
        if (sg && sg->type == NT_SEGMENT) return sg;
        s->active = 0;
        return NULL;
    }
    const int *kids = t->item_kids + x->first_child;
    int nk = x->nchildren;
    int seq = x->kind == 0 || x->kind == 1, step = x->kind == 1 || x->kind == 3;
    float w[256];
    int nw = nk < 256 ? nk : 256;
    if (!s->active) {
        s->active = 1;
        s->left = x->loop;
        s->pos = 0;
        if (x->kind == 1) s->cur = s->step++ % nk;
        else if (!seq) {
            for (int i = 0; i < nw; i++) w[i] = t->items[kids[i]].weight / 1000.0f;
            s->cur = pick_weighted(nw, w, x->avoid, s->hist, &s->nhist);
        }
    }
    for (int guard = 0; guard < 2 * nk + 2; guard++) {
        int child = x->kind == 0 ? s->pos : s->cur;
        if (child < 0 || child >= nk) break;
        ak_node *r = item_next(m, kids[child], depth + 1);
        if (r) return r;
        if (step) break;
        if (x->kind == 0 && ++s->pos < nk) continue;
        if (s->left == 1) break;
        if (s->left > 1) s->left--;
        s->pos = 0;
        if (x->kind == 2) {
            for (int i = 0; i < nw; i++) w[i] = t->items[kids[i]].weight / 1000.0f;
            s->cur = pick_weighted(nw, w, x->avoid, s->hist, &s->nhist);
        }
    }
    s->active = 0;
    return NULL;
}

static int mus_retarget(mus_t *m, ak_node *target)
{
    if (target == m->target) return 0;
    m->target = target;
    m->lone = 0;
    free(m->ist);
    m->ist = NULL;
    m->nist = target && target->type == NT_PLAYLIST ? target->nitems : 0;
    if (m->nist) m->ist = (ist_t *)calloc(m->nist, sizeof *m->ist);
    return 1;
}

/* the next segment of the current target (which changes only at a transition) */
static ak_node *mus_next(mus_t *m)
{
    ak_node *t = m->target;
    if (!t) return NULL;
    if (t->type == NT_SEGMENT) {
        if (m->lone) return NULL;
        m->lone = 1;
        return t;
    }
    if (t->type != NT_PLAYLIST || !m->ist) return NULL;
    return item_next(m, 0, 0);
}

static int track_sub(ak_node *t, uint64_t obj)
{
    switch (t->track_kind) {
    case 1: return t->subtracks > 0 ? (int)(rnd() % t->subtracks) : 0;
    case 2: return t->subtracks > 0 ? t->seqpos++ % (int)t->subtracks : 0;
    case 3: {
        uint32_t val = t->sw_is_state ? state_get(t->sw_group) : switch_get(t->sw_group, obj);
        for (int pass = 0; pass < 2; pass++) {
            for (int i = 0; i < t->nmap; i++) if (t->map_vals[i] == val) return i;
            val = t->sw_default;
        }
        return 0;
    }
    }
    return -1; /* all clips */
}

static double seg_exit_ms(const ak_node *s)
{
    if (s->exit > 0) return s->exit;
    if (s->duration > 0) return s->duration;
    return 10;
}

/* a segment's tracks: each clip at its place on the segment's timeline (looping its media when
 * the clip is longer), the segment's time 0 at `origin`, from `offset_ms` into it */
static void mus_start_segment(mus_t *m, ak_node *s, int64_t origin, double offset_ms)
{
    m->seg = s;
    m->seg_origin = origin;
    G.st.music_segments++;
    ctx_t c = { m->play, m->obj, m->fade_in_ms, 0, NULL, m };
    for (int i = 0; i < s->nchildren; i++) {
        ak_node *t = node_get(s->children[i]);
        if (!t || t->type != NT_TRACK) continue;
        int sub = track_sub(t, m->obj);
        for (int k = 0; k < t->nclips; k++) {
            ak_clip *cl = &t->clips[k];
            ak_media *md = (ak_media *)imap_get(&G.media, cl->media);
            if (!md || (sub >= 0 && (int)cl->sub != sub) || ak_media_prepare(md) != 0) continue;
            double src = cl->src > 0 ? cl->src : md->samples * 1000.0 / md->rate;
            double t0 = cl->at + cl->begin, t1 = cl->at + src + cl->end;
            if (t0 < 0) t0 = 0;
            if (t0 < offset_ms) t0 = offset_ms;
            if (t1 <= t0) continue;
            double pos = fmod(t0 - cl->at, src);
            if (pos < 0) pos += src;
            uint32_t from = (uint32_t)(pos * md->rate / 1000.0);
            int64_t budget = (int64_t)((t1 - t0) * md->rate / 1000.0);
            if (from >= md->samples) from = 0;
            int64_t at = origin + ms2f(t0);
            c.delay = at > G.clock ? at - G.clock : 0;
            voice_new(t, cl->media, from, budget > 0 ? budget : 1, &c);
        }
    }
    m->fade_in_ms = 0;
}

static void mus_end(mus_t *m)
{
    m->used = 0;
    free(m->ist);
    m->ist = NULL;
    m->target = NULL;
    for (int k = 0; k < G.nvoices_alloc; k++) if (G.v[k].mus == m) G.v[k].mus = NULL;
    for (int k = 0; k < (int)(sizeof G.seq / sizeof G.seq[0]); k++) if (G.seq[k].mus == m) G.seq[k].mus = NULL;
    G.st.music_players--;
    obj_release(m->obj);
    play_ref(m->play, -1);
}

static void mus_stop_voices(mus_t *m, float fade_ms)
{
    for (int k = 0; k < G.nvoices_alloc; k++)
        if (G.v[k].used && G.v[k].mus == m && !G.v[k].stopping) voice_stop(&G.v[k], fade_ms);
}

/* the next segment starts where its entry cue meets the current one's exit cue */
static void mus_schedule(mus_t *m, int frames)
{
    for (int guard = 0; !m->ended && guard < 16; guard++) {
        if (m->pending_switch && m->switch_at < G.clock + frames) {
            /* a transition's sync point is here: the new target from now */
            int64_t at = m->switch_at > G.clock ? m->switch_at : G.clock;
            double off = 0;
            if (m->switch_entry_type == 1 && m->seg) off = (double)(at - m->seg_origin) * 1000.0 / G.rate; /* same time */
            mus_stop_voices(m, m->switch_fade_out > 0 ? m->switch_fade_out : MIN_FADE_MS);
            m->pending_switch = 0;
            m->fade_in_ms = m->switch_fade_in;
            mus_retarget(m, music_target(m->root, m->obj, 0));
            ak_node *ns = mus_next(m);
            if (!ns) { m->nseg = NULL; m->seg = NULL; m->next_origin = at; break; }
            if (m->switch_entry_type == 1 && off > 0 && off < ns->duration) {
                mus_start_segment(m, ns, at - ms2f(off), off);
                m->next_origin = at - ms2f(off) + ms2f(seg_exit_ms(ns));
            } else {
                int64_t origin = at - ms2f(ns->entry);
                if (origin < G.clock) origin = G.clock;
                mus_start_segment(m, ns, origin, 0);
                m->next_origin = origin + ms2f(seg_exit_ms(ns));
            }
            m->nseg = mus_next(m);
            if (m->nseg) m->next_origin -= ms2f(m->nseg->entry);
            continue;
        }
        if (!m->nseg) {
            /* the playlist ended (a target that resolves to nothing stays, silent, until a change) */
            if (!m->pending_switch && m->target && (!m->seg || G.clock >= m->next_origin)) m->ended = 1;
            break;
        }
        int64_t at = m->next_origin;
        if (at >= G.clock + frames) break;
        if (at < G.clock) at = G.clock;
        mus_start_segment(m, m->nseg, at, 0);
        int64_t next = at + ms2f(seg_exit_ms(m->nseg));
        m->nseg = mus_next(m);
        m->next_origin = next - (m->nseg ? ms2f(m->nseg->entry) : 0);
        if (m->next_origin <= at) m->next_origin = at + 1;
    }
    if (m->ended && m->nvoices <= 0) mus_end(m);
}

static int music_new(ak_node *n, const ctx_t *c)
{
    for (int i = 0; i < (int)(sizeof G.mus / sizeof G.mus[0]); i++) {
        mus_t *m = &G.mus[i];
        if (m->used) continue;
        memset(m, 0, sizeof *m);
        m->used = 1;
        m->root = n;
        m->play = c->play;
        m->obj = c->obj;
        m->fade_in_ms = c->fade_ms;
        mus_retarget(m, music_target(n, c->obj, 0));
        m->nseg = mus_next(m);
        m->next_origin = G.clock + c->delay - (m->nseg ? ms2f(m->nseg->entry) : 0);
        if (m->next_origin < G.clock) m->next_origin = G.clock;
        G.st.music_players++;
        obj_ref(m->obj);
        play_ref(m->play, 1);
        mus_schedule(m, 0);
        return 1;
    }
    return 0;
}

/* a rule's source / destination list matches a node when it names it, one of its parents (a nested
 * switch's rules name the root's children), or "any" (-1) */
static int rule_match(const uint32_t *l, int n, ak_node *x)
{
    for (int i = 0; i < n; i++) {
        if (l[i] == 0xffffffffu) return 1;
        if (!x) continue;
        ak_node *r = node_get(l[i]);
        if (r && is_under(x, r)) return 1;
    }
    return 0;
}

/* the transition rule between two targets: the last that matches */
static const ak_rule *mus_rule(ak_node *root, ak_node *from, ak_node *to)
{
    const ak_rule *r = NULL;
    for (int i = 0; i < root->nrules; i++) {
        const ak_rule *x = &root->rules[i];
        if (rule_match(x->src, x->nsrc, from) && rule_match(x->dst, x->ndst, to)) r = x;
    }
    return r;
}

/* the next sync point on the playing segment's grid / bar / beat, from `now` */
static int64_t mus_sync_point(mus_t *m, uint32_t sync)
{
    ak_node *s = m->seg;
    if (!s) return G.clock;
    double period_ms = 0;
    float tempo = s->tempo > 0 ? s->tempo : 120.0f;
    int bpb = s->beats_per_bar ? s->beats_per_bar : 4;
    switch (sync) {
    case 0: return G.clock;
    case 1: period_ms = s->grid_period > 0 ? s->grid_period : 60000.0 / tempo * bpb; break;
    case 2: case 4: case 5: period_ms = 60000.0 / tempo * bpb; break;
    case 3: period_ms = 60000.0 / tempo; break;
    default: {           /* entry / exit cue, exit never, last exit: at the exit cue */
        int64_t e = m->seg_origin + ms2f(seg_exit_ms(s));
        return e > G.clock ? e : G.clock;
    }
    }
    double now_ms = (double)(G.clock - m->seg_origin) * 1000.0 / G.rate - s->entry;
    double k = ceil(now_ms / period_ms - 1e-6);
    if (k < 0) k = 0;
    double at_ms = s->entry + k * period_ms;
    if (at_ms > seg_exit_ms(s)) at_ms = seg_exit_ms(s);
    return m->seg_origin + ms2f(at_ms);
}

/* a state or switch changed: where a music switch now picks another child, the change happens at
 * the rule's sync point, with its fades */
static void music_sync_changed(uint64_t obj_filter, int any_obj)
{
    for (int i = 0; i < (int)(sizeof G.mus / sizeof G.mus[0]); i++) {
        mus_t *m = &G.mus[i];
        if (!m->used || m->ended) continue;
        if (!any_obj && m->obj != obj_filter) continue;
        ak_node *target = music_target(m->root, m->obj, 0);
        if (target == m->target && !m->pending_switch) continue;
        if (target == m->target && m->pending_switch) { m->pending_switch = 0; m->nseg = mus_next(m); continue; }
        const ak_rule *r = mus_rule(m->root, m->target, target);
        m->switch_fade_out = r ? (float)r->fade_out : 0;
        m->switch_fade_in = r ? (float)r->fade_in : 0;
        m->switch_entry_type = r ? r->entry_type : 0;
        m->switch_at = m->seg ? mus_sync_point(m, r ? r->sync : 0) : G.clock;
        m->pending_switch = 1;
    }
}

/* ================================================================ play */
static int play_node(ak_node *n, const ctx_t *c, int depth)
{
    int started = 0, cnt;
    if (depth > 32 || (n->prob < 100 && frand() * 100 >= n->prob)) return 0;
    switch (n->type) {
    case NT_SOUND: return voice_new(n, 0, 0, -1, c) != NULL;
    case NT_RANDOM:
    case NT_SEQUENCE:
        if (n->rs_bits & 8) return seq_new(n, c);
        {
            if ((n->rs_bits & 2) && n->type == NT_SEQUENCE) { /* reset playlist at each play: step sequences restart */ }
            int k = pick_child(n, c->obj);
            return k >= 0 ? play_id(n->children[k], c, depth + 1) : 0;
        }
    case NT_SWITCH: {
        const uint32_t *k = switch_kids(n, c->obj, &cnt);
        for (int i = 0; i < cnt; i++) started += play_id(k[i], c, depth + 1);
        return started;
    }
    case NT_LAYER:
    case NT_MIXER:
        for (int i = 0; i < n->nchildren; i++) started += play_id(n->children[i], c, depth + 1);
        return started;
    case NT_MSWITCH: case NT_PLAYLIST: case NT_SEGMENT:
        return music_new(n, c);
    }
    return 0;
}

static int excepted(const ak_action *a, const voice *v)
{
    for (int i = 0; i < a->nexcept; i++) {
        ak_node *n = node_get(a->except[i]);
        if (n && in_chain(v, n)) return 1;
        if (a->except_bus[i] && v->bus == a->except[i]) return 1;
    }
    return 0;
}

enum { ACT_STOP = 1, ACT_PAUSE = 2, ACT_RESUME = 3 };

/* stop / pause / resume what a node (and what is under it) plays, or everything (target NULL) */
static void node_action(int type, ak_node *target, int one_obj, uint64_t obj, float fade_ms, const ak_action *a, uint32_t only_play)
{
    for (int i = 0; i < G.nvoices_alloc; i++) {
        voice *v = &G.v[i];
        if (!v->used || (one_obj && v->obj != obj)) continue;
        if (only_play && (!v->play || v->play->id != only_play)) continue;
        if (target ? !in_chain(v, target) && !(v->mus && is_under(v->mus->root, target)) && !(v->seq && is_under(v->seq->node, target))
                   : a && excepted(a, v)) continue;
        if (type == ACT_STOP) voice_stop(v, fade_ms);
        else if (type == ACT_PAUSE) { if (!v->paused) { v->paused = 1; v->pause_pending = 1; v->pause_fade = 1.0f; } }
        else if (v->paused) {
            v->paused = 0;
            v->pause_pending = 0;
            if (!v->stopping) { v->fade = 0; v->fade_rate = 1.0f / (float)ms2f(fade_ms > 30 ? fade_ms : 30); }
        }
    }
    if (type != ACT_STOP) {
        for (int i = 0; i < (int)(sizeof G.mus / sizeof G.mus[0]); i++) {
            mus_t *m = &G.mus[i];
            if (m->used && (!one_obj || m->obj == obj) && (!only_play || (m->play && m->play->id == only_play)) &&
                (!target || is_under(m->root, target) || (m->target && is_under(m->target, target))))
                m->paused = type == ACT_PAUSE;
        }
        return;
    }
    for (int i = 0; i < (int)(sizeof G.seq / sizeof G.seq[0]); i++) {
        seq_t *s = &G.seq[i];
        if (s->used && (!one_obj || s->obj == obj) && (!target || is_under(s->node, target)) && (!only_play || (s->play && s->play->id == only_play)))
            s->stopped = 1;
    }
    for (int i = 0; i < (int)(sizeof G.mus / sizeof G.mus[0]); i++) {
        mus_t *m = &G.mus[i];
        if (m->used && (!one_obj || m->obj == obj) && (!only_play || (m->play && m->play->id == only_play)) &&
            (!target || is_under(m->root, target) || (m->target && is_under(m->target, target)))) {
            m->ended = 1;
            m->nseg = NULL;
            m->pending_switch = 0;
        }
    }
    for (int i = 0; i < (int)(sizeof G.pend / sizeof G.pend[0]); i++) {
        pend_t *p = &G.pend[i];
        if (!p->used || (one_obj && p->obj != obj) || (only_play && (!p->play || p->play->id != only_play))) continue;
        if ((p->a->type >> 8) != 0x04) continue;
        ak_node *pn = node_get(p->a->target);
        if (target && (!pn || !is_under(pn, target))) continue;
        p->used = 0;
        obj_release(p->obj);
        play_ref(p->play, -1);
    }
}

static void state_set(uint32_t group, uint32_t value)
{
    int k = -1;
    for (int i = 0; i < G.nstates; i++) if (G.st_group[i] == group) k = i;
    uint32_t old = k >= 0 ? G.st_val[k] : 0;
    if (k >= 0 && old == value) return;
    if (k < 0) {
        if (G.nstates == G.cstates) {
            G.cstates = G.cstates ? G.cstates * 2 : 16;
            G.st_group = (uint32_t *)realloc(G.st_group, G.cstates * 4);
            G.st_val = (uint32_t *)realloc(G.st_val, G.cstates * 4);
        }
        k = G.nstates++;
        G.st_group[k] = group;
    }
    G.st_val[k] = value;
    /* the group's transition time */
    float ms = 0;
    for (int b = 0; b < G.nbanks; b++)
        for (int i = 0; i < G.banks[b]->nsgroups; i++) {
            ak_stmg_group *sg = &G.banks[b]->sgroups[i];
            if (sg->id != group) continue;
            ms = (float)sg->default_ms;
            for (int t = 0; t < sg->ntrans; t++)
                if (sg->trans[t * 3] == old && sg->trans[t * 3 + 1] == value) ms = (float)sg->trans[t * 3 + 2];
        }
    if (ms > 0) {
        int64_t e = G.clock + ms2f(ms);
        if (e > G.glide_end) G.glide_end = e;
    }
    music_sync_changed(0, 1);
}

static void switch_set(uint32_t group, uint32_t value, uint64_t obj)
{
    gobj *o = obj_api(obj);
    if (!o) return;
    for (int i = 0; i < o->nsw; i++)
        if (o->sw_group[i] == group) {
            if (o->sw_val[i] == value) return;
            o->sw_val[i] = value;
            music_sync_changed(obj, 0);
            return;
        }
    if (o->nsw == o->csw) {
        o->csw = o->csw ? o->csw * 2 : 4;
        o->sw_group = (uint32_t *)realloc(o->sw_group, o->csw * 4);
        o->sw_val = (uint32_t *)realloc(o->sw_val, o->csw * 4);
    }
    o->sw_group[o->nsw] = group;
    o->sw_val[o->nsw++] = value;
    music_sync_changed(obj, 0);
}

static void rtpc_set(uint32_t id, float value, uint64_t obj)
{
    if (obj != AK_INVALID_GAME_OBJECT) {
        gobj *o = obj_api(obj);
        if (!o) return;
        for (int i = 0; i < o->nrt; i++) if (o->rt_id[i] == id) { o->rt_val[i] = value; return; }
        if (o->nrt == o->crt) {
            o->crt = o->crt ? o->crt * 2 : 4;
            o->rt_id = (uint32_t *)realloc(o->rt_id, o->crt * 4);
            o->rt_val = (float *)realloc(o->rt_val, o->crt * 4);
        }
        o->rt_id[o->nrt] = id;
        o->rt_val[o->nrt++] = value;
        return;
    }
    for (int i = 0; i < G.nrtpc; i++) if (G.rt_id[i] == id) { G.rt_val[i] = value; return; }
    if (G.nrtpc == G.crtpc) {
        G.crtpc = G.crtpc ? G.crtpc * 2 : 16;
        G.rt_id = (uint32_t *)realloc(G.rt_id, G.crtpc * 4);
        G.rt_val = (float *)realloc(G.rt_val, G.crtpc * 4);
    }
    G.rt_id[G.nrtpc] = id;
    G.rt_val[G.nrtpc++] = value;
}

static void rtpc_reset(uint32_t id, uint64_t obj)
{
    if (obj != AK_INVALID_GAME_OBJECT) {
        gobj *o = obj_find(obj);
        if (!o) return;
        for (int i = 0; i < o->nrt; i++)
            if (o->rt_id[i] == id) { o->rt_id[i] = o->rt_id[--o->nrt]; o->rt_val[i] = o->rt_val[o->nrt]; return; }
        return;
    }
    for (int i = 0; i < G.nrtpc; i++)
        if (G.rt_id[i] == id) { G.rt_id[i] = G.rt_id[--G.nrtpc]; G.rt_val[i] = G.rt_val[G.nrtpc]; return; }
}

static int run_action(const ak_action *a, play_t *play, uint64_t obj)
{
    int hi = a->type >> 8, lo = a->type & 0xff;
    int one_obj = lo & 1;
    int all = lo == 4 || lo == 5 || lo == 8 || lo == 9;
    ak_node *n = a->target && !a->is_bus ? node_get(a->target) : NULL;
    if (a->prob < 100 && frand() * 100 >= a->prob) return 0;
    switch (hi) {
    case 0x04: {
        if (!n) return 0;
        ctx_t c = { play, obj, a->fade_ms, 0, NULL, NULL };
        return play_node(n, &c, 0);
    }
    case 0x01: case 0x02: case 0x03: {
        int t = hi == 1 ? ACT_STOP : hi == 2 ? ACT_PAUSE : ACT_RESUME;
        if (all) node_action(t, NULL, one_obj, obj, a->fade_ms, a, 0);
        else if (n) node_action(t, n, one_obj, obj, a->fade_ms, a, 0);
        return 0;
    }
    case 0x06: case 0x07: {     /* mute / unmute */
        if (n) { node_rt *r = node_rt_get(n->id, 1); r->muted = hi == 6; }
        return 0;
    }
    case 0x12: state_set(a->group, a->value); return 0;
    case 0x19: switch_set(a->group, a->value, obj); return 0;
    case 0x13: rtpc_set(a->group, a->meaning == 2 ? rtpc_get(a->group, one_obj ? obj : AK_INVALID_GAME_OBJECT) + a->amount : a->amount,
                        one_obj ? obj : AK_INVALID_GAME_OBJECT);
        return 0;
    case 0x14: rtpc_reset(a->group, one_obj ? obj : AK_INVALID_GAME_OBJECT); return 0;
    case 0x0A: case 0x0B: case 0x08: case 0x09: case 0x0E: case 0x0F: {
        /* set / reset volume, pitch, LPF on a node (global: per-object values are not kept) */
        if (!n) {
            bus_rt *b = bus_get(a->target);
            if (b && (hi == 0x0E || hi == 0x0F)) b->lpf = hi == 0x0E ? (a->meaning == 2 ? b->lpf + a->amount : a->amount) : 0;
            return 0;
        }
        node_rt *r = node_rt_get(n->id, 1);
        float *x = hi <= 0x09 ? &r->extra_cents : hi <= 0x0B ? &r->extra_db : &r->extra_lpf;
        int reset = hi == 0x0B || hi == 0x09 || hi == 0x0F;
        *x = reset ? 0 : a->meaning == 2 ? *x + a->amount : a->amount;
        if (a->fade_ms > 0) { int64_t e = G.clock + ms2f(a->fade_ms); if (e > G.glide_end) G.glide_end = e; }
        return 0;
    }
    case 0x0C: case 0x0D: {
        bus_rt *b = bus_get(a->target);
        if (!b) {
            if (n) { node_rt *r = node_rt_get(n->id, 1); r->extra_db = hi == 0x0D ? 0 : a->meaning == 2 ? r->extra_db + a->amount : a->amount; }
            return 0;
        }
        b->extra_db = hi == 0x0D ? 0 : a->meaning == 2 ? b->extra_db + a->amount : a->amount;
        if (a->fade_ms > 0) { int64_t e = G.clock + ms2f(a->fade_ms); if (e > G.glide_end) G.glide_end = e; }
        return 0;
    }
    case 0x1C: /* break: loops end */
        for (int i = 0; i < G.nvoices_alloc; i++)
            if (G.v[i].used && (!one_obj || G.v[i].obj == obj) && n && in_chain(&G.v[i], n)) G.v[i].loops = 1;
        return 0;
    case 0x21: { /* play event */
        ak_event *e = (ak_event *)imap_get(&G.events, a->target);
        int s = 0;
        if (e) for (int i = 0; i < e->nactions; i++) {
            ak_action *x = (ak_action *)imap_get(&G.actions, e->actions[i]);
            if (x && x != a) s += run_action(x, play, obj);
        }
        return s;
    }
    }
    return 0;
}

static void pend_add(ak_action *a, play_t *play, uint64_t obj, int64_t at)
{
    for (int i = 0; i < (int)(sizeof G.pend / sizeof G.pend[0]); i++) {
        pend_t *p = &G.pend[i];
        if (p->used) continue;
        p->used = 1;
        p->a = a;
        p->play = play;
        p->obj = obj;
        p->at = at;
        obj_ref(obj);
        play_ref(play, 1);
        return;
    }
    AKLOGW("delayed action queue full");
}

static void pend_tick(int frames)
{
    for (int i = 0; i < (int)(sizeof G.pend / sizeof G.pend[0]); i++) {
        pend_t *p = &G.pend[i];
        if (!p->used || p->at >= G.clock + frames) continue;
        p->used = 0;
        run_action(p->a, p->play, p->obj);
        obj_release(p->obj);
        play_ref(p->play, -1);
    }
}

uint32_t eng_post_event(uint32_t event_id, uint64_t obj, uint32_t flags, void *cookie, uint32_t playing_id)
{
    eng_lock();
    if (!G.init) { eng_unlock(); return 0; }
    ak_event *e = (ak_event *)imap_get(&G.events, event_id);
    G.st.posted++;
    if (!e) {
        G.st.post_unknown++;
        eng_unlock();
        AKLOGD("PostEvent: unknown event %u", event_id);
        return 0;
    }
    play_t *p = (play_t *)calloc(1, sizeof *p);
    if (!p) { eng_unlock(); return 0; }
    p->id = playing_id ? playing_id : ++G.next_playing;
    if (!p->id) p->id = ++G.next_playing;
    p->event = event_id;
    p->obj = obj;
    p->flags = flags;
    p->cookie = cookie;
    p->refs = 1; /* held while the actions run */
    p->next = G.plays;
    G.plays = p;
    obj_ref(obj);
    uint32_t id = p->id;
    for (int i = 0; i < e->nactions; i++) {
        ak_action *a = (ak_action *)imap_get(&G.actions, e->actions[i]);
        if (!a) continue;
        float delay = a->delay_ms;
        if (a->rand_lo != 0 || a->rand_hi != 0) delay += rrange(a->rand_lo, a->rand_hi);
        if (delay > 0) pend_add(a, p, obj, G.clock + ms2f(delay));
        else run_action(a, p, obj);
    }
    play_ref(p, -1);
    eng_unlock();
    return id;
}

int eng_execute_action_on_event(uint32_t event_id, int action, uint64_t obj, int ms, int curve, uint32_t playing_id)
{
    (void)curve;
    eng_lock();
    ak_event *e = (ak_event *)imap_get(&G.events, event_id);
    if (!e) { eng_unlock(); return AK_IDNotFound; }
    /* AkActionOnEventType: 0 stop, 1 pause, 2 resume, 3 break, 4 release envelope */
    for (int i = 0; i < e->nactions; i++) {
        ak_action *a = (ak_action *)imap_get(&G.actions, e->actions[i]);
        if (!a || (a->type >> 8) != 0x04) continue;
        ak_node *n = node_get(a->target);
        if (!n) continue;
        int one = obj != AK_INVALID_GAME_OBJECT;
        if (action == 0) node_action(ACT_STOP, n, one, obj, (float)ms, NULL, playing_id);
        else if (action == 1) node_action(ACT_PAUSE, n, one, obj, (float)ms, NULL, playing_id);
        else if (action == 2) node_action(ACT_RESUME, n, one, obj, (float)ms, NULL, playing_id);
        else if (action == 3)
            for (int k = 0; k < G.nvoices_alloc; k++)
                if (G.v[k].used && in_chain(&G.v[k], n) && (!one || G.v[k].obj == obj)) G.v[k].loops = 1;
    }
    eng_unlock();
    return AK_Success;
}

void eng_stop_all(uint64_t obj)
{
    eng_lock();
    node_action(ACT_STOP, NULL, obj != AK_INVALID_GAME_OBJECT, obj, 0, NULL, 0);
    eng_unlock();
}

void eng_stop_playing_id(uint32_t pid, int ms)
{
    eng_lock();
    node_action(ACT_STOP, NULL, 0, 0, (float)ms, NULL, pid);
    eng_unlock();
}

static void stop_everything_now(void)
{
    for (int i = 0; i < G.nvoices_alloc; i++) if (G.v[i].used) voice_free(&G.v[i]);
    for (int i = 0; i < (int)(sizeof G.seq / sizeof G.seq[0]); i++)
        if (G.seq[i].used) seq_end(&G.seq[i]);
    for (int i = 0; i < (int)(sizeof G.mus / sizeof G.mus[0]); i++) if (G.mus[i].used) mus_end(&G.mus[i]);
    for (int i = 0; i < (int)(sizeof G.pend / sizeof G.pend[0]); i++)
        if (G.pend[i].used) { G.pend[i].used = 0; obj_release(G.pend[i].obj); play_ref(G.pend[i].play, -1); }
}

int eng_set_state(uint32_t group, uint32_t state)
{
    eng_lock();
    state_set(group, state);
    eng_unlock();
    return AK_Success;
}

int eng_set_switch(uint32_t group, uint32_t value, uint64_t obj)
{
    eng_lock();
    switch_set(group, value, obj);
    eng_unlock();
    return AK_Success;
}

int eng_set_rtpc(uint32_t id, float value, uint64_t obj, uint32_t playing_id, int ms)
{
    (void)playing_id;
    eng_lock();
    rtpc_set(id, value, obj);
    if (ms > 0) { int64_t e = G.clock + ms2f(ms); if (e > G.glide_end) G.glide_end = e; }
    /* a switch group driven by this RTPC */
    for (int b = 0; b < G.nbanks; b++)
        for (int i = 0; i < G.banks[b]->nswrtpc; i++) {
            ak_switch_rtpc *s = &G.banks[b]->swrtpc[i];
            if (s->rtpc != id || !s->npts) continue;
            uint32_t sw = s->sw[0];
            for (int k = 0; k < s->npts; k++) if (value >= s->x[k]) sw = s->sw[k];
            if (obj == AK_INVALID_GAME_OBJECT) {
                for (int h = 0; h < 256; h++) for (gobj *o = G.objs[h]; o; o = o->next) switch_set(s->group, sw, o->id);
            } else
                switch_set(s->group, sw, obj);
        }
    eng_unlock();
    return AK_Success;
}

int eng_reset_rtpc(uint32_t id, uint64_t obj, uint32_t playing_id, int ms)
{
    (void)playing_id;
    (void)ms;
    eng_lock();
    rtpc_reset(id, obj);
    eng_unlock();
    return AK_Success;
}

int eng_get_rtpc(uint32_t id, uint64_t obj, float *out)
{
    eng_lock();
    *out = rtpc_get(id, obj);
    eng_unlock();
    return AK_Success;
}

/* ================================================================ objects and listeners */
int eng_register_obj(uint64_t obj)
{
    eng_lock();
    gobj *o = obj_get(obj);
    if (o) o->registered = 1;
    eng_unlock();
    return o ? AK_Success : AK_Fail;
}

int eng_unregister_obj(uint64_t obj)
{
    eng_lock();
    gobj *o = obj_find(obj);
    if (o) {
        o->registered = 0;
        if (o->refs <= 0) obj_free(o);
    }
    eng_unlock();
    return AK_Success;
}

void eng_unregister_all(void)
{
    eng_lock();
    for (int h = 0; h < 256; h++) {
        gobj *o = G.objs[h];
        while (o) {
            gobj *n = o->next;
            o->registered = 0;
            if (o->refs <= 0) obj_free(o);
            o = n;
        }
    }
    eng_unlock();
}

int eng_set_position(uint64_t obj, const float pos[3], const float front[3], const float top[3])
{
    eng_lock();
    gobj *o = obj_api(obj);
    if (o) {
        memcpy(o->pos, pos, 12);
        memcpy(o->front, front, 12);
        memcpy(o->top, top, 12);
        o->has_pos = 1;
    }
    eng_unlock();
    return AK_Success;
}

int eng_listener_default(uint64_t obj, int add)
{
    eng_lock();
    int k = -1;
    for (int i = 0; i < G.ndef_listeners; i++) if (G.def_listeners[i] == obj) k = i;
    if (add && k < 0 && G.ndef_listeners < 8) {
        G.def_listeners[G.ndef_listeners++] = obj;
        gobj *o = obj_get(obj);
        if (o) o->refs++; /* listeners are kept while listed */
    }
    if (!add && k >= 0) {
        G.def_listeners[k] = G.def_listeners[--G.ndef_listeners];
        obj_release(obj);
    }
    eng_unlock();
    return AK_Success;
}

int eng_set_listeners(uint64_t emitter, const uint64_t *l, uint32_t n)
{
    eng_lock();
    gobj *o = obj_api(emitter);
    if (o) {
        o->nlisteners = 0;
        for (uint32_t i = 0; l && i < n && i < 4; i++) o->listeners[o->nlisteners++] = l[i];
    }
    eng_unlock();
    return AK_Success;
}

int eng_add_listener(uint64_t emitter, uint64_t l, int add)
{
    eng_lock();
    gobj *o = obj_api(emitter);
    if (o) {
        if (o->nlisteners < 0) {
            o->nlisteners = 0;
            for (int i = 0; i < G.ndef_listeners && i < 4; i++) o->listeners[o->nlisteners++] = G.def_listeners[i];
        }
        int k = -1;
        for (int i = 0; i < o->nlisteners; i++) if (o->listeners[i] == l) k = i;
        if (add && k < 0 && o->nlisteners < 4) o->listeners[o->nlisteners++] = l;
        if (!add && k >= 0) o->listeners[k] = o->listeners[--o->nlisteners];
    }
    eng_unlock();
    return AK_Success;
}

int eng_reset_listeners(uint64_t emitter)
{
    eng_lock();
    gobj *o = obj_find(emitter);
    if (o) o->nlisteners = -1;
    eng_unlock();
    return AK_Success;
}

void eng_set_panning_rule(int rule)
{
    eng_lock();
    G.panning_rule = rule;
    eng_unlock();
}

void eng_set_scaling_factor(uint64_t obj, float f)
{
    eng_lock();
    gobj *o = obj_api(obj);
    if (o) o->scaling = f;
    eng_unlock();
}

/* ================================================================ mix */
void eng_set_suspended(int s)
{
    eng_lock();
    G.suspended = s;
    eng_unlock();
}
int eng_suspended(void) { return G.suspended; }

static void mix_block(float *out, int n)
{
    memset(G.mixL, 0, n * sizeof(float));
    memset(G.mixR, 0, n * sizeof(float));
    G.gen++;
    pend_tick(n);
    seq_tick();
    for (int i = 0; i < (int)(sizeof G.mus / sizeof G.mus[0]); i++) {
        mus_t *m = &G.mus[i];
        if (!m->used) continue;
        if (m->paused && !m->ended) {
            /* a paused music instance: its timeline waits */
            m->next_origin += n;
            m->seg_origin += n;
            if (m->pending_switch) m->switch_at += n;
            continue;
        }
        mus_schedule(m, n);
    }
    for (int i = 0; i < G.nvoices_alloc; i++) {
        voice *v = &G.v[i];
        if (!v->used) continue;
        if (!voice_mix(v, n)) voice_free(v);
    }
    /* a soft limiter on the master: no harsh clipping when many sounds add up */
    float g = G.lim_gain;
    for (int i = 0; i < n; i++) {
        float l = G.mixL[i], r = G.mixR[i];
        float pk = fabsf(l) > fabsf(r) ? fabsf(l) : fabsf(r);
        float want = pk * g > 0.98f ? 0.98f / pk : 1.0f;
        if (want < g) g = want;                       /* instant attack */
        else g += (want - g) * 0.0002f;               /* slow release */
        if (g > 1.0f) g = 1.0f;
        out[2 * i] = l * g;
        out[2 * i + 1] = r * g;
    }
    G.lim_gain = g;
    G.clock += n;
}

void eng_render(float *out, int frames)
{
    if (!G.init) { memset(out, 0, frames * 2 * sizeof(float)); return; }
    double t0 = ak_now_sec();
    eng_lock();
    if (G.suspended) {
        memset(out, 0, frames * 2 * sizeof(float));
        eng_unlock();
        return;
    }
    for (int done = 0; done < frames;) {
        int n = frames - done > BLOCK ? BLOCK : frames - done;
        mix_block(out + 2 * done, n);
        done += n;
    }
    G.st.renders++;
    G.st.mix_seconds += ak_now_sec() - t0;
    eng_unlock();
}

void eng_get_stats(eng_stats *s)
{
    eng_lock();
    *s = G.st;
    eng_unlock();
}

void eng_set_max_voices(int n)
{
    eng_lock();
    if (n < 1) n = 1;
    if (n > G.nvoices_alloc) {
        voice *nv = (voice *)realloc(G.v, n * sizeof(voice));
        if (nv) {
            /* voices point into their own memory only through dec (heap) and seq/mus: safe to move
             * only when none is playing */
            int any = 0;
            for (int i = 0; i < G.nvoices_alloc; i++) any |= nv[i].used;
            memset(nv + G.nvoices_alloc, 0, (n - G.nvoices_alloc) * sizeof(voice));
            G.v = nv;
            G.nvoices_alloc = n;
            (void)any;
        }
    }
    G.max_voices = n;
    eng_unlock();
}

int eng_init(int out_rate)
{
    if (G.init) return AK_Success;
    if (!G.lock.impl) ak_mutex_init(&G.lock);
    eng_lock();
    G.rate = out_rate > 0 ? out_rate : 48000;
    G.rng = 0x9E3779B9u ^ (uint32_t)(ak_now_sec() * 1000);
    if (!G.rng) G.rng = 1;
    G.lim_gain = 1.0f;
    G.panning_rule = 0;
    int mv = 96; /* an Init bank commonly allows 128 physical voices; 96 at once is plenty for a phone */
    const char *e = getenv("AKSTANDIN_VOICES");
    if (e && atoi(e) > 0) mv = atoi(e);
    if (!G.v) {
        G.v = (voice *)calloc(mv, sizeof(voice));
        G.nvoices_alloc = mv;
    }
    G.max_voices = mv;
    G.init = 1;
    eng_unlock();
    return AK_Success;
}

void eng_term(void)
{
    if (!G.init) return;
    eng_clear_banks();
    eng_lock();
    stop_everything_now();
    while (G.plays) {
        play_t *p = G.plays;
        G.plays = p->next;
        free(p);
    }
    for (int h = 0; h < 256; h++) {
        while (G.objs[h]) obj_free(G.objs[h]);
    }
    G.ndef_listeners = 0;
    G.nstates = G.nrtpc = 0;
    for (uint32_t i = 0; i < G.node_rts.cap; i++) if (G.node_rts.k[i]) free(G.node_rts.v[i]);
    imap_free(&G.node_rts);
    G.init = 0;
    G.suspended = 0;
    eng_unlock();
}
