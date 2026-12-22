/* Simulated directory: per file the page cache (cur), the platter (disk) and the writes not yet synced. */
#ifndef KV_SIM_H
#define KV_SIM_H

#include <errno.h>
#include "core/dyn-kv.h"

#define SIM_FILES 256

typedef struct {
    uint8_t* p;
    size_t len, cap;
} sim_buf_t;

typedef struct {
    uint64_t off;
    size_t n;
    uint8_t* data;
    int is_trunc;
} sim_op_t;

typedef struct {
    char name[96];
    /* gone: 1 unlinked but the directory not yet synced, 2 durably unlinked (the slot waits for its handle). */
    int used, entry_durable, locked, gone;
    /* refs: open handles, the slot lives on while one is open. from: 1 + the slot a rename not yet synced replaced
       or -1 for none, with old the name to go back to. */
    int refs, from;
    char old[96];
    sim_buf_t cur, disk;
    sim_op_t* ops;
    size_t nops, cops;
} sim_file_t;

typedef struct {
    sim_file_t f[SIM_FILES];
    long step, crash_at, fail_at;
    int dead, chaos, injected;
    fk_rng_t rng;
    kv_env_t env;
} sim_t;

static void sim_grow(sim_buf_t* b, size_t len)
{
    if (len > b->cap) {
        b->cap = len * 2 + 64;
        b->p = (uint8_t*)realloc(b->p, b->cap);
        if (!b->p)
            abort();
    }
    if (len > b->len)
        memset(b->p + b->len, 0, len - b->len);
    b->len = len;
}

static void sim_put(sim_buf_t* b, uint64_t off, const void* p, size_t n)
{
    if (off + n > b->len)
        sim_grow(b, (size_t)off + n);
    if (n)
        memcpy(b->p + off, p, n);
}

static void sim_copy(sim_buf_t* to, const sim_buf_t* from)
{
    to->len = 0;
    sim_put(to, 0, from->p, from->len);
}

static void sim_record(sim_file_t* f, uint64_t off, const void* p, size_t n, int is_trunc)
{
    sim_op_t* o;
    if (f->nops == f->cops) {
        f->cops = f->cops * 2 + 8;
        f->ops = (sim_op_t*)realloc(f->ops, f->cops * sizeof *f->ops);
        if (!f->ops)
            abort();
    }
    o = &f->ops[f->nops++];
    o->off = off;
    o->n = n;
    o->is_trunc = is_trunc;
    o->data = NULL;
    if (!is_trunc && n) {
        o->data = (uint8_t*)malloc(n);
        if (!o->data)
            abort();
        memcpy(o->data, p, n);
    }
}

static void sim_forget(sim_file_t* f)
{
    size_t i;
    for (i = 0; i < f->nops; i++)
        free(f->ops[i].data);
    f->nops = 0;
}

static void sim_apply(sim_buf_t* disk, const sim_op_t* o, size_t n)
{
    if (o->is_trunc)
        sim_grow(disk, (size_t)o->off);
    else
        sim_put(disk, o->off, o->data, n);
}

static void sim_persist(sim_file_t* f)
{
    size_t i;
    for (i = 0; i < f->nops; i++)
        sim_apply(&f->disk, &f->ops[i], f->ops[i].n);
    sim_forget(f);
}

/* 0 go on, 1 the process dies during this operation, 2 this one operation fails, -1 already dead. */
static int sim_step(sim_t* s)
{
    long k;
    if (s->dead) {
        errno = EIO;
        return -1;
    }
    k = s->step++;
    if (k == s->crash_at) {
        s->dead = 1;
        errno = EIO;
        return 1;
    }
    if (k == s->fail_at) {
        s->injected++;
        errno = ENOSPC;
        return 2;
    }
    return 0;
}

static void sim_drop(sim_file_t* f)
{
    sim_forget(f);
    f->used = f->gone = f->entry_durable = f->from = 0;
    f->cur.len = f->disk.len = 0;
}

