#include "kv-int.h"
#include "kv-sst.h"
#include "kv-cache.h"
#include "../ds/ds-bloom-filter.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdlib.h>

#define KV_NOBLK UINT32_MAX
#define KV_BUF_KEEP ((size_t)4 << 20)

typedef struct {
    uint64_t off, seq;
    uint32_t size, koff;
    uint16_t klen;
} kv_ix_t;

/* own and key belong to the cursor, pin is its reference on a cached block; buf is one or the other until it moves. */
typedef struct {
    const uint8_t* buf;
    uint8_t* own;
    uint8_t* key;
    kv_blk_t* pin;
    size_t cap, kcap, klen;
    uint64_t seq;
    uint32_t blk, at, end, nrestart;
} kv_cur_t;

typedef struct {
    size_t shared, rest, vlen, key, val, next;
    uint64_t seq;
    int type;
} kv_ent_t;

struct kv_sst {
    const kv_env_t* env;
    void* file;
    /* map is an immutable PROT_READ mmap of file (NULL when using pread); unmapped when refs hits 0. */
    uint8_t* map;
    size_t map_size;
    _Atomic int advise_seq;
    /* refs starts at 1 for the opener and increments per live iterator; munmap and close happen at 0. */
    _Atomic uint32_t refs;
    kv_ix_t* ix;
    const uint8_t* ixbuf;
    uint8_t* ixbuf_own;
    uint32_t nblocks;
    uint64_t entries, max_seq, size;
    dyn_bloom_t bloom;
    kv_cache_t* cache;
    uint64_t id;
    kv_cur_t cur;
};

struct kv_sst_iter {
    kv_sst_t* t;
    kv_cur_t c;
    uint32_t blk;
    int err;
};

static int kv_grow(uint8_t** p, size_t* cap, size_t need)
{
    uint8_t* q;
    size_t n = need < 64 ? 64 : need + need / 8;
    if (need <= *cap && (*cap <= KV_BUF_KEEP || need > *cap / 4))
        return KV_OK;
    q = (uint8_t*)realloc(*p, n);
    if (!q)
        return KV_ENOMEM;
    *p = q;
    *cap = n;
    return KV_OK;
}

static const uint8_t* kv_map_slice(const kv_sst_t* t, uint64_t off, size_t size)
{
    if (off > t->map_size || size > t->map_size - off || KV_SST_TRAIL > t->map_size - off - size)
        return NULL;
    return t->map + off;
}

static int kv_block_verify(uint64_t off, const uint8_t* p, size_t size)
{
    if (p[size] != 0 || dyn_ld32le(p + size + 1) != kv_sst_crc(off, p, size + 1))
        return KV_ECORRUPT;
    return KV_OK;
}

/* p holds size + KV_SST_TRAIL bytes. */
static int kv_block_fill(const kv_sst_t* t, uint64_t off, size_t size, uint8_t* p)
{
    if (t->map) {
        const uint8_t* src = kv_map_slice(t, off, size);
        if (!src)
            return KV_ECORRUPT;
        memcpy(p, src, size + KV_SST_TRAIL);
    } else {
        int rc = kv_io_read(t->env, t->file, p, size + KV_SST_TRAIL, off);
        if (rc != KV_OK)
            return rc;
    }
    return kv_block_verify(off, p, size);
}

static int kv_block_read(const kv_sst_t* t, uint64_t off, size_t size, uint8_t** buf, size_t* cap)
{
    int rc = kv_grow(buf, cap, size + KV_SST_TRAIL);
    return rc == KV_OK ? kv_block_fill(t, off, size, *buf) : rc;
}

