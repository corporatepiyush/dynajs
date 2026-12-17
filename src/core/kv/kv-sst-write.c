#include "kv-int.h"
#include "kv-sst.h"
#include "../ds/ds-bloom-filter.h"

#include <errno.h>
#include <stdlib.h>

#define KV_SST_OUT (256u << 10)
#define KV_SST_OUT_KEEP ((size_t)4 << 20)

typedef struct {
    uint8_t* p;
    size_t len, cap;
} kv_buf_t;

struct kv_sstw {
    const kv_env_t* env;
    void* file;
    char* path;
    kv_sst_opts_t o;
    kv_buf_t out, rst, idx, hash, last;
    uint64_t off, lseq, entries, max_seq;
    size_t blk;
    uint32_t run, nblocks;
    int err;
};

/* The returned n new bytes (n > 0) stay valid until the next kv_buf_add on b. */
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
    int rc = kv_io_write(w->env, w->file, w->out.p, w->out.len, w->off);
    w->off += w->out.len;
    w->out.len = w->blk = 0;
    if (w->out.cap > KV_SST_OUT_KEEP) {
        free(w->out.p);
        memset(&w->out, 0, sizeof w->out);
    }
    return rc;
}

static int kv_sstw_seal(kv_sstw_t* w)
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

static int kv_sstw_cut(kv_sstw_t* w)
{
    uint8_t tail[4], head[10], meta[20];
    size_t hn, mn, size;
    dyn_st32le(tail, (uint32_t)(w->rst.len / 4));
    if (kv_buf_put(&w->out, w->rst.p, w->rst.len) || kv_buf_put(&w->out, tail, 4))
        return KV_ENOMEM;
    size = w->out.len - w->blk;
    hn = kv_leb_put(head, w->last.len);
    mn = kv_leb_put(meta, w->lseq);
    mn += kv_leb_put(meta + mn, size);
    if (kv_buf_put(&w->idx, head, hn) || kv_buf_put(&w->idx, w->last.p, w->last.len) || kv_buf_put(&w->idx, meta, mn))
        return KV_ENOMEM;
    w->nblocks++;
    w->rst.len = 0;
    w->run = 0;
    if (kv_sstw_seal(w) != KV_OK)
        return KV_ENOMEM;
    return w->out.len >= KV_SST_OUT ? kv_sstw_drain(w) : KV_OK;
}

