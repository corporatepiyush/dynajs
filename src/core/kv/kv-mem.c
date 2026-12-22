#include "kv-int.h"

#include <stdlib.h>
#include <string.h>

#define KV_BLK_MIN 4096u
#define KV_BLK_MAX 65536u
#define KV_REF_BITS 13u
#define KV_BLOCKS_MAX ((1u << (32u - KV_REF_BITS)) - 1u)
#define KV_FILT_MIN 64u
#define KV_FILT_LOAD 4u
#define KV_FILT_MAX ((size_t)1 << 24)

struct kv_mem {
    uint8_t** blk;
    uint32_t nblk, blk_cap;
    uint32_t cur, cur_used, cur_cap, next_cap;
    size_t bytes;
    uint64_t rng;
    int height;
    uint32_t first[KV_HEIGHT_MAX];
    // Cached predecessor node refs per level (0 = head) for O(1) sequential tail/locality inserts
    uint32_t last_pred[KV_HEIGHT_MAX];
    // Three bits of one word per linked key (~4 keys/word); NULL or small only costs searches
    uint64_t* filt;
    size_t fwords, linked;
};

kv_mem_t* kv_mem_new(uint64_t seed)
{
    kv_mem_t* m = (kv_mem_t*)calloc(1, sizeof *m);
    if (!m)
        return NULL;
    m->next_cap = KV_BLK_MIN;
    m->rng = seed | 1;
    m->height = 1;
    return m;
}

static void kv_blk_drop(kv_mem_t* m, uint32_t keep)
{
    while (m->nblk > keep)
        free(m->blk[--m->nblk]);
}

void kv_mem_free(kv_mem_t* m)
{
    if (!m)
        return;
    kv_blk_drop(m, 0);
    free(m->blk);
    free(m->filt);
    free(m);
}

static uint64_t kv_filt_bits(uint64_t hash)
{
    return (uint64_t)1 << (hash & 63u) | (uint64_t)1 << ((hash >> 6) & 63u) | (uint64_t)1 << ((hash >> 12) & 63u);
}

static void kv_filt_add(kv_mem_t* m, const kv_node_t* n)
{
    uint64_t h = kv_sst_hash((const uint8_t*)&n->next[n->height], n->klen, KV_SST_SEED);
    m->filt[(h >> 32) & (m->fwords - 1u)] |= kv_filt_bits(h);
}

static void kv_filt_grow(kv_mem_t* m)
{
    size_t words;
    uint64_t* f;
    const kv_node_t* n;
    if (m->fwords >= KV_FILT_MAX)
        return;
    words = m->fwords ? m->fwords * 2u : KV_FILT_MIN;
    f = (uint64_t*)calloc(words, sizeof *f);
    if (!f)
        return;
    free(m->filt);
    m->filt = f;
    m->fwords = words;
    for (n = kv_mem_first(m); n; n = kv_node_next(m, n))
        kv_filt_add(m, n);
}

int kv_mem_may_hold(const kv_mem_t* m, uint64_t hash)
{
    uint64_t bits = kv_filt_bits(hash);
    return !m->filt || (m->filt[(hash >> 32) & (m->fwords - 1u)] & bits) == bits;
}

static uint8_t* kv_blk_new(kv_mem_t* m, size_t cap)
{
    uint8_t* b;
    if (m->nblk >= KV_BLOCKS_MAX)
        return NULL;
    if (m->nblk == m->blk_cap) {
        uint32_t n = m->blk_cap ? m->blk_cap * 2 : 8;
        uint8_t** p = (uint8_t**)realloc(m->blk, n * sizeof *p);
        if (!p)
            return NULL;
        m->blk = p;
        m->blk_cap = n;
    }
    b = (uint8_t*)malloc(cap);
    if (!b)
        return NULL;
    m->blk[m->nblk++] = b;
    return b;
}

