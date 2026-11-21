#include "../core/ds/ds-common.h"
#include "../core/ds/ds-alloc.h"
#include "../core/ds/ds-typed.h"
#include "../core/ds/ds-bitset.h"
#include "../core/ds/ds-roaring-bitmap.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

#define FZ_U (4u << 16)
#define FZ_NB (1u << 17)

typedef struct {
    const uint8_t* p;
    size_t n, i;
} fz_in;

static uint8_t fz_m[FZ_U], fz_jv[FZ_U], fz_mo[FZ_U];
static uint32_t fz_v[FZ_U], fz_js[FZ_U], fz_jl[FZ_U], fz_jn, fz_ja, fz_lo = FZ_U, fz_hi, fz_olo = FZ_U, fz_ohi;
static uint64_t fz_cnt, fz_cnt0;
static long fz_calls, fz_fail_at;

static void* fz_malloc(size_t n)
{
    if (fz_fail_at && ++fz_calls == fz_fail_at)
        return NULL;
    return malloc(n);
}

static void* fz_realloc(void* p, size_t n)
{
    if (fz_fail_at && ++fz_calls == fz_fail_at)
        return NULL;
    return realloc(p, n);
}

static unsigned fz_u8(fz_in* in)
{
    return in->i < in->n ? in->p[in->i++] : 0u;
}

static uint32_t fz_u16(fz_in* in)
{
    uint32_t a = fz_u8(in);
    return a | fz_u8(in) << 8;
}

static uint32_t fz_val(fz_in* in)
{
    uint32_t a = fz_u8(in), lo = fz_u16(in);
    if ((a & 0xC0) == 0x40)
        lo = 65536 - 64 + (lo & 63);
    else if ((a & 0xC0) == 0x80)
        lo &= 127;
    return (a & 3) << 16 | lo;
}

static void fz_die(const char* cls, const char* why)
{
    fprintf(stderr, "fuzz_ds_bits oracle [%s]: %s\n", cls, why);
    abort();
}

static void fz_journal(uint32_t lo, uint32_t hi)
{
    if (fz_jn >= FZ_U || fz_ja + (hi - lo) > FZ_U)
        fz_die("model", "journal overflow");
    fz_js[fz_jn] = lo;
    fz_jl[fz_jn++] = hi - lo;
    memcpy(fz_jv + fz_ja, fz_m + lo, hi - lo);
    fz_ja += hi - lo;
    if (lo < fz_lo)
        fz_lo = lo;
    if (hi > fz_hi)
        fz_hi = hi;
}

static uint64_t fz_ones(const uint8_t* p, uint32_t n)
{
    uint64_t c = 0;
    uint32_t i;
    for (i = 0; i < n; i++)
        c += p[i];
    return c;
}

static void fz_put_range(uint32_t lo, uint32_t hi, uint8_t v)
{
    if (lo >= hi)
        return;
    fz_journal(lo, hi);
    fz_cnt = fz_cnt - fz_ones(fz_m + lo, hi - lo) + (uint64_t)v * (hi - lo);
    memset(fz_m + lo, v, hi - lo);
}

static void fz_put(uint32_t i, uint8_t v)
{
    if (fz_m[i] != v)
        fz_put_range(i, i + 1, v);
}

static void fz_begin(void)
{
    fz_jn = fz_ja = 0;
    fz_cnt0 = fz_cnt;
}

static void fz_undo(void)
{
    while (fz_jn) {
        fz_jn--;
        fz_ja -= fz_jl[fz_jn];
        memcpy(fz_m + fz_js[fz_jn], fz_jv + fz_ja, fz_jl[fz_jn]);
    }
    fz_cnt = fz_cnt0;
}

static void fz_mo_range(uint32_t lo, uint32_t hi)
{
    if (lo >= hi)
        return;
    memset(fz_mo + lo, 1, hi - lo);
    if (lo < fz_olo)
        fz_olo = lo;
    if (hi > fz_ohi)
        fz_ohi = hi;
}

static void fz_mo_reset(void)
{
    if (fz_olo < fz_ohi)
        memset(fz_mo + fz_olo, 0, fz_ohi - fz_olo);
    fz_olo = FZ_U;
    fz_ohi = 0;
}

