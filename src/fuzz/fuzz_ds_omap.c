#define OMAP_FAN 4u
#define OMAP_WIN 2u
#define OMAP_LEAF_SET 4u
#define OMAP_LEAF_MAP 4u
#define OMAP_MAX_ITEMS 80u
#include "../core/ds/ds-omap.c"

#include <float.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

#define FZ_U 256u
#define FZ_OPS 40u
#define FZ_BATCH 24u
#define FZ_SERIALS 2048u
#define FZ_MAGIC 0x0DDC0FFEEull

typedef struct {
    const uint8_t* p;
    size_t n, i;
} fz_in;

typedef struct {
    uint8_t* p;
    size_t n, cap;
} fz_out;

typedef struct {
    const uint8_t* p;
    size_t n, r;
    uint64_t budget;
} fz_src;

typedef struct {
    uint8_t has[FZ_U];
    uint16_t val[FZ_U];
    uint32_t count;
} fz_model;

static uint64_t fz_keys[3][FZ_U];
static uint8_t fz_refs[FZ_SERIALS];
static long fz_cells, fz_blocks, fz_calls, fz_fail_at;
static uint32_t fz_serial;
static uint8_t fz_b1[1u << 14], fz_b2[1u << 14];

static void fz_die(const char* why)
{
    fprintf(stderr, "fuzz_ds_omap oracle: %s\n", why);
    abort();
}

static void* fz_realloc(void* ud, void* p, size_t old_n, size_t new_n)
{
    size_t* h = p ? (size_t*)p - 2 : NULL;
    size_t* q;
    (void)ud;
    if (h ? h[0] != old_n : old_n != 0)
        fz_die("allocator old_n differs from the size asked");
    if (!new_n) {
        if (h) {
            fz_blocks--;
            free(h);
        }
        return NULL;
    }
    if (fz_fail_at && ++fz_calls == fz_fail_at)
        return NULL;
    if (new_n > (1u << 20))
        fz_die("allocation past 1 MiB");
    q = (size_t*)malloc(new_n + 2 * sizeof(size_t));
    if (!q)
        return NULL;
    q[0] = new_n;
    if (h) {
        memcpy(q + 2, h + 2, h[0] < new_n ? h[0] : new_n);
        free(h);
    } else {
        fz_blocks++;
    }
    return q + 2;
}

static const dyn_ds_mem fz_mem = { fz_realloc, NULL };

static dyn_cell_t fz_cell(uint32_t serial)
{
    dyn_cell_t c;
    c.w[0] = serial;
    c.w[1] = FZ_MAGIC;
    fz_refs[serial % FZ_SERIALS]++;
    fz_cells++;
    return c;
}

static void fz_release(void* ud, const dyn_cell_t* c)
{
    (void)ud;
    if (c->w[1] != FZ_MAGIC || !fz_refs[c->w[0] % FZ_SERIALS])
        fz_die("released a cell that is not owned");
    fz_refs[c->w[0] % FZ_SERIALS]--;
    fz_cells--;
}

static int fz_cmp0(const void* a, const void* b)
{
    double x, y;
    memcpy(&x, a, 8);
    memcpy(&y, b, 8);
    return x < y ? -1 : x > y;
}

static int fz_cmp1(const void* a, const void* b)
{
    int64_t x, y;
    memcpy(&x, a, 8);
    memcpy(&y, b, 8);
    return x < y ? -1 : x > y;
}

static int fz_cmp2(const void* a, const void* b)
{
    uint64_t x, y;
    memcpy(&x, a, 8);
    memcpy(&y, b, 8);
    return x < y ? -1 : x > y;
}

static void fz_universe(void)
{
    static const double sf[] = { -INFINITY, INFINITY, -DBL_MAX, DBL_MAX, 0.0, -2.5, 2.5, -4.9e-324, 4.9e-324 };
    static const int64_t si[] = { INT64_MIN, INT64_MIN + 1, -1, 0, 1, INT64_MAX - 1, INT64_MAX };
    static const uint64_t su[] = { 0, 1, 2, UINT64_MAX, UINT64_MAX - 1, 0x8000000000000000ull, 0x7FFFFFFFFFFFFFFFull };
    uint32_t i;
    for (i = 0; i < FZ_U; i++) {
        double d = i < 9 ? sf[i] : (double)((int)i - 132) + 0.25;
        int64_t s = i < 7 ? si[i] : 1000 * ((int64_t)i - 131) + 7;
        memcpy(&fz_keys[0][i], &d, 8);
        memcpy(&fz_keys[1][i], &s, 8);
        fz_keys[2][i] = i < 7 ? su[i] : 1000ull * i;
    }
    qsort(fz_keys[0], FZ_U, 8, fz_cmp0);
    qsort(fz_keys[1], FZ_U, 8, fz_cmp1);
    qsort(fz_keys[2], FZ_U, 8, fz_cmp2);
}

