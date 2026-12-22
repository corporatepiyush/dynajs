#include "kv-int.h"

#include <errno.h>
#include <stdlib.h>

#define KV_READ_CHUNK 65536u
#define KV_PEND_KEEP ((size_t)4 << 20)

static const uint8_t kv_magic[8] = { 'D', 'Y', 'K', 'V', 'W', 'A', 'L', 1 };

typedef struct {
    uint8_t* buf;
    size_t cap, len;
    uint64_t at, size;
} kv_rd_t;

typedef struct {
    uint32_t len, pcrc;
    uint64_t seq, durable;
} kv_frame_t;

/* The returned bytes stay valid until the next kv_fetch; the caller keeps off + n within the file. */
static const uint8_t* kv_fetch(const kv_wal_t* w, kv_rd_t* r, uint64_t off, size_t n, int* rc)
{
    size_t want = n < KV_READ_CHUNK ? KV_READ_CHUNK : n;
    if (r->buf && off >= r->at && off + n <= r->at + r->len)
        return r->buf + (off - r->at);
    if (want > r->size - off)
        want = (size_t)(r->size - off);
    if (!r->buf || want > r->cap) {
        uint8_t* p = (uint8_t*)realloc(r->buf, want ? want : 1);
        if (!p) {
            *rc = KV_ENOMEM;
            return NULL;
        }
        r->buf = p;
        r->cap = want ? want : 1;
    }
    r->len = 0;
    if (kv_io_read(w->env, w->file, r->buf, want, off) != KV_OK) {
        *rc = KV_EIO;
        return NULL;
    }
    r->at = off;
    r->len = want;
    return r->buf;
}

static uint32_t kv_header_crc(uint64_t salt, uint64_t off, const uint8_t* h)
{
    uint8_t s[16];
    dyn_st64le(s, salt);
    dyn_st64le(s + 8, off);
    return dyn_crc32c_update(dyn_crc32c_update(0, s, sizeof s), h + 4, KV_FRAME_HDR - 4);
}

static void kv_frame_read(const uint8_t* h, kv_frame_t* f)
{
    f->len = dyn_ld32le(h + 4);
    f->seq = dyn_ld64le(h + 8);
    f->durable = dyn_ld64le(h + 16);
    f->pcrc = dyn_ld32le(h + 24);
}

static int kv_frame_put(kv_wal_t* w, uint32_t count, const uint8_t* ops, size_t n)
{
    size_t len = count ? 4 + n : 0, need = KV_FRAME_HDR + len;
    uint64_t off = w->size + w->pend_len;
    uint8_t* h;
    if (need > SIZE_MAX / 2 - w->pend_len)
        return KV_ENOMEM;
    if (need > w->pend_cap - w->pend_len) {
        size_t cap = w->pend_cap * 2 > w->pend_len + need ? w->pend_cap * 2 : w->pend_len + need;
        uint8_t* p = (uint8_t*)realloc(w->pend, cap);
        if (!p)
            return KV_ENOMEM;
        w->pend = p;
        w->pend_cap = cap;
    }
    h = w->pend + w->pend_len;
    if (count) {
        dyn_st32le(h + KV_FRAME_HDR, count);
        memcpy(h + KV_FRAME_HDR + 4, ops, n);
    }
    dyn_st32le(h + 4, (uint32_t)len);
    dyn_st64le(h + 8, w->next_seq);
    dyn_st64le(h + 16, w->durable);
    dyn_st32le(h + 24, dyn_crc32c(h + KV_FRAME_HDR, len));
    dyn_st32le(h, kv_header_crc(w->salt, off, h));
    w->pend_len += need;
    w->next_seq += count;
    return KV_OK;
}

int kv_wal_append(kv_wal_t* w, uint32_t count, const uint8_t* ops, size_t n)
{
    if (!count || n > KV_BATCH_MAX - 4u)
        return KV_EINVAL;
    return kv_frame_put(w, count, ops, n);
}

static void kv_pend_reset(kv_wal_t* w)
{
    w->pend_len = 0;
    if (w->pend_cap > KV_PEND_KEEP) {
        free(w->pend);
        w->pend = NULL;
        w->pend_cap = 0;
    }
}

static int kv_wal_flush(kv_wal_t* w)
{
    if (w->env->sync(w->env->ud, w->file) != 0) {
        w->failed = 1;
        return KV_EIO;
    }
    w->durable = w->size;
    return KV_OK;
}

int kv_wal_sync(kv_wal_t* w)
{
    if (w->failed)
        return KV_EFAILED;
    return w->durable < w->size ? kv_wal_flush(w) : KV_OK;
}

