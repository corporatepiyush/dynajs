/* Banded LSH index (src/core/sketchk/sketchk-lsh.c) against a brute-force model: an id is a candidate exactly when some band
   of its stored signature equals the same band of the query, slot by slot (the model never hashes). Random add/addMany/
   remove/query over a tiny slot alphabet so bands collide, with rebuilds, a stopping poll and every allocation failed once;
   the index is compared with the model after each step. Parameter choice is checked against a fine exhaustive search.
   Red under: removed slots returned, no rollback on stop or duplicate, rollback one short or dropping shared chain heads,
   rebuild cutting or misnumbering chains, rehash losing a
   bucket, unsorted result (also after an odd number of radix passes), failed query keeping partial output, epoch wrap reviving removed slots,
   removed entries counted against the limit (built with a small DYN_LSH_MAX_ITEMS), a changed band hash. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sketchk/sketchk-lsh.h"

#define K_MAX 24u
#define IDS 700u

static int failures;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); if (++failures > 20) exit(1); } } while (0)

static uint64_t rng = 0x243F6A8885A308D3ull;
static uint32_t rnd(uint32_t n)
{
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return (uint32_t)(rng % n);
}

static long alloc_count, fail_at = -1;
static long live_blocks;

static void* t_realloc(void* ud, void* p, size_t old_n, size_t new_n)
{
    void* q;
    int fresh;
    (void)ud;
    (void)old_n;
    if (!new_n) {
        if (p)
            live_blocks--;
        free(p);
        return NULL;
    }
    if (alloc_count++ == fail_at)
        return NULL;
    fresh = !p;
    q = realloc(p, new_n);
    if (q && fresh)
        live_blocks++;
    return q;
}

static const dyn_ds_mem mem = { t_realloc, NULL };

typedef struct {
    unsigned k, bands, rows, alphabet;
    uint8_t has[IDS];
    uint32_t sig[IDS][K_MAX];
    uint32_t live;
} model_t;

static uint64_t id_of(uint32_t i)
{
    return i % 3 == 0 ? (uint64_t)i : i % 3 == 1 ? ~(uint64_t)0 - 1 - i : (uint64_t)i << 40;
}

static void make_sig(const model_t* m, uint32_t* s)
{
    unsigned i;
    for (i = 0; i < m->k; i++)
        s[i] = rnd(m->alphabet) * 0x01010101u;
    if (rnd(20) == 0)
        s[rnd(m->k)] = DYN_SK_EMPTY;
}

static int cmp_u64(const void* a, const void* b)
{
    uint64_t x = *(const uint64_t*)a, y = *(const uint64_t*)b;
    return (x > y) - (x < y);
}

static void check_query(dyn_lsh_t* L, const model_t* m, const uint32_t* q)
{
    static uint64_t want[IDS];
    dyn_lsh_ids_t out = { NULL, 0, 0 };
    size_t n = 0;
    unsigned i, b, empty = 1;
    for (i = 0; i < m->k; i++)
        empty &= q[i] == DYN_SK_EMPTY;
    for (i = 0; i < IDS && !empty; i++) {
        if (!m->has[i])
            continue;
        for (b = 0; b < m->bands; b++)
            if (!memcmp(m->sig[i] + b * m->rows, q + b * m->rows, m->rows * 4u)) {
                want[n++] = id_of(i);
                break;
            }
    }
    qsort(want, n, sizeof *want, cmp_u64);
    CHECK(dyn_lsh_query(L, q, &out, &mem) == 0, "query rc");
    CHECK(out.n == n && (!n || !memcmp(out.v, want, n * sizeof *want)), "query: %zu candidates, model %zu", out.n, n);
    if (out.v)
        (void)t_realloc(NULL, out.v, 0, 0);
}

static void check_all(dyn_lsh_t* L, const model_t* m)
{
    uint32_t q[K_MAX];
    unsigned i, probes;
    CHECK(L->live == m->live, "live %u, model %u", L->live, m->live);
    for (i = 0; i < IDS; i++)
        CHECK(dyn_lsh_has(L, id_of(i)) == m->has[i], "has(%u)", i);
    for (probes = 0; probes < 6; probes++) {
        i = rnd(IDS);
        if (probes < 3 && m->has[i])
            memcpy(q, m->sig[i], m->k * 4u);
        else
            make_sig(m, q);
        check_query(L, m, q);
    }
}

static int stop_after;
static int poll_stop(void* ctx)
{
    (void)ctx;
    return --stop_after <= 0;
}

static uint32_t step(dyn_lsh_t* L, model_t* m)
{
    static uint32_t sig[IDS * K_MAX];
    static uint64_t id[IDS];
    static uint32_t pick[IDS];
    uint32_t what = rnd(10), n, i, rebuilt = L->used;
    int rc, want = 0;
    if (what < 4) {
        n = what < 3 ? 1 : 1 + rnd(rnd(4) ? 8 : 600);
        for (i = 0; i < n; i++) {
            pick[i] = rnd(IDS);
            if (n > 8 && rnd(8))
                pick[i] = i % IDS;
            id[i] = id_of(pick[i]);
            make_sig(m, sig + (size_t)i * m->k);
        }
        {
            static uint8_t seen[IDS];
            uint32_t e = 0;
            memset(seen, 0, sizeof seen);
            for (i = 0; i < n; i++) {
                uint32_t j, empty = 1;
                for (j = 0; j < m->k; j++)
                    empty &= sig[(size_t)i * m->k + j] == DYN_SK_EMPTY;
                e |= empty;
            }
            if (e)
                want = DYN_LSH_E_EMPTY;
            for (i = 0; i < n && !want; i++) {
                if (m->has[pick[i]] || seen[pick[i]])
                    want = DYN_LSH_E_EXISTS;
                seen[pick[i]] = 1;
            }
        }
        stop_after = rnd(6) == 0 ? 1 + (int)rnd(2) : 1000000;
        if (!want && n >= 256u * (uint32_t)stop_after)
            want = DYN_SK_STOP;
        rc = dyn_lsh_add(L, id, sig, n, poll_stop, NULL);
        CHECK(rc == want, "add n=%u rc %d want %d", n, rc, want);
        for (i = 0; i < n && rc == 0; i++) {
            m->has[pick[i]] = 1;
            memcpy(m->sig[pick[i]], sig + (size_t)i * m->k, m->k * 4u);
            m->live++;
        }
        return 0;
    }
    n = what == 9 ? 100 + rnd(500) : 1 + rnd(6);
    for (i = 0; i < n; i++) {
        uint32_t j = what == 9 ? i % IDS : rnd(IDS);
        rc = dyn_lsh_remove(L, id_of(j));
        CHECK(rc == m->has[j], "remove(%u) %d want %d", j, rc, m->has[j]);
        if (m->has[j]) {
            m->has[j] = 0;
            m->live--;
        }
    }
    return L->used < rebuilt;
}

static void random_run(unsigned k, unsigned bands, unsigned rows, unsigned alphabet, unsigned steps)
{
    static model_t m;
    dyn_lsh_t L;
    unsigned i, rebuilds = 0;
    memset(&m, 0, sizeof m);
    m.k = k;
    m.bands = bands;
    m.rows = rows;
    m.alphabet = alphabet;
    CHECK(dyn_lsh_init(&L, k, bands, rows, rnd(1000), &mem) == 0, "init %u/%u/%u", k, bands, rows);
    for (i = 0; i < steps; i++) {
        rebuilds += step(&L, &m);
        check_all(&L, &m);
    }
    CHECK(rebuilds > 0, "the run never rebuilt");
    CHECK(dyn_lsh_bytes(&L) > 0, "bytes");
    dyn_lsh_free(&L);
    CHECK(!live_blocks, "%ld blocks live after free", live_blocks);
}

static void stop_and_resume(unsigned alphabet)
{
    static model_t m;
    static uint32_t sig[600 * K_MAX];
    static uint64_t id[600];
    dyn_lsh_t L;
    dyn_lsh_ids_t out = { NULL, 0, 0 };
    unsigned i, j, polls;
    memset(&m, 0, sizeof m);
    m.k = 8;
    m.bands = 4;
    m.rows = 2;
    m.alphabet = alphabet;
    CHECK(dyn_lsh_init(&L, 8, 4, 2, 3, &mem) == 0, "stop init");
    for (i = 0; i < 60; i++) {
        uint64_t one = id_of(i);
        make_sig(&m, m.sig[i]);
        CHECK(dyn_lsh_add(&L, &one, m.sig[i], 1, NULL, NULL) == 0, "stop seed");
        m.has[i] = 1;
        m.live++;
    }
    for (i = 0; i < 600; i++) {
        id[i] = id_of(60 + i);
        make_sig(&m, sig + (size_t)i * 8);
        for (j = 0; j < 8 && i % 256 == 255; j++)
            sig[(size_t)i * 8 + j] = 1000u + i + j;
    }
    for (polls = 1; polls <= 2; polls++) {
        stop_after = (int)polls;
        CHECK(dyn_lsh_add(&L, id, sig, 600, poll_stop, NULL) == DYN_SK_STOP, "stop at poll %u", polls);
        check_all(&L, &m);
        for (i = 0; i < 60; i++)
            check_query(&L, &m, m.sig[i]);
        for (i = 0; i < 600; i += 7)
            check_query(&L, &m, sig + (size_t)i * 8);
    }
    CHECK(dyn_lsh_add(&L, id, sig, 600, NULL, NULL) == 0, "add after stop");
    for (i = 0; i < 600; i++) {
        m.has[60 + i] = 1;
        for (j = 0; j < 8; j++)
            m.sig[60 + i][j] = sig[(size_t)i * 8 + j];
        m.live++;
    }
    check_all(&L, &m);
    for (i = 0; i < 660; i += 11)
        check_query(&L, &m, m.sig[i]);
    CHECK(dyn_lsh_query(&L, m.sig[0], &out, &mem) == 0 && out.n, "baseline query");
    {
        size_t kept = out.n, cap = out.cap;
        int refused = 0;
        for (i = 0; i < 20; i++) {
            size_t before = out.n;
            fail_at = alloc_count;
            if (dyn_lsh_query(&L, m.sig[i], &out, &mem) == DYN_SK_E_NOMEM) {
                CHECK(out.n == before, "failed query changed out->n from %zu to %zu", before, out.n);
                refused++;
            }
        }
        fail_at = -1;
        CHECK(refused > 0 && out.cap >= cap && out.n >= kept, "no query ran out of memory");
    }
    (void)t_realloc(NULL, out.v, 0, 0);
    dyn_lsh_free(&L);
    CHECK(!live_blocks, "%ld blocks live after stop run", live_blocks);
}

static void epoch_wrap(void)
{
    static model_t m;
    dyn_lsh_t L;
    unsigned i;
    memset(&m, 0, sizeof m);
    m.k = 8;
    m.bands = 4;
    m.rows = 2;
    m.alphabet = 2;
    CHECK(dyn_lsh_init(&L, 8, 4, 2, 11, &mem) == 0, "wrap init");
    for (i = 0; i < 200; i++) {
        uint64_t one = id_of(i);
        make_sig(&m, m.sig[i]);
        CHECK(dyn_lsh_add(&L, &one, m.sig[i], 1, NULL, NULL) == 0, "wrap add");
        m.has[i] = 1;
        m.live++;
    }
    for (i = 0; i < 200; i += 3) {
        CHECK(dyn_lsh_remove(&L, id_of(i)) == 1, "wrap remove");
        m.has[i] = 0;
        m.live--;
    }
    for (i = 0; i < 40; i++)
        check_query(&L, &m, m.sig[i]);
    L.epoch = UINT32_MAX - 5;
    for (i = 0; i < 40; i++)
        check_query(&L, &m, m.sig[i]);
    CHECK(L.epoch < 100, "epoch did not wrap: %u", L.epoch);
    dyn_lsh_free(&L);
}

static void sorted_widths(void)
{
    static const uint64_t step[] = { 1, 0x0101u, 0x010101u, 1ull << 32, 0x0101010101ull };
    uint32_t sig[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    unsigned s, i, n;
    for (s = 0; s < 5; s++) {
        dyn_lsh_t L;
        dyn_lsh_ids_t out = { NULL, 0, 0 };
        n = s == 0 ? 200 : 900;
        CHECK(dyn_lsh_init(&L, 8, 4, 2, 5, &mem) == 0, "width init");
        for (i = 0; i < n; i++) {
            uint64_t one = (uint64_t)((i * 389u) % n) * step[s];
            CHECK(dyn_lsh_add(&L, &one, sig, 1, NULL, NULL) == 0, "width add");
        }
        CHECK(dyn_lsh_query(&L, sig, &out, &mem) == 0 && out.n == n, "width query: %zu", out.n);
        for (i = 0; i < out.n; i++)
            CHECK(out.v[i] == (uint64_t)i * step[s], "width %u: id %u out of order", s, i);
        (void)t_realloc(NULL, out.v, 0, 0);
        dyn_lsh_free(&L);
    }
}

static void full_counts_stored_entries(void)
{
    static uint32_t sig[(DYN_LSH_MAX_ITEMS + 1) * 8];
    static uint64_t id[DYN_LSH_MAX_ITEMS + 1];
    const unsigned max = DYN_LSH_MAX_ITEMS, first = max - max / 4, gone = max * 3 / 8, more = max / 4 + 50;
    dyn_lsh_t L;
    unsigned i;
    for (i = 0; i < (max + 1) * 8; i++)
        sig[i] = i * 2654435761u;
    for (i = 0; i <= max; i++)
        id[i] = i;
    CHECK(dyn_lsh_init(&L, 8, 4, 2, 1, &mem) == 0, "full init");
    CHECK(dyn_lsh_add(&L, id, sig, first, NULL, NULL) == 0, "full first batch");
    for (i = 0; i < gone; i++)
        CHECK(dyn_lsh_remove(&L, i) == 1, "full remove %u", i);
    for (i = 0; i < more; i++)
        id[i] = max + i;
    CHECK(dyn_lsh_add(&L, id, sig, more, NULL, NULL) == 0, "removed entries must not count against the limit");
    CHECK(L.live == first - gone + more && dyn_lsh_has(&L, max) && dyn_lsh_has(&L, gone) && !dyn_lsh_has(&L, 0), "full membership");
    CHECK(dyn_lsh_add(&L, id, sig, max - L.live + 1, NULL, NULL) == DYN_LSH_E_FULL, "one past the limit");
    dyn_lsh_free(&L);
}

static void frozen_band_keys(void)
{
    static const uint64_t want[12] = {
        0x4503f00caacca1beull, 0x3f4ddac721100467ull, 0x97989d05d35728d3ull, 0x8d24f82b0f716263ull, 0x6c20d2a111634311ull, 0xb9a2184df5f1f1b4ull, 0x5a229d88ca7b7f1eull, 0xb031230f60b7a217ull, 0xe3041034d911cebbull, 0x77b3fb019896a2e1ull, 0x510b100b2fa47cbeull, 0xb91e045ddbabfe85ull
    };
    static const unsigned rows[] = { 1, 2, 13 };
    static const uint64_t seed[] = { 0, 0x1234567890abcdefull };
    uint32_t sig[26];
    unsigned r, s, b, i, at = 0;
    for (i = 0; i < 26; i++)
        sig[i] = i + 1;
    for (s = 0; s < 2; s++)
        for (r = 0; r < 3; r++) {
            dyn_lsh_t L;
            CHECK(dyn_lsh_init(&L, 26, 2, rows[r], seed[s], &mem) == 0, "golden init");
            for (b = 0; b < 2; b++, at++)
                CHECK(dyn_lsh_band_key(&L, sig, b) == want[at], "band key %u changed", at);
            dyn_lsh_free(&L);
        }
}

static void fail_each_allocation(void)
{
    static model_t m;
    uint32_t sig[3 * K_MAX];
    uint64_t id[3];
    long at, hit = 0;
    for (at = 0; at < 600; at++) {
        dyn_lsh_t L;
        unsigned round, i;
        int failed = 0;
        memset(&m, 0, sizeof m);
        m.k = 8;
        m.bands = 4;
        m.rows = 2;
        m.alphabet = 3;
        rng = 99;
        alloc_count = 0;
        fail_at = at;
        if (dyn_lsh_init(&L, 8, 4, 2, 7, &mem) != 0) {
            dyn_lsh_free(&L);
            CHECK(!live_blocks, "init failure at %ld leaks", at);
            continue;
        }
        for (round = 0; round < 220; round++) {
            int rc;
            for (i = 0; i < 3; i++) {
                id[i] = id_of(round * 3 + i);
                make_sig(&m, sig + (size_t)i * 8);
                sig[(size_t)i * 8] = i;
            }
            rc = dyn_lsh_add(&L, id, sig, 3, NULL, NULL);
            CHECK(rc == 0 || rc == DYN_SK_E_NOMEM, "add under failure: %d", rc);
            if (rc == 0)
                for (i = 0; i < 3; i++) {
                    m.has[round * 3 + i] = 1;
                    memcpy(m.sig[round * 3 + i], sig + (size_t)i * 8, 32);
                    m.live++;
                }
            else
                failed = 1;
        }
        for (i = 0; i < 660; i++) {
            CHECK(dyn_lsh_remove(&L, id_of(i)) == m.has[i], "remove under failure");
            m.live -= m.has[i];
            m.has[i] = 0;
        }
        failed |= alloc_count > at;
        hit += failed;
        fail_at = -1;
        check_all(&L, &m);
        dyn_lsh_free(&L);
        CHECK(!live_blocks, "failure at %ld leaks %ld blocks", at, live_blocks);
    }
    printf("allocation failure points exercised: %ld\n", hit);
    CHECK(hit > 100, "too few failure points reached");
}

static double area(unsigned bands, unsigned rows, double t)
{
    double left = 0, right = 0;
    unsigned j;
    for (j = 0; j < 2000; j++) {
        double u = (j + 0.5) / 2000, a = t * u, b = t + (1 - t) * u;
        left += 1 - pow(1 - pow(a, rows), bands);
        right += pow(1 - pow(b, rows), bands);
    }
    return t * left / 2000 + (1 - t) * right / 2000;
}

static void params(void)
{
    static const unsigned ks[] = { 16, 64, 128, 200 };
    static const double ts[] = { 0.05, 0.3, 0.5, 0.8, 0.9, 0.97 };
    unsigned i, j, b, r, bands, rows;
    for (i = 0; i < 4; i++)
        for (j = 0; j < 6; j++) {
            double best = 9, got;
            CHECK(dyn_lsh_params(ks[i], ts[j], &bands, &rows) == 0, "params rc");
            CHECK(bands >= 1 && rows >= 1 && bands * rows <= ks[i], "params k=%u t=%g: %u x %u", ks[i], ts[j], bands, rows);
            for (r = 1; r <= ks[i]; r++)
                for (b = 1; b <= ks[i] / r; b++) {
                    double e = area(b, r, ts[j]);
                    if (e < best)
                        best = e;
                }
            got = area(bands, rows, ts[j]);
            CHECK(got <= best + 5e-4, "params k=%u t=%g: %u x %u error %.6f, best %.6f", ks[i], ts[j], bands, rows, got, best);
        }
    CHECK(dyn_lsh_params(128, 0.8, &bands, &rows) == 0 && bands == 9 && rows == 13, "k=128 t=0.8 is frozen, got %u x %u", bands, rows);
    CHECK(dyn_lsh_params(4096, 0.5, &bands, &rows) == 0 && bands * rows <= 4096, "k=4096");
    CHECK(dyn_lsh_params(0, 0.5, &bands, &rows) == DYN_SK_E_ARG && dyn_lsh_params(128, 0.0, &bands, &rows) == DYN_SK_E_ARG &&
          dyn_lsh_params(128, 1.0, &bands, &rows) == DYN_SK_E_ARG && dyn_lsh_params(128, nan(""), &bands, &rows) == DYN_SK_E_ARG &&
          dyn_lsh_params(4097, 0.5, &bands, &rows) == DYN_SK_E_ARG, "params limits");
}

static void empty_rows(void)
{
    uint32_t sig[4 * 8];
    uint64_t id[4] = { 1, 2, 3, 4 };
    dyn_lsh_t L;
    unsigned at, i;
    CHECK(dyn_lsh_init(&L, 8, 4, 2, 0, &mem) == 0, "empty init");
    for (at = 0; at < 4; at++) {
        for (i = 0; i < 32; i++)
            sig[i] = i / 8 == at ? DYN_SK_EMPTY : i;
        CHECK(dyn_lsh_add(&L, id, sig, 4, NULL, NULL) == DYN_LSH_E_EMPTY && !L.live && !dyn_lsh_has(&L, 1), "empty row %u", at);
    }
    dyn_lsh_free(&L);
}

static void limits(void)
{
    dyn_lsh_t L;
    CHECK(dyn_lsh_init(&L, 8, 0, 2, 0, &mem) == DYN_SK_E_ARG, "bands 0");
    dyn_lsh_free(&L);
    CHECK(dyn_lsh_init(&L, 8, 5, 2, 0, &mem) == DYN_SK_E_ARG, "bands*rows > k");
    dyn_lsh_free(&L);
    CHECK(dyn_lsh_init(&L, 8, 1u << 31, 2, 0, &mem) == DYN_SK_E_ARG, "bands*rows overflow");
    dyn_lsh_free(&L);
    CHECK(dyn_lsh_init(&L, 4097, 1, 1, 0, &mem) == DYN_SK_E_ARG, "k too large");
    dyn_lsh_free(&L);
    CHECK(dyn_lsh_init(&L, 4, 2, 2, 0, NULL) == 0, "default allocator");
    CHECK(dyn_lsh_add(&L, NULL, NULL, 0, NULL, NULL) == 0, "empty add");
    CHECK(dyn_lsh_add(&L, NULL, NULL, (size_t)DYN_LSH_MAX_ITEMS + 1, NULL, NULL) == DYN_LSH_E_FULL, "over the item limit");
    dyn_lsh_free(&L);
}

int main(void)
{
    limits();
    empty_rows();
    params();
    random_run(8, 4, 2, 2, 700);
    random_run(8, 2, 4, 2, 400);
    random_run(24, 8, 3, 3, 400);
    random_run(5, 5, 1, 9, 400);
    random_run(7, 2, 3, 2, 300);
    stop_and_resume(2);
    stop_and_resume(5);
    stop_and_resume(100000);
    epoch_wrap();
    sorted_widths();
    frozen_band_keys();
    full_counts_stored_entries();
    fail_each_allocation();
    if (failures) {
        printf("test_sketchk_lsh: %d failures\n", failures);
        return 1;
    }
    printf("test_sketchk_lsh: all passed\n");
    return 0;
}