static uint32_t kv_arena(kv_mem_t* m, size_t n)
{
    uint32_t ref;
    n = (n + 7u) & ~(size_t)7u;
    if (n > KV_BLK_MAX / 4) {
        if (!kv_blk_new(m, n))
            return 0;
        m->bytes += n;
        return ((m->nblk - 1) << KV_REF_BITS) + 1;
    }
    if (n > m->cur_cap - m->cur_used) {
        uint32_t cap = m->next_cap < n ? KV_BLK_MAX : m->next_cap;
        if (!kv_blk_new(m, cap))
            return 0;
        m->cur = m->nblk - 1;
        m->cur_used = 0;
        m->cur_cap = cap;
        m->next_cap = cap < KV_BLK_MAX ? cap * 2 : KV_BLK_MAX;
    }
    ref = ((m->cur << KV_REF_BITS) | (m->cur_used >> 3)) + 1;
    m->cur_used += (uint32_t)n;
    m->bytes += n;
    return ref;
}

void kv_mem_mark(const kv_mem_t* m, kv_mark_t* out)
{
    out->nblk = m->nblk;
    out->cur = m->cur;
    out->cur_used = m->cur_used;
    out->cur_cap = m->cur_cap;
    out->bytes = m->bytes;
}

void kv_mem_rewind(kv_mem_t* m, const kv_mark_t* mark)
{
    kv_blk_drop(m, mark->nblk);
    m->cur = mark->cur;
    m->cur_used = mark->cur_used;
    m->cur_cap = mark->cur_cap;
    m->bytes = mark->bytes;
}

static kv_node_t* kv_at(const kv_mem_t* m, uint32_t ref)
{
    ref--;
    return (kv_node_t*)(void*)(m->blk[ref >> KV_REF_BITS] + ((size_t)(ref & ((1u << KV_REF_BITS) - 1u)) << 3));
}

kv_node_t* kv_mem_node(const kv_mem_t* m, uint32_t ref)
{
    return ref ? kv_at(m, ref) : NULL;
}

static const uint8_t* kv_node_key(const kv_node_t* n)
{
    return (const uint8_t*)&n->next[n->height];
}

static int kv_height(kv_mem_t* m)
{
    uint64_t r = m->rng;
    int h = 1;
    r ^= r << 13;
    r ^= r >> 7;
    r ^= r << 17;
    m->rng = r;
    r >>= 32;
    while (h < KV_HEIGHT_MAX && !(r & 3)) {
        h++;
        r >>= 2;
    }
    return h;
}

uint32_t kv_mem_alloc(kv_mem_t* m, uint64_t seq, const kv_op_t* op)
{
    int h = kv_height(m);
    size_t links = (size_t)h * sizeof(uint32_t);
    uint32_t ref = kv_arena(m, sizeof(kv_node_t) + links + op->klen + op->vlen);
    kv_node_t* n = kv_mem_node(m, ref);
    uint8_t* body;
    if (!n)
        return 0;
    n->seq = seq;
    n->vlen = (uint32_t)op->vlen;
    n->klen = (uint16_t)op->klen;
    n->type = (uint8_t)op->type;
    n->height = (uint8_t)h;
    memset(n->next, 0, links);
    body = (uint8_t*)&n->next[h];
    if (op->klen)
        memcpy(body, op->key, op->klen);
    if (op->vlen)
        memcpy(body + op->klen, op->val, op->vlen);
    return ref;
}

static int kv_entry_cmp(const kv_node_t* n, const void* key, size_t klen, uint64_t seq)
{
    int c = kv_cmp(kv_node_key(n), n->klen, key, klen);
    return c ? c : (n->seq < seq) - (n->seq > seq);
}

