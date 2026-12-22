#include "kv-int.h"
#include "kv-sst.h"

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>

#define KV_NOBLK UINT32_MAX
#define KV_BUF_KEEP ((size_t)4 << 20)
#define KV_DPART_HDR_SIZE 64u
#define KV_BLOOM_MAX_BLOCKS (1u << 23)
#define KV_BLOOM_MAX_PROBES 16u

typedef struct {
    uint64_t off, seq;
    uint32_t size, koff;
    uint16_t klen;
} kv_ix_t;

typedef struct {
    uint64_t seq, leaf_off, first_data_off;
    uint32_t leaf_size, first_blk, nblks, koff;
    uint16_t klen;
    _Atomic uint8_t loaded;
    kv_ix_t* ix;
    const uint8_t* buf;
    uint8_t* buf_own;
} kv_idx_part_t;

typedef struct {
    const uint8_t* buf;
    uint8_t* own;
    uint8_t* key;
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
    uint8_t* map;
    size_t map_size;
    _Atomic int advise_seq;
    _Atomic uint32_t refs;
    pthread_mutex_t idx_mu;
    kv_idx_part_t* top;
    const uint8_t* top_buf;
    uint8_t* top_buf_own;
    uint32_t nidx_parts;
    uint32_t nblocks;
    uint64_t top_off;
    uint32_t top_size;
    uint64_t entries, max_seq, size, data_end;
    // Zero-copy Split-Block 64B cache-line Bloom (points into map when mmap'd)
    const uint8_t* filter_body;
    uint8_t* filter_own;
    uint64_t filter_off, filter_seed;
    uint32_t filter_size, filter_nblks, filter_k;
    // 1-bit atomic per-data-partition verified bitmap (zero re-CRC / zero memcpy on hot reads)
    _Atomic uint64_t* blk_verified;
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
    if (off > t->map_size || size > t->map_size - off)
        return NULL;
    return t->map + off;
}

static int kv_trail_verify(uint64_t off, const uint8_t* p, size_t size)
{
    if (p[size] != 0 || dyn_ld32le(p + size + 1) != kv_sst_crc(off, p, size + 1))
        return KV_ECORRUPT;
    return KV_OK;
}

static int kv_trail_read(const kv_sst_t* t, uint64_t off, size_t size, uint8_t** buf, size_t* cap)
{
    int rc = kv_grow(buf, cap, size + KV_SST_TRAIL);
    if (rc != KV_OK)
        return rc;
    rc = kv_io_read(t->env, t->file, *buf, size + KV_SST_TRAIL, off);
    return rc == KV_OK ? kv_trail_verify(off, *buf, size) : rc;
}

// Fast 8-byte word-at-a-time common prefix scan for SSTable delta-encoded key comparisons
static inline size_t kv_common_prefix(const uint8_t* a, const uint8_t* b, size_t n)
{
    size_t i = 0;
    while (i + 8 <= n) {
        uint64_t wa, wb;
        memcpy(&wa, a + i, 8);
        memcpy(&wb, b + i, 8);
        uint64_t diff = wa ^ wb;
        if (diff)
            return i + ((size_t)__builtin_ctzll(diff) >> 3);
        i += 8;
    }
    while (i < n && a[i] == b[i])
        i++;
    return i;
}

