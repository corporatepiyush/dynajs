#include "kv-int.h"
#include "kv-sst.h"

#include <errno.h>
#include <stdlib.h>

#define KV_SST_OUT (256u << 10)
#define KV_SST_OUT_KEEP ((size_t)4 << 20)
#define KV_DPART_HDR_SIZE 64u
#define KV_BLOOM_MAX_BLOCKS (1u << 23)
#define KV_BLOOM_MAX_PROBES 16u

typedef struct {
    uint8_t* p;
    size_t len, cap;
} kv_buf_t;

typedef struct {
    uint64_t off, seq;
    uint32_t size, koff;
    uint16_t klen;
} kv_wix_t;

struct kv_sstw {
    const kv_env_t* env;
    void* file;
    char* path;
    kv_sst_opts_t o;
    kv_buf_t out, rst, ix_keys, hash, last;
    kv_wix_t* ix;
    uint32_t ix_n, ix_cap;
    uint64_t off, lseq, entries, max_seq;
    // Per-partition metadata header tracking
    size_t blk;
    uint32_t run, nblocks, p_entries;
    uint64_t p_min_seq, p_max_seq, p_bloom64;
    int err;
};

static uint8_t* kv_buf_add(kv_buf_t* b, size_t n)
{
    if (n > b->cap - b->len) {
        size_t cap = b->cap ? b->cap : 64;
        uint8_t* p;
        if (n > SIZE_MAX / 4 - b->len)
            return NULL;
        while (cap - b->len < n)
            cap *= 2;
        p = (uint8_t*)realloc(b->p, cap);
        if (!p)
            return NULL;
        b->p = p;
        b->cap = cap;
    }
    b->len += n;
    return b->p + b->len - n;
}

static int kv_buf_put(kv_buf_t* b, const void* src, size_t n)
{
    uint8_t* p;
    if (!n)
        return KV_OK;
    p = kv_buf_add(b, n);
    if (!p)
        return KV_ENOMEM;
    memcpy(p, src, n);
    return KV_OK;
}

static int kv_sstw_drain(kv_sstw_t* w)
{
    int rc;
    if (!w->out.len)
        return KV_OK;
    rc = kv_io_write(w->env, w->file, w->out.p, w->out.len, w->off);
    if (rc != KV_OK)
        return rc;
    w->off += w->out.len;
    w->out.len = w->blk = 0;
    if (w->out.cap > KV_SST_OUT_KEEP) {
        free(w->out.p);
        memset(&w->out, 0, sizeof w->out);
    }
    return KV_OK;
}

static int kv_sstw_seal_trail(kv_sstw_t* w)
{
    size_t n = w->out.len - w->blk;
    uint8_t* t = kv_buf_add(&w->out, KV_SST_TRAIL);
    if (!t)
        return KV_ENOMEM;
    t[0] = 0;
    dyn_st32le(t + 1, kv_sst_crc(w->off + w->blk, w->out.p + w->blk, n + 1));
    w->blk = w->out.len;
    return KV_OK;
}

static int kv_sstw_record_ix(kv_sstw_t* w, uint64_t part_off, uint32_t part_bytes)
{
    kv_wix_t* e;
    size_t koff;
    if (w->ix_n == w->ix_cap) {
        uint32_t nc = w->ix_cap ? w->ix_cap * 2u : 64u;
        kv_wix_t* p = (kv_wix_t*)realloc(w->ix, (size_t)nc * sizeof *p);
        if (!p)
            return KV_ENOMEM;
        w->ix = p;
        w->ix_cap = nc;
    }
    if (w->ix_keys.len > UINT32_MAX - w->last.len)
        return KV_EINVAL;
    koff = w->ix_keys.len;
    if (kv_buf_put(&w->ix_keys, w->last.p, w->last.len) != KV_OK)
        return KV_ENOMEM;
    e = &w->ix[w->ix_n++];
    e->off = part_off;
    e->seq = w->lseq;
    e->size = part_bytes;
    e->koff = (uint32_t)koff;
    e->klen = (uint16_t)w->last.len;
    return KV_OK;
}

