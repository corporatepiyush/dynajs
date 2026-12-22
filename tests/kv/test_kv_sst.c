/* dyna:kv Wave 1: SSTable v2 (DYKVSST2, 64B dpart hdr, Split-Block Bloom, 2-level index) + Value Slabs unit tests. */
#include <stdint.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../lib/dyn-fuzzkit.h"
#include "core/dyn-hash.h"
#include "core/dyn-kv.h"
#include "core/kv/kv-int.h"

#undef malloc
#undef calloc
#undef realloc

#include "kv_sim.h"

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

static long oom_at = -1, oom_seen;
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
#define VSL "w/v.val"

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

static void model_gen(fk_rng_t* r, model_t* m, size_t n, int wide)
{
    static const char al[] = "ab\0c\xff";
    uint64_t base = fk_chance(r, 25) ? (uint64_t)1 << (7 * fk_below(r, 9)) : 0;
    uint8_t key[400], val[300];
    size_t i, j;
    memset(m, 0, sizeof *m);
    for (i = 0; i < n; i++) {
        size_t klen = 0, vlen;
        int roll = (int)fk_below(r, 20);
        int type = roll < 3 ? KV_OP_DEL : roll < 6 ? KV_OP_VREF : KV_OP_PUT;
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
        vlen = type == KV_OP_DEL ? 0 : type == KV_OP_VREF ? KV_VREF_SIZE : fk_below(r, fk_chance(r, 3) ? 300 : 24);
        for (j = 0; j < vlen; j++)
            val[j] = (uint8_t)fk_next(r);
        model_add(m, key, klen, type, base + i * 3 + 1, val, vlen);
    }
    model_sort(m);
}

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

static int same(const kv_op_t* op, uint64_t seq, const model_t* m, size_t i)
{
    return op->type == m->e[i].type && seq == m->e[i].seq && !bcmp2(op->key, op->klen, mkey(m, i), m->e[i].klen) &&
        !bcmp2(op->val, op->vlen, mval(m, i), m->e[i].vlen);
}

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
            FK_CHECK(i < m->n && same(&op, seq, m, i), "scan entry %zu differs from model", i);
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
            FK_CHECK(rc == KV_OK && same(&op, seq, m, at + k), "seek(%zu, %llu) step %zu rc %d", klen,
                (unsigned long long)snap, k, rc);
        else
            FK_CHECK(rc == KV_NOTFOUND, "past end: rc %d", rc);
    }
    rc = kv_sst_get(t, key, klen, snap, &op, &seq);
    if (at < m->n && !bcmp2(mkey(m, at), m->e[at].klen, key, klen))
        FK_CHECK(rc == KV_OK && same(&op, seq, m, at), "get rc %d want entry %zu", rc, at);
    else
        FK_CHECK(rc == KV_NOTFOUND, "get absent: rc %d", rc);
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
    FK_CHECK(kv_sst_verify(t) == KV_OK, "verify failed");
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

static int verdict(sim_t* s)
{
    kv_sst_t* t;
    int rc = kv_sst_open(&s->env, TAB, &t);
    if (rc != KV_OK)
        return rc;
    rc = kv_sst_verify(t);
    if (rc == KV_OK)
        rc = scan(t, NULL, NULL);
    kv_sst_close(t);
    return rc;
}

static void sweep(void)
{
    static const size_t sizes[] = { 0, 1, 2, 3, 15, 16, 17, 33, 100, 257, 1000, 3000 };
    static const size_t blocks[] = { 64, 200, 4096, 65536 };
    static const size_t metas[] = { 32, 128, 16384 };
    static const uint32_t restarts[] = { 1, 2, 16, 100 };
    size_t a, b, iters = getenv("DYN_FUZZ_ITERS") ? (size_t)atoi(getenv("DYN_FUZZ_ITERS")) : 1, round;
    fk_case = "sweep";
    for (round = 0; round < iters; round++)
        for (a = 0; a < sizeof sizes / sizeof sizes[0]; a++)
            for (b = 0; b < sizeof blocks / sizeof blocks[0]; b++) {
                fk_rng_t r = { fk_seed + round * 1000 + a * 10 + b };
                model_t m;
                sim_t s;
                kv_sst_opts_t o = { blocks[b], metas[(a + b) % 3], restarts[(a + b + round) % 4],
                    1 + fk_below(&r, 16), 77, (int)((a + b) & 1) };
                model_gen(&r, &m, sizes[a], (int)((a + b) & 1));
                sim_init(&s, 5);
                FK_CHECK(build(&s.env, TAB, &m, &o) == KV_OK, "build n %zu block %zu", m.n, o.block);
                check_table(&s.env, TAB, &m, &r, sizes[a] > 100 ? 60 : 200);
                sim_free(&s);
                model_free(&m);
            }
}