static inline __attribute__((always_inline)) int kv_ent_parse(const uint8_t* p, size_t end, size_t at, kv_ent_t* e)
{
    uint64_t shared, rest, vlen;
    // Fast-path 1-byte varints (shared, rest, vlen < 128 covers >99% of entries)
    if (__builtin_expect(at + 4u <= end && (p[at] | p[at + 1u] | p[at + 2u]) < 128u, 1)) {
        shared = p[at];
        rest = p[at + 1u];
        vlen = p[at + 2u];
        e->type = p[at + 3u];
        at += 4u;
    } else {
        if (kv_leb_get(p, end, &at, &shared) || kv_leb_get(p, end, &at, &rest) || kv_leb_get(p, end, &at, &vlen) ||
            at >= end)
            return -1;
        e->type = p[at++];
    }
    if (kv_leb_get(p, end, &at, &e->seq) || shared > KV_KEY_MAX || rest > KV_KEY_MAX - shared || vlen > KV_VAL_MAX ||
        (e->type != KV_OP_PUT && !(e->type == KV_OP_DEL && !vlen) && !(e->type == KV_OP_VREF && vlen == KV_VREF_SIZE)) ||
        rest > end - at || vlen > end - at - rest)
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

static int kv_dpart_decode_hdr(const uint8_t* p, uint64_t off, size_t expect_size, uint32_t expect_id,
    kv_dpart_hdr_t* h)
{
    if (expect_size < KV_DPART_HDR_SIZE + 4u)
        return KV_ECORRUPT;
    if (memcmp(p, KV_DPART_MAGIC, 8) != 0)
        return KV_ECORRUPT;
    if (dyn_ld32le(p + 60) != kv_sst_crc(off, p, 60u))
        return KV_ECORRUPT;
    h->part_id = dyn_ld32le(p + 8);
    h->flags = dyn_ld32le(p + 12);
    h->nentries = dyn_ld32le(p + 16);
    h->nrestarts = dyn_ld32le(p + 20);
    h->data_end = dyn_ld32le(p + 24);
    h->part_bytes = dyn_ld32le(p + 28);
    h->min_seq = dyn_ld64le(p + 32);
    h->max_seq = dyn_ld64le(p + 40);
    h->bloom64 = dyn_ld64le(p + 48);
    h->data_crc32c = dyn_ld32le(p + 56);
    h->hdr_crc32c = dyn_ld32le(p + 60);
    if (h->part_id != expect_id || h->flags != 0 || !h->nentries || !h->nrestarts ||
        h->part_bytes != expect_size || h->data_end < KV_DPART_HDR_SIZE || h->data_end > h->part_bytes ||
        h->nrestarts > (h->part_bytes - h->data_end) / 4u ||
        h->data_end + (uint64_t)h->nrestarts * 4u != h->part_bytes || h->min_seq > h->max_seq)
        return KV_ECORRUPT;
    if (h->data_crc32c != kv_sst_crc(off + KV_DPART_HDR_SIZE, p + KV_DPART_HDR_SIZE, h->part_bytes - KV_DPART_HDR_SIZE))
        return KV_ECORRUPT;
    return KV_OK;
}

static int kv_leaf_load(kv_sst_t* t, uint32_t pi)
{
    kv_idx_part_t* lp = &t->top[pi];
    size_t cap = 0, at = 0;
    uint64_t next;
    const uint8_t* prev_k = NULL;
    size_t prev_kl = 0;
    uint64_t prev_seq = 0;
    int have_prev = pi > 0;
    const uint8_t* buf;
    uint8_t* own = NULL;
    kv_ix_t* ix;
    int rc;
    if (atomic_load_explicit(&lp->loaded, memory_order_acquire))
        return KV_OK;
    pthread_mutex_lock(&t->idx_mu);
    if (atomic_load_explicit(&lp->loaded, memory_order_relaxed)) {
        pthread_mutex_unlock(&t->idx_mu);
        return KV_OK;
    }
    if (t->map) {
        buf = kv_map_slice(t, lp->leaf_off, (size_t)lp->leaf_size + KV_SST_TRAIL);
        rc = buf ? kv_trail_verify(lp->leaf_off, buf, lp->leaf_size) : KV_ECORRUPT;
    } else {
        rc = kv_trail_read(t, lp->leaf_off, lp->leaf_size, &own, &cap);
        buf = own;
    }
    if (rc != KV_OK) {
        free(own);
        pthread_mutex_unlock(&t->idx_mu);
        return rc;
    }
    ix = (kv_ix_t*)calloc(lp->nblks ? lp->nblks : 1u, sizeof *ix);
    if (!ix) {
        free(own);
        pthread_mutex_unlock(&t->idx_mu);
        return KV_ENOMEM;
    }
    if (have_prev) {
        prev_k = t->top_buf + t->top[pi - 1u].koff;
        prev_kl = t->top[pi - 1u].klen;
        prev_seq = t->top[pi - 1u].seq;
    }
    next = lp->first_data_off;
    for (uint32_t j = 0; j < lp->nblks; j++) {
        kv_ix_t* e = &ix[j];
        uint64_t klen, bsize;
        if (kv_leb_get(buf, lp->leaf_size, &at, &klen) || klen > KV_KEY_MAX || klen > lp->leaf_size - at) {
            rc = KV_ECORRUPT;
            break;
        }
        e->koff = (uint32_t)at;
        e->klen = (uint16_t)klen;
        at += (size_t)klen;
        if (kv_leb_get(buf, lp->leaf_size, &at, &e->seq) || kv_leb_get(buf, lp->leaf_size, &at, &bsize) ||
            bsize < KV_DPART_HDR_SIZE + 4u || bsize > KV_SST_BLOCK_MAX || e->seq > t->max_seq ||
            next > t->data_end || bsize > t->data_end - next) {
            rc = KV_ECORRUPT;
            break;
        }
        if (have_prev && !kv_before(prev_k, prev_kl, prev_seq, buf + e->koff, e->klen, e->seq)) {
            rc = KV_ECORRUPT;
            break;
        }
        e->off = next;
        e->size = (uint32_t)bsize;
        next += bsize;
        prev_k = buf + e->koff;
        prev_kl = e->klen;
        prev_seq = e->seq;
        have_prev = 1;
    }
    if (rc == KV_OK) {
        uint64_t expect_end = (pi + 1u < t->nidx_parts) ? t->top[pi + 1u].first_data_off : t->data_end;
        const kv_ix_t* last = &ix[lp->nblks - 1u];
        if (at != lp->leaf_size || next != expect_end || last->seq != lp->seq ||
            kv_cmp(buf + last->koff, last->klen, t->top_buf + lp->koff, lp->klen) != 0)
            rc = KV_ECORRUPT;
    }
    if (rc != KV_OK) {
        free(ix);
        free(own);
        pthread_mutex_unlock(&t->idx_mu);
        return rc;
    }
    lp->ix = ix;
    lp->buf = buf;
    lp->buf_own = own;
    atomic_store_explicit(&lp->loaded, 1u, memory_order_release);
    pthread_mutex_unlock(&t->idx_mu);
    return KV_OK;
}

static uint32_t kv_find_leaf_for_blk(const kv_sst_t* t, uint32_t blk)
{
    uint32_t lo = 0, hi = t->nidx_parts;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (t->top[mid].first_blk + t->top[mid].nblks <= blk)
            lo = mid + 1u;
        else
            hi = mid;
    }
    return lo;
}

