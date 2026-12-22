#if !defined(_DEFAULT_SOURCE)
#define _DEFAULT_SOURCE 1
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif
#if !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "audiok-int.h"

#include <dlfcn.h>
#include <pthread.h>
#include <time.h>
#if defined(__FreeBSD__)
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/soundcard.h>
#include <unistd.h>
#endif

struct audiok_spsc {
    _Alignas(64) _Atomic uint64_t write_pos;
    _Alignas(64) _Atomic uint64_t read_pos;
    _Alignas(64) uint32_t cap;
    uint32_t mask;
    uint32_t channels;
    float* buf;
};

static uint32_t next_pow2_u32(uint32_t v)
{
    if (v <= 2u) return 2u;
    v--;
    v |= v >> 1;
    v |= v >> 2;
    v |= v >> 4;
    v |= v >> 8;
    v |= v >> 16;
    return v + 1u;
}

audiok_spsc_t* audiok_spsc_create(uint32_t channels, uint32_t cap_frames)
{
    if (channels == 0 || channels > AUDIOK_MAX_CHANNELS || cap_frames == 0)
        return NULL;
    uint32_t p2 = next_pow2_u32(cap_frames);
    if (p2 > (1u << 24))
        return NULL;
    audiok_spsc_t* q = (audiok_spsc_t*)calloc(1, sizeof(audiok_spsc_t));
    if (!q) return NULL;
    size_t nfloats = (size_t)p2 * (size_t)channels;
    q->buf = (float*)calloc(nfloats, sizeof(float));
    if (!q->buf) {
        free(q);
        return NULL;
    }
    q->cap = p2;
    q->mask = p2 - 1u;
    q->channels = channels;
    atomic_init(&q->write_pos, 0);
    atomic_init(&q->read_pos, 0);
    return q;
}

void audiok_spsc_destroy(audiok_spsc_t* q)
{
    if (!q) return;
    free(q->buf);
    free(q);
}

void audiok_spsc_reset(audiok_spsc_t* q)
{
    if (!q) return;
    atomic_store_explicit(&q->write_pos, 0, memory_order_release);
    atomic_store_explicit(&q->read_pos, 0, memory_order_release);
}

uint32_t audiok_spsc_avail_read(audiok_spsc_t* q)
{
    if (!q) return 0;
    uint64_t w = atomic_load_explicit(&q->write_pos, memory_order_acquire);
    uint64_t r = atomic_load_explicit(&q->read_pos, memory_order_relaxed);
    return (uint32_t)(w - r);
}

uint32_t audiok_spsc_avail_write(audiok_spsc_t* q)
{
    if (!q) return 0;
    uint64_t w = atomic_load_explicit(&q->write_pos, memory_order_relaxed);
    uint64_t r = atomic_load_explicit(&q->read_pos, memory_order_acquire);
    uint64_t used = w - r;
    return (used >= q->cap) ? 0u : (q->cap - (uint32_t)used);
}

uint32_t audiok_spsc_write(audiok_spsc_t* q, const float* in, uint32_t frames)
{
    if (!q || !in || frames == 0)
        return 0;
    uint64_t w = atomic_load_explicit(&q->write_pos, memory_order_relaxed);
    uint64_t r = atomic_load_explicit(&q->read_pos, memory_order_acquire);
    uint32_t avail = q->cap - (uint32_t)(w - r);
    if (frames > avail) frames = avail;
    if (frames == 0) return 0;

    uint32_t idx = (uint32_t)(w & q->mask);
    uint32_t first = q->cap - idx;
    if (first > frames) first = frames;
    uint32_t ch = q->channels;
    memcpy(q->buf + (size_t)idx * ch, in, (size_t)first * ch * sizeof(float));
    if (frames > first)
        memcpy(q->buf, in + (size_t)first * ch, (size_t)(frames - first) * ch * sizeof(float));
    atomic_store_explicit(&q->write_pos, w + frames, memory_order_release);
    return frames;
}

