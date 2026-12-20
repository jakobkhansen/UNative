/* AAudio output (Android 8.0+, API 26): a shared, low-latency float stereo stream whose data
 * callback runs the mixer (eng_render). On a disconnect (headphones, BT) the stream is reopened on
 * another thread at the same rate (AAudio resamples when the new device's rate differs). */
#include "output.h"
#include "ak_common.h"
#include "engine.h"

#include <aaudio/AAudio.h>
#include <pthread.h>
#include <string.h>
#include <unistd.h>

static AAudioStream *g_stream;
static int g_rate;
static int g_paused;
static int32_t g_burst, g_xruns, g_bufsize;
static int64_t g_cb_count;
static pthread_mutex_t g_out_lock = PTHREAD_MUTEX_INITIALIZER;
static volatile int g_restarting;

static aaudio_data_callback_result_t data_cb(AAudioStream *s, void *user, void *audio, int32_t frames)
{
    (void)user;
    eng_render((float *)audio, frames);
    /* latency tuning: one more burst of buffer for each new underrun (up to 8 bursts) */
    if ((++g_cb_count & 63) == 0 && g_burst > 0) {
        int32_t x = AAudioStream_getXRunCount(s);
        if (x > g_xruns) {
            g_xruns = x;
            int32_t cap = AAudioStream_getBufferCapacityInFrames(s);
            if (g_bufsize + g_burst <= cap && g_bufsize < 8 * g_burst) {
                g_bufsize = AAudioStream_setBufferSizeInFrames(s, g_bufsize + g_burst);
                AKLOGD("AAudio underrun: buffer now %d frames", g_bufsize);
            }
        }
    }
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

static int open_stream(int want_rate);

/* stops the stream and waits (up to 0.5 s) until its callback has returned for good, then closes it */
static void stop_and_close(void)
{
    if (!g_stream) return;
    AAudioStream_requestStop(g_stream);
    aaudio_stream_state_t st = AAudioStream_getState(g_stream);
    for (int i = 0; i < 5 && st != AAUDIO_STREAM_STATE_STOPPED && st != AAUDIO_STREAM_STATE_DISCONNECTED && st != AAUDIO_STREAM_STATE_CLOSED; i++) {
        aaudio_stream_state_t next = st;
        if (AAudioStream_waitForStateChange(g_stream, st, &next, 100 * 1000 * 1000LL) != AAUDIO_OK) break;
        st = next;
    }
    AAudioStream_close(g_stream);
    g_stream = NULL;
}

static void *restart_thread(void *arg)
{
    (void)arg;
    usleep(100 * 1000);
    pthread_mutex_lock(&g_out_lock);
    stop_and_close();
    if (open_stream(g_rate) == 0 && !g_paused) AAudioStream_requestStart(g_stream);
    pthread_mutex_unlock(&g_out_lock);
    AKLOGI("AAudio stream restarted after a disconnect (%s)", g_stream ? "ok" : "failed");
    g_restarting = 0;
    return NULL;
}

static void error_cb(AAudioStream *s, void *user, aaudio_result_t err)
{
    (void)s;
    (void)user;
    AKLOGW("AAudio error %d (%s)", err, AAudio_convertResultToText(err));
    if (err == AAUDIO_ERROR_DISCONNECTED && !g_restarting) {
        g_restarting = 1;
        pthread_t t;
        if (pthread_create(&t, NULL, restart_thread, NULL) == 0) pthread_detach(t);
        else g_restarting = 0;
    }
}

static int open_stream(int want_rate)
{
    AAudioStreamBuilder *b = NULL;
    if (AAudio_createStreamBuilder(&b) != AAUDIO_OK) return -1;
    AAudioStreamBuilder_setDirection(b, AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setSharingMode(b, AAUDIO_SHARING_MODE_SHARED);
    AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_FLOAT);
    AAudioStreamBuilder_setChannelCount(b, 2);
    AAudioStreamBuilder_setSampleRate(b, want_rate > 0 ? want_rate : AAUDIO_UNSPECIFIED);
    AAudioStreamBuilder_setDataCallback(b, data_cb, NULL);
    AAudioStreamBuilder_setErrorCallback(b, error_cb, NULL);
    aaudio_result_t r = AAudioStreamBuilder_openStream(b, &g_stream);
    AAudioStreamBuilder_delete(b);
    if (r != AAUDIO_OK || !g_stream) {
        AKLOGE("AAudio openStream failed: %s", AAudio_convertResultToText(r));
        g_stream = NULL;
        return -1;
    }
    g_burst = AAudioStream_getFramesPerBurst(g_stream);
    g_bufsize = AAudioStream_setBufferSizeInFrames(g_stream, g_burst * 2);
    g_xruns = AAudioStream_getXRunCount(g_stream);
    AKLOGI("AAudio stream: %d Hz, %d ch, burst %d, buffer %d, perf mode %d, sharing %d", AAudioStream_getSampleRate(g_stream),
           AAudioStream_getChannelCount(g_stream), g_burst, g_bufsize, AAudioStream_getPerformanceMode(g_stream),
           AAudioStream_getSharingMode(g_stream));
    return 0;
}

int out_open(int *rate)
{
    pthread_mutex_lock(&g_out_lock);
    int r = g_stream ? 0 : open_stream(0);
    if (r == 0) {
        g_rate = AAudioStream_getSampleRate(g_stream);
        if (g_rate <= 0) g_rate = 48000;
        *rate = g_rate;
    }
    pthread_mutex_unlock(&g_out_lock);
    return r;
}

int out_start(void)
{
    pthread_mutex_lock(&g_out_lock);
    int r = g_stream ? AAudioStream_requestStart(g_stream) : -1;
    g_paused = 0;
    pthread_mutex_unlock(&g_out_lock);
    return r == AAUDIO_OK ? 0 : -1;
}

void out_pause(int pause)
{
    pthread_mutex_lock(&g_out_lock);
    g_paused = pause;
    if (g_stream) {
        if (pause) AAudioStream_requestPause(g_stream);
        else AAudioStream_requestStart(g_stream);
    }
    pthread_mutex_unlock(&g_out_lock);
}

void out_close(void)
{
    pthread_mutex_lock(&g_out_lock);
    stop_and_close();
    pthread_mutex_unlock(&g_out_lock);
}

const char *out_name(void) { return "aaudio"; }
