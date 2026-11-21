#include "sa_buf.h"
#include "ds-bloom-filter.h"
#include "ds-cuckoo-filter.h"
#include "ds-count-min-sketch.h"
#include "ds-hyperloglog.h"
#include <math.h>

#define NK 6000u
static char kb[NK][16];
static uint32_t kl[NK];
static uint8_t kbuf[NK * 16];
static uint32_t koff[NK + 1];
static uint8_t has[NK];
static uint64_t cnt[NK], got[NK];

static void mkkeys(uint32_t salt)
{
    uint32_t i, at = 0;
    for (i = 0; i < NK; i++) {
        kl[i] = (uint32_t)snprintf(kb[i], sizeof kb[i], "k%u.%u", salt, i);
        koff[i] = at;
        memcpy(kbuf + at, kb[i], kl[i]);
        at += kl[i];
    }
    koff[NK] = at;
}

static void roundtrip_buf(sa_buf* b)
{
    free(b->p);
    memset(b, 0, sizeof(*b));
}

static void bloom_model(void)
{
    dyn_bloom_t a, b, c, d;
    sa_buf buf = { 0 };
    dyn_ds_sink sk = sa_sink_mk(&buf);
    dyn_ds_source src;
    uint32_t i, fn = 0, fp = 0;
    double th;
    mkkeys(1);
    SA_OK(dyn_bloom_init(&a, 0, 3, DYN_BLOOM_HASH_XXH, 1) < 0 && dyn_bloom_init(&a, DYN_BLOOM_MAX_BITS + 1, 3, 1, 1) < 0
            && dyn_bloom_init(&a, 64, 0, 1, 1) < 0 && dyn_bloom_init(&a, 64, 33, 1, 1) < 0 && dyn_bloom_init(&a, 64, 3, 2, 1) < 0,
        "bloom init refuses bad sizes");
    SA_OK(dyn_bloom_init(&a, 57511, 7, DYN_BLOOM_HASH_XXH, 42) == 0 && dyn_bloom_init(&b, 57511, 7, DYN_BLOOM_HASH_XXH, 42) == 0, "bloom init");
    for (i = 0; i < NK / 2; i++)
        dyn_bloom_add(&a, kb[i], kl[i]);
    dyn_bloom_add_many(&b, kbuf, koff, NK / 2);
    SA_OK(dyn_bloom_equals(&a, &b), "bloom add_many == add");
    dyn_bloom_has_many(&a, kbuf, koff, NK, has);
    for (i = 0; i < NK; i++) {
        SA_OK(has[i] == dyn_bloom_may_contain(&a, kb[i], kl[i]), "bloom has_many == may_contain");
        if (i < NK / 2)
            fn += !has[i];
        else
            fp += has[i];
    }
    th = pow(1 - exp(-7.0 * (NK / 2) / 57511.0), 7);
    SA_OK(fn == 0, "bloom: no false negatives");
    SA_OK((double)fp / (NK / 2) < th * 2 + 0.003, "bloom fp near theory");
    SA_OK(dyn_bloom_init(&c, 57511, 7, DYN_BLOOM_HASH_XXH, 42) == 0, "bloom c");
    dyn_bloom_add_many(&c, kbuf, koff + NK / 2, NK / 2);
    SA_OK(dyn_bloom_merge(&b, &c) == 0, "bloom merge");
    dyn_bloom_has_many(&b, kbuf, koff, NK, has);
    for (i = 0; i < NK; i++)
        SA_OK(has[i], "bloom merge keeps both halves");
    c.seed = 43;
    SA_OK(dyn_bloom_merge(&b, &c) == -2 && !dyn_bloom_equals(&b, &c), "bloom merge seed mismatch");
    c.seed = 42;
    c.k = 6;
    SA_OK(dyn_bloom_merge(&b, &c) == -1, "bloom merge hashes mismatch");
    c.k = 7;
    SA_OK(dyn_bloom_encode(&b, &sk) == 0, "bloom encode");
    src = sa_src_mk(&buf);
    SA_OK(dyn_bloom_decode(&d, &src) == 0 && dyn_bloom_equals(&d, &b) && src.left(src.ud) == 0, "bloom decode equals");
    dyn_bloom_free(&d);
    for (i = 0; i + 1 < buf.n; i += 1 + i / 8) {
        size_t keep = buf.n;
        buf.n = i;
        src = sa_src_mk(&buf);
        SA_OK(dyn_bloom_decode(&d, &src) == -1 && !d.words, "bloom decode of a prefix fails clean");
        buf.n = keep;
    }
    src = sa_src_mk(&buf);
    buf.budget = 100;
    SA_OK(dyn_bloom_decode(&d, &src) == -1, "bloom decode over budget");
    SA_OK(dyn_bloom_clone(&d, &b) == 0 && dyn_bloom_equals(&d, &b) && d.words != b.words, "bloom clone");
    {
        uint32_t idx[64], n2 = dyn_bloom_copy_into(&d, 0, &(dyn_tview_t){ (uint8_t*)idx, 64, DYN_ELEM_U32 }), j, bad = 0;
        uint64_t pc = dyn_bloom_popcount(&d), seen = 0;
        for (j = 0; j < n2; j++)
            bad += !(d.words[idx[j] >> 6] >> (idx[j] & 63) & 1) || (j && idx[j] <= idx[j - 1]);
        SA_OK(n2 == 64 && !bad && pc > 64, "bloom copy_into ascending set bits");
        for (j = 0; j < d.nwords; j++)
            seen += (uint64_t)__builtin_popcountll(d.words[j]);
        SA_OK(seen == pc && dyn_bloom_copy_into(&d, pc - 3, &(dyn_tview_t){ (uint8_t*)idx, 64, DYN_ELEM_U32 }) == 3, "bloom copy_into start");
    }
    dyn_bloom_clear(&d);
    SA_OK(dyn_bloom_popcount(&d) == 0 && dyn_bloom_bytes(&d) == sizeof(dyn_bloom_t) + (uint64_t)d.nwords * 8, "bloom clear and bytes");
    dyn_bloom_free(&a);
    dyn_bloom_free(&b);
    dyn_bloom_free(&c);
    dyn_bloom_free(&d);
    roundtrip_buf(&buf);
    {
        static const uint8_t legacy[] = { 0x40, 0, 0, 0, 3, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0x80 };
        buf.p = (uint8_t*)malloc(sizeof legacy);
        memcpy(buf.p, legacy, sizeof legacy);
        buf.n = buf.cap = sizeof legacy;
        src = sa_src_mk(&buf);
        SA_OK(dyn_bloom_decode(&d, &src) == 0 && d.hash == DYN_BLOOM_HASH_LEGACY && d.nbits == 64 && d.words[0] == (1ull | 1ull << 63),
            "a pre-seed raw bloom record decodes with the legacy hash");
        dyn_bloom_free(&d);
        roundtrip_buf(&buf);
    }
}