uint32_t audiok_spsc_read(audiok_spsc_t* q, float* out, uint32_t frames)
{
    if (!q || !out || frames == 0)
        return 0;
    uint64_t r = atomic_load_explicit(&q->read_pos, memory_order_relaxed);
    uint64_t w = atomic_load_explicit(&q->write_pos, memory_order_acquire);
    uint32_t avail = (uint32_t)(w - r);
    if (frames > avail) frames = avail;
    if (frames == 0) return 0;

    uint32_t idx = (uint32_t)(r & q->mask);
    uint32_t first = q->cap - idx;
    if (first > frames) first = frames;
    uint32_t ch = q->channels;
    memcpy(out, q->buf + (size_t)idx * ch, (size_t)first * ch * sizeof(float));
    if (frames > first)
        memcpy(out + (size_t)first * ch, q->buf, (size_t)(frames - first) * ch * sizeof(float));
    atomic_store_explicit(&q->read_pos, r + frames, memory_order_release);
    return frames;
}

const char* audiok_backend_name(audiok_backend_t b)
{
    switch (b) {
    case AUDIOK_BACKEND_NULL:      return "null";
    case AUDIOK_BACKEND_LOOPBACK:  return "loopback";
    case AUDIOK_BACKEND_COREAUDIO: return "coreaudio";
    case AUDIOK_BACKEND_ALSA:      return "alsa";
    case AUDIOK_BACKEND_PULSE:     return "pulse";
    case AUDIOK_BACKEND_OSS:       return "oss";
    case AUDIOK_BACKEND_AUTO:
    default:                       return "auto";
    }
}

audiok_backend_t audiok_backend_from_name(const char* s)
{
    if (!s) return AUDIOK_BACKEND_AUTO;
    if (strcmp(s, "null") == 0) return AUDIOK_BACKEND_NULL;
    if (strcmp(s, "loopback") == 0) return AUDIOK_BACKEND_LOOPBACK;
    if (strcmp(s, "coreaudio") == 0) return AUDIOK_BACKEND_COREAUDIO;
    if (strcmp(s, "alsa") == 0) return AUDIOK_BACKEND_ALSA;
    if (strcmp(s, "pulse") == 0 || strcmp(s, "pipewire") == 0) return AUDIOK_BACKEND_PULSE;
    if (strcmp(s, "oss") == 0) return AUDIOK_BACKEND_OSS;
    return AUDIOK_BACKEND_AUTO;
}

static void ak_load_sym(void* dl, const char* sym, void* dst)
{
    void* p = dlsym(dl, sym);
    memcpy(dst, &p, sizeof(p));
}

#if defined(__APPLE__)
typedef struct OpaqueAudioQueue* AkAudioQueueRef;
typedef struct {
    uint32_t mAudioDataBytesCapacity;
    void* mAudioData;
    uint32_t mAudioDataByteSize;
    void* mUserData;
    uint32_t mPacketDescriptionCapacity;
    void* mPacketDescriptions;
    uint32_t mPacketDescriptionCount;
} AkAQBuffer;
typedef struct {
    double mSampleRate;
    uint32_t mFormatID;
    uint32_t mFormatFlags;
    uint32_t mBytesPerPacket;
    uint32_t mFramesPerPacket;
    uint32_t mBytesPerFrame;
    uint32_t mChannelsPerFrame;
    uint32_t mBitsPerChannel;
    uint32_t mReserved;
} AkASBD;
typedef void (*AkAQOutputCb)(void* ud, AkAudioQueueRef aq, AkAQBuffer* buf);
typedef void (*AkAQInputCb)(void* ud, AkAudioQueueRef aq, AkAQBuffer* buf, const void* ts, uint32_t npkt, const void* pd);

typedef struct {
    void* dl;
    int (*new_out)(const AkASBD*, AkAQOutputCb, void*, void*, void*, uint32_t, AkAudioQueueRef*);
    int (*new_in)(const AkASBD*, AkAQInputCb, void*, void*, void*, uint32_t, AkAudioQueueRef*);
    int (*alloc_buf)(AkAudioQueueRef, uint32_t, AkAQBuffer**);
    int (*enqueue_buf)(AkAudioQueueRef, AkAQBuffer*, uint32_t, const void*);
    int (*start)(AkAudioQueueRef, const void*);
    int (*stop)(AkAudioQueueRef, unsigned char);
    int (*dispose)(AkAudioQueueRef, unsigned char);
} AkCoreAudioApi;

