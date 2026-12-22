/* dyna:kv K2: SST writer and reader against a sorted model and a reference encoder, hostile images, faults, OOM. */
#include <stdint.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../lib/dyn-fuzzkit.h"
#include "core/dyn-hash.h"
#include "core/dyn-kv.h"
#include "core/ds/ds-bloom-filter.h"

#undef malloc
#undef calloc
#undef realloc

#include "kv_sim.h"

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

static long oom_at = -1, oom_seen;

/* The largest single request the code under test has made. */
static size_t biggest;

static int oom_hit(size_t n)
{
    if (n > biggest)
        biggest = n;
    return oom_seen++ == oom_at;
}

void* kv_t_malloc(size_t n)
{
    return oom_hit(n) ? NULL : malloc(n);
}

void* kv_t_calloc(size_t a, size_t b)
{
    return oom_hit(a * b) ? NULL : calloc(a, b);
}

void* kv_t_realloc(void* p, size_t n)
{
    return oom_hit(n) ? NULL : realloc(p, n);
}

#define TAB "w/t.sst"

typedef struct {
    size_t koff, klen, voff, vlen;
    uint64_t seq;
    int type;
} ment_t;

typedef struct {
    ment_t* e;
    size_t n, cap;
    sim_buf_t bytes;
    uint64_t max_seq;
} model_t;

static const uint8_t* g_bytes;

static void* must(void* p)
{
    if (!p)
        abort();
    return p;
}

static int bcmp2(const void* a, size_t an, const void* b, size_t bn)
{
    size_t min = an < bn ? an : bn;
    int c = min ? memcmp(a, b, min) : 0;
    return c ? c : (an > bn) - (an < bn);
}

static const uint8_t* mkey(const model_t* m, size_t i)
{
    return m->bytes.p ? m->bytes.p + m->e[i].koff : (const uint8_t*)"";
}

static const uint8_t* mval(const model_t* m, size_t i)
{
    return m->bytes.p ? m->bytes.p + m->e[i].voff : (const uint8_t*)"";
}

static void model_add(model_t* m, const void* key, size_t klen, int type, uint64_t seq, const void* val, size_t vlen)
{
    ment_t* e;
    if (m->n == m->cap) {
        m->cap = m->cap * 2 + 64;
        m->e = (ment_t*)must(realloc(m->e, m->cap * sizeof *m->e));
    }
    e = &m->e[m->n++];
    e->type = type;
    e->seq = seq;
    e->klen = klen;
    e->vlen = vlen;
    e->koff = m->bytes.len;
    sim_put(&m->bytes, e->koff, key, klen);
    e->voff = m->bytes.len;
    sim_put(&m->bytes, e->voff, val, vlen);
    if (seq > m->max_seq)
        m->max_seq = seq;
}

static int model_order(const void* pa, const void* pb)
{
    const ment_t *a = (const ment_t*)pa, *b = (const ment_t*)pb;
    int c = bcmp2(g_bytes + a->koff, a->klen, g_bytes + b->koff, b->klen);
    return c ? c : (a->seq < b->seq) - (a->seq > b->seq);
}

static void model_sort(model_t* m)
{
    g_bytes = m->bytes.p;
    if (m->n)
        qsort(m->e, m->n, sizeof *m->e, model_order);
}

static void model_free(model_t* m)
{
    free(m->e);
    free(m->bytes.p);
    memset(m, 0, sizeof *m);
}

/* Keys with shared prefixes, NUL and 0xff bytes, some long, some with many versions; seqs unique. */
static void model_gen(fk_rng_t* r, model_t* m, size_t n, int wide)
{
    static const char al[] = "ab\0c\xff";
    uint64_t base = fk_chance(r, 25) ? (uint64_t)1 << (7 * fk_below(r, 9)) : 0;
    uint8_t key[400], val[300];
    size_t i, j;
    memset(m, 0, sizeof *m);
    for (i = 0; i < n; i++) {
        size_t klen = 0, vlen;
        int type = fk_chance(r, 15) ? KV_OP_DEL : KV_OP_PUT;
        if (m->n && fk_chance(r, 25)) {
            size_t k = fk_below(r, (uint32_t)m->n);
            klen = m->e[k].klen;
            if (klen)
                memcpy(key, mkey(m, k), klen);
        } else {
            uint32_t shape = fk_below(r, 20);
            if (shape < 6) {
                memset(key, 'p', 40);
                klen = 40;
            } else if (shape == 6) {
                memset(key, 'q', 300);
                klen = 300;
            }
            for (j = fk_below(r, wide ? 14 : 6); j; j--)
                key[klen++] = (uint8_t)al[fk_below(r, 5)];
        }
        vlen = type == KV_OP_DEL ? 0 : fk_below(r, fk_chance(r, 3) ? 300 : 24);
        for (j = 0; j < vlen; j++)
            val[j] = (uint8_t)fk_next(r);
        model_add(m, key, klen, type, base + i * 3 + 1, val, vlen);
    }
    model_sort(m);
}

