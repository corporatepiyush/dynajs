// Patricia core (slice 1c-4): replays the fuzz_ds_radix seeds and random op streams against the sorted-array model,
// then deep tries past the 64-entry path/ring bounds, allocation failure at every allocation with the trie unchanged,
// hostile records, the key sections two binding records hold, and limits. DS_RADIX_HUGE=1 adds two 512 MiB keys
// (about 1.5 GiB peak, 4 s at -O2; ctest sets it on the -O2 leg only).
#include "../lib/dyn-fuzzkit.h"
#include "../../src/fuzz/fuzz_ds_radix.c"
#include <pthread.h>

static const dyn_ds_ops U64OPS = { 8, NULL, NULL, NULL, NULL, NULL, NULL };

static void hook(void)
{
    dyn_ds_set_allocator(fz_malloc, fz_realloc, fz_release_mem);
}

static void unhook(void)
{
    dyn_ds_set_allocator(NULL, NULL, NULL);
}

static size_t load_file(const char* path, uint8_t* out, size_t cap)
{
    FILE* f = fopen(path, "rb");
    size_t n;
    if (!f)
        return 0;
    n = fread(out, 1, cap, f);
    fclose(f);
    return n;
}

static void chain_key(uint8_t* k, uint32_t* bits, unsigned kind, uint32_t p)
{
    memset(k, 0, FZ_KB);
    switch (kind) {
    case 0:
        *bits = p;
        break;
    case 1:
        k[p >> 3] = (uint8_t)(0x80 >> (p & 7));
        *bits = p + 1;
        break;
    default:
        k[p >> 3] = (uint8_t)(0x80 >> (p & 7));
        k[28] = (uint8_t)(p * 7);
        k[29] = 0xff;
        *bits = 240;
        break;
    }
}

static void deep_queries(const dyn_patricia_t* t, fk_rng_t* r)
{
    uint32_t p;
    for (p = 0; p < 200; p++) {
        uint8_t k[FZ_KB];
        uint32_t bits;
        chain_key(k, &bits, 2, p);
        fz_point(t, k, 240, 1);
        k[29] = (uint8_t)fk_next(r);
        fz_point(t, k, 240, 1);
        k[28] ^= 0x10;
        fz_point(t, k, 256, 1);
        chain_key(k, &bits, p & 1, p);
        fz_point(t, k, bits, 1);
        fz_walk_check(t, k, bits, p % 5, 1);
        memset(k, 0, FZ_KB);
        fz_walk_check(t, k, p, 0, 1);
    }
}

static void test_deep(int cursor, unsigned kinds, int counted, const char* name)
{
    fk_rng_t r = fk_stream(name);
    dyn_patricia_t* t = fz_new(&U64OPS, counted);
    dyn_patricia_cursor cur;
    uint32_t i, order[600], n = 0, j;
    memset(&cur, 0, sizeof(cur));
    fz_mn = 0;
    for (i = 0; i < 600; i++)
        if (kinds >> (i / 200) & 1)
            order[n++] = i;
    for (i = n; i > 1; i--) {
        uint32_t x = fk_below(&r, i), s = order[i - 1];
        if (!cursor) {
            order[i - 1] = order[x];
            order[x] = s;
        }
    }
    for (i = 0; i < n; i++) {
        uint8_t k[FZ_KB];
        uint32_t bits;
        uint64_t v = order[i];
        int found, rc;
        chain_key(k, &bits, order[i] / 200, order[i] % 200);
        fz_lower(k, bits, &found);
        rc = cursor ? dyn_patricia_put_cursor(t, &cur, k, bits, &v) : dyn_patricia_put(t, k, bits, &v);
        FK_CHECK(rc == !found, "put %u rc %d", order[i], rc);
        fz_mput(k, bits, v);
        if ((i & 63) == 63)
            fz_full_check(t, 1);
    }
    fz_full_check(t, 1);
    deep_queries(t, &r);
    for (j = 0; fz_mn; j++) {
        uint32_t at = fk_chance(&r, 50) ? fz_mn - 1 - fk_below(&r, fz_mn < 8 ? fz_mn : 8) : fk_below(&r, fz_mn);
        uint8_t k[FZ_KB];
        uint32_t bits = fz_m[at].bits;
        memcpy(k, fz_m[at].k, FZ_KB);
        FK_CHECK(dyn_patricia_remove(t, k, bits) == 1, "remove");
        memmove(&fz_m[at], &fz_m[at + 1], sizeof(fz_ent) * (fz_mn - at - 1));
        fz_mn--;
        if (cursor && (j % 7) == 3) {
            uint64_t v = j;
            FK_CHECK(dyn_patricia_put_cursor(t, &cur, k, bits, &v) == 1, "cursor put after remove");
            fz_mput(k, bits, v);
        }
        if ((j % 31) == 0)
            fz_full_check(t, 1);
    }
    FK_CHECK(dyn_patricia_size(t) == 0 && dyn_patricia_check(t) == 0, "empty");
    dyn_patricia_free(t);
    dyn_patricia_cursor_free(&cur);
}

typedef struct {
    const dyn_patricia_t* t;
    size_t seen;
    uint32_t last;
    int ordered, dir;
} comb_t;