static int kv_get_ix(kv_sst_t* t, uint32_t blk, uint32_t* out_pi, uint32_t* out_li)
{
    uint32_t pi = kv_find_leaf_for_blk(t, blk);
    int rc;
    if (pi >= t->nidx_parts)
        return KV_ECORRUPT;
    rc = kv_leaf_load(t, pi);
    if (rc != KV_OK)
        return rc;
    *out_pi = pi;
    *out_li = blk - t->top[pi].first_blk;
    return KV_OK;
}

static int kv_block_check(const kv_sst_t* t, uint32_t pi, uint32_t li, const uint8_t* part_ptr,
    const kv_dpart_hdr_t* h, kv_cur_t* scratch)
{
    const kv_idx_part_t* lp = &t->top[pi];
    const kv_ix_t* ix = &lp->ix[li];
    const uint8_t* entries = part_ptr + KV_DPART_HDR_SIZE;
    size_t end = (size_t)h->data_end - KV_DPART_HDR_SIZE, at = 0;
    uint32_t nr = h->nrestarts, ri = 0, nent = 0;
    uint64_t min_seq = UINT64_MAX, max_seq = 0, b64 = 0;
    const uint8_t* prev_k = NULL;
    size_t prev_kl = 0;
    uint64_t prev_seq = 0;
    int have = 0, rc;
    if (li > 0) {
        prev_k = lp->buf + lp->ix[li - 1u].koff;
        prev_kl = lp->ix[li - 1u].klen;
        prev_seq = lp->ix[li - 1u].seq;
        have = 1;
    } else if (pi > 0) {
        prev_k = t->top_buf + t->top[pi - 1u].koff;
        prev_kl = t->top[pi - 1u].klen;
        prev_seq = t->top[pi - 1u].seq;
        have = 1;
    }
    scratch->buf = entries;
    scratch->klen = 0;
    if (have) {
        rc = kv_grow(&scratch->key, &scratch->kcap, prev_kl + 1u);
        if (rc != KV_OK)
            return rc;
        scratch->klen = prev_kl;
        scratch->seq = prev_seq;
        if (prev_kl)
            memcpy(scratch->key, prev_k, prev_kl);
    }
    while (at < end) {
        kv_ent_t e;
        int restart;
        if (kv_ent_parse(entries, end, at, &e))
            return KV_ECORRUPT;
        restart = ri < nr && dyn_ld32le(entries + end + (size_t)ri * 4u) == at;
        if ((restart ? e.shared != 0 : !at) || e.shared > scratch->klen || e.seq > t->max_seq)
            return KV_ECORRUPT;
        if (have) {
            int d = kv_cmp(entries + e.key, e.rest, scratch->key + e.shared, scratch->klen - e.shared);
            if (d < 0 || (!d && e.seq >= scratch->seq))
                return KV_ECORRUPT;
        }
        rc = kv_cur_apply(scratch, &e);
        if (rc != KV_OK)
            return rc;
        if (e.seq < min_seq)
            min_seq = e.seq;
        if (e.seq > max_seq)
            max_seq = e.seq;
        b64 |= kv_bloom64_mask(kv_sst_hash(scratch->key, scratch->klen, t->filter_seed));
        nent++;
        have = 1;
        ri += (uint32_t)restart;
        at = e.next;
    }
    if (!at || ri != nr || nent != h->nentries || min_seq != h->min_seq || max_seq != h->max_seq ||
        b64 != h->bloom64 || scratch->seq != ix->seq ||
        kv_cmp(scratch->key, scratch->klen, lp->buf + ix->koff, ix->klen) != 0)
        return KV_ECORRUPT;
    return KV_OK;
}

static inline int kv_blk_is_verified(const kv_sst_t* t, uint32_t blk)
{
    return (atomic_load_explicit(&t->blk_verified[blk >> 6], memory_order_acquire) & (1ull << (blk & 63u))) != 0;
}

static inline void kv_blk_mark_verified(kv_sst_t* t, uint32_t blk)
{
    atomic_fetch_or_explicit(&t->blk_verified[blk >> 6], 1ull << (blk & 63u), memory_order_release);
}

static int kv_cur_fetch(kv_sst_t* t, kv_cur_t* c, uint32_t blk)
{
    uint32_t pi, li;
    const kv_ix_t* ix;
    kv_dpart_hdr_t h;
    const uint8_t* part;
    int rc = kv_get_ix(t, blk, &pi, &li);
    if (rc != KV_OK)
        return rc;
    ix = &t->top[pi].ix[li];
    if (t->map) {
        part = kv_map_slice(t, ix->off, ix->size);
        if (!part)
            return KV_ECORRUPT;
        if (kv_blk_is_verified(t, blk)) {
            c->buf = part + KV_DPART_HDR_SIZE;
            c->end = dyn_ld32le(part + 24) - KV_DPART_HDR_SIZE;
            c->nrestart = dyn_ld32le(part + 20);
            return KV_OK;
        }
        rc = kv_dpart_decode_hdr(part, ix->off, ix->size, blk, &h);
        if (rc == KV_OK)
            rc = kv_block_check(t, pi, li, part, &h, c);
        if (rc != KV_OK)
            return rc;
        kv_blk_mark_verified(t, blk);
        c->buf = part + KV_DPART_HDR_SIZE;
        c->end = h.data_end - KV_DPART_HDR_SIZE;
        c->nrestart = h.nrestarts;
        return KV_OK;
    }
    rc = kv_grow(&c->own, &c->cap, ix->size);
    if (rc != KV_OK)
        return rc;
    rc = kv_io_read(t->env, t->file, c->own, ix->size, ix->off);
    if (rc != KV_OK)
        return rc;
    rc = kv_dpart_decode_hdr(c->own, ix->off, ix->size, blk, &h);
    if (rc == KV_OK)
        rc = kv_block_check(t, pi, li, c->own, &h, c);
    if (rc != KV_OK)
        return rc;
    c->buf = c->own + KV_DPART_HDR_SIZE;
    c->end = h.data_end - KV_DPART_HDR_SIZE;
    c->nrestart = h.nrestarts;
    return KV_OK;
}