static void test_flips(void)
{
    model_t m;
    kv_sst_opts_t o = { 96, 32, 4, 10, 77, 0 };
    sim_t s;
    sim_buf_t good = { 0 };
    size_t i, n;
    int bit;
    fk_case = "flips";
    model_plain(&m, 14);
    sim_init(&s, 1);
    FK_CHECK(build(&s.env, TAB, &m, &o) == KV_OK, "build");
    sim_copy(&good, &s.f[0].cur);
    FK_CHECK(verdict(&s) == KV_NOTFOUND, "clean table");
    for (i = 0; i < good.len; i++) {
        for (bit = 0; bit < 8; bit++) {
            s.f[0].cur.p[i] ^= (uint8_t)(1u << bit);
            FK_CHECK(verdict(&s) == KV_ECORRUPT, "flip of byte %zu bit %d accepted", i, bit);
            s.f[0].cur.p[i] ^= (uint8_t)(1u << bit);
        }
    }
    for (n = 0; n < good.len; n++) {
        s.f[0].cur.len = n;
        FK_CHECK(verdict(&s) == KV_ECORRUPT, "cut at %zu accepted", n);
    }
    for (n = 1; n <= 60; n++) {
        sim_copy(&s.f[0].cur, &good);
        sim_grow(&s.f[0].cur, good.len + n);
        FK_CHECK(verdict(&s) == KV_ECORRUPT, "%zu trailing bytes accepted", n);
    }
    free(good.p);
    sim_free(&s);
    model_free(&m);
}

static void test_bad_block(void)
{
    model_t m;
    kv_sst_opts_t o = { 128, 32, 4, 10, 0, 0 };
    sim_t s;
    kv_sst_t* t;
    kv_op_t op;
    uint64_t seq;
    size_t at = 0, i;
    fk_case = "bad-block";
    model_plain(&m, 30);
    sim_init(&s, 1);
    FK_CHECK(build(&s.env, TAB, &m, &o) == KV_OK, "build");
    for (i = 0; i + 7 <= s.f[0].cur.len && !at; i++)
        if (!memcmp(s.f[0].cur.p + i, "value29", 7))
            at = i;
    FK_CHECK(at != 0, "value29 not found");
    s.f[0].cur.p[at] ^= 1;
    FK_CHECK(kv_sst_open(&s.env, TAB, &t) == KV_OK, "open");
    for (i = 0; i < 3; i++) {
        FK_CHECK(kv_sst_get(t, mkey(&m, 0), m.e[0].klen, m.e[0].seq, &op, &seq) == KV_OK && same(&op, seq, &m, 0),
            "good block, round %zu", i);
        FK_CHECK(kv_sst_get(t, mkey(&m, 29), m.e[29].klen, m.e[29].seq, &op, &seq) == KV_ECORRUPT, "bad block");
    }
    FK_CHECK(kv_sst_verify(t) == KV_ECORRUPT, "verify catches bad block");
    kv_sst_close(t);
    sim_free(&s);
    model_free(&m);
}

