/* The stand-in's sound engine: banks, game syncs, events and actions, the actor-mixer and the
 * interactive music hierarchies, voices and the mixer. All state is guarded by one recursive
 * mutex; the mix runs on the audio output's thread (eng_render). */
#ifndef AK_ENGINE_H
#define AK_ENGINE_H

#include "ak_common.h"

#define AK_INVALID_GAME_OBJECT 0xFFFFFFFFFFFFFFFFull

/* AKRESULT values used */
enum { AK_NotImplemented = 0, AK_Success = 1, AK_Fail = 2, AK_PartialSuccess = 3, AK_InvalidParameter = 31,
       AK_IDNotFound = 15, AK_BankReadError = 56, AK_FileNotFound = 66, AK_BankAlreadyLoaded = 69,
       AK_WrongBankVersion = 64, AK_InvalidID = 14 };

/* AkCallbackType bits used */
enum { AK_EndOfEvent = 1, AK_Bank = 0x40000000 };

typedef struct eng_stats {
    uint32_t posted, post_unknown, voices_started, voices_peak, voices_now, voices_dropped, decode_errors;
    uint32_t music_players, music_segments, renders;
    double mix_seconds;        /* CPU time spent mixing */
} eng_stats;

int eng_init(int out_rate);
void eng_term(void);
int eng_is_init(void);
int eng_out_rate(void);
void eng_lock(void);
void eng_unlock(void);

int eng_load_bank_file(const char *path, uint32_t *out_id);
int eng_load_bank_memory(const void *data, uint32_t size, int copy, uint32_t *out_id);
int eng_unload_bank(uint32_t id);
int eng_clear_banks(void);
int eng_bank_loaded(uint32_t id);

/* returns the playing id (0 when the event is unknown) */
uint32_t eng_post_event(uint32_t event_id, uint64_t obj, uint32_t flags, void *cookie, uint32_t playing_id);
int eng_execute_action_on_event(uint32_t event_id, int action, uint64_t obj, int ms, int curve, uint32_t playing_id);
void eng_stop_all(uint64_t obj);           /* AK_INVALID_GAME_OBJECT: every object */
void eng_stop_playing_id(uint32_t pid, int ms);
int eng_set_state(uint32_t group, uint32_t state);
int eng_set_switch(uint32_t group, uint32_t value, uint64_t obj);
int eng_set_rtpc(uint32_t id, float value, uint64_t obj, uint32_t playing_id, int ms);
int eng_reset_rtpc(uint32_t id, uint64_t obj, uint32_t playing_id, int ms);
int eng_get_rtpc(uint32_t id, uint64_t obj, float *out);

int eng_register_obj(uint64_t obj);
int eng_unregister_obj(uint64_t obj);
void eng_unregister_all(void);
int eng_set_position(uint64_t obj, const float pos[3], const float front[3], const float top[3]);
int eng_listener_default(uint64_t obj, int add);
int eng_set_listeners(uint64_t emitter, const uint64_t *l, uint32_t n);
int eng_add_listener(uint64_t emitter, uint64_t l, int add);
int eng_reset_listeners(uint64_t emitter);
void eng_set_panning_rule(int rule);       /* 0 speakers, 1 headphones */
void eng_set_scaling_factor(uint64_t obj, float f);

void eng_set_suspended(int s);
int eng_suspended(void);
/* mixes `frames` stereo frames (interleaved float) */
void eng_render(float *out, int frames);
void eng_get_stats(eng_stats *s);
void eng_set_max_voices(int n);
uint32_t eng_playing_count(void);         /* playing instances alive */
int eng_is_playing_id(uint32_t pid);

void eng_cancel_callbacks_cookie(void *cookie);
void eng_cancel_callbacks_playing(uint32_t pid);

/* callbacks (ak_callbacks.c) */
void cb_post_end_of_event(void *cookie, uint64_t obj, uint32_t playing_id, uint32_t event_id);
void cb_post_bank(void *cookie, uint32_t bank_id, int result);

#endif
