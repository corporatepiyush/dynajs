#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define BM_LAYERS 3
#define BM_H 32
#define BM_I 16
#define BM_VOCAB 32
#define BM_POS 24
#define BM_LABELS 64

typedef struct {
    unsigned layers, h, heads, inter, vocab, max_pos, labels;
    int tanh_gelu;
    double eps;
    float word[BM_VOCAB * BM_H], pos[BM_POS * BM_H], type[2 * BM_H], eg[BM_H], eb[BM_H];
    float q[BM_LAYERS][BM_H * BM_H], k[BM_LAYERS][BM_H * BM_H], v[BM_LAYERS][BM_H * BM_H], o[BM_LAYERS][BM_H * BM_H];
    float up[BM_LAYERS][BM_I * BM_H], down[BM_LAYERS][BM_H * BM_I];
    float bq[BM_LAYERS][BM_H], bk[BM_LAYERS][BM_H], bv[BM_LAYERS][BM_H], bo[BM_LAYERS][BM_H], bup[BM_LAYERS][BM_I], bdown[BM_LAYERS][BM_H];
    float g1[BM_LAYERS][BM_H], b1[BM_LAYERS][BM_H], g2[BM_LAYERS][BM_H], b2[BM_LAYERS][BM_H];
    float pw[BM_H * BM_H], pb[BM_H], cw[BM_LABELS * BM_H], cb[BM_LABELS];
    int shaky;
} bm_model;

static void bm_norm(bm_model* m, double* x, size_t n, const float* g, const float* b)
{
    double mean = 0, var = 0;
    size_t i;
    for (i = 0; i < n; i++)
        mean += x[i];
    mean /= (double)n;
    for (i = 0; i < n; i++)
        var += (x[i] - mean) * (x[i] - mean);
    var /= (double)n;
    if (var < 1e-4)
        m->shaky = 1;
    for (i = 0; i < n; i++)
        x[i] = (x[i] - mean) / sqrt(var + m->eps) * (double)g[i] + (double)b[i];
}

static void bm_affine(const double* x, size_t k, const float* w, const float* bias, size_t n, double* y)
{
    size_t j, p;
    for (j = 0; j < n; j++) {
        double s = (double)bias[j];
        for (p = 0; p < k; p++)
            s += x[p] * (double)w[j * k + p];
        y[j] = s;
    }
}

static void bm_encode(bm_model* m, const uint32_t* ids, const uint32_t* types, const uint8_t* mask, size_t seq, double* x)
{
    static double q[BM_POS * BM_H], k[BM_POS * BM_H], v[BM_POS * BM_H], c[BM_POS * BM_H], t[BM_H], f[BM_I], sc[BM_POS];
    size_t h = m->h, dh = h / m->heads, i, j, d, l, hd;
    for (i = 0; i < seq; i++) {
        for (d = 0; d < h; d++)
            x[i * h + d] = (double)m->word[ids[i] * h + d] + (double)m->pos[i * h + d] + (double)m->type[(types ? types[i] : 0) * h + d];
        bm_norm(m, x + i * h, h, m->eg, m->eb);
    }
    for (l = 0; l < m->layers; l++) {
        for (i = 0; i < seq; i++) {
            bm_affine(x + i * h, h, m->q[l], m->bq[l], h, q + i * h);
            bm_affine(x + i * h, h, m->k[l], m->bk[l], h, k + i * h);
            bm_affine(x + i * h, h, m->v[l], m->bv[l], h, v + i * h);
        }
        for (hd = 0; hd < m->heads; hd++)
            for (i = 0; i < seq; i++) {
                double top = -(double)INFINITY, den = 0;
                for (j = 0; j < seq; j++) {
                    double s = 0;
                    for (d = hd * dh; d < (hd + 1) * dh; d++)
                        s += q[i * h + d] * k[j * h + d];
                    sc[j] = !mask || mask[j] ? s / sqrt((double)dh) : -(double)INFINITY;
                    top = fmax(top, sc[j]);
                }
                for (j = 0; j < seq; j++) {
                    sc[j] = top == -(double)INFINITY ? 0.0 : exp(sc[j] - top);
                    den += sc[j];
                }
                for (d = hd * dh; d < (hd + 1) * dh; d++) {
                    double a = 0;
                    for (j = 0; j < seq; j++)
                        a += sc[j] * v[j * h + d];
                    c[i * h + d] = den > 0 ? a / den : 0.0;
                }
            }
        for (i = 0; i < seq; i++) {
            bm_affine(c + i * h, h, m->o[l], m->bo[l], h, t);
            for (d = 0; d < h; d++)
                x[i * h + d] += t[d];
            bm_norm(m, x + i * h, h, m->g1[l], m->b1[l]);
            bm_affine(x + i * h, h, m->up[l], m->bup[l], m->inter, f);
            for (d = 0; d < m->inter; d++) {
                double u = f[d];
                f[d] = m->tanh_gelu ? 0.5 * u * (1.0 + tanh(sqrt(2.0 / 3.14159265358979323846) * (u + 0.044715 * u * u * u))) : 0.5 * u * (1.0 + erf(u / sqrt(2.0)));
            }
            bm_affine(f, m->inter, m->down[l], m->bdown[l], h, t);
            for (d = 0; d < h; d++)
                x[i * h + d] += t[d];
            bm_norm(m, x + i * h, h, m->g2[l], m->b2[l]);
        }
    }
}

static void bm_score(bm_model* m, const uint32_t* ids, const uint32_t* types, const uint8_t* mask, size_t seq, int sigmoid, double* out)
{
    static double x[BM_POS * BM_H], pooled[BM_H];
    size_t i;
    bm_encode(m, ids, types, mask, seq, x);
    bm_affine(x, m->h, m->pw, m->pb, m->h, pooled);
    for (i = 0; i < m->h; i++)
        pooled[i] = tanh(pooled[i]);
    bm_affine(pooled, m->h, m->cw, m->cb, m->labels, out);
    if (sigmoid)
        for (i = 0; i < m->labels; i++)
            out[i] = 1.0 / (1.0 + exp(-out[i]));
}