static sim_file_t* sim_find(sim_t* s, const char* path, int create)
{
    int i;
    for (i = 0; i < SIM_FILES; i++)
        if (s->f[i].used && !s->f[i].gone && !strcmp(s->f[i].name, path))
            return &s->f[i];
    for (i = 0; create && i < SIM_FILES; i++)
        if (!s->f[i].used || (s->f[i].gone == 2 && !s->f[i].locked && !s->f[i].refs)) {
            sim_drop(&s->f[i]);
            s->f[i].used = 1;
            snprintf(s->f[i].name, sizeof s->f[i].name, "%s", path);
            return &s->f[i];
        }
    return NULL;
}

static void* sim_open(void* ud, const char* path)
{
    sim_t* s = (sim_t*)ud;
    int k = sim_step(s);
    sim_file_t* f;
    if (k == 1 && fk_chance(&s->rng, 50))
        sim_find(s, path, 1);
    if (k)
        return NULL;
    f = sim_find(s, path, 1);
    if (!f) {
        errno = ENOENT;
        return NULL;
    }
    if (f->locked) {
        errno = EWOULDBLOCK;
        return NULL;
    }
    f->locked = 1;
    f->refs++;
    return f;
}

static int sim_size(void* ud, void* h, uint64_t* out)
{
    if (sim_step((sim_t*)ud))
        return -1;
    *out = ((sim_file_t*)h)->cur.len;
    return 0;
}

static size_t sim_short(sim_t* s, size_t n)
{
    return s->chaos && n > 1 && fk_chance(&s->rng, 40) ? 1 + fk_below(&s->rng, (uint32_t)n) : n;
}

static ptrdiff_t sim_pread(void* ud, void* h, void* buf, size_t n, uint64_t off)
{
    sim_t* s = (sim_t*)ud;
    sim_file_t* f = (sim_file_t*)h;
    if (sim_step(s))
        return -1;
    if (s->chaos && fk_chance(&s->rng, 10)) {
        errno = EINTR;
        return -1;
    }
    if (off >= f->cur.len)
        return 0;
    if (n > f->cur.len - off)
        n = f->cur.len - (size_t)off;
    n = sim_short(s, n);
    memcpy(buf, f->cur.p + off, n);
    return (ptrdiff_t)n;
}

static ptrdiff_t sim_pwrite(void* ud, void* h, const void* buf, size_t n, uint64_t off)
{
    sim_t* s = (sim_t*)ud;
    sim_file_t* f = (sim_file_t*)h;
    int k = sim_step(s);
    if (k < 0)
        return -1;
    if (k) {
        size_t part = fk_below(&s->rng, (uint32_t)n + 1);
        if (part) {
            sim_put(&f->cur, off, buf, part);
            sim_record(f, off, buf, part, 0);
        }
        errno = ENOSPC;
        return -1;
    }
    if (s->chaos && fk_chance(&s->rng, 10)) {
        errno = EINTR;
        return -1;
    }
    n = sim_short(s, n);
    sim_put(&f->cur, off, buf, n);
    sim_record(f, off, buf, n, 0);
    return (ptrdiff_t)n;
}

/* A failed sync loses the dirty data as Linux does: cur keeps it, disk never gets it unless rewritten; sizes survive. */
static int sim_sync(void* ud, void* h)
{
    sim_t* s = (sim_t*)ud;
    sim_file_t* f = (sim_file_t*)h;
    int k = sim_step(s);
    if (k == 0 || (k == 1 && fk_chance(&s->rng, 50)))
        sim_persist(f);
    if (k == 2) {
        size_t i, keep = 0;
        for (i = 0; i < f->nops; i++)
            if (f->ops[i].is_trunc)
                f->ops[keep++] = f->ops[i];
            else
                free(f->ops[i].data);
        f->nops = keep;
        errno = EIO;
    }
    return k ? -1 : 0;
}

