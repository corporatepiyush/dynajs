#include "../dyn-tsk.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#if defined(__aarch64__) || defined(_M_ARM64)
#include <arm_neon.h>
#define TSK_NEON 1
#elif defined(__AVX2__)
#include <immintrin.h>
#define TSK_AVX2 1
#endif

static int tsk_alloc_f64(size_t r, size_t c, int zero, double** out)
{
    size_t n;
    *out = NULL;
    if (r == 0 || c == 0) return 0;
    if (r > SIZE_MAX / c || r * c > SIZE_MAX / sizeof(double)) return -1;
    n = r * c;
    *out = zero ? (double*)calloc(n, sizeof(double)) : (double*)malloc(n * sizeof(double));
    return *out ? 0 : -1;
}

static void tsk_rolling_single(size_t n, size_t stride, const double* x, size_t window, size_t min_periods,
    int ddof, double* mean_out, double* var_out, double* std_out)
{
    size_t i, count = 0;
    double sum = 0.0, comp = 0.0, mean = 0.0, m2 = 0.0;
    (void)ddof;
    (void)stride;

    for (i = 0; i < n; i++) {
        double v_in = x[i * stride];
        if (!isnan(v_in)) {
            double t = sum + v_in;
            if (fabs(sum) >= fabs(v_in)) comp += (sum - t) + v_in;
            else comp += (v_in - t) + sum;
            sum = t;
            count++;
            double old_m = mean;
            mean = (sum + comp) / (double)count;
            m2 += (v_in - old_m) * (v_in - mean);
        }
        if (i >= window) {
            double v_out = x[(i - window) * stride];
            if (!isnan(v_out)) {
                double neg = -v_out;
                double t = sum + neg;
                if (fabs(sum) >= fabs(neg)) comp += (sum - t) + neg;
                else comp += (neg - t) + sum;
                sum = t;
                count--;
                if (count > 0) {
                    double old_m = mean;
                    mean = (sum + comp) / (double)count;
                    m2 -= (v_out - old_m) * (v_out - mean);
                } else {
                    sum = 0.0; comp = 0.0; mean = 0.0; m2 = 0.0;
                }
            }
        }
        if (count < min_periods || count == 0) {
            if (mean_out) mean_out[i * stride] = (double)NAN;
            if (var_out) var_out[i * stride] = (double)NAN;
            if (std_out) std_out[i * stride] = (double)NAN;
        } else {
            double mu = (sum + comp) / (double)count;
            if (mean_out) mean_out[i * stride] = mu;
            if (var_out || std_out) {
                if (count <= (size_t)ddof) {
                    if (var_out) var_out[i * stride] = (double)NAN;
                    if (std_out) std_out[i * stride] = (double)NAN;
                } else {
                    double v = m2 / (double)(count - (size_t)ddof);
                    if (v < 0.0) v = 0.0;
                    if (var_out) var_out[i * stride] = v;
                    if (std_out) std_out[i * stride] = sqrt(v);
                }
            }
        }
    }
}

