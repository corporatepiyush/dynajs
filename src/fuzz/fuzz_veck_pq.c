#include <float.h>
#include "veck_pq_model.h"

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

#define FZ_MAX_DIM 4u
#define FZ_MAX_NLIST 40u
#define FZ_MAX_NS 280u
#define FZ_MAX_N 40u
#define FZ_HEAD 12u

typedef struct {
    int calls, stop;
} fz_poll;

static float fz_raw[FZ_MAX_NS * FZ_MAX_DIM], fz_lib[FZ_MAX_NS * FZ_MAX_DIM], fz_ref[FZ_MAX_NS * FZ_MAX_DIM];

static int fz_stop(void* ud)
{
    fz_poll* s = (fz_poll*)ud;
    return ++s->calls == s->stop;
}

static float fz_value(const uint8_t* p, size_t n, size_t* at, uint64_t* rng, unsigned mode)
{
    uint8_t b[4] = { 0 };
    uint32_t i, u;
    float f;
    for (i = 0; i < (mode == 2 ? 4u : 1u); i++, (*at)++)
        b[i] = p[*at % n];
    if (mode == 0)
        return (float)((int)(b[0] % 3) - 1);
    if (mode == 3)
        return (float)((int)(b[0] % 3) - 1) * DYN_VKM_MAX_ABS;
    if (mode == 1)
        return (float)(int8_t)b[0] / 16.0f;
    if (mode == 4)
        return (float)((int)((dyn_splitmix64(rng) ^ b[0]) % 2001) - 1000) / 997.0f;
    memcpy(&u, b, 4);
    memcpy(&f, &u, 4);
    return f;
}

static int fz_prepare(uint32_t metric, uint32_t dim, float* x)
{
    uint32_t j;
    int zero = 1;
    for (j = 0; j < dim; j++) {
        if (!(fabsf(x[j]) <= (metric == DYN_VEC_COSINE ? FLT_MAX : DYN_VKM_MAX_ABS)))
            return DYN_VPQ_ERANGE;
        zero &= x[j] == 0;
    }
    if (metric != DYN_VEC_COSINE)
        return DYN_VPQ_OK;
    if (zero)
        return DYN_VPQ_EZERO;
    vpq_ref_normalize(x, dim);
    return DYN_VPQ_OK;
}