static inline __attribute__((always_inline)) int kv_ent_parse(const uint8_t* p, size_t end, size_t at, kv_ent_t* e)
{
    uint64_t shared, rest, vlen;
    if (kv_leb_get(p, end, &at, &shared) || kv_leb_get(p, end, &at, &rest) || kv_leb_get(p, end, &at, &vlen) ||
        at >= end)
        return -1;
    e->type = p[at++];
    if (kv_leb_get(p, end, &at, &e->seq) || shared > KV_KEY_MAX || rest > KV_KEY_MAX - shared || vlen > KV_VAL_MAX ||
        (e->type != KV_OP_PUT && (e->type != KV_OP_DEL || vlen)) || rest > end - at || vlen > end - at - rest)
        return -1;
    e->shared = (size_t)shared;
    e->rest = (size_t)rest;
    e->vlen = (size_t)vlen;
    e->key = at;
    e->val = at + e->rest;
    e->next = e->val + e->vlen;
    return 0;
}

static int kv_cur_apply(kv_cur_t* c, const kv_ent_t* e)
{
    int rc = kv_grow(&c->key, &c->kcap, e->shared + e->rest + 1);
    if (rc != KV_OK)
        return rc;
    if (e->rest)
        memcpy(c->key + e->shared, c->buf + e->key, e->rest);
    c->klen = e->shared + e->rest;
    c->seq = e->seq;
    return KV_OK;
}

static int kv_before(const uint8_t* k, size_t klen, uint64_t seq, const void* key, size_t n, uint64_t snap)
{
    int c = kv_cmp(k, klen, key, n);
    return c < 0 || (!c && seq > snap);
}

static int kv_block_check(const kv_sst_t* t, kv_cur_t* c, uint32_t i, size_t size)
{
    const kv_ix_t* ix = &t->ix[i];
    uint32_t nr, ri = 0;
    size_t end, at = 0;
    int have = i > 0, rc;
    if (size < 4)
        return KV_ECORRUPT;
    nr = dyn_ld32le(c->buf + size - 4);
    if (nr > (size - 4) / 4)
        return KV_ECORRUPT;
    end = size - 4 - (size_t)nr * 4;
    c->klen = 0;
    if (have) {
        rc = kv_grow(&c->key, &c->kcap, (size_t)t->ix[i - 1].klen + 1);
        if (rc != KV_OK)
            return rc;
        c->klen = t->ix[i - 1].klen;
        c->seq = t->ix[i - 1].seq;
        if (c->klen)
            memcpy(c->key, t->ixbuf + t->ix[i - 1].koff, c->klen);
    }
    while (at < end) {
        kv_ent_t e;
        int restart;
        if (kv_ent_parse(c->buf, end, at, &e))
            return KV_ECORRUPT;
        restart = ri < nr && dyn_ld32le(c->buf + end + (size_t)ri * 4) == at;
        if ((restart ? e.shared != 0 : !at) || e.shared > c->klen || e.seq > t->max_seq)
            return KV_ECORRUPT;
        if (have) {
            int d = kv_cmp(c->buf + e.key, e.rest, c->key + e.shared, c->klen - e.shared);
            if (d < 0 || (!d && e.seq >= c->seq))
                return KV_ECORRUPT;
        }
        rc = kv_cur_apply(c, &e);
        if (rc != KV_OK)
            return rc;
        have = 1;
        ri += (uint32_t)restart;
        at = e.next;
    }
    if (!at || ri != nr || c->seq != ix->seq || kv_cmp(c->key, c->klen, t->ixbuf + ix->koff, ix->klen))
        return KV_ECORRUPT;
    c->end = (uint32_t)end;
    c->nrestart = nr;
    return KV_OK;
}

static void kv_cur_unpin(const kv_sst_t* t, kv_cur_t* c)
{
    if (c->pin)
        kv_cache_release(t->cache, c->pin);
    c->pin = NULL;
}