static void cms_model(void)
{
    dyn_cms_t *a = dyn_cms_new_seeded(256, 4, 7), *b = dyn_cms_new_seeded(256, 4, 7), *c, *d = NULL;
    sa_buf buf = { 0 };
    dyn_ds_sink sk = sa_sink_mk(&buf);
    dyn_ds_source src;
    uint32_t i, over = 0;
    uint64_t total = 0;
    mkkeys(2);
    SA_OK(!dyn_cms_new(0, 1) && !dyn_cms_new(1, 65) && !dyn_cms_new(1u << 23, 3) && dyn_cms_seed(a) == 7, "cms new refuses bad shapes");
    for (i = 0; i < NK; i++) {
        cnt[i] = 1 + sa_rand() % 50;
        total += cnt[i];
        dyn_cms_add(a, kb[i], kl[i], cnt[i]);
    }
    dyn_cms_add_many(b, kbuf, koff, cnt, NK);
    SA_OK(dyn_cms_equals(a, b) && dyn_cms_total(a) == total, "cms add_many == add");
    dyn_cms_count_many(a, kbuf, koff, NK, got);
    for (i = 0; i < NK; i++) {
        SA_OK(got[i] == dyn_cms_count(a, kb[i], kl[i]) && got[i] >= cnt[i], "cms count_many, never under");
        over += got[i] - cnt[i] > (uint64_t)(2.7182818 * (double)total / 256);
    }
    SA_OK(over <= NK / 20, "cms error bound e*N/w for most keys");
    c = dyn_cms_clone(a);
    SA_OK(c && dyn_cms_merge(c, b) == 0 && dyn_cms_total(c) == 2 * total, "cms merge");
    for (i = 0; i < NK; i++)
        SA_OK(dyn_cms_count(c, kb[i], kl[i]) >= 2 * cnt[i], "cms merge sums");
    dyn_cms_free(b);
    b = dyn_cms_new_seeded(256, 4, 8);
    SA_OK(dyn_cms_merge(c, b) == -2 && !dyn_cms_equals(a, b), "cms seed mismatch");
    dyn_cms_free(b);
    b = dyn_cms_new_seeded(255, 4, 7);
    SA_OK(dyn_cms_merge(c, b) == -1, "cms shape mismatch");
    dyn_cms_add(b, "x", 1, UINT64_MAX);
    dyn_cms_add(b, "x", 1, 5);
    SA_OK(dyn_cms_count(b, "x", 1) == UINT64_MAX && dyn_cms_total(b) == UINT64_MAX, "cms saturates");
    SA_OK(dyn_cms_encode(a, &sk) == 0, "cms encode");
    src = sa_src_mk(&buf);
    SA_OK(dyn_cms_decode(&d, &src) == 0 && dyn_cms_equals(d, a), "cms decode equals");
    dyn_cms_free(d);
    for (i = 0; i + 1 < buf.n; i += 1 + i / 8) {
        size_t keep = buf.n;
        buf.n = i;
        src = sa_src_mk(&buf);
        SA_OK(dyn_cms_decode(&d, &src) == -1 && !d, "cms decode of a prefix fails clean");
        buf.n = keep;
    }
    dyn_cms_clear(c);
    SA_OK(dyn_cms_total(c) == 0 && dyn_cms_count(c, kb[0], kl[0]) == 0 && dyn_cms_bytes(c) == 32 + 256 * 4 * 8, "cms clear, bytes");
    dyn_cms_free(a);
    dyn_cms_free(b);
    dyn_cms_free(c);
    roundtrip_buf(&buf);
}

