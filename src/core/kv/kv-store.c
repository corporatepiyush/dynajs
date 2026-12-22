#include "kv-int.h"
#include "kv-compact.h"
#include "kv-man.h"
#include "kv-store.h"
#include "../dyn-pool.h"

#include <errno.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>

#define KV_FLUSH_DEFAULT ((size_t)8 << 20)
#define KV_MAN_DEFAULT ((size_t)64 << 10)
#define KV_MANIFEST "MANIFEST"
#define KV_MANIFEST_TMP "MANIFEST.tmp"
/* Holds the store lock; non-empty once the manifest lists a log, so that a lost manifest is noticed. */
#define KV_LOCK "LOCK"
#define KV_LOCK_MARK "DYKVLOCK"

enum { KV_JOB_FLUSH, KV_JOB_COMPACT, KV_JOB_MOVE };

/* The worker owns the manifest, edit and next from submit until done runs on the store's thread. */
typedef struct {
    kv_batch_t edit;
    kv_ver_t next;
    kv_plan_t plan;
    const kv_mem_t* mem;
    uint64_t written, min_snap;
    /* committed: next is durable and done puts it in place of the store's version. */
    int kind, rc, committed;
} kv_job_t;

struct kv_snap {
    uint64_t seq;
};

typedef struct {
    uint64_t seq;
    uint32_t refs;
} kv_snap_slot_t;

struct kv_store {
    const kv_env_t* env;
    char* dir;
    void* lock;
    kv_wal_t man;
    /* Changed only on the store's thread while no job runs, so a job may read it. */
    kv_ver_t ver;
    /* db takes the writes; imm is frozen until its table is installed. */
    kv_db_t *db, *imm;
    kv_cache_t* cache;
    dyn_pool_t* pool;
    dyn_pool_chan_t* chan;
    kv_sst_opts_t sst;
    kv_limits_t lim;
    size_t flush_bytes, man_base, man_limit;
    uint32_t turn[KV_LEVELS];
    uint64_t flushes, compactions, moves, stalls, flush_written, compact_written, man_bytes;
    kv_snap_slot_t* snap_tab;
    uint32_t snap_head, snap_tail, snap_cap;
    uint64_t nsnaps;
    /* want: a level may be over its limit. */
    int busy, failed, want;
    void (*unlock_w)(void*);
    void (*lock_w)(void*);
    void* lock_ud;
    kv_job_t job;
};

static inline void kv_unlock_w(kv_store_t* s)
{
    if (s->unlock_w)
        s->unlock_w(s->lock_ud);
}

static inline void kv_lock_w(kv_store_t* s)
{
    if (s->lock_w)
        s->lock_w(s->lock_ud);
}

void kv_store_set_lock_hooks(kv_store_t* s, void (*unlock_w)(void*), void (*lock_w)(void*), void* ud)
{
    if (!s)
        return;
    s->unlock_w = unlock_w;
    s->lock_w = lock_w;
    s->lock_ud = ud;
}

static int kv_open_error(void)
{
    return errno == ENOMEM ? KV_ENOMEM : KV_EIO;
}

/* The size of the file at path, or *found 0 when there is none. Never creates it. */
static int kv_probe(const kv_store_t* s, const char* path, int* found, uint64_t* size)
{
    void* f = s->env->open_read(s->env->ud, path);
    int rc;
    *found = 0;
    *size = 0;
    if (!f)
        return errno == ENOENT ? KV_OK : kv_open_error();
    rc = s->env->size(s->env->ud, f, size) == 0 ? KV_OK : KV_EIO;
    s->env->close(s->env->ud, f);
    *found = 1;
    return rc;
}

/* Needs no directory sync for a log: the manifest names the last retired one, and a new log syncs the directory. */
static int kv_remove(const kv_store_t* s, const char* path)
{
    return s->env->remove(s->env->ud, path) != 0 && errno != ENOENT ? KV_EIO : KV_OK;
}

static int kv_remove_num(const kv_store_t* s, uint64_t num, const char* ext)
{
    char* path = kv_path(s->dir, num, ext);
    int rc;
    if (!path)
        return KV_ENOMEM;
    rc = kv_remove(s, path);
    free(path);
    return rc;
}

static int kv_sync_names(const kv_store_t* s)
{
    char* path = kv_path(s->dir, 0, KV_MANIFEST);
    int rc;
    if (!path)
        return KV_ENOMEM;
    rc = s->env->sync_dir(s->env->ud, path) == 0 ? KV_OK : kv_open_error();
    free(path);
    return rc;
}

/* A listed log must be on disk; a new one must hold nothing a manifest does not know of. *fresh: it held nothing. */
static int kv_log_open(const kv_store_t* s, uint64_t num, int listed, kv_db_t** out, int* fresh)
{
    kv_opts_t o = { NULL, 0 };
    char* path = kv_path(s->dir, num, ".log");
    uint64_t size = 0;
    int found = 0, rc;
    *out = NULL;
    *fresh = 0;
    if (!path)
        return KV_ENOMEM;
    rc = kv_probe(s, path, &found, &size);
    if (rc == KV_OK && (listed ? !found || size < KV_WAL_HDR : size > KV_WAL_HDR))
        rc = KV_ECORRUPT;
    if (rc == KV_OK) {
        *fresh = !listed;
        o.env = s->env;
        rc = kv_db_open(path, &o, out, NULL);
    }
    free(path);
    return rc;
}

/* Synced and marked: after KV_OK nothing but damage can lose the edit, and damage is detected. */
static int kv_man_commit(kv_store_t* s, const kv_batch_t* e)
{
    int rc = kv_wal_append(&s->man, e->count, e->p, e->len);
    if (rc == KV_OK)
        rc = kv_wal_mark(&s->man);
    return rc;
}

static int kv_man_replay(void* ud, uint64_t seq, const uint8_t* ops, size_t n)
{
    (void)seq;
    return kv_ver_apply((kv_ver_t*)ud, ops, n);
}