static int kv_sstw_cut(kv_sstw_t* w)
{
    size_t data_end, part_bytes;
    uint64_t part_off = w->off + w->blk;
    uint32_t nrestarts = (uint32_t)(w->rst.len / 4u), data_crc;
    uint8_t* hdr;
    int rc;
    data_end = w->out.len - w->blk;
    if (kv_buf_put(&w->out, w->rst.p, w->rst.len) != KV_OK)
        return KV_ENOMEM;
    part_bytes = w->out.len - w->blk;
    if (part_bytes > KV_SST_BLOCK_MAX || data_end > UINT32_MAX)
        return KV_EINVAL;
    hdr = w->out.p + w->blk;
    data_crc = kv_sst_crc(part_off + KV_DPART_HDR_SIZE, hdr + KV_DPART_HDR_SIZE, part_bytes - KV_DPART_HDR_SIZE);
    memcpy(hdr, KV_DPART_MAGIC, 8);
    dyn_st32le(hdr + 8, w->nblocks);
    dyn_st32le(hdr + 12, 0u);
    dyn_st32le(hdr + 16, w->p_entries);
    dyn_st32le(hdr + 20, nrestarts);
    dyn_st32le(hdr + 24, (uint32_t)data_end);
    dyn_st32le(hdr + 28, (uint32_t)part_bytes);
    dyn_st64le(hdr + 32, w->p_min_seq);
    dyn_st64le(hdr + 40, w->p_max_seq);
    dyn_st64le(hdr + 48, w->p_bloom64);
    dyn_st32le(hdr + 56, data_crc);
    dyn_st32le(hdr + 60, kv_sst_crc(part_off, hdr, 60u));
    rc = kv_sstw_record_ix(w, part_off, (uint32_t)part_bytes);
    if (rc != KV_OK)
        return rc;
    w->nblocks++;
    w->rst.len = 0;
    w->run = 0;
    w->p_entries = 0;
    w->p_min_seq = UINT64_MAX;
    w->p_max_seq = 0;
    w->p_bloom64 = 0;
    w->blk = w->out.len;
    return w->out.len >= KV_SST_OUT ? kv_sstw_drain(w) : KV_OK;
}

static void kv_sstw_free(kv_sstw_t* w)
{
    int err = errno;
    if (w->file)
        w->env->close(w->env->ud, w->file);
    free(w->out.p);
    free(w->rst.p);
    free(w->ix_keys.p);
    free(w->ix);
    free(w->hash.p);
    free(w->last.p);
    free(w->path);
    free(w);
    errno = err;
}

int kv_sstw_open(const kv_env_t* env, const char* path, const kv_sst_opts_t* opts, kv_sstw_t** out)
{
    static const kv_sst_opts_t none;
    kv_sstw_t* w;
    size_t n;
    if (!out)
        return KV_EINVAL;
    *out = NULL;
    if (!opts)
        opts = &none;
    if (!path || !*path || opts->block > KV_SST_BLOCK_SIZE_MAX || opts->meta_block > KV_MAX_META_PART_SIZE ||
        opts->restart > KV_SST_RESTART_MAX || opts->bits > KV_SST_BITS_MAX)
        return KV_EINVAL;
    w = (kv_sstw_t*)calloc(1, sizeof *w);
    if (!w)
        return KV_ENOMEM;
    w->env = env ? env : kv_env_posix();
    w->o.block = opts->block ? opts->block : KV_DEFAULT_PART_SIZE;
    w->o.meta_block = opts->meta_block ? opts->meta_block : KV_DEFAULT_META_PART_SIZE;
    w->o.restart = opts->restart ? opts->restart : 16u;
    w->o.bits = opts->bits ? opts->bits : 10u;
    w->o.seed = opts->seed ? opts->seed : KV_SST_SEED;
    w->o.no_bloom = opts->no_bloom != 0;
    w->p_min_seq = UINT64_MAX;
    n = strlen(path) + 1;
    w->path = (char*)malloc(n);
    if (!w->path) {
        kv_sstw_free(w);
        return KV_ENOMEM;
    }
    memcpy(w->path, path, n);
    w->file = w->env->open(w->env->ud, path);
    if (!w->file) {
        int rc = errno == EWOULDBLOCK ? KV_EBUSY : errno == ENOMEM ? KV_ENOMEM : KV_EIO;
        kv_sstw_free(w);
        return rc;
    }
    if (w->env->truncate(w->env->ud, w->file, 0) != 0) {
        kv_sstw_free(w);
        return KV_EIO;
    }
    *out = w;
    return KV_OK;
}

static int kv_cmp_shared(const uint8_t* a, size_t an, const uint8_t* b, size_t bn, size_t* shared)
{
    size_t min = an < bn ? an : bn, i = 0;
    for (; i + 8 <= min; i += 8) {
        uint64_t u = dyn_ld64be(a + i), v = dyn_ld64be(b + i);
        if (u != v) {
            *shared = i + (size_t)(__builtin_clzll(u ^ v) >> 3);
            return u < v ? -1 : 1;
        }
    }
    for (; i < min; i++) {
        if (a[i] != b[i]) {
            *shared = i;
            return a[i] < b[i] ? -1 : 1;
        }
    }
    *shared = min;
    return (an > bn) - (an < bn);
}