static void fz_combine(int kind)
{
    uint32_t lo = fz_lo < fz_olo ? fz_lo : fz_olo, hi = fz_hi > fz_ohi ? fz_hi : fz_ohi, i;
    if (lo >= hi)
        return;
    fz_journal(lo, hi);
    fz_cnt -= fz_ones(fz_m + lo, hi - lo);
    if (kind == 0)
        for (i = lo; i < hi; i++)
            fz_m[i] &= fz_mo[i];
    else if (kind == 1)
        for (i = lo; i < hi; i++)
            fz_m[i] |= fz_mo[i];
    else if (kind == 2)
        for (i = lo; i < hi; i++)
            fz_m[i] ^= fz_mo[i];
    else
        for (i = lo; i < hi; i++)
            fz_m[i] &= (uint8_t)(fz_mo[i] ^ 1);
    fz_cnt += fz_ones(fz_m + lo, hi - lo);
}

static void fz_model_reset(void)
{
    if (fz_lo < fz_hi)
        memset(fz_m + fz_lo, 0, fz_hi - fz_lo);
    fz_lo = FZ_U;
    fz_hi = 0;
    fz_jn = fz_ja = 0;
    fz_cnt = 0;
    fz_mo_reset();
}

static void fz_arm(fz_in* in, int on)
{
    fz_calls = 0;
    fz_fail_at = on ? 1 + (long)(fz_u8(in) % 12) : 0;
}

typedef struct {
    uint8_t* p;
    size_t n;
} fz_out;

static int fz_sink_put(void* ud, const uint8_t* p, size_t n)
{
    fz_out* o = (fz_out*)ud;
    if (o->n + n > (1u << 20))
        return -1;
    memcpy(o->p + o->n, p, n);
    o->n += n;
    return 0;
}

typedef struct {
    const uint8_t* p;
    size_t n, r;
    uint64_t budget;
} fz_src;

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

static uint8_t fz_buf[1u << 20];

static size_t fz_encode_roar(const dyn_roar_t* r)
{
    fz_out b = { fz_buf, 0 };
    dyn_ds_sink s = { &b, fz_sink_put };
    if (dyn_roar_encode(r, &s) < 0)
        return 0;
    return b.n;
}

static void fz_roar_check(const dyn_roar_t* r, const uint8_t* m, int full)
{
    uint32_t i, n;
    if (!dyn_roar_validate(r))
        fz_die("roar", "not canonical");
    if (dyn_roar_card(r) != fz_cnt)
        fz_die("roar", "cardinality differs from the model");
    if (!full)
        return;
    n = dyn_roar_fill_from(r, 0, fz_v, FZ_U);
    if (n != fz_cnt)
        fz_die("roar", "fill count");
    for (i = 0; i < n; i++)
        if (fz_v[i] >= FZ_U || !m[fz_v[i]] || (i && fz_v[i] <= fz_v[i - 1]))
            fz_die("roar", "fill order or value differs from the model");
}

static void fz_roar_build(fz_in* in, dyn_roar_t* r, int own)
{
    unsigned k = fz_u8(in) % 6, i;
    for (i = 0; i < k; i++) {
        uint32_t v = fz_val(in), len = fz_u16(in) * (fz_u8(in) % 3);
        uint64_t hi = (uint64_t)v + len > FZ_U ? FZ_U : (uint64_t)v + len;
        if (dyn_roar_range(r, v, hi, 1) < 0)
            fz_die("roar", "range without failure injection");
        if (own) {
            fz_begin();
            fz_put_range(v, (uint32_t)hi, 1);
        } else {
            fz_mo_range(v, (uint32_t)hi);
        }
        if (dyn_roar_add(r, v ^ 0x15) < 0)
            fz_die("roar", "add without failure injection");
        if (own)
            fz_put(v ^ 0x15, 1);
        else
            fz_mo_range(v ^ 0x15, (v ^ 0x15) + 1);
    }
}

static int64_t fz_model_next(uint32_t v, uint32_t lim, int rev)
{
    uint32_t i;
    if (!rev) {
        for (i = v; i < lim; i++)
            if (fz_m[i])
                return i;
        return -1;
    }
    for (i = v < lim ? v + 1 : lim; i-- > 0;)
        if (fz_m[i])
            return i;
    return -1;
}