static int load_coreaudio(AkCoreAudioApi* api)
{
    memset(api, 0, sizeof(*api));
    api->dl = dlopen("/System/Library/Frameworks/AudioToolbox.framework/AudioToolbox", RTLD_LAZY);
    if (!api->dl) return -1;
    ak_load_sym(api->dl, "AudioQueueNewOutput", &api->new_out);
    ak_load_sym(api->dl, "AudioQueueNewInput", &api->new_in);
    ak_load_sym(api->dl, "AudioQueueAllocateBuffer", &api->alloc_buf);
    ak_load_sym(api->dl, "AudioQueueEnqueueBuffer", &api->enqueue_buf);
    ak_load_sym(api->dl, "AudioQueueStart", &api->start);
    ak_load_sym(api->dl, "AudioQueueStop", &api->stop);
    ak_load_sym(api->dl, "AudioQueueDispose", &api->dispose);
    if (!api->new_out || !api->new_in || !api->alloc_buf || !api->enqueue_buf || !api->start || !api->stop || !api->dispose) {
        dlclose(api->dl);
        api->dl = NULL;
        return -1;
    }
    return 0;
}
#endif

#if defined(__linux__)
typedef struct _snd_pcm ak_snd_pcm_t;
typedef struct {
    void* dl;
    int (*pcm_open)(ak_snd_pcm_t**, const char*, int, int);
    int (*pcm_close)(ak_snd_pcm_t*);
    int (*set_params)(ak_snd_pcm_t*, int, int, unsigned int, unsigned int, int, unsigned int);
    long (*writei)(ak_snd_pcm_t*, const void*, unsigned long);
    long (*readi)(ak_snd_pcm_t*, void*, unsigned long);
    int (*prepare)(ak_snd_pcm_t*);
    int (*recover)(ak_snd_pcm_t*, int, int);
} AkAlsaApi;

static int load_alsa(AkAlsaApi* api)
{
    memset(api, 0, sizeof(*api));
    api->dl = dlopen("libasound.so.2", RTLD_LAZY);
    if (!api->dl) return -1;
    ak_load_sym(api->dl, "snd_pcm_open", &api->pcm_open);
    ak_load_sym(api->dl, "snd_pcm_close", &api->pcm_close);
    ak_load_sym(api->dl, "snd_pcm_set_params", &api->set_params);
    ak_load_sym(api->dl, "snd_pcm_writei", &api->writei);
    ak_load_sym(api->dl, "snd_pcm_readi", &api->readi);
    ak_load_sym(api->dl, "snd_pcm_prepare", &api->prepare);
    ak_load_sym(api->dl, "snd_pcm_recover", &api->recover);
    if (!api->pcm_open || !api->pcm_close || !api->set_params || !api->writei || !api->readi) {
        dlclose(api->dl);
        api->dl = NULL;
        return -1;
    }
    return 0;
}

typedef struct { uint32_t format; uint32_t rate; uint8_t channels; } AkPaSpec;
typedef struct {
    void* dl;
    void* (*pa_new)(const char*, const char*, int, const char*, const char*, const AkPaSpec*, const void*, const void*, int*);
    void (*pa_free)(void*);
    int (*pa_write)(void*, const void*, size_t, int*);
    int (*pa_read)(void*, void*, size_t, int*);
} AkPulseApi;

static int load_pulse(AkPulseApi* api)
{
    memset(api, 0, sizeof(*api));
    api->dl = dlopen("libpulse-simple.so.0", RTLD_LAZY);
    if (!api->dl) return -1;
    ak_load_sym(api->dl, "pa_simple_new", &api->pa_new);
    ak_load_sym(api->dl, "pa_simple_free", &api->pa_free);
    ak_load_sym(api->dl, "pa_simple_write", &api->pa_write);
    ak_load_sym(api->dl, "pa_simple_read", &api->pa_read);
    if (!api->pa_new || !api->pa_free || !api->pa_write || !api->pa_read) {
        dlclose(api->dl);
        api->dl = NULL;
        return -1;
    }
    return 0;
}
#endif

