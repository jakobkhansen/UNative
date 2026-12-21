// win_dsound.cpp -- DirectSound 8: the sound card a program plays through.
//
// A program makes a primary buffer (the card's output) and secondary
// buffers it fills with sound -- a stream it keeps writing ahead of the play
// cursor, or a sound played once -- each with its own format, rate, volume
// and pan. Here a buffer's sound is in the program's memory, and a mixer
// thread is the card: kept a little ahead of the host's output (as much as
// rt_host_audio_queued says is still to play, never faster than real time),
// it reads every playing buffer at its play cursor, converts and resamples
// it to the host's 48 kHz stereo, mixes, and moves the cursors on -- so the
// program sees them move in real time and paces itself by them, as on a PC
// -- and it signals the position notifications the program asked for.
// DirectSoundCreate(8) and CoCreateInstance both make one.
//
// From DirectSound's documentation (dsound.h, mmreg.h).

#include "win.h"
#include "../src/rt_host.h"

#include <math.h>
#include <time.h>

#include <memory>
#include <thread>

namespace {

enum : uint32_t {
    DS_OK = 0, DSERR_GENERIC = 0x80004005u, DSERR_INVALIDPARAM = 0x80070057u, DSERR_NOINTERFACE = 0x80004002u,
    DSERR_UNSUPPORTED = 0x80004001u, DSERR_NOAGGREGATION = 0x80040110u, DSERR_CONTROLUNAVAIL = 0x8878001Eu,
    DSERR_INVALIDCALL = 0x88780032u, DSERR_PRIOLEVELNEEDED = 0x88780046u, DSERR_BADFORMAT = 0x88780064u,
    DSERR_NODRIVER = 0x88780078u, DSERR_OBJECTNOTFOUND = 0x88781161u,
};
enum : uint32_t {   // DSBCAPS_*
    PRIMARYBUFFER = 0x1, CTRL3D = 0x10, CTRLFREQUENCY = 0x20, CTRLPAN = 0x40, CTRLVOLUME = 0x80,
    CTRLPOSITIONNOTIFY = 0x100, LOCSOFTWARE = 0x8,
};
constexpr uint32_t kOffsetStop = 0xFFFFFFFFu;   // DSBPN_OFFSETSTOP

const char kIUnknown[] = "{00000000-0000-0000-C000-000000000046}";
const char kIDirectSound[] = "{279AFA83-4981-11CE-A521-0020AF0BE560}";
const char kIDirectSound8[] = "{C50A7E93-F395-4834-9EF6-7FA99DE50966}";
const char kIBuffer[] = "{279AFA85-4981-11CE-A521-0020AF0BE560}";
const char kIBuffer8[] = "{6825A449-7524-4D82-920F-50E36AB3AB1E}";
const char kINotify[] = "{B0210783-89CD-11D0-AF08-00A0C925CD16}";
const char kSubtypePcm[] = "{00000001-0000-0010-8000-00AA00389B71}";
const char kSubtypeFloat[] = "{00000003-0000-0010-8000-00AA00389B71}";
const char kDefaultPlayback[] = "{DEF00000-9C6D-47ED-AAF1-4DDA8F2B5C03}";
const char kDefaultVoicePlayback[] = "{DEF00002-9C6D-47ED-AAF1-4DDA8F2B5C03}";
// The one output device there is (its id is ours: any fixed GUID will do).
const char kDevice[] = "{6B2E4F1A-3C5D-4E7F-8A9B-0C1D2E3F4A5B}";

constexpr int kRate = 48000;     // the host's output: 48 kHz stereo S16
constexpr int kAhead = 2048;     // frames kept queued at the host (43 ms)

/* WAVEFORMATEX (and WAVEFORMATEXTENSIBLE), as the mixer reads it. */
struct Format {
    bool is_float = false;
    uint32_t channels = 2, rate = 44100, bits = 16, block = 4;
    std::vector<uint8_t> raw;   // as the program gave it, for GetFormat
};

bool read_format(uint32_t p, Format* f) {
    if (!p) return false;
    uint16_t tag = LD16(p), cb = tag == 1 ? 0 : LD16(p + 16);
    f->channels = LD16(p + 2);
    f->rate = LD32(p + 4);
    f->block = LD16(p + 12);
    f->bits = LD16(p + 14);
    f->is_float = tag == 3;
    if (tag == 0xFFFE) {   // WAVE_FORMAT_EXTENSIBLE: the kind is its SubFormat
        if (cb < 22) return false;
        if (win_guid_is(p + 24, kSubtypeFloat)) f->is_float = true;
        else if (!win_guid_is(p + 24, kSubtypePcm)) return false;
    } else if (tag != 1 && tag != 3) {
        return false;
    }
    if (f->channels < 1 || f->channels > 8 || f->rate < 100 || f->rate > 384000) return false;
    if (f->is_float ? f->bits != 32 : (f->bits != 8 && f->bits != 16 && f->bits != 24 && f->bits != 32)) return false;
    if (f->block != f->channels * f->bits / 8) return false;
    f->raw.assign((uint8_t*)G2H(p), (uint8_t*)G2H(p) + 18 + cb);
    if (tag == 1) f->raw[16] = f->raw[17] = 0;   // a PCMWAVEFORMAT has no cbSize
    return true;
}

/* A plain WAVEFORMATEX for [f], as GetFormat returns it. */
void make_raw(Format* f) {
    f->raw.assign(18, 0);
    uint8_t* r = f->raw.data();
    uint16_t tag = f->is_float ? 3 : 1, ch = (uint16_t)f->channels, block = (uint16_t)f->block, bits = (uint16_t)f->bits;
    uint32_t avg = f->rate * f->block;
    memcpy(r, &tag, 2);
    memcpy(r + 2, &ch, 2);
    memcpy(r + 4, &f->rate, 4);
    memcpy(r + 8, &avg, 4);
    memcpy(r + 12, &block, 2);
    memcpy(r + 14, &bits, 2);
}

const char* describe(const Format& f) {
    static char s[64];
    snprintf(s, sizeof s, "%u Hz, %u channel%s, %u-bit %s", f.rate, f.channels, f.channels == 1 ? "" : "s", f.bits,
             f.is_float ? "float" : "PCM");
    return s;
}

struct Buffer {
    uint32_t obj = 0, notify = 0;      // its COM objects in the program's memory
    bool primary = false;
    uint32_t flags = 0;
    uint32_t data = 0, bytes = 0;      // the sound, in the program's memory
    std::shared_ptr<uint32_t> owner;   // the sound's memory, shared with duplicates
    Format fmt;
    uint32_t freq = 0;                 // SetFrequency; 0 for the format's own
    int32_t volume = 0, pan = 0;       // hundredths of a decibel
    bool playing = false, looping = false;
    double pos = 0;                    // the play cursor in frames (the fraction is the resampler's)
    std::vector<std::pair<uint32_t, uint32_t>> notes;   // offset in bytes, event handle
};

std::mutex g_lock;   // every buffer's state
std::map<uint32_t, Buffer*> g_buffers;   // by COM object
std::once_flag g_mixer_once;
int g_logged;

Buffer* buffer_of(uint32_t obj) {
    auto it = g_buffers.find(obj);
    return it == g_buffers.end() ? nullptr : it->second;
}

double now_s() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + ts.tv_nsec * 1e-9;
}

