#include "core/dyn-kv.h"
#include "core/dyn-hash.h"
#include "core/kv/kv-int.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

static void fs_die(int line)
{
    fprintf(stderr, "fuzz_kv_sst: oracle failed at line %d\n", line);
    abort();
}

#define FS(c)                 \
    do {                      \
        if (!(c))             \
            fs_die(__LINE__); \
    } while (0)

#define FS_ENT 96
#define FS_PATH "t"

typedef struct {
    uint8_t* p;
    size_t len, cap;
} fsf_t;

typedef struct {
    uint8_t key[16], val[40];
    uint8_t klen, vlen, type;
    uint64_t seq;
} fs_ent_t;

static void fs_set(fsf_t* f, size_t len)
{
    if (len > f->cap) {
        size_t cap = len + len + 64;
        uint8_t* p = (uint8_t*)realloc(f->p, cap);
        FS(p != NULL);
        f->p = p;
        f->cap = cap;
    }
    if (len > f->len)
        memset(f->p + f->len, 0, len - f->len);
    f->len = len;
}

static void* fs_open(void* ud, const char* path)
{
    (void)path;
    return ud;
}

static int fs_size(void* ud, void* h, uint64_t* out)
{
    (void)ud;
    *out = ((fsf_t*)h)->len;
    return 0;
}

static ptrdiff_t fs_pread(void* ud, void* h, void* buf, size_t n, uint64_t off)
{
    const fsf_t* f = (const fsf_t*)h;
    (void)ud;
    if (off >= f->len)
        return 0;
    if (n > f->len - off)
        n = f->len - (size_t)off;
    memcpy(buf, f->p + off, n);
    return (ptrdiff_t)n;
}

static ptrdiff_t fs_pwrite(void* ud, void* h, const void* buf, size_t n, uint64_t off)
{
    fsf_t* f = (fsf_t*)h;
    (void)ud;
    if (off + n > f->len)
        fs_set(f, (size_t)off + n);
    memcpy(f->p + off, buf, n);
    return (ptrdiff_t)n;
}

static int fs_sync(void* ud, void* h)
{
    (void)ud;
    (void)h;
    return 0;
}

static int fs_truncate(void* ud, void* h, uint64_t len)
{
    (void)ud;
    fs_set((fsf_t*)h, (size_t)len);
    return 0;
}

static void fs_close(void* ud, void* h)
{
    (void)ud;
    (void)h;
}

static int fs_sync_dir(void* ud, const char* path)
{
    (void)ud;
    (void)path;
    return 0;
}

static int fs_remove(void* ud, const char* path)
{
    (void)ud;
    (void)path;
    return 0;
}

static int fs_cmp(const uint8_t* a, size_t an, const uint8_t* b, size_t bn)
{
    size_t min = an < bn ? an : bn;
    int c = min ? memcmp(a, b, min) : 0;
    return c ? c : (an > bn) - (an < bn);
}

static int fs_order(const void* pa, const void* pb)
{
    const fs_ent_t *a = (const fs_ent_t*)pa, *b = (const fs_ent_t*)pb;
    int c = fs_cmp(a->key, a->klen, b->key, b->klen);
    return c ? c : (a->seq < b->seq) - (a->seq > b->seq);
}

static size_t fs_lower(const fs_ent_t* e, size_t n, const uint8_t* key, size_t klen, uint64_t snap)
{
    size_t i;
    for (i = 0; i < n; i++) {
        int c = fs_cmp(e[i].key, e[i].klen, key, klen);
        if (c > 0 || (!c && e[i].seq <= snap))
            break;
    }
    return i;
}

static void fs_same(const kv_op_t* op, uint64_t seq, const fs_ent_t* e)
{
    FS(op->type == e->type && seq == e->seq && !fs_cmp(op->key, op->klen, e->key, e->klen));
    FS(!fs_cmp(op->val, op->vlen, e->val, e->vlen));
}

static size_t fs_model(const uint8_t* p, size_t n, fs_ent_t* e)
{
    static const char al[] = "ab\0c\xff";
    size_t i, j, count = n / 6 < FS_ENT ? n / 6 : FS_ENT;
    for (i = 0; i < count; i++, p += 6) {
        fs_ent_t* x = &e[i];
        x->klen = p[0] % 16;
        for (j = 0; j < x->klen; j++)
            x->key[j] = (uint8_t)al[(p[1 + j % 3] >> (j % 5)) % 5];
        if ((p[4] & 7) == 0) {
            x->type = KV_OP_DEL;
            x->vlen = 0;
        } else if ((p[4] & 7) == 1) {
            x->type = KV_OP_VREF;
            x->vlen = KV_VREF_SIZE;
        } else {
            x->type = KV_OP_PUT;
            x->vlen = p[4] >> 3;
        }
        for (j = 0; j < x->vlen; j++)
            x->val[j] = (uint8_t)(p[5] + j);
        x->seq = ((uint64_t)p[5] << ((p[3] % 7) * 8)) * 128 + i;
    }
    qsort(e, count, sizeof *e, fs_order);
    return count;
}