static void fz_roar(fz_in* in)
{
    dyn_roar_t r = { 0 }, o = { 0 }, snap = { 0 }, d = { 0 };
    dyn_roar_hint hint = { UINT32_MAX, UINT32_MAX };
    unsigned steps = 0;
    fz_roar_build(in, &r, 1);
    fz_begin();
    while (in->i < in->n && steps++ < 48) {
        unsigned op = fz_u8(in), oom = (op & 0x80) != 0, i, k;
        int64_t rc = 0;
        int mutates = 1;
        op &= 0x7F;
        if (oom && dyn_roar_clone(&snap, &r) < 0)
            fz_die("roar", "clone without failure injection");
        fz_begin();
        switch (op % 10) {
        case 0: {
            uint32_t v = fz_val(in);
            fz_arm(in, oom);
            rc = dyn_roar_add(&r, v);
            fz_arm(in, 0);
            if (rc >= 0 && rc != !fz_m[v])
                fz_die("roar", "add newness");
            fz_put(v, 1);
            break;
        }
        case 1: {
            uint32_t v = fz_val(in);
            fz_arm(in, oom);
            rc = dyn_roar_remove(&r, v);
            fz_arm(in, 0);
            if (rc >= 0 && rc != fz_m[v])
                fz_die("roar", "remove presence");
            fz_put(v, 0);
            break;
        }
        case 2: {
            uint32_t v = fz_val(in), len = fz_u16(in) * (1 + fz_u8(in) % 3), add = fz_u8(in) & 1;
            uint64_t hi = (uint64_t)v + len > FZ_U ? FZ_U : (uint64_t)v + len;
            fz_arm(in, oom);
            rc = dyn_roar_range(&r, v, hi, (int)add);
            fz_arm(in, 0);
            fz_put_range(v, (uint32_t)hi, (uint8_t)add);
            break;
        }
        case 3:
        case 4: {
            uint32_t base = fz_val(in), run = fz_u16(in) % 9000, rnd = fz_u8(in) % 64;
            int64_t want = 0;
            k = 0;
            for (i = 0; i < run; i++)
                fz_v[k++] = (base + i * (1 + (rnd & 1))) % FZ_U;
            for (i = 0; i < rnd; i++)
                fz_v[k++] = fz_val(in);
            for (i = 0; i < k; i++) {
                uint8_t want_bit = op % 10 == 3;
                if (fz_m[fz_v[i]] != want_bit) {
                    want++;
                    fz_put(fz_v[i], want_bit);
                }
            }
            fz_arm(in, oom);
            rc = op % 10 == 3 ? dyn_roar_add_many(&r, fz_v, k) : dyn_roar_remove_many(&r, fz_v, k);
            fz_arm(in, 0);
            if (rc >= 0 && rc != want)
                fz_die("roar", "batch count");
            break;
        }
        case 5: {
            int bop = (int)(fz_u8(in) % 4);
            uint64_t want, card;
            fz_mo_reset();
            dyn_roar_clear(&o);
            fz_roar_build(in, &o, 0);
            fz_combine(bop == DYN_ROAR_AND ? 0 : bop == DYN_ROAR_OR ? 1 : bop == DYN_ROAR_XOR ? 2 : 3);
            want = fz_cnt;
            card = dyn_roar_op_card(&r, &o, bop);
            if (card != want)
                fz_die("roar", "op_card");
            fz_arm(in, oom);
            rc = dyn_roar_op(&r, &o, bop);
            fz_arm(in, 0);
            break;
        }
        case 6: {
            uint64_t n = dyn_roar_card(&r), start = n ? fz_u16(in) % (n + 1) : 0, rank = 0;
            uint32_t got, x, j = 0;
            uint16_t hv[65];
            dyn_tview_t t = { (uint8_t*)hv, 64, DYN_ELEM_U16 };
            mutates = 0;
            got = dyn_roar_fill_from(&r, start, fz_v, 64);
            hv[64] = 0x5A5A;
            if (dyn_roar_copy_into(&r, start, &t) != got || hv[64] != 0x5A5A)
                fz_die("roar", "copy_into count");
            for (i = 0; i < FZ_U && j < got; i++)
                if (fz_m[i]) {
                    if (rank >= start) {
                        if (fz_v[j] != i || hv[j] != (uint16_t)i)
                            fz_die("roar", "fill/copy value");
                        j++;
                    }
                    rank++;
                }
            if (got != (n - start < 64 ? n - start : 64))
                fz_die("roar", "fill count");
            if (n && (!dyn_roar_select(&r, start < n ? start : n - 1, &x) || dyn_roar_rank(&r, x) != (start < n ? start : n - 1) + 1))
                fz_die("roar", "select/rank");
            for (i = 0; i < 4; i++) {
                uint32_t q = fz_val(in) | (fz_u8(in) == 0xFF ? 0xFFFF0000u : 0), y = 0;
                int64_t wn = fz_model_next(q, FZ_U, 0), wp = fz_model_next(q, FZ_U, 1);
                int hn = dyn_roar_next_ge(&r, q, &y);
                if (hn != (wn >= 0) || (hn && y != (uint32_t)wn))
                    fz_die("roar", "next_ge differs from the model");
                hn = dyn_roar_prev_le(&r, q, &y);
                if (hn != (wp >= 0) || (hn && y != (uint32_t)wp))
                    fz_die("roar", "prev_le differs from the model");
                if (fz_u8(in) & 1) {
                    hint.ci = fz_u16(in) % (r.n + 2);
                    hint.pos = fz_u16(in);
                }
                hn = (i & 1) ? dyn_roar_prev_le_hint(&r, q, &y, &hint) : dyn_roar_next_ge_hint(&r, q, &y, &hint);
                if (hn != (((i & 1) ? wp : wn) >= 0) || (hn && y != (uint32_t)((i & 1) ? wp : wn)))
                    fz_die("roar", "a hinted next_ge/prev_le differs from the model");
                for (k = 0; hn && k < 8; k++) {
                    int64_t want = fz_model_next((i & 1) ? y - 1 : y + 1, FZ_U, (int)(i & 1));
                    if ((i & 1) ? y == 0 : y == UINT32_MAX)
                        break;
                    hn = (i & 1) ? dyn_roar_prev_le_hint(&r, y - 1, &y, &hint) : dyn_roar_next_ge_hint(&r, y + 1, &y, &hint);
                    if (hn != (want >= 0) || (hn && y != (uint32_t)want))
                        fz_die("roar", "a hinted walk differs from the model");
                }
            }
            break;
        }
        case 7: {
            size_t len = fz_encode_roar(&r);
            fz_src s = { fz_buf, len, 0, (uint64_t)1 << 32 };
            dyn_ds_source src = { &s, fz_get, fz_left, fz_charge };
            mutates = 0;
            if (!len)
                fz_die("roar", "encode");
            fz_arm(in, oom);
            rc = dyn_roar_decode(&d, &src);
            fz_arm(in, 0);
            if (rc == 0 && (!dyn_roar_equal(&d, &r) || s.r != len))
                fz_die("roar", "round trip");
            if (rc == -1)
                fz_die("roar", "a record it wrote is rejected");
            if (rc < 0 && d.n)
                fz_die("roar", "a failed decode left containers");
            dyn_roar_clear(&d);
            if (len > 4) {
                unsigned at = 4 + fz_u16(in) % (unsigned)(len - 4);
                fz_buf[at] ^= (uint8_t)(1 + fz_u8(in) % 255);
                s.r = 0;
                if (fz_u8(in) & 1)
                    s.n = at;
                if (dyn_roar_decode(&d, &src) == 0 && !dyn_roar_validate(&d))
                    fz_die("roar", "a mutated record decoded non-canonical");
                dyn_roar_clear(&d);
            }
            rc = 0;
            break;
        }
        case 8: {
            uint8_t out[64];
            k = fz_u8(in) % 64;
            mutates = 0;
            for (i = 0; i < k; i++)
                fz_v[i] = fz_val(in) | (fz_u8(in) == 0xFF ? 0xFFFF0000u : 0);
            dyn_roar_has_many(&r, fz_v, k, out);
            for (i = 0; i < k; i++)
                if (out[i] != (fz_v[i] < FZ_U && fz_m[fz_v[i]]))
                    fz_die("roar", "has_many");
            break;
        }
        default: {
            size_t before = dyn_roar_bytes(&r);
            fz_arm(in, oom);
            rc = dyn_roar_clone(&d, &r);
            fz_arm(in, 0);
            if (rc == 0 && !dyn_roar_equal(&d, &r))
                fz_die("roar", "clone differs");
            if (rc < 0 && d.n)
                fz_die("roar", "a failed clone left containers");
            dyn_roar_clear(&d);
            fz_arm(in, oom);
            dyn_roar_shrink(&r);
            fz_arm(in, 0);
            if (dyn_roar_bytes(&r) > before)
                fz_die("roar", "shrink grew");
            mutates = 0;
            rc = 0;
            break;
        }
        }
        if (rc < 0) {
            if (!oom)
                fz_die("roar", "failure without injection");
            if (!dyn_roar_equal(&r, &snap))
                fz_die("roar", "a failed op changed the bitmap");
            fz_undo();
        } else if (!mutates && fz_jn) {
            fz_die("roar", "a read-only op touched the model");
        }
        dyn_roar_clear(&snap);
        for (i = 0; i < fz_jn; i += 1 + fz_jn / 64)
            if (dyn_roar_has(&r, fz_js[i]) != fz_m[fz_js[i]])
                fz_die("roar", "a touched value differs from the model");
        fz_roar_check(&r, fz_m, 0);
    }
    fz_roar_check(&r, fz_m, 1);
    dyn_roar_clear(&r);
    dyn_roar_clear(&o);
}