int audiok_has_hardware_backend(audiok_backend_t b)
{
    if (b == AUDIOK_BACKEND_NULL || b == AUDIOK_BACKEND_LOOPBACK)
        return 1;
#if defined(__APPLE__)
    if (b == AUDIOK_BACKEND_COREAUDIO || b == AUDIOK_BACKEND_AUTO) {
        void* dl = dlopen("/System/Library/Frameworks/AudioToolbox.framework/AudioToolbox", RTLD_LAZY);
        if (dl) { dlclose(dl); return 1; }
    }
#elif defined(__linux__)
    if (b == AUDIOK_BACKEND_ALSA || b == AUDIOK_BACKEND_AUTO) {
        void* dl = dlopen("libasound.so.2", RTLD_LAZY);
        if (dl) { dlclose(dl); return 1; }
    }
    if (b == AUDIOK_BACKEND_PULSE || b == AUDIOK_BACKEND_AUTO) {
        void* dl = dlopen("libpulse-simple.so.0", RTLD_LAZY);
        if (dl) { dlclose(dl); return 1; }
    }
#elif defined(__FreeBSD__)
    if (b == AUDIOK_BACKEND_OSS || b == AUDIOK_BACKEND_AUTO) {
        int fd = open("/dev/dsp", O_RDONLY | O_CLOEXEC);
        if (fd >= 0) { close(fd); return 1; }
    }
#endif
    return 0;
}

struct audiok_dev {
    audiok_dev_cfg_t cfg;
    audiok_backend_t active_backend;
    audiok_spsc_t* play_ring;
    audiok_spsc_t* cap_ring;
    float* rt_scratch;
    _Atomic int running;
    _Atomic int stop_req;
    _Atomic uint64_t frames_played;
    _Atomic uint64_t frames_captured;
    _Atomic uint64_t xruns;
    _Atomic uint64_t wakeups;
    int thread_started;
    pthread_t th;
#if defined(__APPLE__)
    AkCoreAudioApi ca;
    AkAudioQueueRef aq_out;
    AkAudioQueueRef aq_in;
    AkAQBuffer* aq_out_bufs[3];
    AkAQBuffer* aq_in_bufs[3];
#endif
#if defined(__linux__)
    AkAlsaApi alsa;
    ak_snd_pcm_t* alsa_out;
    ak_snd_pcm_t* alsa_in;
    AkPulseApi pulse;
    void* pa_out;
    void* pa_in;
#endif
#if defined(__FreeBSD__)
    int oss_fd;
#endif
};

#if defined(__APPLE__)
static void coreaudio_out_cb(void* ud, AkAudioQueueRef aq, AkAQBuffer* buf)
{
    audiok_dev_t* d = (audiok_dev_t*)ud;
    uint32_t ch = d->cfg.channels;
    uint32_t nf = d->cfg.period_frames;
    float* dst = (float*)buf->mAudioData;
    uint32_t got = audiok_spsc_read(d->play_ring, dst, nf);
    if (got < nf) {
        memset(dst + (size_t)got * ch, 0, (size_t)(nf - got) * ch * sizeof(float));
        if (atomic_load_explicit(&d->running, memory_order_relaxed))
            atomic_fetch_add_explicit(&d->xruns, 1, memory_order_relaxed);
    }
    atomic_fetch_add_explicit(&d->frames_played, nf, memory_order_relaxed);
    buf->mAudioDataByteSize = nf * ch * (uint32_t)sizeof(float);
    if (!atomic_load_explicit(&d->stop_req, memory_order_acquire))
        d->ca.enqueue_buf(aq, buf, 0, NULL);
    if (d->cfg.wakeup_cb) {
        d->cfg.wakeup_cb(d->cfg.wakeup_ud);
        atomic_fetch_add_explicit(&d->wakeups, 1, memory_order_relaxed);
    }
}

static void coreaudio_in_cb(void* ud, AkAudioQueueRef aq, AkAQBuffer* buf,
                            const void* ts, uint32_t npkt, const void* pd)
{
    (void)ts; (void)npkt; (void)pd;
    audiok_dev_t* d = (audiok_dev_t*)ud;
    uint32_t ch = d->cfg.channels;
    uint32_t nf = buf->mAudioDataByteSize / (ch * (uint32_t)sizeof(float));
    if (nf > 0) {
        uint32_t w = audiok_spsc_write(d->cap_ring, (const float*)buf->mAudioData, nf);
        if (w < nf)
            atomic_fetch_add_explicit(&d->xruns, 1, memory_order_relaxed);
        atomic_fetch_add_explicit(&d->frames_captured, w, memory_order_relaxed);
    }
    if (!atomic_load_explicit(&d->stop_req, memory_order_acquire))
        d->ca.enqueue_buf(aq, buf, 0, NULL);
    if (d->cfg.wakeup_cb) {
        d->cfg.wakeup_cb(d->cfg.wakeup_ud);
        atomic_fetch_add_explicit(&d->wakeups, 1, memory_order_relaxed);
    }
}
#endif

