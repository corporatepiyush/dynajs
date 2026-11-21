#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sketchk/sketchk-lsh.h"

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

#define FL_IDS 640u
#define FL_K 12u
#define FL_BATCH 24u
#define FL_SMALL 64u

static uint64_t fl_mult;

static void fl_fail(const char* why)
{
    fprintf(stderr, "fuzz_sketchk_lsh oracle: %s\n", why);
    abort();
}

typedef struct {
    const uint8_t* p;
    size_t n, i;
    long alloc, fail_at;
} fl_t;

static unsigned fl_byte(fl_t* f)
{
    return f->i < f->n ? f->p[f->i++] : 0;
}

static void* fl_realloc(void* ud, void* p, size_t old_n, size_t new_n)
{
    fl_t* f = ud;
    (void)old_n;
    if (!new_n) {
        free(p);
        return NULL;
    }
    if (f->alloc++ == f->fail_at)
        return NULL;
    return realloc(p, new_n);
}

typedef struct {
    unsigned k, bands, rows;
    uint8_t has[FL_IDS];
    uint32_t sig[FL_IDS][FL_K];
    unsigned live;
} fl_model_t;

static void fl_sig(fl_t* f, unsigned k, uint32_t* s)
{
    unsigned i, v = fl_byte(f), w = fl_byte(f);
    for (i = 0; i < k; i++)
        s[i] = v == 255 && w == 255 ? DYN_SK_EMPTY : (v >> (i % 8) & 1u) ^ (w >> (i % 5) & 3u);
}

static void fl_batch_sigs(fl_t* f, unsigned k, unsigned n, uint32_t* sig)
{
    unsigned salt = fl_byte(f) | 1u, mask = fl_byte(f), empty = fl_byte(f), i, j;
    for (i = 0; i < n; i++)
        for (j = 0; j < k; j++)
            sig[(size_t)i * k + j] = i == empty && empty > 250 ? DYN_SK_EMPTY : (i * salt >> (j % 4)) & mask;
}

static void fl_query(dyn_lsh_t* L, const fl_model_t* m, const uint32_t* q, const dyn_ds_mem* mem)
{
    uint8_t want[FL_IDS] = { 0 };
    dyn_lsh_ids_t out = { NULL, 0, 0 };
    unsigned i, b, empty = 1, n = 0, w = 0;
    for (i = 0; i < m->k; i++)
        empty &= q[i] == DYN_SK_EMPTY;
    for (i = 0; i < FL_IDS && !empty; i++)
        for (b = 0; m->has[i] && b < m->bands; b++)
            if (!memcmp(m->sig[i] + b * m->rows, q + b * m->rows, m->rows * 4u)) {
                want[i] = 1;
                n++;
                break;
            }
    {
        const fl_t* a = mem->ud;
        long before = a->alloc;
        if (dyn_lsh_query(L, q, &out, mem) != 0) {
            if (out.n || !(a->fail_at >= before && a->fail_at < a->alloc))
                fl_fail("query failed without an injected failure, or left output");
            free(out.v);
            return;
        }
    }
    if (out.n != n)
        fl_fail("candidate count");
    for (i = 0; i < FL_IDS; i++)
        if (want[i] && out.v[w++] != (uint64_t)i * fl_mult)
            fl_fail("candidate ids or order");
    free(out.v);
}