static int kv_sstw_entry(kv_sstw_t* w, const kv_op_t* op, uint64_t seq, int same, size_t shared)
{
    uint8_t head[41], *p;
    size_t rest, hn;
    uint64_t kh;
    if (!w->p_entries) {
        uint8_t* z = kv_buf_add(&w->out, KV_DPART_HDR_SIZE);
        if (!z)
            return KV_ENOMEM;
        memset(z, 0, KV_DPART_HDR_SIZE);
        w->p_min_seq = seq;
        w->p_max_seq = seq;
        w->p_bloom64 = 0;
    }
    if (!w->run) {
        uint8_t* r = kv_buf_add(&w->rst, 4);
        if (!r)
            return KV_ENOMEM;
        dyn_st32le(r, (uint32_t)(w->out.len - (w->blk + KV_DPART_HDR_SIZE)));
        shared = 0;
    }
    rest = op->klen - shared;
    hn = kv_leb_put(head, shared);
    hn += kv_leb_put(head + hn, rest);
    hn += kv_leb_put(head + hn, op->vlen);
    head[hn++] = (uint8_t)op->type;
    hn += kv_leb_put(head + hn, seq);
    p = kv_buf_add(&w->out, hn + rest + op->vlen);
    if (!p)
        return KV_ENOMEM;
    memcpy(p, head, hn);
    if (rest)
        memcpy(p + hn, op->key + shared, rest);
    if (op->vlen)
        memcpy(p + hn + rest, op->val, op->vlen);
    kh = kv_sst_hash(op->key, op->klen, w->o.seed);
    w->p_bloom64 |= kv_bloom64_mask(kh);
    if (!same && !w->o.no_bloom) {
        uint8_t* h = kv_buf_add(&w->hash, 8);
        if (!h)
            return KV_ENOMEM;
        dyn_st64le(h, kh);
    }
    w->last.len = shared;
    if (kv_buf_put(&w->last, rest ? op->key + shared : NULL, rest) != KV_OK)
        return KV_ENOMEM;
    w->lseq = seq;
    w->entries++;
    w->p_entries++;
    if (seq < w->p_min_seq)
        w->p_min_seq = seq;
    if (seq > w->p_max_seq)
        w->p_max_seq = seq;
    if (seq > w->max_seq)
        w->max_seq = seq;
    if (++w->run == w->o.restart)
        w->run = 0;
    return w->out.len - w->blk >= w->o.block ? kv_sstw_cut(w) : KV_OK;
}

int kv_sstw_add(kv_sstw_t* w, const kv_op_t* op, uint64_t seq)
{
    int c = 1;
    size_t shared = 0;
    if (w->err)
        return w->err;
    if ((op->type != KV_OP_PUT && op->type != KV_OP_DEL && op->type != KV_OP_VREF) || op->klen > KV_KEY_MAX ||
        op->vlen > KV_VAL_MAX || (!op->key && op->klen) || (!op->val && op->vlen) ||
        (op->type == KV_OP_DEL && op->vlen) || (op->type == KV_OP_VREF && op->vlen != KV_VREF_SIZE))
        return KV_EINVAL;
    if (w->entries) {
        c = kv_cmp_shared(op->key, op->klen, w->last.p, w->last.len, &shared);
        if (c < 0 || (!c && seq >= w->lseq))
            return KV_EINVAL;
    }
    w->err = kv_sstw_entry(w, op, seq, !c, shared);
    return w->err;
}

static inline void kv_sbloom_insert(uint8_t* body, uint32_t nfb, uint32_t k, uint64_t kh)
{
    uint64_t hb = kh * 0x9e3779b97f4a7c15ULL;
    uint32_t blk, pos, delta;
    uint8_t* lane;
    hb ^= hb >> 33;
    blk = (uint32_t)(((uint64_t)(uint32_t)kh * (uint64_t)nfb) >> 32);
    pos = (uint32_t)(kh >> 32);
    delta = (uint32_t)(hb >> 32) | 1u;
    lane = body + (size_t)blk * 64u;
    for (uint32_t j = 0; j < k; j++) {
        uint32_t bit = pos & 511u;
        lane[bit >> 3] |= (uint8_t)(1u << (bit & 7u));
        pos += delta;
    }
}