static int sim_truncate(void* ud, void* h, uint64_t len)
{
    sim_t* s = (sim_t*)ud;
    sim_file_t* f = (sim_file_t*)h;
    int k = sim_step(s);
    if (k == 0 || (k == 1 && fk_chance(&s->rng, 50))) {
        sim_grow(&f->cur, (size_t)len);
        sim_record(f, len, NULL, 0, 1);
    }
    return k ? -1 : 0;
}

/* Read-only handles share the file with no lock. */
static void* sim_open_read(void* ud, const char* path)
{
    sim_t* s = (sim_t*)ud;
    sim_file_t* f;
    if (sim_step(s))
        return NULL;
    f = sim_find(s, path, 0);
    if (!f)
        errno = ENOENT;
    else
        f->refs++;
    return f;
}

/* A writer handle and a reader of one file are not told apart: only the writer locks. */
static void sim_close(void* ud, void* h)
{
    sim_file_t* f = (sim_file_t*)h;
    (void)ud;
    f->refs--;
    f->locked = 0;
}

static int sim_sync_dir(void* ud, const char* path)
{
    sim_t* s = (sim_t*)ud;
    int k = sim_step(s), i;
    (void)path;
    if (k == 0 || (k == 1 && fk_chance(&s->rng, 50)))
        for (i = 0; i < SIM_FILES; i++)
            if (s->f[i].used) {
                s->f[i].entry_durable = 1;
                s->f[i].from = 0;
                if (s->f[i].gone)
                    s->f[i].gone = 2;
            }
    return k ? -1 : 0;
}

static int sim_remove(void* ud, const char* path)
{
    sim_t* s = (sim_t*)ud;
    int k = sim_step(s);
    if (k == 0 || (k == 1 && fk_chance(&s->rng, 50))) {
        sim_file_t* f = sim_find(s, path, 0);
        if (!f) {
            if (!k)
                errno = ENOENT;
            return -1;
        }
        f->gone = 1;
    }
    return k ? -1 : 0;
}

static int sim_rename(void* ud, const char* from, const char* to)
{
    sim_t* s = (sim_t*)ud;
    int k = sim_step(s);
    if (k == 0 || (k == 1 && fk_chance(&s->rng, 50))) {
        sim_file_t *f = sim_find(s, from, 0), *old = sim_find(s, to, 0);
        if (!f) {
            if (!k)
                errno = ENOENT;
            return -1;
        }
        if (old)
            old->gone = 1;
        f->from = old ? (int)(old - s->f) + 1 : -1;
        memcpy(f->old, f->name, sizeof f->old);
        snprintf(f->name, sizeof f->name, "%s", to);
    }
    return k ? -1 : 0;
}

static void sim_init(sim_t* s, uint64_t seed)
{
    static const kv_env_t proto = { NULL, sim_open, sim_size, sim_pread, sim_pwrite, sim_sync, sim_truncate,
        sim_close, sim_sync_dir, sim_open_read, sim_remove, sim_rename };
    memset(s, 0, sizeof *s);
    s->crash_at = s->fail_at = -1;
    s->rng.s = seed;
    s->env = proto;
    s->env.ud = s;
}

static void sim_free(sim_t* s)
{
    int i;
    for (i = 0; i < SIM_FILES; i++) {
        sim_forget(&s->f[i]);
        free(s->f[i].ops);
        free(s->f[i].cur.p);
        free(s->f[i].disk.p);
    }
    memset(s->f, 0, sizeof s->f);
}

static void sim_clone(sim_t* to, const sim_t* from)
{
    int i;
    size_t j;
    sim_init(to, from->rng.s);
    for (i = 0; i < SIM_FILES; i++) {
        const sim_file_t* a = &from->f[i];
        sim_file_t* b = &to->f[i];
        b->used = a->used;
        b->gone = a->gone;
        b->entry_durable = a->entry_durable;
        b->from = a->from;
        memcpy(b->name, a->name, sizeof b->name);
        memcpy(b->old, a->old, sizeof b->old);
        sim_copy(&b->cur, &a->cur);
        sim_copy(&b->disk, &a->disk);
        for (j = 0; j < a->nops; j++)
            sim_record(b, a->ops[j].off, a->ops[j].data, a->ops[j].n, a->ops[j].is_trunc);
    }
}

