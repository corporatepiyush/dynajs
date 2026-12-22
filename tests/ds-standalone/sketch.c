#include "sa_buf.h"
#include "ds-hyperloglog.h"
#include <math.h>

#define NK 6000u
static char kb[NK][16];
static uint32_t kl[NK];
static uint8_t kbuf[NK * 16];
static uint32_t koff[NK + 1];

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
        double t, th = 0, thc = 0;
        size_t hb = 0;
        char tmp[24];
        for (i = 0; i < n; i++)
            dyn_ds_keybuf_push(&k, tmp, (size_t)snprintf(tmp, sizeof tmp, "user:%u", i * 2654435761u));
        sa_peak_bytes = sa_live_bytes;
        for (rep = 0; rep < reps; rep++) {
            dyn_hll_t* hl = dyn_hll_new_seeded(14, rep);
            t = sa_now_ns(); dyn_hll_add_many(hl, k.buf, k.off, k.n); th += sa_now_ns() - t;
            t = sa_now_ns(); dyn_hll_clear(hl); dyn_hll_add_many(hl, k.buf, k.off, 1); dyn_hll_count(hl); thc += sa_now_ns() - t;
            hb = dyn_hll_bytes(hl);
            dyn_hll_free(hl);
        }
        sa_load_row("hll.add", n, th, (uint64_t)reps * n, hb);
        sa_load_row("hll.count", n, thc, (uint64_t)reps, hb);
        SA_OK(sa_live_allocs == 2, "load: no growth (only the key list is live)");
        dyn_ds_keybuf_free(&k);
    }
}

int main(int argc, char** argv)
{
    static const char* names[] = { "hll", "keybuf" };
    sa_hook();
    hll_model();
    keybuf_model();
    for (g_op = 0; g_op < 2; g_op++)
        oom_all(names[g_op]);
    if (argc > 1 && !strcmp(argv[1], "load"))
        load();
    return sa_finish("ds-standalone sketch");
}