static uint8_t hll_rank(uint64_t h, uint32_t p)
{
    uint8_t r = 1;
    uint64_t w = h << p;
    while (r <= 64 - p && !(w >> 63)) {
        r++;
        w <<= 1;
    }
    return r;
}

static void hll_model(void)
{
    static uint8_t ref[1 << 12], regs[1 << 12];
    uint32_t p, i;
    sa_buf buf = { 0 };
    dyn_ds_sink sk = sa_sink_mk(&buf);
    dyn_ds_source src;
    SA_OK(!dyn_hll_new(3) && !dyn_hll_new(19), "hll precision bounds");
    for (p = 4; p <= 12; p += 4) {
        dyn_hll_t *h = dyn_hll_new_seeded(p, 99 + p), *g = dyn_hll_new_seeded(p, 99 + p), *d = NULL;
        double e, m = (double)(1u << p);
        mkkeys(p);
        memset(ref, 0, sizeof ref);
        for (i = 0; i < NK; i++) {
            uint64_t hv = dyn_ds_xxh64(kb[i], kl[i], 99 + p);
            uint32_t idx = (uint32_t)(hv >> (64 - p));
            uint8_t r = hll_rank(hv, p);
            if (r > ref[idx])
                ref[idx] = r;
            dyn_hll_add(h, kb[i], kl[i]);
        }
        dyn_hll_add_many(g, kbuf, koff, NK);
        SA_OK(dyn_hll_copy_into(h, 0, &(dyn_tview_t){ regs, sizeof regs, DYN_ELEM_U8 }) == (1u << p), "hll copy_into all registers");
        SA_OK(!memcmp(regs, ref, 1u << p) && dyn_hll_equals(h, g), "hll registers equal the reference model; add_many == add");
        e = dyn_hll_count(h);
        SA_OK(fabs(e - NK) / NK < 4 * 1.04 / sqrt(m), "hll estimate within 4 se");
        SA_OK(dyn_hll_encode(h, &sk) == 0, "hll encode");
        src = sa_src_mk(&buf);
        SA_OK(dyn_hll_decode(&d, &src) == 0 && dyn_hll_equals(d, h) && dyn_hll_count(d) == e, "hll decode equals, same estimate");
        dyn_hll_free(d);
        for (i = 0; i + 1 < buf.n; i += 1 + i / 4) {
            size_t keep = buf.n;
            buf.n = i;
            src = sa_src_mk(&buf);
            SA_OK(dyn_hll_decode(&d, &src) == -1 && !d, "hll decode of a prefix fails clean");
            buf.n = keep;
        }
        roundtrip_buf(&buf);
        sk = sa_sink_mk(&buf);
        dyn_hll_free(g);
        g = dyn_hll_new_seeded(p, 1);
        SA_OK(dyn_hll_merge(h, g) == -2, "hll seed mismatch");
        dyn_hll_free(g);
        g = dyn_hll_clone(h);
        dyn_hll_clear(h);
        SA_OK(dyn_hll_count(h) == 0 && dyn_hll_merge(h, g) == 0 && dyn_hll_count(h) == e, "hll clear, merge restores");
        dyn_hll_free(h);
        dyn_hll_free(g);
    }
    {
        dyn_hll_t* h = dyn_hll_new_seeded(14, 5);
        double m = 16384, se = 1.04 / 128, f;
        for (f = 0.25; f <= 8; f *= 2) {
            uint64_t n2 = (uint64_t)(f * m * 1.25), j, s = 0;
            dyn_hll_clear(h);
            for (j = 0; j < n2; j++)
                dyn_hll_add_hash(h, dyn_ds_xxh64(&j, sizeof j, 1234 + (uint64_t)(f * 8)));
            SA_OK(fabs(dyn_hll_count(h) - (double)n2) / (double)n2 < 4 * se, "hll p14 within 4 se across the range");
            (void)s;
        }
        dyn_hll_free(h);
    }
}