static void* rt_pump_thread(void* arg)
{
    audiok_dev_t* d = (audiok_dev_t*)arg;
    uint32_t nf = d->cfg.period_frames;
    uint32_t ch = d->cfg.channels;
    uint64_t period_ns = ((uint64_t)nf * 1000000000ull) / d->cfg.sample_rate;
    if (period_ns < 500000ull) period_ns = 500000ull;
    struct timespec slp;
    slp.tv_sec = (time_t)(period_ns / 1000000000ull);
    slp.tv_nsec = (long)(period_ns % 1000000000ull);

    while (!atomic_load_explicit(&d->stop_req, memory_order_acquire)) {
        float* tmp = d->rt_scratch;
        if (d->active_backend == AUDIOK_BACKEND_LOOPBACK || d->active_backend == AUDIOK_BACKEND_NULL) {
            if ((d->cfg.direction & AUDIOK_DIR_PLAYBACK) && d->play_ring) {
                uint32_t got = audiok_spsc_read(d->play_ring, tmp, nf);
                if (got < nf)
                    memset(tmp + (size_t)got * ch, 0, (size_t)(nf - got) * ch * sizeof(float));
                atomic_fetch_add_explicit(&d->frames_played, nf, memory_order_relaxed);
                if (d->active_backend == AUDIOK_BACKEND_LOOPBACK && (d->cfg.direction & AUDIOK_DIR_CAPTURE) && d->cap_ring) {
                    uint32_t w = audiok_spsc_write(d->cap_ring, tmp, nf);
                    if (w < nf) atomic_fetch_add_explicit(&d->xruns, 1, memory_order_relaxed);
                    atomic_fetch_add_explicit(&d->frames_captured, w, memory_order_relaxed);
                }
            } else if ((d->cfg.direction & AUDIOK_DIR_CAPTURE) && d->cap_ring) {
                memset(tmp, 0, (size_t)nf * ch * sizeof(float));
                uint32_t w = audiok_spsc_write(d->cap_ring, tmp, nf);
                atomic_fetch_add_explicit(&d->frames_captured, w, memory_order_relaxed);
            }
            nanosleep(&slp, NULL);
        }
#if defined(__linux__)
        else if (d->active_backend == AUDIOK_BACKEND_ALSA) {
            if (d->alsa_out && d->play_ring) {
                uint32_t got = audiok_spsc_read(d->play_ring, tmp, nf);
                if (got < nf) memset(tmp + (size_t)got * ch, 0, (size_t)(nf - got) * ch * sizeof(float));
                long r = d->alsa.writei(d->alsa_out, tmp, nf);
                if (r < 0 && d->alsa.recover) d->alsa.recover(d->alsa_out, (int)r, 1);
                atomic_fetch_add_explicit(&d->frames_played, nf, memory_order_relaxed);
            }
            if (d->alsa_in && d->cap_ring) {
                long r = d->alsa.readi(d->alsa_in, tmp, nf);
                if (r > 0) {
                    uint32_t w = audiok_spsc_write(d->cap_ring, tmp, (uint32_t)r);
                    atomic_fetch_add_explicit(&d->frames_captured, w, memory_order_relaxed);
                }
            }
        } else if (d->active_backend == AUDIOK_BACKEND_PULSE) {
            int err = 0;
            size_t bytes = (size_t)nf * ch * sizeof(float);
            if (d->pa_out && d->play_ring) {
                uint32_t got = audiok_spsc_read(d->play_ring, tmp, nf);
                if (got < nf) memset(tmp + (size_t)got * ch, 0, (size_t)(nf - got) * ch * sizeof(float));
                d->pulse.pa_write(d->pa_out, tmp, bytes, &err);
                atomic_fetch_add_explicit(&d->frames_played, nf, memory_order_relaxed);
            }
            if (d->pa_in && d->cap_ring) {
                if (d->pulse.pa_read(d->pa_in, tmp, bytes, &err) == 0) {
                    uint32_t w = audiok_spsc_write(d->cap_ring, tmp, nf);
                    atomic_fetch_add_explicit(&d->frames_captured, w, memory_order_relaxed);
                }
            }
        }
#endif
        if (d->cfg.wakeup_cb) {
            d->cfg.wakeup_cb(d->cfg.wakeup_ud);
            atomic_fetch_add_explicit(&d->wakeups, 1, memory_order_relaxed);
        }
    }
    return NULL;
}