int kv_wal_commit(kv_wal_t* w, int sync)
{
    if (w->failed)
        return KV_EFAILED;
    if (w->pend_len) {
        if (kv_io_write(w->env, w->file, w->pend, w->pend_len, w->size) != KV_OK) {
            w->failed = 1;
            kv_pend_reset(w);
            return KV_EIO;
        }
        w->size += w->pend_len;
        w->written_seq = w->next_seq;
        w->marked = 0;
        kv_pend_reset(w);
    }
    return sync ? kv_wal_sync(w) : KV_OK;
}

static int kv_ops_check(const uint8_t* ops, size_t n, uint32_t count)
{
    size_t at = 0;
    uint32_t seen = 0;
    kv_op_t op;
    int r;
    while ((r = kv_batch_next(ops, n, &at, &op)) > 0)
        seen++;
    return !r && count && seen == count;
}

static int kv_replay(kv_wal_t* w, kv_rd_t* r, kv_apply_fn apply, void* ud, kv_recovery_t* info, uint64_t* end,
    uint64_t* vouched)
{
    uint64_t off = KV_WAL_HDR, expect = 0;
    int rc = KV_OK;
    while (r->size - off >= KV_FRAME_HDR) {
        kv_frame_t f;
        const uint8_t* p;
        const uint8_t* h = kv_fetch(w, r, off, KV_FRAME_HDR, &rc);
        if (!h)
            return rc;
        if (dyn_ld32le(h) != kv_header_crc(w->salt, off, h))
            break;
        kv_frame_read(h, &f);
        if (f.len > KV_BATCH_MAX || f.len > r->size - off - KV_FRAME_HDR)
            break;
        p = kv_fetch(w, r, off + KV_FRAME_HDR, f.len, &rc);
        if (!p)
            return rc;
        if (dyn_crc32c(p, f.len) != f.pcrc)
            break;
        if (f.durable < KV_WAL_HDR || f.durable > off || !f.seq || (expect && f.seq != expect))
            return KV_ECORRUPT;
        expect = f.seq;
        if (f.len) {
            uint32_t count = f.len >= 4 ? dyn_ld32le(p) : 0;
            if (f.len < 4 || !kv_ops_check(p + 4, f.len - 4, count) || f.seq > UINT64_MAX - count)
                return KV_ECORRUPT;
            rc = apply(ud, f.seq, p + 4, f.len - 4);
            if (rc != KV_OK)
                return rc;
            expect += count;
            info->batches++;
            info->ops += count;
        }
        w->marked = !f.len;
        if (f.durable > *vouched)
            *vouched = f.durable;
        off += KV_FRAME_HDR + (uint64_t)f.len;
    }
    *end = off;
    w->next_seq = expect ? expect : 1;
    return KV_OK;
}

static int kv_scan_vouch(const kv_wal_t* w, kv_rd_t* r, uint64_t bad)
{
    uint64_t off;
    int rc = KV_OK;
    for (off = bad + 1; off + KV_FRAME_HDR <= r->size; off++) {
        kv_frame_t f;
        const uint8_t* h = kv_fetch(w, r, off, KV_FRAME_HDR, &rc);
        if (!h)
            return rc;
        kv_frame_read(h, &f);
        if (f.durable > bad && f.durable <= off && f.len <= KV_BATCH_MAX &&
            dyn_ld32le(h) == kv_header_crc(w->salt, off, h))
            return KV_ECORRUPT;
    }
    return KV_OK;
}

static int kv_redirty(const kv_wal_t* w, kv_rd_t* r, uint64_t from, uint64_t to)
{
    int rc = KV_OK;
    r->len = 0;
    r->size = to;
    while (from < to) {
        size_t n = to - from < KV_READ_CHUNK ? (size_t)(to - from) : KV_READ_CHUNK;
        const uint8_t* p = kv_fetch(w, r, from, n, &rc);
        if (!p)
            return rc;
        if (kv_io_write(w->env, w->file, p, n, from) != KV_OK)
            return KV_EIO;
        from += n;
    }
    return KV_OK;
}