static int kv_cur_load(kv_sst_t* t, kv_cur_t* c, uint32_t blk)
{
    int rc;
    if (c->blk == blk)
        return KV_OK;
    c->blk = KV_NOBLK;
    rc = kv_cur_fetch(t, c, blk);
    if (rc != KV_OK)
        return rc;
    c->blk = blk;
    c->at = 0;
    c->klen = 0;
    return KV_OK;
}

static int kv_cur_place(kv_cur_t* c, const kv_ent_t* e, const void* key)
{
    int rc = kv_grow(&c->key, &c->kcap, e->shared + e->rest + 1u);
    if (rc != KV_OK)
        return rc;
    if (e->shared)
        memcpy(c->key, key, e->shared);
    return kv_cur_apply(c, e);
}

static int kv_cur_seek(kv_cur_t* c, const void* key, size_t klen, uint64_t snap)
{
    uint32_t lo = 0, hi = c->nrestart - 1u;
    const uint8_t* rst = c->buf + c->end;
    size_t same = 0;
    kv_ent_t e;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo + 1u) / 2u;
        if (kv_ent_parse(c->buf, c->end, dyn_ld32le(rst + (size_t)mid * 4u), &e))
            return KV_ECORRUPT;
        if (kv_before(c->buf + e.key, e.rest, e.seq, key, klen, snap))
            lo = mid;
        else
            hi = mid - 1u;
    }
    c->at = dyn_ld32le(rst + (size_t)lo * 4u);
    c->klen = 0;
    while (c->at < c->end) {
        size_t n, i = 0;
        if (kv_ent_parse(c->buf, c->end, c->at, &e))
            return KV_ECORRUPT;
        if (e.shared <= same) {
            const uint8_t* rest = c->buf + e.key;
            const uint8_t* want = klen ? (const uint8_t*)key + e.shared : (const uint8_t*)"";
            int below;
            n = e.rest < klen - e.shared ? e.rest : klen - e.shared;
            i = kv_common_prefix(rest, want, n);
            below = i < n ? rest[i] < want[i]
                          : e.rest < klen - e.shared || (e.rest == klen - e.shared && e.seq > snap);
            if (!below)
                return kv_cur_place(c, &e, key);
            same = e.shared + i;
        }
        c->at = (uint32_t)e.next;
    }
    return KV_OK;
}

static int kv_seek_get_slice(const uint8_t* buf, uint32_t end, uint32_t nrestart, const void* key, size_t klen,
    uint64_t snap, kv_op_t* op, uint64_t* seq)
{
    const uint8_t* rst = buf + end;
    uint32_t lo = 0, hi = nrestart - 1u, at;
    size_t same = 0;
    kv_ent_t e;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo + 1u) / 2u;
        if (kv_ent_parse(buf, end, dyn_ld32le(rst + (size_t)mid * 4u), &e))
            return KV_ECORRUPT;
        if (kv_before(buf + e.key, e.rest, e.seq, key, klen, snap))
            lo = mid;
        else
            hi = mid - 1u;
    }
    at = dyn_ld32le(rst + (size_t)lo * 4u);
    while (at < end) {
        size_t n, i = 0;
        if (kv_ent_parse(buf, end, at, &e))
            return KV_ECORRUPT;
        if (e.shared <= same) {
            const uint8_t* rest = buf + e.key;
            const uint8_t* want = klen ? (const uint8_t*)key + e.shared : (const uint8_t*)"";
            size_t tail = klen - e.shared;
            int below;
            n = e.rest < tail ? e.rest : tail;
            i = kv_common_prefix(rest, want, n);
            below = i < n ? rest[i] < want[i] : e.rest < tail || (e.rest == tail && e.seq > snap);
            if (!below) {
                if (i == n && e.rest == tail) {
                    op->type = e.type;
                    op->key = (const uint8_t*)key;
                    op->klen = klen;
                    op->val = buf + e.val;
                    op->vlen = e.vlen;
                    if (seq)
                        *seq = e.seq;
                    return KV_OK;
                }
                return KV_NOTFOUND;
            }
            same = e.shared + i;
        }
        at = (uint32_t)e.next;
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

static void kv_cur_free(kv_cur_t* c)
{
    free(c->own);
    free(c->key);
}

static int kv_find_block(kv_sst_t* t, const void* key, size_t klen, uint64_t snap, uint32_t* out_blk,
    uint32_t* out_pi, uint32_t* out_li)
{
    uint32_t lo = 0, hi = t->nidx_parts;
    kv_idx_part_t* lp;
    int rc;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        const kv_idx_part_t* p = &t->top[mid];
        if (kv_before(t->top_buf + p->koff, p->klen, p->seq, key, klen, snap))
            lo = mid + 1u;
        else
            hi = mid;
    }
    if (lo == t->nidx_parts) {
        *out_blk = t->nblocks;
        return KV_OK;
    }
    rc = kv_leaf_load(t, lo);
    if (rc != KV_OK)
        return rc;
    lp = &t->top[lo];
    {
        uint32_t blo = 0, bhi = lp->nblks;
        while (blo < bhi) {
            uint32_t mid = blo + (bhi - blo) / 2u;
            const kv_ix_t* ix = &lp->ix[mid];
            if (kv_before(lp->buf + ix->koff, ix->klen, ix->seq, key, klen, snap))
                blo = mid + 1u;
            else
                bhi = mid;
        }
        *out_pi = lo;
        *out_li = blo;
        *out_blk = lp->first_blk + blo;
    }
    return KV_OK;
}