/* A block enters the cache only after its check; without memory for one the cursor's own buffer serves. */
static int kv_cur_fetch(const kv_sst_t* t, kv_cur_t* c, uint32_t i)
{
    size_t size = t->ix[i].size;
    kv_blk_t* b = NULL;
    int rc;
    if (t->cache) {
        b = kv_cache_get(t->cache, t->id, i);
        if (b) {
            c->pin = b;
            c->buf = b->data;
            c->end = b->end;
            c->nrestart = b->nrestart;
            return KV_OK;
        }
        b = kv_cache_blk(t->cache, size + KV_SST_TRAIL);
    }
    if (b) {
        rc = kv_block_fill(t, t->ix[i].off, size, b->data);
        c->buf = b->data;
    } else if (t->map) {
        const uint8_t* src = kv_map_slice(t, t->ix[i].off, size);
        rc = src ? kv_block_verify(t->ix[i].off, src, size) : KV_ECORRUPT;
        c->buf = src;
    } else {
        rc = kv_block_read(t, t->ix[i].off, size, &c->own, &c->cap);
        c->buf = c->own;
    }
    if (rc == KV_OK)
        rc = kv_block_check(t, c, i, size);
    if (!b)
        return rc;
    if (rc != KV_OK) {
        kv_cache_release(t->cache, b);
        return rc;
    }
    b->end = c->end;
    b->nrestart = c->nrestart;
    kv_cache_add(t->cache, b, t->id, i);
    c->pin = b;
    return KV_OK;
}

static int kv_cur_load(const kv_sst_t* t, kv_cur_t* c, uint32_t i)
{
    int rc;
    if (c->blk == i)
        return KV_OK;
    c->blk = KV_NOBLK;
    kv_cur_unpin(t, c);
    rc = kv_cur_fetch(t, c, i);
    if (rc != KV_OK)
        return rc;
    c->blk = i;
    c->at = 0;
    c->klen = 0;
    return KV_OK;
}

/* Makes c->key the key of e, whose shared bytes are the first ones of the target. */
static int kv_cur_place(kv_cur_t* c, const kv_ent_t* e, const void* key)
{
    int rc = kv_grow(&c->key, &c->kcap, e->shared + e->rest + 1);
    if (rc != KV_OK)
        return rc;
    if (e->shared)
        memcpy(c->key, key, e->shared);
    return kv_cur_apply(c, e);
}

static int kv_cur_seek(kv_cur_t* c, const void* key, size_t klen, uint64_t snap)
{
    uint32_t lo = 0, hi = c->nrestart - 1;
    const uint8_t* rst = c->buf + c->end;
    size_t same = 0;
    kv_ent_t e;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo + 1) / 2;
        if (kv_ent_parse(c->buf, c->end, dyn_ld32le(rst + (size_t)mid * 4), &e))
            return KV_ECORRUPT;
        if (kv_before(c->buf + e.key, e.rest, e.seq, key, klen, snap))
            lo = mid;
        else
            hi = mid - 1;
    }
    c->at = dyn_ld32le(rst + (size_t)lo * 4);
    c->klen = 0;
    /* same is how far the entry before shares the target: an entry that shares more with it is still below. */
    while (c->at < c->end) {
        size_t n, i = 0;
        if (kv_ent_parse(c->buf, c->end, c->at, &e))
            return KV_ECORRUPT;
        if (e.shared <= same) {
            const uint8_t *rest = c->buf + e.key, *want = klen ? (const uint8_t*)key + e.shared : (const uint8_t*)"";
            int below;
            n = e.rest < klen - e.shared ? e.rest : klen - e.shared;
            while (i < n && rest[i] == want[i])
                i++;
            below = i < n ? rest[i] < want[i] : e.rest < klen - e.shared || (e.rest == klen - e.shared && e.seq > snap);
            if (!below)
                return kv_cur_place(c, &e, key);
            same = e.shared + i;
        }
        c->at = (uint32_t)e.next;
    }
    return KV_OK;
}

