#include "core/dyn-audiok.h"
#include "core/dyn-sigk.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static int stop_calls = 0;
static int stop_after = 0;
static int stop_now(void* p) { (void)p; return 1; }
static int stop_on_n(void* p) { (void)p; return ++stop_calls >= stop_after; }

static void ref_dft_frame(const float* frame, const double* win, size_t n_fft, double* re_o, double* im_o)
{
    size_t nb = n_fft / 2u + 1u;
    const double two_pi = 6.283185307179586476925286766559;
    for (size_t k = 0; k < nb; k++) {
        double sr = 0.0, si = 0.0;
        for (size_t t = 0; t < n_fft; t++) {
            double ang = -two_pi * (double)k * (double)t / (double)n_fft;
            double v = (double)frame[t] * win[t];
            sr += v * cos(ang);
            si += v * sin(ang);
        }
        re_o[k] = sr;
        im_o[k] = si;
    }
}

int main(void)
{
    const size_t n = 1024;
    float x[1024], y[1024];
    for (size_t i = 0; i < n; i++)
        x[i] = sinf(2.0f * 3.14159265f * 440.0f * (float)i / 16000.0f);

    audiok_stft_opts_t so = { 256u, 64u, DYN_SG_WIN_HANN, 14.0, 1 };
    size_t nf = audiok_stft_frames(n, so.n_fft, so.hop, so.center);
    size_t nb = so.n_fft / 2u + 1u;
    assert(nf == 17u && nb == 129u);
    float* re = (float*)calloc(17u * 129u, sizeof(float));
    float* im = (float*)calloc(17u * 129u, sizeof(float));
    if (!re || !im) { free(re); free(im); return 1; }
    size_t got = 0;
    assert(audiok_stft(x, n, &so, re, im, &got, NULL, NULL) == AUDIOK_OK && got == nf);
    assert(audiok_stft(x, n, &so, re, im, &got, stop_now, NULL) == AUDIOK_ERR_LIMIT);
    assert(audiok_istft(re, im, nf, &so, y, n, NULL, NULL) == AUDIOK_OK);
    float max_err = 0.0f;
    for (size_t i = 0; i < n; i++) {
        float e = fabsf(x[i] - y[i]);
        if (e > max_err) max_err = e;
    }
    assert(max_err < 1e-4f);
    assert(audiok_istft(re, im, nf, &so, y, n, stop_now, NULL) == AUDIOK_ERR_LIMIT);
    stop_calls = 0; stop_after = 18;
    assert(audiok_istft(re, im, nf, &so, y, n, stop_on_n, NULL) == AUDIOK_ERR_LIMIT);

    /* Direct double-precision DFT differential for odd n_fft (center=0 and center=1) */
    const float sx[12] = { 0.5f, -0.3f, 1.2f, 0.0f, -0.8f, 0.4f, 0.9f, -1.1f, 0.2f, 0.7f, -0.6f, 0.3f };
    double w7[7], ref_r[4], ref_i[4];
    float ore[4 * 4], oim[4 * 4];
    dyn_sg_window(DYN_SG_WIN_HAMMING, 14.0, 7u, 0, w7);
    audiok_stft_opts_t odd = { 7u, 3u, DYN_SG_WIN_HAMMING, 14.0, 0 };
    assert(audiok_stft(sx, 12u, &odd, ore, oim, &got, NULL, NULL) == AUDIOK_OK && got == 2u);
    for (size_t f = 0; f < 2u; f++) {
        ref_dft_frame(sx + f * 3u, w7, 7u, ref_r, ref_i);
        for (size_t k = 0; k < 4u; k++) {
            assert(fabs((double)ore[f * 4u + k] - ref_r[k]) < 1e-5);
            assert(fabs((double)oim[f * 4u + k] - ref_i[k]) < 1e-5);
        }
    }
    /* wsum <= 1e-11 path (Hann, hop=n_fft, center=0 -> endpoint sample has w[0]==0) */
    audiok_stft_opts_t nocola = { 8u, 8u, DYN_SG_WIN_HANN, 14.0, 0 };
    float zr[5] = { 1, 0, 0, 0, 0 }, zi[5] = { 0 }, yo[8] = { 9, 9, 9, 9, 9, 9, 9, 9 };
    assert(audiok_istft(zr, zi, 1u, &nocola, yo, 8u, NULL, NULL) == AUDIOK_OK);
    assert(yo[0] == 0.0f);

    /* Odd n_fft ISTFT round-trip with center=1 */
    float sre[4 * 4], sim[4 * 4], sy[12];
    odd.center = 1;
    assert(audiok_stft(sx, 12u, &odd, sre, sim, &got, NULL, NULL) == AUDIOK_OK && got == 4u);
    assert(audiok_istft(sre, sim, got, &odd, sy, 12u, NULL, NULL) == AUDIOK_OK);
    for (size_t i = 0; i < 12u; i++) assert(isfinite(sy[i]));

    /* Mel spectrogram: power=0.5, power=3.0, zero signal floor log(1e-10), f_min>0, stop */
    audiok_mel_opts_t mo = { 16000.0, 256u, 160u, 40u, 0.0, 8000.0, 2.0, DYN_SG_WIN_HANN, 14.0, 1, 1, 1 };
    size_t mnf = audiok_stft_frames(n, mo.n_fft, mo.hop, mo.center);
    assert(mnf == 7u && mo.n_mels == 40u);
    float* mel = (float*)calloc(7u * 40u, sizeof(float));
    float* mfcc = (float*)calloc(7u * 13u, sizeof(float));
    if (!mel || !mfcc) { free(re); free(im); free(mel); free(mfcc); return 1; }
    assert(audiok_mel_spectrogram(x, n, &mo, mel, &got, NULL, NULL) == AUDIOK_OK && got == mnf);
    assert(audiok_mfcc(mel, mnf, mo.n_mels, 13u, mfcc, NULL, NULL) == AUDIOK_OK);
    assert(isfinite(mfcc[0]) && isfinite(mel[0]));
    mo.power = 0.5; mo.f_min = 100.0; mo.f_max = 8000.0 * (1.0 + 1e-12);
    assert(audiok_mel_spectrogram(x, n, &mo, mel, &got, NULL, NULL) == AUDIOK_OK);
    assert(isfinite(mel[0]));
    mo.power = 3.0; mo.log_mel = 0;
    assert(audiok_mel_spectrogram(x, n, &mo, mel, &got, NULL, NULL) == AUDIOK_OK && mel[0] >= 0.0f);
    float zeros[256] = { 0 };
    mo.log_mel = 1; mo.power = 2.0; mo.f_min = 0.0; mo.f_max = 8000.0;
    assert(audiok_mel_spectrogram(zeros, 256u, &mo, mel, &got, NULL, NULL) == AUDIOK_OK);
    assert(fabsf(mel[0] - logf(1e-10f)) < 1e-4f);
    assert(audiok_mel_spectrogram(x, n, &mo, mel, &got, stop_now, NULL) == AUDIOK_ERR_LIMIT);

    /* MFCC edge cases & stop (n_mfcc >= 17) */
    float m1[1] = { 2.0f }, o1[1] = { 0.0f };
    assert(audiok_mfcc(m1, 1u, 1u, 1u, o1, NULL, NULL) == AUDIOK_OK && fabsf(o1[0] - 2.0f) < 1e-5f);
    assert(audiok_mfcc(mel, 0u, 40u, 13u, mfcc, NULL, NULL) == AUDIOK_OK);
    assert(audiok_mfcc(NULL, 1u, 40u, 13u, mfcc, NULL, NULL) == AUDIOK_ERR_INVAL);
    assert(audiok_mfcc(mel, 1u, 0u, 1u, mfcc, NULL, NULL) == AUDIOK_ERR_INVAL);
    assert(audiok_mfcc(mel, 1u, 1025u, 1u, mfcc, NULL, NULL) == AUDIOK_ERR_INVAL);
    assert(audiok_mfcc(mel, 1u, 40u, 0u, mfcc, NULL, NULL) == AUDIOK_ERR_INVAL);
    assert(audiok_mfcc(mel, 1u, 40u, 13u, NULL, NULL, NULL) == AUDIOK_ERR_INVAL);
    float* mf17 = (float*)calloc(7u * 20u, sizeof(float));
    if (!mf17) { free(re); free(im); free(mel); free(mfcc); return 1; }
    assert(audiok_mfcc(mel, mnf, 40u, 20u, mf17, stop_now, NULL) == AUDIOK_ERR_LIMIT);
    free(mf17);

    assert(audiok_mel_filterbank(16000.0, 256u, 0u, 0.0, 8000.0, 0, mel) == AUDIOK_ERR_INVAL);
    assert(audiok_mel_filterbank(16000.0, 256u, 40u, 500.0, 400.0, 0, mel) == AUDIOK_ERR_INVAL);
    assert(audiok_mfcc(mel, mnf, 40u, 41u, mfcc, NULL, NULL) == AUDIOK_ERR_INVAL);
    free(re); free(im); free(mel); free(mfcc);
    puts("test_audiok_feat: OK");
    return 0;
}