/* ── the mixer ──────────────────────────────────────────────────────────── */

float sample(const uint8_t* p, uint32_t bits, bool is_float, uint32_t ch) {
    switch (bits) {
    case 8: return ((int)p[ch] - 128) * (1.0f / 128);
    case 16: { int16_t v; memcpy(&v, p + 2 * ch, 2); return v * (1.0f / 32768); }
    case 24: { const uint8_t* q = p + 3 * ch; int32_t v = (int32_t)((uint32_t)q[0] << 8 | (uint32_t)q[1] << 16 | (uint32_t)q[2] << 24);
               return v * (1.0f / 2147483648.0f); }
    default:
        if (is_float) { float v; memcpy(&v, p + 4 * ch, 4); return v; }
        { int32_t v; memcpy(&v, p + 4 * ch, 4); return v * (1.0f / 2147483648.0f); }
    }
}

/* A frame as stereo: surround channels (in WAVEFORMATEXTENSIBLE's order:
 * front left, right, centre, LFE, back or side pairs) folded into the front. */
void frame_at(const Buffer* b, const uint8_t* base, size_t i, float* l, float* r) {
    const Format& f = b->fmt;
    const uint8_t* p = base + i * f.block;
    float s[8];
    for (uint32_t ch = 0; ch < f.channels; ch++) s[ch] = sample(p, f.bits, f.is_float, ch);
    const float k = 0.7071f;
    switch (f.channels) {
    case 1: *l = *r = s[0]; break;
    case 2: *l = s[0]; *r = s[1]; break;
    case 3: *l = s[0] + k * s[2]; *r = s[1] + k * s[2]; break;
    case 4: *l = s[0] + k * s[2]; *r = s[1] + k * s[3]; break;
    case 5: *l = s[0] + k * (s[2] + s[3]); *r = s[1] + k * (s[2] + s[4]); break;
    case 6: *l = s[0] + k * (s[2] + s[4]); *r = s[1] + k * (s[2] + s[5]); break;
    case 7: *l = s[0] + k * (s[2] + s[4]); *r = s[1] + k * (s[2] + s[5]); break;
    default: *l = s[0] + k * (s[2] + s[4] + s[6]); *r = s[1] + k * (s[2] + s[5] + s[7]); break;
    }
}