static void fz_bits_check(const dyn_bitset_t* b, const uint8_t* m)
{
    uint32_t i, n;
    if (dyn_bitset_count(b) != fz_cnt || dyn_bitset_next_set(b, FZ_NB) != -1)
        fz_die("bitset", "count");
    n = dyn_bitset_fill(b, 0, fz_v, FZ_NB);
    if (n != fz_cnt)
        fz_die("bitset", "fill count");
    for (i = 0; i < n; i++)
        if (fz_v[i] >= FZ_NB || !m[fz_v[i]] || (i && fz_v[i] <= fz_v[i - 1]))
            fz_die("bitset", "bit differs from the model");
}

static void fz_put_le(size_t* o, uint64_t v, unsigned w)
{
    unsigned i;
    for (i = 0; i < w; i++)
        fz_buf[(*o)++] = (uint8_t)(v >> (8 * i));
}

static void fz_bits_huge(fz_in* in)
{
    uint32_t n = DYN_BITSET_MAX_CHUNKED_WORDS + 1 + fz_u16(in) % 8192, nch = (n + 1023) / 1024, np = fz_u8(in) % 5, p[6], i, j, c, cnt;
    uint64_t nbits = (uint64_t)n * 64;
    int64_t x;
    int ok = 0, rc;
    size_t o = 0;
    fz_src fs;
    dyn_ds_source src = { &fs, fz_get, fz_left, fz_charge };
    dyn_bitset_t d;
    for (i = 0; i < np; i++)
        p[i] = (fz_u8(in) & 1) ? (uint32_t)(nbits - 1 - fz_u8(in)) : (uint32_t)((((uint64_t)fz_u16(in) << 16) | fz_u16(in)) % nbits);
    if (fz_u8(in) & 1)
        p[np++] = (uint32_t)(nbits - 1);
    for (i = 1; i < np; i++)
        for (j = i; j > 0 && p[j - 1] > p[j]; j--) {
            uint32_t t = p[j];
            p[j] = p[j - 1];
            p[j - 1] = t;
        }
    for (i = 0; i < np; i++)
        if (p[i] >> 6 == n - 1)
            ok = 1;
    fz_put_le(&o, 0xFFFFFFFFu, 4);
    fz_put_le(&o, n, 4);
    fz_put_le(&o, nch, 4);
    for (c = 0; c < nch; c++) {
        for (cnt = 0, i = 0; i < np; i++)
            cnt += p[i] / 65536 == c;
        fz_buf[o++] = cnt ? 1 : 0;
        if (!cnt)
            continue;
        fz_put_le(&o, cnt, 2);
        for (i = 0; i < np; i++)
            if (p[i] / 65536 == c)
                fz_put_le(&o, p[i] % 65536, 2);
    }
    fs.p = fz_buf;
    fs.n = o;
    fs.r = 0;
    fs.budget = (uint64_t)1 << 32;
    dyn_bitset_init(&d);
    rc = dyn_bitset_decode(&d, &src, DYN_BITSET_MAX_WORDS);
    if (rc != (ok ? 0 : -1))
        fz_die("bitset", "a huge chunked record past 2^22 words decoded against the last-word rule");
    if (rc == 0) {
        if (dyn_bitset_used_words(&d) < n || fs.r != o)
            fz_die("bitset", "a huge chunked record decoded short");
        for (x = -1, i = 0; i < np; i++) {
            if (i && p[i] == p[i - 1])
                continue;
            x = dyn_bitset_next_set(&d, (uint32_t)(x + 1));
            if (x != (int64_t)p[i])
                fz_die("bitset", "a huge chunked record decoded the wrong bits");
        }
        if (p[np - 1] + 1 < nbits && dyn_bitset_next_set(&d, p[np - 1] + 1) != -1)
            fz_die("bitset", "a huge chunked record decoded an extra bit");
    }
    dyn_bitset_free(&d);
}

