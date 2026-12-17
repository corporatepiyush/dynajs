#include "core/dyn-kv.h"
#include "core/dyn-hash.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

static void fz_die(int line)
{
    fprintf(stderr, "fuzz_kv_wal: oracle failed at line %d\n", line);
    abort();
}

#define FZ(c)                 \
    do {                      \
        if (!(c))             \
            fz_die(__LINE__); \
    } while (0)

#define FZ_IMG 16384
#define FZ_ENT 512
#define FZ_KEYS 8

typedef struct {
    uint8_t* p;
    size_t len, cap;
} fzf_t;

typedef struct {
    int type;
    const uint8_t* key;
    size_t klen;
    const uint8_t* val;
    size_t vlen;
    uint64_t seq;
} fz_ent_t;

static void fz_grow(fzf_t* f, size_t len)
{
    if (len > f->cap) {
        size_t cap = len + len + 64;
        uint8_t* p = (uint8_t*)realloc(f->p, cap);
        FZ(p != NULL);
        f->p = p;
        f->cap = cap;
    }
    if (len > f->len)
        memset(f->p + f->len, 0, len - f->len);
    f->len = len;
}

static void* fz_open(void* ud, const char* path)
{
    (void)path;
    return ud;
}

static int fz_size(void* ud, void* h, uint64_t* out)
{
    (void)ud;
    *out = ((fzf_t*)h)->len;
    return 0;
}

static ptrdiff_t fz_pread(void* ud, void* h, void* buf, size_t n, uint64_t off)
{
    const fzf_t* f = (const fzf_t*)h;
    (void)ud;
    if (off >= f->len)
        return 0;
    if (n > f->len - off)
        n = f->len - (size_t)off;
    memcpy(buf, f->p + off, n);
    return (ptrdiff_t)n;
}

static ptrdiff_t fz_pwrite(void* ud, void* h, const void* buf, size_t n, uint64_t off)
{
    fzf_t* f = (fzf_t*)h;
    (void)ud;
    if (off + n > f->len)
        fz_grow(f, (size_t)off + n);
    if (n)
        memcpy(f->p + off, buf, n);
    return (ptrdiff_t)n;
}

static int fz_sync(void* ud, void* h)
{
    (void)ud;
    (void)h;
    return 0;
}

static int fz_truncate(void* ud, void* h, uint64_t len)
{
    (void)ud;
    fz_grow((fzf_t*)h, (size_t)len);
    return 0;
}

static void fz_close(void* ud, void* h)
{
    (void)ud;
    (void)h;
}

static int fz_sync_dir(void* ud, const char* path)
{
    (void)ud;
    (void)path;
    return 0;
}

static int fz_db_open(fzf_t* f, kv_db_t** db, kv_recovery_t* info)
{
    static kv_env_t env = { NULL, fz_open, fz_size, fz_pread, fz_pwrite, fz_sync, fz_truncate, fz_close, fz_sync_dir, NULL, NULL, NULL };
    kv_opts_t o;
    env.ud = f;
    o.env = &env;
    o.salt = 5;
    return kv_db_open("fz", &o, db, info);
}

