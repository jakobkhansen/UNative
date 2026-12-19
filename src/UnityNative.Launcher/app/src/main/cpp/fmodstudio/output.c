#include "output.h"

#include <aaudio/AAudio.h>
#include <android/log.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <unistd.h>

#include "darwin.h"

#define FMOD_OK 0
#define FMOD_ERR_INVALID_PARAM 31
#define FMOD_ERR_OUTPUT_INIT 51
#define FMOD_SPEAKERMODE_STEREO 3
#define FMOD_SOUND_FORMAT_PCMFLOAT 5
#define FMOD_OUTPUT_PLUGIN_VERSION 5
#define FMOD_OUTPUT_METHOD_MIX_DIRECT 0

typedef int fmod_result;
typedef struct fmod_output_state fmod_output_state;

struct fmod_output_state {
    void *plugindata;
    fmod_result (*readfrommixer)(fmod_output_state *state, void *buffer, unsigned int length);
    void *alloc;
    void *free;
    void *log;
    void *copyport;
    void *requestreset;
};

struct fmod_output_description {
    unsigned int apiversion;
    const char *name;
    unsigned int version;
    unsigned int method;
    fmod_result (*getnumdrivers)(fmod_output_state *, int *);
    fmod_result (*getdriverinfo)(fmod_output_state *, int, char *, int, void *, int *, int *, int *);
    fmod_result (*init)(fmod_output_state *, int, unsigned int, int *, int *, int *, int *, int, int *, int *, void *);
    fmod_result (*start)(fmod_output_state *);
    fmod_result (*stop)(fmod_output_state *);
    fmod_result (*close)(fmod_output_state *);
    fmod_result (*update)(fmod_output_state *);
    fmod_result (*gethandle)(fmod_output_state *, void **);
    void *mixer;
    void *object3dgetinfo;
    void *object3dalloc;
    void *object3dfree;
    void *object3dupdate;
    void *openport;
    void *closeport;
    void *devicelistchanged;
};

struct output {
    fmod_output_state *state;
    AAudioStream *stream;
    int rate;
    int channels;
    int block;
    float *buffer;
    pthread_t thread;
    int thread_started;
    volatile int running;
    uint64_t frames;
};

static int open_stream(struct output *o) {
    AAudioStreamBuilder *builder = NULL;
    if (AAudio_createStreamBuilder(&builder) != AAUDIO_OK) return -1;
    AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_FLOAT);
    AAudioStreamBuilder_setChannelCount(builder, 2);
    AAudioStreamBuilder_setSampleRate(builder, o->rate);
    AAudioStreamBuilder_setSharingMode(builder, AAUDIO_SHARING_MODE_SHARED);
    AAudioStreamBuilder_setPerformanceMode(builder, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    aaudio_result_t r = AAudioStreamBuilder_openStream(builder, &o->stream);
    AAudioStreamBuilder_delete(builder);
    if (r != AAUDIO_OK) {
        fmodbridge_log(ANDROID_LOG_ERROR, "AAudio stream open failed: %s", AAudio_convertResultToText(r));
        o->stream = NULL;
        return -1;
    }
    o->rate = AAudioStream_getSampleRate(o->stream);
    o->channels = AAudioStream_getChannelCount(o->stream);
    int32_t capacity = AAudioStream_getBufferCapacityInFrames(o->stream);
    int32_t want = o->block * 2 + AAudioStream_getFramesPerBurst(o->stream);
    AAudioStream_setBufferSizeInFrames(o->stream, want < capacity ? want : capacity);
    fmodbridge_log(ANDROID_LOG_INFO, "AAudio stream: %d Hz, %d channels, %d-frame blocks, buffer %d of %d frames", o->rate,
             o->channels, o->block, AAudioStream_getBufferSizeInFrames(o->stream), capacity);
    return 0;
}

static void close_stream(struct output *o) {
    if (!o->stream) return;
    AAudioStream_requestStop(o->stream);
    AAudioStream_close(o->stream);
    o->stream = NULL;
}

static void *mix_thread(void *arg) {
    struct output *o = arg;
    setpriority(PRIO_PROCESS, (id_t)gettid(), -16);
    int errors = 0, reports = 0;
    uint64_t next_report = (uint64_t)o->rate * 2;
    float peak = 0;
    while (o->running) {
        o->state->readfrommixer(o->state, o->buffer, (unsigned int)o->block);
        for (int i = 0; i < o->block * 2; i++) {
            float v = o->buffer[i] < 0 ? -o->buffer[i] : o->buffer[i];
            if (v > peak) peak = v;
        }
        if (!o->stream) {
            usleep((useconds_t)((int64_t)o->block * 1000000 / o->rate));
            continue;
        }
        aaudio_result_t r = AAudioStream_write(o->stream, o->buffer, o->block, 250000000LL);
        if (r >= 0) {
            o->frames += (uint64_t)r;
            if (o->frames >= next_report) {
                fmodbridge_log(ANDROID_LOG_INFO, "output: %.1f s written, peak %.3f, %d underruns", (double)o->frames / o->rate,
                         peak, AAudioStream_getXRunCount(o->stream));
                peak = 0;
                next_report = o->frames + (uint64_t)o->rate * (++reports < 6 ? 5 : 300);
            }
            continue;
        }
        if (errors++ < 5) fmodbridge_log(ANDROID_LOG_WARN, "AAudio write failed: %s", AAudio_convertResultToText(r));
        if (r == AAUDIO_ERROR_DISCONNECTED) {
            int rate = o->rate;
            close_stream(o);
            if (!open_stream(o)) {
                if (o->rate != rate) fmodbridge_log(ANDROID_LOG_WARN, "reopened AAudio at %d Hz instead of %d", o->rate, rate);
                o->rate = rate;
                AAudioStream_requestStart(o->stream);
            }
        } else {
            usleep(10000);
        }
    }
    return NULL;
}