enum { SIM_KILL, SIM_LOSE_ALL, SIM_KEEP_ALL, SIM_LAST_ONLY, SIM_RANDOM };

/* Power loss: unsynced writes reach the disk in any subset; new extents may hold zeros or garbage. */
static void sim_tear(sim_t* s, sim_file_t* f, const sim_op_t* o)
{
    uint32_t r = fk_below(&s->rng, 6);
    size_t old = f->disk.len, end, i;
    if (o->is_trunc) {
        if (r < 3)
            sim_apply(&f->disk, o, 0);
        return;
    }
    if (r == 0)
        return;
    if (r <= 2) {
        sim_apply(&f->disk, o, o->n);
    } else if (r == 5) {
        i = fk_below(&s->rng, (uint32_t)o->n + 1);
        if (i < o->n)
            sim_put(&f->disk, o->off + i, o->data + i, o->n - i);
    } else if (r == 3) {
        sim_apply(&f->disk, o, fk_below(&s->rng, (uint32_t)o->n + 1));
    } else {
        end = (size_t)o->off + o->n;
        if (end <= old)
            return;
        sim_grow(&f->disk, end);
        if (o->off >= 24 && fk_chance(&s->rng, 50))
            for (i = old > o->off ? old : (size_t)o->off; i < end; i++)
                f->disk.p[i] = (uint8_t)fk_next(&s->rng);
    }
}

static void sim_reboot(sim_t* s, int mode)
{
    int i;
    size_t j;
    s->dead = 0;
    s->crash_at = s->fail_at = -1;
    /* A rename no directory sync made durable is undone as a whole, or kept. */
    for (i = 0; mode != SIM_KILL && i < SIM_FILES; i++) {
        sim_file_t* f = &s->f[i];
        if (!f->used || !f->from)
            continue;
        if (mode == SIM_LOSE_ALL || (mode == SIM_RANDOM && fk_chance(&s->rng, 50))) {
            if (f->from > 0)
                s->f[f->from - 1].gone = 0;
            memcpy(f->name, f->old, sizeof f->name);
        } else {
            f->entry_durable = 1;
            if (f->from > 0)
                s->f[f->from - 1].gone = 2;
        }
        f->from = 0;
    }
    for (i = 0; i < SIM_FILES; i++) {
        sim_file_t* f = &s->f[i];
        if (!f->used)
            continue;
        f->locked = f->refs = 0;
        if (mode == SIM_KILL)
            continue;
        if (f->gone == 2 || (!f->entry_durable && (mode != SIM_RANDOM || fk_chance(&s->rng, 60)))) {
            sim_drop(f);
            continue;
        }
        if (f->gone) {
            /* An unlink that was never made durable may be undone by a power loss. */
            if (mode == SIM_KEEP_ALL || (mode == SIM_RANDOM && fk_chance(&s->rng, 50)) || sim_find(s, f->name, 0)) {
                sim_drop(f);
                continue;
            }
            f->gone = 0;
        }
        if (mode == SIM_KEEP_ALL)
            sim_persist(f);
        else if (mode == SIM_LAST_ONLY && f->nops)
            sim_apply(&f->disk, &f->ops[f->nops - 1], f->ops[f->nops - 1].n);
        else if (mode == SIM_RANDOM)
            for (j = 0; j < f->nops; j++)
                sim_tear(s, f, &f->ops[j]);
        sim_forget(f);
        sim_copy(&f->cur, &f->disk);
    }
}

static inline void sim_load(sim_t* s, const char* path, const uint8_t* p, size_t n)
{
    sim_file_t* f = sim_find(s, path, 1);
    if (!f)
        abort();
    f->entry_durable = 1;
    f->cur.len = f->disk.len = 0;
    sim_put(&f->cur, 0, p, n);
    sim_put(&f->disk, 0, p, n);
}

#endif