int tsk_rolling_stats(size_t n_rows, size_t n_cols, const double* x_rm, size_t window, size_t min_periods,
    int ddof, double* mean_out, double* var_out, double* std_out)
{
    size_t c, r;
    if (n_rows == 0 || n_cols == 0 || !x_rm || window == 0) return -1;
    if (ddof < 0) return -1;
    if (min_periods == 0) min_periods = window;

    if (n_cols == 1) {
        tsk_rolling_single(n_rows, 1, x_rm, window, min_periods, ddof, mean_out, var_out, std_out);
        return 0;
    }

    // Check for NaN presence first; if dense finite matrix, vectorize across contiguous columns with SIMD.
    int has_nan = 0;
    size_t total = n_rows * n_cols;
    for (r = 0; r < total; r++) {
        if (isnan(x_rm[r])) { has_nan = 1; break; }
    }
    if (has_nan || ddof > 1) {
        for (c = 0; c < n_cols; c++) {
            tsk_rolling_single(n_rows, n_cols, x_rm + c, window, min_periods, ddof,
                mean_out ? mean_out + c : NULL,
                var_out ? var_out + c : NULL,
                std_out ? std_out + c : NULL);
        }
        return 0;
    }

    double *sum = NULL, *comp = NULL, *mean = NULL, *m2 = NULL;
    if (tsk_alloc_f64(n_cols, 1, 1, &sum) < 0 || tsk_alloc_f64(n_cols, 1, 1, &comp) < 0
        || tsk_alloc_f64(n_cols, 1, 1, &mean) < 0 || tsk_alloc_f64(n_cols, 1, 1, &m2) < 0) {
        free(sum); free(comp); free(mean); free(m2);
        return -1;
    }

    for (r = 0; r < n_rows; r++) {
        const double* row_in = x_rm + r * n_cols;
        const double* row_out = (r >= window) ? (x_rm + (r - window) * n_cols) : NULL;
        size_t cnt = (r < window) ? (r + 1u) : window;
        double inv_c = 1.0 / (double)cnt;
        double* mo = mean_out ? (mean_out + r * n_cols) : NULL;
        double* vo = var_out ? (var_out + r * n_cols) : NULL;
        double* so = std_out ? (std_out + r * n_cols) : NULL;

        c = 0;
#ifdef TSK_NEON
        if (!row_out) {
            float64x2_t vinv = vdupq_n_f64(inv_c);
            for (; c + 2 <= n_cols; c += 2) {
                float64x2_t vx = vld1q_f64(row_in + c);
                float64x2_t vs = vld1q_f64(sum + c);
                float64x2_t vm = vld1q_f64(mean + c);
                float64x2_t vm2 = vld1q_f64(m2 + c);
                vs = vaddq_f64(vs, vx);
                float64x2_t nmu = vmulq_f64(vs, vinv);
                float64x2_t d1 = vsubq_f64(vx, vm);
                float64x2_t d2 = vsubq_f64(vx, nmu);
                vm2 = vfmaq_f64(vm2, d1, d2);
                vst1q_f64(sum + c, vs);
                vst1q_f64(mean + c, nmu);
                vst1q_f64(m2 + c, vm2);
            }
        } else {
            float64x2_t vinv = vdupq_n_f64(inv_c);
            for (; c + 2 <= n_cols; c += 2) {
                float64x2_t vin = vld1q_f64(row_in + c);
                float64x2_t vout = vld1q_f64(row_out + c);
                float64x2_t vs = vld1q_f64(sum + c);
                float64x2_t vm = vld1q_f64(mean + c);
                float64x2_t vm2 = vld1q_f64(m2 + c);
                vs = vaddq_f64(vs, vsubq_f64(vin, vout));
                float64x2_t nmu = vmulq_f64(vs, vinv);
                float64x2_t dsum = vaddq_f64(vin, vout);
                float64x2_t ddiff = vsubq_f64(vin, vout);
                float64x2_t mid = vsubq_f64(dsum, vaddq_f64(vm, nmu));
                vm2 = vfmaq_f64(vm2, ddiff, mid);
                vst1q_f64(sum + c, vs);
                vst1q_f64(mean + c, nmu);
                vst1q_f64(m2 + c, vm2);
            }
        }
#elif defined(TSK_AVX2)
        if (!row_out) {
            __m256d vinv = _mm256_set1_pd(inv_c);
            for (; c + 4 <= n_cols; c += 4) {
                __m256d vx = _mm256_loadu_pd(row_in + c);
                __m256d vs = _mm256_loadu_pd(sum + c);
                __m256d vm = _mm256_loadu_pd(mean + c);
                __m256d vm2 = _mm256_loadu_pd(m2 + c);
                vs = _mm256_add_pd(vs, vx);
                __m256d nmu = _mm256_mul_pd(vs, vinv);
                __m256d d1 = _mm256_sub_pd(vx, vm);
                __m256d d2 = _mm256_sub_pd(vx, nmu);
                vm2 = _mm256_add_pd(vm2, _mm256_mul_pd(d1, d2));
                _mm256_storeu_pd(sum + c, vs);
                _mm256_storeu_pd(mean + c, nmu);
                _mm256_storeu_pd(m2 + c, vm2);
            }
        }
#endif
        for (; c < n_cols; c++) {
            double vin = row_in[c];
            if (!row_out) {
                double t = sum[c] + vin;
                if (fabs(sum[c]) >= fabs(vin)) comp[c] += (sum[c] - t) + vin;
                else comp[c] += (vin - t) + sum[c];
                sum[c] = t;
                double om = mean[c];
                mean[c] = (sum[c] + comp[c]) * inv_c;
                m2[c] += (vin - om) * (vin - mean[c]);
            } else {
                double vout = row_out[c];
                double delta = vin - vout;
                double t = sum[c] + delta;
                if (fabs(sum[c]) >= fabs(delta)) comp[c] += (sum[c] - t) + delta;
                else comp[c] += (delta - t) + sum[c];
                sum[c] = t;
                double om = mean[c];
                mean[c] = (sum[c] + comp[c]) * inv_c;
                m2[c] += delta * ((vin - om) + (vout - mean[c]));
            }
        }

        if (cnt < min_periods) {
            if (mo) for (c = 0; c < n_cols; c++) mo[c] = (double)NAN;
            if (vo) for (c = 0; c < n_cols; c++) vo[c] = (double)NAN;
            if (so) for (c = 0; c < n_cols; c++) so[c] = (double)NAN;
        } else {
            if (mo) memcpy(mo, mean, n_cols * sizeof(double));
            if (vo || so) {
                if (cnt <= (size_t)ddof) {
                    if (vo) for (c = 0; c < n_cols; c++) vo[c] = (double)NAN;
                    if (so) for (c = 0; c < n_cols; c++) so[c] = (double)NAN;
                } else {
                    double inv_df = 1.0 / (double)(cnt - (size_t)ddof);
                    for (c = 0; c < n_cols; c++) {
                        double v = m2[c] * inv_df;
                        if (v < 0.0) v = 0.0;
                        if (vo) vo[c] = v;
                        if (so) so[c] = sqrt(v);
                    }
                }
            }
        }
    }

    free(sum); free(comp); free(mean); free(m2);
    return 0;
}