static int comb_visit(const uint8_t* key, uint32_t bits, void* val, void* ud)
{
    comb_t* c = (comb_t*)ud;
    uint64_t v;
    (void)key;
    memcpy(&v, val, 8);
    if (v + 1 != bits || (c->seen && (c->dir ? bits <= c->last : bits >= c->last)))
        c->ordered = 0;
    c->last = bits;
    c->seen++;
    return 0;
}

#define COMB_N 12000u

static void* comb_walk(void* arg)
{
    comb_t* c = (comb_t*)arg;
    dyn_patricia_walk(c->t, NULL, 0, comb_visit, c);
    return NULL;
}

static void test_stack_bound(int dir)
{
    dyn_patricia_t* t = dyn_patricia_new(&U64OPS);
    uint8_t* k = (uint8_t*)calloc(1, COMB_N / 8 + 2);
    comb_t c = { t, 0, 0, 1, dir };
    pthread_attr_t at;
    pthread_t th;
    uint32_t i;
    fk_case = "constant stack";
    for (i = 0; i < COMB_N; i++) {
        uint64_t v = i;
        uint8_t m = (uint8_t)(0x80 >> (i & 7));
        if (dir)
            for (uint32_t j = 0; j < i / 8 + 1; j++)
                k[j] = 0xff;
        else
            memset(k, 0, i / 8 + 1);
        if (dir)
            k[i >> 3] = (uint8_t)((0xFF00 >> (i & 7)) & 0xff);
        else
            k[i >> 3] = m;
        FK_CHECK(dyn_patricia_put(t, k, i + 1, &v) == 1, "comb put %u", i);
    }
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, 192 * 1024);
    FK_CHECK(pthread_create(&th, &at, comb_walk, &c) == 0, "thread");
    pthread_join(th, NULL);
    pthread_attr_destroy(&at);
    FK_CHECK(c.seen == COMB_N && c.ordered, "walk of a %u-deep comb: seen %zu ordered %d", COMB_N, c.seen, c.ordered);
    FK_CHECK(dyn_patricia_check(t) == 0 && dyn_patricia_count_prefix(t, NULL, 0) == COMB_N, "comb check");
    dyn_patricia_free(t);
    free(k);
}

static void oom_key(fk_rng_t* r, uint8_t* k, uint32_t* bits, uint32_t step)
{
    uint8_t raw[2];
    fz_in in = { raw, 2, 0 };
    if (step % 5 == 4) {
        chain_key(k, bits, fk_below(r, 2), fk_below(r, 200));
        return;
    }
    if (step & 1) {
        memset(k, 0, FZ_KB);
        k[0] = (uint8_t)(step >> 8);
        k[1] = (uint8_t)step;
        k[2] = (uint8_t)fk_next(r);
        *bits = step % 7 ? 24 : 200;
        return;
    }
    raw[0] = (uint8_t)fk_next(r);
    raw[1] = (uint8_t)fk_next(r);
    fz_key_of(&in, k, bits);
}

static int same_trie(const dyn_patricia_t* a, const dyn_patricia_t* b)
{
    return dyn_patricia_size(a) == dyn_patricia_size(b) && dyn_patricia_equal(a, b) && dyn_patricia_equal(b, a) && dyn_patricia_check(a) == 0;
}

static void test_oom_put(int mode, int counted)
{
    fk_rng_t r = fk_stream(mode == 0 ? "OOM put" : mode == 1 ? "OOM put_cursor" : "OOM primed cursor");
    dyn_patricia_t* t = fz_new(&U64OPS, counted);
    uint8_t k[FZ_KB], prev[FZ_KB];
    uint32_t bits, pbits = 0, step, hits = 0, swallowed = 0;
    dyn_patricia_cursor keep;
    memset(&keep, 0, sizeof(keep));
    memset(prev, 0, sizeof(prev));
    fz_mn = 0;
    for (step = 0; step < 520; step++) {
        long fail;
        uint64_t v = step;
        oom_key(&r, k, &bits, step);
        if (fz_mn >= FZ_MAXM - 1)
            break;
        for (fail = 1;; fail++) {
            dyn_patricia_t* c = dyn_patricia_clone(t);
            dyn_patricia_cursor cur;
            int rc, hit;
            memset(&cur, 0, sizeof(cur));
            if (mode == 2 && pbits <= 256 && fz_mn) {
                uint64_t pv;
                void* got = dyn_patricia_get(c, prev, pbits);
                if (got) {
                    memcpy(&pv, got, 8);
                    FK_CHECK(dyn_patricia_put_cursor(c, &cur, prev, pbits, &pv) == 0, "prime the cursor");
                }
            }
            fz_calls = 0;
            fz_fail_at = fail;
            rc = mode ? dyn_patricia_put_cursor(c, &cur, k, bits, &v) : dyn_patricia_put(c, k, bits, &v);
            hit = fz_calls >= fail;
            fz_fail_at = 0;
            dyn_patricia_cursor_free(&cur);
            if (rc < 0) {
                hits++;
                FK_CHECK(rc == -1 && hit && same_trie(c, t), "step %u fail %ld: rc %d and the trie changed", step, fail, rc);
                dyn_patricia_free(c);
                if (fail > 64)
                    break;
                continue;
            }
            swallowed += (uint32_t)hit;
            {
                int found;
                fz_lower(k, bits, &found);
                FK_CHECK(rc == !found, "step %u: rc %d", step, rc);
            }
            fz_mput(k, bits, v);
            fz_full_check(c, 1);
            dyn_patricia_free(t);
            t = c;
            break;
        }
        memcpy(prev, k, FZ_KB);
        pbits = bits;
    }
    FK_CHECK(hits > 20, "allocation failures reached (%u)", hits);
    if (mode)
        FK_CHECK(swallowed > 0, "a post-insert cursor allocation failure reports success (%u)", swallowed);
    dyn_patricia_free(t);
    FK_CHECK(fz_live == 0, "live blocks %ld", fz_live);
}