static int kv_load_filter(kv_sst_t* t, uint64_t off, size_t size, uint32_t expect_has_bloom)
{
    const uint8_t* p = NULL;
    size_t cap = 0;
    uint32_t nfb, k;
    int rc;
    if (size < KV_SST_FILTER_HDR)
        return KV_ECORRUPT;
    if (t->map) {
        p = kv_map_slice(t, off, size + KV_SST_TRAIL);
        rc = p ? kv_trail_verify(off, p, size) : KV_ECORRUPT;
    } else {
        rc = kv_trail_read(t, off, size, &t->filter_own, &cap);
        p = t->filter_own;
    }
    if (rc != KV_OK)
        return rc;
    nfb = dyn_ld32le(p);
    k = p[5];
    if (p[4] != KV_BLOOM_FMT_SPLIT || !k || k > KV_BLOOM_MAX_PROBES || p[6] || p[7] || nfb > KV_BLOOM_MAX_BLOCKS ||
        size != KV_SST_FILTER_HDR + (size_t)nfb * 64u || (nfb > 0) != (expect_has_bloom != 0))
        return KV_ECORRUPT;
    t->filter_off = off;
    t->filter_size = (uint32_t)size;
    t->filter_nblks = nfb;
    t->filter_k = k;
    t->filter_seed = dyn_ld64le(p + 8);
    t->filter_body = nfb ? p + KV_SST_FILTER_HDR : NULL;
    return KV_OK;
}

static int kv_load_top_index(kv_sst_t* t, uint64_t off, size_t size, uint64_t leaf_start)
{
    size_t cap = 0, at = 0;
    uint64_t next_leaf = leaf_start, next_data = 0;
    uint32_t next_blk = 0;
    int rc;
    if (t->map) {
        const uint8_t* src = kv_map_slice(t, off, size + KV_SST_TRAIL);
        rc = src ? kv_trail_verify(off, src, size) : KV_ECORRUPT;
        t->top_buf = src;
    } else {
        rc = kv_trail_read(t, off, size, &t->top_buf_own, &cap);
        t->top_buf = t->top_buf_own;
    }
    if (rc != KV_OK)
        return rc;
    if (!t->nidx_parts)
        return (at == size && leaf_start == off && t->nblocks == 0 && t->data_end == 0) ? KV_OK : KV_ECORRUPT;
    t->top = (kv_idx_part_t*)calloc(t->nidx_parts, sizeof *t->top);
    if (!t->top)
        return KV_ENOMEM;
    for (uint32_t i = 0; i < t->nidx_parts; i++) {
        kv_idx_part_t* lp = &t->top[i];
        uint64_t klen, loff, lsize, fblk, nblks, fdoff;
        if (kv_leb_get(t->top_buf, size, &at, &klen) || klen > KV_KEY_MAX || klen > size - at)
            return KV_ECORRUPT;
        lp->koff = (uint32_t)at;
        lp->klen = (uint16_t)klen;
        at += (size_t)klen;
        if (kv_leb_get(t->top_buf, size, &at, &lp->seq) || kv_leb_get(t->top_buf, size, &at, &loff) ||
            kv_leb_get(t->top_buf, size, &at, &lsize) || kv_leb_get(t->top_buf, size, &at, &fblk) ||
            kv_leb_get(t->top_buf, size, &at, &nblks) || kv_leb_get(t->top_buf, size, &at, &fdoff))
            return KV_ECORRUPT;
        if (lp->seq > t->max_seq || !nblks || nblks > t->nblocks - next_blk || fblk != next_blk ||
            loff != next_leaf || !lsize || lsize > UINT32_MAX || lsize > off - loff ||
            KV_SST_TRAIL > off - loff - lsize || (i == 0 ? fdoff != 0 : fdoff <= next_data) || fdoff >= t->data_end)
            return KV_ECORRUPT;
        if (i && !kv_before(t->top_buf + t->top[i - 1u].koff, t->top[i - 1u].klen, t->top[i - 1u].seq,
            t->top_buf + lp->koff, lp->klen, lp->seq))
            return KV_ECORRUPT;
        lp->leaf_off = loff;
        lp->leaf_size = (uint32_t)lsize;
        lp->first_blk = (uint32_t)fblk;
        lp->nblks = (uint32_t)nblks;
        lp->first_data_off = fdoff;
        next_blk += (uint32_t)nblks;
        next_leaf = loff + lsize + KV_SST_TRAIL;
        next_data = fdoff;
    }
    return (at == size && next_blk == t->nblocks && next_leaf == off) ? KV_OK : KV_ECORRUPT;
}