/* Whether the cursor, moving [span] frames on from [from], passes [at] (all
 * in frames, in a buffer of [frames]). */
bool passes(double from, double span, double at, double frames) {
    double d = fmod(at - from, frames);
    if (d <= 0) d += frames;
    return d <= span;
}

/* Mixes [n] frames of [b] into [mix] and moves its cursor on. */
void mix_buffer(Buffer* b, float* mix, int n, std::vector<uint32_t>& events) {
    const Format& f = b->fmt;
    size_t frames = b->bytes / f.block;
    if (!frames) return;
    const uint8_t* base = (const uint8_t*)G2H(b->data);
    double step = (double)(b->freq ? b->freq : f.rate) / kRate;
    float gain = b->volume <= -10000 ? 0.0f : powf(10.0f, b->volume / 2000.0f);
    float gl = gain * (b->pan > 0 ? powf(10.0f, -b->pan / 2000.0f) : 1.0f);
    float gr = gain * (b->pan < 0 ? powf(10.0f, b->pan / 2000.0f) : 1.0f);
    double start = b->pos, pos = b->pos;
    bool ended = false;
    int i = 0;
    for (; i < n; i++) {
        if (pos >= frames) {
            if (!b->looping) { ended = true; break; }
            pos -= frames;
        }
        size_t i0 = (size_t)pos, i1 = i0 + 1;
        if (i1 >= frames) i1 = b->looping ? 0 : i0;
        float frac = (float)(pos - i0), l0, r0, l1, r1;
        frame_at(b, base, i0, &l0, &r0);
        if (frac > 0) {
            frame_at(b, base, i1, &l1, &r1);
            l0 += (l1 - l0) * frac;
            r0 += (r1 - r0) * frac;
        }
        mix[2 * i] += l0 * gl;
        mix[2 * i + 1] += r0 * gr;
        pos += step;
    }
    double span = i * step;
    for (auto& note : b->notes)
        if (note.first != kOffsetStop && passes(start, ended ? frames - start : span, (double)(note.first / f.block), (double)frames))
            events.push_back(note.second);
    if (ended) {
        b->playing = false;
        b->pos = 0;
        for (auto& note : b->notes) if (note.first == kOffsetStop) events.push_back(note.second);
    } else {
        b->pos = fmod(pos, (double)frames);
    }
}

void mixer() {
    std::vector<float> mix;
    std::vector<int16_t> out;
    std::vector<uint32_t> events;
    double allowance = kAhead, last = now_s();
    for (;;) {
        struct timespec ts = {0, 4000000};
        nanosleep(&ts, nullptr);
        // As much as the host has played since the last look, and never faster
        // than real time (a host that cannot play still sees the cursors move
        // at the rate a card would).
        double t = now_s();
        allowance = fmin(allowance + (t - last) * kRate * 1.01, kAhead);
        last = t;
        int n = kAhead - rt_host_audio_queued();
        if (n > (int)allowance) n = (int)allowance;
        if (n < 128) continue;
        allowance -= n;
        mix.assign((size_t)n * 2, 0.0f);
        events.clear();
        {
            std::lock_guard<std::mutex> l(g_lock);
            for (auto& kv : g_buffers)
                if (kv.second->playing && !kv.second->primary) mix_buffer(kv.second, mix.data(), n, events);
        }
        for (uint32_t e : events) win_event_set(e);
        out.resize(mix.size());
        for (size_t i = 0; i < mix.size(); i++) {
            float v = mix[i] * 32767.0f;
            out[i] = (int16_t)(v > 32767.0f ? 32767 : v < -32768.0f ? -32768 : (int)v);
        }
        rt_host_audio(out.data(), n, 2, kRate);
    }
}

/* ── IDirectSoundBuffer8 and IDirectSoundNotify ────────────────────────── */

uint32_t buffer_vtable();
uint32_t notify_vtable();

uint32_t new_buffer(Buffer* b) {
    b->obj = win_com_object(buffer_vtable(), 12);
    g_buffers[b->obj] = b;
    return b->obj;
}

uint32_t buf_query_interface(Ctx* c, const uint32_t* a) {
    std::lock_guard<std::mutex> l(g_lock);
    Buffer* b = buffer_of(a[0]);
    if (b && (win_guid_is(a[1], kIUnknown) || win_guid_is(a[1], kIBuffer) || win_guid_is(a[1], kIBuffer8))) {
        ST32(a[2], a[0]);
        win_com_add_ref(c, a);
        return DS_OK;
    }
    if (b && !b->primary && win_guid_is(a[1], kINotify)) {
        if (!b->notify) {
            b->notify = win_com_object(notify_vtable(), 12);
            ST32(b->notify + 8, b->obj);
        }
        ST32(a[2], b->notify);
        win_com_add_ref(c, a);   // the notify interface counts on the buffer
        return DS_OK;
    }
    if (a[2]) ST32(a[2], 0);
    return DSERR_NOINTERFACE;
}