static void cuckoo_model(void)
{
    dyn_cuckoo_t c, d;
    sa_buf buf = { 0 };
    dyn_ds_sink sk = sa_sink_mk(&buf);
    dyn_ds_source src;
    uint32_t i, added, del;
    mkkeys(3);
    SA_OK(dyn_cuckoo_init_seeded(&c, 3, 1) < 0 && dyn_cuckoo_init_seeded(&c, 0, 1) < 0 && dyn_cuckoo_buckets_for(1) == 1
            && dyn_cuckoo_buckets_for(DYN_CUCKOO_MAX_CAPACITY) == 1u << 25,
        "cuckoo sizes");
    SA_OK(dyn_cuckoo_init_seeded(&c, dyn_cuckoo_buckets_for(NK / 2), 77) == 0, "cuckoo init");
    added = dyn_cuckoo_add_many(&c, kbuf, koff, NK);
    SA_OK(added >= NK / 2 && added < NK && c.count == added && c.has_victim, "cuckoo fills, then stops at the first full insert");
    dyn_cuckoo_has_many(&c, kbuf, koff, added, has);
    for (i = 0; i < added; i++)
        SA_OK(has[i], "cuckoo: no false negatives when full");
    SA_OK(dyn_cuckoo_clone(&d, &c) == 0 && dyn_cuckoo_equals(&d, &c), "cuckoo clone");
    {
        uint32_t ii;
        uint16_t fp;
        dyn_cuckoo_hash(&c, "absent-key", 10, &ii, &fp);
        SA_OK(!dyn_cuckoo_insert(&c, ii, fp) && dyn_cuckoo_equals(&d, &c), "full insert changes nothing");
    }
    SA_OK(dyn_cuckoo_encode(&c, &sk) == 0, "cuckoo encode");
    dyn_cuckoo_free(&d);
    src = sa_src_mk(&buf);
    SA_OK(dyn_cuckoo_decode(&d, &src) == 0 && dyn_cuckoo_equals(&d, &c), "cuckoo decode equals");
    dyn_cuckoo_free(&d);
    for (i = 0; i + 1 < buf.n; i += 1 + i / 2) {
        size_t keep = buf.n;
        buf.n = i;
        src = sa_src_mk(&buf);
        SA_OK(dyn_cuckoo_decode(&d, &src) == -1 && !d.t, "cuckoo decode of a prefix fails clean");
        buf.n = keep;
    }
    del = dyn_cuckoo_delete_many(&c, kbuf, koff, added);
    SA_OK(del == added && c.count == 0 && !c.has_victim, "cuckoo deletes every added key");
    for (i = 0; i < c.nb * DYN_CUCKOO_SLOTS; i++)
        SA_OK(c.t[i] == 0, "cuckoo slots empty after deletes");
    SA_OK(dyn_cuckoo_delete_many(&c, kbuf, koff, 5) == 0, "deleting absent keys removes nothing");
    SA_OK(dyn_cuckoo_bytes(&c) == sizeof(dyn_cuckoo_t) + (uint64_t)c.nb * 8, "cuckoo bytes");
    dyn_cuckoo_free(&c);
    roundtrip_buf(&buf);
}

