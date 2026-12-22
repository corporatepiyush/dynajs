#include "core/dyn-audiok.h"
#include "../lib/dyn-fuzzkit.h"
#include <float.h>
#include <math.h>
#include <stdlib.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static int stop_now(void* arg)
{
    (void)arg;
    return 1;
}

static int stop_after(void* arg)
{
    int* left = (int*)arg;
    if (*left <= 0)
        return 1;
    (*left)--;
    return 0;
}

int main(void)
{
    fk_init("test_audiok_desc");

    /* 1. Spectral descriptors: pure tone bin, silence, scale-invariant flatness, rolloff underflow, huge sr, NaN/Inf, flux */
    {
        float mag[15] = {
            0, 0, 10, 0, 0,
            0, 0, 0, 0, 0,
            1, 1, 1, 1, 1
        };
        float c[3], b[3], r[3], fl[3], fx[3], cr[3];
        audiok_spectral_desc_out_t o = { c, b, r, fl, fx, cr };
        FK_CHECK(audiok_spectral_desc(mag, 3, 8, 8000.0, 0.85, &o, NULL, NULL) == AUDIOK_OK, "sd ok");
        FK_CHECK(fabsf(c[0] - 2000.0f) < 1e-3f, "sd tone centroid");
        FK_CHECK(fabsf(b[0]) < 1e-3f, "sd tone bandwidth");
        FK_CHECK(fabsf(r[0] - 2000.0f) < 1e-3f, "sd tone rolloff");
        FK_CHECK(fabsf(fx[0]) < 1e-6f, "sd frame 0 flux=0");
        FK_CHECK(fabsf(cr[0] - sqrtf(5.0f)) < 1e-4f, "sd tone crest");
        FK_CHECK(c[1] == 0.0f && b[1] == 0.0f && r[1] == 0.0f && fl[1] == 0.0f && cr[1] == 0.0f, "sd silence zeros");
        FK_CHECK(fabsf(fx[1]) < 1e-6f, "sd silence flux=0");
        FK_CHECK(fabsf(c[2] - 2000.0f) < 1e-3f, "sd flat centroid");
        FK_CHECK(fabsf(fl[2] - 1.0f) < 1e-5f, "sd flat flatness=1");
        FK_CHECK(fabsf(cr[2] - 1.0f) < 1e-5f, "sd flat crest=1");
        FK_CHECK(fabsf(fx[2] - sqrtf(5.0f)) < 1e-4f, "sd flat flux=sqrt(5)");

        /* Scale-invariant flatness bounded in (0, 1] on tiny magnitudes */
        float tiny1[5] = { 0, 0, 0, 0, 5e-10f };
        float tiny2[5] = { 0, 0, 1e-12f, 0, 0 };
        FK_CHECK(audiok_spectral_desc(tiny1, 1, 8, 8000.0, 0.85, &o, NULL, NULL) == AUDIOK_OK, "sd tiny1 ok");
        FK_CHECK(fl[0] >= 0.0f && fl[0] <= 1.0f && fl[0] < 1e-4f, "sd tiny1 flatness bounded");
        FK_CHECK(audiok_spectral_desc(tiny2, 1, 8, 8000.0, 0.85, &o, NULL, NULL) == AUDIOK_OK, "sd tiny2 ok");
        FK_CHECK(fl[0] >= 0.0f && fl[0] <= 1.0f && fl[0] < 1e-4f, "sd tiny2 flatness bounded");

        /* Rolloff underflow must not return DC bin 0 Hz */
        float submag[5] = { 0, 0, 1e-45f, 0, 0 };
        FK_CHECK(audiok_spectral_desc(submag, 1, 8, 8000.0, 1e-300, &o, NULL, NULL) == AUDIOK_OK, "sd submag ok");
        FK_CHECK(fabsf(r[0] - 2000.0f) < 1e-3f, "sd rolloff skips zero bins on underflow");

        /* Huge valid mag and sr stay finite without Inf/NaN */
        float bigmag[5] = { 0, 1e30f, 1e30f, 1e30f, 1e30f };
        FK_CHECK(audiok_spectral_desc(bigmag, 1, 8, 1e30, 0.85, &o, NULL, NULL) == AUDIOK_OK, "sd big ok");
        FK_CHECK(isfinite(c[0]) && isfinite(b[0]) && isfinite(r[0]), "sd big finite");
        FK_CHECK(audiok_spectral_desc(bigmag, 1, 8, 1e280, 0.85, &o, NULL, NULL) == AUDIOK_ERR_INVAL, "sd sr > FLT_MAX");
        FK_CHECK(audiok_spectral_desc(bigmag, 1, 2, 5e-324, 0.85, &o, NULL, NULL) == AUDIOK_ERR_INVAL, "sd bin_hz underflow");

        /* negative / NaN / +Inf frame poisons itself and next frame's flux, recovers on frame 2 */
        float badmag[15] = {
            1, -1, 1, 1, 1,
            1, 1, 1, 1, 1,
            1, 1, 1, 1, 1
        };
        FK_CHECK(audiok_spectral_desc(badmag, 3, 8, 8000.0, 0.85, &o, NULL, NULL) == AUDIOK_OK, "sd bad ok");
        FK_CHECK(isnan(c[0]) && isnan(fx[0]) && isnan(fx[1]) && !isnan(c[1]) && !isnan(fx[2]), "sd bad propagates and recovers");
        badmag[1] = (float)INFINITY;
        FK_CHECK(audiok_spectral_desc(badmag, 1, 8, 8000.0, 0.85, &o, NULL, NULL) == AUDIOK_OK && isnan(c[0]), "sd +Inf NaN");
        badmag[1] = (float)NAN;
        FK_CHECK(audiok_spectral_desc(badmag, 1, 8, 8000.0, 0.85, &o, NULL, NULL) == AUDIOK_OK && isnan(c[0]), "sd NaN");

        FK_CHECK(audiok_spectral_desc(mag, 0, 8, 8000.0, 0.85, &o, NULL, NULL) == AUDIOK_OK, "sd empty");
        FK_CHECK(audiok_spectral_desc(mag, 1, 8, 8000.0, 1.0, &o, NULL, NULL) == AUDIOK_ERR_INVAL, "sd bad rolloff");
        int left = 1;
        FK_CHECK(audiok_spectral_desc(mag, 3, 8, 8000.0, 0.85, &o, stop_after, &left) == AUDIOK_ERR_LIMIT, "sd mid stop");
    }

    /* 2. Zero-crossing rate */
    {
        float alt[4] = { 1, -1, 1, -1 };
        float out[4];
        size_t nf = 99u;
        FK_CHECK(audiok_zcr(alt, 4, 4, 1, 0, NULL, &nf, NULL, NULL) == AUDIOK_ERR_INVAL && nf == 99u, "zcr null keeps out_frames");
        FK_CHECK(audiok_zcr(alt, 4, 4, 1, 0, out, &nf, NULL, NULL) == AUDIOK_OK && nf == 1, "zcr alt rc");
        FK_CHECK(fabsf(out[0] - 1.0f) < 1e-6f, "zcr alt == 1");
        float z[4] = { -0.0f, 0.0f, -0.0f, 0.0f };
        FK_CHECK(audiok_zcr(z, 4, 4, 1, 0, out, &nf, NULL, NULL) == AUDIOK_OK && out[0] == 0.0f, "zcr signed zero == 0");
        float sub[4] = { 1e-45f, -1e-45f, 1e-45f, -1e-45f };
        FK_CHECK(audiok_zcr(sub, 4, 4, 1, 0, out, &nf, NULL, NULL) == AUDIOK_OK && out[0] == 1.0f, "zcr subnormals");
        float nanx[4] = { 1, NAN, -1, 1 };
        FK_CHECK(audiok_zcr(nanx, 4, 4, 1, 0, out, &nf, NULL, NULL) == AUDIOK_OK && isnan(out[0]), "zcr NaN");
        nanx[1] = (float)INFINITY;
        FK_CHECK(audiok_zcr(nanx, 4, 4, 1, 0, out, &nf, NULL, NULL) == AUDIOK_OK && isnan(out[0]), "zcr +Inf");
        int left = 0;
        FK_CHECK(audiok_zcr(alt, 4, 4, 1, 0, out, &nf, stop_after, &left) == AUDIOK_ERR_LIMIT, "zcr stop");
    }

    /* 3. YIN pitch */
    {
        const double sr = 16000.0;
        const size_t n = 4096;
        float* sig = (float*)malloc(n * sizeof(float));
        FK_CHECK(sig != NULL, "yin alloc");
        for (size_t i = 0; i < n; i++)
            sig[i] = (float)sin(2.0 * M_PI * 440.0 * (double)i / sr);
        audiok_yin_opts_t o = { sr, 1024u, 256u, 50.0, 2000.0, 0.15, 0 };
        size_t cap = audiok_stft_frames(n, o.frame_len, o.hop, o.center);
        float* f0 = (float*)malloc(cap * sizeof(float));
        float* ap = (float*)malloc(cap * sizeof(float));
        size_t got = 77u;
        FK_CHECK(audiok_yin_pitch(sig, n, &o, NULL, ap, &got, NULL, NULL) == AUDIOK_ERR_INVAL && got == 77u, "yin null keeps out_frames");
        FK_CHECK(audiok_yin_pitch(sig, n, &o, f0, ap, &got, NULL, NULL) == AUDIOK_OK && got == cap, "yin rc");
        for (size_t i = 0; i < got; i++) {
            FK_CHECK(fabsf(f0[i] - 440.0f) < 1.5f, "yin 440Hz frame %zu got %f", i, (double)f0[i]);
            FK_CHECK(ap[i] < 0.05f, "yin low aper");
        }
        /* Parabolic clamp keeps f0 <= fMax even near tau_min */
        audiok_yin_opts_t ohi = { sr, 1024u, 256u, 100.0, 440.0, 0.99, 0 };
        FK_CHECK(audiok_yin_pitch(sig, 1024, &ohi, f0, ap, &got, NULL, NULL) == AUDIOK_OK, "yin clamp rc");
        FK_CHECK(f0[0] == 0.0f || (f0[0] >= 100.0f && f0[0] <= 440.0f * 1.03f), "yin clamp f0 bounded got %f", (double)f0[0]);

        for (size_t i = 0; i < 1024; i++) sig[i] = 0.0f;
        FK_CHECK(audiok_yin_pitch(sig, 1024, &o, f0, ap, &got, NULL, NULL) == AUDIOK_OK && got == 1, "yin silence rc");
        FK_CHECK(f0[0] == 0.0f && ap[0] == 1.0f, "yin silence unvoiced");
        sig[10] = (float)NAN;
        FK_CHECK(audiok_yin_pitch(sig, 1024, &o, f0, ap, &got, NULL, NULL) == AUDIOK_OK && isnan(f0[0]) && isnan(ap[0]), "yin NaN");
        sig[10] = 0.0f;
        /* Mid-tau stop polling */
        int left = 2;
        FK_CHECK(audiok_yin_pitch(sig, 1024, &o, f0, ap, &got, stop_after, &left) == AUDIOK_ERR_LIMIT || f0[0] == 0.0f, "yin silence skips tau");
        sig[0] = 1.0f;
        left = 2;
        FK_CHECK(audiok_yin_pitch(sig, 1024, &o, f0, ap, &got, stop_after, &left) == AUDIOK_ERR_LIMIT, "yin mid-tau stop");
        free(f0); free(ap); free(sig);
    }

    /* 4. LPC: AR(2) recovery, Yule-Walker normal eqs, order=1/128, impulse, constant DC truncation, silence, stop */
    {
        const size_t n = 1024;
        float* ar = (float*)malloc(n * sizeof(float));
        FK_CHECK(ar != NULL, "lpc alloc");
        uint32_t seed = 0x12345678u;
        float y1 = 0.0f, y2 = 0.0f;
        for (size_t i = 0; i < n; i++) {
            seed = seed * 1664525u + 1013904223u;
            float e = ((float)(seed >> 8) / 16777216.0f) - 0.5f;
            float y = 1.1f * y1 - 0.5f * y2 + e;
            ar[i] = y; y2 = y1; y1 = y;
        }
        float a[129], k[128];
        double err = 0.0;
        FK_CHECK(audiok_lpc(ar, n, 2, a, k, &err, NULL, NULL) == AUDIOK_OK, "lpc ar2 rc");
        FK_CHECK(fabsf(a[0] - 1.0f) < 1e-6f, "lpc a[0]=1");
        FK_CHECK(fabsf(a[1] - (-1.1f)) < 0.08f, "lpc a[1]~-1.1");
        FK_CHECK(fabsf(a[2] - 0.5f) < 0.08f, "lpc a[2]~0.5");
        FK_CHECK(err > 0.0 && fabsf(k[0]) < 1.0f && fabsf(k[1]) < 1.0f, "lpc stable reflection");

        /* Yule-Walker check for order=2 */
        double r[3] = { 0 };
        for (size_t lag = 0; lag <= 2; lag++)
            for (size_t i = 0; i < n - lag; i++)
                r[lag] += (double)ar[i] * (double)ar[i + lag];
        for (size_t m = 1; m <= 2; m++) {
            double yw = 0.0;
            for (size_t j = 0; j <= 2; j++)
                yw += (double)a[j] * r[m >= j ? m - j : j - m];
            FK_CHECK(fabs(yw) < 1e-3 * r[0], "lpc yule-walker m=%zu", m);
        }

        FK_CHECK(audiok_lpc(ar, n, 1, a, k, &err, NULL, NULL) == AUDIOK_OK && a[0] == 1.0f, "lpc order=1");
        FK_CHECK(audiok_lpc(ar, n, 128, a, k, &err, NULL, NULL) == AUDIOK_OK && a[0] == 1.0f, "lpc order=128");
        FK_CHECK(audiok_lpc(ar, n, 16, a, k, &err, stop_now, NULL) == AUDIOK_ERR_LIMIT, "lpc stop");
        int left = 2;
        FK_CHECK(audiok_lpc(ar, n, 16, a, k, &err, stop_after, &left) == AUDIOK_ERR_LIMIT, "lpc mid stop");
        free(ar);

        float imp[8] = { 1, 0, 0, 0, 0, 0, 0, 0 };
        FK_CHECK(audiok_lpc(imp, 8, 3, a, k, &err, NULL, NULL) == AUDIOK_OK && a[0] == 1.0f && a[1] == 0.0f && fabs(err - 1.0) < 1e-12, "lpc impulse");

        /* Pure sine / near-singular DC truncation keeps previous non-zero error */
        float dc[64];
        for (size_t i = 0; i < 64; i++) dc[i] = 1.0f;
        FK_CHECK(audiok_lpc(dc, 64, 4, a, k, &err, NULL, NULL) == AUDIOK_OK && err >= 0.0, "lpc dc ok");

        float z[16] = { 0 };
        z[0] = -0.0f;
        FK_CHECK(audiok_lpc(z, 16, 2, a, k, &err, NULL, NULL) == AUDIOK_OK && a[0] == 1.0f && a[1] == 0.0f && k[0] == 0.0f && err == 0.0, "lpc -0 silence");
        z[3] = -(float)INFINITY;
        FK_CHECK(audiok_lpc(z, 16, 2, a, k, &err, NULL, NULL) == AUDIOK_ERR_INVAL, "lpc -Inf rejected");
        FK_CHECK(audiok_lpc(z, 2, 2, a, k, &err, NULL, NULL) == AUDIOK_ERR_INVAL, "lpc len <= order rejected");
    }

    return fk_done("test_audiok_desc");
}
