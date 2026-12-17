#include "audiok-int.h"

struct audiok_resampler {
    uint32_t in_rate;
    uint32_t out_rate;
    uint32_t channels;
    uint32_t taps;
    uint32_t phases;
    float* table;
    float* hist;
    uint32_t hist_cap;
    uint32_t hist_len;
    double step;
    double pos;
};

static uint32_t round_up_4(uint32_t n)
{
    return (n + 3u) & ~3u;
}

int audiok_resampler_create(uint32_t in_rate, uint32_t out_rate, uint32_t channels,
                            const audiok_resample_opts_t* opts, audiok_resampler_t** out)
{
    if (!out || in_rate < AUDIOK_MIN_RATE || in_rate > AUDIOK_MAX_RATE
        || out_rate < AUDIOK_MIN_RATE || out_rate > AUDIOK_MAX_RATE
        || channels == 0 || channels > AUDIOK_MAX_CHANNELS)
        return AUDIOK_ERR_INVAL;
    *out = NULL;

    uint32_t taps = (opts && opts->taps_per_phase) ? opts->taps_per_phase : 32u;
    uint32_t phases = (opts && opts->num_phases) ? opts->num_phases : 256u;
    double cutoff_scale = (opts && opts->cutoff_scale > 0.0 && opts->cutoff_scale <= 1.0)
        ? opts->cutoff_scale : 0.92;
    double stop_db = (opts && opts->stopband_db >= 40.0 && opts->stopband_db <= 160.0)
        ? opts->stopband_db : 96.0;

    taps = round_up_4(taps);
    if (taps < 8u) taps = 8u;
    if (taps > 128u) taps = 128u;
    if (phases < 16u) phases = 16u;
    if (phases > 1024u) phases = 1024u;

    uint32_t fir_len = taps * phases + 1u;
    double* proto = NULL;
    int rc = ak_alloc(fir_len, sizeof(double), 1, (void**)&proto);
    if (rc != AUDIOK_OK)
        return rc;

    double ratio = (double)out_rate / (double)in_rate;
    double fc = (ratio < 1.0 ? ratio : 1.0) * cutoff_scale / (double)phases;
    if (fc <= 1e-6) fc = 1e-6;
    if (fc >= 0.99) fc = 0.99;
    double beta = dyn_sg_kaiser_beta(stop_db);
    if (dyn_sg_firwin(fir_len, &fc, 1u, 1, 1, DYN_SG_WIN_KAISER, beta, proto) != DYN_SG_OK) {
        free(proto);
        return AUDIOK_ERR_INVAL;
    }

    audiok_resampler_t* rs = (audiok_resampler_t*)calloc(1, sizeof(audiok_resampler_t));
    if (!rs) {
        free(proto);
        return AUDIOK_ERR_NOMEM;
    }
    rs->in_rate = in_rate;
    rs->out_rate = out_rate;
    rs->channels = channels;
    rs->taps = taps;
    rs->phases = phases;
    rs->step = (double)in_rate / (double)out_rate;
    rs->pos = 0.0;

    if (ak_alloc((size_t)(phases + 1u) * taps, sizeof(float), 1, (void**)&rs->table) != AUDIOK_OK) {
        free(proto);
        audiok_resampler_destroy(rs);
        return AUDIOK_ERR_NOMEM;
    }

    for (uint32_t p = 0; p <= phases; p++) {
        float* row = rs->table + (size_t)p * taps;
        double sum = 0.0;
        for (uint32_t t = 0; t < taps; t++) {
            uint32_t idx = t * phases + (phases - p);
            double v = (idx < fir_len) ? proto[idx] : 0.0;
            row[t] = (float)v;
            sum += v;
        }
        if (fabs(sum) > 1e-12) {
            float inv = (float)(1.0 / sum);
            for (uint32_t t = 0; t < taps; t++)
                row[t] *= inv;
        }
    }

    free(proto);

    rs->hist_cap = 4096u + taps * 2u;
    if (ak_alloc((size_t)channels * rs->hist_cap, sizeof(float), 1, (void**)&rs->hist) != AUDIOK_OK) {
        audiok_resampler_destroy(rs);
        return AUDIOK_ERR_NOMEM;
    }
    rs->hist_len = taps / 2u - 1u;
    *out = rs;
    return AUDIOK_OK;
}

void audiok_resampler_destroy(audiok_resampler_t* rs)
{
    if (!rs) return;
    free(rs->table);
    free(rs->hist);
    free(rs);
}