static void keybuf_model(void)
{
    static const int64_t iv[] = { 0, -1, 1, INT64_MIN, INT64_MAX, -128, 4294967295LL, -2147483648LL };
    static const uint64_t uv[] = { 0, UINT64_MAX, 10, 1844674407370955161ULL };
    dyn_ds_keybuf k = { 0 };
    char want[32];
    uint32_t i;
    SA_OK(dyn_ds_keybuf_ints(&k, &(dyn_tview_t){ (uint8_t*)iv, 8, DYN_ELEM_I64 }) == 0 && k.n == 8, "keybuf i64");
    for (i = 0; i < 8; i++) {
        int n = snprintf(want, sizeof want, "%lld", (long long)iv[i]);
        SA_OK(k.off[i + 1] - k.off[i] == (uint32_t)n && !memcmp(k.buf + k.off[i], want, (size_t)n), "keybuf i64 decimal");
    }
    SA_OK(dyn_ds_keybuf_ints(&k, &(dyn_tview_t){ (uint8_t*)uv, 4, DYN_ELEM_U64 }) == 0 && k.n == 12, "keybuf u64 appends");
    for (i = 0; i < 4; i++) {
        int n = snprintf(want, sizeof want, "%llu", (unsigned long long)uv[i]);
        SA_OK(k.off[8 + i + 1] - k.off[8 + i] == (uint32_t)n && !memcmp(k.buf + k.off[8 + i], want, (size_t)n), "keybuf u64 decimal");
    }
    {
        int8_t s8[] = { -128, 127 };
        double f[] = { 0.5 };
        SA_OK(dyn_ds_keybuf_ints(&k, &(dyn_tview_t){ (uint8_t*)s8, 2, DYN_ELEM_I8 }) == 0 && !memcmp(k.buf + k.off[12], "-128127", 7), "keybuf i8");
        SA_OK(dyn_ds_keybuf_ints(&k, &(dyn_tview_t){ (uint8_t*)f, 1, DYN_ELEM_F64 }) == -3, "keybuf refuses floats");
        SA_OK(dyn_ds_keybuf_push(&k, "", 0) == 0 && k.off[k.n] == k.off[k.n - 1], "keybuf empty key");
    }
    dyn_ds_keybuf_free(&k);
}