static unsigned fz_u8(fz_in* in)
{
    return in->i < in->n ? in->p[in->i++] : 0u;
}

static int fz_put(void* ud, const uint8_t* p, size_t n)
{
    fz_out* o = (fz_out*)ud;
    if (o->n + n > o->cap)
        return -1;
    memcpy(o->p + o->n, p, n);
    o->n += n;
    return 0;
}

static int fz_get(void* ud, uint8_t* p, size_t n)
{
    fz_src* s = (fz_src*)ud;
    if (n > s->n - s->r)
        return -1;
    memcpy(p, s->p + s->r, n);
    s->r += n;
    return 0;
}

static size_t fz_left(void* ud)
{
    fz_src* s = (fz_src*)ud;
    return s->n - s->r;
}

static int fz_charge(void* ud, uint64_t n)
{
    fz_src* s = (fz_src*)ud;
    if (n > s->budget)
        return -1;
    s->budget -= n;
    return 0;
}

static int fz_enc_cell(void* ud, const dyn_cell_t* c, const dyn_ds_sink* s)
{
    uint8_t b[2];
    (void)ud;
    b[0] = (uint8_t)c->w[0];
    b[1] = (uint8_t)(c->w[0] >> 8);
    return s->put(s->ud, b, 2);
}

static int fz_dec_cell(void* ud, dyn_cell_t* out, const dyn_ds_source* s)
{
    uint64_t v;
    (void)ud;
    if (fz_fail_at && ++fz_calls == fz_fail_at)
        return DYN_OMAP_ENOMEM;
    if (dyn_ds_src_le(s, 2, &v))
        return DYN_OMAP_ECORRUPT;
    *out = fz_cell((uint32_t)v);
    return 0;
}

static const dyn_omap_cell_codec fz_codec = { fz_enc_cell, fz_dec_cell, NULL };

static dyn_omap_opts fz_opts(int kind, int vkind)
{
    dyn_omap_opts o;
    memset(&o, 0, sizeof(o));
    o.key = (dyn_omap_key_kind)kind;
    o.val = (dyn_omap_val_kind)vkind;
    o.cell_free = fz_release;
    o.mem = &fz_mem;
    return o;
}

static size_t fz_encode(const dyn_omap_t* t, uint8_t* to)
{
    fz_out o = { to, 0, sizeof(fz_b1) };
    dyn_ds_sink s = { &o, fz_put };
    if (dyn_omap_encode(t, &s, &fz_codec))
        fz_die("encode failed");
    return o.n;
}

static int fz_decode(dyn_omap_t** t, const uint8_t* p, size_t n, int kind, int vkind, size_t* used)
{
    fz_src fs = { p, n, 0, 1u << 16 };
    dyn_ds_source src = { &fs, fz_get, fz_left, fz_charge };
    dyn_omap_opts o = fz_opts(kind, vkind);
    int rc = dyn_omap_decode(t, &src, &o, &fz_codec);
    *used = fs.r;
    return rc;
}

static void fz_decode_mode(const uint8_t* p, size_t n, int kind, int vkind, int fix)
{
    dyn_omap_t* t = NULL;
    size_t used = 0, len = n;
    int rc;
    if (fix) {
        uint32_t count = n ? p[0] % 40u : 0;
        len = 8 + (n ? n - 1 : 0);
        if (len > sizeof(fz_b2))
            len = sizeof(fz_b2);
        fz_b2[0] = 0x4F;
        fz_b2[1] = 1;
        fz_b2[2] = (uint8_t)kind;
        fz_b2[3] = (uint8_t)vkind;
        fz_b2[4] = (uint8_t)count;
        fz_b2[5] = fz_b2[6] = fz_b2[7] = 0;
        if (len > 8)
            memcpy(fz_b2 + 8, p + 1, len - 8);
        p = fz_b2;
    }
    rc = fz_decode(&t, p, len, kind, vkind, &used);
    if (rc) {
        if (t || fz_blocks || fz_cells)
            fz_die("a failed decode left something behind");
        return;
    }
    if (dyn_omap_check(t) || dyn_omap_size(t) > OMAP_MAX_ITEMS)
        fz_die("accepted record gives an invalid tree");
    if (fz_encode(t, fz_b1) != used || memcmp(fz_b1, p, used))
        fz_die("accepted record is not canonical");
    dyn_omap_free(t);
    if (fz_blocks || fz_cells)
        fz_die("decode leak");
}