/* A snapshot of v in a new file takes the manifest's place; the old one stays whole until the rename. */
static int kv_man_rewrite(kv_store_t* s, const kv_ver_t* v)
{
    char *tmp = kv_path(s->dir, 0, KV_MANIFEST_TMP), *path = kv_path(s->dir, 0, KV_MANIFEST);
    kv_recovery_t info;
    kv_batch_t b;
    kv_ver_t none;
    kv_wal_t w;
    int rc = tmp && path ? KV_OK : KV_ENOMEM, renamed = 0, full = 0;
    memset(&w, 0, sizeof w);
    memset(&none, 0, sizeof none);
    memset(&info, 0, sizeof info);
    kv_batch_init(&b);
    /* The snapshot names no removed file, so every removal must be durable first. */
    if (rc == KV_OK)
        rc = kv_sync_names(s);
    if (rc == KV_OK)
        rc = kv_wal_open(&w, s->env, tmp, 0, kv_man_replay, &none, &info);
    if (rc == KV_OK) {
        rc = kv_ver_snapshot(v, &b);
        full = rc == KV_EINVAL;
    }
    if (rc == KV_OK)
        rc = kv_wal_append(&w, b.count, b.p, b.len);
    if (rc == KV_OK)
        rc = kv_wal_mark(&w);
    if (rc == KV_OK) {
        renamed = s->env->rename(s->env->ud, tmp, path) == 0;
        rc = renamed ? kv_sync_names(s) : KV_EIO;
    }
    if (renamed) {
        kv_wal_drop(&s->man);
        s->man = w;
        s->man_limit = w.size > s->man_base / 4 ? (size_t)w.size * 4 : s->man_base;
    } else if (w.file) {
        kv_wal_drop(&w);
        (void)kv_remove(s, tmp);
    }
    kv_ver_free(&none);
    kv_batch_free(&b);
    free(tmp);
    free(path);
    /* A snapshot over one frame's limit is not written: the manifest stays whole and goes on growing. */
    if (full) {
        s->man_limit = (size_t)s->man.size * 2;
        rc = KV_OK;
    }
    return rc;
}

static int kv_table_open(const kv_store_t* s, kv_tab_t* tab)
{
    char* path = kv_path(s->dir, tab->num, ".sst");
    const uint8_t* last = NULL;
    size_t nlast = 0;
    kv_sst_info_t info;
    int rc;
    if (!path)
        return KV_ENOMEM;
    errno = 0;
    rc = kv_sst_open(s->env, path, &tab->t);
    if (rc == KV_EIO && errno == ENOENT)
        rc = KV_ECORRUPT;
    free(path);
    if (rc != KV_OK)
        return rc;
    kv_sst_info(tab->t, &info);
    kv_sst_last(tab->t, &last, &nlast);
    if (info.entries != tab->entries || info.bytes != tab->bytes || info.max_seq != tab->max_seq ||
        kv_cmp(last, nlast, tab->key + tab->lo, tab->hi))
        return KV_ECORRUPT;
    kv_sst_use_cache(tab->t, s->cache);
    if (info.entries > 0) {
        kv_sst_iter_t* it = NULL;
        kv_op_t op;
        uint64_t seq = 0;
        rc = kv_sst_iter_new(tab->t, &it);
        if (rc != KV_OK)
            return rc;
        rc = kv_sst_iter_next(it, &op, &seq);
        if (rc == KV_OK && kv_cmp(op.key, op.klen, tab->key, tab->lo))
            rc = KV_ECORRUPT;
        else if (rc == KV_NOTFOUND)
            rc = KV_ECORRUPT;
        kv_sst_iter_free(it);
        if (rc != KV_OK)
            return rc;
    }
    return KV_OK;
}

/* Opens every table of v that has no reader yet; v closes them. */
static int kv_tables_open(const kv_store_t* s, kv_ver_t* v)
{
    uint32_t l, i;
    for (l = 0; l < KV_LEVELS; l++)
        for (i = 0; i < v->lvl[l].n; i++)
            if (!v->lvl[l].tab[i].t) {
                int rc = kv_table_open(s, &v->lvl[l].tab[i]);
                if (rc != KV_OK)
                    return rc;
            }
    return KV_OK;
}

/* Applies the job's edit to next, checks the files it adds, then makes it durable. */
static int kv_job_commit(kv_store_t* s)
{
    kv_job_t* j = &s->job;
    int rc = kv_ver_ops(&j->next, j->edit.p, j->edit.len);
    if (rc == KV_OK)
        rc = kv_tables_open(s, &j->next);
    if (rc == KV_OK)
        rc = kv_man_commit(s, &j->edit);
    return rc;
}

/* Table N.sst is the flush of N.log, so a crash leaves nothing that a later flush of that log does not rewrite. */
static int kv_job_flush(kv_store_t* s)
{
    kv_job_t* j = &s->job;
    uint64_t num = s->ver.log[0];
    kv_op_t first, last;
    kv_sst_info_t info;
    int rc = KV_OK;
    if (kv_mem_first(j->mem)) {
        char* path = kv_path(s->dir, num, ".sst");
        kv_tab_t t;
        if (!path)
            return KV_ENOMEM;
        rc = kv_sst_flush_info(s->env, path, j->mem, &s->sst, &info, &first, &last);
        free(path);
        if (rc != KV_OK)
            return rc;
        memset(&t, 0, sizeof t);
        t.num = num;
        t.entries = info.entries;
        t.bytes = info.bytes;
        t.max_seq = info.max_seq;
        t.lo = (uint16_t)first.klen;
        t.hi = (uint16_t)last.klen;
        t.key = (uint8_t*)malloc((size_t)t.lo + t.hi + 1);
        if (!t.key)
            return KV_ENOMEM;
        if (t.lo)
            memcpy(t.key, first.key, t.lo);
        if (t.hi)
            memcpy(t.key + t.lo, last.key, t.hi);
        j->written = info.bytes;
        rc = kv_edit_table(&j->edit, &t);
        free(t.key);
    }
    if (rc == KV_OK)
        rc = kv_edit_retire(&j->edit, num);
    if (rc == KV_OK)
        rc = kv_job_commit(s);
    if (rc != KV_OK)
        return rc;
    j->committed = 1;
    return kv_remove_num(s, num, ".log");
}

static int kv_job_inputs(kv_store_t* s)
{
    const kv_plan_t* p = &s->job.plan;
    int rc = KV_OK;
    uint32_t i;
    for (i = 0; rc == KV_OK && i < p->nup; i++)
        rc = kv_edit_drop(&s->job.edit, s->ver.lvl[p->level].tab[p->up + i].num);
    for (i = 0; rc == KV_OK && i < p->ndown; i++)
        rc = kv_edit_drop(&s->job.edit, s->ver.lvl[p->level + 1].tab[p->down + i].num);
    return rc;
}