static void kv_sstw_free(kv_sstw_t* w)
{
    int err = errno;
    if (w->file)
        w->env->close(w->env->ud, w->file);
    free(w->out.p);
    free(w->rst.p);
    free(w->idx.p);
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
    uint64_t old = 0;
    size_t n;
    if (!out)
        return KV_EINVAL;
    *out = NULL;
    if (!opts)
        opts = &none;
    if (!path || !*path || opts->block > KV_SST_BLOCK_SIZE_MAX || opts->restart > KV_SST_RESTART_MAX ||
        opts->bits > KV_SST_BITS_MAX)
        return KV_EINVAL;
    w = (kv_sstw_t*)calloc(1, sizeof *w);
    if (!w)
        return KV_ENOMEM;
    w->env = env ? env : kv_env_posix();
    w->o.block = opts->block ? opts->block : 4096;
    w->o.restart = opts->restart ? opts->restart : 16;
    w->o.bits = opts->bits ? opts->bits : 10;
    w->o.seed = opts->seed ? opts->seed : KV_SST_SEED;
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
    /* The old bytes must be durably gone first, or a power loss could mix them with the new table's. */
    if (w->env->size(w->env->ud, w->file, &old) != 0 || w->env->truncate(w->env->ud, w->file, 0) != 0 ||
        (old && w->env->sync(w->env->ud, w->file) != 0)) {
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
    if (!w->run) {
        uint8_t* r = kv_buf_add(&w->rst, 4);
        if (!r)
            return KV_ENOMEM;
        dyn_st32le(r, (uint32_t)(w->out.len - w->blk));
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
    if (!same) {
        uint8_t* h = kv_buf_add(&w->hash, 8);
        if (!h)
            return KV_ENOMEM;
        dyn_st64le(h, kv_sst_hash(op->key, op->klen, w->o.seed));
    }
    w->last.len = shared;
    if (kv_buf_put(&w->last, rest ? op->key + shared : NULL, rest) != KV_OK)
        return KV_ENOMEM;
    w->lseq = seq;
    w->entries++;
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
    if ((op->type != KV_OP_PUT && op->type != KV_OP_DEL) || op->klen > KV_KEY_MAX || op->vlen > KV_VAL_MAX ||
        (!op->key && op->klen) || (!op->val && op->vlen) || (op->type == KV_OP_DEL && op->vlen))
        return KV_EINVAL;
    if (w->entries) {
        c = kv_cmp_shared(op->key, op->klen, w->last.p, w->last.len, &shared);
        if (c < 0 || (!c && seq >= w->lseq))
            return KV_EINVAL;
    }
    w->err = kv_sstw_entry(w, op, seq, !c, shared);
    return w->err;
}

static int kv_sstw_filter(kv_sstw_t* w)
{
    uint64_t want = (uint64_t)(w->hash.len / 8) * w->o.bits;
    uint32_t nbits = want < 64 ? 64 : want > DYN_BLOOM_MAX_BITS ? DYN_BLOOM_MAX_BITS : (uint32_t)want;
    uint32_t k = w->o.bits * 69 / 100, i;
    dyn_bloom_t b;
    uint8_t* p;
    size_t at;
    if (!k)
        k = 1;
    if (dyn_bloom_init(&b, nbits, k, DYN_BLOOM_HASH_XXH, w->o.seed) != 0)
        return KV_ENOMEM;
    for (at = 0; at < w->hash.len; at += 8)
        dyn_bloom_add(&b, w->hash.p + at, 8);
    p = kv_buf_add(&w->out, KV_SST_FILTER_HDR + (size_t)b.nwords * 8);
    if (p) {
        memset(p, 0, KV_SST_FILTER_HDR);
        dyn_st32le(p, nbits);
        p[4] = (uint8_t)k;
        dyn_st64le(p + 8, w->o.seed);
        for (i = 0; i < b.nwords; i++)
            dyn_st64le(p + KV_SST_FILTER_HDR + (size_t)i * 8, b.words[i]);
    }
    dyn_bloom_free(&b);
    return p ? KV_OK : KV_ENOMEM;
}

static int kv_sstw_tail(kv_sstw_t* w)
{
    uint64_t foff;
    size_t fsize, isize;
    uint8_t* f;
    int rc = w->out.len > w->blk ? kv_sstw_cut(w) : KV_OK;
    if (rc != KV_OK)
        return rc;
    foff = w->off + w->blk;
    rc = kv_sstw_filter(w);
    if (rc != KV_OK)
        return rc;
    fsize = w->out.len - w->blk;
    if (kv_sstw_seal(w) != KV_OK)
        return KV_ENOMEM;
    isize = w->idx.len;
    if (isize > UINT32_MAX)
        return KV_EINVAL;
    if (kv_buf_put(&w->out, w->idx.p, isize) != KV_OK || kv_sstw_seal(w) != KV_OK)
        return KV_ENOMEM;
    f = kv_buf_add(&w->out, KV_SST_FOOT);
    if (!f)
        return KV_ENOMEM;
    dyn_st64le(f, foff);
    dyn_st32le(f + 8, (uint32_t)fsize);
    dyn_st32le(f + 12, (uint32_t)isize);
    dyn_st64le(f + 16, w->entries);
    dyn_st64le(f + 24, w->max_seq);
    dyn_st32le(f + 32, w->nblocks);
    dyn_st32le(f + 36, kv_sst_crc(w->off + w->blk, f, 36));
    memcpy(f + 40, KV_SST_MAGIC, 8);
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
    if (rc == KV_OK && w->env->sync(w->env->ud, w->file) != 0)
        rc = KV_EIO;
    if (rc == KV_OK && w->env->sync_dir(w->env->ud, w->path) != 0)
        rc = errno == ENOMEM ? KV_ENOMEM : KV_EIO;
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
    (void)w->env->truncate(w->env->ud, w->file, 0);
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