void kv_mem_link(kv_mem_t* m, uint32_t ref)
{
    kv_node_t* n = kv_at(m, ref);
    const uint8_t* nkey = kv_node_key(n);
    uint32_t* slot[KV_HEIGHT_MAX];
    int lv, h = n->height;
    int fast = 0;

    // O(1) splice fast-path when inserting immediately after the previous linked key (sequential writes)
    if (m->last_pred[0] != 0) {
        kv_node_t* prev = kv_at(m, m->last_pred[0]);
        if (kv_entry_cmp(prev, nkey, n->klen, n->seq) < 0) {
            uint32_t nxt = prev->next[0];
            if (nxt == 0 || kv_entry_cmp(kv_at(m, nxt), nkey, n->klen, n->seq) >= 0) {
                for (lv = 0; lv < h; lv++)
                    slot[lv] = m->last_pred[lv] ? &kv_at(m, m->last_pred[lv])->next[lv] : &m->first[lv];
                fast = 1;
            }
        }
    }

    if (!fast) {
        uint32_t pred[KV_HEIGHT_MAX];
        uint32_t* links = m->first;
        uint32_t cur_ref = 0;
        uint32_t stop = 0;
        for (lv = 0; lv < KV_HEIGHT_MAX; lv++)
            pred[lv] = 0;
        for (lv = 0; lv < h; lv++)
            slot[lv] = &m->first[lv];
        for (lv = m->height - 1; lv >= 0; lv--) {
            uint32_t next;
            kv_node_t* x;
            while ((next = links[lv]) != 0 && next != stop && (x = kv_mem_node(m, next)) != NULL
                && kv_entry_cmp(x, nkey, n->klen, n->seq) < 0) {
                cur_ref = next;
                links = x->next;
            }
            stop = next;
            pred[lv] = cur_ref;
            if (lv < h)
                slot[lv] = &links[lv];
        }
        for (lv = 0; lv < KV_HEIGHT_MAX; lv++)
            m->last_pred[lv] = pred[lv];
    }

    for (lv = 0; lv < h; lv++) {
        n->next[lv] = *slot[lv];
        *slot[lv] = ref;
        m->last_pred[lv] = ref;
    }
    if (h > m->height)
        m->height = h;
    if (++m->linked > m->fwords * KV_FILT_LOAD)
        kv_filt_grow(m);
    else if (m->filt)
        kv_filt_add(m, n);
}

const kv_node_t* kv_mem_seek(const kv_mem_t* m, const void* key, size_t klen, uint64_t snap)
{
    const uint32_t* links = m->first;
    uint32_t stop = 0;
    int lv;
    for (lv = m->height - 1; lv >= 0; lv--) {
        uint32_t next;
        const kv_node_t* x;
        while ((next = links[lv]) != 0 && next != stop && (x = kv_mem_node(m, next)) != NULL
            && kv_entry_cmp(x, key, klen, snap) < 0)
            links = x->next;
        stop = next;
    }
    return kv_mem_node(m, links[0]);
}

int kv_mem_find(const kv_mem_t* m, const void* key, size_t klen, uint64_t snap, kv_op_t* op, uint64_t* out_seq)
{
    const kv_node_t* n = kv_mem_seek(m, key, klen, snap);
    if (!n || kv_cmp(kv_node_key(n), n->klen, key, klen))
        return 0;
    kv_node_read(n, op, out_seq);
    return 1;
}

const kv_node_t* kv_mem_first(const kv_mem_t* m)
{
    return kv_mem_node(m, m->first[0]);
}

const kv_node_t* kv_node_next(const kv_mem_t* m, const kv_node_t* n)
{
    return kv_mem_node(m, n->next[0]);
}

void kv_node_read(const kv_node_t* n, kv_op_t* op, uint64_t* seq)
{
    op->type = n->type;
    op->key = kv_node_key(n);
    op->klen = n->klen;
    op->val = op->key + n->klen;
    op->vlen = n->vlen;
    if (seq)
        *seq = n->seq;
}

size_t kv_mem_bytes(const kv_mem_t* m)
{
    return sizeof *m + m->blk_cap * sizeof *m->blk + m->bytes + m->fwords * sizeof *m->filt;
}