/* The output numbers are durably reserved before a file is created, so that a crash leaves no unknown table. */
static int kv_job_compact(kv_store_t* s)
{
    kv_job_t* j = &s->job;
    uint64_t first = s->ver.next, count = kv_plan_reserve(&s->ver, &s->lim, &j->plan);
    kv_merge_t m = { s->env, s->dir, &s->sst, &s->ver, s->lim.table_bytes, j->min_snap };
    uint32_t i;
    int rc = kv_edit_reserve(&j->edit, first, count);
    if (rc == KV_OK)
        rc = kv_job_commit(s);
    if (rc != KV_OK)
        return rc;
    kv_batch_clear(&j->edit);
    rc = kv_job_inputs(s);
    if (rc == KV_OK)
        rc = kv_merge(&m, &j->plan, first, count, &j->edit, &j->written);
    if (rc == KV_OK)
        rc = kv_edit_release(&j->edit, first);
    if (rc == KV_OK)
        rc = kv_job_commit(s);
    if (rc != KV_OK)
        return rc;
    j->committed = 1;
    for (i = 0; rc == KV_OK && i < j->next.gone.n; i++)
        rc = kv_remove_num(s, j->next.gone.tab[i].num, ".sst");
    /* The next removing edit forgets these names. */
    return rc == KV_OK ? kv_sync_names(s) : rc;
}

static int kv_job_move(kv_store_t* s)
{
    kv_job_t* j = &s->job;
    kv_tab_t t = s->ver.lvl[j->plan.level].tab[j->plan.up];
    int rc = kv_job_inputs(s);
    t.level++;
    if (rc == KV_OK)
        rc = kv_edit_table(&j->edit, &t);
    if (rc == KV_OK)
        rc = kv_job_commit(s);
    if (rc == KV_OK)
        j->committed = 1;
    return rc;
}

/* Runs on the store's pool thread. */
static void kv_job_work(void* arg)
{
    kv_store_t* s = (kv_store_t*)arg;
    kv_job_t* j = &s->job;
    int rc = kv_ver_clone(&s->ver, &j->next);
    if (rc == KV_OK)
        rc = j->kind == KV_JOB_FLUSH ? kv_job_flush(s) : j->kind == KV_JOB_MOVE ? kv_job_move(s) : kv_job_compact(s);
    if (rc == KV_OK && s->man.size > s->man_limit)
        rc = kv_man_rewrite(s, &j->next);
    j->rc = rc;
}

static void kv_job_done(void* arg)
{
    kv_store_t* s = (kv_store_t*)arg;
    kv_job_t* j = &s->job;
    if (j->committed) {
        kv_ver_sweep(&j->next);
        kv_ver_drop(&s->ver);
        s->ver = j->next;
        memset(&j->next, 0, sizeof j->next);
        if (j->kind == KV_JOB_FLUSH) {
            s->flushes += j->written != 0;
            s->flush_written += j->written;
            kv_db_drop(s->imm);
            s->imm = NULL;
        } else {
            s->compactions += j->kind == KV_JOB_COMPACT;
            s->moves += j->kind == KV_JOB_MOVE;
            s->compact_written += j->written;
        }
        s->want = 1;
    } else {
        kv_ver_discard(&j->next);
    }
    s->man_bytes = s->man.size;
    if (j->rc != KV_OK)
        s->failed = j->rc;
    s->busy = 0;
}

static void kv_job_start(kv_store_t* s, int kind)
{
    kv_job_t* j = &s->job;
    j->kind = kind;
    j->mem = s->imm ? kv_db_mem(s->imm) : NULL;
    j->written = 0;
    j->min_snap = s->snap_head < s->snap_tail ? s->snap_tab[s->snap_head].seq : UINT64_MAX;
    j->rc = KV_OK;
    j->committed = 0;
    kv_batch_clear(&j->edit);
    s->busy = 1;
    if (!s->chan || dyn_pool_submit(s->chan, kv_job_work, kv_job_done, s) != 0) {
        kv_unlock_w(s);
        kv_job_work(s);
        kv_lock_w(s);
        kv_job_done(s);
    }
}

static void kv_store_wait(kv_store_t* s)
{
    while (s->busy) {
        dyn_pool_drain(s->chan);
        if (s->busy) {
            struct pollfd p = { 0, POLLIN, 0 };
            p.fd = dyn_pool_wake_fd(s->chan);
            kv_unlock_w(s);
            (void)poll(&p, 1, -1);
            kv_lock_w(s);
        }
    }
}

/* Starts the compaction a level asks for; without a pool it runs them all before returning. */
static void kv_schedule(kv_store_t* s)
{
    while (s->want && !s->busy && !s->failed) {
        if (!kv_pick(&s->ver, &s->lim, 0, s->turn, &s->job.plan)) {
            s->want = 0;
            return;
        }
        kv_job_start(s, s->job.plan.move ? KV_JOB_MOVE : KV_JOB_COMPACT);
    }
}

/* Lists log num in the manifest; on KV_OK db is open and empty, else nothing refers to it. */
static int kv_log_add(kv_store_t* s, uint64_t num, kv_db_t** db)
{
    kv_batch_t e;
    int fresh = 0, rc, tried = 0;
    kv_unlock_w(s);
    rc = kv_log_open(s, num, 0, db, &fresh);
    kv_batch_init(&e);
    if (rc == KV_OK)
        rc = kv_edit_log(&e, num);
    if (rc == KV_OK) {
        tried = 1;
        rc = kv_man_commit(s, &e);
    }
    kv_lock_w(s);
    if (tried) {
        if (rc == KV_OK)
            rc = kv_ver_apply(&s->ver, e.p, e.len);
        if (rc != KV_OK)
            s->failed = rc;
    }
    kv_batch_free(&e);
    if (rc != KV_OK) {
        kv_db_drop(*db);
        *db = NULL;
        /* Left behind, it could end up below the next free number and never be used or removed. */
        if (fresh && !tried) {
            kv_unlock_w(s);
            (void)kv_remove_num(s, num, ".log");
            kv_lock_w(s);
        }
    }
    s->man_bytes = s->man.size;
    return rc;
}

