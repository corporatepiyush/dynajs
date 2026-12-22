#include "veck_ivf_model.h"
#include "../core/vec/veck-ivf.h"

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

#define FZ_CONFIGS 96u
#define FZ_MAX_DIM 4u
#define FZ_NS 256u
#define FZ_IDS 48u
#define FZ_BATCH 12u
#define FZ_OPS 40u
#define FZ_MAX_ROWS 600u

typedef struct {
    uint32_t dim, metric, m, nlist, rerank, factor, nprobe, exact;
    uint64_t seed;
} fz_cfg;

typedef struct {
    const uint8_t* p;
    size_t n, at;
} fz_in;

typedef struct {
    int calls, stop;
} fz_poll;

static vpq_ref_t fz_models[FZ_CONFIGS];

static unsigned fz_byte(fz_in* in)
{
    return in->at < in->n ? in->p[in->at++] : 0;
}

static int fz_stop(void* ud)
{
    fz_poll* s = (fz_poll*)ud;
    return ++s->calls == s->stop;
}

static fz_cfg fz_config(uint32_t c)
{
    uint64_t s = c, h = dyn_splitmix64(&s), g = dyn_splitmix64(&s);
    fz_cfg f;
    f.metric = (uint32_t)(h % 3);
    f.rerank = (uint32_t)(h >> 8) & 1;
    f.dim = 1 + (uint32_t)(h >> 16) % FZ_MAX_DIM;
    f.m = 1 + (uint32_t)(h >> 24) % f.dim;
    f.nlist = (h >> 32) % 4 ? 1 + (uint32_t)(h >> 40) % 23 : 33 + (uint32_t)(h >> 40) % 40;
    f.factor = 1 + (uint32_t)g % 4;
    f.nprobe = (uint32_t)(g >> 8) % 5;
    f.seed = g >> 16;
    f.exact = (uint32_t)(h >> 9) & 1;
    return f;
}

static void fz_train_rows(const fz_cfg* f, uint32_t c, float* x)
{
    uint64_t s = 0x1234u + c;
    uint32_t i;
    for (i = 0; i < FZ_NS * f->dim; i++) {
        uint64_t r = dyn_splitmix64(&s);
        x[i] = c % 5 == 0 ? (float)((int)(r % 3) - 1) : (float)((int)(r % 4001) - 2000) / 999.0f;
    }
    for (i = 0; f->metric == DYN_VEC_COSINE && i < FZ_NS; i++)
        if (x[i * f->dim] == 0)
            x[i * f->dim] = 1.0f;
}

static float fz_value(fz_in* in, unsigned mode)
{
    unsigned b = fz_byte(in);
    uint32_t u = 0;
    float v;
    if (mode == 0)
        return (float)((int)(b % 3) - 1);
    if (mode == 1)
        return (float)(int8_t)b / 32.0f;
    if (mode == 2 && b % 16)
        return (float)((int)(b % 7) - 3) * 5e15f;
    u = (uint32_t)b << 24;
    u |= (uint32_t)fz_byte(in) << 16;
    u |= (uint32_t)fz_byte(in) << 8;
    u |= (uint32_t)fz_byte(in);
    memcpy(&v, &u, 4);
    return v;
}

static int fz_check_row(const fz_cfg* f, const float* x)
{
    uint32_t j;
    int zero = 1;
    for (j = 0; j < f->dim; j++) {
        if (!isfinite(x[j]))
            return DYN_VEC_ENONFINITE;
        zero &= x[j] == 0;
    }
    if (f->metric == DYN_VEC_COSINE)
        return zero ? DYN_VEC_EZERO : DYN_VEC_OK;
    for (j = 0; j < f->dim; j++)
        if (!(fabsf(x[j]) <= DYN_VKM_MAX_ABS))
            return DYN_VEC_ERANGE;
    return DYN_VEC_OK;
}

static uint64_t fz_id(unsigned b)
{
    if (b == 255)
        return DYN_VEC_NOID;
    return b % 7 == 0 ? ((uint64_t)1 << 33) + b % FZ_IDS : b % FZ_IDS;
}