static dyn_patricia_t* build_as(const dyn_ds_ops* ops, uint32_t n, int counted)
{
    dyn_patricia_t* t = fz_new(ops, counted);
    uint32_t i;
    for (i = 0; i < n; i++) {
        char s[64];
        int l = snprintf(s, sizeof(s), i % 3 ? "k%u" : "a-long-shared-prefix/for/heap/keys/%u", i);
        uint64_t v = i;
        FK_CHECK(dyn_patricia_put_bytes(t, (const uint8_t*)s, (size_t)l, &v) == 1, "build %u", i);
    }
    return t;
}

static dyn_patricia_t* build(const dyn_ds_ops* ops, uint32_t n)
{
    return build_as(ops, n, 1);
}

static void oom_clone_decode(const dyn_ds_ops* ops, uint32_t n, int values, int counted)
{
    dyn_patricia_t* t = build_as(ops, n, counted);
    long base = fz_live, ref = fz_ref, fail;
    fz_buf b = { 0 };
    dyn_ds_sink sink = { &b, fz_put };
    uint32_t hits = 0;
    fk_case = "OOM clone/decode";
    for (fail = 1;; fail++) {
        dyn_patricia_t* c;
        fz_calls = 0;
        fz_fail_at = fail;
        c = dyn_patricia_clone(t);
        fz_fail_at = 0;
        if (c) {
            FK_CHECK(same_trie(c, t), "clone of %u", n);
            dyn_patricia_free(c);
            break;
        }
        hits++;
        FK_CHECK(fz_live == base && fz_ref == ref, "failed clone leaks: live %ld/%ld ref %ld/%ld at %ld", fz_live, base, fz_ref, ref, fail);
        FK_CHECK(dyn_patricia_check(t) == 0 && dyn_patricia_size(t) == n, "source of a failed clone");
    }
    FK_CHECK(hits >= (n ? 3u : 1u), "clone failures reached (%u)", hits);
    FK_CHECK(dyn_patricia_encode(t, &sink, values) == 0, "encode");
    for (fail = 1;; fail++) {
        fz_src s;
        dyn_ds_source src = fz_source(&s, b.p, b.n, UINT64_MAX);
        dyn_patricia_t* u = fz_new(ops, counted);
        long empty = fz_live;
        int rc;
        fz_calls = 0;
        fz_fail_at = fail;
        rc = dyn_patricia_decode(u, &src, values);
        fz_fail_at = 0;
        if (rc == 0) {
            FK_CHECK(dyn_patricia_size(u) == n && dyn_patricia_check(u) == 0 && (!values || same_trie(u, t)), "decode of %u", n);
            dyn_patricia_free(u);
            if (fail > 200)
                break;
            if (fz_calls < fail)
                break;
            continue;
        }
        FK_CHECK(rc == -1 && dyn_patricia_size(u) == 0 && dyn_patricia_check(u) == 0 && fz_live == empty, "failed decode at %ld: rc %d live %ld/%ld", fail, rc, fz_live, empty);
        dyn_patricia_free(u);
        if (fail > 200)
            fail += n / 40;
    }
    for (fail = 1; fail <= 4; fail++) {
        fz_calls = 0;
        fz_fail_at = fail;
        FK_CHECK(dyn_patricia_check(t) == -1, "check allocation %ld", fail);
        fz_fail_at = 0;
    }
    for (fail = 1;; fail++) {
        fz_buf w = { 0 };
        dyn_ds_sink ws = { &w, fz_put };
        int rc;
        fz_calls = 0;
        fz_fail_at = fail;
        rc = dyn_patricia_encode(t, &ws, values);
        fz_fail_at = 0;
        free(w.p);
        if (rc == 0)
            break;
        FK_CHECK(rc == -1, "encode with failing sink: %d", rc);
    }
    free(b.p);
    dyn_patricia_free(t);
}