uint32_t buf_release(Ctx*, const uint32_t* a) {
    uint32_t n = LD32(a[0] + 4);
    if (n) n--;
    ST32(a[0] + 4, n);
    if (n) return n;
    std::lock_guard<std::mutex> l(g_lock);
    Buffer* b = buffer_of(a[0]);
    if (!b) return 0;
    g_buffers.erase(a[0]);
    if (b->owner.use_count() == 1) win_free(b->data);
    if (b->notify) win_free(b->notify);
    win_free(b->obj);
    delete b;
    return 0;
}

/* DSBCAPS: dwSize, dwFlags, dwBufferBytes, dwUnlockTransferRate, dwPlayCpuOverhead. */
uint32_t buf_caps(Ctx*, const uint32_t* a) {
    if (!a[1] || LD32(a[1]) < 20) return DSERR_INVALIDPARAM;
    std::lock_guard<std::mutex> l(g_lock);
    Buffer* b = buffer_of(a[0]);
    if (!b) return DSERR_INVALIDPARAM;
    ST32(a[1] + 4, b->flags | LOCSOFTWARE);
    ST32(a[1] + 8, b->bytes);
    ST32(a[1] + 12, 0);
    ST32(a[1] + 16, 0);
    return DS_OK;
}

/* The play cursor, and the write cursor 10 ms after it: what is between
 * them is about to be played and must not be written. */
uint32_t buf_position(Ctx*, const uint32_t* a) {
    std::lock_guard<std::mutex> l(g_lock);
    Buffer* b = buffer_of(a[0]);
    if (!b) return DSERR_INVALIDPARAM;
    uint32_t play = b->primary ? 0 : (uint32_t)b->pos * b->fmt.block, write = play;
    if (b->playing && !b->primary) write = (play + ((b->freq ? b->freq : b->fmt.rate) / 100) * b->fmt.block) % b->bytes;
    if (a[1]) ST32(a[1], play);
    if (a[2]) ST32(a[2], write);
    return DS_OK;
}

uint32_t buf_get_format(Ctx*, const uint32_t* a) {
    std::lock_guard<std::mutex> l(g_lock);
    Buffer* b = buffer_of(a[0]);
    if (!b) return DSERR_INVALIDPARAM;
    uint32_t size = (uint32_t)b->fmt.raw.size();
    if (a[1]) {
        if (a[2] < size) return DSERR_INVALIDPARAM;
        memcpy(G2H(a[1]), b->fmt.raw.data(), size);
    }
    if (a[3]) ST32(a[3], size);
    return DS_OK;
}

uint32_t buf_get_volume(Ctx*, const uint32_t* a) {
    std::lock_guard<std::mutex> l(g_lock);
    Buffer* b = buffer_of(a[0]);
    if (!b || !a[1]) return DSERR_INVALIDPARAM;
    ST32(a[1], (uint32_t)b->volume);
    return DS_OK;
}
uint32_t buf_get_pan(Ctx*, const uint32_t* a) {
    std::lock_guard<std::mutex> l(g_lock);
    Buffer* b = buffer_of(a[0]);
    if (!b || !a[1]) return DSERR_INVALIDPARAM;
    ST32(a[1], (uint32_t)b->pan);
    return DS_OK;
}
uint32_t buf_get_frequency(Ctx*, const uint32_t* a) {
    std::lock_guard<std::mutex> l(g_lock);
    Buffer* b = buffer_of(a[0]);
    if (!b || !a[1]) return DSERR_INVALIDPARAM;
    ST32(a[1], b->freq ? b->freq : b->fmt.rate);
    return DS_OK;
}

/* DSBSTATUS_PLAYING 1, _LOOPING 4, _LOCSOFTWARE 0x10. */
uint32_t buf_status(Ctx*, const uint32_t* a) {
    std::lock_guard<std::mutex> l(g_lock);
    Buffer* b = buffer_of(a[0]);
    if (!b || !a[1]) return DSERR_INVALIDPARAM;
    ST32(a[1], b->playing ? (1u | (b->looping ? 4u : 0u) | 0x10u) : 0u);
    return DS_OK;
}

uint32_t buf_initialize(Ctx*, const uint32_t*) { return 0x88780082u; }   // DSERR_ALREADYINITIALIZED

/* Lock: the region's one or two parts (where it wraps); the memory is the
 * buffer's own, so Unlock has nothing to do. */