static void fz_add(dyn_vec_t* v, vivf_ref_t* ref, const fz_cfg* f, fz_in* in, int polled)
{
    float x[FZ_BATCH * FZ_MAX_DIM];
    uint64_t ids[FZ_BATCH];
    uint32_t n = fz_byte(in) % (FZ_BATCH + 1), i, j, before = v->n, live = v->live;
    unsigned mode = fz_byte(in) % 8;
    int want = DYN_VEC_OK, rc;
    fz_poll poll = { 0, 0 };
    mode = mode < 3 ? 0 : mode < 6 ? 1 : mode - 4;
    for (i = 0; i < n; i++) {
        ids[i] = fz_id(fz_byte(in));
        for (j = 0; j < f->dim; j++)
            x[i * f->dim + j] = fz_value(in, mode);
    }
    if (ref->n + n > FZ_MAX_ROWS)
        return;
    for (i = 0; i < n; i++)
        if (ids[i] == DYN_VEC_NOID || vivf_ref_find(ref, ids[i]))
            want = DYN_VEC_EDUP;
    for (i = 0; i < n && !want; i++)
        want = fz_check_row(f, x + i * f->dim);
    for (i = 0; i < n && !want; i++)
        for (j = 0; j < i; j++)
            if (ids[i] == ids[j])
                want = DYN_VEC_EDUP;
    if (polled)
        poll.stop = 1 + (int)(fz_byte(in) % 3);
    rc = dyn_vec_ivf_add(v, ids, x, n, 1, polled ? fz_stop : NULL, &poll);
    if (rc == DYN_VEC_EINTR) {
        if (!polled || poll.calls != poll.stop || v->n != before || v->live != live)
            abort();
        for (i = 0; i < n; i++)
            if ((dyn_vec_find(v, ids[i]) != DYN_VEC_NONE) != (vivf_ref_find(ref, ids[i]) != NULL))
                abort();
        return;
    }
    if (polled && (poll.calls >= poll.stop || (!rc && n && !poll.calls)))
        abort();
    if (rc != want)
        abort();
    if (rc) {
        if (v->n != before || v->live != live)
            abort();
        for (i = 0; i < n; i++)
            if ((dyn_vec_find(v, ids[i]) != DYN_VEC_NONE) != (vivf_ref_find(ref, ids[i]) != NULL))
                abort();
        return;
    }
    for (i = 0; i < n; i++)
        vivf_ref_add(ref, ids[i], x + i * f->dim);
    if (v->n != (live + n > before ? live + n : before) || v->live != live + n)
        abort();
}

static void fz_check_search(dyn_vec_t* v, const vivf_ref_t* ref, const fz_cfg* f, const float* q, uint32_t k,
    uint32_t ef, uint32_t nprobe, const dyn_vec_filter_t* flt, const uint64_t* allowed, uint32_t nallowed)
{
    static dyn_vec_hit_t out[FZ_MAX_ROWS + 8];
    static uint64_t ids[FZ_MAX_ROWS + 8];
    static double dist[FZ_MAX_ROWS + 8];
    uint32_t nout = 12345, want, i, np = nprobe ? nprobe : f->nprobe ? f->nprobe : DYN_VEC_IVF_NPROBE;
    int rc = dyn_vec_ivf_search(v, q, k, ef, nprobe, flt, out, &nout), bad = fz_check_row(f, q);
    if (rc != bad || (bad && nout))
        abort();
    if (bad)
        return;
    want = vivf_ref_search(ref, q, k, ef, np, allowed, nallowed, ids, dist);
    if (nout != want)
        abort();
    for (i = 0; i < nout; i++)
        if (out[i].s != ids[i] || memcmp(&out[i].d, &dist[i], sizeof(double)))
            abort();
}

static int fz_u64_cmp(const void* a, const void* b)
{
    uint64_t x = *(const uint64_t*)a, y = *(const uint64_t*)b;
    return x < y ? -1 : x > y;
}