int audiok_dev_open(const audiok_dev_cfg_t* cfg, audiok_dev_t** out)
{
    if (!cfg || !out) return AUDIOK_ERR_INVAL;
    if (cfg->sample_rate < AUDIOK_MIN_RATE || cfg->sample_rate > AUDIOK_MAX_RATE
        || cfg->channels == 0 || cfg->channels > AUDIOK_MAX_CHANNELS)
        return AUDIOK_ERR_INVAL;
    uint32_t pf = cfg->period_frames ? cfg->period_frames : 256u;
    uint32_t bf = cfg->buffer_frames ? cfg->buffer_frames : (pf * 8u);
    if (pf < 32u || pf > 16384u || bf < pf * 2u || bf > (1u << 20))
        return AUDIOK_ERR_INVAL;

    audiok_dev_t* d = (audiok_dev_t*)calloc(1, sizeof(audiok_dev_t));
    if (!d) return AUDIOK_ERR_NOMEM;
    d->cfg = *cfg;
    d->cfg.period_frames = pf;
    d->cfg.buffer_frames = bf;
    d->rt_scratch = (float*)calloc((size_t)pf * cfg->channels, sizeof(float));
    if (!d->rt_scratch) { free(d); return AUDIOK_ERR_NOMEM; }

    if (cfg->direction & AUDIOK_DIR_PLAYBACK)
        d->play_ring = audiok_spsc_create(cfg->channels, bf);
    if (cfg->direction & AUDIOK_DIR_CAPTURE)
        d->cap_ring = audiok_spsc_create(cfg->channels, bf);
    if (((cfg->direction & AUDIOK_DIR_PLAYBACK) && !d->play_ring)
        || ((cfg->direction & AUDIOK_DIR_CAPTURE) && !d->cap_ring)) {
        audiok_dev_close(d);
        return AUDIOK_ERR_NOMEM;
    }

    audiok_backend_t want = cfg->backend;
    d->active_backend = AUDIOK_BACKEND_NULL;
    if (want == AUDIOK_BACKEND_NULL || want == AUDIOK_BACKEND_LOOPBACK) {
        d->active_backend = want;
        *out = d;
        return AUDIOK_OK;
    }

#if defined(__APPLE__)
    if (want == AUDIOK_BACKEND_COREAUDIO || want == AUDIOK_BACKEND_AUTO) {
        if (load_coreaudio(&d->ca) == 0) {
            AkASBD fmt = { 0 };
            fmt.mSampleRate = (double)cfg->sample_rate;
            fmt.mFormatID = 0x6C70636Du;
            fmt.mFormatFlags = 1u | 4u;
            fmt.mBitsPerChannel = 32;
            fmt.mChannelsPerFrame = cfg->channels;
            fmt.mFramesPerPacket = 1;
            fmt.mBytesPerFrame = cfg->channels * (uint32_t)sizeof(float);
            fmt.mBytesPerPacket = fmt.mBytesPerFrame;
            int ok = 1;
            uint32_t bbytes = pf * fmt.mBytesPerFrame;
            if ((cfg->direction & AUDIOK_DIR_PLAYBACK) && d->ca.new_out(&fmt, coreaudio_out_cb, d, NULL, NULL, 0, &d->aq_out) == 0) {
                for (int i = 0; i < 3; i++) {
                    if (d->ca.alloc_buf(d->aq_out, bbytes, &d->aq_out_bufs[i]) != 0) ok = 0;
                }
            } else if (cfg->direction & AUDIOK_DIR_PLAYBACK) {
                ok = 0;
            }
            if (ok && (cfg->direction & AUDIOK_DIR_CAPTURE)) {
                if (d->ca.new_in(&fmt, coreaudio_in_cb, d, NULL, NULL, 0, &d->aq_in) == 0) {
                    for (int i = 0; i < 3; i++) {
                        if (d->ca.alloc_buf(d->aq_in, bbytes, &d->aq_in_bufs[i]) != 0) ok = 0;
                    }
                } else {
                    ok = 0;
                }
            }
            if (ok) {
                d->active_backend = AUDIOK_BACKEND_COREAUDIO;
                *out = d;
                return AUDIOK_OK;
            }
        }
        if (want == AUDIOK_BACKEND_COREAUDIO) {
            audiok_dev_close(d);
            return AUDIOK_ERR_DEVICE;
        }
    }
#elif defined(__linux__)
    if ((want == AUDIOK_BACKEND_ALSA || want == AUDIOK_BACKEND_AUTO) && load_alsa(&d->alsa) == 0) {
        const char* name = cfg->device_name ? cfg->device_name : "default";
        int ok = 1;
        if (cfg->direction & AUDIOK_DIR_PLAYBACK) {
            if (d->alsa.pcm_open(&d->alsa_out, name, 0, 0) != 0
                || d->alsa.set_params(d->alsa_out, 14, 3, cfg->channels, cfg->sample_rate, 1, 50000u) != 0)
                ok = 0;
        }
        if (ok && (cfg->direction & AUDIOK_DIR_CAPTURE)) {
            if (d->alsa.pcm_open(&d->alsa_in, name, 1, 0) != 0
                || d->alsa.set_params(d->alsa_in, 14, 3, cfg->channels, cfg->sample_rate, 1, 50000u) != 0)
                ok = 0;
        }
        if (ok) {
            d->active_backend = AUDIOK_BACKEND_ALSA;
            *out = d;
            return AUDIOK_OK;
        }
        if (want == AUDIOK_BACKEND_ALSA) {
            audiok_dev_close(d);
            return AUDIOK_ERR_DEVICE;
        }
    }
    if ((want == AUDIOK_BACKEND_PULSE || want == AUDIOK_BACKEND_AUTO) && load_pulse(&d->pulse) == 0) {
        AkPaSpec ss = { 5u, cfg->sample_rate, (uint8_t)cfg->channels };
        int err = 0;
        int ok = 1;
        if (cfg->direction & AUDIOK_DIR_PLAYBACK) {
            d->pa_out = d->pulse.pa_new(NULL, "dynajs", 1, cfg->device_name, "audio", &ss, NULL, NULL, &err);
            if (!d->pa_out) ok = 0;
        }
        if (ok && (cfg->direction & AUDIOK_DIR_CAPTURE)) {
            d->pa_in = d->pulse.pa_new(NULL, "dynajs", 2, cfg->device_name, "audio", &ss, NULL, NULL, &err);
            if (!d->pa_in) ok = 0;
        }
        if (ok) {
            d->active_backend = AUDIOK_BACKEND_PULSE;
            *out = d;
            return AUDIOK_OK;
        }
        if (want == AUDIOK_BACKEND_PULSE) {
            audiok_dev_close(d);
            return AUDIOK_ERR_DEVICE;
        }
    }
#endif

    if (want != AUDIOK_BACKEND_AUTO) {
        audiok_dev_close(d);
        return AUDIOK_ERR_DEVICE;
    }
    d->active_backend = AUDIOK_BACKEND_NULL;
    *out = d;
    return AUDIOK_OK;
}

