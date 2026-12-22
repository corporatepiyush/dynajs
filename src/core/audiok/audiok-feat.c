#include "../dyn-audiok.h"
#include "../dyn-sigk.h"
#include "../dyn-harden.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define AKF_MAX_KAISER_BETA 700.0

static int akf_valid_win(int win, double beta)
{
    if (win < DYN_SG_WIN_BOXCAR || win > DYN_SG_WIN_KAISER)
        return 0;
    if (win == DYN_SG_WIN_KAISER && (!isfinite(beta) || beta < 0.0 || beta > AKF_MAX_KAISER_BETA))
        return 0;
    return 1;
}

static int akf_frames_checked(size_t len, uint32_t n_fft, uint32_t hop, int center, size_t* out)
{
    if (n_fft < 2u || n_fft > AUDIOK_MAX_FFT || hop == 0u)
        return AUDIOK_ERR_INVAL;
    size_t pad2 = center ? ((size_t)(n_fft / 2u) * 2u) : 0u;
    size_t padded = 0;
    if (DYN_CKD_ADD(&padded, len, pad2))
        return AUDIOK_ERR_LIMIT;
    if (padded < (size_t)n_fft) {
        *out = 0u;
        return AUDIOK_OK;
    }
    size_t n_frames = (padded - (size_t)n_fft) / (size_t)hop + 1u;
    size_t span = 0;
    if (n_frames > 0u && (DYN_CKD_MUL(&span, n_frames - 1u, (size_t)hop) || DYN_CKD_ADD(&span, span, (size_t)n_fft)))
        return AUDIOK_ERR_LIMIT;
    *out = n_frames;
    return AUDIOK_OK;
}

size_t audiok_stft_frames(size_t len, uint32_t n_fft, uint32_t hop, int center)
{
    size_t f = 0;
    return akf_frames_checked(len, n_fft, hop, center, &f) == AUDIOK_OK ? f : 0u;
}

static int akf_check_mel_params(double sr, uint32_t n_fft, uint32_t n_mels, double f_min, double f_max)
{
    if (!isfinite(sr) || sr <= 0.0 || n_fft < 2u || n_fft > AUDIOK_MAX_FFT)
        return AUDIOK_ERR_INVAL;
    if (n_mels == 0u || n_mels > AUDIOK_MAX_MELS)
        return AUDIOK_ERR_INVAL;
    double nyq = sr * 0.5;
    if (!isfinite(f_min) || !isfinite(f_max) || f_min < 0.0 || f_max <= f_min || f_max > nyq * (1.0 + 1e-12))
        return AUDIOK_ERR_INVAL;
    return AUDIOK_OK;
}

static double hz_to_mel(double hz)
{
    return 2595.0 * log10(1.0 + hz / 700.0);
}

static double mel_to_hz(double mel)
{
    return 700.0 * (pow(10.0, mel / 2595.0) - 1.0);
}

static int akf_fill_mel_hz(double f_min, double f_max, uint32_t n_mels, double* hz)
{
    size_t pts = (size_t)n_mels + 2u;
    double m0 = hz_to_mel(f_min);
    double m1 = hz_to_mel(f_max);
    for (size_t i = 0; i < pts; i++) {
        double m = m0 + (m1 - m0) * ((double)i / (double)(pts - 1u));
        hz[i] = mel_to_hz(m);
    }
    return AUDIOK_OK;
}