static int g_op;
static int oom_op(void)
{
    sa_buf buf = { 0 };
    dyn_ds_sink sk = sa_sink_mk(&buf);
    dyn_ds_source src;
    int rc = 0;
    if (g_op == 0) {
        dyn_bloom_t a, b;
        if (dyn_bloom_init(&a, 4096, 3, 1, 1) < 0)
            return -1;
        dyn_bloom_add(&a, "x", 1);
        if (dyn_bloom_clone(&b, &a) < 0) {
            rc = -1;
        } else {
            dyn_bloom_encode(&b, &sk);
            dyn_bloom_free(&b);
            src = sa_src_mk(&buf);
            if (dyn_bloom_decode(&b, &src) < 0)
                rc = -1;
            else
                dyn_bloom_free(&b);
        }
        dyn_bloom_free(&a);
    } else if (g_op == 1) {
        dyn_cms_t *a = dyn_cms_new_seeded(64, 3, 1), *b, *c = NULL;
        if (!a)
            return -1;
        b = dyn_cms_clone(a);
        if (!b)
            rc = -1;
        else {
            dyn_cms_encode(b, &sk);
            src = sa_src_mk(&buf);
            if (dyn_cms_decode(&c, &src) < 0)
                rc = -1;
        }
        dyn_cms_free(a);
        dyn_cms_free(b);
        dyn_cms_free(c);
    } else if (g_op == 2) {
        dyn_hll_t *a = dyn_hll_new_seeded(8, 1), *b, *c = NULL;
        if (!a)
            return -1;
        b = dyn_hll_clone(a);
        if (!b)
            rc = -1;
        else {
            dyn_hll_encode(b, &sk);
            src = sa_src_mk(&buf);
            if (dyn_hll_decode(&c, &src) < 0)
                rc = -1;
        }
        dyn_hll_free(a);
        dyn_hll_free(b);
        dyn_hll_free(c);
    } else if (g_op == 3) {
        dyn_cuckoo_t a, b;
        if (dyn_cuckoo_init_seeded(&a, 16, 1) < 0)
            return -1;
        if (dyn_cuckoo_clone(&b, &a) < 0)
            rc = -1;
        else {
            dyn_cuckoo_encode(&b, &sk);
            dyn_cuckoo_free(&b);
            src = sa_src_mk(&buf);
            if (dyn_cuckoo_decode(&b, &src) < 0)
                rc = -1;
            else
                dyn_cuckoo_free(&b);
        }
        dyn_cuckoo_free(&a);
    } else {
        dyn_ds_keybuf k = { 0 };
        uint32_t i;
        for (i = 0; i < 100 && !rc; i++)
            rc = dyn_ds_keybuf_push(&k, "abcdefgh", 8) ? -1 : 0;
        dyn_ds_keybuf_free(&k);
    }
    free(buf.p);
    return rc;
}

static void oom_all(const char* name)
{
    long total, k, failed = 0;
    sa_fail_at = 0;
    sa_alloc_calls = 0;
    oom_op();
    total = sa_alloc_calls;
    for (k = 1; k <= total; k++) {
        long live = sa_live_allocs;
        sa_alloc_calls = 0;
        sa_fail_at = k;
        failed += oom_op() < 0;
        sa_fail_at = 0;
        SA_OK(sa_live_allocs == live, "oom: allocations leaked");
    }
    SA_OK(failed == total, "oom: every allocation point fails cleanly");
    printf("  oom %s: %ld allocation points, %ld failed cleanly\n", name, total, failed);
}