typedef struct {
    double val;
    size_t idx;
} tsk_qsort_pair_t;

static int cmp_qpair(const void* a, const void* b)
{
    double va = ((const tsk_qsort_pair_t*)a)->val;
    double vb = ((const tsk_qsort_pair_t*)b)->val;
    return (va > vb) - (va < vb);
}

static size_t bit_kth(const int32_t* bit, size_t n_u, size_t max_pow2, size_t k_1based)
{
    size_t idx = 0, step;
    for (step = max_pow2; step > 0; step >>= 1u) {
        size_t nxt = idx + step;
        if (nxt <= n_u && (size_t)bit[nxt] < k_1based) {
            k_1based -= (size_t)bit[nxt];
            idx = nxt;
        }
    }
    return idx;
}

static void bit_add(int32_t* bit, size_t n_u, size_t pos_1based, int32_t delta)
{
    for (; pos_1based <= n_u; pos_1based += pos_1based & (~pos_1based + 1u))
        bit[pos_1based] += delta;
}

int tsk_rolling_quantile(size_t n, const double* x, size_t window, size_t min_periods, double q, double* out)
{
    size_t i, valid_total = 0;
    if (n == 0 || !x || !out || window == 0 || isnan(q) || q < 0.0 || q > 1.0) return -1;
    if (min_periods == 0) min_periods = window;

    tsk_qsort_pair_t* pairs = (tsk_qsort_pair_t*)malloc(n * sizeof *pairs);
    size_t* ranks = (size_t*)malloc(n * sizeof(size_t));
    double* uniq = (double*)malloc(n * sizeof(double));
    if (!pairs || !ranks || !uniq) {
        free(pairs); free(ranks); free(uniq);
        return -1;
    }

    memset(ranks, 0xFF, n * sizeof(size_t));
    for (i = 0; i < n; i++) {
        if (!isnan(x[i])) {
            pairs[valid_total].val = x[i];
            pairs[valid_total].idx = i;
            valid_total++;
        }
    }

    if (valid_total == 0) {
        for (i = 0; i < n; i++) out[i] = (double)NAN;
        free(pairs); free(ranks); free(uniq);
        return 0;
    }

    qsort(pairs, valid_total, sizeof *pairs, cmp_qpair);
    size_t n_u = 0;
    for (i = 0; i < valid_total; i++) {
        if (i == 0 || pairs[i].val != uniq[n_u - 1u])
            uniq[n_u++] = pairs[i].val;
        ranks[pairs[i].idx] = n_u - 1u;
    }
    free(pairs);

    int32_t* bit = (int32_t*)calloc(n_u + 1u, sizeof(int32_t));
    if (!bit) {
        free(ranks); free(uniq);
        return -1;
    }
    size_t max_pow2 = 1;
    while ((max_pow2 << 1u) <= n_u) max_pow2 <<= 1u;

    size_t cnt = 0;
    for (i = 0; i < n; i++) {
        if (ranks[i] != SIZE_MAX) {
            bit_add(bit, n_u, ranks[i] + 1u, 1);
            cnt++;
        }
        if (i >= window && ranks[i - window] != SIZE_MAX) {
            bit_add(bit, n_u, ranks[i - window] + 1u, -1);
            cnt--;
        }
        if (cnt < min_periods || cnt == 0) {
            out[i] = (double)NAN;
        } else {
            double pos = q * (double)(cnt - 1u);
            size_t lo = (size_t)floor(pos);
            size_t hi = (size_t)ceil(pos);
            double frac = pos - (double)lo;
            size_t r_lo = bit_kth(bit, n_u, max_pow2, lo + 1u);
            double v_lo = uniq[r_lo];
            if (lo == hi) {
                out[i] = v_lo;
            } else {
                size_t r_hi = bit_kth(bit, n_u, max_pow2, hi + 1u);
                out[i] = v_lo + frac * (uniq[r_hi] - v_lo);
            }
        }
    }

    free(bit);
    free(ranks);
    free(uniq);
    return 0;
}