static int fs_write(const kv_env_t* env, const fs_ent_t* e, size_t n, const uint8_t* o)
{
    kv_sst_opts_t opts;
    kv_sstw_t* w;
    size_t i;
    memset(&opts, 0, sizeof opts);
    opts.block = 64 + (size_t)o[0] * 2;
    opts.meta_block = 32 + (size_t)(o[1] & 63u) * 8;
    opts.restart = 1 + o[1] % 9;
    opts.bits = 1 + o[2] % 32;
    opts.seed = 1 + o[2];
    opts.no_bloom = (o[1] & 128u) != 0;
    if (kv_sstw_open(env, FS_PATH, &opts, &w) != KV_OK)
        return -1;
    for (i = 0; i < n; i++) {
        kv_op_t op;
        op.type = e[i].type;
        op.key = e[i].key;
        op.klen = e[i].klen;
        op.val = e[i].val;
        op.vlen = e[i].vlen;
        FS(kv_sstw_add(w, &op, e[i].seq) == KV_OK);
        if (i == 0)
            FS(kv_sstw_add(w, &op, e[i].seq) == KV_EINVAL);
    }
    return kv_sstw_finish(w) == KV_OK ? 0 : -1;
}

static void fs_exact(kv_sst_t* t, const fs_ent_t* e, size_t n, const uint8_t* probe, size_t nprobe)
{
    kv_sst_iter_t* it;
    kv_op_t op;
    uint64_t seq;
    size_t i, at;
    FS(kv_sst_verify(t) == KV_OK);
    FS(kv_sst_iter_new(t, &it) == KV_OK);
    for (i = 0; i < n; i++) {
        FS(kv_sst_iter_next(it, &op, &seq) == KV_OK);
        fs_same(&op, seq, &e[i]);
    }
    FS(kv_sst_iter_next(it, &op, &seq) == KV_NOTFOUND);
    for (i = 0; i <= n; i++) {
        uint8_t key[16];
        size_t klen = i < n ? e[i].klen : 0;
        uint64_t snap = i < n ? e[i].seq : UINT64_MAX;
        if (klen)
            memcpy(key, e[i].key, klen);
        if (nprobe) {
            uint8_t m = probe[i % nprobe];
            if ((m & 3) == 1 && snap)
                snap--;
            if ((m & 3) == 2)
                snap = UINT64_MAX;
            if ((m & 3) == 3 && klen)
                key[klen - 1] = (uint8_t)(key[klen - 1] + (m >> 2) - 32);
        }
        at = fs_lower(e, n, key, klen, snap);
        FS(kv_sst_iter_seek(it, key, klen, snap) == KV_OK);
        if (at < n) {
            FS(kv_sst_iter_next(it, &op, &seq) == KV_OK);
            fs_same(&op, seq, &e[at]);
        } else {
            FS(kv_sst_iter_next(it, &op, &seq) == KV_NOTFOUND);
        }
        if (at < n && !fs_cmp(e[at].key, e[at].klen, key, klen)) {
            FS(kv_sst_get(t, key, klen, snap, &op, &seq) == KV_OK);
            fs_same(&op, seq, &e[at]);
        } else {
            FS(kv_sst_get(t, key, klen, snap, &op, &seq) == KV_NOTFOUND);
        }
    }
    kv_sst_iter_free(it);
}

static void fs_image(const kv_env_t* env, const uint8_t* probe, size_t nprobe)
{
    static uint8_t prev[KV_KEY_MAX];
    const fsf_t* f = (const fsf_t*)env->ud;
    kv_sst_info_t info;
    kv_sst_iter_t* it;
    kv_sst_t* t;
    kv_op_t op, got;
    uint64_t seq, pseq = 0, gseq;
    size_t plen = 0, count = 0;
    int rc = kv_sst_open(env, FS_PATH, &t);
    FS(rc == KV_OK || rc == KV_ECORRUPT);
    if (rc != KV_OK)
        return;
    kv_sst_info(t, &info);
    FS(info.bytes == f->len && info.blocks <= info.bytes);
    rc = kv_sst_verify(t);
    FS(rc == KV_OK || rc == KV_ECORRUPT);
    FS(kv_sst_iter_new(t, &it) == KV_OK);
    while ((rc = kv_sst_iter_next(it, &op, &seq)) == KV_OK) {
        int c = count ? fs_cmp(prev, plen, op.key, op.klen) : -1;
        FS(c < 0 || (!c && pseq > seq));
        FS(seq <= info.max_seq && op.klen <= KV_KEY_MAX && op.vlen <= f->len && ++count <= f->len);
        FS(op.type == KV_OP_PUT || (op.type == KV_OP_DEL && !op.vlen) ||
            (op.type == KV_OP_VREF && op.vlen == KV_VREF_SIZE));
        if (op.klen)
            memcpy(prev, op.key, op.klen);
        plen = op.klen;
        pseq = seq;
        if (count % 7 == 1) {
            int g = kv_sst_get(t, prev, plen, seq, &got, &gseq);
            FS(g == KV_NOTFOUND || g == KV_ECORRUPT || g == KV_OK);
            FS(g != KV_OK || (gseq <= seq && !fs_cmp(got.key, got.klen, prev, plen)));
        }
    }
    FS(rc == KV_NOTFOUND || rc == KV_ECORRUPT);
    if (nprobe) {
        size_t klen = probe[0] % 8 < nprobe - 1 ? probe[0] % 8 : nprobe - 1;
        uint64_t snap = probe[0] & 128 ? UINT64_MAX : probe[0];
        rc = kv_sst_iter_seek(it, probe + 1, klen, snap);
        FS(rc == KV_OK || rc == KV_ECORRUPT);
        if (rc == KV_OK && kv_sst_iter_next(it, &op, &seq) == KV_OK) {
            int c = fs_cmp(op.key, op.klen, probe + 1, klen);
            FS(c > 0 || (!c && seq <= snap));
        }
        rc = kv_sst_get(t, probe + 1, klen, snap, &got, &gseq);
        FS(rc == KV_OK || rc == KV_NOTFOUND || rc == KV_ECORRUPT);
    }
    kv_sst_iter_free(it);
    kv_sst_close(t);
}