int audiok_mel_filterbank(double sample_rate, uint32_t n_fft, uint32_t n_mels,
    double f_min, double f_max, int slaney_norm, float* out_fb)
{
    if (!out_fb)
        return AUDIOK_ERR_INVAL;
    int rc = akf_check_mel_params(sample_rate, n_fft, n_mels, f_min, f_max);
    if (rc != AUDIOK_OK)
        return rc;
    size_t n_bins = (size_t)(n_fft / 2u) + 1u;
    size_t total = 0, out_bytes = 0;
    if (DYN_CKD_MUL(&total, (size_t)n_mels, n_bins) || DYN_CKD_MUL(&out_bytes, total, sizeof(float)))
        return AUDIOK_ERR_LIMIT;
    double* hz = (double*)malloc(((size_t)n_mels + 2u) * sizeof(double));
    if (!hz)
        return AUDIOK_ERR_NOMEM;
    akf_fill_mel_hz(f_min, f_max, n_mels, hz);
    memset(out_fb, 0, out_bytes);
    double bin_hz = sample_rate / (double)n_fft;
    for (uint32_t m = 0; m < n_mels; m++) {
        double fl = hz[m], fc = hz[m + 1u], fr = hz[m + 2u];
        double up = fc - fl, dn = fr - fc;
        double norm = slaney_norm && (fr > fl) ? (2.0 / (fr - fl)) : 1.0;
        size_t k_lo = (size_t)ceil(fl / bin_hz);
        size_t k_hi = (size_t)floor(fr / bin_hz);
        if (k_hi >= n_bins)
            k_hi = n_bins - 1u;
        float* row = out_fb + (size_t)m * n_bins;
        for (size_t k = k_lo; k <= k_hi; k++) {
            double fk = (double)k * bin_hz;
            double v = 0.0;
            if (fk >= fl && fk <= fc && up > 0.0)
                v = (fk - fl) / up;
            else if (fk > fc && fk <= fr && dn > 0.0)
                v = (fr - fk) / dn;
            row[k] = (float)(v * norm);
        }
    }
    free(hz);
    return AUDIOK_OK;
}

typedef struct {
    uint32_t k0;
    uint32_t k1;
    size_t off;
} AkfMelBand;

typedef struct {
    AkfMelBand* bands;
    double* weights;
    size_t min_k;
    size_t max_k;
} AkfSparseFb;

static void akf_sparse_fb_free(AkfSparseFb* s)
{
    free(s->bands);
    free(s->weights);
    s->bands = NULL;
    s->weights = NULL;
}

static int akf_build_sparse_fb(double sr, uint32_t n_fft, uint32_t n_mels, double f_min, double f_max,
    int slaney_norm, AkfSparseFb* out, audiok_stop_fn stop, void* stop_arg)
{
    memset(out, 0, sizeof(*out));
    size_t n_bins = (size_t)(n_fft / 2u) + 1u;
    double* hz = (double*)malloc(((size_t)n_mels + 2u) * sizeof(double));
    AkfMelBand* bands = (AkfMelBand*)calloc(n_mels, sizeof(AkfMelBand));
    if (!hz || !bands) {
        free(hz);
        free(bands);
        return AUDIOK_ERR_NOMEM;
    }
    akf_fill_mel_hz(f_min, f_max, n_mels, hz);
    double bin_hz = sr / (double)n_fft;
    size_t nnz = 0, min_k = n_bins, max_k = 0;
    for (uint32_t m = 0; m < n_mels; m++) {
        size_t k_lo = (size_t)ceil(hz[m] / bin_hz);
        size_t k_hi = (size_t)floor(hz[m + 2u] / bin_hz);
        if (k_hi >= n_bins)
            k_hi = n_bins - 1u;
        if (k_lo <= k_hi && k_lo < n_bins) {
            bands[m].k0 = (uint32_t)k_lo;
            bands[m].k1 = (uint32_t)(k_hi + 1u);
            bands[m].off = nnz;
            nnz += (k_hi - k_lo + 1u);
            if (k_lo < min_k) min_k = k_lo;
            if (k_hi > max_k) max_k = k_hi;
        }
    }
    size_t w_bytes = 0;
    if (DYN_CKD_MUL(&w_bytes, nnz ? nnz : 1u, sizeof(double))) {
        free(hz);
        free(bands);
        return AUDIOK_ERR_LIMIT;
    }
    double* weights = (double*)malloc(w_bytes);
    if (!weights) {
        free(hz);
        free(bands);
        return AUDIOK_ERR_NOMEM;
    }
    for (uint32_t m = 0; m < n_mels; m++) {
        if (stop && stop(stop_arg)) {
            free(hz);
            free(bands);
            free(weights);
            return AUDIOK_ERR_LIMIT;
        }
        double fl = hz[m], fc = hz[m + 1u], fr = hz[m + 2u];
        double up = fc - fl, dn = fr - fc;
        double norm = slaney_norm && (fr > fl) ? (2.0 / (fr - fl)) : 1.0;
        double* dst = weights + bands[m].off;
        for (uint32_t k = bands[m].k0; k < bands[m].k1; k++) {
            double fk = (double)k * bin_hz;
            double v = 0.0;
            if (fk >= fl && fk <= fc && up > 0.0)
                v = (fk - fl) / up;
            else if (fk > fc && fk <= fr && dn > 0.0)
                v = (fr - fk) / dn;
            dst[k - bands[m].k0] = v * norm;
        }
    }
    free(hz);
    out->bands = bands;
    out->weights = weights;
    out->min_k = min_k;
    out->max_k = max_k;
    return AUDIOK_OK;
}