uint32_t buf_lock(Ctx*, const uint32_t* a) {
    std::lock_guard<std::mutex> l(g_lock);
    Buffer* b = buffer_of(a[0]);
    if (!b || !a[3] || !a[4]) return DSERR_INVALIDPARAM;
    if (b->primary) return DSERR_PRIOLEVELNEEDED;
    uint32_t offset = a[1], bytes = a[2];
    if (a[7] & 1) {   // DSBLOCK_FROMWRITECURSOR
        offset = (uint32_t)b->pos * b->fmt.block;
        if (b->playing) offset = (offset + ((b->freq ? b->freq : b->fmt.rate) / 100) * b->fmt.block) % b->bytes;
    }
    if (a[7] & 2) bytes = b->bytes;   // DSBLOCK_ENTIREBUFFER
    if (offset >= b->bytes || bytes == 0 || bytes > b->bytes) return DSERR_INVALIDPARAM;
    uint32_t first = bytes < b->bytes - offset ? bytes : b->bytes - offset;
    ST32(a[3], b->data + offset);
    ST32(a[4], first);
    if (a[5]) ST32(a[5], first < bytes ? b->data : 0);
    if (a[6]) ST32(a[6], bytes - first);
    return DS_OK;
}

uint32_t buf_play(Ctx*, const uint32_t* a) {
    std::lock_guard<std::mutex> l(g_lock);
    Buffer* b = buffer_of(a[0]);
    if (!b) return DSERR_INVALIDPARAM;
    if (b->primary && !(a[3] & 1)) return DSERR_INVALIDPARAM;   // the primary only plays looping
    b->playing = true;
    b->looping = (a[3] & 1) != 0;
    return DS_OK;
}

uint32_t buf_set_position(Ctx*, const uint32_t* a) {
    std::lock_guard<std::mutex> l(g_lock);
    Buffer* b = buffer_of(a[0]);
    if (!b || b->primary) return b ? DSERR_INVALIDCALL : DSERR_INVALIDPARAM;
    if (a[1] >= b->bytes) return DSERR_INVALIDPARAM;
    b->pos = a[1] / b->fmt.block;
    return DS_OK;
}

/* Only the primary buffer's format can change: the output's, which here is
 * always the host's; the secondary buffers are converted to it anyway. */
uint32_t buf_set_format(Ctx*, const uint32_t* a) {
    std::lock_guard<std::mutex> l(g_lock);
    Buffer* b = buffer_of(a[0]);
    if (!b) return DSERR_INVALIDPARAM;
    if (!b->primary) return DSERR_INVALIDCALL;
    Format f;
    if (!read_format(a[1], &f)) return DSERR_BADFORMAT;
    b->fmt = f;
    return DS_OK;
}

uint32_t buf_set_volume(Ctx*, const uint32_t* a) {
    std::lock_guard<std::mutex> l(g_lock);
    Buffer* b = buffer_of(a[0]);
    if (!b) return DSERR_INVALIDPARAM;
    int32_t v = (int32_t)a[1];
    if (v > 0 || v < -10000) return DSERR_INVALIDPARAM;
    b->volume = v;
    return DS_OK;
}
uint32_t buf_set_pan(Ctx*, const uint32_t* a) {
    std::lock_guard<std::mutex> l(g_lock);
    Buffer* b = buffer_of(a[0]);
    if (!b) return DSERR_INVALIDPARAM;
    int32_t v = (int32_t)a[1];
    if (v > 10000 || v < -10000) return DSERR_INVALIDPARAM;
    b->pan = v;
    return DS_OK;
}
uint32_t buf_set_frequency(Ctx*, const uint32_t* a) {
    std::lock_guard<std::mutex> l(g_lock);
    Buffer* b = buffer_of(a[0]);
    if (!b) return DSERR_INVALIDPARAM;
    if (b->primary) return DSERR_CONTROLUNAVAIL;
    if (a[1] != 0 && (a[1] < 100 || a[1] > 200000)) return DSERR_INVALIDPARAM;
    b->freq = a[1];
    return DS_OK;
}

uint32_t buf_stop(Ctx*, const uint32_t* a) {
    std::vector<uint32_t> events;
    {
        std::lock_guard<std::mutex> l(g_lock);
        Buffer* b = buffer_of(a[0]);
        if (!b) return DSERR_INVALIDPARAM;
        if (b->playing)
            for (auto& note : b->notes) if (note.first == kOffsetStop) events.push_back(note.second);
        b->playing = false;
    }
    for (uint32_t e : events) win_event_set(e);
    return DS_OK;
}

uint32_t buf_ok(Ctx*, const uint32_t*) { return DS_OK; }

/* No effects (DirectX Media Objects) on a buffer; asking for none is fine. */
uint32_t buf_set_fx(Ctx*, const uint32_t* a) { return a[1] == 0 ? DS_OK : DSERR_CONTROLUNAVAIL; }
uint32_t buf_object_in_path(Ctx*, const uint32_t* a) {
    if (a[4]) ST32(a[4], 0);
    return DSERR_OBJECTNOTFOUND;
}

