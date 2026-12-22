#include "kv-int.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

struct kv_db {
    kv_wal_t wal;
    kv_mem_t* mem;
    uint32_t staged, staged_last;
    uint64_t last_seq, first_seq;
};

static int kv_db_replay(void* ud, uint64_t seq, const uint8_t* ops, size_t n)
{
    kv_db_t* db = (kv_db_t*)ud;
    size_t at = 0;
    kv_op_t op;
    if (!db->first_seq)
        db->first_seq = seq;
    while (kv_batch_next(ops, n, &at, &op) > 0) {
        uint32_t node = kv_mem_alloc(db->mem, seq++, &op);
        if (!node)
            return KV_ENOMEM;
        kv_mem_link(db->mem, node);
    }
    return KV_OK;
}

int kv_db_open(const char* path, const kv_opts_t* opts, kv_db_t** out, kv_recovery_t* info)
{
    const kv_env_t* env = opts && opts->env ? opts->env : kv_env_posix();
    kv_recovery_t local;
    uint64_t seed = 0;
    kv_db_t* db;
    int rc, err;
    if (!out)
        return KV_EINVAL;
    *out = NULL;
    if (!path || !*path)
        return KV_EINVAL;
    if (!info)
        info = &local;
    memset(info, 0, sizeof *info);
    if (kv_entropy(&seed) != KV_OK)
        return KV_EIO;
    db = (kv_db_t*)calloc(1, sizeof *db);
    if (!db)
        return KV_ENOMEM;
    db->mem = kv_mem_new(seed);
    rc = db->mem ? kv_wal_open(&db->wal, env, path, opts ? opts->salt : 0, kv_db_replay, db, info) : KV_ENOMEM;
    if (rc != KV_OK) {
        err = errno;
        kv_mem_free(db->mem);
        free(db);
        errno = err;
        return rc;
    }
    db->last_seq = db->wal.next_seq - 1;
    *out = db;
    return KV_OK;
}

int kv_db_stage(kv_db_t* db, const kv_batch_t* b)
{
    size_t at = 0, pend = db->wal.pend_len;
    uint64_t first = db->wal.next_seq, seq = first;
    uint32_t head = 0, last = 0;
    kv_mark_t mark;
    kv_op_t op;
    uint32_t ops = 0;
    int rc;
    if (db->wal.failed)
        return KV_EFAILED;
    if (!b->count)
        return KV_OK;
    if (b->count > UINT64_MAX - first)
        return KV_EINVAL;
    rc = kv_wal_append(&db->wal, b->count, b->p, b->len);
    if (rc != KV_OK)
        return rc;
    kv_mem_mark(db->mem, &mark);
    while (kv_batch_next(b->p, b->len, &at, &op) > 0) {
        uint32_t node = kv_mem_alloc(db->mem, seq++, &op);
        if (!node) {
            kv_mem_rewind(db->mem, &mark);
            db->wal.pend_len = pend;
            db->wal.next_seq = first;
            return KV_ENOMEM;
        }
        if (last)
            kv_mem_node(db->mem, last)->next[0] = node;
        else
            head = node;
        last = node;
        ops++;
    }
    if (at != b->len || ops != b->count) {
        kv_mem_rewind(db->mem, &mark);
        db->wal.pend_len = pend;
        db->wal.next_seq = first;
        return KV_EINVAL;
    }
    if (db->staged)
        kv_mem_node(db->mem, db->staged_last)->next[0] = head;
    else
        db->staged = head;
    db->staged_last = last;
    return KV_OK;
}

int kv_db_commit_wal(kv_db_t* db, int sync)
{
    if (db->wal.failed)
        return KV_EFAILED;
    return kv_wal_commit(&db->wal, sync);
}

int kv_db_commit_link(kv_db_t* db, int wal_rc)
{
    uint32_t n = db->staged;
    uint64_t next = db->wal.next_seq;
    db->staged = db->staged_last = 0;
    if (wal_rc != KV_OK)
        return wal_rc;
    while (n) {
        uint32_t after = kv_mem_node(db->mem, n)->next[0];
        kv_mem_link(db->mem, n);
        n = after;
    }
    db->last_seq = next - 1;
    return KV_OK;
}

int kv_db_commit(kv_db_t* db, int sync)
{
    int rc = kv_db_commit_wal(db, sync);
    return kv_db_commit_link(db, rc);
}

int kv_db_write(kv_db_t* db, const kv_batch_t* b, int sync)
{
    int rc = kv_db_stage(db, b);
    return rc == KV_OK ? kv_db_commit(db, sync) : rc;
}

int kv_db_sync(kv_db_t* db)
{
    return kv_wal_sync(&db->wal);
}

int kv_db_get(const kv_db_t* db, const void* key, size_t klen, const uint8_t** val, size_t* vlen)
{
    kv_op_t op;
    if (!key && klen)
        return KV_EINVAL;
    if (!kv_mem_find(db->mem, key, klen, db->last_seq, &op) || op.type == KV_OP_DEL)
        return KV_NOTFOUND;
    *val = op.val;
    *vlen = op.vlen;
    return KV_OK;
}

uint64_t kv_db_last_seq(const kv_db_t* db)
{
    return db->last_seq;
}

const kv_mem_t* kv_db_mem(const kv_db_t* db)
{
    return db->mem;
}

uint64_t kv_db_first_seq(const kv_db_t* db)
{
    return db->first_seq;
}

void kv_db_resume(kv_db_t* db, uint64_t last)
{
    db->wal.next_seq = db->wal.written_seq = last + 1;
    db->last_seq = last;
}

void kv_db_drop(kv_db_t* db)
{
    if (!db)
        return;
    kv_wal_drop(&db->wal);
    kv_mem_free(db->mem);
    free(db);
}

int kv_db_close(kv_db_t* db)
{
    int rc, err;
    if (!db)
        return KV_OK;
    rc = kv_wal_close(&db->wal);
    err = errno;
    kv_mem_free(db->mem);
    free(db);
    errno = err;
    return rc;
}