/* The old log is synced before the new one exists, so a power loss cannot keep later writes and lose earlier ones. */
static int kv_rotate(kv_store_t* s)
{
    uint64_t last = kv_db_last_seq(s->db);
    uint64_t next_num = s->ver.next;
    kv_db_t* next = NULL;
    int rc;
    kv_unlock_w(s);
    rc = kv_db_sync(s->db);
    kv_lock_w(s);
    if (rc != KV_OK) {
        s->failed = rc;
        return rc;
    }
    rc = kv_log_add(s, next_num, &next);
    if (rc != KV_OK)
        return rc;
    kv_db_resume(next, last);
    s->imm = s->db;
    s->db = next;
    kv_job_start(s, KV_JOB_FLUSH);
    return s->failed;
}

/* The write stall: waits for the running job, then compacts while a level is too far behind for another flush. */
static int kv_store_room(kv_store_t* s)
{
    if (s->busy) {
        s->stalls++;
        kv_store_wait(s);
    }
    while (!s->failed && kv_pick(&s->ver, &s->lim, 1, s->turn, &s->job.plan)) {
        s->stalls++;
        kv_job_start(s, s->job.plan.move ? KV_JOB_MOVE : KV_JOB_COMPACT);
        kv_store_wait(s);
    }
    return s->failed ? s->failed : kv_rotate(s);
}

/* Replays the listed logs; every one but the newest is flushed before the store opens. */
static int kv_store_logs(kv_store_t* s)
{
    uint64_t last = s->ver.seq;
    for (;;) {
        kv_db_t* db;
        uint64_t first;
        int fresh, rc = kv_log_open(s, s->ver.log[0], 1, &db, &fresh);
        if (rc != KV_OK)
            return rc;
        first = kv_db_first_seq(db);
        if (first && first != last + 1) {
            kv_db_drop(db);
            return KV_ECORRUPT;
        }
        if (first)
            last = kv_db_last_seq(db);
        else
            kv_db_resume(db, last);
        if (s->ver.nlog == 1) {
            s->db = db;
            return KV_OK;
        }
        s->imm = db;
        kv_job_start(s, KV_JOB_FLUSH);
        kv_store_wait(s);
        if (s->failed)
            return s->failed;
    }
}

/* No log is listed: a new store. A table 1 here means the manifest was lost, and it must not be overwritten. */
static int kv_store_create(kv_store_t* s)
{
    char* path = kv_path(s->dir, 1, ".sst");
    uint64_t size = 0;
    int found = 0, rc;
    if (!path)
        return KV_ENOMEM;
    rc = kv_probe(s, path, &found, &size);
    free(path);
    if (rc != KV_OK)
        return rc;
    if (found && size)
        return KV_ECORRUPT;
    return kv_log_add(s, 1, &s->db);
}

static int kv_store_lock(kv_store_t* s, int* marked)
{
    char* path = kv_path(s->dir, 0, KV_LOCK);
    uint64_t size = 0;
    int err;
    if (!path)
        return KV_ENOMEM;
    s->lock = s->env->open(s->env->ud, path);
    err = errno;
    free(path);
    errno = err;
    if (!s->lock)
        return err == EWOULDBLOCK ? KV_EBUSY : kv_open_error();
    if (s->env->size(s->env->ud, s->lock, &size) != 0)
        return KV_EIO;
    *marked = size != 0;
    return KV_OK;
}

/* Written only after the manifest holds a log. */
static int kv_store_mark(kv_store_t* s)
{
    int rc = kv_io_write(s->env, s->lock, (const uint8_t*)KV_LOCK_MARK, sizeof KV_LOCK_MARK - 1, 0);
    if (rc == KV_OK && s->env->sync(s->env->ud, s->lock) != 0)
        rc = KV_EIO;
    return rc == KV_OK ? kv_sync_names(s) : rc;
}

/* The crash may have come between an edit and the removals it allows, or inside a compaction. */
static int kv_store_clean(kv_store_t* s)
{
    kv_batch_t e;
    uint64_t i;
    int rc = KV_OK;
    if (s->ver.retired)
        rc = kv_remove_num(s, s->ver.retired, ".log");
    for (i = 0; rc == KV_OK && i < s->ver.ndead; i++)
        rc = kv_remove_num(s, s->ver.dead[i], ".sst");
    for (i = 0; rc == KV_OK && i < s->ver.npend; i++)
        rc = kv_remove_num(s, s->ver.pend + i, ".sst");
    if (rc == KV_OK && (s->ver.ndead || s->ver.npend))
        rc = kv_sync_names(s);
    if (rc != KV_OK || !s->ver.npend)
        return rc;
    kv_batch_init(&e);
    rc = kv_edit_release(&e, s->ver.pend);
    if (rc == KV_OK)
        rc = kv_man_commit(s, &e);
    if (rc == KV_OK)
        rc = kv_ver_apply(&s->ver, e.p, e.len);
    kv_batch_free(&e);
    return rc;
}

/* A log the crash left before its edit: it holds no batch, and only the next free number can be it. */
static int kv_store_orphan(kv_store_t* s)
{
    char* path = kv_path(s->dir, s->ver.next, ".log");
    uint64_t size = 0;
    int found = 0, rc;
    if (!path)
        return KV_ENOMEM;
    rc = kv_probe(s, path, &found, &size);
    if (rc == KV_OK && found && size <= KV_WAL_HDR)
        rc = kv_remove(s, path);
    free(path);
    return rc;
}

static int kv_store_manifest(kv_store_t* s, int marked)
{
    char* path = kv_path(s->dir, 0, KV_MANIFEST);
    kv_recovery_t info;
    int rc;
    if (!path)
        return KV_ENOMEM;
    memset(&info, 0, sizeof info);
    rc = kv_wal_open(&s->man, s->env, path, 0, kv_man_replay, &s->ver, &info);
    free(path);
    if (rc != KV_OK)
        return rc;
    if (marked && !s->ver.nlog)
        return KV_ECORRUPT;
    /* An edit is vouched for before anything is removed on its word. */
    if (s->man.size > KV_WAL_HDR && !s->man.marked)
        rc = kv_wal_mark(&s->man);
    s->man_bytes = s->man.size;
    return rc;
}