/* First model entry at or after (key, snap). */
static size_t model_lower(const model_t* m, const void* key, size_t klen, uint64_t snap)
{
    size_t lo = 0, hi = m->n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int c = bcmp2(mkey(m, mid), m->e[mid].klen, key, klen);
        if (c < 0 || (!c && m->e[mid].seq > snap))
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

static kv_op_t model_op(const model_t* m, size_t i)
{
    kv_op_t op;
    op.type = m->e[i].type;
    op.key = mkey(m, i);
    op.klen = m->e[i].klen;
    op.val = mval(m, i);
    op.vlen = m->e[i].vlen;
    return op;
}

static int build(const kv_env_t* env, const char* path, const model_t* m, const kv_sst_opts_t* o)
{
    kv_sstw_t* w;
    size_t i;
    int rc = kv_sstw_open(env, path, o, &w);
    if (rc != KV_OK)
        return rc;
    for (i = 0; i < m->n; i++) {
        kv_op_t op = model_op(m, i);
        rc = kv_sstw_add(w, &op, m->e[i].seq);
        if (rc != KV_OK) {
            kv_sstw_abort(w);
            return rc;
        }
    }
    return kv_sstw_finish(w);
}

/* Keeps adding and calls finish after a failure: the writer must keep returning it. */
static int build_stubborn(const kv_env_t* env, const char* path, const model_t* m, const kv_sst_opts_t* o)
{
    kv_sstw_t* w;
    size_t i;
    int rc = kv_sstw_open(env, path, o, &w), first = KV_OK, end;
    if (rc != KV_OK)
        return rc;
    for (i = 0; i < m->n; i++) {
        kv_op_t op = model_op(m, i);
        rc = kv_sstw_add(w, &op, m->e[i].seq);
        FK_CHECK(first == KV_OK || rc == first, "add %zu after a failure gives %d", i, rc);
        if (first == KV_OK)
            first = rc;
    }
    end = kv_sstw_finish(w);
    FK_CHECK(first == KV_OK || end == first, "finish after a failed add gives %d", end);
    return end;
}

static int same(const kv_op_t* op, uint64_t seq, const model_t* m, size_t i)
{
    return op->type == m->e[i].type && seq == m->e[i].seq && !bcmp2(op->key, op->klen, mkey(m, i), m->e[i].klen) &&
        !bcmp2(op->val, op->vlen, mval(m, i), m->e[i].vlen);
}

/* The whole table through one iterator; returns the first non-OK code (KV_NOTFOUND for a clean end). */
static int scan(kv_sst_t* t, const model_t* m, size_t* count)
{
    kv_sst_iter_t* it;
    kv_op_t op;
    uint64_t seq;
    size_t i = 0;
    int rc = kv_sst_iter_new(t, &it);
    if (rc != KV_OK)
        return rc;
    while ((rc = kv_sst_iter_next(it, &op, &seq)) == KV_OK) {
        if (m)
            FK_CHECK(i < m->n && same(&op, seq, m, i), "scan entry %zu differs from the model", i);
        i++;
    }
    kv_sst_iter_free(it);
    if (count)
        *count = i;
    return rc;
}

static void check_target(kv_sst_t* t, kv_sst_iter_t* it, const model_t* m, const uint8_t* key, size_t klen,
    uint64_t snap)
{
    size_t at = model_lower(m, key, klen, snap), k;
    kv_op_t op;
    uint64_t seq;
    int rc = kv_sst_iter_seek(it, key, klen, snap);
    FK_CHECK(rc == KV_OK, "seek rc %d", rc);
    for (k = 0; k < 3; k++) {
        rc = kv_sst_iter_next(it, &op, &seq);
        if (at + k < m->n)
            FK_CHECK(rc == KV_OK && same(&op, seq, m, at + k), "seek(%zu bytes, %llu) step %zu rc %d", klen,
                (unsigned long long)snap, k, rc);
        else
            FK_CHECK(rc == KV_NOTFOUND, "past the end: rc %d", rc);
    }
    rc = kv_sst_get(t, key, klen, snap, &op, &seq);
    if (at < m->n && !bcmp2(mkey(m, at), m->e[at].klen, key, klen))
        FK_CHECK(rc == KV_OK && same(&op, seq, m, at), "get rc %d want entry %zu", rc, at);
    else
        FK_CHECK(rc == KV_NOTFOUND, "get of an absent version: rc %d", rc);
}

static void check_table(const kv_env_t* env, const char* path, const model_t* m, fk_rng_t* r, size_t probes)
{
    kv_sst_t* t;
    kv_sst_iter_t* it;
    kv_sst_info_t info;
    size_t count, i, step = m->n > probes ? m->n / probes : 1;
    uint8_t key[402];
    int rc = kv_sst_open(env, path, &t);
    FK_CHECK(rc == KV_OK, "open rc %d (n %zu)", rc, m->n);
    if (rc != KV_OK)
        return;
    kv_sst_info(t, &info);
    FK_CHECK(info.entries == m->n && info.max_seq == m->max_seq && !info.blocks == !m->n, "info %llu/%llu n %zu",
        (unsigned long long)info.entries, (unsigned long long)info.max_seq, m->n);
    rc = scan(t, m, &count);
    FK_CHECK(rc == KV_NOTFOUND && count == m->n, "scan rc %d count %zu of %zu", rc, count, m->n);
    FK_CHECK(kv_sst_iter_new(t, &it) == KV_OK, "iter_new");
    check_target(t, it, m, (const uint8_t*)"", 0, UINT64_MAX);
    for (i = 0; i < m->n; i += step) {
        size_t klen = m->e[i].klen;
        uint64_t seq = m->e[i].seq;
        memcpy(key, mkey(m, i), klen);
        check_target(t, it, m, key, klen, seq);
        check_target(t, it, m, key, klen, seq - 1);
        check_target(t, it, m, key, klen, UINT64_MAX);
        check_target(t, it, m, key, klen / 2, UINT64_MAX);
        key[klen] = 0;
        check_target(t, it, m, key, klen + 1, UINT64_MAX);
        if (klen) {
            key[fk_below(r, (uint32_t)klen)] ^= (uint8_t)(1u << fk_below(r, 8));
            check_target(t, it, m, key, klen, fk_next(r) % (m->max_seq + 2));
        }
    }
    memset(key, 0xff, sizeof key);
    check_target(t, it, m, key, sizeof key, 0);
    kv_sst_iter_free(it);
    kv_sst_close(t);
}

/* Reference encoder, written from the format description; d plants one defect. */
enum {
    D_NONE, D_MAGIC, D_FOOT_CRC, D_BLOCK_CRC, D_NO_SALT, D_BLOCK_TYPE, D_NR_ZERO, D_NR_HUGE, D_RESTART_OFF,
    D_RESTART_ZERO, D_RESTART_SHARED, D_RESTART_EXTRA, D_SHARED_OVER, D_REST_OVER, D_KEY_OVER, D_VLEN_OVER,
    D_OP_TWO, D_DEL_VAL, D_LEB_LONG, D_LEB_WIDE, D_ORDER, D_DUP, D_AFTER_SEP, D_SEP_SEQ, D_SEP_KEY, D_MAX_SEQ,
    D_INDEX_ORDER, D_SIZE_SHORT, D_SIZE_LONG, D_INDEX_TAIL, D_INDEX_KLEN, D_NBLOCKS_LESS, D_NBLOCKS_HUGE,
    D_ENTRIES_ZERO, D_ENTRIES_FEW, D_FILTER_K0, D_FILTER_KBIG, D_FILTER_BITS0, D_FILTER_SIZE, D_FILTER_RESERVED,
    D_FOOT_FILTER_OFF, D_FOOT_FILTER_LEN, D_FOOT_INDEX_LEN, D_FILTER_CRC, D_INDEX_CRC, D_GAP, D_EMPTY_BLOCK,
    D_TINY_BLOCK, D_RESTART_DROP, D_INDEX_WRAP, D_PADDING,
    D_FOOT_WRAP, D_COUNT, D_EMPTY_FIRST, D_ENTRIES_PHANTOM
};

static uint32_t ref_crc(uint32_t c, const uint8_t* p, size_t n)
{
    static uint32_t tab[256];
    size_t i;
    int k;
    if (!tab[1])
        for (i = 0; i < 256; i++) {
            uint32_t x = (uint32_t)i;
            for (k = 0; k < 8; k++)
                x = (x >> 1) ^ (0x82F63B78u & (0u - (x & 1)));
            tab[i] = x;
        }
    c = ~c;
    for (i = 0; i < n; i++)
        c = (c >> 8) ^ tab[(c ^ p[i]) & 255];
    return ~c;
}

static void out_le(sim_buf_t* b, uint64_t v, int n)
{
    uint8_t t[8];
    int i;
    for (i = 0; i < n; i++, v >>= 8)
        t[i] = (uint8_t)v;
    sim_put(b, b->len, t, (size_t)n);
}

static void out_leb(sim_buf_t* b, uint64_t v)
{
    uint8_t c;
    do {
        c = (uint8_t)(v & 127);
        v >>= 7;
        if (v)
            c |= 128;
        sim_put(b, b->len, &c, 1);
    } while (v);
}

/* Type byte and CRC for the block that began at start. */
static void out_seal(sim_buf_t* b, size_t start, int type, int salted, int bad)
{
    uint8_t at[8];
    uint32_t c = 0;
    int i;
    out_le(b, (uint64_t)type, 1);
    for (i = 0; i < 8; i++)
        at[i] = (uint8_t)((uint64_t)start >> (8 * i));
    if (salted)
        c = ref_crc(0, at, 8);
    c = ref_crc(c, b->p + start, b->len - start);
    out_le(b, c ^ (uint32_t)bad, 4);
}

static void ref_entry(sim_buf_t* out, const model_t* m, size_t i, size_t shared, int d)
{
    uint8_t op = (uint8_t)m->e[i].type;
    size_t rest = m->e[i].klen - shared, vlen = m->e[i].vlen;
    uint64_t seq = m->e[i].seq;
    if (d == D_SHARED_OVER)
        shared += 200;
    if (d == D_KEY_OVER)
        shared = KV_KEY_MAX;
    if (d == D_LEB_LONG) {
        out_le(out, 0x80 | (shared & 127), 1);
        out_le(out, 0, 1);
    } else {
        out_leb(out, shared);
    }
    out_leb(out, d == D_REST_OVER ? rest + 200 : rest);
    out_leb(out, d == D_VLEN_OVER ? vlen + 100000 : d == D_DEL_VAL ? 1 : vlen);
    if (d == D_OP_TWO)
        op = 2;
    if (d == D_DEL_VAL)
        op = KV_OP_DEL;
    out_le(out, op, 1);
    if (d == D_LEB_WIDE) {
        /* Ten bytes whose last one carries bit 64, so a lax decoder still reads seq. */
        int k;
        for (k = 0; k < 9; k++)
            out_le(out, ((seq >> (7 * k)) & 127) | 128, 1);
        out_le(out, 2, 1);
    } else {
        out_leb(out, seq);
    }
    sim_put(out, out->len, mkey(m, i) + (m->e[i].klen - rest), rest);
    if (d == D_DEL_VAL)
        out_le(out, 'x', 1);
    else
        sim_put(out, out->len, mval(m, i), vlen);
}

/* Entry-level defects land on the second entry of the second block, restart ones on the third restart run. */
static void ref_encode(sim_buf_t* out, const model_t* m, size_t block, uint32_t restart, uint32_t bits, int d)
{
    sim_buf_t idx = { 0 }, filt = { 0 };
    size_t i = 0, nblocks = 0, foff, fsize, ioff, isize, keys = 0, j, k;
    uint32_t nbits, kh, rs[4096];
    dyn_bloom_t bloom;
    out->len = 0;
    while (i < m->n) {
        size_t start = out->len, nr = 0, first = i, run = 0, last = i, size;
        int hit = nblocks == 1;
        while (i < m->n && out->len - start < block) {
            size_t shared = 0, src = i, at = i - first;
            int here = 0;
            if (run == restart)
                run = 0;
            if (!run)
                rs[nr++] = (uint32_t)(out->len - start);
            else
                while (shared < m->e[i - 1].klen && shared < m->e[i].klen &&
                    mkey(m, i - 1)[shared] == mkey(m, i)[shared])
                    shared++;
            if (hit && at == 1 && d >= D_SHARED_OVER && d <= D_LEB_WIDE && d != D_VLEN_OVER)
                here = d;
            if (d == D_VLEN_OVER && i == m->n - 1)
                here = d;
            if (hit && d == D_RESTART_SHARED && !run && nr == 2 && !shared)
                shared = 1;
            if (hit && d == D_ORDER && at == 1)
                src = i + 1;
            if (hit && d == D_ORDER && at == 2)
                src = i - 1;
            if (hit && d == D_DUP && at == 1)
                src = i - 1;
            if (hit && d == D_AFTER_SEP && !at)
                src = first - 1;
            if (src != i)
                shared = 0;
            ref_entry(out, m, src, shared, here);
            last = src;
            run++;
            i++;
        }
        if (!nblocks && d == D_EMPTY_FIRST) {
            out->len = start;
            nr = 0;
        }
        if (hit && d == D_RESTART_OFF && nr > 1)
            rs[1]++;
        if (hit && d == D_RESTART_ZERO)
            rs[0] = 1;
        if (hit && d == D_RESTART_EXTRA)
            rs[nr++] = (uint32_t)(out->len - start);
        if (hit && d == D_EMPTY_BLOCK) {
            out->len = start;
            nr = 1;
            rs[0] = 0;
        }
        if (hit && d == D_RESTART_DROP && nr > 1)
            memmove(rs, rs + 1, --nr * sizeof *rs);
        if (hit && d == D_TINY_BLOCK) {
            out->len = start;
            out_le(out, 0, 2);
            nr = 0;
        }
        for (j = 0; j < nr; j++)
            out_le(out, rs[j], 4);
        if (!(hit && d == D_TINY_BLOCK))
            out_le(out, hit && d == D_NR_ZERO ? 0 : hit && d == D_NR_HUGE ? 0x40000000u : (uint32_t)nr, 4);
        size = out->len - start;
        out_seal(out, start, hit && d == D_BLOCK_TYPE, !(hit && d == D_NO_SALT), hit && d == D_BLOCK_CRC);
        if (hit && d == D_GAP)
            out_le(out, 0, 1);
        out_leb(&idx, hit && d == D_INDEX_KLEN ? KV_KEY_MAX + 1u
            : m->e[last].klen + (hit && d == D_INDEX_WRAP ? 65536u : 0));
        if (i == m->n && d == D_SEP_KEY) {
            out_le(&idx, 'z', 1);
            sim_put(&idx, idx.len, mkey(m, last) + 1, m->e[last].klen ? m->e[last].klen - 1 : 0);
        } else if (nblocks == 1 && d == D_INDEX_ORDER) {
            sim_grow(&idx, idx.len + m->e[last].klen);
        } else {
            sim_put(&idx, idx.len, mkey(m, last), m->e[last].klen);
        }
        if (hit && d == D_INDEX_WRAP)
            sim_grow(&idx, idx.len + 65536);
        out_leb(&idx, m->e[last].seq + (hit && d == D_SEP_SEQ));
        out_leb(&idx, hit && d == D_SIZE_SHORT ? size - 1 : hit && d == D_SIZE_LONG ? size + 1 : size);
        nblocks++;
    }
    if (d == D_INDEX_TAIL)
        out_le(&idx, 0, 1);
    for (j = 0; j < m->n; j++)
        keys += !j || bcmp2(mkey(m, j - 1), m->e[j - 1].klen, mkey(m, j), m->e[j].klen);
    nbits = keys * bits < 64 ? 64 : (uint32_t)(keys * bits);
    kh = bits * 69 / 100 ? bits * 69 / 100 : 1;
    must(dyn_bloom_init(&bloom, nbits, kh, DYN_BLOOM_HASH_XXH, 77) ? NULL : &bloom);
    for (j = 0; j < m->n; j++) {
        uint8_t h[8];
        uint64_t x = dyn_xxh64(mkey(m, j), m->e[j].klen, 77);
        for (k = 0; k < 8; k++)
            h[k] = (uint8_t)(x >> (8 * k));
        dyn_bloom_add(&bloom, h, 8);
    }
    out_le(&filt, d == D_FILTER_BITS0 ? 0 : nbits, 4);
    out_le(&filt, d == D_FILTER_K0 ? 0 : d == D_FILTER_KBIG ? 33 : kh, 1);
    out_le(&filt, d == D_FILTER_RESERVED, 3);
    out_le(&filt, 77, 8);
    for (j = 0; j < bloom.nwords && d != D_FILTER_BITS0; j++)
        out_le(&filt, bloom.words[j], 8);
    if (d == D_FILTER_SIZE)
        out_le(&filt, 0, 8);
    dyn_bloom_free(&bloom);
    foff = out->len;
    fsize = filt.len;
    sim_put(out, out->len, filt.p, filt.len);
    out_seal(out, foff, 0, 1, d == D_FILTER_CRC);
    ioff = out->len;
    isize = idx.len;
    sim_put(out, out->len, idx.p, idx.len);
    out_seal(out, ioff, 0, 1, d == D_INDEX_CRC);
    if (d == D_PADDING)
        out_le(out, 0, 1);
    j = out->len;
    if (d == D_FOOT_WRAP) {
        /* A filter longer than the file, placed so that the layout sum wraps back to the footer. */
        fsize = 0xffffff00u;
        foff = j - fsize - isize - 10;
    }
    out_le(out, foff + (d == D_FOOT_FILTER_OFF), 8);
    out_le(out, fsize + (d == D_FOOT_FILTER_LEN), 4);
    out_le(out, isize + (d == D_FOOT_INDEX_LEN), 4);
    out_le(out, d == D_ENTRIES_ZERO ? 0 : d == D_ENTRIES_FEW ? 1 : d == D_NBLOCKS_HUGE ? UINT64_MAX
        : m->n + (d == D_ENTRIES_PHANTOM), 8);
    out_le(out, m->max_seq - (d == D_MAX_SEQ), 8);
    out_le(out, d == D_NBLOCKS_LESS ? nblocks - 1 : d == D_NBLOCKS_HUGE ? 0xfffffff0u : nblocks, 4);
    {
        uint8_t at[8];
        for (k = 0; k < 8; k++)
            at[k] = (uint8_t)((uint64_t)j >> (8 * k));
        out_le(out, ref_crc(ref_crc(0, at, 8), out->p + j, 36) ^ (uint32_t)(d == D_FOOT_CRC), 4);
    }
    sim_put(out, out->len, d == D_MAGIC ? "DYKVSST\2" : "DYKVSST\1", 8);
    free(idx.p);
    free(filt.p);
}

static void sweep(void)
{
    static const size_t sizes[] = { 0, 1, 2, 3, 15, 16, 17, 33, 100, 257, 1000, 3000 };
    static const size_t blocks[] = { 1, 64, 200, 4096, 65536 };
    static const uint32_t restarts[] = { 1, 2, 16, 100 };
    size_t a, b, iters = getenv("DYN_FUZZ_ITERS") ? (size_t)atoi(getenv("DYN_FUZZ_ITERS")) : 1, round;
    fk_case = "sweep";
    for (round = 0; round < iters; round++)
        for (a = 0; a < sizeof sizes / sizeof sizes[0]; a++)
            for (b = 0; b < sizeof blocks / sizeof blocks[0]; b++) {
                fk_rng_t r = { fk_seed + round * 1000 + a * 10 + b };
                model_t m;
                sim_t s;
                sim_buf_t ref = { 0 };
                kv_sst_opts_t o = { blocks[b], restarts[(a + b + round) % 4], 1 + fk_below(&r, 16), 77 };
                model_gen(&r, &m, sizes[a], (int)((a + b) & 1));
                sim_init(&s, 5);
                FK_CHECK(build(&s.env, TAB, &m, &o) == KV_OK, "build n %zu block %zu", m.n, o.block);
                ref_encode(&ref, &m, o.block, o.restart, o.bits, D_NONE);
                FK_CHECK(!bcmp2(ref.p, ref.len, s.f[0].cur.p, s.f[0].cur.len),
                    "bytes differ from the reference encoder: %zu vs %zu (n %zu block %zu restart %u)",
                    s.f[0].cur.len, ref.len, m.n, o.block, o.restart);
                check_table(&s.env, TAB, &m, &r, sizes[a] > 100 ? 60 : 200);
                free(ref.p);
                sim_free(&s);
                model_free(&m);
            }
}

/* Every code an opened image can end in: open, then a scan and a get of every model key. */
static int verdict(sim_t* s, const model_t* m)
{
    kv_sst_t* t;
    size_t i;
    int rc = kv_sst_open(&s->env, TAB, &t), r2;
    if (rc != KV_OK)
        return rc;
    rc = scan(t, NULL, NULL);
    for (i = 0; m && i < m->n; i++) {
        kv_op_t op;
        uint64_t seq;
        r2 = kv_sst_get(t, mkey(m, i), m->e[i].klen, m->e[i].seq, &op, &seq);
        FK_CHECK(r2 == KV_OK || r2 == KV_NOTFOUND || r2 == KV_ECORRUPT, "get rc %d", r2);
    }
    kv_sst_close(t);
    return rc;
}

/* Sorted keys k00, k01, ... with a tombstone and several versions, so every block shares prefixes. */
static void model_plain(model_t* m, size_t n)
{
    size_t i;
    memset(m, 0, sizeof *m);
    for (i = 0; i < n; i++) {
        char k[16], v[16];
        int kn = snprintf(k, sizeof k, "key-%02zu", i / 3 * 2 + 1), vn = snprintf(v, sizeof v, "value%zu", i);
        model_add(m, k, (size_t)kn, i == 4 ? KV_OP_DEL : KV_OP_PUT, 1000 - i, v, i == 4 ? 0 : (size_t)vn);
    }
    model_sort(m);
}

/* A table of one data block holding exactly these entry bytes, one restart at 0 and an all-ones filter. */
static void one_block(sim_buf_t* out, const sim_buf_t* entries, const char* sep, uint64_t seq)
{
    sim_buf_t idx = { 0 };
    size_t foff, ioff, foot, start;
    uint8_t at[8];
    int k;
    out->len = 0;
    sim_put(out, 0, entries->p, entries->len);
    out_le(out, 0, 4);
    out_le(out, 1, 4);
    out_leb(&idx, strlen(sep));
    sim_put(&idx, idx.len, sep, strlen(sep));
    out_leb(&idx, seq);
    out_leb(&idx, out->len);
    out_seal(out, 0, 0, 1, 0);
    foff = out->len;
    out_le(out, 64, 4);
    out_le(out, 1, 4);
    out_le(out, 77, 8);
    out_le(out, UINT64_MAX, 8);
    out_seal(out, foff, 0, 1, 0);
    ioff = start = out->len;
    sim_put(out, ioff, idx.p, idx.len);
    out_seal(out, start, 0, 1, 0);
    foot = out->len;
    out_le(out, foff, 8);
    out_le(out, 24, 4);
    out_le(out, idx.len, 4);
    out_le(out, 1, 8);
    out_le(out, UINT64_MAX, 8);
    out_le(out, 1, 4);
    for (k = 0; k < 8; k++)
        at[k] = (uint8_t)((uint64_t)foot >> (8 * k));
    out_le(out, ref_crc(ref_crc(0, at, 8), out->p + foot, 36), 4);
    sim_put(out, out->len, "DYKVSST\1", 8);
    free(idx.p);
}

static void put_entry(sim_buf_t* b, size_t shared, const char* rest, uint64_t seq)
{
    out_leb(b, shared);
    out_leb(b, strlen(rest));
    out_leb(b, 0);
    out_le(b, KV_OP_PUT, 1);
    out_leb(b, seq);
    sim_put(b, b->len, rest, strlen(rest));
}

/* An entry may not borrow more than the previous key has, even when stale bytes would keep every order rule. */
static void test_stale_prefix(void)
{
    sim_buf_t e = { 0 }, img = { 0 };
    int bad;
    fk_case = "stale-prefix";
    for (bad = 0; bad < 2; bad++) {
        sim_t s;
        int rc;
        e.len = 0;
        put_entry(&e, 0, "abcdefgh", 3);
        put_entry(&e, 0, "b", 2);
        put_entry(&e, bad ? 5 : 1, "z", 1);
        one_block(&img, &e, bad ? "bbcdez" : "bz", 1);
        sim_init(&s, 1);
        sim_load(&s, TAB, img.p, img.len);
        rc = verdict(&s, NULL);
        FK_CHECK(rc == (bad ? KV_ECORRUPT : KV_NOTFOUND), "shared %d: %d", bad ? 5 : 1, rc);
        sim_free(&s);
    }
    free(e.p);
    free(img.p);
}

/* Defects the reader must refuse before any data block is read. */
static int at_open(int d)
{
    return d == D_MAGIC || d == D_FOOT_CRC || d == D_SIZE_SHORT || d == D_SIZE_LONG || d == D_GAP || d == D_PADDING ||
        (d >= D_INDEX_ORDER && d <= D_INDEX_CRC && d != D_SIZE_SHORT && d != D_SIZE_LONG);
}

/* One image that must be refused by open or by the scan. */
static void expect_corrupt(const model_t* m, size_t block, const char* what)
{
    sim_buf_t img = { 0 };
    sim_t s;
    int rc;
    ref_encode(&img, m, block, 16, 10, D_NONE);
    sim_init(&s, 1);
    sim_load(&s, TAB, img.p, img.len);
    rc = verdict(&s, NULL);
    FK_CHECK(rc == KV_ECORRUPT, "%s gives %d", what, rc);
    sim_free(&s);
    free(img.p);
}

/* Images no single defect reaches: each breaks one bound while every checksum and order rule holds. */
static void test_bounds(void)
{
    model_t m;
    uint8_t* big = (uint8_t*)must(calloc(1, (size_t)KV_VAL_MAX + 1));
    sim_buf_t img = { 0 };
    sim_t s;
    fk_case = "bounds";
    memset(&m, 0, sizeof m);
    model_add(&m, "a", 1, KV_OP_PUT, 1, big, (size_t)KV_VAL_MAX + 1);
    model_add(&m, "b", 1, KV_OP_PUT, 2, "v", 1);
    expect_corrupt(&m, (size_t)1 << 28, "a value over the limit");
    model_free(&m);
    memset(big, 'a', (size_t)KV_KEY_MAX + 1);
    model_add(&m, big, (size_t)KV_KEY_MAX + 1, KV_OP_PUT, 1, "v", 1);
    model_add(&m, "b", 1, KV_OP_PUT, 2, "v", 1);
    expect_corrupt(&m, (size_t)1 << 28, "a key over the limit");
    model_free(&m);
    model_add(&m, "", 0, KV_OP_PUT, 0, "", 0);
    ref_encode(&img, &m, 64, 16, 10, D_NONE);
    sim_init(&s, 1);
    sim_load(&s, TAB, img.p, img.len);
    FK_CHECK(verdict(&s, &m) == KV_NOTFOUND, "the one-entry table itself");
    sim_free(&s);
    ref_encode(&img, &m, 64, 16, 10, D_EMPTY_FIRST);
    sim_init(&s, 1);
    sim_load(&s, TAB, img.p, img.len);
    FK_CHECK(verdict(&s, NULL) == KV_ECORRUPT, "a first block with no entry");
    sim_free(&s);
    model_free(&m);
    ref_encode(&img, &m, 64, 16, 10, D_ENTRIES_PHANTOM);
    sim_init(&s, 1);
    sim_load(&s, TAB, img.p, img.len);
    FK_CHECK(verdict(&s, NULL) == KV_ECORRUPT, "an entry count with no block");
    sim_free(&s);
    free(img.p);
    model_free(&m);
    free(big);
}

static void test_hostile(void)
{
    model_t m;
    sim_buf_t img = { 0 };
    sim_t s;
    int d;
    fk_case = "hostile";
    model_plain(&m, 40);
    for (d = 0; d < D_COUNT; d++) {
        int rc;
        ref_encode(&img, &m, 96, 3, 10, d);
        sim_init(&s, 1);
        sim_load(&s, TAB, img.p, img.len);
        biggest = 0;
        rc = verdict(&s, &m);
        FK_CHECK(biggest <= 16 * img.len + 4096, "defect %d asks for %zu bytes", d, biggest);
        FK_CHECK(rc == (d == D_NONE ? KV_NOTFOUND : KV_ECORRUPT), "defect %d gives %d", d, rc);
        if (at_open(d)) {
            kv_sst_t* t;
            FK_CHECK(kv_sst_open(&s.env, TAB, &t) == KV_ECORRUPT, "defect %d passes open", d);
        }
        sim_free(&s);
    }
    free(img.p);
    model_free(&m);
}

/* A block that fails its check must not leave the cursor claiming the block it overwrote. */
static void test_bad_block(void)
{
    model_t m;
    kv_sst_opts_t o = { 64, 4, 10, 0 };
    sim_t s;
    kv_sst_t* t;
    kv_op_t op;
    uint64_t seq;
    size_t at = 0, i;
    fk_case = "bad-block";
    model_plain(&m, 30);
    sim_init(&s, 1);
    FK_CHECK(build(&s.env, TAB, &m, &o) == KV_OK, "build");
    for (i = 0; i + 5 <= s.f[0].cur.len && !at; i++)
        if (!memcmp(s.f[0].cur.p + i, "value29", 7))
            at = i;
    FK_CHECK(at != 0, "value not found in the image");
    s.f[0].cur.p[at] ^= 1;
    FK_CHECK(kv_sst_open(&s.env, TAB, &t) == KV_OK, "open");
    for (i = 0; i < 3; i++) {
        FK_CHECK(kv_sst_get(t, mkey(&m, 0), m.e[0].klen, m.e[0].seq, &op, &seq) == KV_OK && same(&op, seq, &m, 0),
            "good block, round %zu", i);
        FK_CHECK(kv_sst_get(t, mkey(&m, 29), m.e[29].klen, m.e[29].seq, &op, &seq) == KV_ECORRUPT, "bad block");
    }
    kv_sst_close(t);
    sim_free(&s);
    model_free(&m);
}

static void test_flips(void)
{
    model_t m;
    kv_sst_opts_t o = { 64, 4, 10, 0 };
    sim_t s;
    sim_buf_t good = { 0 };
    size_t i, n, a, b;
    int bit;
    fk_case = "flips";
    model_plain(&m, 14);
    sim_init(&s, 1);
    FK_CHECK(build(&s.env, TAB, &m, &o) == KV_OK, "build");
    sim_copy(&good, &s.f[0].cur);
    FK_CHECK(verdict(&s, &m) == KV_NOTFOUND, "clean table");
    for (i = 0; i < good.len; i++)
        for (bit = 0; bit < 8; bit++) {
            s.f[0].cur.p[i] ^= (uint8_t)(1 << bit);
            FK_CHECK(verdict(&s, NULL) == KV_ECORRUPT, "flip of byte %zu bit %d accepted", i, bit);
            s.f[0].cur.p[i] ^= (uint8_t)(1 << bit);
        }
    for (n = 0; n < good.len; n++) {
        s.f[0].cur.len = n;
        FK_CHECK(verdict(&s, NULL) == KV_ECORRUPT, "cut at %zu accepted", n);
    }
    for (n = 1; n <= 60; n++) {
        sim_copy(&s.f[0].cur, &good);
        sim_grow(&s.f[0].cur, good.len + n);
        FK_CHECK(verdict(&s, NULL) == KV_ECORRUPT, "%zu trailing bytes accepted", n);
    }
    sim_copy(&s.f[0].cur, &good);
    for (a = 0; a + 1 < good.len; a += 7)
        for (b = a + 8; b + 8 <= good.len; b += 31) {
            uint8_t t[8];
            if (!memcmp(good.p + a, good.p + b, 8))
                continue;
            memcpy(t, s.f[0].cur.p + a, 8);
            memmove(s.f[0].cur.p + a, s.f[0].cur.p + b, 8);
            memcpy(s.f[0].cur.p + b, t, 8);
            FK_CHECK(verdict(&s, NULL) == KV_ECORRUPT, "swap %zu/%zu accepted", a, b);
            sim_copy(&s.f[0].cur, &good);
        }
    free(good.p);
    sim_free(&s);
    model_free(&m);
}

/* EIO at every env call of a write, then of a read; the reader continues where it was after the error. */
static void test_faults(void)
{
    model_t m;
    kv_sst_opts_t o = { 100, 3, 10, 0 };
    sim_t s;
    long k;
    int rc, done = 0, chaos;
    fk_case = "faults";
    model_plain(&m, 2000);
    for (k = 0; !done; k += k < 40 ? 1 : 3) {
        sim_init(&s, (uint64_t)k);
        s.fail_at = k;
        rc = build(&s.env, TAB, &m, &o);
        done = !s.injected;
        s.fail_at = -1;
        FK_CHECK(rc == (done ? KV_OK : KV_EIO), "fault at %ld: rc %d", k, rc);
        rc = verdict(&s, NULL);
        FK_CHECK(done ? rc == KV_NOTFOUND : rc == KV_ECORRUPT || rc == KV_EIO, "fault at %ld: left %d", k, rc);
        sim_free(&s);
    }
    for (chaos = 0; chaos < 2; chaos++) {
        sim_init(&s, 9);
        s.chaos = chaos;
        FK_CHECK(build(&s.env, TAB, &m, &o) == KV_OK, "build chaos %d", chaos);
        for (k = 0, done = 0; !done; k += k < 40 ? 1 : 5) {
            kv_sst_t* t = NULL;
            kv_sst_iter_t* it = NULL;
            kv_op_t op;
            uint64_t seq;
            size_t i = 0, errors = 0;
            s.step = 0;
            s.injected = 0;
            s.fail_at = k;
            rc = kv_sst_open(&s.env, TAB, &t);
            if (rc != KV_OK) {
                FK_CHECK(rc == KV_EIO && s.injected, "open fault at %ld: rc %d", k, rc);
                continue;
            }
            FK_CHECK(kv_sst_iter_new(t, &it) == KV_OK, "iter");
            while ((rc = kv_sst_iter_next(it, &op, &seq)) != KV_NOTFOUND && errors < 3) {
                if (rc != KV_OK) {
                    errors++;
                    continue;
                }
                FK_CHECK(i < m.n && same(&op, seq, &m, i), "after a fault at %ld entry %zu is wrong", k, i);
                i++;
            }
            FK_CHECK(i == m.n && errors == (size_t)(s.injected != 0), "fault at %ld: %zu entries, %zu errors", k, i,
                errors);
            done = !s.injected;
            s.step = 0;
            s.injected = 0;
            s.fail_at = done ? 0 : 1;
            rc = kv_sst_get(t, mkey(&m, 7), m.e[7].klen, m.e[7].seq, &op, &seq);
            s.fail_at = -1;
            FK_CHECK(rc == KV_OK || rc == KV_EIO, "get under fault: %d", rc);
            rc = kv_sst_get(t, mkey(&m, 7), m.e[7].klen, m.e[7].seq, &op, &seq);
            FK_CHECK(rc == KV_OK && same(&op, seq, &m, 7), "get after fault: %d", rc);
            s.step = 0;
            s.fail_at = 0;
            rc = kv_sst_iter_seek(it, mkey(&m, 1500), m.e[1500].klen, m.e[1500].seq);
            s.fail_at = -1;
            FK_CHECK(rc == KV_EIO, "seek under fault: %d", rc);
            FK_CHECK(kv_sst_iter_next(it, &op, &seq) == KV_EIO, "next after a failed seek hands out entries");
            FK_CHECK(kv_sst_iter_seek(it, NULL, 1, 0) == KV_EINVAL, "seek with a null key");
            rc = kv_sst_iter_seek(it, mkey(&m, 900), m.e[900].klen, m.e[900].seq);
            FK_CHECK(rc == KV_OK && kv_sst_iter_next(it, &op, &seq) == KV_OK && same(&op, seq, &m, 900), "reseek");
            kv_sst_iter_free(it);
            kv_sst_close(t);
        }
        sim_free(&s);
    }
    model_free(&m);
}

/* Power loss or a kill at every env call of a write: a finished table survives, an unfinished one never lies. */
static void test_crash(void)
{
    static const int modes[] = { SIM_KILL, SIM_LOSE_ALL, SIM_KEEP_ALL, SIM_LAST_ONLY, SIM_RANDOM };
    model_t m;
    kv_sst_opts_t o = { 512, 8, 10, 0 };
    long k;
    int done = 0;
    fk_case = "crash";
    model_plain(&m, 6000);
    for (k = 0; !done; k++) {
        sim_t s;
        size_t mode;
        int rc;
        sim_init(&s, fk_seed + (uint64_t)k);
        s.crash_at = k;
        rc = build(&s.env, TAB, &m, &o);
        done = !s.dead;
        FK_CHECK(rc == (done ? KV_OK : KV_EIO), "crash at %ld: rc %d", k, rc);
        for (mode = 0; mode < sizeof modes / sizeof modes[0]; mode++) {
            int again, tries = modes[mode] == SIM_RANDOM ? 8 : 1;
            for (again = 0; again < tries; again++) {
                sim_t c;
                kv_sst_t* t;
                sim_clone(&c, &s);
                c.rng.s = fk_seed + (uint64_t)k * 100 + (uint64_t)again;
                sim_reboot(&c, modes[mode]);
                rc = kv_sst_open(&c.env, TAB, &t);
                if (done)
                    FK_CHECK(rc == KV_OK, "finished table lost in mode %d: rc %d", modes[mode], rc);
                if (rc == KV_OK) {
                    size_t count = 0;
                    int end = scan(t, &m, &count);
                    FK_CHECK((end == KV_NOTFOUND && count == m.n) || (!done && end == KV_ECORRUPT),
                        "crash at %ld mode %d: partial table %d %zu", k, modes[mode], end, count);
                    kv_sst_close(t);
                } else {
                    FK_CHECK(rc == KV_ECORRUPT || rc == KV_EIO, "crash at %ld: open rc %d", k, rc);
                }
                sim_free(&c);
            }
        }
        sim_free(&s);
    }
    FK_CHECK(k > 5, "only %ld steps", k);
    model_free(&m);
}

/* Replacing a table: whatever survives a power loss comes from the old table alone or the new one alone. */
static void test_replace(void)
{
    model_t a, b;
    kv_sst_opts_t o = { 512, 8, 10, 0 };
    long k;
    int done = 0;
    size_t i;
    fk_case = "replace";
    model_plain(&a, 6000);
    model_plain(&b, 6000);
    for (i = 0; i < b.n; i++)
        if (b.e[i].vlen)
            b.bytes.p[b.e[i].voff] = 'V';
    for (k = 0; !done; k++) {
        sim_t s;
        int again, rc;
        sim_init(&s, fk_seed + (uint64_t)k);
        FK_CHECK(build(&s.env, TAB, &a, &o) == KV_OK, "first table");
        s.step = 0;
        s.crash_at = k;
        rc = build(&s.env, TAB, &b, &o);
        done = !s.dead;
        FK_CHECK(rc == (done ? KV_OK : KV_EIO), "crash at %ld: rc %d", k, rc);
        for (again = 0; again < 40; again++) {
            sim_t c;
            kv_sst_t* t;
            kv_sst_iter_t* it;
            kv_op_t op;
            uint64_t seq;
            size_t n = 0, olds = 0, news = 0;
            sim_clone(&c, &s);
            c.rng.s = fk_seed + (uint64_t)k * 100 + (uint64_t)again;
            sim_reboot(&c, SIM_RANDOM);
            if (kv_sst_open(&c.env, TAB, &t) == KV_OK) {
                FK_CHECK(kv_sst_iter_new(t, &it) == KV_OK, "iter");
                while ((rc = kv_sst_iter_next(it, &op, &seq)) == KV_OK && n < a.n) {
                    olds += (size_t)same(&op, seq, &a, n);
                    news += (size_t)same(&op, seq, &b, n);
                    n++;
                }
                FK_CHECK((olds == n || news == n) && (rc == KV_ECORRUPT || (rc == KV_NOTFOUND && n == a.n)),
                    "crash at %ld: %zu entries, %zu old, %zu new, rc %d", k, n, olds, news, rc);
                FK_CHECK(!done || news == a.n, "finished replacement lost");
                kv_sst_iter_free(it);
                kv_sst_close(t);
            } else {
                FK_CHECK(!done, "finished replacement unreadable");
            }
            sim_free(&c);
        }
        sim_free(&s);
    }
    model_free(&a);
    model_free(&b);
}

static void test_oom(void)
{
    model_t m;
    kv_sst_opts_t o = { 200, 4, 10, 0 };
    sim_t s;
    long k;
    int rc, done;
    fk_case = "oom";
    model_plain(&m, 3000);
    for (k = 0, done = 0; !done; k++) {
        sim_init(&s, 1);
        oom_seen = 0;
        oom_at = k;
        rc = build_stubborn(&s.env, TAB, &m, &o);
        done = oom_seen <= k;
        oom_at = -1;
        FK_CHECK(rc == (done ? KV_OK : KV_ENOMEM), "write oom at %ld: rc %d", k, rc);
        if (!done)
            FK_CHECK(verdict(&s, NULL) != KV_NOTFOUND, "write oom at %ld left a readable table", k);
        sim_free(&s);
    }
    FK_CHECK(k > 8, "writer has %ld allocation sites", k);
    sim_init(&s, 1);
    FK_CHECK(build(&s.env, TAB, &m, &o) == KV_OK, "build");
    for (k = 0, done = 0; !done; k++) {
        kv_sst_t* t = NULL;
        kv_sst_iter_t* it = NULL;
        kv_op_t op;
        uint64_t seq;
        size_t failed = 0;
        oom_seen = 0;
        oom_at = k;
        rc = kv_sst_open(&s.env, TAB, &t);
        if (rc == KV_OK) {
            rc = kv_sst_get(t, mkey(&m, 2999), m.e[2999].klen, m.e[2999].seq, &op, &seq);
            failed += rc == KV_ENOMEM;
            FK_CHECK(rc == KV_ENOMEM || (rc == KV_OK && same(&op, seq, &m, 2999)), "get oom %ld: %d", k, rc);
            rc = kv_sst_iter_new(t, &it);
            failed += rc == KV_ENOMEM;
            if (rc == KV_OK) {
                rc = kv_sst_iter_seek(it, mkey(&m, 100), m.e[100].klen, m.e[100].seq);
                failed += rc == KV_ENOMEM;
                if (rc != KV_OK) {
                    rc = kv_sst_iter_seek(it, mkey(&m, 100), m.e[100].klen, m.e[100].seq);
                    FK_CHECK(rc == KV_OK, "seek again: %d", rc);
                }
                rc = kv_sst_iter_next(it, &op, &seq);
                failed += rc == KV_ENOMEM;
                if (rc != KV_OK)
                    rc = kv_sst_iter_next(it, &op, &seq);
                FK_CHECK(rc == KV_OK && same(&op, seq, &m, 100), "next after oom %ld: %d", k, rc);
                kv_sst_iter_free(it);
            }
            kv_sst_close(t);
        } else {
            FK_CHECK(rc == KV_ENOMEM, "open oom at %ld: rc %d", k, rc);
            failed = 1;
        }
        done = oom_seen <= k;
        oom_at = -1;
        FK_CHECK(failed == (done ? 0u : 1u), "oom at %ld: %zu failures", k, failed);
    }
    FK_CHECK(k > 8, "reader has %ld allocation sites", k);
    sim_free(&s);
    model_free(&m);
}

static void test_args(void)
{
    static const kv_sst_opts_t over[] = { { KV_SST_BLOCK_SIZE_MAX + 1, 0, 0, 0 },
        { 0, KV_SST_RESTART_MAX + 1, 0, 0 }, { 0, 0, KV_SST_BITS_MAX + 1, 0 } };
    static const kv_sst_opts_t top = { KV_SST_BLOCK_SIZE_MAX, KV_SST_RESTART_MAX, KV_SST_BITS_MAX, ~0ULL };
    static uint8_t big[KV_KEY_MAX + 1];
    sim_t s;
    model_t m;
    fk_rng_t r = { 3 };
    kv_sstw_t* w;
    kv_sst_t* t;
    kv_op_t op, got;
    kv_env_t no_read;
    uint64_t seq;
    size_t i;
    fk_case = "args";
    sim_init(&s, 1);
    for (i = 0; i < sizeof over / sizeof over[0]; i++)
        FK_CHECK(kv_sstw_open(&s.env, TAB, &over[i], &w) == KV_EINVAL && !w, "opts %zu over the limit", i);
    FK_CHECK(kv_sstw_open(&s.env, "", NULL, &w) == KV_EINVAL, "empty path");
    FK_CHECK(kv_sstw_open(&s.env, NULL, NULL, &w) == KV_EINVAL, "null path");
    FK_CHECK(kv_sstw_open(&s.env, TAB, NULL, NULL) == KV_EINVAL, "null out");
    FK_CHECK(kv_sst_open(&s.env, "", &t) == KV_EINVAL && kv_sst_open(&s.env, TAB, NULL) == KV_EINVAL, "open args");
    no_read = s.env;
    no_read.open_read = NULL;
    FK_CHECK(kv_sst_open(&no_read, TAB, &t) == KV_EINVAL && !t, "env without open_read");
    FK_CHECK(kv_sst_open(&s.env, TAB, &t) == KV_EIO && errno == ENOENT, "missing file");
    FK_CHECK(kv_sstw_finish(NULL) == KV_EINVAL, "finish NULL");
    kv_sstw_abort(NULL);
    kv_sst_close(NULL);
    kv_sst_iter_free(NULL);
    model_gen(&r, &m, 50, 1);
    FK_CHECK(kv_sstw_open(&s.env, TAB, NULL, &w) == KV_OK, "open writer");
    {
        kv_sstw_t* w2;
        FK_CHECK(kv_sstw_open(&s.env, TAB, NULL, &w2) == KV_EBUSY && !w2, "second writer");
    }
    memset(&op, 0, sizeof op);
    op.type = 2;
    FK_CHECK(kv_sstw_add(w, &op, 1) == KV_EINVAL, "op type");
    op.type = KV_OP_PUT;
    op.key = big;
    op.klen = KV_KEY_MAX + 1;
    FK_CHECK(kv_sstw_add(w, &op, 1) == KV_EINVAL, "key over");
    op.klen = 1;
    op.val = big;
    op.vlen = (size_t)KV_VAL_MAX + 1;
    FK_CHECK(kv_sstw_add(w, &op, 1) == KV_EINVAL, "value over");
    op.vlen = 1;
    op.type = KV_OP_DEL;
    FK_CHECK(kv_sstw_add(w, &op, 1) == KV_EINVAL, "tombstone with a value");
    op.type = KV_OP_PUT;
    op.val = NULL;
    FK_CHECK(kv_sstw_add(w, &op, 1) == KV_EINVAL, "null value");
    op.val = big;
    op.key = NULL;
    FK_CHECK(kv_sstw_add(w, &op, 1) == KV_EINVAL, "null key");
    for (i = 0; i < m.n; i++) {
        kv_op_t cur = model_op(&m, i);
        FK_CHECK(kv_sstw_add(w, &cur, m.e[i].seq) == KV_OK, "add %zu", i);
        FK_CHECK(kv_sstw_add(w, &cur, m.e[i].seq) == KV_EINVAL, "duplicate %zu", i);
        FK_CHECK(kv_sstw_add(w, &cur, m.e[i].seq + 1) == KV_EINVAL, "newer after older %zu", i);
        if (i) {
            kv_op_t prev = model_op(&m, i - 1);
            FK_CHECK(kv_sstw_add(w, &prev, m.e[i - 1].seq) == KV_EINVAL, "backwards %zu", i);
        }
    }
    FK_CHECK(kv_sstw_finish(w) == KV_OK, "finish after refused adds");
    check_table(&s.env, TAB, &m, &r, 50);
    model_free(&m);
    memset(&m, 0, sizeof m);
    memset(big, 'k', sizeof big);
    model_add(&m, "", 0, KV_OP_PUT, UINT64_MAX, "", 0);
    model_add(&m, big, KV_KEY_MAX, KV_OP_PUT, 0, big, sizeof big);
    model_add(&m, big, KV_KEY_MAX - 1, KV_OP_DEL, 7, "", 0);
    model_sort(&m);
    FK_CHECK(build(&s.env, TAB, &m, &top) == KV_OK, "largest options and keys");
    FK_CHECK(kv_sst_open(&s.env, TAB, &t) == KV_OK, "open");
    FK_CHECK(scan(t, &m, &i) == KV_NOTFOUND && i == 3, "scan of the limits");
    FK_CHECK(kv_sst_get(t, big, KV_KEY_MAX, 5, &got, &seq) == KV_OK && got.vlen == sizeof big, "longest key");
    FK_CHECK(kv_sst_get(t, big, KV_KEY_MAX + 1, 5, &got, &seq) == KV_NOTFOUND, "key over the limit");
    FK_CHECK(kv_sst_get(t, NULL, 1, 5, &got, &seq) == KV_EINVAL, "null key");
    FK_CHECK(kv_sst_get(t, NULL, 0, UINT64_MAX, &got, NULL) == KV_OK && !got.vlen, "empty key");
    kv_sst_close(t);
    model_free(&m);
    sim_free(&s);
}

static long preads;
static const kv_env_t* under;

static ptrdiff_t count_pread(void* ud, void* f, void* buf, size_t n, uint64_t off)
{
    preads++;
    return under->pread(ud, f, buf, n, off);
}

/* No false negative, and an absent key almost never costs a block read. */
static void test_bloom(void)
{
    enum { N = 20000 };
    sim_t s;
    model_t m;
    kv_env_t env;
    kv_sst_t* t;
    kv_op_t op;
    uint64_t seq;
    char k[32];
    size_t i;
    long absent;
    fk_case = "bloom";
    memset(&m, 0, sizeof m);
    for (i = 0; i < N; i++) {
        int n = snprintf(k, sizeof k, "user:%08zu", i * 2);
        model_add(&m, k, (size_t)n, KV_OP_PUT, i + 1, "v", 1);
    }
    model_sort(&m);
    sim_init(&s, 1);
    FK_CHECK(build(&s.env, TAB, &m, NULL) == KV_OK, "build");
    under = &s.env;
    env = s.env;
    env.pread = count_pread;
    FK_CHECK(kv_sst_open(&env, TAB, &t) == KV_OK, "open");
    for (i = 0; i < N; i++)
        FK_CHECK(kv_sst_get(t, mkey(&m, i), m.e[i].klen, UINT64_MAX, &op, &seq) == KV_OK, "false negative %zu", i);
    preads = 0;
    for (i = 0; i < N; i++) {
        /* Scattered, so the reader's one loaded block cannot hide a read. */
        int n = snprintf(k, sizeof k, "user:%08zu", i * 7919 % N * 2 + 1);
        FK_CHECK(kv_sst_get(t, k, (size_t)n, UINT64_MAX, &op, &seq) == KV_NOTFOUND, "absent %zu", i);
    }
    absent = preads;
    FK_CHECK(absent < N * 3 / 100, "%ld block reads for %d absent keys", absent, N);
    kv_sst_close(t);
    sim_free(&s);
    model_free(&m);
}

static void test_flush(void)
{
    sim_t s;
    kv_db_t* db;
    kv_opts_t o = { NULL, 1 };
    kv_batch_t b;
    kv_sst_t* t;
    kv_sst_iter_t* it;
    kv_op_t op, want;
    uint64_t seq, wseq;
    fk_rng_t r = { fk_seed };
    const kv_node_t* n;
    size_t i, count = 0;
    fk_case = "flush";
    sim_init(&s, 1);
    o.env = &s.env;
    kv_batch_init(&b);
    FK_CHECK(kv_db_open("w/log", &o, &db, NULL) == KV_OK, "db");
    FK_CHECK(kv_sst_flush(&s.env, TAB, kv_db_mem(db), NULL) == KV_OK, "empty flush");
    FK_CHECK(verdict(&s, NULL) == KV_NOTFOUND, "empty table");
    for (i = 0; i < 3000; i++) {
        uint8_t key[8], val[40];
        size_t klen = fk_below(&r, 3), vlen = fk_below(&r, 40);
        fk_pick_bytes(&r, key, klen + 1, "abcdefgh");
        fk_bytes(&r, val, vlen);
        if (fk_chance(&r, 20))
            FK_CHECK(kv_batch_del(&b, key, klen + 1) == KV_OK, "del");
        else
            FK_CHECK(kv_batch_put(&b, key, klen + 1, val, vlen) == KV_OK, "put");
        if (fk_chance(&r, 30)) {
            FK_CHECK(kv_db_write(db, &b, 0) == KV_OK, "write");
            kv_batch_clear(&b);
        }
    }
    FK_CHECK(kv_db_stage(db, &b) == KV_OK, "staged, never committed");
    FK_CHECK(kv_sst_flush(&s.env, TAB, kv_db_mem(db), NULL) == KV_OK, "flush");
    FK_CHECK(kv_sst_open(&s.env, TAB, &t) == KV_OK && kv_sst_iter_new(t, &it) == KV_OK, "open");
    for (n = kv_mem_first(kv_db_mem(db)); n; n = kv_node_next(kv_db_mem(db), n), count++) {
        kv_node_read(n, &want, &wseq);
        FK_CHECK(kv_sst_iter_next(it, &op, &seq) == KV_OK && seq == wseq && op.type == want.type &&
            !bcmp2(op.key, op.klen, want.key, want.klen) && !bcmp2(op.val, op.vlen, want.val, want.vlen),
            "flushed entry %zu", count);
    }
    FK_CHECK(kv_sst_iter_next(it, &op, &seq) == KV_NOTFOUND && count > 1000, "flushed %zu", count);
    for (i = 0; i < 2000; i++) {
        uint8_t key[8];
        size_t klen = fk_below(&r, 3) + 1;
        uint64_t snap = fk_next(&r) % (kv_db_last_seq(db) + 2);
        const kv_node_t* node;
        int rc, found = 0;
        fk_pick_bytes(&r, key, klen, "abcdefgh");
        node = kv_mem_seek(kv_db_mem(db), key, klen, snap);
        if (node) {
            kv_node_read(node, &want, &wseq);
            found = !bcmp2(want.key, want.klen, key, klen);
        }
        rc = kv_sst_get(t, key, klen, snap, &op, &seq);
        FK_CHECK(found ? rc == KV_OK && seq == wseq && op.type == want.type : rc == KV_NOTFOUND, "get at snap: %d", rc);
    }
    kv_sst_iter_free(it);
    kv_sst_close(t);
    kv_batch_free(&b);
    FK_CHECK(kv_db_close(db) == KV_OK, "close");
    sim_free(&s);
}

static void test_posix(const char* dir)
{
    char path[128], other[140];
    model_t m;
    fk_rng_t r = { 11 };
    struct stat st;
    kv_sst_t *t = NULL, *t2 = NULL;
    kv_op_t op;
    uint64_t seq;
    uint8_t* val;
    size_t i;
    fk_case = "posix";
    snprintf(path, sizeof path, "%s/t.sst", dir);
    snprintf(other, sizeof other, "%s/other", dir);
    FK_CHECK(kv_sst_open(NULL, path, &t) == KV_EIO && errno == ENOENT && stat(path, &st) != 0, "open creates nothing");
    model_gen(&r, &m, 2000, 1);
    FK_CHECK(build(NULL, path, &m, NULL) == KV_OK, "build");
    FK_CHECK(stat(path, &st) == 0 && (st.st_mode & 0777) == 0600, "mode");
    check_table(NULL, path, &m, &r, 100);
    FK_CHECK(kv_sst_open(NULL, path, &t) == KV_OK && kv_sst_open(NULL, path, &t2) == KV_OK, "two readers");
    kv_sst_close(t);
    kv_sst_close(t2);
    model_free(&m);
    model_gen(&r, &m, 40, 1);
    FK_CHECK(build(NULL, path, &m, NULL) == KV_OK, "rewrite smaller");
    check_table(NULL, path, &m, &r, 20);
    FK_CHECK(kv_sst_open(NULL, dir, &t) == KV_EIO && !t, "directory");
    FK_CHECK(mkfifo(other, 0600) == 0 && kv_sst_open(NULL, other, &t) == KV_EIO, "fifo");
    unlink(other);
    unlink(path);
    model_free(&m);
    memset(&m, 0, sizeof m);
    val = (uint8_t*)must(malloc(KV_VAL_MAX));
    for (i = 0; i < KV_VAL_MAX; i += 4093)
        val[i] = (uint8_t)(i >> 12);
    model_add(&m, "a", 1, KV_OP_PUT, 2, "x", 1);
    model_add(&m, "big", 3, KV_OP_PUT, 3, val, KV_VAL_MAX);
    model_add(&m, "c", 1, KV_OP_PUT, 1, "y", 1);
    free(val);
    model_sort(&m);
    FK_CHECK(build(NULL, path, &m, NULL) == KV_OK, "largest value");
    FK_CHECK(kv_sst_open(NULL, path, &t) == KV_OK, "open");
    FK_CHECK(kv_sst_get(t, "big", 3, 9, &op, &seq) == KV_OK && same(&op, seq, &m, 1), "largest value back");
    FK_CHECK(scan(t, &m, &i) == KV_NOTFOUND && i == 3, "scan");
    kv_sst_close(t);
    unlink(path);
    model_free(&m);
}

/* A table as version 1 writes it: a format or Bloom probe change that strands old files fails here. */
static void test_golden(void)
{
    static const char hex[] =
        "000102010a6176760101020109627676000300000861626300000000100000000200000000151f49ab000302010761626476"
        "760001020106627676000000000100000000ee6e883440000000060000000700000000000000b0409430db3c4d8a00f4a363"
        "520361626308240162061a005990bddb4800000000000000180000000a00000005000000000000000a000000000000000200"
        "0000e0987efd44594b5653535401";
    static const char* keys[] = { "a", "ab", "abc", "abd", "b" };
    kv_sst_opts_t o = { 24, 2, 10, 7 };
    uint8_t img[sizeof hex / 2];
    model_t m;
    sim_t s;
    kv_sst_t* t;
    size_t i, n = (sizeof hex - 1) / 2;
    fk_case = "golden";
    for (i = 0; i < n; i++) {
        unsigned v = 0;
        if (sscanf(hex + 2 * i, "%2x", &v) != 1)
            abort();
        img[i] = (uint8_t)v;
    }
    memset(&m, 0, sizeof m);
    for (i = 0; i < 5; i++)
        model_add(&m, keys[i], strlen(keys[i]), i == 2 ? KV_OP_DEL : KV_OP_PUT, 10 - i, "vv", i == 2 ? 0 : 2);
    sim_init(&s, 1);
    FK_CHECK(build(&s.env, TAB, &m, &o) == KV_OK && !bcmp2(s.f[0].cur.p, s.f[0].cur.len, img, n), "writer bytes");
    sim_load(&s, TAB, img, n);
    FK_CHECK(kv_sst_open(&s.env, TAB, &t) == KV_OK, "open");
    for (i = 0; i < 5; i++) {
        kv_op_t op;
        uint64_t seq;
        FK_CHECK(kv_sst_get(t, keys[i], strlen(keys[i]), UINT64_MAX, &op, &seq) == KV_OK && same(&op, seq, &m, i),
            "get %s", keys[i]);
    }
    kv_sst_close(t);
    sim_free(&s);
    model_free(&m);
}

static void test_harness(void)
{
    static uint8_t in[2048];
    fk_rng_t r = { fk_seed };
    size_t i, iters = 3000u * (getenv("DYN_FUZZ_ITERS") ? (size_t)atoi(getenv("DYN_FUZZ_ITERS")) : 1);
    fk_case = "harness";
    for (i = 0; i < iters; i++) {
        size_t n = 4 + fk_size(&r, sizeof in - 4);
        fk_bytes(&r, in, n);
        LLVMFuzzerTestOneInput(in, n);
    }
}

int main(void)
{
    char dir[64];
    fk_init("test_kv_sst");
    snprintf(dir, sizeof dir, ".obj/kvsst.%d", (int)getpid());
    if (mkdir(dir, 0700) != 0) {
        printf("FAIL mkdir %s\n", dir);
        return 1;
    }
    sweep();
    test_golden();
    test_hostile();
    test_bounds();
    test_stale_prefix();
    test_flips();
    test_bad_block();
    test_args();
    test_faults();
    test_crash();
    test_replace();
    test_oom();
    test_bloom();
    test_flush();
    test_posix(dir);
    test_harness();
    rmdir(dir);
    return fk_done("test_kv_sst");
}