static int kv_cur_seek_get(kv_cur_t* c, const void* key, size_t klen, uint64_t snap, kv_op_t* op, uint64_t* seq)
{
    const uint8_t* rst = c->buf + c->end;
    uint32_t lo = 0, hi = c->nrestart - 1;
    size_t same = 0;
    kv_ent_t e;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo + 1) / 2;
        if (kv_ent_parse(c->buf, c->end, dyn_ld32le(rst + (size_t)mid * 4), &e))
            return KV_ECORRUPT;
        if (kv_before(c->buf + e.key, e.rest, e.seq, key, klen, snap))
            lo = mid;
        else
            hi = mid - 1;
    }
    c->at = dyn_ld32le(rst + (size_t)lo * 4);
    while (c->at < c->end) {
        size_t n, i = 0;
        if (kv_ent_parse(c->buf, c->end, c->at, &e))
            return KV_ECORRUPT;
        if (e.shared <= same) {
            const uint8_t *rest = c->buf + e.key, *want = klen ? (const uint8_t*)key + e.shared : (const uint8_t*)"";
            size_t tail = klen - e.shared;
            int below;
            n = e.rest < tail ? e.rest : tail;
            while (i < n && rest[i] == want[i])
                i++;
            below = i < n ? rest[i] < want[i] : e.rest < tail || (e.rest == tail && e.seq > snap);
            if (!below) {
                if (i == n && e.rest == tail) {
                    op->type = e.type;
                    op->key = (const uint8_t*)key;
                    op->klen = klen;
                    op->val = c->buf + e.val;
                    op->vlen = e.vlen;
                    if (seq)
                        *seq = e.seq;
                    return KV_OK;
                }
                return KV_NOTFOUND;
            }
            same = e.shared + i;
        }
        c->at = (uint32_t)e.next;
    }
    return KV_NOTFOUND;
}

static int kv_cur_entry(kv_cur_t* c, kv_op_t* op, uint64_t* seq, size_t* next)
{
    kv_ent_t e;
    int rc;
    if (kv_ent_parse(c->buf, c->end, c->at, &e))
        return KV_ECORRUPT;
    rc = kv_cur_apply(c, &e);
    if (rc != KV_OK)
        return rc;
    op->type = e.type;
    op->key = c->key;
    op->klen = c->klen;
    op->val = c->buf + e.val;
    op->vlen = e.vlen;
    if (seq)
        *seq = e.seq;
    *next = e.next;
    return KV_OK;
}

static void kv_cur_free(const kv_sst_t* t, kv_cur_t* c)
{
    kv_cur_unpin(t, c);
    free(c->own);
    free(c->key);
}

