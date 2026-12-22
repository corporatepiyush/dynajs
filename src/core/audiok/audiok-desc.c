#include "../dyn-audiok.h"
#include "../dyn-harden.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

static int akd_check_frames(size_t len, uint32_t win, uint32_t hop, int center, size_t* out)
{
    if (win < 2u || win > AUDIOK_MAX_FFT || hop == 0u)
        return AUDIOK_ERR_INVAL;
    size_t pad2 = center ? ((size_t)(win / 2u) * 2u) : 0u;
    size_t padded = 0;
    if (DYN_CKD_ADD(&padded, len, pad2))
        return AUDIOK_ERR_LIMIT;
    if (padded < (size_t)win) {
        *out = 0u;
        return AUDIOK_OK;
    }
    size_t nf = (padded - (size_t)win) / (size_t)hop + 1u;
    size_t span = 0;
    if (nf > 0u && (DYN_CKD_MUL(&span, nf - 1u, (size_t)hop) || DYN_CKD_ADD(&span, span, (size_t)win)))
        return AUDIOK_ERR_LIMIT;
    *out = nf;
    return AUDIOK_OK;
}

static inline float akd_sample(const float* x, size_t len, size_t start, size_t pad, size_t j)
{
    size_t p = start + j;
    if (p < pad)
        return 0.0f;
    size_t idx = p - pad;
    return idx < len ? x[idx] : 0.0f;
}

int audiok_spectral_desc(const float* mag, size_t n_frames, uint32_t n_fft, double sample_rate,
    double rolloff_frac, const audiok_spectral_desc_out_t* out, audiok_stop_fn stop, void* stop_arg)
{
    if (!out || n_fft < 2u || n_fft > AUDIOK_MAX_FFT)
        return AUDIOK_ERR_INVAL;
    if (!isfinite(sample_rate) || !(sample_rate > 0.0) || sample_rate > (double)FLT_MAX)
        return AUDIOK_ERR_INVAL;
    double bin_hz = sample_rate / (double)n_fft;
    if (!(bin_hz > 0.0))
        return AUDIOK_ERR_INVAL;
    if (!isfinite(rolloff_frac) || !(rolloff_frac > 0.0) || !(rolloff_frac < 1.0))
        return AUDIOK_ERR_INVAL;
    if (n_frames == 0u)
        return AUDIOK_OK;
    if (!mag || !out->centroid || !out->bandwidth || !out->rolloff
        || !out->flatness || !out->flux || !out->crest)
        return AUDIOK_ERR_INVAL;
    size_t n_bins = (size_t)(n_fft / 2u) + 1u;
    size_t total = 0;
    if (DYN_CKD_MUL(&total, n_frames, n_bins))
        return AUDIOK_ERR_LIMIT;

    double inv_bins = 1.0 / (double)n_bins;
    int prev_bad = 0;

    for (size_t t = 0u; t < n_frames; t++) {
        if (stop && stop(stop_arg))
            return AUDIOK_ERR_LIMIT;
        const float* row = mag + t * n_bins;
        double max_m = 0.0;
        int bad = 0;
        for (size_t k = 0u; k < n_bins; k++) {
            double v = (double)row[k];
            if (!isfinite(v) || v < 0.0) {
                bad = 1;
                break;
            }
            if (v > max_m)
                max_m = v;
        }
        if (bad) {
            out->centroid[t] = (float)NAN;
            out->bandwidth[t] = (float)NAN;
            out->rolloff[t] = (float)NAN;
            out->flatness[t] = (float)NAN;
            out->flux[t] = (float)NAN;
            out->crest[t] = (float)NAN;
            prev_bad = 1;
            continue;
        }
        if (max_m == 0.0) {
            out->centroid[t] = 0.0f;
            out->bandwidth[t] = 0.0f;
            out->rolloff[t] = 0.0f;
            out->flatness[t] = 0.0f;
            out->crest[t] = 0.0f;
        } else {
            /* Normalize bins by max_m so sums stay bounded and flatness is scale-invariant in (0, 1]. */
            double inv_max = 1.0 / max_m;
            double sum_n = 0.0, sum_kn = 0.0, sum_p = 0.0, sum_log = 0.0, sum_fl = 0.0;
            for (size_t k = 0u; k < n_bins; k++) {
                double vn = (double)row[k] * inv_max;
                double vf = vn > 1e-10 ? vn : 1e-10;
                sum_n += vn;
                sum_kn += (double)k * vn;
                sum_p += vn * vn;
                sum_log += log(vf);
                sum_fl += vf;
            }
            double cent_k = sum_kn / sum_n;
            double var_k = 0.0, cum = 0.0, target = rolloff_frac * sum_n;
            size_t roll_k = n_bins - 1u;
            int got_roll = 0;
            for (size_t k = 0u; k < n_bins; k++) {
                double vn = (double)row[k] * inv_max;
                double dk = (double)k - cent_k;
                var_k += dk * dk * vn;
                if (!got_roll) {
                    cum += vn;
                    if (vn > 0.0 && cum >= target) {
                        roll_k = k;
                        got_roll = 1;
                    }
                }
            }
            double arith = sum_fl * inv_bins;
            double geom = exp(sum_log * inv_bins);
            double flat = geom / arith;
            double rms = sqrt(sum_p * inv_bins);
            out->centroid[t] = (float)(cent_k * bin_hz);
            out->bandwidth[t] = (float)(sqrt(var_k / sum_n) * bin_hz);
            out->rolloff[t] = (float)((double)roll_k * bin_hz);
            out->flatness[t] = (float)(flat > 1.0 ? 1.0 : flat);
            out->crest[t] = rms > 0.0 ? (float)(1.0 / rms) : 0.0f;
        }
        if (t == 0u) {
            out->flux[t] = 0.0f;
        } else if (prev_bad) {
            out->flux[t] = (float)NAN;
        } else {
            const float* prev = mag + (t - 1u) * n_bins;
            double fsum = 0.0;
            for (size_t k = 0u; k < n_bins; k++) {
                double d = (double)row[k] - (double)prev[k];
                if (d > 0.0)
                    fsum += d * d;
            }
            out->flux[t] = (float)sqrt(fsum);
        }
        prev_bad = 0;
    }
    return AUDIOK_OK;
}