static int kv_sstw_filter(kv_sstw_t* w, uint32_t* out_has_bloom)
{
    size_t nkeys = w->hash.len / 8u;
    uint32_t nfb = 0;
    uint32_t k = w->o.bits * 69u / 100u;
    uint8_t* p;
    if (k < 1u)
        k = 1u;
    if (k > KV_BLOOM_MAX_PROBES)
        k = KV_BLOOM_MAX_PROBES;
    if (!w->o.no_bloom && nkeys > 0) {
        uint64_t want_bits = (uint64_t)nkeys * (uint64_t)w->o.bits;
        uint64_t blks = (want_bits + 511u) / 512u;
        if (blks < 1u)
            blks = 1u;
        if (blks > KV_BLOOM_MAX_BLOCKS)
            blks = KV_BLOOM_MAX_BLOCKS;
        nfb = (uint32_t)blks;
    }
    *out_has_bloom = nfb > 0 ? 1u : 0u;
    p = kv_buf_add(&w->out, KV_SST_FILTER_HDR + (size_t)nfb * 64u);
    if (!p)
        return KV_ENOMEM;
    memset(p, 0, KV_SST_FILTER_HDR + (size_t)nfb * 64u);
    dyn_st32le(p, nfb);
    p[4] = KV_BLOOM_FMT_SPLIT;
    p[5] = (uint8_t)k;
    dyn_st64le(p + 8, w->o.seed);
    if (nfb > 0) {
        uint8_t* body = p + KV_SST_FILTER_HDR;
        for (size_t at = 0; at < w->hash.len; at += 8u)
            kv_sbloom_insert(body, nfb, k, dyn_ld64le(w->hash.p + at));
    }
    return KV_OK;
}

static int kv_sstw_tail(kv_sstw_t* w)
{
    uint64_t foff, top_off;
    size_t fsize, top_size;
    uint32_t has_bloom = 0, nidx_parts = 0;
    kv_buf_t top = { 0 };
    uint8_t* f;
    int rc = w->p_entries ? kv_sstw_cut(w) : KV_OK;
    if (rc != KV_OK)
        return rc;
    rc = kv_sstw_drain(w);
    if (rc != KV_OK)
        return rc;

    // 1. Split-Block 64B cache-line Bloom filter
    foff = w->off + w->blk;
    rc = kv_sstw_filter(w, &has_bloom);
    if (rc != KV_OK)
        return rc;
    fsize = w->out.len - w->blk;
    if (fsize > UINT32_MAX || kv_sstw_seal_trail(w) != KV_OK)
        return KV_ENOMEM;
    if (w->out.len >= KV_SST_OUT) {
        rc = kv_sstw_drain(w);
        if (rc != KV_OK)
            return rc;
    }

    // 2. Partitioned Leaf Index blocks (each <= meta_block)
    {
        uint32_t i = 0;
        while (i < w->ix_n) {
            uint64_t leaf_off = w->off + w->blk;
            uint64_t first_data_off = w->ix[i].off;
            uint32_t first_blk = i;
            uint32_t leaf_nblks = 0;
            size_t leaf_size;
            uint8_t meta[80];
            size_t mn;
            while (i < w->ix_n) {
                const kv_wix_t* e = &w->ix[i];
                uint8_t khdr[10], tail[20];
                size_t kn = kv_leb_put(khdr, e->klen);
                size_t tn = kv_leb_put(tail, e->seq);
                tn += kv_leb_put(tail + tn, e->size);
                if (leaf_nblks > 0 && (w->out.len - w->blk) + kn + e->klen + tn > w->o.meta_block)
                    break;
                if (kv_buf_put(&w->out, khdr, kn) != KV_OK ||
                    kv_buf_put(&w->out, e->klen ? w->ix_keys.p + e->koff : NULL, e->klen) != KV_OK ||
                    kv_buf_put(&w->out, tail, tn) != KV_OK) {
                    free(top.p);
                    return KV_ENOMEM;
                }
                leaf_nblks++;
                i++;
            }
            leaf_size = w->out.len - w->blk;
            if (leaf_size > UINT32_MAX || kv_sstw_seal_trail(w) != KV_OK) {
                free(top.p);
                return KV_ENOMEM;
            }
            {
                const kv_wix_t* last = &w->ix[i - 1u];
                mn = kv_leb_put(meta, last->klen);
                if (kv_buf_put(&top, meta, mn) != KV_OK ||
                    kv_buf_put(&top, last->klen ? w->ix_keys.p + last->koff : NULL, last->klen) != KV_OK) {
                    free(top.p);
                    return KV_ENOMEM;
                }
                mn = kv_leb_put(meta, last->seq);
                mn += kv_leb_put(meta + mn, leaf_off);
                mn += kv_leb_put(meta + mn, leaf_size);
                mn += kv_leb_put(meta + mn, first_blk);
                mn += kv_leb_put(meta + mn, leaf_nblks);
                mn += kv_leb_put(meta + mn, first_data_off);
                if (kv_buf_put(&top, meta, mn) != KV_OK) {
                    free(top.p);
                    return KV_ENOMEM;
                }
            }
            nidx_parts++;
            if (w->out.len >= KV_SST_OUT) {
                rc = kv_sstw_drain(w);
                if (rc != KV_OK) {
                    free(top.p);
                    return rc;
                }
            }
        }
    }

    // 3. Top-level index
    top_off = w->off + w->blk;
    top_size = top.len;
    if (top_size > UINT32_MAX) {
        free(top.p);
        return KV_EINVAL;
    }
    rc = kv_buf_put(&w->out, top.p, top_size);
    free(top.p);
    if (rc != KV_OK || kv_sstw_seal_trail(w) != KV_OK)
        return KV_ENOMEM;

    // 4. 64-byte Footer
    f = kv_buf_add(&w->out, KV_SST_FOOT);
    if (!f)
        return KV_ENOMEM;
    memset(f, 0, KV_SST_FOOT);
    dyn_st64le(f, foff);
    dyn_st32le(f + 8, (uint32_t)fsize);
    dyn_st32le(f + 12, (uint32_t)top_size);
    dyn_st64le(f + 16, w->entries);
    dyn_st64le(f + 24, w->max_seq);
    dyn_st32le(f + 32, w->nblocks);
    dyn_st32le(f + 36, nidx_parts);
    dyn_st64le(f + 40, top_off);
    dyn_st32le(f + 48, has_bloom);
    dyn_st32le(f + 52, kv_sst_crc(w->off + w->blk, f, 52u));
    memcpy(f + 56, KV_SST_MAGIC, 8);
    return kv_sstw_drain(w);
}

