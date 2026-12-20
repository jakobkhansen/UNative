// hle_alsa.cpp -- ALSA PCM playback without ALSA.
//
// A program's audio thread opens a PCM, negotiates rate, channels and buffer
// sizes, then loops: wait for room, mix, write. Here the PCM is a device
// that drains in real time at the negotiated rate, so the program's thread
// is paced exactly as on real hardware, and what it writes goes to the host
// (rt_host_audio), which plays it. Only interleaved S16 is offered, which is
// what games ask for.

#include "rt.h"
#include "rt_host.h"

#include <errno.h>
#include <time.h>

#include <mutex>

namespace {

struct Pcm {
    std::mutex lock;
    unsigned rate = 48000, channels = 2;
    uint64_t buffer = 4096, period = 1024, avail_min = 1024;
    bool nonblock = false;
    double fill = 0;           // frames queued in the "device"
    double last = 0;
};

constexpr int kFormatS16LE = 2;

double now_s() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + ts.tv_nsec * 1e-9;
}

/* Drains what the device has played since the last look. */
void drain(Pcm* p) {
    double t = now_s();
    if (p->last > 0) {
        p->fill -= (t - p->last) * p->rate;
        if (p->fill < 0) p->fill = 0;
    }
    p->last = t;
}

double space(Pcm* p) { return (double)p->buffer - p->fill; }

void sleep_frames(Pcm* p, double frames) {
    double s = frames / p->rate;
    if (s < 0.0005) s = 0.0005;
    struct timespec ts = {(time_t)s, (long)((s - (time_t)s) * 1e9)};
    nanosleep(&ts, nullptr);
}

Pcm* pcm(Ctx* c) { return (Pcm*)PTR(c->rdi); }

} // namespace

HLE(snd_pcm_open) {
    // **pcm, name, stream, mode
    auto* p = new Pcm();
    ST64(A0, (uint64_t)(uintptr_t)p);
    rt_log("alsa: opened %s", CSTR(A1));
    RET(0);
}
HLE(snd_pcm_close) { delete pcm(c); RET(0); }
HLE(snd_pcm_nonblock) { pcm(c)->nonblock = A1 != 0; RET(0); }
HLE(snd_pcm_drop) { Pcm* p = pcm(c); std::lock_guard<std::mutex> l(p->lock); p->fill = 0; RET(0); }
HLE(snd_pcm_drain) { RET(0); }
HLE(snd_pcm_recover) { RET(0); }

HLE(snd_pcm_hw_params_sizeof) { RET(512); }
HLE(snd_pcm_sw_params_sizeof) { RET(256); }
HLE(snd_pcm_hw_params_any) { ST64(A1, A0); RET(0); }   // the params block remembers its PCM
HLE(snd_pcm_hw_params_set_access) { RET(0); }
HLE(snd_pcm_hw_params_set_format) { RET((int)A2 == kFormatS16LE ? 0 : -EINVAL); }
HLE(snd_pcm_hw_params_set_channels) { pcm(c)->channels = (unsigned)A2; RET(0); }
HLE(snd_pcm_hw_params_set_rate) { pcm(c)->rate = (unsigned)A2; RET(0); }
HLE(snd_pcm_hw_params_set_rate_near) { pcm(c)->rate = LD32(A2); RET(0); }
HLE(snd_pcm_hw_params_set_rate_resample) { RET(0); }
HLE(snd_pcm_hw_params_set_buffer_size_near) { pcm(c)->buffer = LD64(A2); RET(0); }
HLE(snd_pcm_hw_params_set_period_size_near) { pcm(c)->period = LD64(A2); RET(0); }
HLE(snd_pcm_hw_params) {
    Pcm* p = pcm(c);
    rt_log("alsa: %u Hz, %u channels, buffer %llu, period %llu", p->rate, p->channels,
           (unsigned long long)p->buffer, (unsigned long long)p->period);
    // The parameters live in the PCM here; the program's params block is
    // read back through the getters below, which find the PCM through it.
    ST64(A1, (uint64_t)(uintptr_t)p);
    RET(0);
}
/* Getters take only the params block: the hw_params call left the PCM in its first word. */
static Pcm* from_params(uint64_t params) { return (Pcm*)PTR(LD64(params)); }
HLE(snd_pcm_hw_params_get_rate) { Pcm* p = from_params(A0); ST32(A1, p ? p->rate : 48000); if (A2) ST32(A2, 0); RET(0); }
HLE(snd_pcm_hw_params_get_buffer_size) { Pcm* p = from_params(A0); ST64(A1, p ? p->buffer : 4096); RET(0); }
HLE(snd_pcm_hw_params_get_period_size) { Pcm* p = from_params(A0); ST64(A1, p ? p->period : 1024); if (A2) ST32(A2, 0); RET(0); }
HLE(snd_pcm_hw_params_get_buffer_size_min) { ST64(A1, 256); RET(0); }
HLE(snd_pcm_hw_params_get_buffer_size_max) { ST64(A1, 65536); RET(0); }
HLE(snd_pcm_hw_params_get_period_size_min) { ST64(A1, 64); if (A2) ST32(A2, 0); RET(0); }
HLE(snd_pcm_hw_params_get_period_size_max) { ST64(A1, 16384); if (A2) ST32(A2, 0); RET(0); }
HLE(snd_pcm_sw_params_current) { RET(0); }
HLE(snd_pcm_sw_params_set_avail_min) { pcm(c)->avail_min = A2; RET(0); }
HLE(snd_pcm_sw_params) { RET(0); }

HLE(snd_pcm_wait) {
    // Ready when a period fits, or after the timeout.
    Pcm* p = pcm(c);
    int timeout = (int)A1;
    double deadline = now_s() + (timeout < 0 ? 1e9 : timeout / 1000.0);
    for (;;) {
        double room;
        {
            std::lock_guard<std::mutex> l(p->lock);
            drain(p);
            room = space(p);
        }
        double need = (double)(p->avail_min ? p->avail_min : p->period);
        if (room >= need) { RET(1); return; }
        if (now_s() >= deadline) { RET(0); return; }
        sleep_frames(p, need - room);
    }
}

HLE(snd_pcm_writei) {
    // pcm, buffer, frames
    Pcm* p = pcm(c);
    const int16_t* data = (const int16_t*)PTR(A1);
    uint64_t frames = A2, done = 0;
    while (done < frames) {
        uint64_t n;
        {
            std::lock_guard<std::mutex> l(p->lock);
            drain(p);
            double room = space(p);
            n = room > 0 ? (uint64_t)room : 0;
            if (n > frames - done) n = frames - done;
            p->fill += (double)n;
        }
        if (n) {
            rt_host_audio(data + done * p->channels, (int)n, (int)p->channels, (int)p->rate);
            done += n;
            continue;
        }
        if (p->nonblock) break;
        sleep_frames(p, (double)p->period / 2);
    }
    RET(done ? (int64_t)done : (int64_t)-EAGAIN);
}