static void test_oom_bulk(void)
{
    static const uint32_t ns[] = { 0, 1, 2, 9, 100, 1100, 2500 };
    dyn_ds_ops ref = U64OPS;
    unsigned i;
    long fail = 1;
    dyn_patricia_t* t;
    for (i = 0; i < sizeof(ns) / sizeof(ns[0]); i++) {
        oom_clone_decode(&U64OPS, ns[i], 1, 1);
        oom_clone_decode(&U64OPS, ns[i], 1, 0);
        ref.copy = fz_copy_ref;
        ref.release = fz_drop_ref;
        oom_clone_decode(&ref, ns[i], 0, (int)(i & 1));
        ref = U64OPS;
        FK_CHECK(fz_live == 0 && fz_ref == 0, "n %u: live %ld ref %ld", ns[i], fz_live, fz_ref);
    }
    fz_calls = 0;
    fz_fail_at = fail;
    t = dyn_patricia_new(&U64OPS);
    fz_fail_at = 0;
    FK_CHECK(t == NULL, "new reports a failed allocation");
}

static int decode_bytes(const uint8_t* p, size_t n, int values, size_t vs, uint64_t budget, size_t* used, uint32_t want_size)
{
    dyn_ds_ops ops = U64OPS;
    dyn_patricia_t* t;
    fz_src s;
    dyn_ds_source src = fz_source(&s, p, n, budget);
    uint8_t* copy = (uint8_t*)malloc(n ? n : 1);
    if (!copy)
        abort();
    int rc;
    if (n)
        memcpy(copy, p, n);
    src = fz_source(&s, copy, n, budget);
    ops.size = vs;
    t = dyn_patricia_new(&ops);
    rc = dyn_patricia_decode(t, &src, values);
    FK_CHECK(dyn_patricia_check(t) == 0, "after decode rc %d", rc);
    if (rc == 0) {
        fz_buf b = { 0 };
        dyn_ds_sink sink = { &b, fz_put };
        FK_CHECK(dyn_patricia_encode(t, &sink, values) == 0 && b.n == s.i && !memcmp(b.p, copy, b.n), "accepted record is canonical");
        free(b.p);
        if (want_size != UINT32_MAX)
            FK_CHECK(dyn_patricia_size(t) == want_size, "size %zu", dyn_patricia_size(t));
    } else
        FK_CHECK(dyn_patricia_size(t) == 0, "rejected record left keys");
    if (used)
        *used = s.i;
    dyn_patricia_free(t);
    free(copy);
    return rc;
}