static void fz_bits(fz_in* in)
{
    dyn_bitset_t b, o, snap, d;
    unsigned steps = 0;
    dyn_bitset_init(&b);
    dyn_bitset_init(&o);
    while (in->i < in->n && steps++ < 48) {
        unsigned op = fz_u8(in), oom = (op & 0x80) != 0, i, k;
        int64_t rc = 0;
        op &= 0x7F;
        if (oom && dyn_bitset_clone(&snap, &b) < 0)
            fz_die("bitset", "clone without failure injection");
        fz_begin();
        switch (op % 8) {
        case 0:
        case 1: {
            uint32_t base = fz_val(in) % FZ_NB, run = fz_u16(in) % 5000, rnd = fz_u8(in) % 32;
            int64_t want = 0;
            k = 0;
            for (i = 0; i < run; i++)
                fz_v[k++] = (base + i) % FZ_NB;
            for (i = 0; i < rnd; i++)
                fz_v[k++] = fz_val(in) % FZ_NB;
            for (i = 0; i < k; i++)
                if (fz_m[fz_v[i]] != (op % 8 == 0)) {
                    want++;
                    fz_put(fz_v[i], (uint8_t)(op % 8 == 0));
                }
            fz_arm(in, oom);
            rc = op % 8 == 0 ? dyn_bitset_set_many(&b, fz_v, k) : (int64_t)dyn_bitset_clear_many(&b, fz_v, k);
            fz_arm(in, 0);
            if (rc >= 0 && rc != want)
                fz_die("bitset", "batch count");
            break;
        }
        case 2: {
            uint32_t v = fz_val(in) % FZ_NB;
            fz_arm(in, oom);
            rc = dyn_bitset_flip(&b, v);
            fz_arm(in, 0);
            fz_put(v, (uint8_t)!fz_m[v]);
            break;
        }
        case 3: {
            int bop = (int)(fz_u8(in) % 3);
            uint32_t n = fz_u8(in) % 40;
            dyn_bitset_free(&o);
            fz_mo_reset();
            for (i = 0; i < n; i++) {
                uint32_t q = fz_val(in) % FZ_NB;
                if (dyn_bitset_set(&o, q) < 0)
                    fz_die("bitset", "set without failure injection");
                fz_mo_range(q, q + 1);
            }
            fz_combine(bop == DYN_BITSET_AND ? 0 : bop == DYN_BITSET_OR ? 1 : 2);
            fz_arm(in, oom);
            rc = dyn_bitset_combine(&b, &o, bop);
            fz_arm(in, 0);
            break;
        }
        case 4: {
            uint64_t n = dyn_bitset_count(&b), start = n ? fz_u16(in) % (n + 1) : 0, rank = 0;
            uint32_t got = dyn_bitset_fill(&b, start, fz_v, 64), j = 0;
            float fv[65];
            dyn_tview_t t = { (uint8_t*)fv, 64, DYN_ELEM_F32 };
            for (i = 0; i < 4; i++) {
                uint32_t q = fz_u8(in) == 0xFF ? 0xFFFFFFFFu : fz_val(in) % (FZ_NB + 64);
                if (dyn_bitset_next_set(&b, q) != fz_model_next(q, FZ_NB, 0) || dyn_bitset_prev_set(&b, q) != fz_model_next(q, FZ_NB, 1))
                    fz_die("bitset", "next_set/prev_set differ from the model");
            }
            fv[64] = -3;
            if (dyn_bitset_copy_into(&b, start, &t) != got || fv[64] != -3 || got != (n - start < 64 ? n - start : 64))
                fz_die("bitset", "copy_into count");
            for (i = 0; i < FZ_NB && j < got; i++)
                if (fz_m[i]) {
                    if (rank >= start) {
                        if (fz_v[j] != i || fv[j] != (float)i)
                            fz_die("bitset", "fill/copy value");
                        j++;
                    }
                    rank++;
                }
            break;
        }
        case 5: {
            fz_out bb = { fz_buf, 0 };
            dyn_ds_sink s = { &bb, fz_sink_put };
            fz_src fs;
            dyn_ds_source src = { &fs, fz_get, fz_left, fz_charge };
            size_t len;
            if (fz_u8(in) % 8 == 0)
                fz_bits_huge(in);
            if (dyn_bitset_encode(&b, &s) < 0)
                fz_die("bitset", "encode");
            len = bb.n;
            fs.p = fz_buf;
            fs.n = len;
            fs.r = 0;
            fs.budget = (uint64_t)1 << 32;
            dyn_bitset_init(&d);
            fz_arm(in, oom);
            rc = dyn_bitset_decode(&d, &src, DYN_BITSET_MAX_WORDS);
            fz_arm(in, 0);
            if (rc == 0 && (!dyn_bitset_equal(&d, &b) || fs.r != len))
                fz_die("bitset", "round trip");
            if (rc == -1)
                fz_die("bitset", "a record it wrote is rejected");
            dyn_bitset_free(&d);
            if (len > 12) {
                unsigned at = 12 + fz_u16(in) % (unsigned)(len - 12);
                fz_buf[at] ^= (uint8_t)(1 + fz_u8(in) % 255);
                fs.r = 0;
                if (fz_u8(in) & 1)
                    fs.n = at;
                dyn_bitset_init(&d);
                if (dyn_bitset_decode(&d, &src, DYN_BITSET_MAX_WORDS) == 0 && dyn_bitset_used_words(&d) > ((FZ_NB / 64 + 1023) & ~1023u))
                    fz_die("bitset", "a mutated record grew past its chunks");
                dyn_bitset_free(&d);
            }
            rc = 0;
            break;
        }
        case 6: {
            uint8_t out[64];
            k = fz_u8(in) % 64;
            for (i = 0; i < k; i++)
                fz_v[i] = fz_u8(in) == 0xFF ? 0xFFFFFFFFu : fz_val(in) % FZ_NB;
            dyn_bitset_get_many(&b, fz_v, k, out);
            for (i = 0; i < k; i++)
                if (out[i] != (fz_v[i] < FZ_NB && fz_m[fz_v[i]]))
                    fz_die("bitset", "get_many");
            break;
        }
        default:
            dyn_bitset_init(&d);
            fz_arm(in, oom);
            rc = dyn_bitset_clone(&d, &b);
            fz_arm(in, 0);
            if (rc == 0 && !dyn_bitset_equal(&d, &b))
                fz_die("bitset", "clone differs");
            dyn_bitset_free(&d);
            fz_arm(in, oom);
            dyn_bitset_shrink(&b);
            fz_arm(in, 0);
            if (b.nwords > dyn_bitset_used_words(&b) && !oom)
                fz_die("bitset", "shrink left spare words");
            if (fz_u8(in) == 0x5A) {
                dyn_bitset_reset(&b);
                if (fz_lo < fz_hi)
                    fz_put_range(fz_lo, fz_hi, 0);
            }
            rc = 0;
            break;
        }
        if (rc < 0) {
            if (!oom)
                fz_die("bitset", "failure without injection");
            if (!dyn_bitset_equal(&b, &snap))
                fz_die("bitset", "a failed op changed the set");
            fz_undo();
        }
        if (oom)
            dyn_bitset_free(&snap);
        for (i = 0; i < fz_jn; i += 1 + fz_jn / 64)
            if (dyn_bitset_get(&b, fz_js[i]) != fz_m[fz_js[i]])
                fz_die("bitset", "a touched bit differs from the model");
    }
    fz_bits_check(&b, fz_m);
    dyn_bitset_free(&b);
    dyn_bitset_free(&o);
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    fz_in in;
    if (size < 1)
        return 0;
    in.p = data + 1;
    in.n = size - 1 < 4096 ? size - 1 : 4096;
    in.i = 0;
    dyn_ds_set_allocator(fz_malloc, fz_realloc, free);
    if (data[0] & 1)
        fz_bits(&in);
    else
        fz_roar(&in);
    fz_fail_at = 0;
    dyn_ds_set_allocator(NULL, NULL, NULL);
    fz_model_reset();
    return 0;
}