static void test_vslab(const char* dir)
{
    char path[160];
    kv_vslabw_t* w = NULL;
    kv_vslab_t* vs = NULL;
    kv_vref_t refs[12];
    kv_vslab_info_t info;
    uint8_t* payloads[12];
    size_t lens[12] = { 0, 1, 7, 8, 9, 511, 512, 513, 4096, 8192, 32768, 65536 };
    uint8_t* scratch = NULL;
    size_t scap = 0;
    fk_case = "vslab";
    snprintf(path, sizeof path, "%s/000007.val", dir);
    FK_CHECK(kv_vslabw_open(NULL, path, 7u, KV_DEFAULT_PART_SIZE, &w) == KV_OK, "vslabw open");
    for (size_t i = 0; i < 12; i++) {
        payloads[i] = (uint8_t*)must(malloc(lens[i] ? lens[i] : 1u));
        for (size_t j = 0; j < lens[i]; j++)
            payloads[i][j] = (uint8_t)((i * 31u + j * 17u) & 0xffu);
        FK_CHECK(kv_vslabw_add(w, payloads[i], lens[i], &refs[i]) == KV_OK, "vslabw add %zu", i);
    }
    FK_CHECK(kv_vslabw_finish(w, &info) == KV_OK, "vslabw finish");
    FK_CHECK(info.total_count == 12u, "vslab count");
    FK_CHECK(kv_vslab_open(NULL, path, 7u, &vs) == KV_OK, "vslab open");
    FK_CHECK(kv_vslab_verify(vs) == KV_OK, "vslab verify");
    FK_CHECK(kv_vslab_mapped_bytes(vs) == info.file_bytes, "vslab mapped");
    for (size_t i = 0; i < 12; i++) {
        const uint8_t* ptr = NULL;
        FK_CHECK(kv_vslab_get(vs, &refs[i], &scratch, &scap, &ptr) == KV_OK, "vslab get %zu", i);
        FK_CHECK(!lens[i] || memcmp(ptr, payloads[i], lens[i]) == 0, "vslab payload %zu", i);
    }
    kv_vslab_preload(vs);
    kv_vslab_evict_cold(vs);
    kv_vslab_close(vs);
    // Bit-flip in sim vslab caught at every byte
    {
        sim_t s;
        sim_buf_t good = { 0 };
        sim_init(&s, 1);
        FK_CHECK(kv_vslabw_open(&s.env, VSL, 9u, KV_DEFAULT_PART_SIZE, &w) == KV_OK, "sim vslabw");
        FK_CHECK(kv_vslabw_add(w, (const uint8_t*)"hello", 5, &refs[0]) == KV_OK, "add 1");
        FK_CHECK(kv_vslabw_add(w, (const uint8_t*)"world12345", 10, &refs[1]) == KV_OK, "add 2");
        FK_CHECK(kv_vslabw_finish(w, &info) == KV_OK, "finish");
        sim_copy(&good, &s.f[0].cur);
        for (size_t i = 0; i < good.len; i++) {
            s.f[0].cur.p[i] ^= 0x80u;
            int rc = kv_vslab_open(&s.env, VSL, 9u, &vs);
            if (rc == KV_OK) {
                rc = kv_vslab_verify(vs);
                kv_vslab_close(vs);
            }
            FK_CHECK(rc == KV_ECORRUPT, "vslab byte %zu flip accepted", i);
            s.f[0].cur.p[i] ^= 0x80u;
        }
        free(good.p);
        sim_free(&s);
    }
    for (size_t i = 0; i < 12; i++)
        free(payloads[i]);
    free(scratch);
    unlink(path);
}

static void test_oom(void)
{
    model_t m;
    kv_sst_opts_t o = { 200, 64, 4, 10, 0, 0 };
    sim_t s;
    long k;
    int rc, done;
    fk_case = "oom";
    model_plain(&m, 800);
    for (k = 0, done = 0; !done; k++) {
        sim_init(&s, 1);
        oom_seen = 0;
        oom_at = k;
        rc = build(&s.env, TAB, &m, &o);
        done = oom_seen <= k;
        oom_at = -1;
        FK_CHECK(rc == (done ? KV_OK : KV_ENOMEM), "write oom at %ld: rc %d", k, rc);
        sim_free(&s);
    }
    sim_init(&s, 1);
    FK_CHECK(build(&s.env, TAB, &m, &o) == KV_OK, "build");
    for (k = 0, done = 0; !done; k++) {
        kv_sst_t* t = NULL;
        kv_sst_iter_t* it = NULL;
        kv_op_t op;
        uint64_t seq;
        oom_seen = 0;
        oom_at = k;
        rc = kv_sst_open(&s.env, TAB, &t);
        if (rc == KV_OK) {
            rc = kv_sst_get(t, mkey(&m, 799), m.e[799].klen, m.e[799].seq, &op, &seq);
            FK_CHECK(rc == KV_ENOMEM || (rc == KV_OK && same(&op, seq, &m, 799)), "get oom %ld: %d", k, rc);
            rc = kv_sst_iter_new(t, &it);
            if (rc == KV_OK) {
                rc = kv_sst_iter_seek(it, mkey(&m, 100), m.e[100].klen, m.e[100].seq);
                FK_CHECK(rc == KV_OK || rc == KV_ENOMEM, "seek oom %ld: %d", k, rc);
                kv_sst_iter_free(it);
            }
            kv_sst_close(t);
        } else {
            FK_CHECK(rc == KV_ENOMEM, "open oom %ld: %d", k, rc);
        }
        done = oom_seen <= k;
        oom_at = -1;
    }
    sim_free(&s);
    model_free(&m);
}

