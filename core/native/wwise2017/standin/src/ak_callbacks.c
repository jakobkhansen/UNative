/* The callback serializer: AkCallbackManager.PostCallbacks (C#, every frame) calls
 * AkCallbackSerializer.Lock(), walks the AkSerializedCallbackHeader list through pNext reading
 * pPackage (the callback package's hash code, our "cookie"), eType and GetData() (an
 * AkEventCallbackInfo / AkBankCallbackInfo ... read through their own accessors), then calls
 * Unlock(). The memory layout is ours: every field is read through an exported accessor.
 *
 * Lock() detaches the queued list (the queue's mutex is held only for that), so the engine can
 * keep posting while C# runs the callbacks (which may call back into the engine). */
#include "ak_common.h"
#include "ak_structs.h"
#include "ak_exports.h"
#include "engine.h"

#include <stdlib.h>
#include <string.h>

typedef struct cb_entry {
    ak_AkSerializedCallbackHeader h;  /* first: the header pointer is the entry pointer */
    union {
        ak_AkEventCallbackInfo ev;
        ak_AkBankCallbackInfo bank;
        ak_AkMonitoringCallbackInfo mon;
    } d;
} cb_entry;

static ak_mutex g_qlock;
static int g_qinit, g_active;
static cb_entry *g_head, *g_tail;  /* queued */
static cb_entry *g_reading;        /* handed to C# between Lock and Unlock */
static uint32_t g_local_output;

static void q_init(void)
{
    if (!g_qinit) { ak_mutex_init(&g_qlock); g_qinit = 1; }
}

static void free_list(cb_entry *e)
{
    while (e) {
        cb_entry *n = (cb_entry *)e->h.pNext;
        free(e);
        e = n;
    }
}

static void enqueue(cb_entry *e)
{
    q_init();
    ak_mutex_lock(&g_qlock);
    if (!g_active) { ak_mutex_unlock(&g_qlock); free(e); return; }
    e->h.pNext = NULL;
    if (g_tail) g_tail->h.pNext = e;
    else g_head = e;
    g_tail = e;
    ak_mutex_unlock(&g_qlock);
}

void cb_post_end_of_event(void *cookie, uint64_t obj, uint32_t playing_id, uint32_t event_id)
{
    if (!cookie || !g_active) return; /* C# drops (and logs) a callback whose package it does not know */
    cb_entry *e = (cb_entry *)calloc(1, sizeof *e);
    if (!e) return;
    e->h.pPackage = cookie;
    e->h.eType = AK_EndOfEvent;
    e->d.ev.base_.pCookie = cookie;
    e->d.ev.base_.gameObjID = obj;
    e->d.ev.playingID = playing_id;
    e->d.ev.eventID = event_id;
    enqueue(e);
}

void cb_post_bank(void *cookie, uint32_t bank_id, int result)
{
    if (!cookie || !g_active) return;
    cb_entry *e = (cb_entry *)calloc(1, sizeof *e);
    if (!e) return;
    e->h.pPackage = cookie;
    e->h.eType = AK_Bank;
    e->d.bank.bankID = bank_id;
    e->d.bank.inMemoryBankPtr = NULL;
    e->d.bank.loadResult = result;
    e->d.bank.memPoolId = -1;
    enqueue(e);
}

/* drops queued callbacks of a package (not the ones C# is reading) */
static void q_remove(void *cookie, int bank, uint32_t playing_id, int by_playing)
{
    q_init();
    ak_mutex_lock(&g_qlock);
    cb_entry *prev = NULL, *e = g_head;
    while (e) {
        cb_entry *n = (cb_entry *)e->h.pNext;
        int match = by_playing ? (e->h.eType != AK_Bank && e->d.ev.playingID == playing_id)
                               : (e->h.pPackage == cookie && ((e->h.eType == AK_Bank) == bank));
        if (match) {
            if (prev) prev->h.pNext = n;
            else g_head = n;
            if (g_tail == e) g_tail = prev;
            free(e);
        } else
            prev = e;
        e = n;
    }
    ak_mutex_unlock(&g_qlock);
}

AKAPI(int32_t) CSharp_AkCallbackSerializer_Init(void *a0, uint32_t a1)
{
    (void)a0;
    (void)a1;
    q_init();
    ak_mutex_lock(&g_qlock);
    g_active = 1;
    ak_mutex_unlock(&g_qlock);
    return AK_Success;
}

AKAPI(void) CSharp_AkCallbackSerializer_Term(void)
{
    q_init();
    ak_mutex_lock(&g_qlock);
    g_active = 0;
    free_list(g_head);
    g_head = g_tail = NULL;
    free_list(g_reading);
    g_reading = NULL;
    ak_mutex_unlock(&g_qlock);
}

AKAPI(void *) CSharp_AkCallbackSerializer_Lock(void)
{
    q_init();
    ak_mutex_lock(&g_qlock);
    free_list(g_reading); /* a Lock without Unlock: the old list is done */
    g_reading = g_head;
    g_head = g_tail = NULL;
    cb_entry *r = g_reading;
    ak_mutex_unlock(&g_qlock);
    return r;
}

AKAPI(void) CSharp_AkCallbackSerializer_Unlock(void)
{
    q_init();
    ak_mutex_lock(&g_qlock);
    cb_entry *r = g_reading;
    g_reading = NULL;
    ak_mutex_unlock(&g_qlock);
    free_list(r);
}

AKAPI(void) CSharp_AkCallbackSerializer_SetLocalOutput(uint32_t a0) { g_local_output = a0; }

AKAPI(int32_t) CSharp_AkCallbackSerializer_AudioSourceChangeCallbackFunc(int32_t a0, void *a1)
{
    (void)a0;
    (void)a1;
    return AK_Success;
}

AKAPI(void *) CSharp_AkSerializedCallbackHeader_GetData(void *a0)
{
    return a0 ? (void *)&((cb_entry *)a0)->d : NULL;
}

AKAPI(void) CSharp_CancelEventCallbackCookie(void *a0)
{
    eng_cancel_callbacks_cookie(a0);
    q_remove(a0, 0, 0, 0);
}

AKAPI(void) CSharp_CancelEventCallback(uint32_t a0)
{
    eng_cancel_callbacks_playing(a0);
    q_remove(NULL, 0, a0, 1);
}

AKAPI(void) CSharp_CancelBankCallbackCookie(void *a0) { q_remove(a0, 1, 0, 0); }