int audiok_stft(const float* x, size_t len, const audiok_stft_opts_t* opts,
    float* out_re, float* out_im, size_t* out_frames, audiok_stop_fn stop, void* stop_arg)
{
    if (!opts || !out_frames || !akf_valid_win(opts->window, opts->beta))
        return AUDIOK_ERR_INVAL;
    size_t n_frames = 0;
    int rc = akf_frames_checked(len, opts->n_fft, opts->hop, opts->center, &n_frames);
    if (rc != AUDIOK_OK)
        return rc;
    if (n_frames == 0u) {
        *out_frames = 0u;
        return AUDIOK_OK;
    }
    if ((len > 0u && !x) || !out_re || !out_im)
        return AUDIOK_ERR_INVAL;
    uint32_t n_fft = opts->n_fft, hop = opts->hop;
    size_t n_bins = (size_t)(n_fft / 2u) + 1u;
    size_t pad = opts->center ? (size_t)(n_fft / 2u) : 0u;
    size_t out_n = 0;
    if (DYN_CKD_MUL(&out_n, n_frames, n_bins))
        return AUDIOK_ERR_LIMIT;

    size_t sc_n = 0, sc_bytes = 0;
    if (DYN_CKD_ADD(&sc_n, (size_t)n_fft * 2u, n_bins * 2u) || DYN_CKD_MUL(&sc_bytes, sc_n, sizeof(double)))
        return AUDIOK_ERR_LIMIT;
    double* sc = (double*)malloc(sc_bytes);
    if (!sc)
        return AUDIOK_ERR_NOMEM;
    double* win = sc;
    double* frame = win + n_fft;
    double* re = frame + n_fft;
    double* im = re + n_bins;
    dyn_sg_window((dyn_sg_window_t)opts->window, opts->beta, n_fft, 0, win);
    if (isnan(win[0])) {
        free(sc);
        return AUDIOK_ERR_NOMEM;
    }

    for (size_t f = 0; f < n_frames; f++) {
        if (stop && stop(stop_arg)) {
            free(sc);
            return AUDIOK_ERR_LIMIT;
        }
        size_t raw0 = f * (size_t)hop;
        for (uint32_t i = 0; i < n_fft; i++) {
            size_t raw = raw0 + (size_t)i;
            frame[i] = (raw >= pad && raw - pad < len) ? ((double)x[raw - pad] * win[i]) : 0.0;
        }
        int src = dyn_sg_rfft(frame, n_fft, re, im);
        if (src != DYN_SG_OK) {
            free(sc);
            return src == DYN_SG_E_OOM ? AUDIOK_ERR_NOMEM : AUDIOK_ERR_INVAL;
        }
        float* ore = out_re + f * n_bins;
        float* oim = out_im + f * n_bins;
        for (size_t k = 0; k < n_bins; k++) {
            ore[k] = (float)re[k];
            oim[k] = (float)im[k];
        }
    }
    free(sc);
    *out_frames = n_frames;
    return AUDIOK_OK;
}