static int fl_stop_in;
static int fl_poll(void* ctx)
{
    (void)ctx;
    return --fl_stop_in == 0;
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    static uint32_t sig[FL_IDS * FL_K];
    static uint64_t id[FL_IDS];
    static unsigned pick[FL_IDS];
    static fl_model_t m;
    fl_t f = { data, size, 0, 0, -1 };
    dyn_ds_mem mem = { fl_realloc, &f };
    dyn_lsh_t L;
    unsigned ops;
    memset(&m, 0, sizeof m);
    fl_mult = size % 3 == 0 ? 1u : size % 3 == 1 ? 0x0101u : 0x0101010101ull;
    m.k = 1 + fl_byte(&f) % FL_K;
    m.bands = 1 + fl_byte(&f) % m.k;
    m.rows = 1 + fl_byte(&f) % (m.k / m.bands);
    if (fl_byte(&f) & 1)
        f.fail_at = fl_byte(&f) * 3;
    if (dyn_lsh_init(&L, m.k, m.bands, m.rows, fl_byte(&f), &mem)) {
        dyn_lsh_free(&L);
        return 0;
    }
    for (ops = 0; ops < 200 && f.i < f.n; ops++) {
        unsigned op = fl_byte(&f) % 8;
        if (op < 3) {
            unsigned n = fl_byte(&f) % FL_BATCH, at = 0, i, j, dup = 0, empty = 0;
            uint8_t seen[FL_IDS] = { 0 };
            int rc, want;
            long before;
            if (op == 2) {
                n = 250 + fl_byte(&f);
                at = fl_byte(&f) % 3 * FL_SMALL;
                fl_batch_sigs(&f, m.k, n, sig);
            }
            for (i = 0; i < n; i++) {
                unsigned all = 1;
                pick[i] = op == 2 ? FL_SMALL + (at + i) % (FL_IDS - FL_SMALL) : fl_byte(&f) % FL_SMALL;
                id[i] = (uint64_t)pick[i] * fl_mult;
                if (op != 2)
                    fl_sig(&f, m.k, sig + (size_t)i * m.k);
                for (j = 0; j < m.k; j++)
                    all &= sig[(size_t)i * m.k + j] == DYN_SK_EMPTY;
                empty |= all;
            }
            for (i = 0; i < n; i++) {
                dup |= m.has[pick[i]] | seen[pick[i]];
                seen[pick[i]] = 1;
            }
            fl_stop_in = op == 2 && fl_byte(&f) % 2 ? 1 : 0;
            want = empty ? DYN_LSH_E_EMPTY : dup ? DYN_LSH_E_EXISTS : fl_stop_in && n >= 256 ? DYN_SK_STOP : 0;
            before = f.alloc;
            rc = dyn_lsh_add(&L, id, sig, n, fl_poll, NULL);
            if (rc != want && !(rc == DYN_SK_E_NOMEM && f.fail_at >= before && f.fail_at < f.alloc))
                fl_fail("add result");
            for (i = 0; i < n && rc != 0; i++)
                if (dyn_lsh_has(&L, id[i]) != m.has[pick[i]])
                    fl_fail("failed add changed membership");
            if (rc == DYN_SK_STOP)
                fl_query(&L, &m, sig + (size_t)255 * m.k, &mem);
            for (i = 0; i < n && rc == 0; i++) {
                m.has[pick[i]] = 1;
                memcpy(m.sig[pick[i]], sig + (size_t)i * m.k, m.k * 4u);
                m.live++;
            }
        } else if (op < 6) {
            unsigned i = op == 5 ? fl_byte(&f) * 3u % FL_IDS : fl_byte(&f) % FL_SMALL, n = op == 5 ? fl_byte(&f) * 3u : 1;
            for (; n--; i = (i + 1) % FL_IDS) {
                if (dyn_lsh_remove(&L, (uint64_t)i * fl_mult) != m.has[i])
                    fl_fail("remove result");
                m.live -= m.has[i];
                m.has[i] = 0;
            }
        } else {
            uint32_t q[FL_K];
            unsigned i = fl_byte(&f) % FL_IDS;
            if (op == 6 && m.has[i])
                memcpy(q, m.sig[i], m.k * 4u);
            else
                fl_sig(&f, m.k, q);
            fl_query(&L, &m, q, &mem);
        }
        if (L.live != m.live || dyn_lsh_has(&L, 0) != m.has[0])
            fl_fail("size or has");
    }
    dyn_lsh_free(&L);
    return 0;
}