static void fz_search(dyn_vec_t* v, const vivf_ref_t* ref, const fz_cfg* f, fz_in* in)
{
    float q[FZ_MAX_DIM];
    uint64_t allowed[FZ_IDS * 2];
    uint32_t k = fz_byte(in), ef = fz_byte(in) % 40, nprobe = fz_byte(in) % 76, j, na = 0;
    unsigned kind = fz_byte(in) % 4, mode = fz_byte(in) % 8;
    dyn_vec_filter_t flt;
    k = k < 224 ? k % 14 : (k - 224) * 20;
    mode = mode < 3 ? 0 : mode < 6 ? 1 : mode - 4;
    for (j = 0; j < f->dim; j++)
        q[j] = fz_value(in, mode);
    memset(&flt, 0, sizeof flt);
    if (kind == 1) {
        uint32_t want = fz_byte(in) % 16;
        for (j = 0; j < want; j++) {
            uint64_t id = fz_id(fz_byte(in) % 255);
            allowed[na++] = id;
        }
        qsort(allowed, na, sizeof(uint64_t), fz_u64_cmp);
        for (j = 0, want = na, na = 0; j < want; j++)
            if (!na || allowed[na - 1] != allowed[j])
                allowed[na++] = allowed[j];
        flt.ids = allowed;
        flt.nids = na;
    }
    if (kind == 2 || kind == 3) {
        dyn_bitset_t bits;
        dyn_roar_t roar;
        uint64_t mask = 0;
        dyn_bitset_init(&bits);
        memset(&roar, 0, sizeof roar);
        for (j = 0; j < 6; j++)
            mask |= (uint64_t)fz_byte(in) << (8 * j);
        for (j = 0; j < FZ_IDS; j++)
            if (mask >> j & 1) {
                uint32_t id = j;
                allowed[na++] = j;
                if (kind == 2 ? dyn_roar_add(&roar, j) < 0 : dyn_bitset_set_many(&bits, &id, 1) < 0)
                    abort();
            }
        if (kind == 2)
            flt.roar = &roar;
        else
            flt.bits = &bits;
        fz_check_search(v, ref, f, q, k, ef, nprobe, &flt, allowed, na);
        dyn_bitset_free(&bits);
        dyn_roar_clear(&roar);
        return;
    }
    fz_check_search(v, ref, f, q, k, ef, nprobe, kind ? &flt : NULL, kind ? allowed : NULL, na);
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    static float rows[FZ_NS * FZ_MAX_DIM];
    fz_in in = { data, size, 0 };
    uint32_t c, op, i, ns = 0, nlist = 0;
    fz_cfg f;
    dyn_vec_params_t p;
    dyn_vec_t v;
    vivf_ref_t ref;
    dyn_vpq_train_t t;
    float *sample = NULL, q[FZ_MAX_DIM] = { 1.0f };
    if (size < 2)
        return 0;
    c = fz_byte(&in) % FZ_CONFIGS;
    f = fz_config(c);
    memset(&p, 0, sizeof p);
    p.dim = f.dim;
    p.metric = f.metric;
    p.kind = DYN_VEC_IVFPQ;
    p.M = 16;
    p.efs = 16;
    p.efc = 16;
    p.seed = f.seed;
    p.quant = DYN_VEC_F32;
    p.rerank = (int)f.rerank;
    p.pool = f.rerank ? f.factor : 0;
    p.nlist = f.nlist;
    p.nprobe = f.nprobe;
    p.pq_m = f.m;
    p.exact_fallback = (int)f.exact;
    if (dyn_vec_init(&v, &p))
        abort();
    fz_train_rows(&f, c, rows);
    memset(&t, 0, sizeof t);
    t.coarse_niter = 1;
    t.pq_niter = 1;
    t.threads = 1;
    if (dyn_vec_ivf_sample(&v, rows, FZ_NS, &sample, &ns, &nlist) || nlist != f.nlist)
        abort();
    t.nlist = nlist;
    if (dyn_vec_ivf_train(&v, &t, sample, ns))
        abort();
    free(sample);
    memset(&ref, 0, sizeof ref);
    if (!fz_models[c].cent) {
        vivf_ref_t first;
        memset(&first, 0, sizeof first);
        vivf_ref_train(&first, f.dim, f.metric, f.m, f.nlist, 1, 1, f.seed, rows, FZ_NS);
        fz_models[c] = first.pq;
    }
    ref.pq = fz_models[c];
    ref.rerank = (int)f.rerank;
    ref.factor = f.factor;
    ref.exact = (int)f.exact;
    for (op = 0; op < FZ_OPS && in.at < size; op++) {
        unsigned what = fz_byte(&in) % 8;
        if (what < 2) {
            fz_add(&v, &ref, &f, &in, 0);
        } else if (what == 2) {
            fz_add(&v, &ref, &f, &in, 1);
        } else if (what == 3) {
            uint64_t id = fz_id(fz_byte(&in));
            if (dyn_vec_remove(&v, id) != vivf_ref_remove(&ref, id))
                abort();
        } else if (what == 4) {
            for (i = 0; i < FZ_BATCH && ref.n < FZ_MAX_ROWS; i++) {
                uint64_t id = 0;
                uint32_t j;
                while (id < FZ_IDS && vivf_ref_find(&ref, id))
                    id++;
                if (id == FZ_IDS)
                    id = ((uint64_t)1 << 20) + ref.n;
                for (j = 0; j < f.dim; j++)
                    q[j] = (float)((int)((ref.n * 31u + j * 7u + data[0]) % 9) - 4) / 3.0f;
                if (fz_check_row(&f, q))
                    q[0] = 1.0f;
                if (dyn_vec_add(&v, id, q))
                    abort();
                vivf_ref_add(&ref, id, q);
            }
        } else {
            fz_search(&v, &ref, &f, &in);
        }
    }
    for (i = 0; i < f.dim; i++)
        q[i] = rows[i];
    fz_check_search(&v, &ref, &f, q, FZ_MAX_ROWS, 0, 1, NULL, NULL, 0);
    vivf_ref_clear(&ref);
    dyn_vec_free(&v);
    return 0;
}