uint32_t buffer_vtable() {
    static const WinMethod m[24] = {
        {&win_com_method<3, buf_query_interface>, "IDirectSoundBuffer8::QueryInterface"},
        {&win_com_method<1, win_com_add_ref>, "IDirectSoundBuffer8::AddRef"},
        {&win_com_method<1, buf_release>, "IDirectSoundBuffer8::Release"},
        {&win_com_method<2, buf_caps>, "IDirectSoundBuffer8::GetCaps"},
        {&win_com_method<3, buf_position>, "IDirectSoundBuffer8::GetCurrentPosition"},
        {&win_com_method<4, buf_get_format>, "IDirectSoundBuffer8::GetFormat"},
        {&win_com_method<2, buf_get_volume>, "IDirectSoundBuffer8::GetVolume"},
        {&win_com_method<2, buf_get_pan>, "IDirectSoundBuffer8::GetPan"},
        {&win_com_method<2, buf_get_frequency>, "IDirectSoundBuffer8::GetFrequency"},
        {&win_com_method<2, buf_status>, "IDirectSoundBuffer8::GetStatus"},
        {&win_com_method<3, buf_initialize>, "IDirectSoundBuffer8::Initialize"},
        {&win_com_method<8, buf_lock>, "IDirectSoundBuffer8::Lock"},
        {&win_com_method<4, buf_play>, "IDirectSoundBuffer8::Play"},
        {&win_com_method<2, buf_set_position>, "IDirectSoundBuffer8::SetCurrentPosition"},
        {&win_com_method<2, buf_set_format>, "IDirectSoundBuffer8::SetFormat"},
        {&win_com_method<2, buf_set_volume>, "IDirectSoundBuffer8::SetVolume"},
        {&win_com_method<2, buf_set_pan>, "IDirectSoundBuffer8::SetPan"},
        {&win_com_method<2, buf_set_frequency>, "IDirectSoundBuffer8::SetFrequency"},
        {&win_com_method<1, buf_stop>, "IDirectSoundBuffer8::Stop"},
        {&win_com_method<5, buf_ok>, "IDirectSoundBuffer8::Unlock"},
        {&win_com_method<1, buf_ok>, "IDirectSoundBuffer8::Restore"},
        {&win_com_method<4, buf_set_fx>, "IDirectSoundBuffer8::SetFX"},
        {&win_com_method<4, buf_ok>, "IDirectSoundBuffer8::AcquireResources"},
        {&win_com_method<5, buf_object_in_path>, "IDirectSoundBuffer8::GetObjectInPath"},
    };
    static const uint32_t vt = win_com_vtable(m, 24);
    return vt;
}

/* IDirectSoundNotify: the buffer's other face; its identity and count are the buffer's. */
uint32_t notify_query_interface(Ctx* c, const uint32_t* a) {
    uint32_t args[3] = {LD32(a[0] + 8), a[1], a[2]};
    return buf_query_interface(c, args);
}
uint32_t notify_add_ref(Ctx* c, const uint32_t* a) {
    uint32_t args[1] = {LD32(a[0] + 8)};
    return win_com_add_ref(c, args);
}
uint32_t notify_release(Ctx* c, const uint32_t* a) {
    uint32_t args[1] = {LD32(a[0] + 8)};
    return buf_release(c, args);
}
/* DSBPOSITIONNOTIFY: dwOffset, hEventNotify; set while the buffer is stopped. */
uint32_t notify_set_positions(Ctx*, const uint32_t* a) {
    std::lock_guard<std::mutex> l(g_lock);
    Buffer* b = buffer_of(LD32(a[0] + 8));
    if (!b || (a[1] && !a[2])) return DSERR_INVALIDPARAM;
    if (b->playing) return DSERR_INVALIDCALL;
    b->notes.clear();
    for (uint32_t i = 0; i < a[1]; i++) {
        uint32_t offset = LD32(a[2] + 8 * i), event = LD32(a[2] + 8 * i + 4);
        if (offset != kOffsetStop && offset >= b->bytes) return DSERR_INVALIDPARAM;
        b->notes.push_back({offset, event});
    }
    return DS_OK;
}

uint32_t notify_vtable() {
    static const WinMethod m[4] = {
        {&win_com_method<3, notify_query_interface>, "IDirectSoundNotify::QueryInterface"},
        {&win_com_method<1, notify_add_ref>, "IDirectSoundNotify::AddRef"},
        {&win_com_method<1, notify_release>, "IDirectSoundNotify::Release"},
        {&win_com_method<3, notify_set_positions>, "IDirectSoundNotify::SetNotificationPositions"},
    };
    static const uint32_t vt = win_com_vtable(m, 4);
    return vt;
}

/* ── IDirectSound8 ─────────────────────────────────────────────────────── */