static int kv_store_load(kv_store_t* s)
{
    int marked = 0, rc = kv_store_lock(s, &marked);
    char* tmp;
    if (rc == KV_OK)
        rc = kv_store_manifest(s, marked);
    if (rc != KV_OK)
        return rc;
    tmp = kv_path(s->dir, 0, KV_MANIFEST_TMP);
    if (!tmp)
        return KV_ENOMEM;
    rc = kv_remove(s, tmp);
    free(tmp);
    if (rc == KV_OK)
        rc = kv_tables_open(s, &s->ver);
    if (rc == KV_OK)
        rc = s->ver.nlog ? kv_store_orphan(s) : kv_store_create(s);
    if (rc == KV_OK && !marked)
        rc = kv_store_mark(s);
    if (rc == KV_OK)
        rc = kv_store_clean(s);
    if (rc == KV_OK && !s->db)
        rc = kv_store_logs(s);
    s->want = 1;
    return rc;
}

static void kv_store_free(kv_store_t* s)
{
    int err = errno;
    free(s->snap_tab);
    s->snap_tab = NULL;
    s->snap_head = 0;
    s->snap_tail = 0;
    s->snap_cap = 0;
    s->nsnaps = 0;
    kv_db_drop(s->db);
    kv_db_drop(s->imm);
    kv_ver_free(&s->ver);
    if (s->man.file)
        kv_wal_drop(&s->man);
    dyn_pool_chan_free(s->chan);
    dyn_pool_free(s->pool);
    kv_cache_free(s->cache);
    kv_batch_free(&s->job.edit);
    if (s->lock)
        s->env->close(s->env->ud, s->lock);
    free(s->dir);
    free(s);
    errno = err;
}

static int kv_env_ok(const kv_env_t* env)
{
    return !env || (env->open_read && env->remove && env->rename);
}

/* 0 for options that cannot work together. */
static int kv_limits(const kv_store_opts_t* o, size_t flush, kv_limits_t* lim)
{
    lim->l0_trigger = o->l0_trigger ? o->l0_trigger : 4;
    lim->l0_stop = o->l0_stop ? o->l0_stop : lim->l0_trigger > UINT32_MAX / 3 ? UINT32_MAX : lim->l0_trigger * 3;
    lim->level_mult = o->level_mult ? o->level_mult : 10;
    lim->level_bytes = o->level_bytes ? o->level_bytes : flush > UINT64_MAX / 4 ? UINT64_MAX : (uint64_t)flush * 4;
    lim->table_bytes = o->table_bytes ? o->table_bytes : flush;
    return lim->l0_stop >= lim->l0_trigger && lim->level_mult >= 2;
}

int kv_store_open(const char* dir, const kv_store_opts_t* opts, kv_store_t** out)
{
    static const kv_store_opts_t none;
    kv_store_t* s;
    kv_limits_t lim;
    size_t n, flush;
    int rc;
    if (!out)
        return KV_EINVAL;
    *out = NULL;
    if (!opts)
        opts = &none;
    flush = opts->flush_bytes ? opts->flush_bytes : KV_FLUSH_DEFAULT;
    if (!dir || !*dir || !kv_env_ok(opts->env) || !kv_limits(opts, flush, &lim) ||
        opts->sst.block > KV_SST_BLOCK_SIZE_MAX || opts->sst.restart > KV_SST_RESTART_MAX ||
        opts->sst.bits > KV_SST_BITS_MAX)
        return KV_EINVAL;
    s = (kv_store_t*)calloc(1, sizeof *s);
    if (!s)
        return KV_ENOMEM;
    s->env = opts->env ? opts->env : kv_env_posix();
    s->sst = opts->sst;
    s->flush_bytes = flush;
    s->lim = lim;
    s->man_base = s->man_limit = opts->manifest_bytes ? opts->manifest_bytes : KV_MAN_DEFAULT;
    n = strlen(dir) + 1;
    s->dir = (char*)malloc(n);
    if (opts->cache_bytes)
        s->cache = kv_cache_new(opts->cache_bytes);
    /* A thread of its own: a job waits for nothing a caller holds, so a waiting caller cannot deadlock it. */
    if (opts->background) {
        s->pool = dyn_pool_new(1, 0);
        if (s->pool)
            s->chan = dyn_pool_chan_new(s->pool);
    }
    if (!s->dir || (opts->cache_bytes && !s->cache) || (opts->background && !s->chan)) {
        kv_store_free(s);
        return KV_ENOMEM;
    }
    memcpy(s->dir, dir, n);
    rc = kv_store_load(s);
    if (rc != KV_OK) {
        kv_store_free(s);
        return rc;
    }
    *out = s;
    return KV_OK;
}

int kv_store_write(kv_store_t* s, const kv_batch_t* b, int sync)
{
    return kv_store_write_group(s, &b, 1, sync, NULL);
}

int kv_store_write_group(kv_store_t* s, const kv_batch_t* const* batches, size_t n, int sync, int* rcs)
{
    const kv_mem_t* mem;
    size_t i, staged = 0;
    int any_ops = 0, first_err = KV_OK, rc;
    if (!n)
        return KV_OK;
    if (s->busy)
        dyn_pool_drain(s->chan);
    if (s->failed) {
        for (i = 0; rcs && i < n; i++)
            rcs[i] = KV_EFAILED;
        return KV_EFAILED;
    }
    for (i = 0; i < n; i++) {
        if (batches[i]->count) {
            any_ops = 1;
            break;
        }
    }
    mem = kv_db_mem(s->db);
    if (any_ops && kv_mem_first(mem) && kv_mem_bytes(mem) >= s->flush_bytes) {
        rc = kv_store_room(s);
        if (rc != KV_OK) {
            for (i = 0; rcs && i < n; i++)
                rcs[i] = rc;
            return rc;
        }
    }
    kv_schedule(s);
    if (s->failed) {
        for (i = 0; rcs && i < n; i++)
            rcs[i] = s->failed;
        return s->failed;
    }
    for (i = 0; i < n; i++) {
        rc = kv_db_stage(s->db, batches[i]);
        if (rcs)
            rcs[i] = rc;
        if (rc == KV_OK)
            staged++;
        else if (first_err == KV_OK)
            first_err = rc;
    }
    if (!staged)
        return first_err;
    kv_unlock_w(s);
    rc = kv_db_commit_wal(s->db, sync);
    kv_lock_w(s);
    rc = kv_db_commit_link(s->db, rc);
    if (rc == KV_EIO || rc == KV_EFAILED)
        s->failed = rc;
    if (rcs) {
        for (i = 0; i < n; i++)
            if (rcs[i] == KV_OK)
                rcs[i] = rc;
    }
    return rc != KV_OK ? rc : first_err;
}

