#if !defined(_DEFAULT_SOURCE)
#define _DEFAULT_SOURCE 1
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif
#if !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "dyn-audiok.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static void make_sine_pcm(uint32_t rate, uint32_t ch, size_t frames, double freq, audiok_pcm_t* out)
{
    assert(ch <= 8u && frames <= 131072u);
    if (frames > SIZE_MAX / ch / sizeof(float)) abort();
    size_t n = frames * ch;
    out->samples = (float*)calloc(n, sizeof(float));
    assert(out->samples != NULL);
    out->sample_rate = rate;
    out->channels = ch;
    out->frames = frames;
    for (size_t i = 0; i < frames; i++) {
        float v = (float)(0.5 * sin(2.0 * M_PI * freq * (double)i / (double)rate));
        for (uint32_t c = 0; c < ch; c++)
            out->samples[i * ch + c] = (c & 1u) ? -v : v;
    }
}

static void test_spsc_and_loopback_device(void)
{
    audiok_spsc_t* q = audiok_spsc_create(2, 64);
    assert(q != NULL);
    assert(audiok_spsc_avail_write(q) == 64);
    float in[128], out[128];
    for (int i = 0; i < 128; i++) in[i] = (float)i * 0.01f;
    assert(audiok_spsc_write(q, in, 50) == 50);
    assert(audiok_spsc_avail_read(q) == 50);
    assert(audiok_spsc_read(q, out, 30) == 30);
    for (int i = 0; i < 60; i++) assert(fabsf(out[i] - in[i]) < 1e-6f);
    assert(audiok_spsc_write(q, in, 40) == 40);
    assert(audiok_spsc_read(q, out, 60) == 60);
    audiok_spsc_reset(q);
    assert(audiok_spsc_avail_read(q) == 0);
    audiok_spsc_destroy(q);

    audiok_dev_cfg_t cfg = { 0 };
    cfg.backend = AUDIOK_BACKEND_LOOPBACK;
    cfg.direction = AUDIOK_DIR_DUPLEX;
    cfg.sample_rate = 48000;
    cfg.channels = 2;
    cfg.period_frames = 128;
    cfg.buffer_frames = 1024;
    audiok_dev_t* dev = NULL;
    assert(audiok_dev_open(&cfg, &dev) == AUDIOK_OK);
    float tone[512 * 2];
    for (int i = 0; i < 512; i++) {
        tone[i * 2] = 0.25f;
        tone[i * 2 + 1] = -0.25f;
    }
    assert(audiok_dev_write_frames(dev, tone, 512) == 512);
    assert(audiok_dev_start(dev) == AUDIOK_OK);
    float cap[512 * 2];
    uint32_t got = 0;
    for (int tries = 0; tries < 200 && got < 512; tries++) {
        uint32_t r = audiok_dev_read_frames(dev, cap + got * 2u, 512u - got);
        got += r;
        if (got < 512) {
            struct timespec ts = { 0, 2000000 };
            nanosleep(&ts, NULL);
        }
    }
    assert(got >= 256u);
    assert(fabsf(cap[0] - 0.25f) < 1e-5f);
    assert(fabsf(cap[1] + 0.25f) < 1e-5f);
    audiok_dev_stats_t st;
    audiok_dev_stats(dev, &st);
    assert(st.active_backend == AUDIOK_BACKEND_LOOPBACK && st.running == 1);
    assert(audiok_dev_stop(dev) == AUDIOK_OK);
    audiok_dev_close(dev);
}

static void test_resampler(void)
{
    audiok_pcm_t src = { 0 }, dst = { 0 };
    make_sine_pcm(44100, 2, 4410, 1000.0, &src);
    assert(audiok_resample_oneshot(&src, 48000, NULL, &dst) == AUDIOK_OK);
    assert(dst.sample_rate == 48000 && dst.channels == 2);
    assert(dst.frames >= 4790u && dst.frames <= 4810u);

    double sig_pow = 0.0, err_pow = 0.0;
    for (size_t i = 200; i + 200 < dst.frames; i++) {
        double y = dst.samples[i * 2u];
        sig_pow += y * y;
    }
    assert(sig_pow > 10.0);

    audiok_pcm_t down = { 0 };
    assert(audiok_resample_oneshot(&dst, 16000, NULL, &down) == AUDIOK_OK);
    assert(down.sample_rate == 16000 && down.frames >= 1590u && down.frames <= 1610u);
    double rms = 0.0;
    for (size_t i = 80; i + 80 < down.frames; i++)
        rms += (double)down.samples[i * 2u] * down.samples[i * 2u];
    rms = sqrt(rms / (double)(down.frames - 160u));
    (void)err_pow;
    assert(fabs(rms - 0.5 / sqrt(2.0)) < 0.04);

    audiok_pcm_free(&down);
    audiok_pcm_free(&dst);
    audiok_pcm_free(&src);
}

static void test_codecs_wav_aiff_flac_mp3_opus(void)
{
    audiok_pcm_t src = { 0 };
    make_sine_pcm(48000, 2, 4096, 440.0, &src);

    audiok_format_t fmts[4] = { AUDIOK_FMT_WAV, AUDIOK_FMT_AIFF, AUDIOK_FMT_FLAC, AUDIOK_FMT_MP3 };
    for (int f = 0; f < 4; f++) {
        uint8_t* bytes = NULL;
        size_t len = 0;
        audiok_encode_opts_t eo = { 0 };
        eo.bits_per_sample = 16;
        eo.bitrate_kbps = 192;
        assert(audiok_encode(&src, fmts[f], &eo, &bytes, &len) == AUDIOK_OK);
        assert(audiok_detect(bytes, len) == fmts[f]);
        audiok_info_t inf = { 0 };
        assert(audiok_probe(bytes, len, &inf) == AUDIOK_OK);
        assert(inf.sample_rate == 48000 && inf.channels == 2);
        audiok_pcm_t dec = { 0 };
        assert(audiok_decode(bytes, len, &dec, &inf) == AUDIOK_OK);
        assert(dec.sample_rate == 48000 && dec.channels == 2);
        if (fmts[f] == AUDIOK_FMT_WAV || fmts[f] == AUDIOK_FMT_AIFF || fmts[f] == AUDIOK_FMT_FLAC) {
            assert(dec.frames == src.frames);
            for (size_t i = 0; i < src.frames * 2u; i++)
                assert(fabsf(dec.samples[i] - src.samples[i]) < 1e-4f);
        } else {
            assert(dec.frames >= src.frames);
        }
        audiok_pcm_free(&dec);
        free(bytes);
    }

    if (audiok_has_opus()) {
        uint8_t* ob = NULL;
        size_t ol = 0;
        audiok_encode_opts_t eo = { 0 };
        eo.bitrate_kbps = 96;
        assert(audiok_encode(&src, AUDIOK_FMT_OPUS, &eo, &ob, &ol) == AUDIOK_OK);
        assert(audiok_detect(ob, ol) == AUDIOK_FMT_OPUS);
        audiok_pcm_t dec = { 0 };
        audiok_info_t inf = { 0 };
        assert(audiok_decode(ob, ol, &dec, &inf) == AUDIOK_OK);
        assert(dec.sample_rate == 48000 && dec.channels == 2 && dec.frames == src.frames);
        audiok_pcm_free(&dec);
        free(ob);
    }

    audiok_pcm_free(&src);
}

int main(void)
{
    test_spsc_and_loopback_device();
    test_resampler();
    test_codecs_wav_aiff_flac_mp3_opus();
    printf("test_audiok_core: ok\n");
    return 0;
}