static void test_hostile(void)
{
    dyn_patricia_t* t = build(&U64OPS, 40);
    fz_buf b = { 0 };
    dyn_ds_sink sink = { &b, fz_put };
    size_t i, used = 0;
    unsigned bit, accepted = 0, rejected = 0;
    uint64_t lo, hi;
    uint8_t rec[64];
    fk_case = "hostile records";
    dyn_patricia_encode(t, &sink, 1);
    FK_CHECK(decode_bytes(b.p, b.n, 1, 8, UINT64_MAX, &used, 40) == 0 && used == b.n, "valid");
    for (i = 0; i < b.n; i++)
        FK_CHECK(decode_bytes(b.p, i, 1, 8, UINT64_MAX, NULL, UINT32_MAX) == -3, "truncated to %zu", i);
    for (i = 0; i < b.n; i++)
        for (bit = 0; bit < 8; bit++) {
            int rc;
            b.p[i] ^= (uint8_t)(1u << bit);
            rc = decode_bytes(b.p, b.n, 1, 8, UINT64_MAX, NULL, UINT32_MAX);
            FK_CHECK(rc == 0 || rc == -3, "flip %zu.%u: %d", i, bit, rc);
            accepted += rc == 0;
            rejected += rc == -3;
            b.p[i] ^= (uint8_t)(1u << bit);
        }
    FK_CHECK(accepted > 100 && rejected > 100, "flips accepted %u rejected %u", accepted, rejected);
    for (lo = 0, hi = 1u << 20; lo < hi;) {
        uint64_t mid = (lo + hi) / 2;
        if (decode_bytes(b.p, b.n, 1, 8, mid, NULL, UINT32_MAX) == 0)
            hi = mid;
        else
            lo = mid + 1;
    }
    FK_CHECK(lo >= 40 * 40 && decode_bytes(b.p, b.n, 1, 8, lo - 1, NULL, UINT32_MAX) == -3, "budget %llu is charged", (unsigned long long)lo);
    for (i = 0; i < 2; i++) {
        dyn_patricia_t* u = fz_new(&U64OPS, (int)i);
        fz_src s;
        dyn_ds_source src = fz_source(&s, b.p, b.n, lo);
        FK_CHECK(dyn_patricia_decode(u, &src, 1) == (i ? -3 : 0) && dyn_patricia_check(u) == 0, "a counted trie charges its counts (%zu)", i);
        dyn_patricia_free(u);
    }
    {
        static const uint8_t dup[] = { 2, 0, 0, 0, 8, 0, 0, 0, 'a', 8, 0, 0, 0, 'a' };
        static const uint8_t unsorted[] = { 2, 0, 0, 0, 8, 0, 0, 0, 'b', 8, 0, 0, 0, 'a' };
        static const uint8_t longer_first[] = { 2, 0, 0, 0, 16, 0, 0, 0, 'a', 'b', 8, 0, 0, 0, 'a' };
        static const uint8_t prefix_first[] = { 2, 0, 0, 0, 8, 0, 0, 0, 'a', 16, 0, 0, 0, 'a', 'b' };
        static const uint8_t padding[] = { 1, 0, 0, 0, 4, 0, 0, 0, 0xA1 };
        static const uint8_t nopadding[] = { 1, 0, 0, 0, 4, 0, 0, 0, 0xA0 };
        static const uint8_t huge_count[] = { 0xff, 0xff, 0xff, 0xff, 0, 0, 0, 0 };
        static const uint8_t over_bits[] = { 1, 0, 0, 0, 0xf9, 0xff, 0xff, 0xff, 0 };
        static const uint8_t max_bits[] = { 1, 0, 0, 0, 0xf8, 0xff, 0xff, 0xff, 0 };
        static const uint8_t two_empty[] = { 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
        static const uint8_t trailing[] = { 0, 0, 0, 0, 7, 7 };
        FK_CHECK(decode_bytes(dup, sizeof(dup), 0, 0, UINT64_MAX, NULL, 0) == -3, "duplicate");
        FK_CHECK(decode_bytes(unsorted, sizeof(unsorted), 0, 0, UINT64_MAX, NULL, 0) == -3, "unsorted");
        FK_CHECK(decode_bytes(longer_first, sizeof(longer_first), 0, 0, UINT64_MAX, NULL, 0) == -3, "extension before its prefix");
        FK_CHECK(decode_bytes(prefix_first, sizeof(prefix_first), 0, 0, UINT64_MAX, NULL, 2) == 0, "prefix first");
        FK_CHECK(decode_bytes(padding, sizeof(padding), 0, 0, UINT64_MAX, NULL, 0) == -3, "padding bits");
        FK_CHECK(decode_bytes(nopadding, sizeof(nopadding), 0, 0, UINT64_MAX, NULL, 1) == 0, "clean padding");
        FK_CHECK(decode_bytes(huge_count, sizeof(huge_count), 0, 0, UINT64_MAX, &used, 0) == -3 && used == 4, "count past the input");
        FK_CHECK(decode_bytes(over_bits, sizeof(over_bits), 0, 0, UINT64_MAX, &used, 0) == -3 && used == 8, "bits past the limit");
        FK_CHECK(decode_bytes(max_bits, sizeof(max_bits), 0, 0, UINT64_MAX, &used, 0) == -3 && used == 8, "max bits with no body");
        FK_CHECK(decode_bytes(two_empty, sizeof(two_empty), 0, 0, UINT64_MAX, NULL, 0) == -3, "empty key twice");
        FK_CHECK(decode_bytes(trailing, sizeof(trailing), 0, 0, UINT64_MAX, &used, 0) == 0 && used == 4, "consumes only its record");
    }
    for (i = 0; i < 20000; i++) {
        fk_rng_t r = fk_stream("random records");
        r.s += i * 0x9E3779B97F4A7C15ULL;
        size_t n = fk_below(&r, sizeof(rec));
        fk_bytes(&r, rec, n);
        if (n >= 4) {
            rec[0] &= 7;
            rec[1] = rec[2] = rec[3] = 0;
        }
        if (n >= 8) {
            rec[4] &= 31;
            rec[5] = rec[6] = rec[7] = 0;
        }
        decode_bytes(rec, n, (int)(i & 1), (i & 1) ? 1 : 8, UINT64_MAX, NULL, UINT32_MAX);
    }
    free(b.p);
    dyn_patricia_free(t);
}

static void unhex(const char* h, uint8_t* out, size_t* n)
{
    size_t i;
    for (i = 0; h[2 * i]; i++) {
        unsigned x = 0;
        sscanf(h + 2 * i, "%2x", &x);
        out[i] = (uint8_t)x;
    }
    *n = i;
}

static void test_golden(void)
{
    static const char* string_keys = "0a0000000000000008000000611000000061621800000061626308000000623000000068c3a96c6c6f100000006b00180000006b006b180100007368617265642f7072656669782f6c6f6e6765722f7468616e2f7369787465656e2f31180100007368617265642f7072656669782f6c6f6e6765722f7468616e2f7369787465656e2f32";
    static const char* cidr_keys = "08000000080000000410000000040a18000000040a0114000000040a102100000004c0a801002800000004c0a801070800000006290000000620010db800";
    const char* both[2];
    static const uint32_t counts[2] = { 10, 8 };
    unsigned g;
    fk_case = "binding records";
    both[0] = string_keys;
    both[1] = cidr_keys;
    for (g = 0; g < 2; g++) {
        uint8_t rec[256];
        size_t n, used = 0;
        unhex(both[g], rec, &n);
        FK_CHECK(decode_bytes(rec, n, 0, 0, UINT64_MAX, &used, counts[g]) == 0 && used == n, "golden %u", g);
        {
            dyn_patricia_t* t = dyn_patricia_new(NULL);
            fz_src s;
            dyn_ds_source src = fz_source(&s, rec, n, UINT64_MAX);
            FK_CHECK(dyn_patricia_decode(t, &src, 0) == 0, "decode");
            if (g == 0) {
                FK_CHECK(dyn_patricia_has_prefix_bytes(t, (const uint8_t*)"sha", 3) && !dyn_patricia_has_prefix_bytes(t, (const uint8_t*)"shb", 3), "has_prefix");
                FK_CHECK(dyn_patricia_get_bytes(t, (const uint8_t*)"k\0k", 3) && dyn_patricia_get_bytes(t, NULL, 0) && !dyn_patricia_get_bytes(t, (const uint8_t*)"c", 1), "string keys");
                FK_CHECK(dyn_patricia_count_prefix_bytes(t, (const uint8_t*)"shared/prefix/longer/than/sixteen/", 34) == 2 && dyn_patricia_count_prefix_bytes(t, (const uint8_t*)"a", 1) == 3, "count_prefix");
            } else {
                static const uint8_t ip[5] = { 4, 10, 17, 2, 3 };
                uint32_t m = 0;
                FK_CHECK(dyn_patricia_longest_prefix(t, ip, 40, &m) && m == 20, "10.17.2.3 matches 10.16.0.0/12, got %u", m);
            }
            dyn_patricia_free(t);
        }
    }
}

typedef struct {
    size_t n;
    size_t pad;
} szhdr;

static size_t sz_live;

static void* sz_malloc(size_t n)
{
    szhdr* h = (szhdr*)malloc(sizeof(szhdr) + n);
    if (!h)
        return NULL;
    h->n = n;
    sz_live += n;
    return h + 1;
}

static void sz_free(void* p)
{
    if (p) {
        sz_live -= ((szhdr*)p - 1)->n;
        free((szhdr*)p - 1);
    }
}

static void* sz_realloc(void* p, size_t n)
{
    void* q = sz_malloc(n);
    if (q && p) {
        size_t old = ((szhdr*)p - 1)->n;
        memcpy(q, p, old < n ? old : n);
        sz_free(p);
    }
    return q;
}

static void test_mem(void)
{
    static const uint32_t ns[] = { 0, 1, 8, 9, 600, 1023, 1024, 1025, 3000 };
    unsigned i;
    fk_case = "mem";
    dyn_ds_set_allocator(sz_malloc, sz_realloc, sz_free);
    for (i = 0; i < 2 * sizeof(ns) / sizeof(ns[0]); i++) {
        dyn_patricia_t* t = build_as(&U64OPS, ns[i / 2], (int)(i & 1));
        dyn_patricia_t* c;
        uint32_t j;
        FK_CHECK(dyn_patricia_mem(t) == sz_live, "n %u: mem %llu live %zu", ns[i / 2], (unsigned long long)dyn_patricia_mem(t), sz_live);
        for (j = 0; j < ns[i / 2]; j += 3) {
            char s[64];
            int l = snprintf(s, sizeof(s), "a-long-shared-prefix/for/heap/keys/%u", j);
            if (j % 6 == 0)
                dyn_patricia_remove_bytes(t, (const uint8_t*)s, (size_t)l);
        }
        FK_CHECK(dyn_patricia_mem(t) == sz_live && dyn_patricia_check(t) == 0, "n %u after removes", ns[i / 2]);
        c = dyn_patricia_clone(t);
        FK_CHECK(dyn_patricia_mem(t) + dyn_patricia_mem(c) <= sz_live && sz_live - dyn_patricia_mem(t) - dyn_patricia_mem(c) < 4096 && same_trie(c, t), "n %u clone mem %llu %llu live %zu",
            ns[i / 2], (unsigned long long)dyn_patricia_mem(t), (unsigned long long)dyn_patricia_mem(c), sz_live);
        for (j = 0; j < 2200; j++) {
            uint64_t v = j;
            char s[32];
            int l = snprintf(s, sizeof(s), "grow-%u", j);
            FK_CHECK(dyn_patricia_put_bytes(c, (const uint8_t*)s, (size_t)l, &v) == 1, "grow a clone");
        }
        FK_CHECK(dyn_patricia_check(c) == 0, "grown clone of %u", ns[i / 2]);
        dyn_patricia_clear(t);
        FK_CHECK(dyn_patricia_size(t) == 0 && dyn_patricia_check(t) == 0, "cleared");
        {
            uint64_t v = 1;
            FK_CHECK(dyn_patricia_put_bytes(t, (const uint8_t*)"x", 1, &v) == 1 && dyn_patricia_size(t) == 1, "reuse after clear");
        }
        dyn_patricia_free(c);
        dyn_patricia_free(t);
        FK_CHECK(sz_live == 0, "n %u leaves %zu bytes", ns[i / 2], sz_live);
    }
    dyn_ds_set_allocator(NULL, NULL, NULL);
}

static int eq_mod(const void* a, const void* b, void* ud)
{
    uint64_t x, y;
    (void)ud;
    memcpy(&x, a, 8);
    memcpy(&y, b, 8);
    return x % 10 == y % 10;
}

static int cmp_mod(const void* a, const void* b, void* ud)
{
    return !eq_mod(a, b, ud);
}

static void poison_release(void* e, void* ud)
{
    (void)ud;
    memset(e, 0xDD, 8);
}

static void test_self_put(void)
{
    dyn_ds_ops ops = U64OPS;
    dyn_patricia_t* t;
    uint64_t v = 41, got = 0;
    fk_case = "self put";
    ops.release = poison_release;
    t = dyn_patricia_new(&ops);
    dyn_patricia_put_bytes(t, (const uint8_t*)"k", 1, &v);
    FK_CHECK(dyn_patricia_put_bytes(t, (const uint8_t*)"k", 1, dyn_patricia_get_bytes(t, (const uint8_t*)"k", 1)) == 0, "replace with its own cell");
    memcpy(&got, dyn_patricia_get_bytes(t, (const uint8_t*)"k", 1), 8);
    FK_CHECK(got == 41, "its own cell is not released first: %llu", (unsigned long long)got);
    v = 7;
    dyn_patricia_put_bytes(t, (const uint8_t*)"k", 1, &v);
    memcpy(&got, dyn_patricia_get_bytes(t, (const uint8_t*)"k", 1), 8);
    FK_CHECK(got == 7, "replace still releases and copies");
    dyn_patricia_free(t);
}

static void test_limits(void)
{
    dyn_patricia_t* t = dyn_patricia_new(&U64OPS);
    dyn_patricia_cursor cur;
    uint8_t k[8] = { 0 };
    uint64_t v = 7, w = 17;
    size_t matched = 99;
    fz_buf b = { 0 };
    dyn_ds_sink sink = { &b, fz_put };
    unsigned h;
    memset(&cur, 0, sizeof(cur));
    fk_case = "limits";
    FK_CHECK(dyn_patricia_put(t, NULL, 0, &v) == 1 && dyn_patricia_put(t, NULL, 0, &v) == 0, "empty NULL key");
    FK_CHECK(dyn_patricia_get(t, NULL, 0) && dyn_patricia_longest_prefix(t, NULL, 0, NULL) && dyn_patricia_count_prefix(t, NULL, 0) == 1, "empty key reads");
    FK_CHECK(dyn_patricia_put_cursor(t, &cur, NULL, 0, &v) == 0 && dyn_patricia_check(t) == 0, "empty key cursor");
    FK_CHECK(dyn_patricia_put(t, k, DYN_PATRICIA_MAX_BITS + 1u, &v) == -2 && dyn_patricia_put_cursor(t, &cur, k, UINT32_MAX, &v) == -2, "over bits");
    FK_CHECK(dyn_patricia_put_bytes(t, k, (size_t)DYN_PATRICIA_MAX_BYTES + 1, &v) == -2 && dyn_patricia_put_bytes(t, k, ((size_t)1 << 29), &v) == -2, "over bytes put");
    FK_CHECK(!dyn_patricia_get_bytes(t, k, (size_t)DYN_PATRICIA_MAX_BYTES + 1) && !dyn_patricia_get_bytes(t, k, (size_t)1 << 32) && !dyn_patricia_remove_bytes(t, k, (size_t)1 << 32) && !dyn_patricia_count_prefix_bytes(t, k, (size_t)1 << 32) && !dyn_patricia_walk_bytes(t, k, (size_t)1 << 32, fz_visit, NULL), "over bytes reads");
    FK_CHECK(dyn_patricia_longest_prefix_bytes(t, k, (size_t)1 << 32, &matched) && matched == 0, "over bytes longest prefix");
    FK_CHECK(dyn_patricia_size(t) == 1 && dyn_patricia_check(t) == 0, "unchanged by refusals");
    FK_CHECK(dyn_patricia_remove(t, NULL, 0) == 1 && dyn_patricia_size(t) == 0 && !dyn_patricia_get(t, NULL, 0) && !dyn_patricia_count_prefix(t, NULL, 0), "remove the empty key");
    for (h = 0; h < 3; h++) {
        dyn_ds_ops ops = U64OPS;
        dyn_patricia_t *a, *c;
        ops.eq = h == 0 ? eq_mod : NULL;
        ops.cmp = h == 1 ? cmp_mod : NULL;
        a = dyn_patricia_new(&ops);
        c = dyn_patricia_new(&ops);
        FK_CHECK(dyn_patricia_equal(a, c), "empty tries are equal");
        dyn_patricia_put_bytes(a, (const uint8_t*)"k", 1, &v);
        dyn_patricia_put_bytes(c, (const uint8_t*)"k", 1, &w);
        FK_CHECK(dyn_patricia_equal(a, c) == (h < 2), "values compare through hook %u", h);
        dyn_patricia_remove_bytes(c, (const uint8_t*)"k", 1);
        dyn_patricia_put_bytes(c, (const uint8_t*)"j", 1, &v);
        FK_CHECK(!dyn_patricia_equal(a, c), "same size, different key");
        dyn_patricia_free(a);
        dyn_patricia_free(c);
    }
    {
        dyn_patricia_t* none = dyn_patricia_new(NULL);
        FK_CHECK(!dyn_patricia_equal(none, t) && dyn_patricia_put_bytes(none, (const uint8_t*)"k", 1, NULL) == 1, "set mode and value sizes");
        dyn_patricia_free(none);
    }
    {
        dyn_ds_ops ops = U64OPS;
        dyn_patricia_t* m;
        fz_src s;
        dyn_ds_source src;
        static const uint8_t one[] = { 1, 0, 0, 0, 8, 0, 0, 0, 'a' };
        ops.release = fz_drop_ref;
        m = dyn_patricia_new(&ops);
        FK_CHECK(dyn_patricia_clone(m) == NULL, "release without copy cannot clone");
        FK_CHECK(dyn_patricia_encode(m, &sink, 1) == -4 && b.n == 0, "managed values are not encoded");
        src = fz_source(&s, one, sizeof(one), UINT64_MAX);
        FK_CHECK(dyn_patricia_decode(m, &src, 1) == -4 && s.i == 0, "managed values are not decoded");
        dyn_patricia_free(m);
        src = fz_source(&s, one, sizeof(one), UINT64_MAX);
        dyn_patricia_put_bytes(t, (const uint8_t*)"z", 1, &v);
        FK_CHECK(dyn_patricia_decode(t, &src, 0) == -4 && dyn_patricia_size(t) == 1 && s.i == 0, "decode needs an empty trie");
    }
    {
        dyn_patricia_t* a = dyn_patricia_new(&U64OPS);
        dyn_patricia_t* c = dyn_patricia_new(&U64OPS);
        dyn_patricia_cursor shared;
        uint32_t i;
        memset(&shared, 0, sizeof(shared));
        for (i = 0; i < 400; i++) {
            char s[16];
            int l = snprintf(s, sizeof(s), "p/%05u", i);
            uint64_t x = i;
            FK_CHECK(dyn_patricia_put_cursor(i & 1 ? a : c, &shared, (const uint8_t*)s, (uint32_t)l * 8, &x) == 1, "one cursor, two tries");
        }
        FK_CHECK(dyn_patricia_size(a) == 200 && dyn_patricia_size(c) == 200 && !dyn_patricia_check(a) && !dyn_patricia_check(c), "shared cursor");
        dyn_patricia_clear(a);
        {
            uint64_t x = 1;
            FK_CHECK(dyn_patricia_put_cursor(a, &shared, (const uint8_t*)"p/00399", 56, &x) == 1 && !dyn_patricia_check(a), "cursor after clear");
        }
        dyn_patricia_cursor_free(&shared);
        dyn_patricia_free(a);
        dyn_patricia_free(c);
    }
    dyn_patricia_cursor_free(&cur);
    dyn_patricia_free(t);
    free(b.p);
}

static void test_huge(void)
{
    size_t n = DYN_PATRICIA_MAX_BYTES;
    uint8_t* k = (uint8_t*)calloc(1, n);
    dyn_patricia_t* t = dyn_patricia_new(NULL);
    fk_case = "512 MiB keys";
    if (!k) {
        printf("SKIP huge: no memory\n");
        dyn_patricia_free(t);
        return;
    }
    alarm(120);
    FK_CHECK(dyn_patricia_put_bytes(t, k, n, NULL) == 1 && dyn_patricia_put_bytes(t, k, n, NULL) == 0, "max key twice");
    FK_CHECK(dyn_patricia_get_bytes(t, k, n) && dyn_patricia_longest_prefix(t, k, DYN_PATRICIA_MAX_BITS, NULL), "max key reads");
    k[n - 1] = 1;
    FK_CHECK(dyn_patricia_put_bytes(t, k, n, NULL) == 1 && dyn_patricia_size(t) == 2 && dyn_patricia_check(t) == 0, "differs in the last bit");
    FK_CHECK(dyn_patricia_remove_bytes(t, k, n) == 1, "remove");
    dyn_patricia_free(t);
    free(k);
    alarm(0);
    printf("huge keys ok\n");
}

int main(int argc, char** argv)
{
    static uint8_t buf[1024];
    int i, mode;
    uint32_t it, iters;
    fk_init("test_ds_radix");
    fk_case = "seeds";
    for (i = 1; i < argc; i++) {
        size_t n = load_file(argv[i], buf, sizeof(buf));
        FK_CHECK(n > 1, "seed %s", argv[i]);
        LLVMFuzzerTestOneInput(buf, n);
    }
    iters = fk_iters(6000);
    for (it = 0; it < iters; it++) {
        fk_rng_t r = fk_stream("random ops");
        size_t n;
        r.s += it * 0x9E3779B97F4A7C15ULL;
        n = 2 + fk_below(&r, 200);
        fk_bytes(&r, buf, n);
        if (it % 4 == 0)
            buf[2] = 7;
        LLVMFuzzerTestOneInput(buf, n);
    }
    hook();
    test_deep(0, 7, 1, "deep all");
    test_deep(1, 7, 1, "deep cursor");
    test_deep(0, 1, 1, "deep chain");
    test_deep(0, 6, 1, "deep combs");
    test_deep(1, 7, 0, "deep uncounted");
    for (mode = 0; mode < 6; mode++)
        test_oom_put(mode % 3, mode < 3);
    test_oom_bulk();
    test_hostile();
    test_golden();
    test_limits();
    test_self_put();
    unhook();
    test_stack_bound(0);
    test_stack_bound(1);
    test_mem();
    if (getenv("DS_RADIX_HUGE"))
        test_huge();
    else
        printf("note: the 512 MiB key case runs with DS_RADIX_HUGE=1 only\n");
    return fk_done("test_ds_radix");
}