/* Thread-safe table lookup with stack-local cursor; copies value via cb while block is pinned. */
static int kv_tables_get_copy(const kv_ver_t* v, const void* key, size_t klen, uint64_t snap, uint64_t hash,
    kv_val_copy_fn cb, void* cb_ud, int* out_type)
{
    kv_probe_t probe = { 0, 0, 0, KV_SST_SEED, hash, 0, 1 };
    uint64_t seq;
    uint32_t l, i;
    for (i = v->lvl[0].n; i; i--) {
        const kv_tab_t* t = &v->lvl[0].tab[i - 1];
        int rc;
        if (kv_cmp(key, klen, t->key, t->lo) < 0 || kv_cmp(key, klen, t->key + t->lo, t->hi) > 0)
            continue;
        rc = kv_sst_get_copy_probed(t->t, key, klen, snap, &probe, cb, cb_ud, out_type, &seq);
        if (rc != KV_NOTFOUND)
            return rc;
    }
    for (l = 1; l < KV_LEVELS; l++) {
        const kv_list_t* list = &v->lvl[l];
        const kv_tab_t* t;
        int rc;
        if (!list->n)
            continue;
        i = kv_ver_lower(list, key, klen);
        if (i == list->n)
            continue;
        t = &list->tab[i];
        if (kv_cmp(key, klen, t->key, t->lo) < 0)
            continue;
        rc = kv_sst_get_copy_probed(t->t, key, klen, snap, &probe, cb, cb_ud, out_type, &seq);
        if (rc != KV_NOTFOUND)
            return rc;
    }
    return KV_NOTFOUND;
}

int kv_store_get_copy_at(kv_store_t* s, const void* key, size_t klen, uint64_t snap, kv_val_copy_fn cb, void* ud)
{
    kv_op_t op;
    uint64_t hash;
    int found, type = KV_OP_PUT;
    if (!key && klen)
        return KV_EINVAL;
    if (klen > KV_KEY_MAX)
        return KV_NOTFOUND;
    hash = kv_sst_hash(key, klen, KV_SST_SEED);
    found = kv_mem_may_hold(kv_db_mem(s->db), hash) && kv_mem_find(kv_db_mem(s->db), key, klen, snap, &op);
    if (!found && s->imm)
        found = kv_mem_may_hold(kv_db_mem(s->imm), hash) && kv_mem_find(kv_db_mem(s->imm), key, klen, snap, &op);
    if (found) {
        if (op.type == KV_OP_DEL)
            return KV_NOTFOUND;
        return cb ? cb(ud, op.val, op.vlen) : KV_OK;
    }
    {
        int rc = kv_tables_get_copy(&s->ver, key, klen, snap, hash, cb, ud, &type);
        if (rc != KV_OK)
            return rc;
        return type == KV_OP_DEL ? KV_NOTFOUND : KV_OK;
    }
}

/* The newest entry of key in the tables: level 0 newest first, then one table a level. */
static int kv_tables_get(const kv_ver_t* v, const void* key, size_t klen, uint64_t snap, uint64_t hash, kv_op_t* op)
{
    kv_probe_t probe = { 0, 0, 0, KV_SST_SEED, hash, 0, 1 };
    uint64_t seq;
    uint32_t l, i;
    for (i = v->lvl[0].n; i; i--) {
        const kv_tab_t* t = &v->lvl[0].tab[i - 1];
        int rc;
        if (kv_cmp(key, klen, t->key, t->lo) < 0 || kv_cmp(key, klen, t->key + t->lo, t->hi) > 0)
            continue;
        rc = kv_sst_get_probed(t->t, key, klen, snap, &probe, op, &seq);
        if (rc != KV_NOTFOUND)
            return rc;
    }
    for (l = 1; l < KV_LEVELS; l++) {
        const kv_list_t* list = &v->lvl[l];
        const kv_tab_t* t;
        int rc;
        if (!list->n)
            continue;
        i = kv_ver_lower(list, key, klen);
        if (i == list->n)
            continue;
        t = &list->tab[i];
        if (kv_cmp(key, klen, t->key, t->lo) < 0)
            continue;
        rc = kv_sst_get_probed(t->t, key, klen, snap, &probe, op, &seq);
        if (rc != KV_NOTFOUND)
            return rc;
    }
    return KV_NOTFOUND;
}

int kv_store_get_at(kv_store_t* s, const void* key, size_t klen, uint64_t snap, const uint8_t** val, size_t* vlen)
{
    kv_op_t op;
    uint64_t hash;
    int found;
    if (!key && klen)
        return KV_EINVAL;
    if (klen > KV_KEY_MAX)
        return KV_NOTFOUND;
    hash = kv_sst_hash(key, klen, KV_SST_SEED);
    found = kv_mem_may_hold(kv_db_mem(s->db), hash) && kv_mem_find(kv_db_mem(s->db), key, klen, snap, &op);
    if (!found && s->imm)
        found = kv_mem_may_hold(kv_db_mem(s->imm), hash) && kv_mem_find(kv_db_mem(s->imm), key, klen, snap, &op);
    if (!found) {
        int rc = kv_tables_get(&s->ver, key, klen, snap, hash, &op);
        if (rc != KV_OK)
            return rc;
    }
    if (op.type == KV_OP_DEL)
        return KV_NOTFOUND;
    *val = op.val;
    *vlen = op.vlen;
    return KV_OK;
}

int kv_store_get(kv_store_t* s, const void* key, size_t klen, const uint8_t** val, size_t* vlen)
{
    return kv_store_get_at(s, key, klen, UINT64_MAX, val, vlen);
}