void audiok_resampler_reset(audiok_resampler_t* rs)
{
    if (!rs) return;
    memset(rs->hist, 0, (size_t)rs->channels * rs->hist_cap * sizeof(float));
    rs->hist_len = rs->taps / 2u - 1u;
    rs->pos = 0.0;
}

size_t audiok_resampler_max_out(const audiok_resampler_t* rs, size_t in_frames)
{
    if (!rs) return 0;
    double est = ((double)in_frames + (double)rs->taps) / rs->step + 16.0;
    return (size_t)est;
}

static float simd_dot_interp(const float* h, const float* w0, const float* w1,
                             float frac, uint32_t taps)
{
    float onem = 1.0f - frac;
#if defined(AUDIOK_NEON)
    float32x4_t s0 = vdupq_n_f32(0.0f);
    float32x4_t s1 = vdupq_n_f32(0.0f);
    for (uint32_t t = 0; t + 4u <= taps; t += 4u) {
        float32x4_t hv = vld1q_f32(h + t);
        float32x4_t a0 = vld1q_f32(w0 + t);
        float32x4_t a1 = vld1q_f32(w1 + t);
        s0 = vmlaq_f32(s0, hv, a0);
        s1 = vmlaq_f32(s1, hv, a1);
    }
    float sum0 = vaddvq_f32(s0);
    float sum1 = vaddvq_f32(s1);
    return sum0 * onem + sum1 * frac;
#elif defined(AUDIOK_AVX2)
    __m256 s0 = _mm256_setzero_ps();
    __m256 s1 = _mm256_setzero_ps();
    uint32_t t = 0;
    for (; t + 8u <= taps; t += 8u) {
        __m256 hv = _mm256_loadu_ps(h + t);
        __m256 a0 = _mm256_loadu_ps(w0 + t);
        __m256 a1 = _mm256_loadu_ps(w1 + t);
        s0 = _mm256_add_ps(s0, _mm256_mul_ps(hv, a0));
        s1 = _mm256_add_ps(s1, _mm256_mul_ps(hv, a1));
    }
    float tmp0[8], tmp1[8];
    _mm256_storeu_ps(tmp0, s0);
    _mm256_storeu_ps(tmp1, s1);
    float sum0 = tmp0[0] + tmp0[1] + tmp0[2] + tmp0[3] + tmp0[4] + tmp0[5] + tmp0[6] + tmp0[7];
    float sum1 = tmp1[0] + tmp1[1] + tmp1[2] + tmp1[3] + tmp1[4] + tmp1[5] + tmp1[6] + tmp1[7];
    for (; t < taps; t++) {
        sum0 += h[t] * w0[t];
        sum1 += h[t] * w1[t];
    }
    return sum0 * onem + sum1 * frac;
#else
    float sum0 = 0.0f, sum1 = 0.0f;
    for (uint32_t t = 0; t < taps; t++) {
        sum0 += h[t] * w0[t];
        sum1 += h[t] * w1[t];
    }
    return sum0 * onem + sum1 * frac;
#endif
}

