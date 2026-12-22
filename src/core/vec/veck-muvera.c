#include "veck-muvera.h"
#include "../tensork/tensork.h"
#include "../dyn-harden.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static uint64_t mv_splitmix(uint64_t* state)
{
    uint64_t z = (*state += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

static double mv_u01(uint64_t* state)
{
    return (double)(mv_splitmix(state) >> 11) * (1.0 / 9007199254740992.0);
}

static unsigned mv_popcnt(uint32_t x)
{
#if defined(__GNUC__) || defined(__clang__)
    return (unsigned)__builtin_popcount(x);
#else
    unsigned c = 0u;
    while (x) {
        x &= (x - 1u);
        c++;
    }
    return c;
#endif
}

size_t dyn_vec_muvera_out_dim(const dyn_muvera_opts_t* opts)
{
    if (!opts)
        return 0u;
    if (opts->dim == 0u || opts->dim > DYN_MUVERA_MAX_DIM)
        return 0u;
    if (opts->reps == 0u || opts->reps > DYN_MUVERA_MAX_REPS)
        return 0u;
    if (opts->k_sim > DYN_MUVERA_MAX_KSIM)
        return 0u;
    if (opts->proj_dim > opts->dim)
        return 0u;
    size_t eff_proj = opts->proj_dim == 0u ? opts->dim : (size_t)opts->proj_dim;
    size_t n_buckets = (size_t)1u << opts->k_sim;
    size_t out_dim = 0;
    if (DYN_CKD_MUL(&out_dim, (size_t)opts->reps, n_buckets)
        || DYN_CKD_MUL(&out_dim, out_dim, eff_proj)
        || out_dim > DYN_MUVERA_MAX_DIM)
        return 0u;
    return out_dim;
}

int dyn_vec_muvera_encode(const float* vecs, size_t n_vecs, const dyn_muvera_opts_t* opts,
    float* out, dyn_vec_stop_fn stop, void* stop_arg)
{
    size_t out_dim = dyn_vec_muvera_out_dim(opts);
    if (out_dim == 0u || !out)
        return DYN_VEC_EARG;
    if (n_vecs == 0u) {
        memset(out, 0, out_dim * sizeof(float));
        return DYN_VEC_OK;
    }
    if (!vecs)
        return DYN_VEC_EARG;

    size_t dim = opts->dim;
    size_t total_in = 0;
    if (DYN_CKD_MUL(&total_in, n_vecs, dim))
        return DYN_VEC_ERANGE;
    for (size_t i = 0; i < total_in; i++) {
        if ((i & 65535u) == 0u && stop && stop(stop_arg))
            return DYN_VEC_EINTR;
        if (!isfinite((double)vecs[i]))
            return DYN_VEC_ERANGE;
    }

    const tk_kern_t* kern = tk_kern_best();
    if (!kern || !kern->dot_f32)
        return DYN_VEC_EARG;

    uint32_t reps = opts->reps;
    uint32_t k_sim = opts->k_sim;
    size_t n_buckets = (size_t)1u << k_sim;
    int use_cs = opts->proj_dim != 0u && opts->proj_dim < dim;
    size_t eff_proj = use_cs ? (size_t)opts->proj_dim : dim;
    size_t rep_dim = n_buckets * eff_proj;
    double rep_scale = 1.0 / sqrt((double)reps);
    size_t vec_poll_mask = ((size_t)k_sim * dim >= 4096u) ? 0u : 63u;

    size_t g_bytes = 0, acc_bytes = 0, cnt_bytes = 0, idx_bytes = 0, sgn_bytes = 0;
    if (DYN_CKD_MUL(&g_bytes, (size_t)k_sim, dim) || DYN_CKD_MUL(&g_bytes, g_bytes, sizeof(float))
        || DYN_CKD_MUL(&acc_bytes, rep_dim, sizeof(double))
        || DYN_CKD_MUL(&cnt_bytes, n_buckets, sizeof(size_t))
        || (use_cs && (DYN_CKD_MUL(&idx_bytes, dim, sizeof(uint32_t))
            || DYN_CKD_MUL(&sgn_bytes, dim, sizeof(int8_t)))))
        return DYN_VEC_ERANGE;

    float* hyper = g_bytes > 0u ? (float*)malloc(g_bytes) : NULL;
    double* acc = (double*)malloc(acc_bytes);
    size_t* counts = (size_t*)malloc(cnt_bytes);
    uint32_t* cs_idx = use_cs ? (uint32_t*)calloc(dim, sizeof(uint32_t)) : NULL;
    int8_t* cs_sgn = use_cs ? (int8_t*)calloc(dim, sizeof(int8_t)) : NULL;
    if ((g_bytes > 0u && !hyper) || !acc || !counts || (use_cs && (!cs_idx || !cs_sgn))) {
        free(hyper);
        free(acc);
        free(counts);
        free(cs_idx);
        free(cs_sgn);
        return DYN_VEC_ENOMEM;
    }

    int rc = DYN_VEC_OK;
    for (uint32_t r = 0u; r < reps; r++) {
        if (stop && stop(stop_arg)) {
            rc = DYN_VEC_EINTR;
            break;
        }
        uint64_t rng = opts->seed ^ ((uint64_t)(r + 1u) * 0xd1b54a32d192ed03ULL);
        (void)mv_splitmix(&rng);

        /* Deterministic Box-Muller SimHash hyperplanes for this repetition. */
        if (hyper && k_sim > 0u) {
            size_t hn = (size_t)k_sim * dim;
            for (size_t i = 0u; i < hn; i += 2u) {
                if ((i & 4094u) == 0u && stop && stop(stop_arg)) {
                    rc = DYN_VEC_EINTR;
                    goto done;
                }
                double u1 = mv_u01(&rng);
                double u2 = mv_u01(&rng);
                if (u1 < 1e-12)
                    u1 = 1e-12;
                double mag = sqrt(-2.0 * log(u1));
                double ang = 2.0 * M_PI * u2;
                hyper[i] = (float)(mag * cos(ang));
                if (i + 1u < hn)
                    hyper[i + 1u] = (float)(mag * sin(ang));
            }
        }

        if (use_cs) {
            uint64_t crng = opts->seed ^ ((uint64_t)(r + 1u) * 0x94d049bb133111ebULL);
            for (size_t j = 0u; j < dim; j++) {
                if ((j & 4095u) == 0u && stop && stop(stop_arg)) {
                    rc = DYN_VEC_EINTR;
                    goto done;
                }
                uint64_t h = mv_splitmix(&crng);
                cs_idx[j] = (uint32_t)(h % eff_proj);
                cs_sgn[j] = (h & (1ULL << 32)) ? (int8_t)1 : (int8_t)-1;
            }
        }

        memset(acc, 0, acc_bytes);
        memset(counts, 0, cnt_bytes);

        for (size_t v = 0u; v < n_vecs; v++) {
            if ((v & vec_poll_mask) == 0u && stop && stop(stop_arg)) {
                rc = DYN_VEC_EINTR;
                goto done;
            }
            const float* xv = vecs + v * dim;
            uint32_t bucket = 0u;
            if (hyper && k_sim > 0u) {
                for (uint32_t k = 0u; k < k_sim; k++) {
                    const float* hk = hyper + (size_t)k * dim;
                    double dd = (double)kern->dot_f32(xv, hk, dim);
                    if (!isfinite(dd) || dd == 0.0) {
                        double d0 = 0.0, d1 = 0.0, d2 = 0.0, d3 = 0.0;
                        size_t j = 0u;
                        for (; j + 4u <= dim; j += 4u) {
                            d0 += (double)xv[j] * (double)hk[j];
                            d1 += (double)xv[j + 1u] * (double)hk[j + 1u];
                            d2 += (double)xv[j + 2u] * (double)hk[j + 2u];
                            d3 += (double)xv[j + 3u] * (double)hk[j + 3u];
                        }
                        dd = (d0 + d1) + (d2 + d3);
                        for (; j < dim; j++)
                            dd += (double)xv[j] * (double)hk[j];
                    }
                    if (dd >= 0.0)
                        bucket |= (1u << k);
                }
            }
            counts[bucket]++;
            double* dst = acc + (size_t)bucket * eff_proj;
            if (!use_cs || !cs_idx || !cs_sgn) {
                for (size_t j = 0u; j < dim; j++)
                    dst[j] += (double)xv[j];
            } else {
                for (size_t j = 0u; j < dim; j++)
                    dst[cs_idx[j]] += (double)cs_sgn[j] * (double)xv[j];
            }
        }

        if (!opts->is_query) {
            for (size_t b = 0u; b < n_buckets; b++) {
                if (counts[b] > 1u) {
                    double inv_c = 1.0 / (double)counts[b];
                    double* dst = acc + b * eff_proj;
                    for (size_t j = 0u; j < eff_proj; j++)
                        dst[j] *= inv_c;
                }
            }
            if (opts->fill_empty) {
                for (size_t b = 0u; b < n_buckets; b++) {
                    if ((b & 15u) == 0u && stop && stop(stop_arg)) {
                        rc = DYN_VEC_EINTR;
                        goto done;
                    }
                    if (counts[b] > 0u)
                        continue;
                    unsigned best_d = k_sim + 1u;
                    size_t best_b = 0u;
                    for (size_t b2 = 0u; b2 < n_buckets; b2++) {
                        if (counts[b2] == 0u)
                            continue;
                        unsigned d = mv_popcnt((uint32_t)(b ^ b2));
                        if (d < best_d) {
                            best_d = d;
                            best_b = b2;
                        }
                    }
                    memcpy(acc + b * eff_proj, acc + best_b * eff_proj, eff_proj * sizeof(double));
                }
            }
        }

        float* orep = out + (size_t)r * rep_dim;
        for (size_t i = 0u; i < rep_dim; i++) {
            float fv = (float)(acc[i] * rep_scale);
            if (!isfinite((double)fv)) {
                rc = DYN_VEC_ERANGE;
                goto done;
            }
            orep[i] = fv;
        }
    }

done:
    free(hyper);
    free(acc);
    free(counts);
    free(cs_idx);
    free(cs_sgn);
    return rc;
}