int audiok_zcr(const float* x, size_t len, uint32_t frame_len, uint32_t hop, int center,
    float* out, size_t* out_frames, audiok_stop_fn stop, void* stop_arg)
{
    size_t nf = 0;
    int rc = akd_check_frames(len, frame_len, hop, center, &nf);
    if (rc != AUDIOK_OK)
        return rc;
    if (nf > 0u && ((len > 0u && !x) || !out))
        return AUDIOK_ERR_INVAL;
    if (out_frames)
        *out_frames = nf;
    if (nf == 0u)
        return AUDIOK_OK;

    size_t pad = center ? (size_t)(frame_len / 2u) : 0u;
    double inv_pairs = 1.0 / (double)(frame_len - 1u);
    for (size_t t = 0u; t < nf; t++) {
        if (stop && stop(stop_arg))
            return AUDIOK_ERR_LIMIT;
        size_t start = t * (size_t)hop;
        float prev = akd_sample(x, len, start, pad, 0u);
        if (!isfinite(prev)) {
            out[t] = (float)NAN;
            continue;
        }
        int prev_pos = prev >= 0.0f;
        size_t crossings = 0u;
        int bad = 0;
        for (size_t j = 1u; j < (size_t)frame_len; j++) {
            float cur = akd_sample(x, len, start, pad, j);
            if (!isfinite(cur)) {
                bad = 1;
                break;
            }
            int cur_pos = cur >= 0.0f;
            if (cur_pos != prev_pos)
                crossings++;
            prev_pos = cur_pos;
        }
        out[t] = bad ? (float)NAN : (float)((double)crossings * inv_pairs);
    }
    return AUDIOK_OK;
}