uint64_t kv_sstw_size(const kv_sstw_t* w)
{
    return w->off + w->out.len;
}

int kv_sstw_done(kv_sstw_t* w, kv_sst_info_t* info)
{
    int rc;
    if (!w)
        return KV_EINVAL;
    rc = w->err ? w->err : kv_sstw_tail(w);
    if (rc != KV_OK) {
        w->err = rc;
        kv_sstw_abort(w);
        return rc;
    }
    if (info) {
        info->entries = w->entries;
        info->max_seq = w->max_seq;
        info->blocks = w->nblocks;
        info->bytes = w->off;
    }
    kv_sstw_free(w);
    return KV_OK;
}

int kv_sstw_finish(kv_sstw_t* w)
{
    return kv_sstw_done(w, NULL);
}

void kv_sstw_abort(kv_sstw_t* w)
{
    int err = errno;
    if (!w)
        return;
    if (w->file) {
        (void)w->env->truncate(w->env->ud, w->file, 0);
        w->env->close(w->env->ud, w->file);
        w->file = NULL;
    }
    if (w->path && w->env->remove)
        (void)w->env->remove(w->env->ud, w->path);
    kv_sstw_free(w);
    errno = err;
}

static int kv_flush_run(const kv_env_t* env, const char* path, const kv_mem_t* mem, const kv_sst_opts_t* opts,
    kv_sst_info_t* info, kv_op_t* first, kv_op_t* last)
{
    const kv_node_t* n;
    kv_sstw_t* w;
    int rc = kv_sstw_open(env, path, opts, &w);
    if (rc != KV_OK)
        return rc;
    for (n = kv_mem_first(mem); rc == KV_OK && n; n = kv_node_next(mem, n)) {
        kv_op_t op;
        uint64_t seq;
        kv_node_read(n, &op, &seq);
        rc = kv_sstw_add(w, &op, seq);
        if (first && n == kv_mem_first(mem))
            *first = op;
        if (last)
            *last = op;
    }
    if (rc != KV_OK) {
        kv_sstw_abort(w);
        return rc;
    }
    return kv_sstw_done(w, info);
}

int kv_sst_flush(const kv_env_t* env, const char* path, const kv_mem_t* mem, const kv_sst_opts_t* opts)
{
    return kv_flush_run(env, path, mem, opts, NULL, NULL, NULL);
}

int kv_sst_flush_info(const kv_env_t* env, const char* path, const kv_mem_t* mem, const kv_sst_opts_t* opts,
    kv_sst_info_t* info, kv_op_t* first, kv_op_t* last)
{
    return kv_flush_run(env, path, mem, opts, info, first, last);
}