static uint32_t kv_find_block(const kv_sst_t* t, const void* key, size_t klen, uint64_t snap)
{
    uint32_t lo = 0, hi = t->nblocks;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        const kv_ix_t* ix = &t->ix[mid];
        if (kv_before(t->ixbuf + ix->koff, ix->klen, ix->seq, key, klen, snap))
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

static int kv_load_filter(kv_sst_t* t, uint64_t off, size_t size)
{
    uint8_t* own = NULL;
    const uint8_t* p = NULL;
    size_t cap = 0;
    uint32_t nbits, k, i;
    int rc;
    if (t->map) {
        p = kv_map_slice(t, off, size);
        rc = p ? kv_block_verify(off, p, size) : KV_ECORRUPT;
    } else {
        rc = kv_block_read(t, off, size, &own, &cap);
        p = own;
    }
    if (rc == KV_OK) {
        nbits = dyn_ld32le(p);
        k = p[4];
        if (!nbits || nbits > DYN_BLOOM_MAX_BITS || !k || k > DYN_BLOOM_MAX_HASHES || p[5] || p[6] || p[7] ||
            size != KV_SST_FILTER_HDR + (size_t)((nbits + 63) / 64) * 8)
            rc = KV_ECORRUPT;
        else if (dyn_bloom_init(&t->bloom, nbits, k, DYN_BLOOM_HASH_XXH, dyn_ld64le(p + 8)) != 0)
            rc = KV_ENOMEM;
        else
            for (i = 0; i < t->bloom.nwords; i++)
                t->bloom.words[i] = dyn_ld64le(p + KV_SST_FILTER_HDR + (size_t)i * 8);
    }
    free(own);
    return rc;
}

static int kv_load_index(kv_sst_t* t, uint64_t off, size_t size, uint64_t data_end)
{
    size_t cap = 0, at = 0;
    uint64_t next = 0;
    uint32_t i;
    int rc;
    if (t->map) {
        const uint8_t* src = kv_map_slice(t, off, size);
        rc = src ? kv_block_verify(off, src, size) : KV_ECORRUPT;
        t->ixbuf = src;
    } else {
        rc = kv_block_read(t, off, size, &t->ixbuf_own, &cap);
        t->ixbuf = t->ixbuf_own;
    }
    if (rc != KV_OK)
        return rc;
    t->ix = (kv_ix_t*)calloc(t->nblocks ? t->nblocks : 1, sizeof *t->ix);
    if (!t->ix)
        return KV_ENOMEM;
    for (i = 0; i < t->nblocks; i++) {
        kv_ix_t* ix = &t->ix[i];
        uint64_t klen, bsize;
        if (kv_leb_get(t->ixbuf, size, &at, &klen) || klen > KV_KEY_MAX || klen > size - at)
            return KV_ECORRUPT;
        ix->koff = (uint32_t)at;
        ix->klen = (uint16_t)klen;
        at += (size_t)klen;
        if (kv_leb_get(t->ixbuf, size, &at, &ix->seq) || kv_leb_get(t->ixbuf, size, &at, &bsize) ||
            bsize > KV_SST_BLOCK_MAX)
            return KV_ECORRUPT;
        if (i && !kv_before(t->ixbuf + ix[-1].koff, ix[-1].klen, ix[-1].seq, t->ixbuf + ix->koff, ix->klen, ix->seq))
            return KV_ECORRUPT;
        ix->off = next;
        ix->size = (uint32_t)bsize;
        next += bsize + KV_SST_TRAIL;
    }
    return at == size && next == data_end ? KV_OK : KV_ECORRUPT;
}

static int kv_sst_load(kv_sst_t* t)
{
    uint8_t f[KV_SST_FOOT];
    uint64_t body, foff, fsize, isize, msz = 0;
    void* map;
    int rc;
    map = kv_env_mmap_ro(t->env, t->file, &msz);
    if (map) {
        t->map = (uint8_t*)map;
        t->map_size = (size_t)msz;
        t->size = msz;
    } else if (t->env->size(t->env->ud, t->file, &t->size) != 0) {
        return KV_EIO;
    }
    if (t->size < KV_SST_FOOT)
        return KV_ECORRUPT;
    body = t->size - KV_SST_FOOT;
    if (t->map) {
        memcpy(f, t->map + body, sizeof f);
    } else {
        rc = kv_io_read(t->env, t->file, f, sizeof f, body);
        if (rc != KV_OK)
            return rc;
    }
    if (memcmp(f + 40, KV_SST_MAGIC, 8) || dyn_ld32le(f + 36) != kv_sst_crc(body, f, 36))
        return KV_ECORRUPT;
    foff = dyn_ld64le(f);
    fsize = dyn_ld32le(f + 8);
    isize = dyn_ld32le(f + 12);
    t->entries = dyn_ld64le(f + 16);
    t->max_seq = dyn_ld64le(f + 24);
    t->nblocks = dyn_ld32le(f + 32);
    if (fsize < KV_SST_FILTER_HDR || foff > body || body - foff != fsize + isize + 2 * KV_SST_TRAIL ||
        t->nblocks > isize / 3 || !t->nblocks != !t->entries || t->entries < t->nblocks)
        return KV_ECORRUPT;
    rc = kv_load_filter(t, foff, (size_t)fsize);
    if (rc != KV_OK)
        return rc;
    return kv_load_index(t, foff + fsize + KV_SST_TRAIL, (size_t)isize, foff);
}

int kv_sst_open(const kv_env_t* env, const char* path, kv_sst_t** out)
{
    kv_sst_t* t;
    int rc, err;
    if (!out)
        return KV_EINVAL;
    *out = NULL;
    if (!env)
        env = kv_env_posix();
    if (!path || !*path || !env->open_read)
        return KV_EINVAL;
    t = (kv_sst_t*)calloc(1, sizeof *t);
    if (!t)
        return KV_ENOMEM;
    t->env = env;
    t->cur.blk = KV_NOBLK;
    atomic_init(&t->refs, 1u);
    t->file = env->open_read(env->ud, path);
    if (!t->file) {
        rc = errno == ENOMEM ? KV_ENOMEM : KV_EIO;
        err = errno;
        free(t);
        errno = err;
        return rc;
    }
    rc = kv_sst_load(t);
    if (rc != KV_OK) {
        err = errno;
        kv_sst_close(t);
        errno = err;
        return rc;
    }
    *out = t;
    return KV_OK;
}

static void kv_sst_unref(kv_sst_t* t)
{
    if (!t)
        return;
    if (atomic_fetch_sub_explicit(&t->refs, 1u, memory_order_acq_rel) != 1u)
        return;
    kv_cur_free(t, &t->cur);
    if (t->map)
        kv_env_munmap_ro(t->map, t->map_size);
    t->env->close(t->env->ud, t->file);
    if (t->cache)
        kv_cache_purge(t->cache, t->id);
    dyn_bloom_free(&t->bloom);
    free(t->ix);
    free(t->ixbuf_own);
    free(t);
}

void kv_sst_close(kv_sst_t* t)
{
    kv_sst_unref(t);
}

void kv_sst_advise(kv_sst_t* t, int sequential)
{
    int seq = sequential != 0;
    if (!t || !t->map || atomic_load_explicit(&t->advise_seq, memory_order_relaxed) == seq)
        return;
    kv_env_madvise_ro(t->map, t->map_size, seq);
    atomic_store_explicit(&t->advise_seq, seq, memory_order_relaxed);
}

void kv_sst_use_cache(kv_sst_t* t, kv_cache_t* cache)
{
    if (t->cache || !cache)
        return;
    t->cache = cache;
    t->id = kv_cache_id(cache);
}

void kv_sst_info(const kv_sst_t* t, kv_sst_info_t* out)
{
    out->entries = t->entries;
    out->max_seq = t->max_seq;
    out->blocks = t->nblocks;
    out->bytes = t->size;
}

void kv_sst_last(const kv_sst_t* t, const uint8_t** key, size_t* klen)
{
    *key = t->nblocks ? t->ixbuf + t->ix[t->nblocks - 1].koff : NULL;
    *klen = t->nblocks ? t->ix[t->nblocks - 1].klen : 0;
}

static int kv_may_hold(const kv_sst_t* t, const void* key, size_t klen, kv_probe_t* p)
{
    if (!p->set || p->seed != t->bloom.seed) {
        uint8_t h[8];
        uint64_t kh = (p->have_hash && p->key_seed == t->bloom.seed) ? p->key_hash : kv_sst_hash(key, klen, t->bloom.seed);
        dyn_st64le(h, kh);
        dyn_bloom_hashes(&t->bloom, h, sizeof h, &p->h1, &p->h2);
        p->seed = t->bloom.seed;
        p->set = 1;
    }
    return dyn_bloom_test_hashes(&t->bloom, p->h1, p->h2);
}

int kv_sst_get(kv_sst_t* t, const void* key, size_t klen, uint64_t snap, kv_op_t* op, uint64_t* seq)
{
    kv_probe_t probe = { 0, 0, 0, 0, 0, 0, 0 };
    if (!key && klen)
        return KV_EINVAL;
    if (klen > KV_KEY_MAX)
        return KV_NOTFOUND;
    return kv_sst_get_probed(t, key, klen, snap, &probe, op, seq);
}

int kv_sst_get_probed(kv_sst_t* t, const void* key, size_t klen, uint64_t snap, kv_probe_t* probe, kv_op_t* op,
    uint64_t* seq)
{
    uint32_t i;
    int rc;
    if (__builtin_expect(atomic_load_explicit(&t->advise_seq, memory_order_relaxed), 0))
        kv_sst_advise(t, 0);
    if (!kv_may_hold(t, key, klen, probe))
        return KV_NOTFOUND;
    i = kv_find_block(t, key, klen, snap);
    if (i == t->nblocks)
        return KV_NOTFOUND;
    rc = kv_cur_load(t, &t->cur, i);
    if (rc == KV_OK)
        rc = kv_cur_seek_get(&t->cur, key, klen, snap, op, seq);
    if (rc != KV_OK) {
        t->cur.blk = KV_NOBLK;
        kv_cur_unpin(t, &t->cur);
    }
    return rc;
}

int kv_sst_get_copy_probed(kv_sst_t* t, const void* key, size_t klen, uint64_t snap, kv_probe_t* probe,
    kv_sst_val_cb_t cb, void* cb_ud, int* out_type, uint64_t* seq)
{
    uint32_t i;
    int rc;
    kv_cur_t c;
    kv_op_t op;
    if (__builtin_expect(atomic_load_explicit(&t->advise_seq, memory_order_relaxed), 0))
        kv_sst_advise(t, 0);
    if (!kv_may_hold(t, key, klen, probe))
        return KV_NOTFOUND;
    i = kv_find_block(t, key, klen, snap);
    if (i == t->nblocks)
        return KV_NOTFOUND;
    memset(&c, 0, sizeof c);
    c.blk = KV_NOBLK;
    rc = kv_cur_fetch(t, &c, i);
    if (rc == KV_OK) {
        rc = kv_cur_seek_get(&c, key, klen, snap, &op, seq);
        if (rc == KV_OK) {
            if (out_type)
                *out_type = op.type;
            if (op.type == KV_OP_PUT && cb)
                rc = cb(cb_ud, op.val, op.vlen);
        }
    }
    kv_cur_free(t, &c);
    return rc;
}

int kv_sst_iter_new(kv_sst_t* t, kv_sst_iter_t** out)
{
    kv_sst_iter_t* it = (kv_sst_iter_t*)calloc(1, sizeof *it);
    *out = it;
    if (!it)
        return KV_ENOMEM;
    atomic_fetch_add_explicit(&t->refs, 1u, memory_order_relaxed);
    it->t = t;
    it->c.blk = KV_NOBLK;
    return KV_OK;
}

int kv_sst_iter_seek(kv_sst_iter_t* it, const void* key, size_t klen, uint64_t snap)
{
    int rc;
    if (!key && klen)
        return KV_EINVAL;
    it->err = 0;
    it->blk = kv_find_block(it->t, key, klen, snap);
    if (it->blk == it->t->nblocks)
        return KV_OK;
    rc = kv_cur_load(it->t, &it->c, it->blk);
    if (rc == KV_OK)
        rc = kv_cur_seek(&it->c, key, klen, snap);
    it->err = rc;
    return rc;
}

int kv_sst_iter_next(kv_sst_iter_t* it, kv_op_t* op, uint64_t* seq)
{
    if (it->err)
        return it->err;
    while (it->blk < it->t->nblocks) {
        size_t next;
        int rc = kv_cur_load(it->t, &it->c, it->blk);
        if (rc != KV_OK)
            return rc;
        if (it->c.at < it->c.end) {
            rc = kv_cur_entry(&it->c, op, seq, &next);
            if (rc == KV_OK)
                it->c.at = (uint32_t)next;
            return rc;
        }
        it->blk++;
    }
    return KV_NOTFOUND;
}

void kv_sst_iter_free(kv_sst_iter_t* it)
{
    kv_sst_t* t;
    if (!it)
        return;
    t = it->t;
    kv_cur_free(t, &it->c);
    free(it);
    kv_sst_unref(t);
}