static void fs_vslab(const kv_env_t* env, const uint8_t* data, size_t size)
{
    kv_vslabw_t* w = NULL;
    kv_vslab_t* vs = NULL;
    kv_vref_t refs[16];
    size_t offs[16], lens[16], n = 0, at = 0;
    kv_vslab_info_t info;
    uint8_t* scratch = NULL;
    size_t scap = 0;
    FS(kv_vslabw_open(env, FS_PATH, 7u, KV_DEFAULT_PART_SIZE, &w) == KV_OK);
    while (n < 16 && at < size) {
        size_t len = data[at++] % 64u;
        if (len > size - at)
            len = size - at;
        offs[n] = at;
        lens[n] = len;
        FS(kv_vslabw_add(w, data + at, len, &refs[n]) == KV_OK);
        at += len;
        n++;
    }
    FS(kv_vslabw_finish(w, &info) == KV_OK);
    FS(info.total_count == n);
    FS(kv_vslab_open(env, FS_PATH, 7u, &vs) == KV_OK);
    FS(kv_vslab_verify(vs) == KV_OK);
    for (size_t i = 0; i < n; i++) {
        const uint8_t* ptr = NULL;
        FS(kv_vslab_get(vs, &refs[i], &scratch, &scap, &ptr) == KV_OK);
        FS(!lens[i] || memcmp(ptr, data + offs[i], lens[i]) == 0);
    }
    kv_vslab_close(vs);
    // Flip a byte in the vslab and verify detection
    {
        fsf_t* f = (fsf_t*)env->ud;
        if (f->len > 0) {
            size_t pos = data[0] % f->len;
            f->p[pos] ^= 1u;
            int rc = kv_vslab_open(env, FS_PATH, 7u, &vs);
            if (rc == KV_OK) {
                FS(kv_vslab_verify(vs) == KV_ECORRUPT);
                kv_vslab_close(vs);
            } else {
                FS(rc == KV_ECORRUPT);
            }
        }
    }
    free(scratch);
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    static fs_ent_t e[FS_ENT];
    static fsf_t f;
    static const kv_env_t proto = { NULL, fs_open, fs_size, fs_pread, fs_pwrite, fs_sync, fs_truncate, fs_close,
        fs_sync_dir, fs_open, fs_remove, NULL };
    kv_env_t env = proto;
    size_t n, nops;
    kv_sst_t* t;
    if (size < 4 || size > 8192)
        return 0;
    env.ud = &f;
    f.len = 0;
    switch (data[0] & 3) {
    case 0:
        fs_set(&f, size - 4);
        if (size > 4)
            memcpy(f.p, data + 4, size - 4);
        fs_image(&env, data + 1, 3);
        break;
    case 1:
        nops = size - 4;
        n = fs_model(data + 4, nops, e);
        FS(fs_write(&env, e, n, data + 1) == 0);
        FS(kv_sst_open(&env, FS_PATH, &t) == KV_OK);
        fs_exact(t, e, n, data + 4, nops);
        kv_sst_close(t);
        break;
    case 2:
        nops = (size - 4) / 2;
        n = fs_model(data + 4, nops, e);
        FS(fs_write(&env, e, n, data + 1) == 0);
        if (f.len > 0 && size > 4 + nops) {
            size_t pos = data[4 + nops] % f.len;
            f.p[pos] ^= (uint8_t)(1u << (data[1] & 7u));
        }
        fs_image(&env, data + 4 + nops, size - 4 - nops);
        break;
    default:
        fs_vslab(&env, data + 1, size - 1);
        break;
    }
    return 0;
}