int audiok_istft(const float* re, const float* im, size_t n_frames, const audiok_stft_opts_t* opts,
    float* out, size_t out_len, audiok_stop_fn stop, void* stop_arg)
{
    if (!opts || !akf_valid_win(opts->window, opts->beta))
        return AUDIOK_ERR_INVAL;
    if (opts->n_fft < 2u || opts->n_fft > AUDIOK_MAX_FFT || opts->hop == 0u)
        return AUDIOK_ERR_INVAL;
    if (out_len == 0u || n_frames == 0u) {
        if (out && out_len > 0u)
            memset(out, 0, out_len * sizeof(float));
        return AUDIOK_OK;
    }
    if (!re || !im || !out)
        return AUDIOK_ERR_INVAL;
    uint32_t n_fft = opts->n_fft, hop = opts->hop;
    size_t n_bins = (size_t)(n_fft / 2u) + 1u;
    size_t pad = opts->center ? (size_t)(n_fft / 2u) : 0u;
    size_t in_n = 0, span = 0;
    if (DYN_CKD_MUL(&in_n, n_frames, n_bins)
        || DYN_CKD_MUL(&span, n_frames - 1u, (size_t)hop)
        || DYN_CKD_ADD(&span, span, (size_t)n_fft))
        return AUDIOK_ERR_LIMIT;

    size_t acc_bytes = 0, sc_n = 0, sc_bytes = 0;
    if (DYN_CKD_MUL(&acc_bytes, out_len, sizeof(double))
        || DYN_CKD_ADD(&sc_n, (size_t)n_fft * 2u, n_bins * 2u)
        || DYN_CKD_MUL(&sc_bytes, sc_n, sizeof(double)))
        return AUDIOK_ERR_LIMIT;
    double* acc = (double*)calloc(out_len, sizeof(double));
    double* wsum = (double*)calloc(out_len, sizeof(double));
    double* sc = (double*)malloc(sc_bytes);
    if (!acc || !wsum || !sc) {
        free(acc);
        free(wsum);
        free(sc);
        return AUDIOK_ERR_NOMEM;
    }
    double* win = sc;
    double* time = win + n_fft;
    double* fre = time + n_fft;
    double* fim = fre + n_bins;
    dyn_sg_window((dyn_sg_window_t)opts->window, opts->beta, n_fft, 0, win);
    if (isnan(win[0])) {
        free(acc);
        free(wsum);
        free(sc);
        return AUDIOK_ERR_NOMEM;
    }

    for (size_t f = 0; f < n_frames; f++) {
        if (stop && stop(stop_arg)) {
            free(acc);
            free(wsum);
            free(sc);
            return AUDIOK_ERR_LIMIT;
        }
        const float* ire = re + f * n_bins;
        const float* iim = im + f * n_bins;
        for (size_t k = 0; k < n_bins; k++) {
            fre[k] = (double)ire[k];
            fim[k] = (double)iim[k];
        }
        int src = dyn_sg_irfft(fre, fim, (uint32_t)n_bins, n_fft, time);
        if (src != DYN_SG_OK) {
            free(acc);
            free(wsum);
            free(sc);
            return src == DYN_SG_E_OOM ? AUDIOK_ERR_NOMEM : AUDIOK_ERR_INVAL;
        }
        size_t raw0 = f * (size_t)hop;
        for (uint32_t i = 0; i < n_fft; i++) {
            size_t raw = raw0 + (size_t)i;
            if (raw >= pad && raw - pad < out_len) {
                size_t oi = raw - pad;
                double w = win[i];
                acc[oi] += time[i] * w;
                wsum[oi] += w * w;
            }
        }
    }
    for (size_t i = 0; i < out_len; i++) {
        if ((i & 4095u) == 0u && stop && stop(stop_arg)) {
            free(acc);
            free(wsum);
            free(sc);
            return AUDIOK_ERR_LIMIT;
        }
        out[i] = wsum[i] > 1e-11 ? (float)(acc[i] / wsum[i]) : 0.0f;
    }
    free(acc);
    free(wsum);
    free(sc);
    return AUDIOK_OK;
}