int tsk_ewm(size_t n, const double* x, double alpha, int adjust, int ignore_na,
    size_t min_periods, int ddof, int want_mean, int want_var, int want_std,
    double* mean_out, double* var_out, double* std_out)
{
    size_t i, nobs = 0;
    double mean_val = 0.0, s_var = 0.0;
    double sum_wt = 0.0, sum_wt2 = 0.0;
    int has_val = 0;

    if (n == 0 || !x || !(alpha > 0.0 && alpha <= 1.0)) return -1;
    if (min_periods == 0) min_periods = 1;
    double w_decay = 1.0 - alpha;
    double w_new = adjust ? 1.0 : alpha;
    double w_decay2 = w_decay * w_decay;
    double w_new2 = w_new * w_new;

    for (i = 0; i < n; i++) {
        double v = x[i];
        int is_na = isnan(v);
        if (!is_na) {
            nobs++;
            if (!has_val) {
                mean_val = v;
                s_var = 0.0;
                sum_wt = 1.0;
                sum_wt2 = 1.0;
                has_val = 1;
            } else {
                double old_w_dec = w_decay * sum_wt;
                sum_wt = old_w_dec + w_new;
                sum_wt2 = w_decay2 * sum_wt2 + w_new2;
                double delta = v - mean_val;
                double gain = w_new / sum_wt;
                mean_val += gain * delta;
                s_var = w_decay * s_var + old_w_dec * gain * delta * delta;
            }
        } else if (!ignore_na && has_val) {
            sum_wt *= w_decay;
            sum_wt2 *= (w_decay * w_decay);
            s_var *= w_decay;
        }

        if (!has_val || nobs < min_periods) {
            if (want_mean && mean_out) mean_out[i] = (double)NAN;
            if (want_var && var_out) var_out[i] = (double)NAN;
            if (want_std && std_out) std_out[i] = (double)NAN;
        } else {
            if (want_mean && mean_out) mean_out[i] = mean_val;
            if ((want_var && var_out) || (want_std && std_out)) {
                double res_v = (double)NAN;
                if (ddof == 0) {
                    res_v = (sum_wt > 0.0) ? (s_var / sum_wt) : (double)NAN;
                } else {
                    double den = sum_wt * sum_wt - sum_wt2;
                    if (nobs >= 2 && den > 1e-15)
                        res_v = s_var * sum_wt / den;
                }
                if (res_v < 0.0) res_v = 0.0;
                if (want_var && var_out) var_out[i] = res_v;
                if (want_std && std_out) std_out[i] = isnan(res_v) ? (double)NAN : sqrt(res_v);
            }
        }
    }
    return 0;
}