static void test_args(void)
{
    static const kv_sst_opts_t over[] = {
        { KV_SST_BLOCK_SIZE_MAX + 1, 0, 0, 0, 0, 0 },
        { 0, KV_MAX_META_PART_SIZE + 1, 0, 0, 0, 0 },
        { 0, 0, KV_SST_RESTART_MAX + 1, 0, 0, 0 },
        { 0, 0, 0, KV_SST_BITS_MAX + 1, 0, 0 },
    };
    static uint8_t big[KV_KEY_MAX + 1];
    sim_t s;
    kv_sstw_t* w;
    kv_sst_t* t;
    kv_op_t op;
    fk_case = "args";
    sim_init(&s, 1);
    for (size_t i = 0; i < sizeof over / sizeof over[0]; i++)
        FK_CHECK(kv_sstw_open(&s.env, TAB, &over[i], &w) == KV_EINVAL && !w, "over %zu", i);
    FK_CHECK(kv_sstw_open(&s.env, "", NULL, &w) == KV_EINVAL, "empty path");
    FK_CHECK(kv_sstw_open(&s.env, NULL, NULL, &w) == KV_EINVAL, "null path");
    FK_CHECK(kv_sstw_open(&s.env, TAB, NULL, NULL) == KV_EINVAL, "null out");
    FK_CHECK(kv_sst_open(&s.env, "", &t) == KV_EINVAL, "open empty");
    FK_CHECK(kv_sstw_open(&s.env, TAB, NULL, &w) == KV_OK, "open w");
    memset(&op, 0, sizeof op);
    op.type = 99;
    FK_CHECK(kv_sstw_add(w, &op, 1) == KV_EINVAL, "bad op type");
    op.type = KV_OP_VREF;
    op.key = (const uint8_t*)"a";
    op.klen = 1;
    op.val = big;
    op.vlen = 19;
    FK_CHECK(kv_sstw_add(w, &op, 1) == KV_EINVAL, "bad vref len");
    op.type = KV_OP_PUT;
    op.key = big;
    op.klen = KV_KEY_MAX + 1;
    op.vlen = 1;
    FK_CHECK(kv_sstw_add(w, &op, 1) == KV_EINVAL, "key over");
    kv_sstw_abort(w);
    sim_free(&s);
}

static long preads;
static const kv_env_t* under;

static ptrdiff_t count_pread(void* ud, void* f, void* buf, size_t n, uint64_t off)
{
    preads++;
    return under->pread(ud, f, buf, n, off);
}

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
        int n = snprintf(k, sizeof k, "user:%08zu", i * 7919 % N * 2 + 1);
        FK_CHECK(kv_sst_get(t, k, (size_t)n, UINT64_MAX, &op, &seq) == KV_NOTFOUND, "absent %zu", i);
    }
    FK_CHECK(preads < N * 3 / 100, "%ld block reads for %d absent keys", preads, N);
    kv_sst_close(t);
    sim_free(&s);
    model_free(&m);
}