static fmod_result out_getnumdrivers(fmod_output_state *state, int *count) {
    (void)state;
    *count = 1;
    return FMOD_OK;
}

static fmod_result out_getdriverinfo(fmod_output_state *state, int id, char *name, int namelen, void *guid, int *rate,
                                     int *speakermode, int *channels) {
    (void)state;
    if (id != 0) return FMOD_ERR_INVALID_PARAM;
    if (name && namelen > 0) {
        strncpy(name, "Android AAudio", (size_t)namelen - 1);
        name[namelen - 1] = 0;
    }
    if (guid) memset(guid, 0, 16);
    if (rate) *rate = 48000;
    if (speakermode) *speakermode = FMOD_SPEAKERMODE_STEREO;
    if (channels) *channels = 2;
    return FMOD_OK;
}

static fmod_result out_init(fmod_output_state *state, int driver, unsigned int flags, int *rate, int *speakermode,
                            int *channels, int *format, int block, int *numbuffers, int *additional, void *extra) {
    (void)driver;
    (void)flags;
    (void)numbuffers;
    (void)additional;
    (void)extra;
    struct output *o = calloc(1, sizeof *o);
    if (!o) return FMOD_ERR_OUTPUT_INIT;
    o->state = state;
    o->block = block > 0 ? block : 1024;
    o->rate = rate && *rate > 0 ? *rate : 48000;
    o->buffer = calloc((size_t)o->block * 2, sizeof(float));
    if (!o->buffer || open_stream(o) || o->channels != 2) {
        close_stream(o);
        free(o->buffer);
        free(o);
        return FMOD_ERR_OUTPUT_INIT;
    }
    *rate = o->rate;
    *speakermode = FMOD_SPEAKERMODE_STEREO;
    *channels = 2;
    *format = FMOD_SOUND_FORMAT_PCMFLOAT;
    state->plugindata = o;
    return FMOD_OK;
}

static fmod_result out_start(fmod_output_state *state) {
    struct output *o = state->plugindata;
    if (o->thread_started) return FMOD_OK;
    if (!o->stream && open_stream(o)) return FMOD_ERR_OUTPUT_INIT;
    AAudioStream_requestStart(o->stream);
    o->running = 1;
    if (pthread_create(&o->thread, NULL, mix_thread, o)) {
        o->running = 0;
        return FMOD_ERR_OUTPUT_INIT;
    }
    pthread_setname_np(o->thread, "FMOD AAudio");
    o->thread_started = 1;
    return FMOD_OK;
}

static fmod_result out_stop(fmod_output_state *state) {
    struct output *o = state->plugindata;
    if (!o->thread_started) return FMOD_OK;
    o->running = 0;
    pthread_join(o->thread, NULL);
    o->thread_started = 0;
    if (o->stream) AAudioStream_requestStop(o->stream);
    return FMOD_OK;
}

static fmod_result out_close(fmod_output_state *state) {
    struct output *o = state->plugindata;
    if (!o) return FMOD_OK;
    out_stop(state);
    close_stream(o);
    free(o->buffer);
    free(o);
    state->plugindata = NULL;
    return FMOD_OK;
}

static fmod_result out_update(fmod_output_state *state) {
    (void)state;
    return FMOD_OK;
}

static fmod_result out_gethandle(fmod_output_state *state, void **handle) {
    struct output *o = state->plugindata;
    *handle = o ? o->stream : NULL;
    return FMOD_OK;
}

static const struct fmod_output_description description = {
    .apiversion = FMOD_OUTPUT_PLUGIN_VERSION,
    .name = "Android AAudio",
    .version = 1,
    .method = FMOD_OUTPUT_METHOD_MIX_DIRECT,
    .getnumdrivers = out_getnumdrivers,
    .getdriverinfo = out_getdriverinfo,
    .init = out_init,
    .start = out_start,
    .stop = out_stop,
    .close = out_close,
    .update = out_update,
    .gethandle = out_gethandle,
};

const void *fmodbridge_output_description(void) { return &description; }