uint32_t ds_query_interface(Ctx* c, const uint32_t* a) {
    if (win_guid_is(a[1], kIUnknown) || win_guid_is(a[1], kIDirectSound) || win_guid_is(a[1], kIDirectSound8)) {
        ST32(a[2], a[0]);
        win_com_add_ref(c, a);
        return DS_OK;
    }
    if (a[2]) ST32(a[2], 0);
    return DSERR_NOINTERFACE;
}

/* DSBUFFERDESC: dwSize (20, or 36 with guid3DAlgorithm), dwFlags,
 * dwBufferBytes, dwReserved, lpwfxFormat. */
uint32_t ds_create_buffer(Ctx*, const uint32_t* a) {
    if (a[3]) return DSERR_NOAGGREGATION;
    uint32_t d = a[1];
    if (!d || !a[2] || (LD32(d) != 20 && LD32(d) != 36)) return DSERR_INVALIDPARAM;
    ST32(a[2], 0);
    auto* b = new Buffer();
    b->flags = LD32(d + 4);
    if (b->flags & PRIMARYBUFFER) {
        if (LD32(d + 8) || LD32(d + 16)) { delete b; return DSERR_INVALIDPARAM; }
        b->primary = true;
        b->fmt.rate = 22050;   // DirectSound's own until the program sets one
        b->fmt.bits = 8;
        b->fmt.block = 2;
        make_raw(&b->fmt);
        b->bytes = 4096;
    } else {
        uint32_t bytes = LD32(d + 8);
        if (!read_format(LD32(d + 16), &b->fmt)) {
            rt_log("windows: DirectSound: a buffer in a format there is no answer for (tag 0x%x)", LD16(LD32(d + 16)));
            delete b;
            return DSERR_BADFORMAT;
        }
        if (bytes < 4 || bytes > 0x0FFFFFFFu) { delete b; return DSERR_INVALIDPARAM; }
        b->bytes = bytes - bytes % b->fmt.block;
    }
    b->data = win_alloc(b->bytes);
    if (!b->data) { delete b; return 0x8007000Eu; }   // DSERR_OUTOFMEMORY
    memset(G2H(b->data), b->fmt.bits == 8 && !b->fmt.is_float ? 0x80 : 0, b->bytes);
    b->owner = std::make_shared<uint32_t>(b->data);
    std::lock_guard<std::mutex> l(g_lock);
    ST32(a[2], new_buffer(b));
    if (!b->primary && g_logged < 8) {
        g_logged++;
        rt_log("windows: DirectSound: a buffer of %u bytes, %s%s", b->bytes, describe(b->fmt),
               b->flags & CTRLPOSITIONNOTIFY ? ", with position notifications" : "");
    }
    return DS_OK;
}

/* DSCAPS: a card that mixes in software, at any rate. */
uint32_t ds_caps(Ctx*, const uint32_t* a) {
    if (!a[1] || LD32(a[1]) < 96) return DSERR_INVALIDPARAM;
    memset(G2H(a[1] + 4), 0, 92);
    ST32(a[1] + 4, 0xF1F);       // PRIMARY/SECONDARY MONO, STEREO, 8BIT, 16BIT; CONTINUOUSRATE
    ST32(a[1] + 8, 100);         // dwMinSecondarySampleRate
    ST32(a[1] + 12, 200000);     // dwMaxSecondarySampleRate
    ST32(a[1] + 16, 1);          // dwPrimaryBuffers
    return DS_OK;
}

uint32_t ds_duplicate(Ctx*, const uint32_t* a) {
    if (!a[2]) return DSERR_INVALIDPARAM;
    std::lock_guard<std::mutex> l(g_lock);
    Buffer* src = buffer_of(a[1]);
    if (!src || src->primary) return DSERR_INVALIDCALL;
    auto* b = new Buffer();
    b->flags = src->flags;
    b->data = src->data;
    b->bytes = src->bytes;
    b->owner = src->owner;
    b->fmt = src->fmt;
    b->freq = src->freq;
    b->volume = src->volume;
    b->pan = src->pan;
    ST32(a[2], new_buffer(b));
    return DS_OK;
}

uint32_t ds_ok(Ctx*, const uint32_t*) { return DS_OK; }

/* DSSPEAKER_STEREO, with DSSPEAKER_GEOMETRY_WIDE: what the host plays. */
uint32_t ds_speakers(Ctx*, const uint32_t* a) {
    if (!a[1]) return DSERR_INVALIDPARAM;
    ST32(a[1], 4 | (20u << 16));
    return DS_OK;
}

uint32_t ds_certified(Ctx*, const uint32_t* a) {
    if (a[1]) ST32(a[1], 0);   // DS_CERTIFIED
    return DS_OK;
}