int audiok_dev_start(audiok_dev_t* d)
{
    if (!d) return AUDIOK_ERR_INVAL;
    if (atomic_load_explicit(&d->running, memory_order_acquire)) return AUDIOK_OK;
    atomic_store_explicit(&d->stop_req, 0, memory_order_release);
#if defined(__APPLE__)
    if (d->active_backend == AUDIOK_BACKEND_COREAUDIO) {
        if (d->aq_out) {
            for (int i = 0; i < 3; i++) {
                memset(d->aq_out_bufs[i]->mAudioData, 0, d->aq_out_bufs[i]->mAudioDataBytesCapacity);
                d->aq_out_bufs[i]->mAudioDataByteSize = d->cfg.period_frames * d->cfg.channels * (uint32_t)sizeof(float);
                d->ca.enqueue_buf(d->aq_out, d->aq_out_bufs[i], 0, NULL);
            }
            if (d->ca.start(d->aq_out, NULL) != 0) return AUDIOK_ERR_DEVICE;
        }
        if (d->aq_in) {
            for (int i = 0; i < 3; i++)
                d->ca.enqueue_buf(d->aq_in, d->aq_in_bufs[i], 0, NULL);
            if (d->ca.start(d->aq_in, NULL) != 0) {
                if (d->aq_out) d->ca.stop(d->aq_out, 1);
                return AUDIOK_ERR_DEVICE;
            }
        }
        atomic_store_explicit(&d->running, 1, memory_order_release);
        return AUDIOK_OK;
    }
#endif
    if (pthread_create(&d->th, NULL, rt_pump_thread, d) != 0)
        return AUDIOK_ERR_DEVICE;
    d->thread_started = 1;
    atomic_store_explicit(&d->running, 1, memory_order_release);
    return AUDIOK_OK;
}