static int kv_wal_create(kv_wal_t* w, uint64_t salt)
{
    uint8_t h[KV_WAL_HDR];
    if (!salt && kv_entropy(&salt) != KV_OK)
        return KV_EIO;
    memcpy(h, kv_magic, sizeof kv_magic);
    dyn_st64le(h + 8, salt);
    dyn_st32le(h + 16, dyn_crc32c(h, 16));
    dyn_st32le(h + 20, 0);
    if (w->env->truncate(w->env->ud, w->file, 0) != 0 || kv_io_write(w->env, w->file, h, sizeof h, 0) != KV_OK)
        return KV_EIO;
    w->salt = salt;
    w->size = KV_WAL_HDR;
    w->next_seq = 1;
    return KV_OK;
}

static int kv_header_ok(const uint8_t* h)
{
    return !memcmp(h, kv_magic, sizeof kv_magic) && dyn_ld32le(h + 16) == dyn_crc32c(h, 16) && !dyn_ld32le(h + 20);
}

static int kv_wal_load(kv_wal_t* w, kv_rd_t* r, const char* path, uint64_t salt, kv_apply_fn apply, void* ud,
    kv_recovery_t* info)
{
    uint64_t end = KV_WAL_HDR, vouched = KV_WAL_HDR;
    const uint8_t* h = NULL;
    size_t head, i;
    int rc = KV_OK;
    if (w->env->size(w->env->ud, w->file, &r->size) != 0)
        return KV_EIO;
    head = r->size < KV_WAL_HDR ? (size_t)r->size : KV_WAL_HDR;
    if (head && !(h = kv_fetch(w, r, 0, head, &rc)))
        return rc;
    if (head == KV_WAL_HDR && kv_header_ok(h)) {
        w->salt = dyn_ld64le(h + 8);
        rc = kv_replay(w, r, apply, ud, info, &end, &vouched);
        if (rc == KV_OK && end < r->size)
            rc = kv_scan_vouch(w, r, end);
        if (rc != KV_OK)
            return rc;
        if (end < r->size) {
            if (w->env->truncate(w->env->ud, w->file, end) != 0)
                return KV_EIO;
            info->dropped = r->size - end;
        }
        w->size = end;
        rc = kv_redirty(w, r, 0, KV_WAL_HDR);
        if (rc == KV_OK)
            rc = kv_redirty(w, r, vouched, end);
        if (rc != KV_OK)
            return rc;
    } else {
        if (r->size > KV_WAL_HDR)
            return KV_ECORRUPT;
        for (i = 0; i < head && i < sizeof kv_magic; i++)
            if (h[i] && h[i] != kv_magic[i])
                return KV_ECORRUPT;
        rc = kv_wal_create(w, salt);
        if (rc != KV_OK)
            return rc;
        info->created = 1;
    }
    w->written_seq = w->next_seq;
    rc = kv_wal_flush(w);
    if (rc != KV_OK)
        return rc;
    if (w->env->sync_dir(w->env->ud, path) != 0)
        return errno == ENOMEM ? KV_ENOMEM : KV_EIO;
    return KV_OK;
}

int kv_wal_open(kv_wal_t* w, const kv_env_t* env, const char* path, uint64_t salt, kv_apply_fn apply, void* ud,
    kv_recovery_t* info)
{
    kv_rd_t r;
    int rc, err;
    memset(w, 0, sizeof *w);
    memset(&r, 0, sizeof r);
    w->env = env;
    w->file = env->open(env->ud, path);
    if (!w->file)
        return errno == EWOULDBLOCK ? KV_EBUSY : errno == ENOMEM ? KV_ENOMEM : KV_EIO;
    rc = kv_wal_load(w, &r, path, salt, apply, ud, info);
    err = errno;
    free(r.buf);
    if (rc != KV_OK) {
        env->close(env->ud, w->file);
        w->file = NULL;
        errno = err;
    }
    return rc;
}

int kv_wal_mark(kv_wal_t* w)
{
    int rc = kv_wal_commit(w, 1);
    if (rc == KV_OK)
        rc = kv_frame_put(w, 0, NULL, 0);
    if (rc == KV_OK)
        rc = kv_wal_commit(w, 1);
    if (rc == KV_OK)
        w->marked = 1;
    return rc;
}

void kv_wal_drop(kv_wal_t* w)
{
    int err = errno;
    w->env->close(w->env->ud, w->file);
    free(w->pend);
    memset(w, 0, sizeof *w);
    errno = err;
}

int kv_wal_close(kv_wal_t* w)
{
    int rc = w->failed ? KV_EFAILED : KV_OK, err;
    w->next_seq = w->written_seq;
    kv_pend_reset(w);
    if (rc == KV_OK && w->size > KV_WAL_HDR && !w->marked)
        rc = kv_wal_mark(w);
    err = errno;
    kv_wal_drop(w);
    errno = err;
    return rc;
}