uint32_t ds_vtable() {
    static const WinMethod m[12] = {
        {&win_com_method<3, ds_query_interface>, "IDirectSound8::QueryInterface"},
        {&win_com_method<1, win_com_add_ref>, "IDirectSound8::AddRef"},
        {&win_com_method<1, win_com_release>, "IDirectSound8::Release"},
        {&win_com_method<4, ds_create_buffer>, "IDirectSound8::CreateSoundBuffer"},
        {&win_com_method<2, ds_caps>, "IDirectSound8::GetCaps"},
        {&win_com_method<3, ds_duplicate>, "IDirectSound8::DuplicateSoundBuffer"},
        {&win_com_method<3, ds_ok>, "IDirectSound8::SetCooperativeLevel"},
        {&win_com_method<1, ds_ok>, "IDirectSound8::Compact"},
        {&win_com_method<2, ds_speakers>, "IDirectSound8::GetSpeakerConfig"},
        {&win_com_method<2, ds_ok>, "IDirectSound8::SetSpeakerConfig"},
        {&win_com_method<2, ds_ok>, "IDirectSound8::Initialize"},
        {&win_com_method<2, ds_certified>, "IDirectSound8::VerifyCertification"},
    };
    static const uint32_t vt = win_com_vtable(m, 12);
    return vt;
}

/* A device: the one output there is. */
uint32_t new_device() {
    std::call_once(g_mixer_once, [] {
        std::thread(mixer).detach();
        rt_log("windows: DirectSound: playing at %d Hz, stereo (the host's output)", kRate);
    });
    return win_com_object(ds_vtable(), 8);
}

bool is_output(uint32_t guid) {
    return !guid || win_guid_is(guid, kDefaultPlayback) || win_guid_is(guid, kDefaultVoicePlayback) || win_guid_is(guid, kDevice);
}

uint32_t create(Ctx*, const uint32_t* a) {
    if (!a[1]) return DSERR_INVALIDPARAM;
    ST32(a[1], 0);
    if (a[2]) return DSERR_NOAGGREGATION;
    if (!is_output(a[0])) return DSERR_NODRIVER;
    ST32(a[1], new_device());
    return DS_OK;
}

/* The devices, to a callback (LPGUID, description, module, context) that
 * returns FALSE to stop: the primary sound driver (no GUID), then the device. */
uint32_t enumerate(Ctx* c, const uint32_t* a, bool wide) {
    uint32_t guid = win_alloc(16), desc = win_alloc(128), module = win_alloc(8);
    win_guid_write(guid, kDevice);
    ST32(module, 0);
    const char* names[2] = {"Primary Sound Driver", "Speakers"};
    for (int i = 0; i < 2; i++) {
        if (wide) win_write16(desc, 64, win_utf16(names[i]));
        else win_write8(desc, 128, names[i]);
        if (!win_call4(c, a[0], i == 0 ? 0 : guid, desc, module, a[1])) break;
    }
    win_free(guid);
    win_free(desc);
    win_free(module);
    return DS_OK;
}

uint32_t make_device(Ctx* c, uint32_t iid, uint32_t out) {
    uint32_t obj = new_device();
    uint32_t args[3] = {obj, iid, out};
    uint32_t hr = ds_query_interface(c, args);
    win_com_release(c, args);
    return hr;
}

WinComClass g_ds8_class("{3901CC3F-84B5-4FA4-BA35-AA8172B8A09B}", make_device);   // CLSID_DirectSound8
WinComClass g_ds_class("{47D4D946-62E8-11CF-93BC-444553540000}", make_device);    // CLSID_DirectSound

} // namespace

WINAPI_ORD(dsound, 1, DirectSoundCreate, 3) { return create(c, a); }
WINAPI_ORD(dsound, 11, DirectSoundCreate8, 3) { return create(c, a); }
WINAPI_ORD(dsound, 2, DirectSoundEnumerateA, 2) { return enumerate(c, a, false); }
WINAPI_ORD(dsound, 3, DirectSoundEnumerateW, 2) { return enumerate(c, a, true); }
WINAPI_ORD(dsound, 9, GetDeviceID, 2) {
    if (!a[1]) return DSERR_INVALIDPARAM;
    if (a[0] && !is_output(a[0])) return DSERR_NODRIVER;   // a capture device: there is none
    win_guid_write(a[1], kDevice);
    return DS_OK;
}
/* No microphone. */
WINAPI_ORD(dsound, 6, DirectSoundCaptureCreate, 3) { if (a[1]) ST32(a[1], 0); return DSERR_NODRIVER; }
WINAPI_ORD(dsound, 12, DirectSoundCaptureCreate8, 3) { if (a[1]) ST32(a[1], 0); return DSERR_NODRIVER; }
WINAPI_ORD(dsound, 7, DirectSoundCaptureEnumerateA, 2) { return DS_OK; }
WINAPI_ORD(dsound, 8, DirectSoundCaptureEnumerateW, 2) { return DS_OK; }