int audiok_yin_pitch(const float* x, size_t len, const audiok_yin_opts_t* opts,
    float* out_f0, float* out_aper, size_t* out_frames, audiok_stop_fn stop, void* stop_arg)
{
    if (!opts || opts->frame_len < 16u || opts->frame_len > AUDIOK_MAX_FFT || opts->hop == 0u)
        return AUDIOK_ERR_INVAL;
    if (!isfinite(opts->sample_rate) || !(opts->sample_rate > 0.0) || opts->sample_rate > (double)FLT_MAX)
        return AUDIOK_ERR_INVAL;
    if (!isfinite(opts->f_min) || !isfinite(opts->f_max)
        || !(opts->f_min > 0.0) || !(opts->f_max > opts->f_min) || opts->f_max > opts->sample_rate * 0.5)
        return AUDIOK_ERR_INVAL;
    if (!isfinite(opts->threshold) || !(opts->threshold > 0.0) || !(opts->threshold < 1.0))
        return AUDIOK_ERR_INVAL;

    double raw_min = floor(opts->sample_rate / opts->f_max);
    double raw_max = ceil(opts->sample_rate / opts->f_min);
    size_t half = (size_t)(opts->frame_len / 2u);
    size_t tau_min = raw_min < 2.0 ? 2u : (raw_min > (double)half ? half : (size_t)raw_min);
    size_t tau_max = raw_max > (double)half ? half : (raw_max < 2.0 ? 2u : (size_t)raw_max);
    if (tau_min >= tau_max)
        return AUDIOK_ERR_INVAL;

    size_t nf = 0;
    int rc = akd_check_frames(len, opts->frame_len, opts->hop, opts->center, &nf);
    if (rc != AUDIOK_OK)
        return rc;
    if (nf > 0u && ((len > 0u && !x) || !out_f0 || !out_aper))
        return AUDIOK_ERR_INVAL;
    if (out_frames)
        *out_frames = nf;
    if (nf == 0u)
        return AUDIOK_OK;

    size_t fl = (size_t)opts->frame_len;
    size_t win_w = fl - tau_max;
    size_t pad = opts->center ? (fl / 2u) : 0u;
    size_t d_bytes = 0, f_bytes = 0, s_bytes = 0;
    if (DYN_CKD_MUL(&d_bytes, tau_max + 1u, sizeof(double))
        || DYN_CKD_MUL(&f_bytes, fl, sizeof(double))
        || DYN_CKD_ADD(&s_bytes, d_bytes, f_bytes))
        return AUDIOK_ERR_LIMIT;
    double* scratch = (double*)malloc(s_bytes);
    if (!scratch)
        return AUDIOK_ERR_NOMEM;
    double* cmndf = scratch;
    double* frame = scratch + (tau_max + 1u);

    for (size_t t = 0u; t < nf; t++) {
        if (stop && stop(stop_arg)) {
            free(scratch);
            return AUDIOK_ERR_LIMIT;
        }
        size_t start = t * (size_t)opts->hop;
        int bad = 0;
        double energy = 0.0;
        for (size_t j = 0u; j < fl; j++) {
            double v = (double)akd_sample(x, len, start, pad, j);
            if (!isfinite(v)) {
                bad = 1;
                break;
            }
            frame[j] = v;
            energy += v * v;
        }
        if (bad) {
            out_f0[t] = (float)NAN;
            out_aper[t] = (float)NAN;
            continue;
        }
        if (energy == 0.0) {
            out_f0[t] = 0.0f;
            out_aper[t] = 1.0f;
            continue;
        }

        cmndf[0] = 1.0;
        double run_sum = 0.0;
        for (size_t tau = 1u; tau <= tau_max; tau++) {
            if (stop && (tau & 15u) == 0u && stop(stop_arg)) {
                free(scratch);
                return AUDIOK_ERR_LIMIT;
            }
            double diff_sum = 0.0;
            for (size_t j = 0u; j < win_w; j++) {
                double d = frame[j] - frame[j + tau];
                diff_sum += d * d;
            }
            run_sum += diff_sum;
            cmndf[tau] = run_sum > 0.0 ? (diff_sum * (double)tau / run_sum) : 1.0;
        }

        size_t best_tau = 0u;
        double best_val = cmndf[tau_min];
        size_t min_tau = tau_min;
        for (size_t tau = tau_min; tau <= tau_max; tau++) {
            if (cmndf[tau] < best_val) {
                best_val = cmndf[tau];
                min_tau = tau;
            }
            if (cmndf[tau] < opts->threshold) {
                while (tau + 1u <= tau_max && cmndf[tau + 1u] < cmndf[tau])
                    tau++;
                best_tau = tau;
                best_val = cmndf[tau];
                break;
            }
        }
        if (best_tau == 0u) {
            out_f0[t] = 0.0f;
            out_aper[t] = (float)cmndf[min_tau];
            continue;
        }

        double better_tau = (double)best_tau;
        if (best_tau > 1u && best_tau < tau_max) {
            double y0 = cmndf[best_tau - 1u];
            double y1 = cmndf[best_tau];
            double y2 = cmndf[best_tau + 1u];
            double denom = 2.0 * (y0 - 2.0 * y1 + y2);
            if (denom > 0.0) {
                double delta = (y0 - y2) / denom;
                if (fabs(delta) <= 1.0)
                    better_tau += delta;
            }
        }
        if (better_tau < (double)tau_min)
            better_tau = (double)tau_min;
        else if (better_tau > (double)tau_max)
            better_tau = (double)tau_max;
        out_f0[t] = (float)(opts->sample_rate / better_tau);
        out_aper[t] = (float)best_val;
    }

    free(scratch);
    return AUDIOK_OK;
}