int audiok_dev_stop(audiok_dev_t* d)
{
    if (!d) return AUDIOK_ERR_INVAL;
    if (!atomic_load_explicit(&d->running, memory_order_acquire)) return AUDIOK_OK;
    atomic_store_explicit(&d->stop_req, 1, memory_order_release);
#if defined(__APPLE__)
    if (d->active_backend == AUDIOK_BACKEND_COREAUDIO) {
        if (d->aq_out) d->ca.stop(d->aq_out, 1);
        if (d->aq_in) d->ca.stop(d->aq_in, 1);
    }
#endif
    if (d->thread_started) {
        pthread_join(d->th, NULL);
        d->thread_started = 0;
    }
    atomic_store_explicit(&d->running, 0, memory_order_release);
    return AUDIOK_OK;
}

void audiok_dev_close(audiok_dev_t* d)
{
    if (!d) return;
    audiok_dev_stop(d);
#if defined(__APPLE__)
    if (d->aq_out) d->ca.dispose(d->aq_out, 1);
    if (d->aq_in) d->ca.dispose(d->aq_in, 1);
    if (d->ca.dl) dlclose(d->ca.dl);
#endif
#if defined(__linux__)
    if (d->alsa_out) d->alsa.pcm_close(d->alsa_out);
    if (d->alsa_in) d->alsa.pcm_close(d->alsa_in);
    if (d->alsa.dl) dlclose(d->alsa.dl);
    if (d->pa_out) d->pulse.pa_free(d->pa_out);
    if (d->pa_in) d->pulse.pa_free(d->pa_in);
    if (d->pulse.dl) dlclose(d->pulse.dl);
#endif
    audiok_spsc_destroy(d->play_ring);
    audiok_spsc_destroy(d->cap_ring);
    free(d->rt_scratch);
    free(d);
}

uint32_t audiok_dev_write_frames(audiok_dev_t* d, const float* interleaved, uint32_t frames)
{
    if (!d || !d->play_ring) return 0;
    return audiok_spsc_write(d->play_ring, interleaved, frames);
}

uint32_t audiok_dev_read_frames(audiok_dev_t* d, float* interleaved, uint32_t frames)
{
    if (!d || !d->cap_ring) return 0;
    return audiok_spsc_read(d->cap_ring, interleaved, frames);
}

void audiok_dev_stats(audiok_dev_t* d, audiok_dev_stats_t* stats)
{
    if (!d || !stats) return;
    memset(stats, 0, sizeof(*stats));
    stats->frames_played = atomic_load_explicit(&d->frames_played, memory_order_relaxed);
    stats->frames_captured = atomic_load_explicit(&d->frames_captured, memory_order_relaxed);
    stats->xruns = atomic_load_explicit(&d->xruns, memory_order_relaxed);
    stats->wakeups = atomic_load_explicit(&d->wakeups, memory_order_relaxed);
    stats->ring_avail_read = d->cap_ring ? audiok_spsc_avail_read(d->cap_ring) : 0u;
    stats->ring_avail_write = d->play_ring ? audiok_spsc_avail_write(d->play_ring) : 0u;
    stats->active_backend = d->active_backend;
    stats->running = atomic_load_explicit(&d->running, memory_order_relaxed);
}