int tsk_dtw(size_t na, size_t nb, size_t dim, const double* a, const double* b,
    int metric, size_t band, int want_path,
    double* dist_out, size_t* path_len_out, uint32_t** path_ia_out, uint32_t** path_ib_out)
{
    size_t i, j, k;
    if (na == 0 || nb == 0 || dim == 0 || !a || !b || !dist_out) return -1;
    if (band == 0) band = (na > nb ? na : nb);
    size_t min_band = (na > nb) ? (na - nb) : (nb - na);
    if (band < min_band) band = min_band;

    size_t bw = 2u * band + 1u;
    if (nb + 1u > SIZE_MAX / 2u) return -1;
    double* row_prev = (double*)malloc((nb + 1u) * sizeof(double));
    double* row_cur = (double*)malloc((nb + 1u) * sizeof(double));
    uint8_t* bt = NULL;
    if (!row_prev || !row_cur) { free(row_prev); free(row_cur); return -1; }

    if (want_path) {
        size_t bt_sz;
        if (na > SIZE_MAX / bw) { free(row_prev); free(row_cur); return -1; }
        bt_sz = na * bw;
        bt = (uint8_t*)malloc(bt_sz);
        if (!bt) { free(row_prev); free(row_cur); return -1; }
    }

    for (j = 0; j <= nb; j++) row_prev[j] = HUGE_VAL;
    row_prev[0] = 0.0;

    for (i = 0; i < na; i++) {
        size_t j_lo = (i >= band) ? (i - band) : 0u;
        size_t j_hi = (i + band < nb - 1u) ? (i + band) : (nb - 1u);
        for (j = 0; j <= nb; j++) row_cur[j] = HUGE_VAL;
        const double* ai = a + i * dim;

        if (dim == 1) {
            double a0 = ai[0];
            if (metric == TSK_DTW_SQEUCLIDEAN) {
                for (j = j_lo; j <= j_hi; j++) {
                    double diff = a0 - b[j];
                    double d = diff * diff;
                    double best = row_prev[j];
                    uint8_t dir_c = 0;
                    if (row_prev[j + 1u] < best) { best = row_prev[j + 1u]; dir_c = 1; }
                    if (row_cur[j] < best) { best = row_cur[j]; dir_c = 2; }
                    row_cur[j + 1u] = d + best;
                    if (bt) bt[i * bw + (j + band - i)] = dir_c;
                }
            } else if (metric == TSK_DTW_ABS || metric == TSK_DTW_EUCLIDEAN) {
                for (j = j_lo; j <= j_hi; j++) {
                    double d = fabs(a0 - b[j]);
                    double best = row_prev[j];
                    uint8_t dir_c = 0;
                    if (row_prev[j + 1u] < best) { best = row_prev[j + 1u]; dir_c = 1; }
                    if (row_cur[j] < best) { best = row_cur[j]; dir_c = 2; }
                    row_cur[j + 1u] = d + best;
                    if (bt) bt[i * bw + (j + band - i)] = dir_c;
                }
            } else {
                double abs_a0 = fabs(a0);
                for (j = j_lo; j <= j_hi; j++) {
                    double b0 = b[j];
                    double nrm = abs_a0 * fabs(b0);
                    double d = (nrm > 0.0) ? (1.0 - (a0 * b0) / nrm) : 0.0;
                    double best = row_prev[j];
                    uint8_t dir_c = 0;
                    if (row_prev[j + 1u] < best) { best = row_prev[j + 1u]; dir_c = 1; }
                    if (row_cur[j] < best) { best = row_cur[j]; dir_c = 2; }
                    row_cur[j + 1u] = d + best;
                    if (bt) bt[i * bw + (j + band - i)] = dir_c;
                }
            }
        } else if (metric == TSK_DTW_ABS) {
            for (j = j_lo; j <= j_hi; j++) {
                const double* bj = b + j * dim;
                double d = 0.0;
                for (k = 0; k < dim; k++) d += fabs(ai[k] - bj[k]);
                double best = row_prev[j];
                uint8_t dir_c = 0;
                if (row_prev[j + 1u] < best) { best = row_prev[j + 1u]; dir_c = 1; }
                if (row_cur[j] < best) { best = row_cur[j]; dir_c = 2; }
                row_cur[j + 1u] = d + best;
                if (bt) bt[i * bw + (j + band - i)] = dir_c;
            }
        } else if (metric == TSK_DTW_SQEUCLIDEAN) {
            for (j = j_lo; j <= j_hi; j++) {
                const double* bj = b + j * dim;
                double d = 0.0;
                for (k = 0; k < dim; k++) { double diff = ai[k] - bj[k]; d += diff * diff; }
                double best = row_prev[j];
                uint8_t dir_c = 0;
                if (row_prev[j + 1u] < best) { best = row_prev[j + 1u]; dir_c = 1; }
                if (row_cur[j] < best) { best = row_cur[j]; dir_c = 2; }
                row_cur[j + 1u] = d + best;
                if (bt) bt[i * bw + (j + band - i)] = dir_c;
            }
        } else if (metric == TSK_DTW_EUCLIDEAN) {
            for (j = j_lo; j <= j_hi; j++) {
                const double* bj = b + j * dim;
                double d = 0.0;
                for (k = 0; k < dim; k++) { double diff = ai[k] - bj[k]; d += diff * diff; }
                d = sqrt(d);
                double best = row_prev[j];
                uint8_t dir_c = 0;
                if (row_prev[j + 1u] < best) { best = row_prev[j + 1u]; dir_c = 1; }
                if (row_cur[j] < best) { best = row_cur[j]; dir_c = 2; }
                row_cur[j + 1u] = d + best;
                if (bt) bt[i * bw + (j + band - i)] = dir_c;
            }
        } else {
            for (j = j_lo; j <= j_hi; j++) {
                const double* bj = b + j * dim;
                double dot = 0.0, na2 = 0.0, nb2 = 0.0;
                for (k = 0; k < dim; k++) { dot += ai[k] * bj[k]; na2 += ai[k] * ai[k]; nb2 += bj[k] * bj[k]; }
                double den = sqrt(na2 * nb2);
                double d = (den > 0.0) ? (1.0 - dot / den) : 0.0;
                if (d < 0.0) d = 0.0;
                double best = row_prev[j];
                uint8_t dir_c = 0;
                if (row_prev[j + 1u] < best) { best = row_prev[j + 1u]; dir_c = 1; }
                if (row_cur[j] < best) { best = row_cur[j]; dir_c = 2; }
                row_cur[j + 1u] = d + best;
                if (bt) bt[i * bw + (j + band - i)] = dir_c;
            }
        }
        double* tmp = row_prev; row_prev = row_cur; row_cur = tmp;
    }

    *dist_out = row_prev[nb];
    free(row_prev);
    free(row_cur);

    if (want_path && bt) {
        size_t max_len = na + nb;
        uint32_t* tmp_a = (uint32_t*)malloc(max_len * sizeof(uint32_t));
        uint32_t* tmp_b = (uint32_t*)malloc(max_len * sizeof(uint32_t));
        if (!tmp_a || !tmp_b) { free(tmp_a); free(tmp_b); free(bt); return -1; }
        size_t plen = 0;
        size_t ci = na - 1u, cj = nb - 1u;
        for (;;) {
            tmp_a[plen] = (uint32_t)ci;
            tmp_b[plen] = (uint32_t)cj;
            plen++;
            if (ci == 0 && cj == 0) break;
            uint8_t dir_c = bt[ci * bw + (cj + band - ci)];
            if (dir_c == 0) { if (ci > 0) ci--; if (cj > 0) cj--; }
            else if (dir_c == 1) { if (ci > 0) ci--; else if (cj > 0) cj--; }
            else { if (cj > 0) cj--; else if (ci > 0) ci--; }
        }
        uint32_t* oa = (uint32_t*)malloc(plen * sizeof(uint32_t));
        uint32_t* ob = (uint32_t*)malloc(plen * sizeof(uint32_t));
        if (!oa || !ob) { free(oa); free(ob); free(tmp_a); free(tmp_b); free(bt); return -1; }
        for (i = 0; i < plen; i++) {
            oa[i] = tmp_a[plen - 1u - i];
            ob[i] = tmp_b[plen - 1u - i];
        }
        free(tmp_a); free(tmp_b); free(bt);
        *path_len_out = plen;
        *path_ia_out = oa;
        *path_ib_out = ob;
    }
    return 0;
}