static void fz_query(const dyn_vpq_t* q, const vpq_ref_t* ref, const uint8_t* data, size_t size, size_t* at,
    uint64_t* rng, unsigned mode, uint32_t n, unsigned threads)
{
    float x[FZ_MAX_N * FZ_MAX_DIM], lib[FZ_MAX_DIM], tmp[FZ_MAX_DIM], dec[FZ_MAX_DIM], want[FZ_MAX_DIM];
    static float lut[FZ_MAX_DIM * 256];
    uint32_t lists[FZ_MAX_N], i, j, kept = 0, dim = q->dim;
    uint8_t codes[FZ_MAX_N * FZ_MAX_DIM], code[FZ_MAX_DIM];
    for (i = 0; i < n; i++) {
        float* row = x + (size_t)kept * dim;
        int rc, ref_rc;
        for (j = 0; j < dim; j++)
            row[j] = fz_value(data, size, at, rng, mode);
        rc = dyn_vpq_prepare(q, row, lib);
        ref_rc = fz_prepare(q->metric, dim, row);
        if (rc != ref_rc || (!rc && memcmp(lib, row, dim * sizeof(float))))
            abort();
        kept += !rc;
    }
    if (dyn_vpq_encode(q, x, kept, lists, codes, threads, NULL, NULL))
        abort();
    for (i = 0; i < kept; i++) {
        const float* v = x + (size_t)i * dim;
        uint32_t list = vpq_ref_list(ref, v), s;
        double bias, got, exact;
        vpq_ref_code(ref, v, list, code);
        if (lists[i] != list || memcmp(codes + (size_t)i * q->m, code, q->m))
            abort();
        list = (uint32_t)(data[(*at)++ % size] % q->nlist);
        for (s = 0; s < q->m; s++)
            code[s] = data[(*at)++ % size];
        bias = dyn_vpq_lut(q, v, list, tmp, lut);
        got = dyn_vpq_adc(lut, q->m, code, bias);
        exact = vpq_ref_adc(ref, v, list, code);
        if (memcmp(&got, &exact, sizeof got) || !isfinite(got))
            abort();
        dyn_vpq_decode(q, list, code, dec);
        vpq_ref_decode(ref, list, code, want);
        if (memcmp(dec, want, dim * sizeof(float)))
            abort();
    }
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    dyn_vpq_t q, before;
    dyn_vpq_train_t t;
    vpq_ref_t ref;
    fz_poll poll;
    uint32_t dim, metric, m, ns, i, n;
    uint64_t rng;
    size_t at = FZ_HEAD;
    unsigned mode, threads;
    int rc, outside = 0;
    if (size < FZ_HEAD)
        return 0;
    dim = 1 + data[0] % FZ_MAX_DIM;
    m = 1 + data[1] % dim;
    metric = data[2] % 3;
    memset(&t, 0, sizeof t);
    t.nlist = 1 + data[3] % FZ_MAX_NLIST;
    ns = 256 + data[4] % (FZ_MAX_NS - 255);
    t.coarse_niter = 1 + data[5] % 4;
    t.pq_niter = 1 + (data[6] % 8 == 0);
    mode = data[7] % 5;
    t.seed = data[8];
    threads = data[8] % 8 ? 1 : 3;
    t.threads = threads;
    poll.calls = 0;
    poll.stop = data[9] % 4 ? 0 : data[9] / 4;
    t.poll = fz_stop;
    t.ud = &poll;
    n = data[10] % (FZ_MAX_N + 1);
    rng = data[11];
    for (i = 0; i < ns * dim; i++)
        fz_raw[i] = fz_value(data, size, &at, &rng, mode);
    if (dyn_vpq_init(&q, dim, metric, m))
        abort();
    memcpy(fz_ref, fz_raw, sizeof fz_raw);
    for (i = 0; i < ns * dim; i++)
        outside |= !(fabsf(fz_raw[i]) <= DYN_VKM_MAX_ABS);
    before = q;
    if (outside && (dyn_vpq_train(&q, &t, fz_raw, ns) != DYN_VPQ_ERANGE || poll.calls || memcmp(&q, &before, sizeof q)))
        abort();
    for (i = 0; i < ns; i++) {
        float *lib = fz_lib + (size_t)i * dim, *ref_row = fz_ref + (size_t)i * dim;
        int ref_rc;
        rc = dyn_vpq_prepare(&q, fz_raw + (size_t)i * dim, lib);
        ref_rc = fz_prepare(metric, dim, ref_row);
        if (rc != ref_rc || (!rc && memcmp(lib, ref_row, dim * sizeof(float))))
            abort();
        if (rc) {
            uint32_t j;
            for (j = 0; j < dim; j++)
                lib[j] = ref_row[j] = j == i % dim ? 1.0f : 0;
        }
    }
    rc = dyn_vpq_train(&q, &t, fz_lib, ns);
    if (rc == DYN_VPQ_EINTR) {
        if (memcmp(&q, &before, sizeof q) || !poll.stop || poll.calls != poll.stop)
            abort();
        dyn_vpq_free(&q);
        return 0;
    }
    if (rc || (poll.stop && poll.calls >= poll.stop) || memcmp(fz_lib, fz_ref, (size_t)ns * dim * sizeof(float)))
        abort();
    vpq_ref_train(&ref, dim, metric, m, &t, fz_ref, ns);
    if (!vpq_ref_same_model(&ref, &q))
        abort();
    if (dyn_vpq_train(&q, &t, fz_lib, ns) != DYN_VPQ_ETRAINED || !vpq_ref_same_model(&ref, &q))
        abort();
    fz_query(&q, &ref, data, size, &at, &rng, mode, n, threads);
    vpq_ref_free(&ref);
    dyn_vpq_free(&q);
    return 0;
}