int kv_store_snap(kv_store_t* s, kv_snap_t** out)
{
    kv_snap_t* snap;
    uint64_t seq;
    if (!s || !out)
        return KV_EINVAL;
    *out = NULL;
    snap = (kv_snap_t*)calloc(1, sizeof *snap);
    if (!snap)
        return KV_ENOMEM;
    seq = kv_db_last_seq(s->db);
    if (s->snap_tail > s->snap_head && s->snap_tab[s->snap_tail - 1u].seq == seq) {
        s->snap_tab[s->snap_tail - 1u].refs++;
    } else {
        if (s->snap_tail == s->snap_cap) {
            uint32_t active = s->snap_tail - s->snap_head;
            if (s->snap_head > 0 && active <= s->snap_cap / 2u) {
                if (active)
                    memmove(s->snap_tab, s->snap_tab + s->snap_head, (size_t)active * sizeof *s->snap_tab);
                s->snap_head = 0;
                s->snap_tail = active;
            } else {
                kv_snap_slot_t* nt;
                size_t cap = s->snap_cap, ncap;
                if (cap > UINT32_MAX / 2u || cap > SIZE_MAX / (2u * sizeof *nt)) {
                    free(snap);
                    return KV_ENOMEM;
                }
                ncap = cap ? cap * 2u : 8u;
                nt = (kv_snap_slot_t*)calloc(ncap, sizeof *nt);
                if (!nt) {
                    free(snap);
                    return KV_ENOMEM;
                }
                if (active)
                    memcpy(nt, s->snap_tab + s->snap_head, (size_t)active * sizeof *nt);
                free(s->snap_tab);
                s->snap_tab = nt;
                s->snap_head = 0;
                s->snap_tail = active;
                s->snap_cap = (uint32_t)ncap;
            }
        }
        s->snap_tab[s->snap_tail].seq = seq;
        s->snap_tab[s->snap_tail].refs = 1u;
        s->snap_tail++;
    }
    snap->seq = seq;
    s->nsnaps++;
    *out = snap;
    return KV_OK;
}

void kv_store_unsnap(kv_store_t* s, kv_snap_t* snap)
{
    uint32_t lo, hi;
    if (!s || !snap)
        return;
    lo = s->snap_head;
    hi = s->snap_tail;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (s->snap_tab[mid].seq < snap->seq)
            lo = mid + 1u;
        else if (s->snap_tab[mid].seq > snap->seq)
            hi = mid;
        else {
            if (s->snap_tab[mid].refs > 0) {
                s->snap_tab[mid].refs--;
                if (s->nsnaps > 0)
                    s->nsnaps--;
            }
            break;
        }
    }
    while (s->snap_head < s->snap_tail && s->snap_tab[s->snap_head].refs == 0)
        s->snap_head++;
    if (s->snap_head == s->snap_tail) {
        s->snap_head = 0;
        s->snap_tail = 0;
    }
    free(snap);
}

uint64_t kv_snap_seq(const kv_snap_t* snap)
{
    return snap ? snap->seq : UINT64_MAX;
}

enum { KV_ISRC_MEM = 0, KV_ISRC_SST = 1 };

typedef struct {
    int kind, valid;
    const kv_mem_t* mem;
    const kv_node_t* node;
    const kv_tab_t* tab;
    uint32_t n, at;
    kv_sst_iter_t* it;
    kv_op_t op;
    uint64_t seq;
} kv_isrc_t;

struct kv_store_iter {
    kv_isrc_t* src;
    uint32_t n;
    uint64_t snap;
    uint8_t* last;
    size_t last_len, last_cap;
    int have_last, cur;
};

static int kv_isrc_next(kv_isrc_t* s)
{
    if (s->kind == KV_ISRC_MEM) {
        if (!s->node) {
            s->valid = 0;
            return KV_OK;
        }
        s->node = kv_node_next(s->mem, s->node);
        if (!s->node) {
            s->valid = 0;
            return KV_OK;
        }
        kv_node_read(s->node, &s->op, &s->seq);
        s->valid = 1;
        return KV_OK;
    }
    for (;;) {
        int rc;
        if (!s->it) {
            if (s->at >= s->n) {
                s->valid = 0;
                return KV_OK;
            }
            kv_sst_advise(s->tab[s->at].t, 1);
            rc = kv_sst_iter_new(s->tab[s->at].t, &s->it);
            if (rc != KV_OK)
                return rc;
        }
        rc = kv_sst_iter_next(s->it, &s->op, &s->seq);
        if (rc == KV_OK) {
            s->valid = 1;
            return KV_OK;
        }
        kv_sst_iter_free(s->it);
        s->it = NULL;
        s->at++;
        if (rc != KV_NOTFOUND) {
            s->valid = 0;
            return rc;
        }
    }
}

static int kv_isrc_init_mem(kv_isrc_t* s, const kv_mem_t* mem, const void* start, size_t start_len, uint64_t snap)
{
    s->kind = KV_ISRC_MEM;
    s->mem = mem;
    s->node = start_len ? kv_mem_seek(mem, start, start_len, snap) : kv_mem_first(mem);
    if (s->node) {
        kv_node_read(s->node, &s->op, &s->seq);
        s->valid = 1;
    }
    return KV_OK;
}

static int kv_isrc_init_sst(kv_isrc_t* s, const kv_tab_t* tab, uint32_t n, const void* start, size_t start_len,
    uint64_t snap)
{
    int rc;
    s->kind = KV_ISRC_SST;
    s->tab = tab;
    s->n = n;
    s->at = 0;
    if (!n)
        return KV_OK;
    kv_sst_advise(s->tab[0].t, 1);
    rc = kv_sst_iter_new(s->tab[0].t, &s->it);
    if (rc != KV_OK)
        return rc;
    if (start_len) {
        rc = kv_sst_iter_seek(s->it, start, start_len, snap);
        if (rc != KV_OK)
            return rc;
    }
    return kv_isrc_next(s);
}

void kv_store_iter_free(kv_store_iter_t* it)
{
    uint32_t i;
    if (!it)
        return;
    if (it->src) {
        for (i = 0; i < it->n; i++)
            kv_sst_iter_free(it->src[i].it);
    }
    free(it->src);
    free(it->last);
    free(it);
}