static void fz_le(uint8_t* p, uint64_t v, int n)
{
    int i;
    for (i = 0; i < n; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

static uint64_t fz_ld(const uint8_t* p, int n)
{
    uint64_t v = 0;
    int i;
    for (i = n - 1; i >= 0; i--)
        v = v << 8 | p[i];
    return v;
}

static void fz_file_header(uint8_t* h, uint64_t salt)
{
    memcpy(h, "DYKVWAL\1", 8);
    fz_le(h + 8, salt, 8);
    fz_le(h + 16, dyn_crc32c(h, 16), 4);
    fz_le(h + 20, 0, 4);
}

static void fz_seal(uint8_t* h, uint64_t salt, uint64_t off, uint64_t seq, uint64_t durable, uint32_t len)
{
    uint8_t s[16];
    fz_le(h + 4, len, 4);
    fz_le(h + 8, seq, 8);
    fz_le(h + 16, durable, 8);
    fz_le(h + 24, dyn_crc32c(h + 28, len), 4);
    fz_le(s, salt, 8);
    fz_le(s + 8, off, 8);
    fz_le(h, dyn_crc32c_update(dyn_crc32c_update(0, s, 16), h + 4, 24), 4);
}

static size_t fz_ref_op(const uint8_t* p, size_t n, fz_ent_t* e)
{
    size_t at = 3;
    if (n < 3 || p[0] > 1)
        return 0;
    e->type = p[0];
    e->klen = (size_t)fz_ld(p + 1, 2);
    e->vlen = 0;
    if (e->type == KV_OP_PUT) {
        if (n < 7)
            return 0;
        e->vlen = (size_t)fz_ld(p + 3, 4);
        at = 7;
    }
    if (e->klen > n - at || e->vlen > n - at - e->klen)
        return 0;
    e->key = p + at;
    e->val = p + at + e->klen;
    return at + e->klen + e->vlen;
}

static int fz_key_cmp(const uint8_t* a, size_t an, const uint8_t* b, size_t bn)
{
    size_t min = an < bn ? an : bn;
    int c = min ? memcmp(a, b, min) : 0;
    return c ? c : (an > bn) - (an < bn);
}

static void fz_check(const kv_db_t* db, const fz_ent_t* want, size_t n)
{
    const kv_node_t* x;
    kv_op_t prev, op;
    uint64_t pseq = 0, seq;
    size_t count = 0, i;
    memset(&prev, 0, sizeof prev);
    for (x = kv_mem_first(kv_db_mem(db)); x; x = kv_node_next(kv_db_mem(db), x)) {
        int newest;
        kv_node_read(x, &op, &seq);
        newest = !count || fz_key_cmp(prev.key, prev.klen, op.key, op.klen) != 0;
        if (count)
            FZ(fz_key_cmp(prev.key, prev.klen, op.key, op.klen) < 0 || (!newest && pseq > seq));
        if (newest) {
            const uint8_t* v = NULL;
            size_t vn = 0;
            int rc = kv_db_get(db, op.key, op.klen, &v, &vn);
            if (op.type == KV_OP_DEL)
                FZ(rc == KV_NOTFOUND);
            else
                FZ(rc == KV_OK && vn == op.vlen && (!vn || !memcmp(v, op.val, vn)));
        }
        prev = op;
        pseq = seq;
        count++;
    }
    FZ(count == n);
    for (i = 0; i < n; i++) {
        x = kv_mem_seek(kv_db_mem(db), want[i].key, want[i].klen, want[i].seq);
        FZ(x != NULL);
        kv_node_read(x, &op, &seq);
        FZ(seq == want[i].seq && op.type == want[i].type && !fz_key_cmp(op.key, op.klen, want[i].key, want[i].klen));
        FZ(op.vlen == want[i].vlen && (!op.vlen || !memcmp(op.val, want[i].val, op.vlen)));
    }
}

static uint64_t fz_digest(const kv_db_t* db)
{
    const kv_node_t* x;
    uint64_t h = 1469598103934665603ull;
    for (x = kv_mem_first(kv_db_mem(db)); x; x = kv_node_next(kv_db_mem(db), x)) {
        kv_op_t op;
        uint64_t seq;
        size_t i;
        kv_node_read(x, &op, &seq);
        h = (h ^ (seq * 4 + (uint64_t)op.type)) * 1099511628211ull;
        h = (h ^ (op.klen * 1000003u + op.vlen)) * 1099511628211ull;
        for (i = 0; i < op.klen; i++)
            h = (h ^ op.key[i]) * 1099511628211ull;
        for (i = 0; i < op.vlen; i++)
            h = (h ^ op.val[i]) * 1099511628211ull;
    }
    return h;
}

static void fz_stable(fzf_t* f)
{
    kv_db_t* db = NULL;
    kv_recovery_t info;
    uint8_t* copy = (uint8_t*)malloc(f->len ? f->len : 1);
    size_t n = f->len;
    uint64_t d;
    int rc;
    FZ(copy != NULL);
    if (n)
        memcpy(copy, f->p, n);
    rc = fz_db_open(f, &db, &info);
    if (rc != KV_OK) {
        FZ(rc == KV_ECORRUPT || rc == KV_ENOMEM);
        FZ(f->len == n && (!n || !memcmp(copy, f->p, n)));
    } else {
        d = fz_digest(db);
        FZ(kv_db_close(db) == KV_OK);
        db = NULL;
        FZ(fz_db_open(f, &db, &info) == KV_OK);
        FZ(!info.dropped && !info.created && fz_digest(db) == d);
        FZ(kv_db_close(db) == KV_OK);
    }
    free(copy);
}

static void fz_raw(const uint8_t* data, size_t size, int fix)
{
    fzf_t f = { NULL, 0, 0 };
    fz_grow(&f, size);
    if (size)
        memcpy(f.p, data, size);
    if (fix && size >= 24)
        fz_file_header(f.p, fz_ld(f.p + 8, 8));
    fz_stable(&f);
    free(f.p);
}

static void fz_frames(const uint8_t* data, size_t size)
{
    static uint8_t img[FZ_IMG];
    static fz_ent_t want[FZ_ENT];
    fzf_t f = { NULL, 0, 0 };
    kv_db_t* db = NULL;
    kv_recovery_t info;
    uint64_t salt, expect = 1;
    size_t off = 24, at = 8, n = 0;
    int corrupt = 0, tail = 0, rc;
    if (size < 8)
        return;
    salt = fz_ld(data, 8);
    fz_file_header(img, salt);
    while (at + 3 <= size && off + 28 < FZ_IMG) {
        unsigned ctl = data[at];
        size_t len = (size_t)fz_ld(data + at + 1, 2), used = 0;
        uint64_t seq = expect + (ctl & 2 ? 1 : 0), durable = ctl & 1 ? off : 24;
        uint8_t* h = img + off;
        uint32_t count = 0;
        at += 3;
        if (ctl & 4)
            len = 0;
        if (len > size - at || len > FZ_IMG - off - 28) {
            size_t rest = size - at < FZ_IMG - off ? size - at : FZ_IMG - off;
            memcpy(h, data + at, rest);
            off += rest;
            if (rest >= 28) {
                uint8_t s[16];
                fz_le(s, salt, 8);
                fz_le(s + 8, off - rest, 8);
                fz_le(h, dyn_crc32c_update(dyn_crc32c_update(0, s, 16), h + 4, 24) ^ 1u, 4);
            }
            tail = 1;
            break;
        }
        memcpy(h + 28, data + at, len);
        at += len;
        if (len >= 4) {
            fz_ent_t e;
            size_t p = 4, step;
            while (p < len && (step = fz_ref_op(h + 28 + p, len - p, &e)) != 0) {
                p += step;
                used++;
            }
            if (ctl & 8)
                fz_le(h + 28, used, 4);
            count = (uint32_t)fz_ld(h + 28, 4);
            if (p != len || count != used || !count)
                corrupt = 1;
        } else if (len) {
            corrupt = 1;
        }
        if (n + used > FZ_ENT)
            break;
        fz_seal(h, salt, off, seq, durable, (uint32_t)len);
        if ((ctl & 2) && off > 24)
            corrupt = 1;
        if ((ctl & 2) && off == 24)
            expect = seq;
        if (!corrupt && len) {
            size_t p = 4;
            while (p < len) {
                p += fz_ref_op(h + 28 + p, len - p, &want[n]);
                want[n++].seq = expect++;
            }
        }
        off += 28 + len;
        if (corrupt)
            break;
    }
    fz_grow(&f, off);
    memcpy(f.p, img, off);
    rc = fz_db_open(&f, &db, &info);
    if (corrupt) {
        FZ(rc == KV_ECORRUPT && f.len == off && !memcmp(f.p, img, off));
    } else if (tail && rc == KV_ECORRUPT) {
        FZ(f.len == off && !memcmp(f.p, img, off));
    } else {
        FZ(rc == KV_OK);
        fz_check(db, want, n);
        FZ(info.ops == n && kv_db_last_seq(db) == (n ? want[n - 1].seq : expect - 1));
        FZ(kv_db_close(db) == KV_OK);
        fz_stable(&f);
    }
    free(f.p);
}

static void fz_damage(const uint8_t* data, size_t size)
{
    static uint8_t keys[FZ_KEYS][4] = { "", "a", "a\0", "a\0b", "ab", "b", "\xff", "zz" };
    static const size_t klens[FZ_KEYS] = { 0, 1, 2, 3, 2, 1, 1, 2 };
    static uint8_t vals[256 + FZ_ENT];
    static fz_ent_t hist[FZ_ENT];
    static size_t ends[FZ_ENT + 1];
    fzf_t f = { NULL, 0, 0 }, cut = { NULL, 0, 0 };
    kv_db_t* db = NULL;
    kv_recovery_t info;
    kv_batch_t b;
    size_t at = 4, n = 0, queued = 0, nends = 1, committed = 0, i;
    unsigned damage, pos;
    int rc;
    if (size < 4)
        return;
    damage = data[0];
    pos = (unsigned)fz_ld(data + 1, 2);
    for (i = 0; i < sizeof vals; i++)
        vals[i] = (uint8_t)(i * 7u);
    ends[0] = 0;
    kv_batch_init(&b);
    FZ(fz_db_open(&f, &db, &info) == KV_OK);
    while (at < size && n + 1 < FZ_ENT && nends < FZ_ENT && f.len < FZ_IMG) {
        unsigned c = data[at++], k = (c >> 3) % FZ_KEYS;
        fz_ent_t e;
        memset(&e, 0, sizeof e);
        e.type = (c & 7) == 2 ? KV_OP_DEL : KV_OP_PUT;
        e.key = keys[k];
        e.klen = klens[k];
        if ((c & 7) <= 2) {
            if (e.type == KV_OP_PUT) {
                e.vlen = at < size ? data[at++] : 0;
                e.val = vals + (n + queued) % FZ_ENT;
                FZ(kv_batch_put(&b, e.key, e.klen, e.val, e.vlen) == KV_OK);
            } else {
                FZ(kv_batch_del(&b, e.key, e.klen) == KV_OK);
            }
            e.seq = n + queued + 1;
            hist[n + queued++] = e;
            if (n + queued + 1 >= FZ_ENT)
                break;
        } else if ((c & 7) <= 4) {
            FZ(kv_db_write(db, &b, (c & 7) == 4) == KV_OK);
            kv_batch_clear(&b);
            if (n + queued > ends[nends - 1])
                ends[nends++] = n + queued;
            n += queued;
            queued = 0;
            committed = n;
        } else if ((c & 7) == 5) {
            FZ(kv_db_stage(db, &b) == KV_OK);
            kv_batch_clear(&b);
            if (n + queued > ends[nends - 1])
                ends[nends++] = n + queued;
            n += queued;
            queued = 0;
        } else if ((c & 7) == 6) {
            FZ(kv_db_commit(db, c >> 7) == KV_OK);
            committed = n;
        } else {
            FZ(kv_db_sync(db) == KV_OK);
        }
    }
    FZ(kv_db_last_seq(db) == committed);
    fz_check(db, hist, committed);
    if (damage & 1)
        FZ(kv_db_close(db) == KV_OK);
    fz_grow(&cut, f.len);
    memcpy(cut.p, f.p, f.len);
    if (!(damage & 1))
        FZ(kv_db_close(db) == KV_OK);
    db = NULL;
    if ((damage >> 1) % 3 == 1)
        cut.len = pos % (cut.len + 1);
    else if ((damage >> 1) % 3 == 2)
        cut.p[pos % cut.len] ^= (uint8_t)(1u << (damage >> 5));
    rc = fz_db_open(&cut, &db, &info);
    if (rc == KV_OK) {
        size_t got = (size_t)kv_db_last_seq(db);
        for (i = 0; i < nends && ends[i] != got; i++)
            ;
        FZ(i < nends && got <= committed);
        fz_check(db, hist, got);
        if ((damage >> 1) % 3 == 0)
            FZ(got == committed && !info.dropped);
        FZ(kv_db_close(db) == KV_OK);
    } else {
        FZ(rc == KV_ECORRUPT && (damage >> 1) % 3 == 2);
    }
    kv_batch_free(&b);
    free(f.p);
    free(cut.p);
}

static void fz_decode(const uint8_t* data, size_t size)
{
    uint8_t* p = (uint8_t*)malloc(size ? size : 1);
    size_t at = 0;
    kv_op_t op;
    FZ(p != NULL);
    if (size)
        memcpy(p, data, size);
    for (;;) {
        fz_ent_t e;
        size_t was = at, step = at < size ? fz_ref_op(p + at, size - at, &e) : 0;
        int rc = kv_batch_next(p, size, &at, &op);
        if (!step) {
            FZ(rc == (was == size ? 0 : -1) && at == was);
            break;
        }
        FZ(rc == 1 && at == was + step && at <= size && op.type == e.type && op.klen == e.klen && op.vlen == e.vlen);
        FZ(op.key == e.key && op.val == e.val);
    }
    free(p);
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    if (!size || size > FZ_IMG)
        return 0;
    if (data[0] % 4 == 0)
        fz_raw(data + 1, size - 1, data[0] & 4);
    else if (data[0] % 4 == 1)
        fz_frames(data + 1, size - 1);
    else if (data[0] % 4 == 2)
        fz_damage(data + 1, size - 1);
    else
        fz_decode(data + 1, size - 1);
    return 0;
}