static uint32_t fz_next(const fz_model* m, uint32_t from)
{
    while (from < FZ_U && !m->has[from])
        from++;
    return from;
}

static int fz_prev(const fz_model* m, int from)
{
    while (from >= 0 && !m->has[from])
        from--;
    return from;
}

static uint32_t fz_below_count(const fz_model* m, uint32_t r)
{
    uint32_t i, c = 0;
    for (i = 0; i < r; i++)
        c += m->has[i];
    return c;
}

static void fz_set(fz_model* m, uint32_t r, uint32_t v)
{
    m->count += !m->has[r];
    m->has[r] = 1;
    m->val[r] = (uint16_t)v;
}

static void fz_unset(fz_model* m, uint32_t r)
{
    m->count -= m->has[r];
    m->has[r] = 0;
}

static void fz_mkval(int vkind, uint32_t serial, void* out)
{
    if (vkind == DYN_OMAP_VAL_CELL) {
        dyn_cell_t c = fz_cell(serial);
        memcpy(out, &c, sizeof(c));
    } else if (vkind == DYN_OMAP_VAL_F64) {
        double d = serial;
        memcpy(out, &d, 8);
    }
}

static void fz_dropval(int vkind, const void* v)
{
    if (vkind == DYN_OMAP_VAL_CELL) {
        dyn_cell_t c;
        memcpy(&c, v, sizeof(c));
        fz_release(NULL, &c);
    }
}

static void fz_expect_val(int vkind, const void* v, uint32_t want)
{
    if (vkind == DYN_OMAP_VAL_CELL) {
        dyn_cell_t c;
        memcpy(&c, v, sizeof(c));
        if (c.w[0] != want || c.w[1] != FZ_MAGIC)
            fz_die("cell value differs from the model");
    } else if (vkind == DYN_OMAP_VAL_F64) {
        double d;
        memcpy(&d, v, 8);
        if (d != (double)want)
            fz_die("f64 value differs from the model");
    }
}

static void fz_content(const dyn_omap_t* t, const fz_model* m, int kind, int vkind)
{
    dyn_omap_cur c;
    uint8_t v[16];
    uint32_t r = fz_next(m, 0), seen = 0;
    int ok = dyn_omap_seek(t, dyn_omap_k8(NULL), DYN_OMAP_FIRST, &c);
    while (ok) {
        dyn_omap_key k;
        if (r >= FZ_U || dyn_omap_cur_read(t, &c, &k, v) != 1 || memcmp(k.p, &fz_keys[kind][r], 8))
            fz_die("iteration differs from the model");
        fz_expect_val(vkind, v, m->val[r]);
        seen++;
        r = fz_next(m, r + 1);
        ok = dyn_omap_cur_step(t, &c, 1);
    }
    if (seen != m->count || r < FZ_U)
        fz_die("iteration count differs from the model");
}

static void fz_expect_cur(int got, const dyn_omap_cur* c, int kind, long want)
{
    if (want < 0 || want >= (long)FZ_U) {
        if (got)
            fz_die("cursor found a key the model does not have");
    } else if (!got || memcmp(&c->raw, &fz_keys[kind][want], 8)) {
        fz_die("cursor key differs from the model");
    }
}