int audiok_lpc(const float* x, size_t len, uint32_t order,
    float* out_a, float* out_k, double* out_err, audiok_stop_fn stop, void* stop_arg)
{
    if (!x || !out_a || !out_k || !out_err)
        return AUDIOK_ERR_INVAL;
    if (order == 0u || order > AUDIOK_MAX_LPC_ORDER || len <= (size_t)order)
        return AUDIOK_ERR_INVAL;
    for (size_t i = 0u; i < len; i++) {
        if (stop && (i & 65535u) == 0u && stop(stop_arg))
            return AUDIOK_ERR_LIMIT;
        if (!isfinite((double)x[i]))
            return AUDIOK_ERR_INVAL;
    }

    double r[AUDIOK_MAX_LPC_ORDER + 1u];
    double a[AUDIOK_MAX_LPC_ORDER + 1u];
    double prev[AUDIOK_MAX_LPC_ORDER + 1u];
    memset(r, 0, sizeof(r));
    memset(a, 0, sizeof(a));
    memset(prev, 0, sizeof(prev));

    for (uint32_t lag = 0u; lag <= order; lag++) {
        if (stop && stop(stop_arg))
            return AUDIOK_ERR_LIMIT;
        double s0 = 0.0, s1 = 0.0, s2 = 0.0, s3 = 0.0, sum;
        size_t lim = len - (size_t)lag, n = 0u;
        const float* xlag = x + (size_t)lag;
        for (; n + 4u <= lim; n += 4u) {
            s0 += (double)x[n] * (double)xlag[n];
            s1 += (double)x[n + 1u] * (double)xlag[n + 1u];
            s2 += (double)x[n + 2u] * (double)xlag[n + 2u];
            s3 += (double)x[n + 3u] * (double)xlag[n + 3u];
        }
        sum = (s0 + s1) + (s2 + s3);
        for (; n < lim; n++)
            sum += (double)x[n] * (double)xlag[n];
        r[lag] = sum;
    }

    a[0] = 1.0;
    double err = r[0];
    if (err <= 0.0) {
        out_a[0] = 1.0f;
        for (uint32_t i = 1u; i <= order; i++)
            out_a[i] = 0.0f;
        for (uint32_t i = 0u; i < order; i++)
            out_k[i] = 0.0f;
        *out_err = 0.0;
        return AUDIOK_OK;
    }

    for (uint32_t m = 1u; m <= order; m++) {
        double acc = r[m];
        for (uint32_t j = 1u; j < m; j++)
            acc += a[j] * r[m - j];
        double kappa = -acc / err;
        if (!isfinite(kappa))
            return AUDIOK_ERR_INVAL;
        if (fabs(kappa) >= 1.0 - 1e-12) {
            for (uint32_t i = m - 1u; i < order; i++)
                out_k[i] = 0.0f;
            break;
        }
        out_k[m - 1u] = (float)kappa;
        memcpy(prev, a, (size_t)m * sizeof(double));
        for (uint32_t j = 1u; j < m; j++)
            a[j] = prev[j] + kappa * prev[m - j];
        a[m] = kappa;
        err *= (1.0 - kappa * kappa);
        if (err <= 0.0) {
            for (uint32_t i = m; i < order; i++)
                out_k[i] = 0.0f;
            err = 0.0;
            break;
        }
    }

    for (uint32_t i = 0u; i <= order; i++)
        out_a[i] = (float)a[i];
    *out_err = err;
    return AUDIOK_OK;
}