static void test_flush(void)
{
    sim_t s;
    kv_mem_t* mem = kv_mem_new(12345u);
    kv_sst_t* t;
    kv_sst_iter_t* it;
    kv_op_t op, want;
    uint64_t seq, wseq;
    fk_rng_t r = { fk_seed };
    const kv_node_t* n;
    size_t i, count = 0;
    fk_case = "flush";
    sim_init(&s, 1);
    FK_CHECK(kv_sst_flush(&s.env, TAB, mem, NULL) == KV_OK, "empty flush");
    FK_CHECK(verdict(&s) == KV_NOTFOUND, "empty table");
    for (i = 0; i < 2000; i++) {
        uint8_t key[8], val[40];
        size_t klen = fk_below(&r, 3) + 1, vlen = fk_below(&r, 40);
        kv_op_t ins;
        uint32_t ref;
        fk_pick_bytes(&r, key, klen, "abcdefgh");
        fk_bytes(&r, val, vlen);
        ins.type = fk_chance(&r, 20) ? KV_OP_DEL : KV_OP_PUT;
        ins.key = key;
        ins.klen = klen;
        ins.val = val;
        ins.vlen = ins.type == KV_OP_DEL ? 0 : vlen;
        ref = kv_mem_alloc(mem, i + 1u, &ins);
        FK_CHECK(ref != 0, "mem alloc");
        kv_mem_link(mem, ref);
    }
    FK_CHECK(kv_sst_flush(&s.env, TAB, mem, NULL) == KV_OK, "flush");
    FK_CHECK(kv_sst_open(&s.env, TAB, &t) == KV_OK && kv_sst_verify(t) == KV_OK && kv_sst_iter_new(t, &it) == KV_OK,
        "open");
    for (n = kv_mem_first(mem); n; n = kv_node_next(mem, n), count++) {
        kv_node_read(n, &want, &wseq);
        FK_CHECK(kv_sst_iter_next(it, &op, &seq) == KV_OK && seq == wseq && op.type == want.type &&
            !bcmp2(op.key, op.klen, want.key, want.klen) && !bcmp2(op.val, op.vlen, want.val, want.vlen),
            "flushed entry %zu", count);
    }
    FK_CHECK(kv_sst_iter_next(it, &op, &seq) == KV_NOTFOUND && count == 2000, "flushed %zu", count);
    kv_sst_iter_free(it);
    kv_sst_close(t);
    kv_mem_free(mem);
    sim_free(&s);
}

static void test_posix(const char* dir)
{
    char path[160];
    model_t m;
    fk_rng_t r = { 11 };
    kv_sst_t *t = NULL, *t2 = NULL;
    kv_op_t op;
    uint64_t seq;
    uint8_t* val;
    size_t i;
    fk_case = "posix";
    snprintf(path, sizeof path, "%s/t.sst", dir);
    model_gen(&r, &m, 2000, 1);
    FK_CHECK(build(NULL, path, &m, NULL) == KV_OK, "build");
    check_table(NULL, path, &m, &r, 100);
    FK_CHECK(kv_sst_open(NULL, path, &t) == KV_OK && kv_sst_open(NULL, path, &t2) == KV_OK, "two readers");
    kv_sst_preload(t);
    FK_CHECK(kv_sst_mapped_bytes(t) > 0, "mapped bytes");
    kv_sst_evict_cold(t);
    kv_sst_close(t);
    kv_sst_close(t2);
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
    FK_CHECK(kv_sst_open(NULL, path, &t) == KV_OK && kv_sst_verify(t) == KV_OK, "open big");
    FK_CHECK(kv_sst_get(t, "big", 3, 9, &op, &seq) == KV_OK && same(&op, seq, &m, 1), "big back");
    kv_sst_close(t);
    unlink(path);
    model_free(&m);
}

static void test_harness(void)
{
    static uint8_t in[2048];
    fk_rng_t r = { fk_seed };
    size_t i, iters = 2000u * (getenv("DYN_FUZZ_ITERS") ? (size_t)atoi(getenv("DYN_FUZZ_ITERS")) : 1);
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
    test_flips();
    test_bad_block();
    test_vslab(dir);
    test_args();
    test_oom();
    test_bloom();
    test_flush();
    test_posix(dir);
    test_harness();
    rmdir(dir);
    return fk_done("test_kv_sst");
}