static void load(void)
{
    size_t s;
    for (s = 0; s < sizeof(sa_sizes) / sizeof(sa_sizes[0]); s++) {
        uint32_t n = sa_sizes[s], i, rep, reps = (1u << 21) / n + 1;
        dyn_ds_keybuf k = { 0 };
        uint8_t* h = (uint8_t*)malloc(n);
        uint64_t* o = (uint64_t*)malloc(sizeof(uint64_t) * n);
        double t, tb = 0, tbh = 0, tc = 0, tch = 0, tm = 0, tmc = 0, th = 0, thc = 0, tser = 0;
        size_t bb = 0, cb = 0, mb = 0, hb = 0;
        char tmp[24];
        for (i = 0; i < n; i++)
            dyn_ds_keybuf_push(&k, tmp, (size_t)snprintf(tmp, sizeof tmp, "user:%u", i * 2654435761u));
        sa_peak_bytes = sa_live_bytes;
        for (rep = 0; rep < reps; rep++) {
            dyn_bloom_t b, b2;
            dyn_cuckoo_t c;
            dyn_cms_t *m = dyn_cms_new_seeded(2048, 5, rep), *m2 = NULL;
            dyn_hll_t* hl = dyn_hll_new_seeded(14, rep);
            sa_buf buf = { 0 };
            dyn_ds_sink sk = sa_sink_mk(&buf);
            dyn_ds_source src;
            dyn_bloom_init(&b, n * 10, 7, DYN_BLOOM_HASH_XXH, rep);
            dyn_cuckoo_init_seeded(&c, dyn_cuckoo_buckets_for(n), rep);
            t = sa_now_ns(); dyn_bloom_add_many(&b, k.buf, k.off, k.n); tb += sa_now_ns() - t;
            t = sa_now_ns(); dyn_bloom_has_many(&b, k.buf, k.off, k.n, h); tbh += sa_now_ns() - t;
            t = sa_now_ns(); dyn_cuckoo_add_many(&c, k.buf, k.off, k.n); tc += sa_now_ns() - t;
            t = sa_now_ns(); dyn_cuckoo_has_many(&c, k.buf, k.off, k.n, h); tch += sa_now_ns() - t;
            t = sa_now_ns(); dyn_cms_add_many(m, k.buf, k.off, NULL, k.n); tm += sa_now_ns() - t;
            t = sa_now_ns(); dyn_cms_count_many(m, k.buf, k.off, k.n, o); tmc += sa_now_ns() - t;
            t = sa_now_ns(); dyn_hll_add_many(hl, k.buf, k.off, k.n); th += sa_now_ns() - t;
            t = sa_now_ns(); dyn_hll_clear(hl); dyn_hll_add_many(hl, k.buf, k.off, 1); dyn_hll_count(hl); thc += sa_now_ns() - t;
            t = sa_now_ns();
            dyn_bloom_encode(&b, &sk);
            dyn_cms_encode(m, &sk);
            src = sa_src_mk(&buf);
            dyn_bloom_decode(&b2, &src);
            dyn_cms_decode(&m2, &src);
            tser += sa_now_ns() - t;
            SA_OK(dyn_bloom_equals(&b, &b2) && dyn_cms_equals(m, m2), "load: round trip");
            bb = dyn_bloom_bytes(&b);
            cb = dyn_cuckoo_bytes(&c);
            mb = dyn_cms_bytes(m);
            hb = dyn_hll_bytes(hl);
            dyn_bloom_free(&b);
            dyn_bloom_free(&b2);
            dyn_cuckoo_free(&c);
            dyn_cms_free(m);
            dyn_cms_free(m2);
            dyn_hll_free(hl);
            free(buf.p);
        }
        sa_load_row("bloom.add", n, tb, (uint64_t)reps * n, bb);
        sa_load_row("bloom.has", n, tbh, (uint64_t)reps * n, bb);
        sa_load_row("cuckoo.add", n, tc, (uint64_t)reps * n, cb);
        sa_load_row("cuckoo.has", n, tch, (uint64_t)reps * n, cb);
        sa_load_row("cms.add", n, tm, (uint64_t)reps * n, mb);
        sa_load_row("cms.count", n, tmc, (uint64_t)reps * n, mb);
        sa_load_row("hll.add", n, th, (uint64_t)reps * n, hb);
        sa_load_row("hll.count", n, thc, (uint64_t)reps, hb);
        sa_load_row("bl+cms.serde", n, tser, (uint64_t)reps * n, bb + mb);
        SA_OK(sa_live_allocs == 2, "load: no growth (only the key list is live)");
        dyn_ds_keybuf_free(&k);
        free(h);
        free(o);
    }
}

int main(int argc, char** argv)
{
    static const char* names[] = { "bloom", "cms", "hll", "cuckoo", "keybuf" };
    sa_hook();
    bloom_model();
    cms_model();
    hll_model();
    cuckoo_model();
    keybuf_model();
    for (g_op = 0; g_op < 5; g_op++)
        oom_all(names[g_op]);
    if (argc > 1 && !strcmp(argv[1], "load"))
        load();
    return sa_finish("ds-standalone sketch");
}