static int kv_sst_load(kv_sst_t* t)
{
    uint8_t f[KV_SST_FOOT];
    uint64_t body, foff, top_off, msz = 0;
    uint32_t fsize, top_size, flags;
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
    if (memcmp(f + 56, KV_SST_MAGIC, 8) != 0 || dyn_ld32le(f + 52) != kv_sst_crc(body, f, 52u))
        return KV_ECORRUPT;
    foff = dyn_ld64le(f);
    fsize = dyn_ld32le(f + 8);
    top_size = dyn_ld32le(f + 12);
    t->entries = dyn_ld64le(f + 16);
    t->max_seq = dyn_ld64le(f + 24);
    t->nblocks = dyn_ld32le(f + 32);
    t->nidx_parts = dyn_ld32le(f + 36);
    top_off = dyn_ld64le(f + 40);
    flags = dyn_ld32le(f + 48);
    if (flags > 1u || fsize < KV_SST_FILTER_HDR || foff > body || (uint64_t)fsize + KV_SST_TRAIL > body - foff ||
        top_off < foff + (uint64_t)fsize + KV_SST_TRAIL || top_off > body ||
        body - top_off != (uint64_t)top_size + KV_SST_TRAIL || (!t->nblocks != !t->entries) ||
        (!t->nidx_parts != !t->nblocks) || t->nidx_parts > t->nblocks || t->entries < t->nblocks ||
        (uint64_t)t->nblocks > foff / (KV_DPART_HDR_SIZE + 4u) ||
        (t->nidx_parts && ((uint64_t)t->nidx_parts > (uint64_t)top_size / 7u ||
            (uint64_t)t->nidx_parts > (top_off - (foff + (uint64_t)fsize + KV_SST_TRAIL)) / (1u + KV_SST_TRAIL))))
        return KV_ECORRUPT;
    t->data_end = foff;
    t->top_off = top_off;
    t->top_size = top_size;
    if (t->nblocks > 0) {
        size_t nwords = ((size_t)t->nblocks + 63u) / 64u;
        t->blk_verified = (_Atomic uint64_t*)calloc(nwords, sizeof *t->blk_verified);
        if (!t->blk_verified)
            return KV_ENOMEM;
    }
    rc = kv_load_filter(t, foff, (size_t)fsize, flags & 1u);
    if (rc != KV_OK)
        return rc;
    return kv_load_top_index(t, top_off, (size_t)top_size, foff + (uint64_t)fsize + KV_SST_TRAIL);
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
    pthread_mutex_init(&t->idx_mu, NULL);
    t->file = env->open_read(env->ud, path);
    if (!t->file) {
        rc = errno == ENOMEM ? KV_ENOMEM : KV_EIO;
        err = errno;
        pthread_mutex_destroy(&t->idx_mu);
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

void kv_sst_ref(kv_sst_t* t)
{
    if (t)
        atomic_fetch_add_explicit(&t->refs, 1u, memory_order_relaxed);
}

static void kv_sst_unref(kv_sst_t* t)
{
    if (!t)
        return;
    if (atomic_fetch_sub_explicit(&t->refs, 1u, memory_order_acq_rel) != 1u)
        return;
    kv_cur_free(&t->cur);
    if (t->top) {
        for (uint32_t i = 0; i < t->nidx_parts; i++) {
            free(t->top[i].ix);
            free(t->top[i].buf_own);
        }
        free(t->top);
    }
    free(t->top_buf_own);
    free(t->filter_own);
    free(t->blk_verified);
    if (t->map)
        kv_env_munmap_ro(t->map, t->map_size);
    if (t->file)
        t->env->close(t->env->ud, t->file);
    pthread_mutex_destroy(&t->idx_mu);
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

void kv_sst_evict_cold(kv_sst_t* t)
{
    if (t && t->map)
        kv_env_madvise_cold(t->map, t->map_size);
}

void kv_sst_preload(kv_sst_t* t)
{
    if (t && t->map)
        kv_env_madvise_preload(t->map, t->map_size);
}

uint64_t kv_sst_resident_bytes(const kv_sst_t* t)
{
    return (t && t->map) ? kv_env_resident_bytes(t->map, t->map_size) : 0;
}

uint64_t kv_sst_mapped_bytes(const kv_sst_t* t)
{
    return (t && t->map) ? (uint64_t)t->map_size : 0;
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
    if (t->nidx_parts) {
        const kv_idx_part_t* last = &t->top[t->nidx_parts - 1u];
        *key = t->top_buf + last->koff;
        *klen = last->klen;
    } else {
        *key = NULL;
        *klen = 0;
    }
}

static inline uint64_t kv_probe_hash(const kv_sst_t* t, const void* key, size_t klen, kv_probe_t* p)
{
    if (!p->have_hash || p->key_seed != t->filter_seed) {
        uint64_t kh = kv_sst_hash(key, klen, t->filter_seed);
        p->key_seed = t->filter_seed;
        p->key_hash = kh;
        p->mask64 = kv_bloom64_mask(kh);
        p->have_hash = 1;
    }
    return p->key_hash;
}

static inline int kv_sbloom_may_hold(const kv_sst_t* t, uint64_t kh)
{
    if (!t->filter_nblks)
        return 1;
    uint64_t hb = kh * 0x9e3779b97f4a7c15ULL;
    uint32_t blk, pos, delta, k = t->filter_k;
    const uint8_t* lane;
    hb ^= hb >> 33;
    blk = (uint32_t)(((uint64_t)(uint32_t)kh * (uint64_t)t->filter_nblks) >> 32);
    pos = (uint32_t)(kh >> 32);
    delta = (uint32_t)(hb >> 32) | 1u;
    lane = t->filter_body + (size_t)blk * 64u;
    for (uint32_t j = 0; j < k; j++) {
        uint32_t bit = pos & 511u;
        if (!(lane[bit >> 3] & (uint8_t)(1u << (bit & 7u))))
            return 0;
        pos += delta;
    }
    return 1;
}

int kv_sst_get(kv_sst_t* t, const void* key, size_t klen, uint64_t snap, kv_op_t* op, uint64_t* seq)
{
    kv_probe_t probe = { 0, 0, 0, 0 };
    if (!key && klen)
        return KV_EINVAL;
    if (klen > KV_KEY_MAX)
        return KV_NOTFOUND;
    return kv_sst_get_probed(t, key, klen, snap, &probe, op, seq);
}

int kv_sst_get_probed(kv_sst_t* t, const void* key, size_t klen, uint64_t snap, kv_probe_t* probe, kv_op_t* op,
    uint64_t* seq)
{
    uint32_t blk, pi, li;
    uint64_t kh;
    int rc;
    if (__builtin_expect(atomic_load_explicit(&t->advise_seq, memory_order_relaxed), 0))
        kv_sst_advise(t, 0);
    if (!t->nblocks)
        return KV_NOTFOUND;
    kh = kv_probe_hash(t, key, klen, probe);
    if (!kv_sbloom_may_hold(t, kh))
        return KV_NOTFOUND;
    rc = kv_find_block(t, key, klen, snap, &blk, &pi, &li);
    if (rc != KV_OK)
        return rc;
    if (blk == t->nblocks)
        return KV_NOTFOUND;
    rc = kv_cur_load(t, &t->cur, blk);
    if (rc == KV_OK) {
        if (t->map) {
            const uint8_t* part = t->cur.buf - KV_DPART_HDR_SIZE;
            if ((dyn_ld64le(part + 48) & probe->mask64) != probe->mask64 || snap < dyn_ld64le(part + 32))
                return KV_NOTFOUND;
        }
        rc = kv_seek_get_slice(t->cur.buf, t->cur.end, t->cur.nrestart, key, klen, snap, op, seq);
    }
    if (rc != KV_OK)
        t->cur.blk = KV_NOBLK;
    return rc;
}

int kv_sst_get_copy_probed(kv_sst_t* t, const void* key, size_t klen, uint64_t snap, kv_probe_t* probe,
    kv_sst_val_cb_t cb, void* cb_ud, int* out_type, uint64_t* seq)
{
    uint32_t blk, pi, li;
    uint64_t kh;
    kv_op_t op;
    int rc;
    if (__builtin_expect(atomic_load_explicit(&t->advise_seq, memory_order_relaxed), 0))
        kv_sst_advise(t, 0);
    if (!t->nblocks)
        return KV_NOTFOUND;
    kh = kv_probe_hash(t, key, klen, probe);
    if (!kv_sbloom_may_hold(t, kh))
        return KV_NOTFOUND;
    rc = kv_find_block(t, key, klen, snap, &blk, &pi, &li);
    if (rc != KV_OK)
        return rc;
    if (blk == t->nblocks)
        return KV_NOTFOUND;
    if (__builtin_expect(t->map != NULL, 1)) {
        const kv_ix_t* ix = &t->top[pi].ix[li];
        const uint8_t* part = kv_map_slice(t, ix->off, ix->size);
        if (!part)
            return KV_ECORRUPT;
        if (__builtin_expect(!kv_blk_is_verified(t, blk), 0)) {
            kv_dpart_hdr_t h;
            kv_cur_t scratch = { 0 };
            rc = kv_dpart_decode_hdr(part, ix->off, ix->size, blk, &h);
            if (rc == KV_OK)
                rc = kv_block_check(t, pi, li, part, &h, &scratch);
            kv_cur_free(&scratch);
            if (rc != KV_OK)
                return rc;
            kv_blk_mark_verified(t, blk);
        }
        // O(1) per-partition header skip: 64-bit bloom64 & min_seq
        if ((dyn_ld64le(part + 48) & probe->mask64) != probe->mask64 || snap < dyn_ld64le(part + 32))
            return KV_NOTFOUND;
        {
            uint64_t found_seq = 0;
            rc = kv_seek_get_slice(part + KV_DPART_HDR_SIZE, dyn_ld32le(part + 24) - KV_DPART_HDR_SIZE,
                dyn_ld32le(part + 20), key, klen, snap, &op, &found_seq);
            if (rc == KV_OK) {
                if (seq)
                    *seq = found_seq;
                if (out_type)
                    *out_type = op.type;
                if ((op.type == KV_OP_PUT || op.type == KV_OP_VREF) && cb)
                    rc = cb(cb_ud, op.type, op.val, op.vlen, found_seq);
            }
        }
        return rc;
    }
    {
        kv_cur_t c = { 0 };
        uint64_t found_seq = 0;
        c.blk = KV_NOBLK;
        rc = kv_cur_fetch(t, &c, blk);
        if (rc == KV_OK) {
            rc = kv_seek_get_slice(c.buf, c.end, c.nrestart, key, klen, snap, &op, &found_seq);
            if (rc == KV_OK) {
                if (seq)
                    *seq = found_seq;
                if (out_type)
                    *out_type = op.type;
                if ((op.type == KV_OP_PUT || op.type == KV_OP_VREF) && cb)
                    rc = cb(cb_ud, op.type, op.val, op.vlen, found_seq);
            }
        }
        kv_cur_free(&c);
        return rc;
    }
}

int kv_sst_verify(kv_sst_t* t)
{
    uint64_t sum_entries = 0;
    kv_cur_t scratch = { 0 };
    int rc = KV_OK;
    if (!t)
        return KV_EINVAL;
    // Re-verify footer, filter trail, and top-index trail CRCs against live file/mmap
    {
        uint64_t body = t->size - KV_SST_FOOT;
        if (t->map) {
            const uint8_t* f = kv_map_slice(t, body, KV_SST_FOOT);
            const uint8_t* fp = kv_map_slice(t, t->filter_off, (size_t)t->filter_size + KV_SST_TRAIL);
            const uint8_t* tp = kv_map_slice(t, t->top_off, (size_t)t->top_size + KV_SST_TRAIL);
            if (!f || memcmp(f + 56, KV_SST_MAGIC, 8) != 0 || dyn_ld32le(f + 52) != kv_sst_crc(body, f, 52u))
                return KV_ECORRUPT;
            if (!fp || kv_trail_verify(t->filter_off, fp, t->filter_size) != KV_OK)
                return KV_ECORRUPT;
            if (!tp || kv_trail_verify(t->top_off, tp, t->top_size) != KV_OK)
                return KV_ECORRUPT;
        } else {
            uint8_t f[KV_SST_FOOT];
            rc = kv_io_read(t->env, t->file, f, sizeof f, body);
            if (rc != KV_OK)
                return rc;
            if (memcmp(f + 56, KV_SST_MAGIC, 8) != 0 || dyn_ld32le(f + 52) != kv_sst_crc(body, f, 52u))
                return KV_ECORRUPT;
            rc = kv_trail_read(t, t->filter_off, t->filter_size, &scratch.own, &scratch.cap);
            if (rc != KV_OK) {
                kv_cur_free(&scratch);
                return rc;
            }
            rc = kv_trail_read(t, t->top_off, t->top_size, &scratch.own, &scratch.cap);
            if (rc != KV_OK) {
                kv_cur_free(&scratch);
                return rc;
            }
        }
    }
    for (uint32_t pi = 0; pi < t->nidx_parts; pi++) {
        kv_idx_part_t* lp = &t->top[pi];
        rc = kv_leaf_load(t, pi);
        if (rc != KV_OK)
            break;
        if (t->map) {
            const uint8_t* lbuf = kv_map_slice(t, lp->leaf_off, (size_t)lp->leaf_size + KV_SST_TRAIL);
            if (!lbuf || kv_trail_verify(lp->leaf_off, lbuf, lp->leaf_size) != KV_OK) {
                rc = KV_ECORRUPT;
                break;
            }
        } else {
            rc = kv_trail_read(t, lp->leaf_off, lp->leaf_size, &scratch.own, &scratch.cap);
            if (rc != KV_OK)
                break;
        }
        for (uint32_t li = 0; li < lp->nblks; li++) {
            const kv_ix_t* ix = &lp->ix[li];
            uint32_t blk = lp->first_blk + li;
            kv_dpart_hdr_t h;
            const uint8_t* part;
            if (t->map) {
                part = kv_map_slice(t, ix->off, ix->size);
                if (!part) {
                    rc = KV_ECORRUPT;
                    break;
                }
            } else {
                rc = kv_grow(&scratch.own, &scratch.cap, ix->size);
                if (rc != KV_OK)
                    break;
                rc = kv_io_read(t->env, t->file, scratch.own, ix->size, ix->off);
                if (rc != KV_OK)
                    break;
                part = scratch.own;
            }
            rc = kv_dpart_decode_hdr(part, ix->off, ix->size, blk, &h);
            if (rc != KV_OK)
                break;
            rc = kv_block_check(t, pi, li, part, &h, &scratch);
            if (rc != KV_OK)
                break;
            sum_entries += h.nentries;
            if (t->map)
                kv_blk_mark_verified(t, blk);
        }
        if (rc != KV_OK)
            break;
    }
    kv_cur_free(&scratch);
    if (rc != KV_OK)
        return rc;
    return sum_entries == t->entries ? KV_OK : KV_ECORRUPT;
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
    uint32_t pi, li;
    int rc;
    if (!key && klen)
        return KV_EINVAL;
    it->err = 0;
    rc = kv_find_block(it->t, key, klen, snap, &it->blk, &pi, &li);
    if (rc != KV_OK) {
        it->err = rc;
        return rc;
    }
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
    kv_cur_free(&it->c);
    free(it);
    kv_sst_unref(t);
}
