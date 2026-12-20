/* Soundbank model: what the stand-in reads from a BKHD v128 (Wwise 2017.2) bank's HIRC, STMG and
 * DIDX/DATA chunks, parsed at load time straight from the mapped file.
 *
 * The HIRC object layouts follow the reader of portmaster-unity-toolkit's setup-rs crate `wwise`
 * (hirc.rs, MIT, (c) 2026 wild1walker), ported to C. */
#ifndef AK_BANK_H
#define AK_BANK_H

#include "ak_common.h"

/* HIRC object types, bank version 128 */
enum {
    HT_STATE = 1, HT_SOUND = 2, HT_ACTION = 3, HT_EVENT = 4, HT_RANSEQ = 5, HT_SWITCH = 6,
    HT_MIXER = 7, HT_BUS = 8, HT_LAYER = 9, HT_SEGMENT = 10, HT_TRACK = 11, HT_MSWITCH = 12,
    HT_PLAYLIST = 13, HT_ATTENUATION = 14, HT_FXSHARESET = 16, HT_FXCUSTOM = 17, HT_AUXBUS = 18,
};

/* AkPropID (v128) read by the stand-in */
enum {
    PROP_VOLUME = 0x00, PROP_PITCH = 0x02, PROP_LPF = 0x03, PROP_BUS_VOLUME = 0x05, PROP_MAKEUP_GAIN = 0x06,
    PROP_PAN_LR = 0x0C, PROP_PAN_FR = 0x0D, PROP_DELAY_TIME = 0x0F, PROP_TRANSITION_TIME = 0x10,
    PROP_PROBABILITY = 0x11, PROP_OUTPUT_BUS_VOLUME = 0x18, PROP_LOOP = 0x3A, PROP_INITIAL_DELAY = 0x3B,
};

/* codecs */
enum { CODEC_NONE, CODEC_PCM, CODEC_ADPCM, CODEC_VORBIS };

typedef struct ak_media {
    uint32_t id;
    const uint8_t *wem;        /* the whole WEM in the mapped bank */
    uint32_t wem_size;
    const uint8_t *data;       /* its data chunk */
    uint32_t data_size;
    uint8_t codec, channels;
    uint16_t block_align;
    uint32_t rate, samples;    /* samples per channel */
    uint32_t loop_start, loop_end; /* end exclusive; loop_end = 0: none */
    /* Wwise Vorbis */
    uint32_t vorb_setup_off, vorb_audio_off; /* in data */
    uint8_t vorb_bs0, vorb_bs1, vorb_mod_packets;
    uint32_t avg_bytes_per_sec;
    struct ak_vorbis_setup *vsetup; /* rebuilt headers, lazily (wvorbis.c) */
    int bad;                   /* failed to read or decode: stays silent */
    int parsed;                /* the WEM header was read */
} ak_media;

typedef struct { uint32_t group, state, obj; float vol, pitch; } ak_nstate;   /* a state's offsets on a node (obj: the State object) */

typedef struct ak_curve_pt { float x, y; uint32_t interp; } ak_curve_pt;

typedef struct ak_rtpc {
    uint32_t rtpc_id;
    uint8_t param;             /* 0 volume, 2 pitch, 5 bus volume, 7 make-up gain, ... */
    uint8_t scaling;           /* 0 none, 2 dB ("linear - 1") */
    uint8_t kind;              /* 0 game parameter */
    uint16_t npts;
    ak_curve_pt *pts;
} ak_rtpc;

typedef struct ak_rule {
    uint32_t *src, *dst;
    uint16_t nsrc, ndst;
    int32_t fade_out, fade_in;  /* ms */
    int32_t fade_out_offset, fade_in_offset;
    uint32_t sync;             /* AkSyncType */
    uint32_t segment;          /* transition segment */
    uint8_t play_post_exit, entry_type;
} ak_rule;

typedef struct ak_clip { uint32_t sub, media; double at, begin, end, src; } ak_clip;

typedef struct ak_item {      /* a music playlist item (a tree, flattened) */
    uint32_t segment;
    uint32_t kind;             /* 0 sequence continuous, 1 sequence step, 2 random continuous, 3 random step */
    int16_t loop;              /* 0: infinite */
    uint32_t weight;           /* x1000 */
    uint16_t avoid;
    uint8_t shuffle;
    int first_child, nchildren; /* indices into the owner's item array */
} ak_item;

typedef struct ak_dec {        /* a music switch's decision tree node */
    uint32_t key;              /* the argument value (0: any) */
    uint32_t leaf;             /* the node id at a leaf */
    int first, n;              /* children (indices), n = 0 at a leaf */
} ak_dec;

enum {
    NT_SOUND, NT_RANDOM, NT_SEQUENCE, NT_SWITCH, NT_LAYER, NT_MIXER,
    NT_MSWITCH, NT_PLAYLIST, NT_SEGMENT, NT_TRACK,
};