int audiok_mel_spectrogram(const float* x, size_t len, const audiok_mel_opts_t* opts,
    float* out_mel, size_t* out_frames, audiok_stop_fn stop, void* stop_arg)
{
    if (!opts || !out_frames || !akf_valid_win(opts->window, opts->beta))
        return AUDIOK_ERR_INVAL;
    if (!isfinite(opts->power) || opts->power <= 0.0)
        return AUDIOK_ERR_INVAL;
    int rc = akf_check_mel_params(opts->sample_rate, opts->n_fft, opts->n_mels, opts->f_min, opts->f_max);
    if (rc != AUDIOK_OK)
        return rc;
    size_t n_frames = 0;
    rc = akf_frames_checked(len, opts->n_fft, opts->hop, opts->center, &n_frames);
    if (rc != AUDIOK_OK)
        return rc;
    if (n_frames == 0u) {
        *out_frames = 0u;
        return AUDIOK_OK;
    }
    if ((len > 0u && !x) || !out_mel)
        return AUDIOK_ERR_INVAL;

    uint32_t n_fft = opts->n_fft, hop = opts->hop, n_mels = opts->n_mels;
    size_t n_bins = (size_t)(n_fft / 2u) + 1u;
    size_t pad = opts->center ? (size_t)(n_fft / 2u) : 0u;
    size_t out_n = 0, sc_n = 0, sc_bytes = 0;
    if (DYN_CKD_MUL(&out_n, n_frames, (size_t)n_mels)
        || DYN_CKD_ADD(&sc_n, (size_t)n_fft * 2u, n_bins * 3u)
        || DYN_CKD_MUL(&sc_bytes, sc_n, sizeof(double)))
        return AUDIOK_ERR_LIMIT;
    AkfSparseFb sfb;
    rc = akf_build_sparse_fb(opts->sample_rate, n_fft, n_mels, opts->f_min, opts->f_max, opts->slaney_norm, &sfb, stop, stop_arg);
    if (rc != AUDIOK_OK)
        return rc;
    double* sc = (double*)malloc(sc_bytes);
    if (!sc) {
        akf_sparse_fb_free(&sfb);
        return AUDIOK_ERR_NOMEM;
    }
    double* win = sc;
    double* frame = win + n_fft;
    double* re = frame + n_fft;
    double* im = re + n_bins;
    double* spec = im + n_bins;
    dyn_sg_window((dyn_sg_window_t)opts->window, opts->beta, n_fft, 0, win);
    if (isnan(win[0])) {
        free(sc);
        akf_sparse_fb_free(&sfb);
        return AUDIOK_ERR_NOMEM;
    }
    double half_p = 0.5 * opts->power;
    int is_pow2 = (opts->power == 2.0);
    int is_pow1 = (opts->power == 1.0);
    int has_active = sfb.min_k <= sfb.max_k && sfb.min_k < n_bins;

    for (size_t f = 0; f < n_frames; f++) {
        if (stop && stop(stop_arg)) {
            free(sc);
            akf_sparse_fb_free(&sfb);
            return AUDIOK_ERR_LIMIT;
        }
        size_t raw0 = f * (size_t)hop;
        for (uint32_t i = 0; i < n_fft; i++) {
            size_t raw = raw0 + (size_t)i;
            frame[i] = (raw >= pad && raw - pad < len) ? ((double)x[raw - pad] * win[i]) : 0.0;
        }
        int src = dyn_sg_rfft(frame, n_fft, re, im);
        if (src != DYN_SG_OK) {
            free(sc);
            akf_sparse_fb_free(&sfb);
            return src == DYN_SG_E_OOM ? AUDIOK_ERR_NOMEM : AUDIOK_ERR_INVAL;
        }
        if (has_active) {
            for (size_t k = sfb.min_k; k <= sfb.max_k; k++) {
                double p2 = re[k] * re[k] + im[k] * im[k];
                spec[k] = is_pow2 ? p2 : (is_pow1 ? sqrt(p2) : pow(p2, half_p));
            }
        }
        float* om = out_mel + f * (size_t)n_mels;
        for (uint32_t m = 0; m < n_mels; m++) {
            const AkfMelBand* b = &sfb.bands[m];
            const double* w = sfb.weights + b->off;
            uint32_t k = b->k0, k1 = b->k1;
            double a0 = 0.0, a1 = 0.0, a2 = 0.0, a3 = 0.0, acc;
            for (; k + 4u <= k1; k += 4u) {
                uint32_t off = k - b->k0;
                a0 += w[off] * spec[k];
                a1 += w[off + 1u] * spec[k + 1u];
                a2 += w[off + 2u] * spec[k + 2u];
                a3 += w[off + 3u] * spec[k + 3u];
            }
            acc = (a0 + a1) + (a2 + a3);
            for (; k < k1; k++)
                acc += w[k - b->k0] * spec[k];
            if (opts->log_mel)
                acc = isnan(acc) ? acc : log(acc > 1e-10 ? acc : 1e-10);
            om[m] = (float)acc;
        }
    }
    free(sc);
    akf_sparse_fb_free(&sfb);
    *out_frames = n_frames;
    return AUDIOK_OK;
}