static void fz_ops(fz_in* in, int kind, int vkind)
{
    static uint8_t vals[FZ_BATCH * 16];
    dyn_omap_opts o = fz_opts(kind, vkind);
    dyn_omap_t* t = NULL;
    fz_model m;
    dyn_omap_cur cur;
    uint32_t ops = 0, curr = 0, i;
    int have_cur = 0, armed = 0;
    size_t vs = vkind == DYN_OMAP_VAL_CELL ? 16 : vkind == DYN_OMAP_VAL_F64 ? 8 : 0;
    const uint64_t* uni = fz_keys[kind];
    memset(&m, 0, sizeof(m));
    memset(&cur, 0, sizeof(cur));
    if (dyn_omap_new(&t, &o))
        fz_die("new");
    while (in->i < in->n && ops++ < FZ_OPS) {
        unsigned op = fz_u8(in) % 16;
        uint32_t r = fz_u8(in);
        uint64_t k = uni[r];
        uint8_t v[16], old[16];
        int rc, was_armed = armed;
        armed = 0;
        if (op == 0) {
            int take = fz_u8(in) & 1, rep = 0, had = m.has[r];
            uint32_t serial = ++fz_serial;
            uint32_t oldv = m.val[r];
            fz_mkval(vkind, serial, v);
            rc = dyn_omap_put(t, dyn_omap_k8(&k), v, take ? old : NULL, &rep);
            if (!rc) {
                if (rep != had)
                    fz_die("put replaced flag");
                if (rep && take && vs) {
                    fz_expect_val(vkind, old, oldv);
                    fz_dropval(vkind, old);
                }
                fz_set(&m, r, serial);
            } else {
                if (rc == DYN_OMAP_ELIMIT ? (had || m.count < OMAP_MAX_ITEMS) : (rc != DYN_OMAP_ENOMEM || !was_armed))
                    fz_die("put failed without a reason");
                fz_dropval(vkind, v);
            }
        } else if (op == 1) {
            int take = fz_u8(in) & 1, had = m.has[r];
            if (dyn_omap_del(t, dyn_omap_k8(&k), take ? old : NULL) != had)
                fz_die("del result");
            if (had && take && vs) {
                fz_expect_val(vkind, old, m.val[r]);
                fz_dropval(vkind, old);
            }
            fz_unset(&m, r);
        } else if (op == 2) {
            if (dyn_omap_get(t, dyn_omap_k8(&k), v) != m.has[r])
                fz_die("get result");
            if (m.has[r])
                fz_expect_val(vkind, v, m.val[r]);
        } else if (op == 3) {
            int mode = fz_u8(in) % 6, got;
            long want;
            dyn_omap_cur c;
            memset(&c, 0, sizeof(c));
            got = dyn_omap_seek(t, dyn_omap_k8(&k), mode, &c);
            if (mode == DYN_OMAP_LT)
                want = fz_prev(&m, (int)r - 1);
            else if (mode == DYN_OMAP_LE)
                want = fz_prev(&m, (int)r);
            else if (mode == DYN_OMAP_GE)
                want = fz_next(&m, r);
            else if (mode == DYN_OMAP_GT)
                want = fz_next(&m, r + 1);
            else if (mode == DYN_OMAP_FIRST)
                want = fz_next(&m, 0);
            else
                want = fz_prev(&m, FZ_U - 1);
            fz_expect_cur(got, &c, kind, want);
            if (got) {
                cur = c;
                curr = (uint32_t)want;
                have_cur = 1;
            }
        } else if (op == 4 && have_cur) {
            int dir = (r & 1) ? 1 : -1, got = dyn_omap_cur_step(t, &cur, dir);
            long want = dir > 0 ? (long)fz_next(&m, curr + 1) : fz_prev(&m, (int)curr - 1);
            fz_expect_cur(got, &cur, kind, want);
            if (got)
                curr = (uint32_t)want;
        } else if (op == 5 && have_cur) {
            dyn_omap_key key;
            int got = dyn_omap_cur_read(t, &cur, &key, v);
            if (got != m.has[curr])
                fz_die("cursor read presence");
            if (got) {
                if (memcmp(key.p, &uni[curr], 8))
                    fz_die("cursor read key");
                fz_expect_val(vkind, v, m.val[curr]);
            }
        } else if (op == 6) {
            uint32_t r2 = fz_u8(in), flags = fz_u8(in) & 3, a, b, open = fz_u8(in) % 8;
            uint64_t k2 = uni[r2];
            uint64_t got = dyn_omap_count_range(t, dyn_omap_k8(open == 1 ? NULL : &k), dyn_omap_k8(open == 2 ? NULL : &k2), (int)flags);
            a = open == 1 ? 0 : fz_below_count(&m, r) + ((flags & DYN_OMAP_LO_OPEN) && m.has[r]);
            b = open == 2 ? m.count : fz_below_count(&m, r2) + (!(flags & DYN_OMAP_HI_OPEN) && m.has[r2]);
            if (got != (b > a ? b - a : 0))
                fz_die("count_range");
            if (dyn_omap_rank(t, dyn_omap_k8(&k)) != fz_below_count(&m, r))
                fz_die("rank");
        } else if (op == 7) {
            dyn_omap_cur c;
            int got;
            uint32_t at = fz_next(&m, 0), j;
            memset(&c, 0, sizeof(c));
            got = dyn_omap_select(t, r, &c);
            for (j = 0; j < r && at < FZ_U; j++)
                at = fz_next(&m, at + 1);
            fz_expect_cur(got, &c, kind, (long)at);
        } else if (op == 8) {
            uint32_t n = r % (FZ_BATCH + 1), idx[FZ_BATCH], first = fz_serial + 1;
            uint64_t ks[FZ_BATCH];
            size_t ins = 0, want = 0;
            uint32_t base = fz_u8(in), stride = 1 + fz_u8(in) % 17;
            for (i = 0; i < n; i++) {
                idx[i] = (base + i * stride) & 255u;
                ks[i] = uni[idx[i]];
                fz_mkval(vkind, ++fz_serial, vals + i * vs);
            }
            rc = dyn_omap_put_many(t, ks, NULL, vals, n, &ins);
            if (!rc) {
                for (i = 0; i < n; i++) {
                    want += !m.has[idx[i]];
                    fz_set(&m, idx[i], first + i);
                }
                if (ins != want)
                    fz_die("put_many inserted count");
            } else {
                if (rc == DYN_OMAP_ELIMIT ? m.count + n <= OMAP_MAX_ITEMS : (rc != DYN_OMAP_ENOMEM || !was_armed))
                    fz_die("put_many failed without a reason");
                for (i = 0; i < n; i++)
                    fz_dropval(vkind, vals + i * vs);
                fz_content(t, &m, kind, vkind);
            }
        } else if (op == 9) {
            uint32_t n = r % (FZ_BATCH + 1), idx[FZ_BATCH];
            uint64_t ks[FZ_BATCH];
            uint8_t found[FZ_BATCH];
            int64_t hits = 0;
            uint32_t base = fz_u8(in), stride = 1 + fz_u8(in) % 17;
            for (i = 0; i < n; i++) {
                idx[i] = (base + i * stride) & 255u;
                ks[i] = uni[idx[i]];
            }
            hits = dyn_omap_get_many(t, ks, NULL, n, vals, found);
            for (i = 0; i < n; i++) {
                if (found[i] != m.has[idx[i]])
                    fz_die("get_many found");
                if (found[i])
                    fz_expect_val(vkind, vals + i * vs, m.val[idx[i]]);
                hits -= found[i];
            }
            if (hits)
                fz_die("get_many hit count");
        } else if (op == 10) {
            uint32_t n = r % 64u, base = fz_u8(in), stride = 1 + fz_u8(in) % 5;
            uint64_t ks[64];
            int64_t want = 0;
            for (i = 0; i < n; i++) {
                uint32_t at = (base + i * stride) & 255u;
                ks[i] = uni[at];
                want += m.has[at];
                fz_unset(&m, at);
            }
            if (dyn_omap_del_many(t, ks, NULL, n) != want)
                fz_die("del_many count");
        } else if (op == 11) {
            uint32_t n = fz_u8(in) % (OMAP_MAX_ITEMS + 2u), stride = 256u / (n ? n : 1), first = fz_serial + 1;
            static uint64_t ks[OMAP_MAX_ITEMS + 2u];
            static uint8_t bv[(OMAP_MAX_ITEMS + 2u) * 16];
            if (!stride)
                stride = 1;
            dyn_omap_clear(t);
            memset(&m, 0, sizeof(m));
            have_cur = 0;
            for (i = 0; i < n; i++) {
                ks[i] = uni[(i * stride) & 255u];
                fz_mkval(vkind, ++fz_serial, bv + i * vs);
            }
            if (was_armed) {
                fz_calls = 0;
                fz_fail_at = 1 + (long)(r % 40u);
            }
            rc = dyn_omap_bulk_load(t, ks, NULL, bv, n);
            if (!rc) {
                if (n > OMAP_MAX_ITEMS)
                    fz_die("bulk_load past the limit");
                for (i = 0; i < n; i++)
                    fz_set(&m, (i * stride) & 255u, first + i);
            } else {
                if (rc == DYN_OMAP_ELIMIT ? n <= OMAP_MAX_ITEMS : (rc != DYN_OMAP_ENOMEM || !was_armed))
                    fz_die("bulk_load failed without a reason");
                for (i = 0; i < n; i++)
                    fz_dropval(vkind, bv + i * vs);
            }
        } else if (op == 12) {
            size_t n = fz_encode(t, fz_b1), used = 0;
            dyn_omap_t* u = NULL;
            long blocks = fz_blocks, cells = fz_cells;
            if (was_armed) {
                fz_calls = 0;
                fz_fail_at = 1 + (long)(r % 40u);
            }
            rc = fz_decode(&u, fz_b1, n, kind, vkind, &used);
            fz_fail_at = 0;
            if (!rc) {
                if (used != n || dyn_omap_check(u))
                    fz_die("own record decodes wrong");
                fz_content(u, &m, kind, vkind);
                if (fz_encode(u, fz_b2) != n || memcmp(fz_b1, fz_b2, n))
                    fz_die("re-encode differs");
                dyn_omap_free(u);
            } else if (rc != DYN_OMAP_ENOMEM || !was_armed || u) {
                fz_die("own record rejected");
            }
            if (fz_blocks != blocks || fz_cells != cells)
                fz_die("round trip leaked");
        } else if (op == 13 && r < 32) {
            dyn_omap_clear(t);
            memset(&m, 0, sizeof(m));
            if (have_cur && (dyn_omap_cur_step(t, &cur, 1) || dyn_omap_cur_read(t, &cur, NULL, NULL)))
                fz_die("cursor survived clear");
            have_cur = 0;
        } else if (op == 14) {
            fz_calls = 0;
            fz_fail_at = 1 + (long)(r % 8u);
            armed = 1;
            continue;
        } else if (op == 15) {
            double nan = NAN;
            dyn_omap_cur c;
            dyn_omap_key bad = { &k, r % 8u };
            memset(v, 0, sizeof(v));
            if (kind == DYN_OMAP_F64 && (r & 16u))
                bad = dyn_omap_k8(&nan);
            if (dyn_omap_put(t, bad, v, NULL, NULL) != DYN_OMAP_ELIMIT || dyn_omap_get(t, bad, NULL) != DYN_OMAP_ELIMIT
                || dyn_omap_del(t, bad, NULL) != DYN_OMAP_ELIMIT || dyn_omap_seek(t, bad, DYN_OMAP_GE, &c) != DYN_OMAP_ELIMIT
                || dyn_omap_rank(t, bad) != DYN_OMAP_NPOS)
                fz_die("bad key accepted");
        }
        fz_fail_at = 0;
        if ((op < 2u || op >= 8u) && dyn_omap_check(t))
            fz_die("check failed");
        if (dyn_omap_size(t) != m.count)
            fz_die("size differs from the model");
        if (fz_cells != (vkind == DYN_OMAP_VAL_CELL ? (long)m.count : 0))
            fz_die("cell count differs from the model");
        if (ops % 24u == 0)
            fz_content(t, &m, kind, vkind);
    }
    fz_fail_at = 0;
    if (dyn_omap_check(t))
        fz_die("check failed");
    fz_content(t, &m, kind, vkind);
    dyn_omap_free(t);
    if (fz_blocks || fz_cells)
        fz_die("leak");
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    fz_in in = { data, size, 0 };
    unsigned mode;
    int kind, vkind;
    if (!fz_keys[2][1])
        fz_universe();
    if (!size)
        return 0;
    mode = fz_u8(&in);
    kind = (int)(mode % 3u);
    vkind = (int)((mode >> 2) % 3u);
    fz_serial = 0;
    fz_calls = 0;
    fz_fail_at = 0;
    fz_cells = 0;
    fz_blocks = 0;
    if (mode & 0x80u)
        fz_decode_mode(data + 1, size - 1 > sizeof(fz_b2) - 8 ? sizeof(fz_b2) - 8 : size - 1, kind, vkind, (mode & 0x40u) != 0);
    else
        fz_ops(&in, kind, vkind);
    return 0;
}