int audiok_resampler_process(audiok_resampler_t* rs, const float* in, size_t in_frames,
                             float* out, size_t out_cap, size_t* out_frames)
{
    if (!rs || (!in && in_frames > 0) || !out || !out_frames)
        return AUDIOK_ERR_INVAL;
    *out_frames = 0;
    if (rs->in_rate == rs->out_rate) {
        size_t cp = (in_frames <= out_cap) ? in_frames : out_cap;
        if (cp > 0 && in)
            memcpy(out, in, cp * rs->channels * sizeof(float));
        *out_frames = cp;
        return AUDIOK_OK;
    }

    uint32_t ch = rs->channels;
    uint32_t taps = rs->taps;
    uint32_t half = taps / 2u;
    size_t consumed = 0;
    size_t written = 0;

    while (consumed < in_frames && written < out_cap) {
        uint32_t space = rs->hist_cap - rs->hist_len;
        size_t chunk = in_frames - consumed;
        if (chunk > space) chunk = space;
        for (uint32_t c = 0; c < ch; c++) {
            float* hc = rs->hist + (size_t)c * rs->hist_cap + rs->hist_len;
            for (size_t i = 0; i < chunk; i++)
                hc[i] = in[(consumed + i) * ch + c];
        }
        rs->hist_len += (uint32_t)chunk;
        consumed += chunk;

        double max_pos = (double)rs->hist_len - (double)taps;
        while (rs->pos <= max_pos && written < out_cap) {
            uint32_t k0 = (uint32_t)floor(rs->pos);
            double alpha = rs->pos - (double)k0;
            double fp = alpha * (double)rs->phases;
            uint32_t p0 = (uint32_t)floor(fp);
            if (p0 >= rs->phases) p0 = rs->phases - 1u;
            float frac = (float)(fp - (double)p0);
            const float* w0 = rs->table + (size_t)p0 * taps;
            const float* w1 = rs->table + (size_t)(p0 + 1u) * taps;
            uint32_t base = k0;
            if (base + taps > rs->hist_len) break;
            for (uint32_t c = 0; c < ch; c++) {
                const float* hc = rs->hist + (size_t)c * rs->hist_cap + base;
                out[written * ch + c] = simd_dot_interp(hc, w0, w1, frac, taps);
            }
            written++;
            rs->pos += rs->step;
        }
        uint32_t drop = (rs->pos > (double)half) ? (uint32_t)floor(rs->pos) : 0u;
        if (drop > rs->hist_len - taps) {
            drop = (rs->hist_len > taps) ? (rs->hist_len - taps) : 0u;
        }
        if (drop > 0) {
            uint32_t rem = rs->hist_len - drop;
            for (uint32_t c = 0; c < ch; c++) {
                float* hc = rs->hist + (size_t)c * rs->hist_cap;
                memmove(hc, hc + drop, rem * sizeof(float));
            }
            rs->hist_len = rem;
            rs->pos -= (double)drop;
        }
    }
    *out_frames = written;
    return AUDIOK_OK;
}

int audiok_resample_oneshot(const audiok_pcm_t* src, uint32_t out_rate,
                            const audiok_resample_opts_t* opts, audiok_pcm_t* dst)
{
    if (!src || !src->samples || !dst) return AUDIOK_ERR_INVAL;
    int rc = ak_check_pcm_params(src->sample_rate, src->channels, src->frames);
    if (rc != AUDIOK_OK) return rc;
    if (out_rate < AUDIOK_MIN_RATE || out_rate > AUDIOK_MAX_RATE)
        return AUDIOK_ERR_INVAL;
    memset(dst, 0, sizeof(*dst));

    if (src->sample_rate == out_rate) {
        size_t n = src->frames * src->channels;
        if (ak_alloc(n > 0 ? n : 1u, sizeof(float), 0, (void**)&dst->samples) != AUDIOK_OK)
            return AUDIOK_ERR_NOMEM;
        if (n > 0) memcpy(dst->samples, src->samples, n * sizeof(float));
        dst->sample_rate = out_rate;
        dst->channels = src->channels;
        dst->frames = src->frames;
        return AUDIOK_OK;
    }

    audiok_resampler_t* rs = NULL;
    rc = audiok_resampler_create(src->sample_rate, out_rate, src->channels, opts, &rs);
    if (rc != AUDIOK_OK) return rc;

    size_t pad = rs->taps / 2u;
    size_t expected = (size_t)llround((double)src->frames * (double)out_rate / (double)src->sample_rate);
    size_t out_cap = expected + pad * 2u + 32u;
    float* out_buf = NULL;
    float* tail = NULL;
    if (ak_alloc(out_cap * src->channels, sizeof(float), 0, (void**)&out_buf) != AUDIOK_OK
        || ak_alloc(pad * src->channels, sizeof(float), 1, (void**)&tail) != AUDIOK_OK) {
        free(out_buf);
        free(tail);
        audiok_resampler_destroy(rs);
        return AUDIOK_ERR_NOMEM;
    }

    size_t n1 = 0, n2 = 0;
    rc = audiok_resampler_process(rs, src->samples, src->frames, out_buf, out_cap, &n1);
    if (rc == AUDIOK_OK)
        rc = audiok_resampler_process(rs, tail, pad, out_buf + n1 * src->channels, out_cap - n1, &n2);
    free(tail);
    audiok_resampler_destroy(rs);
    if (rc != AUDIOK_OK) {
        free(out_buf);
        return rc;
    }
    size_t total = n1 + n2;
    size_t keep = (expected > 0 && total > expected) ? expected : total;
    dst->samples = out_buf;
    dst->sample_rate = out_rate;
    dst->channels = src->channels;
    dst->frames = keep;
    return AUDIOK_OK;
}