int kv_store_iter_new(kv_store_t* s, uint64_t snap, const void* start, size_t start_len, kv_store_iter_t** out)
{
    kv_store_iter_t* it;
    uint32_t max_src, i, l;
    int rc = KV_OK;
    if (!s || !out || (!start && start_len))
        return KV_EINVAL;
    *out = NULL;
    it = (kv_store_iter_t*)calloc(1, sizeof *it);
    if (!it)
        return KV_ENOMEM;
    it->snap = snap;
    it->cur = -1;
    max_src = 2u + s->ver.lvl[0].n + (KV_LEVELS - 1u);
    it->src = (kv_isrc_t*)calloc(max_src, sizeof *it->src);
    if (!it->src) {
        kv_store_iter_free(it);
        return KV_ENOMEM;
    }
    if (kv_mem_first(kv_db_mem(s->db)))
        rc = kv_isrc_init_mem(&it->src[it->n++], kv_db_mem(s->db), start, start_len, snap);
    if (rc == KV_OK && s->imm && kv_mem_first(kv_db_mem(s->imm)))
        rc = kv_isrc_init_mem(&it->src[it->n++], kv_db_mem(s->imm), start, start_len, snap);
    for (i = 0; rc == KV_OK && i < s->ver.lvl[0].n; i++) {
        const kv_tab_t* t = &s->ver.lvl[0].tab[i];
        if (start_len && kv_cmp(t->key + t->lo, t->hi, start, start_len) < 0)
            continue;
        rc = kv_isrc_init_sst(&it->src[it->n++], t, 1, start, start_len, snap);
    }
    for (l = 1; rc == KV_OK && l < KV_LEVELS; l++) {
        const kv_list_t* list = &s->ver.lvl[l];
        uint32_t idx;
        if (!list->n)
            continue;
        idx = start_len ? kv_ver_lower(list, start, start_len) : 0;
        if (idx < list->n)
            rc = kv_isrc_init_sst(&it->src[it->n++], &list->tab[idx], list->n - idx, start, start_len, snap);
    }
    if (rc != KV_OK) {
        kv_store_iter_free(it);
        return rc;
    }
    *out = it;
    return KV_OK;
}

static int kv_iter_save_key(kv_store_iter_t* it, const uint8_t* key, size_t klen)
{
    if (klen > it->last_cap) {
        size_t cap = it->last_cap ? it->last_cap * 2 : 256;
        uint8_t* p;
        if (cap < klen)
            cap = klen;
        p = (uint8_t*)realloc(it->last, cap);
        if (!p)
            return KV_ENOMEM;
        it->last = p;
        it->last_cap = cap;
    }
    if (klen)
        memcpy(it->last, key, klen);
    it->last_len = klen;
    it->have_last = 1;
    return KV_OK;
}

int kv_store_iter_next(kv_store_iter_t* it, kv_op_t* op)
{
    int rc;
    if (!it || !op)
        return KV_EINVAL;
    if (it->cur >= 0) {
        rc = kv_isrc_next(&it->src[it->cur]);
        it->cur = -1;
        if (rc != KV_OK)
            return rc;
    }
    for (;;) {
        int best = -1;
        uint32_t i;
        kv_isrc_t* s;
        for (i = 0; i < it->n; i++) {
            int c;
            if (!it->src[i].valid)
                continue;
            if (best < 0) {
                best = (int)i;
                continue;
            }
            c = kv_cmp(it->src[i].op.key, it->src[i].op.klen, it->src[best].op.key, it->src[best].op.klen);
            if (c < 0 || (!c && it->src[i].seq > it->src[best].seq))
                best = (int)i;
        }
        if (best < 0)
            return KV_NOTFOUND;
        s = &it->src[best];
        if (s->seq > it->snap) {
            rc = kv_isrc_next(s);
            if (rc != KV_OK)
                return rc;
            continue;
        }
        if (it->have_last && !kv_cmp(s->op.key, s->op.klen, it->last, it->last_len)) {
            rc = kv_isrc_next(s);
            if (rc != KV_OK)
                return rc;
            continue;
        }
        rc = kv_iter_save_key(it, s->op.key, s->op.klen);
        if (rc != KV_OK)
            return rc;
        if (s->op.type == KV_OP_DEL) {
            rc = kv_isrc_next(s);
            if (rc != KV_OK)
                return rc;
            continue;
        }
        *op = s->op;
        it->cur = best;
        return KV_OK;
    }
}

int kv_store_flush(kv_store_t* s)
{
    kv_store_wait(s);
    if (s->failed)
        return s->failed;
    if (kv_mem_first(kv_db_mem(s->db))) {
        int rc = kv_store_room(s);
        if (rc != KV_OK)
            return rc;
        kv_store_wait(s);
    }
    kv_schedule(s);
    return s->failed;
}

int kv_store_compact(kv_store_t* s)
{
    int rc = kv_store_flush(s);
    while (rc == KV_OK) {
        kv_store_wait(s);
        if (s->failed || !s->want)
            break;
        kv_schedule(s);
    }
    return rc == KV_OK ? s->failed : rc;
}

void kv_store_info(kv_store_t* s, kv_store_info_t* out)
{
    uint32_t i, l;
    if (s->busy)
        dyn_pool_drain(s->chan);
    memset(out, 0, sizeof *out);
    out->last_seq = kv_db_last_seq(s->db);
    for (l = 0; l < KV_LEVELS; l++) {
        out->level_tables[l] = s->ver.lvl[l].n;
        out->tables += s->ver.lvl[l].n;
        for (i = 0; i < s->ver.lvl[l].n; i++) {
            out->table_entries += s->ver.lvl[l].tab[i].entries;
            out->table_bytes += s->ver.lvl[l].tab[i].bytes;
        }
    }
    out->flushes = s->flushes;
    out->compactions = s->compactions;
    out->moves = s->moves;
    out->stalls = s->stalls;
    out->flush_written = s->flush_written;
    out->compact_written = s->compact_written;
    out->manifest_bytes = s->man_bytes;
    out->snapshots = s->nsnaps;
    out->mem_bytes = kv_mem_bytes(kv_db_mem(s->db));
    out->flushing = s->busy && s->job.kind == KV_JOB_FLUSH;
    out->compacting = s->busy && s->job.kind != KV_JOB_FLUSH;
    if (s->cache)
        kv_cache_stats(s->cache, &out->cache);
}

int kv_store_close(kv_store_t* s)
{
    int rc, r, err;
    if (!s)
        return KV_OK;
    s->unlock_w = NULL;
    s->lock_w = NULL;
    s->lock_ud = NULL;
    kv_store_wait(s);
    rc = s->failed ? KV_EFAILED : KV_OK;
    r = kv_db_close(s->db);
    s->db = NULL;
    if (rc == KV_OK)
        rc = r;
    err = errno;
    r = kv_wal_close(&s->man);
    if (rc == KV_OK)
        rc = r;
    kv_store_free(s);
    errno = err;
    return rc;
}