typedef struct ak_node {
    uint32_t id, parent, bus;
    uint8_t type, hirc_type;
    /* NodeBaseParams */
    float vol, pitch;          /* dB (volume + make-up + output bus volume), cents */
    float rv_lo, rv_hi, rp_lo, rp_hi; /* randomizers */
    float lpf;
    float pan_lr, pan_fr;
    float prob;                /* percent */
    uint16_t limit;
    uint8_t kill_newest, has_pan, adv_bits;
    uint8_t pos_override, pos_3d; /* positioning overrides the parent's; 3D: 1 game-defined, 2 user-defined (path) */
    uint32_t attenuation;
    int nstates;
    ak_nstate *states;
    int nrtpcs;
    ak_rtpc *rtpcs;
    int nchildren;
    uint32_t *children;
    /* sound */
    uint32_t media_id, plugin;
    int loop;                  /* 1 once, 0 forever, n times */
    float delay_ms;
    /* random / sequence */
    uint16_t rs_loop, rs_avoid;
    float rs_trans_ms;
    uint8_t rs_trans_mode, rs_random_mode, rs_mode, rs_bits;
    float *weights;            /* per child (in playlist order) */
    /* switch (sound and music track) */
    uint8_t sw_is_state, sw_continuous;
    uint32_t sw_group, sw_default;
    int nmap;
    uint32_t *map_vals;        /* value -> children range (sound switch) or subtrack (track) */
    int *map_first, *map_n;
    uint32_t *map_kids;
    /* music node */
    double grid_period, grid_offset;
    float tempo;
    uint8_t beats_per_bar, beat_value;
    int nrules;
    ak_rule *rules;
    /* segment */
    double duration, entry, exit;
    /* track */
    int nclips;
    ak_clip *clips;
    uint32_t subtracks;
    uint8_t track_kind;        /* 0 normal, 1 random, 2 sequence, 3 switch */
    /* music switch */
    int nargs;
    uint32_t *arg_group;
    uint8_t *arg_is_state;
    int ndec;
    ak_dec *dec;
    uint8_t ms_continue;
    /* playlist */
    int nitems;
    ak_item *items;
    int *item_kids;            /* items[i]'s children: item_kids[first_child .. +nchildren) */
    /* run time */
    int active;                /* voices under it (for limits) */
    int seqpos, nhist;
    int hist[8];
    uint8_t *shuffle_used;
} ak_node;

typedef struct ak_action {
    uint32_t id;
    uint16_t type;
    uint32_t target;
    uint8_t is_bus;
    float delay_ms, fade_ms, prob;
    uint8_t curve, meaning;
    float amount, rand_lo, rand_hi;
    uint32_t group, value, bank;
    int nexcept;
    uint32_t *except;
    uint8_t *except_bus;
} ak_action;

typedef struct ak_event { uint32_t id; int nactions; uint32_t *actions; } ak_event;

typedef struct ak_duck { uint32_t bus; float vol; int32_t fade_out, fade_in; uint8_t curve, prop; } ak_duck;

typedef struct ak_busobj {
    uint32_t id, parent;
    float vol, pitch;
    int nducks;
    ak_duck *ducks;            /* buses this one ducks while it plays */
    float recovery_ms;
    int nstates;
    ak_nstate *states;
    int nrtpcs;
    ak_rtpc *rtpcs;
} ak_busobj;

typedef struct ak_attenuation {
    uint32_t id;
    int curve_vol;             /* index of the dry volume curve in curves, -1: none */
    int ncurves;
    struct { uint8_t scaling; uint16_t npts; ak_curve_pt *pts; } curves[8];
    float max_dist;
} ak_attenuation;

typedef struct ak_stateobj { uint32_t id; float vol, pitch; } ak_stateobj;

/* global settings from the Init bank's STMG */
typedef struct ak_stmg_group { uint32_t id; uint32_t default_ms; int ntrans; uint32_t *trans; /* from, to, ms */ } ak_stmg_group;
typedef struct ak_switch_rtpc { uint32_t group, rtpc; int npts; float *x; uint32_t *sw; } ak_switch_rtpc;

typedef struct ak_bank {
    uint32_t id, version;
    char name[128];
    ak_mapping map;
    uint8_t *owned;            /* a bank loaded from memory: a copy */
    int nmedia;
    ak_media *media;
    /* parsed objects, owned (their ids are in the engine's maps while loaded) */
    int nnodes, nactions, nevents, nbuses, natts, nstateobjs;
    ak_node *nodes;
    ak_action *actions;
    ak_event *events;
    ak_busobj *buses;
    ak_attenuation *atts;
    ak_stateobj *stateobjs;
    /* STMG */
    int nsgroups, nswrtpc, nrtpcdef;
    ak_stmg_group *sgroups;
    ak_switch_rtpc *swrtpc;
    uint32_t *rtpcdef_id;
    float *rtpcdef_val;
    /* stats */
    int hirc_objects, hirc_errors, hirc_skipped;
    void *arena;               /* allocations of the parse */
} ak_bank;

/* Parses a bank from memory (data stays owned by the caller / mapping). 0 on success. */
int ak_bank_parse(ak_bank *b, const uint8_t *data, size_t size);
void ak_bank_free(ak_bank *b);
/* the WEM header of a media: codec, channels, rate, samples, loop, Vorbis info */
int ak_wem_parse(ak_media *m);

#endif