int audiok_mfcc(const float* log_mel, size_t n_frames, uint32_t n_mels, uint32_t n_mfcc,
    float* out_mfcc, audiok_stop_fn stop, void* stop_arg)
{
    if (n_mels == 0u || n_mels > AUDIOK_MAX_MELS || n_mfcc == 0u || n_mfcc > n_mels)
        return AUDIOK_ERR_INVAL;
    if (n_frames == 0u)
        return AUDIOK_OK;
    if (!log_mel || !out_mfcc)
        return AUDIOK_ERR_INVAL;
    size_t in_n = 0, out_n = 0, dct_n = 0, dct_bytes = 0;
    if (DYN_CKD_MUL(&in_n, n_frames, (size_t)n_mels)
        || DYN_CKD_MUL(&out_n, n_frames, (size_t)n_mfcc)
        || DYN_CKD_MUL(&dct_n, (size_t)n_mfcc, (size_t)n_mels)
        || DYN_CKD_MUL(&dct_bytes, dct_n, sizeof(double)))
        return AUDIOK_ERR_LIMIT;
    double* dct = (double*)malloc(dct_bytes);
    if (!dct)
        return AUDIOK_ERR_NOMEM;
    double inv_mels = 1.0 / (double)n_mels;
    double s0 = sqrt(inv_mels);
    double sk = sqrt(2.0 * inv_mels);
    for (uint32_t k = 0; k < n_mfcc; k++) {
        if ((k & 15u) == 0u && stop && stop(stop_arg)) {
            free(dct);
            return AUDIOK_ERR_LIMIT;
        }
        double scale = (k == 0u) ? s0 : sk;
        double step = M_PI * (double)k * inv_mels;
        double* row = dct + (size_t)k * (size_t)n_mels;
        for (uint32_t m = 0; m < n_mels; m++)
            row[m] = scale * cos(step * ((double)m + 0.5));
    }
    for (size_t f = 0; f < n_frames; f++) {
        if (stop && stop(stop_arg)) {
            free(dct);
            return AUDIOK_ERR_LIMIT;
        }
        const float* in_row = log_mel + f * (size_t)n_mels;
        float* out_row = out_mfcc + f * (size_t)n_mfcc;
        for (uint32_t k = 0; k < n_mfcc; k++) {
            const double* row = dct + (size_t)k * (size_t)n_mels;
            uint32_t m = 0u;
            double a0 = 0.0, a1 = 0.0, a2 = 0.0, a3 = 0.0, acc;
            for (; m + 4u <= n_mels; m += 4u) {
                a0 += row[m] * (double)in_row[m];
                a1 += row[m + 1u] * (double)in_row[m + 1u];
                a2 += row[m + 2u] * (double)in_row[m + 2u];
                a3 += row[m + 3u] * (double)in_row[m + 3u];
            }
            acc = (a0 + a1) + (a2 + a3);
            for (; m < n_mels; m++)
                acc += row[m] * (double)in_row[m];
            out_row[k] = (float)acc;
        }
    }
    free(dct);
    return AUDIOK_OK;
}
