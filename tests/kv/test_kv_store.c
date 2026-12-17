/* dyna:kv K3: block cache, manifest, flush and recovery against a batch-history model; faults, crashes, OOM. */
#include <dirent.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../lib/dyn-fuzzkit.h"
#include "core/dyn-kv.h"
#include "core/dyn-pool.h"
#include "core/kv/kv-cache.h"
#include "core/kv/kv-man.h"
#include "core/kv/kv-int.h"

#undef malloc
#undef calloc
#undef realloc

#include "kv_sim.h"

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

static _Atomic long oom_at = -1, oom_seen;

static int oom_hit(void)
{
    return atomic_fetch_add(&oom_seen, 1) == atomic_load(&oom_at);
}

void* kv_t_malloc(size_t n)
{
    return oom_hit() ? NULL : malloc(n);
}

void* kv_t_calloc(size_t a, size_t b)
{
    return oom_hit() ? NULL : calloc(a, b);
}

void* kv_t_realloc(void* p, size_t n)
{
    return oom_hit() ? NULL : realloc(p, n);
}

#define DIR_ "d"
#define MAN "d/MANIFEST"
#define NKEYS 40
#define NB 36
/* Batches planned: the sweeps use the first NB, the flush-in-flight test as many as its rotations need. */
#define NPLAN 400

/* What the writer did: batch j (from 1) sets or deletes some keys. */
typedef struct {
    int nops, sync;
    int key[4], del[4];
} batch_t;

static batch_t plan[NPLAN + 1];
/* model[j][k]: the batch that last put key k among the first j, 0 when absent. */
static int model[NPLAN + 1][NKEYS];

static size_t make_key(int k, uint8_t* out)
{
    if (k == 0)
        return 0;
    out[0] = (uint8_t)('a' + k % 3);
    out[1] = 0;
    out[2] = (uint8_t)k;
    return 3;
}

static size_t make_val(int k, int j, uint8_t* out)
{
    size_t n = (size_t)(k * 53 + j * 211) % 700, i;
    if (k % 11 == 3)
        n = 0;
    for (i = 0; i < n; i++)
        out[i] = (uint8_t)(k * 3 + j + (int)i);
    return n;
}

static void make_plan(uint64_t seed)
{
    fk_rng_t r = { seed };
    int j, i;
    memset(model, 0, sizeof model);
    for (j = 1; j <= NPLAN; j++) {
        batch_t* b = &plan[j];
        b->nops = 1 + (int)fk_below(&r, 4);
        b->sync = fk_chance(&r, 30);
        memcpy(model[j], model[j - 1], sizeof model[j]);
        for (i = 0; i < b->nops; i++) {
            b->key[i] = (int)fk_below(&r, NKEYS);
            b->del[i] = fk_chance(&r, 25);
            model[j][b->key[i]] = b->del[i] ? 0 : j;
        }
    }
}

static int write_batch(kv_store_t* s, int j)
{
    kv_batch_t b;
    int i, rc = KV_OK;
    kv_batch_init(&b);
    for (i = 0; rc == KV_OK && i < plan[j].nops; i++) {
        uint8_t key[3], val[700];
        int k = plan[j].key[i];
        size_t klen = make_key(k, key);
        rc = plan[j].del[i] ? kv_batch_del(&b, key, klen) : kv_batch_put(&b, key, klen, val, make_val(k, j, val));
    }
    if (rc == KV_OK)
        rc = kv_store_write(s, &b, plan[j].sync);
    kv_batch_free(&b);
    return rc;
}

/* 1 when the store holds exactly the state after j batches. */
static int state_is(kv_store_t* s, int j)
{
    int k;
    for (k = 0; k < NKEYS; k++) {
        uint8_t key[3], want[700];
        size_t klen = make_key(k, key), vlen = 0;
        const uint8_t* val = NULL;
        int rc = kv_store_get(s, key, klen, &val, &vlen);
        if (!model[j][k]) {
            if (rc != KV_NOTFOUND)
                return 0;
        } else if (rc != KV_OK || vlen != make_val(k, model[j][k], want) || (vlen && memcmp(val, want, vlen))) {
            return 0;
        }
    }
    return 1;
}

static int state_in(kv_store_t* s, int lo, int hi)
{
    int j;
    for (j = hi; j >= lo; j--)
        if (state_is(s, j))
            return j;
    return -1;
}

typedef struct {
    int acked, durable, attempted;
} run_t;

static kv_store_opts_t sim_opts(sim_t* s)
{
    kv_store_opts_t o;
    memset(&o, 0, sizeof o);
    o.env = &s->env;
    o.flush_bytes = 5000;
    o.cache_bytes = 3000;
    o.sst.block = 512;
    /* Tiny levels, so that the sweeps reach compaction, moves, stalls and manifest rewrites. */
    o.l0_trigger = 2;
    o.level_bytes = 4000;
    o.level_mult = 2;
    o.table_bytes = 1500;
    o.manifest_bytes = 500;
    return o;
}

/* Compaction syncs the directory after removing its inputs, and a rewrite after its rename. */
static int names_durable(const sim_t* s)
{
    int i;
    for (i = 0; i < SIM_FILES; i++)
        if (s->f[i].used && ((s->f[i].gone == 1 && strstr(s->f[i].name, ".sst")) || s->f[i].from))
            return 0;
    return 1;
}

static int files_live(const sim_t* s)
{
    int i, n = 0;
    for (i = 0; i < SIM_FILES; i++)
        n += s->f[i].used && !s->f[i].gone;
    return n;
}

/* Writes, forced flushes and compactions and one reopen; stops at the first failure, keeping the handle. */
static int workload(sim_t* sim, run_t* r, kv_store_t** out)
{
    kv_store_opts_t o = sim_opts(sim);
    kv_store_t* s = NULL;
    int j, rc;
    memset(r, 0, sizeof *r);
    rc = kv_store_open(DIR_, &o, &s);
    for (j = 1; rc == KV_OK && j <= NB; j++) {
        r->attempted = j;
        rc = write_batch(s, j);
        if (rc != KV_OK)
            break;
        r->acked = j;
        if (plan[j].sync)
            r->durable = j;
        if (j == NB / 3 || j == NB - 2) {
            rc = j == NB / 3 ? kv_store_flush(s) : kv_store_compact(s);
            if (rc == KV_OK)
                r->durable = j;
        } else if (j == NB / 2) {
            rc = kv_store_close(s);
            s = NULL;
            if (rc == KV_OK) {
                r->durable = j;
                rc = kv_store_open(DIR_, &o, &s);
            }
        }
    }
    *out = s;
    return rc;
}

/* After any crash the store must open, hold a prefix, stay the same over a reopen and take writes. */
static void check_recovered(sim_t* c, const run_t* r, int lo, const char* what, long k, int mode)
{
    kv_store_opts_t o = sim_opts(c);
    kv_store_t* s = NULL;
    kv_store_info_t info;
    int rc, j, n, end;
    rc = kv_store_open(DIR_, &o, &s);
    FK_CHECK(rc == KV_OK, "%s at %ld mode %d: open rc %d", what, k, mode, rc);
    if (rc != KV_OK)
        return;
    /* The open itself removes what a crash left: an unused log, inputs, reserved tables and a half rewrite. */
    kv_store_info(s, &info);
    FK_CHECK(files_live(c) == (int)info.tables + 3, "%s at %ld mode %d: %d files for %d tables after open", what, k,
        mode, files_live(c), (int)info.tables);
    j = state_in(s, lo, r->attempted);
    FK_CHECK(j >= 0, "%s at %ld mode %d: no prefix in [%d, %d]", what, k, mode, lo, r->attempted);
    FK_CHECK(kv_store_close(s) == KV_OK, "%s at %ld: close", what, k);
    rc = kv_store_open(DIR_, &o, &s);
    FK_CHECK(rc == KV_OK, "%s at %ld mode %d: reopen rc %d", what, k, mode, rc);
    if (rc != KV_OK)
        return;
    FK_CHECK(j < 0 || state_is(s, j), "%s at %ld mode %d: reopen changed state %d", what, k, mode, j);
    end = r->attempted > NB ? r->attempted : NB;
    for (n = (j < 0 ? 0 : j) + 1; n <= end; n++)
        FK_CHECK(write_batch(s, n) == KV_OK, "%s at %ld mode %d: write %d after recovery", what, k, mode, n);
    FK_CHECK(kv_store_flush(s) == KV_OK, "%s at %ld: flush after recovery", what, k);
    FK_CHECK(kv_store_close(s) == KV_OK, "%s at %ld: close after recovery", what, k);
    rc = kv_store_open(DIR_, &o, &s);
    FK_CHECK(rc == KV_OK && state_is(s, end), "%s at %ld mode %d: final state, rc %d", what, k, mode, rc);
    if (rc != KV_OK)
        return;
    kv_store_info(s, &info);
    /* LOCK, MANIFEST, one log and the tables: nothing a crash left is still there. */
    FK_CHECK(files_live(c) == (int)info.tables + 3, "%s at %ld mode %d: %d files for %d tables", what, k, mode,
        files_live(c), (int)info.tables);
    kv_store_close(s);
}

static const int modes[] = { SIM_KILL, SIM_LOSE_ALL, SIM_KEEP_ALL, SIM_LAST_ONLY, SIM_RANDOM };

static void crash_recovery(const sim_t* crashed, const run_t* r, int mode, long outer)
{
    long k;
    int done = 0;
    int lo = mode == SIM_KILL ? r->acked : r->durable;
    for (k = 0; !done; k++) {
        sim_t c;
        kv_store_t* s = NULL;
        kv_store_opts_t o;
        sim_clone(&c, crashed);
        c.rng.s = fk_seed + (uint64_t)outer * 131 + (uint64_t)k;
        sim_reboot(&c, mode);
        o = sim_opts(&c);
        c.step = 0;
        c.crash_at = k;
        if (kv_store_open(DIR_, &o, &s) == KV_OK)
            (void)kv_store_close(s);
        done = !c.dead;
        sim_reboot(&c, mode);
        check_recovered(&c, r, lo, "crash in recovery", outer * 1000 + k, mode);
        sim_free(&c);
    }
}

/* 1 when the next open has files to remove: the crash came inside a compaction or right after one. */
static int has_leftovers(const sim_t* crashed)
{
    sim_t c;
    kv_store_t* s = NULL;
    kv_store_opts_t o;
    kv_store_info_t info;
    int i, ssts = 0, left = 0;
    for (i = 0; i < SIM_FILES; i++)
        ssts += crashed->f[i].used && !crashed->f[i].gone && strstr(crashed->f[i].name, ".sst") != NULL;
    sim_clone(&c, crashed);
    sim_reboot(&c, SIM_KILL);
    o = sim_opts(&c);
    if (kv_store_open(DIR_, &o, &s) == KV_OK) {
        kv_store_info(s, &info);
        left = ssts > (int)info.tables;
        kv_store_close(s);
    }
    sim_free(&c);
    return left;
}

static void test_crash(void)
{
    long k, steps = 0, recoveries = 0, cleanups = 0;
    size_t mode;
    int done = 0;
    const char* deep = getenv("DYN_FUZZ_ITERS");
    /* Deep runs take every crash mode and every recovery; else a killed process and one power loss in turn. */
    long stride = deep && atoi(deep) > 1 ? 1 : 7;
    fk_case = "crash";
    make_plan(fk_seed);
    for (k = 0; !done; k++) {
        sim_t sim;
        run_t r;
        kv_store_t* s = NULL;
        int rc, logs = 0, i;
        sim_init(&sim, fk_seed + (uint64_t)k);
        sim.crash_at = k;
        rc = workload(&sim, &r, &s);
        done = !sim.dead;
        FK_CHECK(!done || (rc == KV_OK && r.acked == NB), "clean run: rc %d acked %d", rc, r.acked);
        if (done && s) {
            kv_store_info_t info;
            const sim_file_t* m = sim_find(&sim, MAN, 0);
            kv_store_info(s, &info);
            FK_CHECK(info.compactions + info.moves >= 2 && info.level_tables[2] + info.level_tables[3] > 0 &&
                    m->disk.len < 4096,
                "the sweep reaches too little: %d compactions, %d moves, manifest %zu", (int)info.compactions,
                (int)info.moves, m->disk.len);
        }
        if (s)
            (void)kv_store_close(s);
        for (i = 0; i < SIM_FILES; i++)
            logs += sim.f[i].used && !sim.f[i].gone && strstr(sim.f[i].name, ".log") != NULL;
        for (mode = 0; mode < sizeof modes / sizeof modes[0]; mode++) {
            sim_t c;
            if (stride != 1 && mode && mode != 1 + (size_t)k % 4)
                continue;
            sim_clone(&c, &sim);
            c.rng.s = fk_seed + (uint64_t)k * 7 + mode;
            sim_reboot(&c, modes[mode]);
            check_recovered(&c, &r, modes[mode] == SIM_KILL ? r.acked : r.durable, "crash", k, modes[mode]);
            sim_free(&c);
        }
        /* A crash that left two logs or files to remove makes recovery write: crash that too. */
        if (k % stride == 0) {
            int left = has_leftovers(&sim);
            if (logs == 2 || left) {
                crash_recovery(&sim, &r, k % 2 ? SIM_KILL : SIM_RANDOM, k);
                recoveries += logs == 2;
                cleanups += left;
            }
        }
        sim_free(&sim);
        steps = k;
    }
    printf("crash sweep: %ld env calls, %ld recoveries with two logs, %ld with leftover tables\n", steps, recoveries,
        cleanups);
    FK_CHECK(steps > 200, "only %ld steps", steps);
    FK_CHECK(recoveries > 3, "only %ld recoveries with two logs", recoveries);
    FK_CHECK(cleanups > 3, "only %ld recoveries with leftover tables", cleanups);
}

/* One failing env call: the store stays readable with every acknowledged batch and reopens to a prefix. */
static void test_faults(void)
{
    long k;
    int done = 0, sticky = 0;
    fk_case = "faults";
    make_plan(fk_seed + 1);
    for (k = 0; !done; k++) {
        sim_t sim;
        run_t r;
        kv_store_t* s = NULL;
        size_t mode;
        int rc;
        sim_init(&sim, fk_seed + (uint64_t)k);
        sim.fail_at = k;
        rc = workload(&sim, &r, &s);
        done = !sim.injected;
        FK_CHECK(!done || rc == KV_OK, "clean run rc %d", rc);
        if (s && sim.injected) {
            /* The batch of a failing commit is not visible; one that only failed to flush is in memory. */
            FK_CHECK(state_is(s, r.acked), "fault at %ld: reads after rc %d", k, rc);
            if (rc != KV_OK) {
                kv_batch_t b;
                kv_batch_init(&b);
                if (kv_batch_put(&b, "z", 1, "z", 1) == KV_OK) {
                    int again = kv_store_write(s, &b, 0);
                    if (again == KV_EFAILED)
                        sticky++;
                    else if (again == KV_OK)
                        r.attempted = -1;
                }
                kv_batch_free(&b);
            }
        }
        if (s)
            (void)kv_store_close(s);
        if (r.attempted >= 0)
            for (mode = 0; mode < 2; mode++) {
                sim_t c;
                sim_clone(&c, &sim);
                c.rng.s = fk_seed + (uint64_t)k * 5 + mode;
                sim_reboot(&c, modes[mode]);
                check_recovered(&c, &r, mode == 0 ? r.acked : r.durable, "fault", k, (int)mode);
                sim_free(&c);
            }
        sim_free(&sim);
    }
    FK_CHECK(sticky > 50, "only %d sticky failures", sticky);
}

static void test_oom(void)
{
    long k;
    int done = 0, went_on = 0;
    fk_case = "oom";
    make_plan(fk_seed + 2);
    for (k = 0; !done; k++) {
        sim_t sim;
        run_t r;
        kv_store_t* s = NULL;
        int rc;
        sim_init(&sim, fk_seed + (uint64_t)k);
        atomic_store(&oom_seen, 0);
        atomic_store(&oom_at, k);
        rc = workload(&sim, &r, &s);
        done = atomic_load(&oom_seen) <= k;
        atomic_store(&oom_at, -1);
        FK_CHECK(!done || rc == KV_OK, "clean run rc %d", rc);
        FK_CHECK(rc == KV_OK || rc == KV_ENOMEM || rc == KV_EFAILED, "oom at %ld: rc %d", k, rc);
        if (s) {
            FK_CHECK(state_is(s, r.acked), "oom at %ld: reads after rc %d", k, rc);
            if (rc == KV_ENOMEM) {
                /* Unless a job failed, the store goes on: the batch is written again, then the rest. */
                int n, again = KV_OK;
                kv_batch_t empty;
                kv_batch_init(&empty);
                if (kv_store_write(s, &empty, 0) == KV_OK) {
                    kv_store_info_t now;
                    kv_store_info(s, &now);
                    FK_CHECK(files_live(&sim) == (int)now.tables + 3, "oom at %ld: a failed write left %d files", k,
                        files_live(&sim));
                }
                for (n = r.acked + 1; again == KV_OK && n <= NB; n++)
                    again = write_batch(s, n);
                if (again == KV_OK)
                    again = kv_store_compact(s);
                FK_CHECK(again == KV_OK || again == KV_EFAILED || again == KV_ENOMEM, "oom at %ld: rc %d later", k,
                    again);
                if (again == KV_OK) {
                    kv_store_info_t info;
                    FK_CHECK(state_is(s, NB), "oom at %ld: state after going on", k);
                    kv_store_info(s, &info);
                    FK_CHECK(files_live(&sim) == (int)info.tables + 3, "oom at %ld: %d files for %d tables", k,
                        files_live(&sim), (int)info.tables);
                    r.acked = r.attempted = NB;
                    went_on++;
                }
            }
            (void)kv_store_close(s);
        }
        sim_reboot(&sim, SIM_KILL);
        /* Early sites are cheap to recover from; checking every seventh later one keeps the run short. */
        if (k < 80 || k % 7 == 0)
            check_recovered(&sim, &r, r.acked, "oom", k, SIM_KILL);
        sim_free(&sim);
    }
    printf("oom sweep: %ld allocation sites, %d stores that went on\n", k, went_on);
    FK_CHECK(k > 100 && went_on > 10, "only %ld allocation sites, %d went on", k, went_on);
}

static kv_store_t* filled(sim_t* sim, int upto)
{
    kv_store_opts_t o = sim_opts(sim);
    kv_store_t* s = NULL;
    int j;
    if (kv_store_open(DIR_, &o, &s) != KV_OK)
        abort();
    for (j = 1; j <= upto; j++)
        if (write_batch(s, j) != KV_OK)
            abort();
    return s;
}

static sim_file_t* live(sim_t* s, const char* suffix, int last)
{
    sim_file_t* got = NULL;
    int i;
    for (i = 0; i < SIM_FILES; i++) {
        sim_file_t* f = &s->f[i];
        if (f->used && !f->gone && strstr(f->name, suffix) && (!got || (strcmp(f->name, got->name) > 0) == last))
            got = f;
    }
    return got;
}

static int open_rc(const sim_t* from, sim_t* c, kv_store_t** s)
{
    kv_store_opts_t o;
    sim_clone(c, from);
    o = sim_opts(c);
    *s = NULL;
    return kv_store_open(DIR_, &o, s);
}

static void expect_refused(sim_t* damaged, const char* what)
{
    sim_t c;
    kv_store_t* s;
    int before = files_live(damaged), rc = open_rc(damaged, &c, &s), again;
    kv_store_opts_t o = sim_opts(&c);
    FK_CHECK(rc == KV_ECORRUPT, "%s: rc %d", what, rc);
    if (s)
        kv_store_close(s);
    FK_CHECK(files_live(&c) >= before, "%s: files removed", what);
    again = kv_store_open(DIR_, &o, &s);
    FK_CHECK(again == KV_ECORRUPT, "%s: second open rc %d", what, again);
    if (s)
        kv_store_close(s);
    sim_free(&c);
}

/* The base holds the state after NB batches. */
static void damage(sim_t* base, const char* suffix, int last, int how, const char* what)
{
    sim_t c;
    sim_file_t* f;
    sim_clone(&c, base);
    f = live(&c, suffix, last);
    FK_CHECK(f != NULL, "%s: no file", what);
    if (f) {
        if (how == 0)
            f->gone = 2;
        else if (how == 1)
            f->cur.len = f->disk.len = 0;
        else
            f->cur.p[f->cur.len / 2] ^= 1, f->disk.p[f->disk.len / 2] ^= 1;
        if (how == 2 && strstr(suffix, ".sst")) {
            /* A flipped data byte is found when its block is read; a get never answers wrongly meanwhile. */
            sim_t d;
            kv_store_t* s = NULL;
            kv_sst_t* t = NULL;
            kv_sst_iter_t* it = NULL;
            kv_op_t op;
            uint64_t seq;
            int rc = kv_sst_open(&c.env, f->name, &t), k;
            if (rc == KV_OK && !kv_sst_iter_new(t, &it))
                while ((rc = kv_sst_iter_next(it, &op, &seq)) == KV_OK) {
                }
            FK_CHECK(rc == KV_ECORRUPT, "%s: the table read to %d", what, rc);
            kv_sst_iter_free(it);
            kv_sst_close(t);
            rc = open_rc(&c, &d, &s);
            FK_CHECK(rc == KV_OK || rc == KV_ECORRUPT, "%s: store rc %d", what, rc);
            for (k = 0; rc == KV_OK && k < NKEYS; k++) {
                uint8_t key[3], want[700];
                const uint8_t* val = NULL;
                size_t vlen = 0, klen = make_key(k, key);
                int got = kv_store_get(s, key, klen, &val, &vlen);
                if (got != KV_ECORRUPT)
                    FK_CHECK(model[NB][k] ? got == KV_OK && vlen == make_val(k, model[NB][k], want) &&
                            (!vlen || !memcmp(val, want, vlen)) : got == KV_NOTFOUND, "%s: key %d rc %d", what, k, got);
            }
            if (s)
                kv_store_close(s);
            sim_free(&d);
        } else {
            expect_refused(&c, what);
        }
    }
    sim_free(&c);
}

/* Every bit of the manifest: refused, or (the unvouched tail) the whole state; never a silent loss. */
static void test_manifest_flips(const sim_t* base, int upto)
{
    size_t at, len;
    int refused = 0, whole = 0;
    sim_t probe;
    sim_clone(&probe, base);
    len = sim_find(&probe, MAN, 0)->cur.len;
    for (at = 0; at < len; at++) {
        sim_t c, d;
        kv_store_t* s;
        sim_file_t* f;
        int rc;
        sim_clone(&c, base);
        f = sim_find(&c, MAN, 0);
        f->cur.p[at] ^= (uint8_t)(1u << (at % 8));
        f->disk.p[at] = f->cur.p[at];
        rc = open_rc(&c, &d, &s);
        if (rc == KV_OK) {
            whole++;
            FK_CHECK(state_is(s, upto), "manifest bit %zu: opened with a different state", at);
            kv_store_close(s);
        } else {
            refused++;
            FK_CHECK(rc == KV_ECORRUPT, "manifest bit %zu: rc %d", at, rc);
            FK_CHECK(files_live(&d) == files_live(&c), "manifest bit %zu: files removed", at);
        }
        sim_free(&d);
        sim_free(&c);
    }
    FK_CHECK(refused > (int)len - 40 && whole > 0, "manifest flips: %d refused %d whole of %zu", refused, whole, len);
    sim_free(&probe);
}

/* The retired log is the one the manifest names; a log from elsewhere and an unvouched edit are both caught. */
static void test_log_replaced_and_marker(const sim_t* base)
{
    sim_t c, x;
    sim_file_t *a, *b;
    kv_store_t* s = NULL;
    kv_store_opts_t o;
    kv_db_t* db = NULL;
    kv_opts_t dbo = { NULL, 0 };
    kv_batch_t bt;
    size_t len;
    /* A log that starts at sequence 1 where the tables end much later. */
    sim_init(&x, fk_seed);
    dbo.env = &x.env;
    kv_batch_init(&bt);
    FK_CHECK(kv_db_open("x", &dbo, &db, NULL) == KV_OK && kv_batch_put(&bt, "k", 1, "v", 1) == KV_OK &&
        kv_db_write(db, &bt, 1) == KV_OK && kv_db_close(db) == KV_OK, "foreign log");
    kv_batch_free(&bt);
    sim_clone(&c, base);
    a = sim_find(&x, "x", 0);
    b = live(&c, ".log", 1);
    sim_copy(&b->cur, &a->cur);
    sim_copy(&b->disk, &a->disk);
    expect_refused(&c, "log replaced");
    sim_free(&c);
    sim_free(&x);
    /* Cut the manifest's closing marker: the next open vouches for the last edit again before anything else. */
    sim_clone(&c, base);
    a = sim_find(&c, MAN, 0);
    len = a->cur.len;
    a->cur.len = a->disk.len = len - 28;
    o = sim_opts(&c);
    FK_CHECK(kv_store_open(DIR_, &o, &s) == KV_OK, "open unmarked");
    FK_CHECK(a->disk.len == len, "no marker after open: %zu of %zu", a->disk.len, len);
    kv_store_close(s);
    sim_free(&c);
}

/* A lost LOCK is made again; with the manifest too, a store that still has table 1 is refused. */
static void test_lock_guard(const sim_t* base)
{
    sim_t c, d, young;
    kv_store_t* s = NULL;
    kv_store_opts_t o;
    sim_clone(&c, base);
    sim_find(&c, "d/LOCK", 0)->gone = 2;
    FK_CHECK(open_rc(&c, &d, &s) == KV_OK && state_is(s, NB), "lost lock");
    FK_CHECK(sim_find(&d, "d/LOCK", 0) && sim_find(&d, "d/LOCK", 0)->disk.len > 0, "lock not marked again");
    kv_store_close(s);
    sim_free(&d);
    sim_free(&c);
    sim_init(&young, fk_seed);
    o = sim_opts(&young);
    o.l0_trigger = 100;
    FK_CHECK(kv_store_open(DIR_, &o, &s) == KV_OK, "open young");
    FK_CHECK(write_batch(s, 1) == KV_OK && kv_store_flush(s) == KV_OK && kv_store_close(s) == KV_OK, "one table");
    FK_CHECK(sim_find(&young, "d/000001.sst", 0) != NULL, "no table 1");
    sim_find(&young, "d/LOCK", 0)->gone = 2;
    sim_find(&young, MAN, 0)->gone = 2;
    expect_refused(&young, "lock and manifest gone");
    sim_free(&young);
    /* With no table yet, the log that holds the data is what gives it away. */
    sim_init(&young, fk_seed);
    s = filled(&young, 2);
    FK_CHECK(kv_store_close(s) == KV_OK && !sim_find(&young, "d/000001.sst", 0), "a log alone");
    sim_find(&young, "d/LOCK", 0)->gone = 2;
    sim_find(&young, MAN, 0)->gone = 2;
    expect_refused(&young, "lock and manifest gone, log only");
    sim_free(&young);
}

static int ver_replay(void* ud, uint64_t seq, const uint8_t* ops, size_t n)
{
    (void)seq;
    return kv_ver_apply((kv_ver_t*)ud, ops, n);
}

/* The manifest is written again as a snapshot; with any field of a table wrong, the store refuses the table. */
static void test_snapshot_and_keys(const sim_t* base)
{
    int wrong;
    for (wrong = 0; wrong < 5; wrong++) {
        sim_t c, d;
        kv_store_t* s = NULL;
        kv_ver_t v;
        kv_wal_t w;
        kv_batch_t b;
        kv_recovery_t info;
        uint32_t l;
        int rc;
        sim_clone(&c, base);
        memset(&v, 0, sizeof v);
        kv_batch_init(&b);
        FK_CHECK(kv_wal_open(&w, &c.env, MAN, 0, ver_replay, &v, &info) == KV_OK, "replay");
        kv_wal_drop(&w);
        for (l = 0; wrong && l < KV_LEVELS; l++)
            if (v.lvl[l].n) {
                kv_tab_t* t = &v.lvl[l].tab[v.lvl[l].n - 1];
                if (wrong == 1)
                    t->key[(size_t)t->lo + t->hi - 1]++;
                else if (wrong == 2)
                    t->entries++;
                else if (wrong == 3)
                    t->bytes++;
                else
                    t->max_seq--;
                break;
            }
        FK_CHECK(kv_ver_snapshot(&v, &b) == KV_OK, "snapshot");
        sim_find(&c, MAN, 0)->gone = 2;
        FK_CHECK(kv_wal_open(&w, &c.env, MAN, 0, ver_replay, NULL, &info) == KV_OK &&
            kv_wal_append(&w, b.count, b.p, b.len) == KV_OK && kv_wal_mark(&w) == KV_OK, "write snapshot");
        kv_wal_drop(&w);
        rc = open_rc(&c, &d, &s);
        FK_CHECK(wrong ? rc == KV_ECORRUPT : rc == KV_OK && state_is(s, NB), "snapshot wrong=%d: rc %d", wrong, rc);
        if (s)
            kv_store_close(s);
        kv_batch_free(&b);
        kv_ver_free(&v);
        sim_free(&d);
        sim_free(&c);
    }
}

static void test_damage(void)
{
    sim_t sim, c;
    kv_store_t *s, *t = NULL;
    kv_store_opts_t o;
    kv_store_info_t info;
    fk_case = "damage";
    make_plan(fk_seed + 3);
    sim_init(&sim, fk_seed);
    s = filled(&sim, NB);
    o = sim_opts(&sim);
    FK_CHECK(kv_store_open(DIR_, &o, &t) == KV_EBUSY && !t, "second opener");
    kv_store_info(s, &info);
    FK_CHECK(info.tables >= 3 && info.flushes >= 3 && info.compactions > 0 && info.tables > info.level_tables[0],
        "tables %d flushes %d compactions %d", (int)info.tables, (int)info.flushes, (int)info.compactions);
    FK_CHECK(info.last_seq > 0 && info.table_entries > 0 && info.table_bytes > 0, "info");
    FK_CHECK(state_is(s, NB), "state before damage");
    {
        /* An edit that was acted on is followed by an empty frame that vouches for it, closed or not. */
        sim_file_t* m = sim_find(&sim, MAN, 0);
        uint64_t at = m->disk.len - 28, synced = 0;
        int n;
        for (n = 7; n >= 0; n--)
            synced = synced << 8 | m->disk.p[at + 16 + (uint64_t)n];
        /* A marker has no payload and was stamped when everything before it was synced. */
        FK_CHECK(synced == at && !m->disk.p[at + 4], "no marker after the last edit");
    }
    kv_store_info(s, &info);
    FK_CHECK(info.cache.bytes <= 3000 && info.cache.misses > 0, "cache bound %zu", info.cache.bytes);
    FK_CHECK(kv_store_close(s) == KV_OK, "close");
    test_manifest_flips(&sim, NB);
    test_log_replaced_and_marker(&sim);
    test_snapshot_and_keys(&sim);
    damage(&sim, "MANIFEST", 0, 0, "manifest gone");
    damage(&sim, "MANIFEST", 0, 1, "manifest empty");
    FK_CHECK(!sim_find(&sim, "d/000001.sst", 0) && !sim_find(&sim, "d/000001.log", 0), "table 1 still there");
    test_lock_guard(&sim);
    damage(&sim, ".sst", 0, 0, "first table gone");
    damage(&sim, ".sst", 1, 0, "last table gone");
    damage(&sim, ".sst", 1, 1, "table empty");
    damage(&sim, ".sst", 1, 2, "table flip");
    damage(&sim, ".log", 1, 0, "log gone");
    damage(&sim, ".log", 1, 1, "log empty");
    sim_free(&sim);
    /* A manifest lost before the first flush: the log still holds data and must not be taken over. */
    sim_init(&sim, fk_seed);
    s = filled(&sim, 2);
    FK_CHECK(kv_store_close(s) == KV_OK, "close");
    damage(&sim, "MANIFEST", 0, 0, "manifest gone, log only");
    sim_free(&sim);
    /* A valid table swapped in under another number is refused by its counts. */
    sim_init(&sim, fk_seed);
    s = filled(&sim, NB);
    kv_store_close(s);
    sim_clone(&c, &sim);
    {
        sim_file_t *a = live(&c, ".sst", 0), *b = live(&c, ".sst", 1);
        sim_copy(&b->cur, &a->cur);
        sim_copy(&b->disk, &a->disk);
    }
    expect_refused(&c, "table swapped");
    sim_free(&c);
    sim_free(&sim);
}

static void test_args(void)
{
    sim_t sim;
    kv_store_t* s = (kv_store_t*)&sim;
    kv_store_opts_t o;
    kv_env_t env;
    const uint8_t* val;
    size_t vlen;
    static uint8_t big[KV_KEY_MAX + 1];
    kv_batch_t b;
    fk_case = "args";
    sim_init(&sim, fk_seed);
    o = sim_opts(&sim);
    FK_CHECK(kv_store_open(NULL, &o, &s) == KV_EINVAL && !s, "NULL dir");
    FK_CHECK(kv_store_open("", &o, &s) == KV_EINVAL, "empty dir");
    FK_CHECK(kv_store_open(DIR_, &o, NULL) == KV_EINVAL, "NULL out");
    env = sim.env;
    env.remove = NULL;
    o.env = &env;
    FK_CHECK(kv_store_open(DIR_, &o, &s) == KV_EINVAL, "no remove");
    env = sim.env;
    env.open_read = NULL;
    FK_CHECK(kv_store_open(DIR_, &o, &s) == KV_EINVAL, "no open_read");
    env = sim.env;
    env.rename = NULL;
    FK_CHECK(kv_store_open(DIR_, &o, &s) == KV_EINVAL, "no rename");
    o = sim_opts(&sim);
    o.l0_stop = 1;
    FK_CHECK(kv_store_open(DIR_, &o, &s) == KV_EINVAL, "stop below trigger");
    o = sim_opts(&sim);
    o.level_mult = 1;
    FK_CHECK(kv_store_open(DIR_, &o, &s) == KV_EINVAL, "levels that do not grow");
    o = sim_opts(&sim);
    o.sst.block = (size_t)KV_SST_BLOCK_SIZE_MAX + 1;
    FK_CHECK(kv_store_open(DIR_, &o, &s) == KV_EINVAL, "block too large");
    FK_CHECK(files_live(&sim) == 0, "a refused open created files");
    o = sim_opts(&sim);
    o.flush_bytes = 1;
    FK_CHECK(kv_store_open(DIR_, &o, &s) == KV_OK, "open");
    FK_CHECK(kv_store_flush(s) == KV_OK, "flush of nothing");
    kv_batch_init(&b);
    FK_CHECK(kv_store_write(s, &b, 1) == KV_OK, "empty batch");
    FK_CHECK(kv_store_get(s, NULL, 1, &val, &vlen) == KV_EINVAL, "NULL key");
    FK_CHECK(kv_store_get(s, big, sizeof big, &val, &vlen) == KV_NOTFOUND, "long key");
    FK_CHECK(kv_store_get(s, NULL, 0, &val, &vlen) == KV_NOTFOUND, "empty key absent");
    FK_CHECK(kv_batch_put(&b, big, KV_KEY_MAX, "v", 1) == KV_OK && kv_store_write(s, &b, 0) == KV_OK, "max key");
    kv_batch_clear(&b);
    FK_CHECK(kv_batch_put(&b, NULL, 0, NULL, 0) == KV_OK && kv_store_write(s, &b, 0) == KV_OK, "empty key");
    kv_batch_clear(&b);
    FK_CHECK(kv_batch_del(&b, "x", 1) == KV_OK && kv_store_write(s, &b, 0) == KV_OK, "delete of nothing");
    FK_CHECK(kv_store_get(s, big, KV_KEY_MAX, &val, &vlen) == KV_OK && vlen == 1, "max key read");
    FK_CHECK(kv_store_get(s, NULL, 0, &val, &vlen) == KV_OK && vlen == 0, "empty key read");
    /* The longest and the empty key as range ends of compacted tables. */
    FK_CHECK(kv_store_compact(s) == KV_OK, "compact");
    kv_batch_clear(&b);
    FK_CHECK(kv_batch_put(&b, "m", 1, "w", 1) == KV_OK && kv_store_write(s, &b, 0) == KV_OK, "more");
    FK_CHECK(kv_store_compact(s) == KV_OK && kv_store_close(s) == KV_OK, "compact and close");
    FK_CHECK(kv_store_open(DIR_, &o, &s) == KV_OK, "reopen");
    FK_CHECK(kv_store_get(s, big, KV_KEY_MAX, &val, &vlen) == KV_OK && vlen == 1, "max key after compaction");
    FK_CHECK(kv_store_get(s, NULL, 0, &val, &vlen) == KV_OK && vlen == 0, "empty key after compaction");
    FK_CHECK(kv_store_get(s, "m", 1, &val, &vlen) == KV_OK && vlen == 1, "m");
    kv_batch_free(&b);
    FK_CHECK(kv_store_close(s) == KV_OK, "close");
    FK_CHECK(kv_store_close(NULL) == KV_OK, "close NULL");
    sim_free(&sim);
    /* Every limit at its largest: nothing overflows, nothing is compacted unasked. */
    sim_init(&sim, fk_seed);
    memset(&o, 0, sizeof o);
    o.env = &sim.env;
    o.flush_bytes = o.manifest_bytes = SIZE_MAX;
    o.l0_trigger = o.level_mult = UINT32_MAX;
    o.level_bytes = o.table_bytes = UINT64_MAX;
    FK_CHECK(kv_store_open(DIR_, &o, &s) == KV_OK, "largest limits");
    kv_batch_init(&b);
    FK_CHECK(kv_batch_put(&b, "k", 1, "v", 1) == KV_OK && kv_store_write(s, &b, 0) == KV_OK, "write");
    FK_CHECK(kv_store_compact(s) == KV_OK && kv_store_write(s, &b, 0) == KV_OK, "compact");
    FK_CHECK(kv_store_compact(s) == KV_OK, "again");
    FK_CHECK(kv_store_get(s, "k", 1, &val, &vlen) == KV_OK && vlen == 1, "read");
    kv_batch_free(&b);
    FK_CHECK(kv_store_close(s) == KV_OK, "close");
    sim_free(&sim);
}

/* Cached and uncached readers of the same files must answer alike. */
static void table_write(const kv_env_t* env, const char* path, int n, int salt, size_t block)
{
    kv_sst_opts_t o = { block, 4, 10, 0 };
    kv_sstw_t* w;
    int i;
    if (kv_sstw_open(env, path, &o, &w) != KV_OK)
        abort();
    for (i = 0; i < n; i++) {
        char key[16], val[96];
        kv_op_t op = { KV_OP_PUT, (const uint8_t*)key, 0, (const uint8_t*)val, 0 };
        op.klen = (size_t)snprintf(key, sizeof key, "k%06d", i * 2);
        op.vlen = (size_t)((i * 13 + salt) % 90);
        memset(val, (i + salt) & 255, sizeof val);
        if (i % 9 == 4) {
            op.type = KV_OP_DEL;
            op.vlen = 0;
        }
        if (kv_sstw_add(w, &op, (uint64_t)i + 1) != KV_OK)
            abort();
    }
    if (kv_sstw_finish(w) != KV_OK)
        abort();
}

static int same_answer(int ra, int rb, const kv_op_t* a, const kv_op_t* b, uint64_t sa, uint64_t sb)
{
    return ra == rb && (ra != KV_OK || (sa == sb && a->type == b->type && a->klen == b->klen && a->vlen == b->vlen &&
        !memcmp(a->key, b->key, a->klen) && (!a->vlen || !memcmp(a->val, b->val, a->vlen))));
}

static void compare_readers(kv_sst_t* plain, kv_sst_t* cached, kv_sst_iter_t* pi, kv_sst_iter_t* ci, fk_rng_t* r, int n)
{
    int step;
    for (step = 0; step < 400; step++) {
        char key[16];
        size_t klen = (size_t)snprintf(key, sizeof key, "k%06d", (int)fk_below(r, (uint32_t)n * 2 + 3));
        kv_op_t a, b;
        uint64_t sa = 0, sb = 0, snap = fk_chance(r, 80) ? UINT64_MAX : fk_below(r, (uint32_t)n + 2);
        unsigned what = fk_below(r, 4);
        int ra, rb;
        if (what == 0) {
            ra = kv_sst_get(plain, key, klen, snap, &a, &sa);
            rb = kv_sst_get(cached, key, klen, snap, &b, &sb);
        } else if (what == 1) {
            ra = kv_sst_iter_seek(pi, key, klen, snap);
            rb = kv_sst_iter_seek(ci, key, klen, snap);
            FK_CHECK(ra == rb, "seek %d %d", ra, rb);
            continue;
        } else {
            ra = kv_sst_iter_next(pi, &a, &sa);
            rb = kv_sst_iter_next(ci, &b, &sb);
        }
        FK_CHECK(same_answer(ra, rb, &a, &b, sa, sb), "step %d op %u: %d %d", step, what, ra, rb);
    }
}

static void test_cache_readers(void)
{
    static const size_t caps[] = { 0, 1, 300, 700, 2500, 1 << 20 };
    sim_t sim;
    size_t c;
    fk_rng_t r = { fk_seed };
    fk_case = "cache readers";
    sim_init(&sim, fk_seed);
    table_write(&sim.env, "a", 500, 1, 256);
    table_write(&sim.env, "b", 500, 7, 512);
    for (c = 0; c < sizeof caps / sizeof caps[0]; c++) {
        kv_cache_t* cache = kv_cache_new(caps[c]);
        kv_sst_t *pa = NULL, *pb = NULL, *ca = NULL, *cb = NULL;
        kv_sst_iter_t *pia = NULL, *pib = NULL, *cia = NULL, *cib = NULL;
        kv_cache_stats_t st, after;
        kv_op_t op;
        uint64_t seq;
        int round;
        FK_CHECK(kv_sst_open(&sim.env, "a", &pa) == KV_OK && kv_sst_open(&sim.env, "a", &ca) == KV_OK, "open a");
        FK_CHECK(kv_sst_open(&sim.env, "b", &pb) == KV_OK && kv_sst_open(&sim.env, "b", &cb) == KV_OK, "open b");
        kv_sst_use_cache(ca, cache);
        kv_sst_use_cache(cb, cache);
        kv_sst_use_cache(ca, NULL);
        kv_sst_use_cache(ca, cache);
        FK_CHECK(!kv_sst_iter_new(pa, &pia) && !kv_sst_iter_new(ca, &cia), "iter");
        FK_CHECK(!kv_sst_iter_new(pb, &pib) && !kv_sst_iter_new(cb, &cib), "iter");
        for (round = 0; round < 6; round++) {
            compare_readers(pa, ca, pia, cia, &r, 500);
            compare_readers(pb, cb, pib, cib, &r, 500);
        }
        kv_cache_stats(cache, &st);
        FK_CHECK(st.bytes <= caps[c], "cap %zu holds %zu", caps[c], st.bytes);
        FK_CHECK(caps[c] < 2500 || st.hits > 100, "cap %zu: %d hits", caps[c], (int)st.hits);
        FK_CHECK(caps[c] != 2500 || st.evictions > 100, "no evictions at 2500");
        FK_CHECK(caps[c] != (1 << 20) || (!st.evictions && st.blocks > 40), "large cache evicted");
        /* The same block, twice in a row by two readers of one table: a hit, not a read. */
        if (caps[c] == (1 << 20)) {
            long reads = sim.step;
            FK_CHECK(kv_sst_get(ca, "k000000", 7, UINT64_MAX, &op, &seq) == KV_OK, "get");
            FK_CHECK(kv_sst_get(cb, "k000000", 7, UINT64_MAX, &op, &seq) == KV_OK, "get");
            FK_CHECK(sim.step == reads, "a cached block was read again: %ld calls", sim.step - reads);
        }
        kv_sst_iter_free(cia);
        kv_sst_iter_free(pia);
        kv_sst_close(ca);
        kv_sst_close(pa);
        kv_cache_stats(cache, &after);
        FK_CHECK(caps[c] != (1 << 20) || after.blocks < st.blocks, "close purged nothing: %d of %d", (int)after.blocks,
            (int)st.blocks);
        kv_sst_iter_free(cib);
        kv_sst_iter_free(pib);
        kv_sst_close(cb);
        kv_sst_close(pb);
        kv_cache_stats(cache, &after);
        FK_CHECK(!after.blocks && !after.bytes, "blocks left after every close");
        kv_cache_free(cache);
    }
    sim_free(&sim);
}

/* The word-wise compare against memcmp: every length, high bytes, long shared prefixes. */
static void test_compare(void)
{
    static uint8_t a[200], b[200];
    fk_rng_t r = { fk_seed };
    int i;
    fk_case = "compare";
    for (i = 0; i < 200000; i++) {
        size_t an = fk_below(&r, i % 9 ? 40 : 200), bn = fk_chance(&r, 50) ? an : fk_below(&r, 40);
        size_t j, min = an < bn ? an : bn;
        int want, got;
        for (j = 0; j < 200; j++)
            a[j] = b[j] = (uint8_t)(j % 3 * 127u);
        for (j = 0; j < 3; j++)
            a[fk_below(&r, 40)] = b[fk_below(&r, 40)] = (uint8_t)fk_next(&r);
        if (min && fk_chance(&r, 70))
            b[fk_below(&r, (uint32_t)min)] ^= (uint8_t)(1u + fk_below(&r, 255));
        want = min ? memcmp(a, b, min) : 0;
        want = want ? (want > 0) - (want < 0) : (an > bn) - (an < bn);
        got = kv_cmp(a, an, b, bn);
        FK_CHECK((got > 0) - (got < 0) == want, "compare %zu %zu: %d want %d", an, bn, got, want);
    }
}

/* Tables written with different Bloom seeds in one store: the shared probe must follow the seed. */
static void test_seeds(void)
{
    sim_t sim;
    kv_store_t* s = NULL;
    kv_store_opts_t o;
    int j, at = 0;
    fk_case = "seeds";
    make_plan(fk_seed + 6);
    sim_init(&sim, fk_seed);
    for (j = 0; j < 4; j++) {
        o = sim_opts(&sim);
        o.sst.seed = (uint64_t)(j + 1) * 1000003u;
        o.sst.bits = j & 1 ? 4 : 16;
        FK_CHECK(kv_store_open(DIR_, &o, &s) == KV_OK, "open %d", j);
        while (at < (j + 1) * NB / 4)
            FK_CHECK(write_batch(s, ++at) == KV_OK, "write %d", at);
        FK_CHECK(kv_store_flush(s) == KV_OK && state_is(s, at), "state with seed %d", j);
        FK_CHECK(kv_store_close(s) == KV_OK, "close");
    }
    sim_free(&sim);
}

/* The memtable's filter may only ever say "search": every linked key, across each growth, and after a replay. */
static void test_mem_filter(void)
{
    sim_t sim;
    kv_store_t* s = NULL;
    kv_store_opts_t o;
    const uint8_t* val;
    size_t vlen;
    int i, round, bad = 0;
    fk_case = "memtable filter";
    sim_init(&sim, fk_seed);
    o = sim_opts(&sim);
    o.flush_bytes = (size_t)1 << 30;
    FK_CHECK(kv_store_open(DIR_, &o, &s) == KV_OK, "open");
    for (i = 0; i < 3000; i++) {
        kv_batch_t b;
        uint8_t k[4];
        k[0] = (uint8_t)i;
        k[1] = (uint8_t)(i >> 8);
        k[2] = 'f';
        kv_batch_init(&b);
        FK_CHECK(kv_batch_put(&b, k, 3, k, 2) == KV_OK && kv_store_write(s, &b, 0) == KV_OK, "put %d", i);
        kv_batch_free(&b);
        /* Around each doubling of the filter. */
        if (i == 0 || (i & (i + 1)) == 0 || i % 256 < 2) {
            int j;
            for (j = 0; j <= i; j++) {
                k[0] = (uint8_t)j;
                k[1] = (uint8_t)(j >> 8);
                bad += kv_store_get(s, k, 3, &val, &vlen) != KV_OK || vlen != 2 || memcmp(val, k, 2);
            }
        }
    }
    FK_CHECK(!bad, "%d keys lost", bad);
    for (round = 0; round < 2; round++) {
        for (i = 0; i < 6000; i++) {
            uint8_t k[3] = { (uint8_t)i, (uint8_t)(i >> 8), 'f' };
            int rc = kv_store_get(s, k, 3, &val, &vlen);
            FK_CHECK(rc == (i < 3000 ? KV_OK : KV_NOTFOUND), "key %d: rc %d", i, rc);
        }
        FK_CHECK(kv_store_close(s) == KV_OK && kv_store_open(DIR_, &o, &s) == KV_OK, "replay");
    }
    kv_store_close(s);
    sim_free(&sim);
}

/* The filter is a filter: it must turn most absent keys away, or it is dead weight. */
static void test_mem_filter_rate(void)
{
    sim_t sim;
    kv_db_t* db = NULL;
    kv_opts_t o = { NULL, 0 };
    kv_batch_t b;
    int i, pass = 0, held = 0;
    fk_case = "memtable filter rate";
    sim_init(&sim, fk_seed);
    o.env = &sim.env;
    kv_batch_init(&b);
    FK_CHECK(kv_db_open("m", &o, &db, NULL) == KV_OK, "open");
    FK_CHECK(kv_mem_may_hold(kv_db_mem(db), 12345), "an empty memtable has no filter yet");
    for (i = 0; i < 4000; i++)
        FK_CHECK(kv_batch_put(&b, &i, sizeof i, NULL, 0) == KV_OK, "enc");
    FK_CHECK(kv_db_write(db, &b, 0) == KV_OK, "write");
    for (i = 0; i < 40000; i++) {
        int may = kv_mem_may_hold(kv_db_mem(db), kv_sst_hash(&i, sizeof i, KV_SST_SEED));
        if (i < 4000)
            held += may;
        else
            pass += may;
    }
    FK_CHECK(held == 4000, "held %d", held);
    FK_CHECK(pass < 36000 / 20, "%d of 36000 absent keys pass", pass);
    kv_batch_free(&b);
    FK_CHECK(kv_db_close(db) == KV_OK, "close");
    sim_free(&sim);
}

/* A pinned block stays readable while others push it out; a block that fails its check is never kept. */
static void test_cache_pins_and_damage(void)
{
    sim_t sim;
    kv_cache_t* cache = kv_cache_new(400);
    kv_sst_t *t, *u;
    kv_sst_iter_t* it;
    kv_op_t op, first;
    uint64_t seq;
    kv_cache_stats_t st;
    uint8_t keep[96];
    int i, n;
    fk_case = "cache pins";
    sim_init(&sim, fk_seed);
    table_write(&sim.env, "a", 200, 3, 256);
    FK_CHECK(kv_sst_open(&sim.env, "a", &t) == KV_OK, "open");
    kv_sst_use_cache(t, cache);
    FK_CHECK(!kv_sst_iter_new(t, &it) && kv_sst_iter_next(it, &first, &seq) == KV_OK, "first");
    memcpy(keep, first.val, first.vlen);
    for (i = 0; i < 200; i++) {
        char key[16];
        size_t klen = (size_t)snprintf(key, sizeof key, "k%06d", i * 2);
        FK_CHECK(kv_sst_get(t, key, klen, UINT64_MAX, &op, &seq) == KV_OK, "get %d", i);
    }
    FK_CHECK(!memcmp(first.val, keep, first.vlen), "pinned block changed");
    {
        /* Two readers that missed the same block both offer it; one is kept. */
        kv_cache_t* two = kv_cache_new(1 << 16);
        kv_blk_t *p = kv_cache_blk(two, 100), *q = kv_cache_blk(two, 100);
        kv_cache_stats_t d;
        kv_cache_add(two, p, 1, 0);
        kv_cache_add(two, q, 1, 0);
        kv_cache_stats(two, &d);
        FK_CHECK(d.blocks == 1 && d.bytes == sizeof *p + p->cap, "duplicate kept: %zu", d.blocks);
        kv_cache_release(two, p);
        kv_cache_release(two, q);
        kv_cache_purge(two, 1);
        kv_cache_free(two);
    }
    {
        /* Block 0 of many tables: chains hold several ids with one index. */
        kv_cache_t* many = kv_cache_new(1 << 20);
        int id;
        for (id = 1; id <= 600; id++) {
            kv_blk_t* p = kv_cache_blk(many, 4);
            memcpy(p->data, &id, 4);
            kv_cache_add(many, p, (uint64_t)id, 0);
            kv_cache_release(many, p);
        }
        for (id = 1; id <= 600; id++) {
            kv_blk_t* p = kv_cache_get(many, (uint64_t)id, 0);
            FK_CHECK(p && !memcmp(p->data, &id, 4), "block of another table for id %d", id);
            if (p)
                kv_cache_release(many, p);
        }
        kv_cache_free(many);
    }
    kv_cache_stats(cache, &st);
    FK_CHECK(st.evictions > 10, "no evictions");
    for (n = 1; kv_sst_iter_next(it, &op, &seq) == KV_OK; n++) {
    }
    FK_CHECK(n == 200, "scan %d", n);
    kv_sst_iter_free(it);
    kv_sst_close(t);
    /* A damaged first block fails every time, cache or not. */
    sim.f[0].cur.p[3] ^= 0x40;
    FK_CHECK(kv_sst_open(&sim.env, "a", &u) == KV_OK, "open damaged");
    kv_sst_use_cache(u, cache);
    for (i = 0; i < 3; i++)
        FK_CHECK(kv_sst_get(u, "k000000", 7, UINT64_MAX, &op, &seq) == KV_ECORRUPT, "try %d", i);
    kv_cache_stats(cache, &st);
    FK_CHECK(!st.blocks, "a damaged block was kept");
    sim.f[0].cur.p[3] ^= 0x40;
    FK_CHECK(kv_sst_get(u, "k000000", 7, UINT64_MAX, &op, &seq) == KV_OK, "repaired");
    kv_sst_close(u);
    /* A rewritten file opened again gets a new id, so nothing of the old one answers. */
    FK_CHECK(kv_sst_open(&sim.env, "a", &t) == KV_OK, "open");
    kv_sst_use_cache(t, cache);
    FK_CHECK(kv_sst_get(t, "k000002", 7, UINT64_MAX, &op, &seq) == KV_OK, "old");
    table_write(&sim.env, "a", 200, 40, 256);
    FK_CHECK(kv_sst_open(&sim.env, "a", &u) == KV_OK, "open new");
    kv_sst_use_cache(u, cache);
    FK_CHECK(kv_sst_get(u, "k000002", 7, UINT64_MAX, &op, &seq) == KV_OK && op.vlen == 53, "stale block: %zu",
        op.vlen);
    kv_sst_close(u);
    kv_sst_close(t);
    {
        /* The empty key, given as NULL, through get and seek. */
        kv_sstw_t* w = NULL;
        kv_op_t put = { KV_OP_PUT, NULL, 0, (const uint8_t*)"v", 1 };
        kv_op_t after = { KV_OP_PUT, (const uint8_t*)"a", 1, NULL, 0 };
        kv_sst_iter_t* e = NULL;
        FK_CHECK(!kv_sstw_open(&sim.env, "e", NULL, &w) && !kv_sstw_add(w, &put, 2) && !kv_sstw_add(w, &after, 1) &&
            !kv_sstw_finish(w), "table with the empty key");
        t = NULL;
        FK_CHECK(kv_sst_open(&sim.env, "e", &t) == KV_OK, "open");
        FK_CHECK(kv_sst_get(t, NULL, 0, UINT64_MAX, &op, &seq) == KV_OK && seq == 2 && op.vlen == 1, "empty get");
        FK_CHECK(kv_sst_get(t, NULL, 0, 1, &op, &seq) == KV_NOTFOUND, "empty get before it was written");
        FK_CHECK(!kv_sst_iter_new(t, &e) && !kv_sst_iter_seek(e, NULL, 0, 1) && !kv_sst_iter_next(e, &op, &seq) &&
            op.klen == 1, "seek past the empty key");
        kv_sst_iter_free(e);
        kv_sst_close(t);
    }
    /* Without memory for a cache block the cursor reads into its own buffer. */
    FK_CHECK(kv_sst_open(&sim.env, "a", &t) == KV_OK, "open");
    kv_sst_use_cache(t, cache);
    for (i = 0, n = 0; i < 4; i++) {
        int rc;
        atomic_store(&oom_seen, 0);
        atomic_store(&oom_at, i);
        rc = kv_sst_get(t, "k000100", 7, UINT64_MAX, &op, &seq);
        atomic_store(&oom_at, -1);
        FK_CHECK(rc == KV_OK || rc == KV_ENOMEM, "oom %d: rc %d", i, rc);
        n += rc == KV_OK;
        kv_cache_purge(cache, 0);
    }
    atomic_store(&oom_seen, 0);
    atomic_store(&oom_at, 0);
    FK_CHECK(kv_sst_get(t, "k000300", 7, UINT64_MAX, &op, &seq) == KV_OK, "fallback after failed block alloc");
    atomic_store(&oom_at, -1);
    FK_CHECK(n >= 3, "gets under oom: %d", n);
    kv_sst_close(t);
    kv_cache_free(cache);
    atomic_store(&oom_seen, 0);
    atomic_store(&oom_at, 0);
    FK_CHECK(!kv_cache_new(100), "new under oom");
    atomic_store(&oom_seen, 0);
    atomic_store(&oom_at, 1);
    FK_CHECK(!kv_cache_new(100), "new under oom 2");
    atomic_store(&oom_at, -1);
    kv_cache_free(NULL);
    sim_free(&sim);
}

typedef struct {
    kv_cache_t* cache;
    const char* path;
    int bad, id;
} reader_t;

static void* reader_main(void* arg)
{
    reader_t* r = (reader_t*)arg;
    fk_rng_t g = { (uint64_t)r->id + 99 };
    kv_sst_t* t;
    int i;
    if (kv_sst_open(NULL, r->path, &t) != KV_OK) {
        r->bad = 1;
        return NULL;
    }
    kv_sst_use_cache(t, r->cache);
    for (i = 0; i < 3000; i++) {
        int k = (int)fk_below(&g, 500);
        char key[16];
        size_t klen = (size_t)snprintf(key, sizeof key, "k%06d", k * 2);
        kv_op_t op;
        uint64_t seq;
        if (kv_sst_get(t, key, klen, UINT64_MAX, &op, &seq) != KV_OK || seq != (uint64_t)k + 1 ||
            (op.vlen && op.val[op.vlen - 1] != (uint8_t)(k + 1)))
            r->bad++;
    }
    kv_sst_close(t);
    return NULL;
}

static void clean_dir(const char* dir)
{
    char path[160];
    int i;
    snprintf(path, sizeof path, "%s/MANIFEST", dir);
    unlink(path);
    snprintf(path, sizeof path, "%s/MANIFEST.tmp", dir);
    unlink(path);
    snprintf(path, sizeof path, "%s/LOCK", dir);
    unlink(path);
    for (i = 1; i < 2000; i++) {
        snprintf(path, sizeof path, "%s/%06d.log", dir, i);
        unlink(path);
        snprintf(path, sizeof path, "%s/%06d.sst", dir, i);
        unlink(path);
    }
    rmdir(dir);
}
static int nosync_file(void* ud, void* f)
{
    (void)ud;
    (void)f;
    return 0;
}

static int nosync_dir(void* ud, const char* path)
{
    (void)ud;
    (void)path;
    return 0;
}

static int write_big(kv_store_t* s, char* key, int i)
{
    kv_batch_t b;
    int rc;
    snprintf(key, 9, "%08d", i);
    key[8] = 'k';
    kv_batch_init(&b);
    rc = kv_batch_put(&b, key, KV_KEY_MAX, "v", 1);
    if (rc == KV_OK)
        rc = kv_store_write(s, &b, 0);
    kv_batch_free(&b);
    return rc;
}

/* More table keys than one manifest frame holds: the rewrite is left out and the store goes on. About 1 GB of files. */
static void test_frame_limit(const char* dir)
{
    static char key[KV_KEY_MAX];
    kv_env_t env = *kv_env_posix();
    kv_store_opts_t o;
    kv_store_t* s = NULL;
    kv_store_info_t info;
    const uint8_t* val;
    size_t vlen;
    struct rlimit lim;
    struct dirent* e;
    char sub[96], path[1200];
    DIR* d;
    int i, rc = KV_OK, missing = 0, n = 1100;
    if (fk_iters(1) < 2)
        return;
    fk_case = "frame limit";
    if (getrlimit(RLIMIT_NOFILE, &lim) != 0 || lim.rlim_max < 4096) {
        printf("SKIP frame limit: it needs 4096 open files\n");
        return;
    }
    lim.rlim_cur = 4096;
    FK_CHECK(setrlimit(RLIMIT_NOFILE, &lim) == 0, "rlimit");
    env.sync = nosync_file;
    env.sync_dir = nosync_dir;
    memset(&o, 0, sizeof o);
    o.env = &env;
    o.flush_bytes = o.table_bytes = 1;
    o.level_bytes = UINT64_MAX;
    memset(key, 'k', sizeof key);
    snprintf(sub, sizeof sub, "%s/big", dir);
    FK_CHECK(mkdir(sub, 0700) == 0 && kv_store_open(sub, &o, &s) == KV_OK, "open");
    for (i = 0; s && rc == KV_OK && i < n; i++)
        rc = write_big(s, key, i);
    FK_CHECK(rc == KV_OK, "write %d: rc %d", i, rc);
    if (s) {
        kv_store_info(s, &info);
        FK_CHECK(info.manifest_bytes > KV_BATCH_MAX, "%d tables are too few", (int)info.tables);
        FK_CHECK(kv_store_close(s) == KV_OK && kv_store_open(sub, &o, &s) == KV_OK, "reopen");
    }
    /* The reopened store tries the rewrite at once. */
    for (i = n; s && rc == KV_OK && i < n + 8; i++)
        rc = write_big(s, key, i);
    for (i = 0; s && i < n + 8; i++) {
        snprintf(key, 9, "%08d", i);
        key[8] = 'k';
        missing += kv_store_get(s, key, sizeof key, &val, &vlen) != KV_OK;
    }
    FK_CHECK(rc == KV_OK && !missing, "rc %d, %d keys missing", rc, missing);
    FK_CHECK(kv_store_close(s) == KV_OK, "close");
    d = opendir(sub);
    while (d && (e = readdir(d)) != NULL) {
        snprintf(path, sizeof path, "%s/%s", sub, e->d_name);
        if (e->d_name[0] != '.')
            unlink(path);
    }
    if (d)
        closedir(d);
    rmdir(sub);
}


/* Real files, flushes and compactions on the store thread while the writer goes on, several readers on one cache. */
static void test_posix(const char* dir)
{
    char sub[96], path[160];
    int round, j;
    fk_case = "posix";
    make_plan(fk_seed + 4);
    for (round = 0; round < 3; round++) {
        kv_store_opts_t o;
        kv_store_t *s = NULL, *t = NULL;
        kv_store_info_t info;
        struct stat st;
        memset(&o, 0, sizeof o);
        o.flush_bytes = round == 2 ? 1 : 5000;
        o.cache_bytes = 4000;
        o.background = round > 0;
        o.l0_trigger = 3;
        o.level_bytes = 12000;
        o.table_bytes = 6000;
        o.manifest_bytes = 2000;
        snprintf(sub, sizeof sub, "%s/p%d", dir, round);
        FK_CHECK(kv_store_open(sub, &o, &s) == KV_EIO, "missing directory");
        FK_CHECK(mkdir(sub, 0700) == 0, "mkdir");
        FK_CHECK(kv_store_open(sub, &o, &s) == KV_OK, "open");
        FK_CHECK(kv_store_open(sub, &o, &t) == KV_EBUSY, "second opener");
        for (j = 1; j <= NB; j++) {
            FK_CHECK(write_batch(s, j) == KV_OK, "round %d write %d", round, j);
            FK_CHECK(j % 5 || state_is(s, j), "round %d state at %d", round, j);
        }
        FK_CHECK(state_is(s, NB), "round %d final", round);
        FK_CHECK(kv_store_close(s) == KV_OK, "close");
        FK_CHECK(kv_store_open(sub, &o, &s) == KV_OK && state_is(s, NB), "reopen");
        FK_CHECK(kv_store_flush(s) == KV_OK && state_is(s, NB), "flushed");
        kv_store_info(s, &info);
        /* How many are left once compaction ran depends on the seed. */
        FK_CHECK(info.tables >= 1 && !info.flushing, "tables %d", (int)info.tables);
        snprintf(path, sizeof path, "%s/MANIFEST", sub);
        FK_CHECK(stat(path, &st) == 0 && (st.st_mode & 0777) == 0600, "manifest mode");
        snprintf(path, sizeof path, "%s/000001.log", sub);
        FK_CHECK(stat(path, &st) != 0, "a flushed log was left");
        /* Close while a flush runs. */
        for (j = 1; j <= NB; j++)
            FK_CHECK(write_batch(s, j) == KV_OK, "again %d", j);
        FK_CHECK(kv_store_close(s) == KV_OK, "close during flush");
        clean_dir(sub);
    }
    {
        pthread_t th[4];
        reader_t r[4];
        kv_cache_t* cache = kv_cache_new(3000);
        snprintf(path, sizeof path, "%s/t.sst", dir);
        table_write(kv_env_posix(), path, 500, 1, 256);
        for (j = 0; j < 4; j++) {
            r[j].cache = cache;
            r[j].path = path;
            r[j].bad = 0;
            r[j].id = j;
            FK_CHECK(pthread_create(&th[j], NULL, reader_main, &r[j]) == 0, "thread");
        }
        for (j = 0; j < 4; j++) {
            pthread_join(th[j], NULL);
            FK_CHECK(!r[j].bad, "reader %d: %d wrong", j, r[j].bad);
        }
        kv_cache_free(cache);
        unlink(path);
    }
}

/* The sim behind a lock, so pool threads may use it; while the gate is shut no table can be opened for writing. */
typedef struct {
    sim_t sim;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    /* pass: table opens still let through while shut. */
    int shut, pass;
    kv_env_t env;
} gate_t;

#define GATE(expr)                 \
    gate_t* g = (gate_t*)ud;       \
    void* u = g->sim.env.ud;       \
    pthread_mutex_lock(&g->mu);    \
    expr;                          \
    pthread_mutex_unlock(&g->mu);

static void* g_open(void* ud, const char* path)
{
    void* r;
    GATE(while (g->shut && !g->pass && strstr(path, ".sst")) pthread_cond_wait(&g->cv, &g->mu);
        g->pass -= g->shut && strstr(path, ".sst"); r = g->sim.env.open(u, path))
    return r;
}

static int g_size(void* ud, void* f, uint64_t* out)
{
    int r;
    GATE(r = g->sim.env.size(u, f, out))
    return r;
}

static ptrdiff_t g_pread(void* ud, void* f, void* buf, size_t n, uint64_t off)
{
    ptrdiff_t r;
    GATE(r = g->sim.env.pread(u, f, buf, n, off))
    return r;
}

static ptrdiff_t g_pwrite(void* ud, void* f, const void* buf, size_t n, uint64_t off)
{
    ptrdiff_t r;
    GATE(r = g->sim.env.pwrite(u, f, buf, n, off))
    return r;
}

static int g_sync(void* ud, void* f)
{
    int r;
    GATE(r = g->sim.env.sync(u, f))
    return r;
}

static int g_truncate(void* ud, void* f, uint64_t len)
{
    int r;
    GATE(r = g->sim.env.truncate(u, f, len))
    return r;
}

static void g_close(void* ud, void* f)
{
    GATE(g->sim.env.close(u, f))
}

static int g_sync_dir(void* ud, const char* path)
{
    int r;
    GATE(r = g->sim.env.sync_dir(u, path))
    return r;
}

static void* g_open_read(void* ud, const char* path)
{
    void* r;
    GATE(r = g->sim.env.open_read(u, path))
    return r;
}

static int g_remove(void* ud, const char* path)
{
    int r;
    GATE(r = g->sim.env.remove(u, path))
    return r;
}

static int g_rename(void* ud, const char* from, const char* to)
{
    int r;
    GATE(r = g->sim.env.rename(u, from, to))
    return r;
}

static void gate_init(gate_t* g)
{
    static const kv_env_t proto = { NULL, g_open, g_size, g_pread, g_pwrite, g_sync, g_truncate, g_close,
        g_sync_dir, g_open_read, g_remove, g_rename };
    memset(g, 0, sizeof *g);
    sim_init(&g->sim, fk_seed);
    pthread_mutex_init(&g->mu, NULL);
    pthread_cond_init(&g->cv, NULL);
    g->env = proto;
    g->env.ud = g;
}

static void gate_free(gate_t* g)
{
    sim_free(&g->sim);
    pthread_cond_destroy(&g->cv);
    pthread_mutex_destroy(&g->mu);
}

static void gate_set(gate_t* g, int shut)
{
    pthread_mutex_lock(&g->mu);
    g->shut = shut;
    pthread_cond_broadcast(&g->cv);
    pthread_mutex_unlock(&g->mu);
}

/* Opens the gate a little later, while the caller is already waiting for the flush. */
static void* gate_later(void* arg)
{
    usleep(30000);
    gate_set((gate_t*)arg, 0);
    return NULL;
}

/* Writes until the active memtable is large enough that the next write rotates. */
static int fill(kv_store_t* s, int j, size_t flush_bytes, int sync)
{
    kv_store_info_t info;
    for (kv_store_info(s, &info); info.mem_bytes < flush_bytes && j < NPLAN - 8; kv_store_info(s, &info)) {
        j++;
        plan[j].sync = sync;
        FK_CHECK(write_batch(s, j) == KV_OK, "write %d", j);
    }
    FK_CHECK(info.mem_bytes >= flush_bytes, "plan too short at %d", j);
    return j;
}

static void test_flush_in_flight(void)
{
    gate_t g;
    kv_store_t* s = NULL;
    kv_store_opts_t o;
    kv_store_info_t info;
    pthread_t th;
    run_t r;
    size_t mode;
    int j, first;
    fk_case = "flush in flight";
    make_plan(fk_seed + 5);
    gate_init(&g);
    memset(&o, 0, sizeof o);
    o.env = &g.env;
    o.flush_bytes = 5000;
    o.cache_bytes = 3000;
    o.background = 1;
    FK_CHECK(kv_store_open(DIR_, &o, &s) == KV_OK, "open");
    gate_set(&g, 1);
    first = fill(s, 0, o.flush_bytes, 0);
    j = first + 1;
    plan[j].sync = 0;
    FK_CHECK(write_batch(s, j) == KV_OK, "rotating write");
    kv_store_info(s, &info);
    FK_CHECK(info.flushing && !info.tables, "no flush in flight");
    /* Writes go on into the new log; a synced one must not survive without the unsynced ones before it. */
    j++;
    plan[j].sync = 1;
    FK_CHECK(write_batch(s, j) == KV_OK && state_is(s, j), "write during a flush");
    r.acked = r.durable = r.attempted = j;
    for (mode = 0; mode < sizeof modes / sizeof modes[0]; mode++) {
        int again;
        for (again = 0; again < 4; again++) {
            sim_t c;
            pthread_mutex_lock(&g.mu);
            sim_clone(&c, &g.sim);
            pthread_mutex_unlock(&g.mu);
            c.rng.s = fk_seed + (uint64_t)again;
            sim_reboot(&c, modes[mode]);
            check_recovered(&c, &r, j, "power loss during a flush", again, modes[mode]);
            sim_free(&c);
        }
    }
    /* A flush asked for while one runs waits for it, then takes the rest. */
    pthread_create(&th, NULL, gate_later, &g);
    FK_CHECK(kv_store_flush(s) == KV_OK && state_is(s, j), "flush behind a flush");
    pthread_join(th, NULL);
    kv_store_info(s, &info);
    FK_CHECK(info.tables == 2 && !info.flushing && info.flushes == 2, "tables %d", (int)info.tables);
    /* A write that must rotate while a flush runs stalls until it is done. */
    gate_set(&g, 1);
    j = fill(s, j, o.flush_bytes, 0);
    j++;
    FK_CHECK(write_batch(s, j) == KV_OK, "rotating write");
    j = fill(s, j, o.flush_bytes, 0);
    pthread_create(&th, NULL, gate_later, &g);
    j++;
    FK_CHECK(write_batch(s, j) == KV_OK && state_is(s, j), "stalled write");
    pthread_join(th, NULL);
    /* Close waits for the flush. */
    gate_set(&g, 1);
    kv_store_info(s, &info);
    j = fill(s, j, o.flush_bytes, 0);
    pthread_create(&th, NULL, gate_later, &g);
    j++;
    FK_CHECK(write_batch(s, j) == KV_OK, "last rotating write");
    pthread_join(th, NULL);
    gate_set(&g, 1);
    j = fill(s, j, o.flush_bytes, 0);
    gate_set(&g, 0);
    gate_set(&g, 1);
    pthread_create(&th, NULL, gate_later, &g);
    j++;
    FK_CHECK(write_batch(s, j) == KV_OK, "rotate before close");
    FK_CHECK(kv_store_close(s) == KV_OK, "close");
    pthread_join(th, NULL);
    FK_CHECK(kv_store_open(DIR_, &o, &s) == KV_OK && state_is(s, j), "reopen at %d", j);
    kv_store_close(s);
    gate_free(&g);
}

/* A compaction held in flight: reads, writes and power losses go on; the next full memtable waits for it. */
static void test_compaction_in_flight(void)
{
    gate_t g;
    kv_store_t* s = NULL;
    kv_store_opts_t o;
    kv_store_info_t info;
    pthread_t th;
    run_t r;
    size_t mode;
    int j, k;
    fk_case = "compaction in flight";
    make_plan(fk_seed + 6);
    gate_init(&g);
    memset(&o, 0, sizeof o);
    o.env = &g.env;
    o.flush_bytes = 5000;
    o.background = 1;
    o.l0_trigger = 2;
    o.table_bytes = 1500;
    FK_CHECK(kv_store_open(DIR_, &o, &s) == KV_OK, "open");
    /* Two batches never fill a memtable, so only the flushes below make tables. */
    for (j = 1; j <= 2; j++)
        FK_CHECK(write_batch(s, j) == KV_OK, "write %d", j);
    FK_CHECK(kv_store_flush(s) == KV_OK, "first flush");
    for (; j <= 4; j++)
        FK_CHECK(write_batch(s, j) == KV_OK, "write %d", j);
    j--;
    gate_set(&g, 1);
    g.pass = 1;
    FK_CHECK(kv_store_flush(s) == KV_OK, "second flush");
    kv_store_info(s, &info);
    FK_CHECK(info.compacting && !info.flushing && info.level_tables[0] == 2, "no compaction in flight");
    FK_CHECK(state_is(s, j), "read during a compaction");
    j = fill(s, j, o.flush_bytes, 0);
    FK_CHECK(state_is(s, j), "read of writes during a compaction");
    j++;
    plan[j].sync = 1;
    r.acked = r.durable = j - 1;
    for (mode = 0; mode < sizeof modes / sizeof modes[0]; mode++)
        for (k = 0; k < 4; k++) {
            sim_t c;
            pthread_mutex_lock(&g.mu);
            sim_clone(&c, &g.sim);
            pthread_mutex_unlock(&g.mu);
            c.rng.s = fk_seed + (uint64_t)k;
            sim_reboot(&c, modes[mode]);
            r.attempted = j - 1;
            check_recovered(&c, &r, modes[mode] == SIM_KILL ? j - 1 : 4, "power loss during a compaction", k,
                modes[mode]);
            sim_free(&c);
        }
    kv_store_info(s, &info);
    FK_CHECK(info.stalls == 0, "stalled early");
    pthread_create(&th, NULL, gate_later, &g);
    FK_CHECK(write_batch(s, j) == KV_OK && state_is(s, j), "stalled write");
    pthread_join(th, NULL);
    kv_store_info(s, &info);
    FK_CHECK(info.stalls == 1 && info.compactions >= 1, "stalls %d compactions %d", (int)info.stalls,
        (int)info.compactions);
    FK_CHECK(kv_store_compact(s) == KV_OK && state_is(s, j), "compact");
    /* Close waits for a running compaction. */
    for (j++; j <= 80; j++)
        FK_CHECK(write_batch(s, j) == KV_OK, "write %d", j);
    j--;
    gate_set(&g, 1);
    pthread_create(&th, NULL, gate_later, &g);
    FK_CHECK(kv_store_close(s) == KV_OK, "close");
    pthread_join(th, NULL);
    FK_CHECK(kv_store_open(DIR_, &o, &s) == KV_OK && state_is(s, j), "reopen at %d", j);
    kv_store_close(s);
    gate_free(&g);
}

/* Every write flushes, so compaction gets no turn of its own: only the write stall bounds what piles up. */
static void test_stall_bounds(void)
{
    static const struct {
        uint32_t trigger, stop;
        uint64_t level;
    } cfg[] = { { 3, 3, 1 << 30 }, { 2, 2, 1 } };
    size_t c;
    fk_case = "stall bounds";
    make_plan(fk_seed + 7);
    for (c = 0; c < 2; c++) {
        gate_t g;
        kv_store_t* s;
        kv_store_opts_t o;
        kv_store_info_t info;
        int j, most = 0, deep = 0;
        gate_init(&g);
        memset(&o, 0, sizeof o);
        o.env = &g.env;
        o.flush_bytes = 1;
        o.background = 1;
        o.l0_trigger = cfg[c].trigger;
        o.l0_stop = cfg[c].stop;
        o.level_bytes = cfg[c].level;
        FK_CHECK(kv_store_open(DIR_, &o, &s) == KV_OK, "open");
        for (j = 1; j <= 120; j++) {
            FK_CHECK(write_batch(s, j) == KV_OK, "write %d", j);
            kv_store_info(s, &info);
            if ((int)info.level_tables[0] > most)
                most = (int)info.level_tables[0];
            /* With level_bytes 1, every byte above the last level is over twice its limit. */
            deep += c && (info.level_tables[1] || info.level_tables[2]);
        }
        FK_CHECK(most <= (int)cfg[c].stop && state_is(s, 120), "level 0 reached %d tables", most);
        FK_CHECK(info.stalls > 0 && deep <= 40, "%d stalls, %d writes left data above", (int)info.stalls, deep);
        FK_CHECK(kv_store_close(s) == KV_OK, "close");
        gate_free(&g);
    }
}

typedef struct {
    gate_t g;
    atomic_int done;
    int rc;
} inpool_t;

static void inpool_work(void* arg)
{
    inpool_t* p = (inpool_t*)arg;
    kv_store_opts_t o;
    kv_store_t* s = NULL;
    int j;
    memset(&o, 0, sizeof o);
    o.env = &p->g.env;
    o.flush_bytes = 1500;
    o.background = 1;
    o.l0_trigger = 2;
    p->rc = kv_store_open(DIR_, &o, &s);
    for (j = 1; p->rc == KV_OK && j <= 60; j++)
        p->rc = write_batch(s, j);
    if (p->rc == KV_OK)
        p->rc = kv_store_compact(s);
    if (p->rc == KV_OK && !state_is(s, 60))
        p->rc = KV_ECORRUPT;
    if (s && kv_store_close(s) != KV_OK && p->rc == KV_OK)
        p->rc = KV_EFAILED;
    atomic_store(&p->done, 1);
}

static void inpool_done(void* arg)
{
    (void)arg;
}

/* The only thread of a pool drives a store to the end: its jobs wait for no thread of the caller. */
static void test_called_from_a_pool(void)
{
    static inpool_t p;
    dyn_pool_t* pool = dyn_pool_new(1, 0);
    dyn_pool_chan_t* ch = dyn_pool_chan_new(pool);
    int i;
    fk_case = "called from a pool";
    make_plan(fk_seed + 8);
    gate_init(&p.g);
    FK_CHECK(ch && dyn_pool_submit(ch, inpool_work, inpool_done, &p) == 0, "submit");
    for (i = 0; i < 6000 && !atomic_load(&p.done); i++)
        usleep(10000);
    FK_CHECK(atomic_load(&p.done), "the store deadlocked");
    if (!atomic_load(&p.done))
        exit(fk_done("test_kv_store"));
    FK_CHECK(p.rc == KV_OK, "rc %d", p.rc);
    dyn_pool_drain(ch);
    dyn_pool_chan_free(ch);
    dyn_pool_free(pool);
    gate_free(&p.g);
}

static void put_del(kv_store_t* s, int from, int to, int del)
{
    int i;
    for (i = from; i < to; i++) {
        kv_batch_t b;
        char key[16];
        size_t klen = (size_t)snprintf(key, sizeof key, "t%05d", i);
        kv_batch_init(&b);
        FK_CHECK((del ? kv_batch_del(&b, key, klen) : kv_batch_put(&b, key, klen, "value", 5)) == KV_OK &&
            kv_store_write(s, &b, 0) == KV_OK, "write %s", key);
        kv_batch_free(&b);
    }
}

static int count_live(kv_store_t* s, int n)
{
    int i, live_n = 0;
    for (i = 0; i < n; i++) {
        char key[16];
        const uint8_t* val;
        size_t vlen, klen = (size_t)snprintf(key, sizeof key, "t%05d", i);
        live_n += kv_store_get(s, key, klen, &val, &vlen) == KV_OK;
    }
    return live_n;
}

/* Old versions and tombstones go away at the last level that holds the key, and not before. */
static void test_drop(void)
{
    sim_t sim;
    kv_store_t* s;
    kv_store_opts_t o;
    kv_store_info_t info;
    int round;
    fk_case = "drop";
    sim_init(&sim, fk_seed);
    o = sim_opts(&sim);
    o.flush_bytes = 1 << 20;
    o.l0_trigger = 2;
    o.level_bytes = 1 << 30;
    o.table_bytes = 700;
    FK_CHECK(kv_store_open(DIR_, &o, &s) == KV_OK, "open");
    for (round = 0; round < 4; round++) {
        put_del(s, 0, 100, 0);
        FK_CHECK(kv_store_flush(s) == KV_OK, "flush");
    }
    FK_CHECK(kv_store_compact(s) == KV_OK, "compact");
    kv_store_info(s, &info);
    FK_CHECK(info.table_entries == 100 && !info.level_tables[0] && info.level_tables[1] >= 2,
        "versions left: %d entries in %d tables", (int)info.table_entries, (int)info.level_tables[1]);
    put_del(s, 0, 100, 1);
    FK_CHECK(kv_store_flush(s) == KV_OK, "flush");
    put_del(s, 0, 100, 1);
    FK_CHECK(kv_store_compact(s) == KV_OK, "compact");
    kv_store_info(s, &info);
    FK_CHECK(!info.table_entries && !info.tables, "%d entries left after every key was deleted",
        (int)info.table_entries);
    FK_CHECK(names_durable(&sim), "removed tables not synced");
    FK_CHECK(!count_live(s, 100), "deleted keys came back");
    FK_CHECK(kv_store_close(s) == KV_OK, "close");
    FK_CHECK(kv_store_open(DIR_, &o, &s) == KV_OK && !count_live(s, 100) && files_live(&sim) == 3, "reopen empty");
    /* With data below level 1, a tombstone above it must survive the compactions on the way down. */
    FK_CHECK(kv_store_close(s) == KV_OK, "close");
    sim_free(&sim);
    sim_init(&sim, fk_seed);
    o = sim_opts(&sim);
    o.flush_bytes = 1 << 20;
    o.level_bytes = 1;
    o.level_mult = 100000;
    FK_CHECK(kv_store_open(DIR_, &o, &s) == KV_OK, "open");
    for (round = 0; round < 2; round++) {
        put_del(s, 0, 100, 0);
        FK_CHECK(kv_store_flush(s) == KV_OK, "flush");
    }
    FK_CHECK(kv_store_compact(s) == KV_OK, "compact");
    kv_store_info(s, &info);
    FK_CHECK(info.level_tables[2] && !info.level_tables[1] && info.moves, "data not moved down");
    o.level_bytes = 1 << 30;
    FK_CHECK(kv_store_close(s) == KV_OK && kv_store_open(DIR_, &o, &s) == KV_OK, "reopen");
    for (round = 0; round < 2; round++) {
        put_del(s, 0, 50, 1);
        FK_CHECK(kv_store_flush(s) == KV_OK, "flush");
    }
    FK_CHECK(kv_store_compact(s) == KV_OK, "compact");
    kv_store_info(s, &info);
    FK_CHECK(info.level_tables[1] && info.level_tables[2], "the tombstones are not in level 1");
    FK_CHECK(count_live(s, 100) == 50, "%d keys live, 50 expected", count_live(s, 100));
    FK_CHECK(kv_store_close(s) == KV_OK, "close");
    sim_free(&sim);
}

/* The manifest stays near its limit however many edits there are; without one it only grows. */
static void test_rewrite(void)
{
    static const size_t caps[] = { 400, 1 << 30 };
    size_t c, grown[2] = { 0, 0 };
    fk_case = "rewrite";
    make_plan(fk_seed + 9);
    for (c = 0; c < 2; c++) {
        sim_t sim;
        kv_store_t* s;
        kv_store_opts_t o;
        kv_store_info_t info;
        int j;
        sim_init(&sim, fk_seed);
        o = sim_opts(&sim);
        o.manifest_bytes = caps[c];
        FK_CHECK(kv_store_open(DIR_, &o, &s) == KV_OK, "open");
        for (j = 1; j <= NPLAN; j++)
            FK_CHECK(write_batch(s, j) == KV_OK && names_durable(&sim), "write %d", j);
        FK_CHECK(kv_store_compact(s) == KV_OK && state_is(s, NPLAN) && names_durable(&sim), "compact");
        kv_store_info(s, &info);
        grown[c] = (size_t)info.manifest_bytes;
        FK_CHECK(info.compactions > 20, "%d compactions", (int)info.compactions);
        FK_CHECK(kv_store_close(s) == KV_OK && kv_store_open(DIR_, &o, &s) == KV_OK && state_is(s, NPLAN), "reopen");
        FK_CHECK(!sim_find(&sim, "d/MANIFEST.tmp", 0), "a temporary manifest is left");
        kv_store_close(s);
        /* Every bit of a rewritten manifest is as protected as before. */
        if (!c)
            test_manifest_flips(&sim, NPLAN);
        sim_free(&sim);
    }
    FK_CHECK(grown[0] < 8000 && grown[1] > 10 * grown[0], "manifest %zu bounded, %zu unbounded", grown[0], grown[1]);
}

/* Random batches, flushes, compactions and reopens under random limits against a map of the last values. */
#define DF_KEYS 300

static size_t df_key(int k, uint8_t* out)
{
    size_t n = (size_t)snprintf((char*)out, 32, "%c%d", 'a' + k % 5, k / 3);
    if (k % 7 == 0)
        out[n++] = 0;
    out[n++] = (uint8_t)k;
    out[n++] = (uint8_t)(k >> 8);
    return n;
}

static void df_check(kv_store_t* s, const uint32_t* model_v, int k, const char* when)
{
    uint8_t key[32], want[64];
    const uint8_t* val = NULL;
    size_t vlen = 0, klen = df_key(k, key), n = model_v[k] % 60;
    int rc = kv_store_get(s, key, klen, &val, &vlen);
    if (!model_v[k]) {
        FK_CHECK(rc == KV_NOTFOUND, "%s: key %d should be gone, rc %d", when, k, rc);
        return;
    }
    memset(want, (int)(model_v[k] & 255), sizeof want);
    FK_CHECK(rc == KV_OK && vlen == n && (!n || !memcmp(val, want, n)), "%s: key %d rc %d", when, k, rc);
}

static void test_differential(void)
{
    const char* deep = getenv("DYN_FUZZ_ITERS");
    int round, rounds = 16 * (deep ? atoi(deep) : 1);
    fk_case = "differential";
    for (round = 0; round < rounds; round++) {
        static uint32_t model_v[DF_KEYS];
        fk_rng_t r = { fk_seed + (uint64_t)round * 977 };
        sim_t sim;
        kv_store_t* s;
        kv_store_opts_t o;
        kv_store_info_t info;
        uint64_t compactions = 0, moves = 0;
        uint32_t stamp = 0, deepest = 0, l;
        int step, keys = 20 + (int)fk_below(&r, DF_KEYS - 20), k;
        memset(model_v, 0, sizeof model_v);
        sim_init(&sim, fk_seed + (uint64_t)round);
        sim.chaos = round & 1;
        o = sim_opts(&sim);
        o.flush_bytes = 1 + fk_below(&r, 3) * 4000;
        o.l0_trigger = 1 + fk_below(&r, 4);
        o.level_bytes = 1000 + fk_below(&r, 6000);
        o.level_mult = 2 + fk_below(&r, 3);
        /* Small, but not so small that the sim runs out of files. */
        o.table_bytes = 200 + fk_below(&r, 3000);
        o.cache_bytes = fk_below(&r, 2) * 20000;
        o.manifest_bytes = 1 + fk_below(&r, 3000);
        FK_CHECK(kv_store_open(DIR_, &o, &s) == KV_OK, "open");
        for (step = 0; step < 700; step++) {
            uint32_t what = fk_below(&r, 100);
            if (what < 70) {
                kv_batch_t b;
                int i, n = 1 + (int)fk_below(&r, 4);
                kv_batch_init(&b);
                for (i = 0; i < n; i++) {
                    uint8_t key[32], val[64];
                    size_t klen;
                    k = (int)fk_below(&r, (uint32_t)keys);
                    klen = df_key(k, key);
                    if (fk_chance(&r, 30)) {
                        FK_CHECK(kv_batch_del(&b, key, klen) == KV_OK, "del");
                        model_v[k] = 0;
                    } else {
                        model_v[k] = ++stamp;
                        memset(val, (int)(stamp & 255), sizeof val);
                        FK_CHECK(kv_batch_put(&b, key, klen, val, stamp % 60) == KV_OK, "put");
                    }
                }
                i = kv_store_write(s, &b, fk_chance(&r, 5));
                FK_CHECK(i == KV_OK, "write at step %d: rc %d", step, i);
                kv_batch_free(&b);
                if (i != KV_OK)
                    return;
            } else if (what < 96) {
                df_check(s, model_v, (int)fk_below(&r, (uint32_t)keys), "get");
            } else if (what < 97) {
                FK_CHECK(kv_store_flush(s) == KV_OK, "flush at step %d", step);
            } else if (what < 98) {
                FK_CHECK(kv_store_compact(s) == KV_OK, "compact at step %d", step);
            } else {
                kv_store_info(s, &info);
                compactions += info.compactions;
                moves += info.moves;
                k = kv_store_close(s);
                if (k == KV_OK)
                    k = kv_store_open(DIR_, &o, &s);
                FK_CHECK(k == KV_OK, "reopen at %d: rc %d", step, k);
                if (k != KV_OK)
                    return;
                for (k = 0; k < keys; k++)
                    df_check(s, model_v, k, "after reopen");
                FK_CHECK(files_live(&sim) == (int)(info.tables + 3), "files %d tables %d", files_live(&sim),
                    (int)info.tables);
            }
        }
        FK_CHECK(kv_store_compact(s) == KV_OK, "final compact");
        for (k = 0; k < keys; k++)
            df_check(s, model_v, k, "final");
        kv_store_info(s, &info);
        for (l = 0; l < KV_LEVELS; l++)
            if (info.level_tables[l])
                deepest = l;
        FK_CHECK(compactions + info.compactions + moves + info.moves > 0, "round %d compacted nothing", round);
        FK_CHECK(info.level_tables[0] < o.l0_trigger && deepest >= 1, "round %d: %d in level 0, deepest %d", round,
            (int)info.level_tables[0], (int)deepest);
        kv_store_close(s);
        sim_free(&sim);
    }
}

/* Edits a writer cannot produce, one by one, against the rules in kv-man.h. */
typedef struct {
    const char* what;
    char kind;
    int del;
    uint64_t num, a, b, seq;
    int level;
    const char *lo, *hi;
    int extra, ok;
} edit_t;

static void edit_add(kv_batch_t* bt, const edit_t* e)
{
    uint8_t key[9], val[96] = { 0 };
    size_t nlo = e->lo ? strlen(e->lo) : 0, nhi = e->hi ? strlen(e->hi) : 0, vlen = 0;
    int n;
    key[0] = (uint8_t)e->kind;
    for (n = 0; n < 8; n++) {
        key[1 + n] = (uint8_t)(e->num >> (8 * n));
        val[1 + n] = (uint8_t)(e->a >> (8 * n));
        val[9 + n] = (uint8_t)(e->b >> (8 * n));
        val[17 + n] = (uint8_t)(e->seq >> (8 * n));
    }
    val[0] = (uint8_t)e->level;
    if (e->kind == 't') {
        val[25] = (uint8_t)nlo;
        val[27] = (uint8_t)nhi;
        if (nlo)
            memcpy(val + KV_TAB_VAL, e->lo, nlo);
        if (nhi)
            memcpy(val + KV_TAB_VAL + nlo, e->hi, nhi);
        vlen = KV_TAB_VAL + nlo + nhi;
    } else if (e->kind == 'p' || e->kind == 'S') {
        for (n = 0; n < 8; n++)
            val[n] = (uint8_t)((e->kind == 'p' ? e->a : e->seq) >> (8 * n));
        vlen = 8;
    }
    vlen = (size_t)((int)vlen + e->extra);
    FK_CHECK((e->del ? kv_batch_del(bt, key, 9) : kv_batch_put(bt, key, 9, val, vlen)) == KV_OK, "enc");
}

#define LOG(n) { "log", 'l', 0, n, 0, 0, 0, 0, NULL, NULL, 0, 1 }
#define RETIRE(n) { "retire", 'l', 1, n, 0, 0, 0, 0, NULL, NULL, 0, 1 }
#define TAB(n, lv, sq, lo, hi) { "table", 't', 0, n, 3, 100, sq, lv, lo, hi, 0, 1 }
#define DROP(n) { "drop", 't', 1, n, 0, 0, 0, 0, NULL, NULL, 0, 1 }
#define RESERVE(n, c) { "reserve", 'p', 0, n, c, 0, 0, 0, NULL, NULL, 0, 1 }
#define RELEASE(n) { "release", 'p', 1, n, 0, 0, 0, 0, NULL, NULL, 0, 1 }

/* The history of a real store; each bad edit is tried after its first `after` entries, one edit a batch. */
static const edit_t history[] = { LOG(1), LOG(4), TAB(1, 0, 7, "b", "d"), RETIRE(1), LOG(5), RESERVE(6, 3),
    TAB(6, 1, 5, "c", "e"), TAB(7, 1, 5, "g", "h"), RELEASE(6), DROP(1), RETIRE(4) };

static int history_apply(kv_ver_t* v, int n)
{
    int k;
    for (k = 0; k < n; k++) {
        kv_batch_t b;
        int rc;
        kv_batch_init(&b);
        edit_add(&b, &history[k]);
        rc = kv_ver_apply(v, b.p, b.len);
        kv_batch_free(&b);
        FK_CHECK(rc == KV_OK, "history %d: rc %d", k, rc);
        if (rc != KV_OK)
            return rc;
    }
    return KV_OK;
}

/* A batch on a clone, as a job does it: the version under it is untouched whether it is installed or not. */
static int batch_on(int after, const edit_t* e, size_t n)
{
    kv_ver_t v, next;
    kv_batch_t b;
    size_t i;
    int rc;
    memset(&v, 0, sizeof v);
    history_apply(&v, after);
    kv_batch_init(&b);
    for (i = 0; i < n; i++)
        edit_add(&b, &e[i]);
    FK_CHECK(kv_ver_clone(&v, &next) == KV_OK, "clone");
    rc = kv_ver_ops(&next, b.p, b.len);
    kv_ver_discard(&next);
    kv_batch_free(&b);
    kv_ver_free(&v);
    return rc;
}

static int same_tables(const kv_ver_t* a, const kv_ver_t* b)
{
    uint32_t l, i;
    for (l = 0; l < KV_LEVELS; l++) {
        if (a->lvl[l].n != b->lvl[l].n)
            return 0;
        for (i = 0; i < a->lvl[l].n; i++) {
            const kv_tab_t *x = &a->lvl[l].tab[i], *y = &b->lvl[l].tab[i];
            if (x->num != y->num || x->entries != y->entries || x->bytes != y->bytes || x->max_seq != y->max_seq ||
                x->lo != y->lo || x->hi != y->hi || memcmp(x->key, y->key, (size_t)x->lo + x->hi))
                return 0;
        }
    }
    return a->seq == b->seq && a->next == b->next && a->nlog == b->nlog && a->pend == b->pend && a->npend == b->npend;
}

static void test_manifest_rules(void)
{
    static const struct {
        int after;
        edit_t e;
    } bad[] = {
        { 0, { "retire of nothing", 'l', 1, 1, 0, 0, 0, 0, NULL, NULL, 0, 0 } },
        { 1, { "retire the only log", 'l', 1, 1, 0, 0, 0, 0, NULL, NULL, 0, 0 } },
        { 1, { "table with one log", 't', 0, 1, 3, 100, 7, 0, "b", "d", 0, 0 } },
        { 1, { "same log again", 'l', 0, 1, 0, 0, 0, 0, NULL, NULL, 0, 0 } },
        { 1, { "log number over", 'l', 0, KV_NUM_MAX + 1, 0, 0, 0, 0, NULL, NULL, 0, 0 } },
        { 1, { "log with a value", 'l', 0, 9, 0, 0, 0, 0, NULL, NULL, 1, 0 } },
        { 1, { "unknown kind", 'x', 0, 9, 0, 0, 0, 0, NULL, NULL, 0, 0 } },
        { 2, { "third log", 'l', 0, 9, 0, 0, 0, 0, NULL, NULL, 0, 0 } },
        { 2, { "table of the newer log", 't', 0, 4, 3, 100, 7, 0, "b", "d", 0, 0 } },
        { 2, { "retire the newer log", 'l', 1, 4, 0, 0, 0, 0, NULL, NULL, 0, 0 } },
        { 2, { "level 7", 't', 0, 1, 3, 100, 7, 7, "b", "d", 0, 0 } },
        { 2, { "output never reserved", 't', 0, 1, 3, 100, 7, 1, "b", "d", 0, 0 } },
        { 2, { "long value", 't', 0, 1, 3, 100, 7, 0, "b", "d", 1, 0 } },
        { 2, { "short value", 't', 0, 1, 3, 100, 7, 0, "b", "d", -1, 0 } },
        { 2, { "half a header", 't', 0, 1, 3, 100, 7, 0, NULL, NULL, -20, 0 } },
        { 2, { "no entries", 't', 0, 1, 0, 100, 7, 0, "b", "d", 0, 0 } },
        { 2, { "no bytes", 't', 0, 1, 3, 0, 7, 0, "b", "d", 0, 0 } },
        { 2, { "no seq", 't', 0, 1, 3, 100, 0, 0, "b", "d", 0, 0 } },
        { 2, { "seq over", 't', 0, 1, 3, 100, KV_NUM_MAX + 1, 0, "b", "d", 0, 0 } },
        { 2, { "keys reversed", 't', 0, 1, 3, 100, 7, 0, "d", "b", 0, 0 } },
        { 2, { "drop of nothing", 't', 1, 1, 0, 0, 0, 0, NULL, NULL, 0, 0 } },
        { 3, { "table twice", 't', 0, 1, 3, 100, 9, 0, "b", "d", 0, 0 } },
        { 3, { "drop of a missing table", 't', 1, 2, 0, 0, 0, 0, NULL, NULL, 0, 0 } },
        { 3, { "a snapshot later", 'S', 0, 20, 0, 0, 7, 0, NULL, NULL, 0, 0 } },
        { 5, { "log number 0", 'l', 0, 0, 0, 0, 0, 0, NULL, NULL, 0, 0 } },
        { 5, { "log behind", 'l', 0, 3, 0, 0, 0, 0, NULL, NULL, 0, 0 } },
        { 5, { "reserve used numbers", 'p', 0, 5, 3, 0, 0, 0, NULL, NULL, 0, 0 } },
        { 5, { "reserve past a gap", 'p', 0, 7, 3, 0, 0, 0, NULL, NULL, 0, 0 } },
        { 5, { "reserve none", 'p', 0, 6, 0, 0, 0, 0, NULL, NULL, 0, 0 } },
        { 5, { "reserve too many", 'p', 0, 6, KV_RESERVE_MAX + 1, 0, 0, 0, NULL, NULL, 0, 0 } },
        { 5, { "reserve short value", 'p', 0, 6, 3, 0, 0, 0, NULL, NULL, -1, 0 } },
        { 5, { "release of nothing", 'p', 1, 6, 0, 0, 0, 0, NULL, NULL, 0, 0 } },
        { 6, { "second reservation", 'p', 0, 9, 3, 0, 0, 0, NULL, NULL, 0, 0 } },
        { 6, { "reserved level 7", 't', 0, 6, 3, 100, 5, 7, "c", "e", 0, 0 } },
        { 6, { "output above the range", 't', 0, 9, 3, 100, 5, 1, "c", "e", 0, 0 } },
        { 6, { "output below the range", 't', 0, 5, 3, 100, 5, 1, "c", "e", 0, 0 } },
        { 6, { "output newer than any flush", 't', 0, 6, 3, 100, 8, 1, "c", "e", 0, 0 } },
        { 6, { "release of another range", 'p', 1, 7, 0, 0, 0, 0, NULL, NULL, 0, 0 } },
        { 6, { "log in reserved numbers", 'l', 0, 7, 0, 0, 0, 0, NULL, NULL, 0, 0 } },
        { 7, { "overlap on the right", 't', 0, 7, 3, 100, 5, 1, "e", "f", 0, 0 } },
        { 7, { "overlap on the left", 't', 0, 7, 3, 100, 5, 1, "a", "c", 0, 0 } },
        { 7, { "inside", 't', 0, 7, 3, 100, 5, 1, "d", "d", 0, 0 } },
        { 7, { "around", 't', 0, 7, 3, 100, 5, 1, "a", "z", 0, 0 } },
    };
    static const edit_t move[] = { DROP(6), TAB(6, 2, 5, "c", "e") };
    static const edit_t jump[] = { DROP(6), TAB(6, 3, 5, "c", "e") };
    static const edit_t stay[] = { DROP(6), TAB(6, 1, 5, "c", "e") };
    static const edit_t other_keys[] = { DROP(6), TAB(6, 2, 5, "c", "f") };
    static const edit_t other_seq[] = { DROP(6), TAB(6, 2, 4, "c", "e") };
    static const edit_t l0_old[] = { TAB(4, 0, 7, "b", "d") };
    static const edit_t l0_new[] = { TAB(4, 0, 8, "b", "d") };
    static const edit_t l0_wrong[] = { TAB(5, 0, 8, "b", "d") };
    static const edit_t snap[] = { { "state", 'S', 0, 20, 0, 0, 9, 0, NULL, NULL, 0, 1 }, LOG(8), LOG(12),
        TAB(3, 0, 6, "a", "z"), TAB(5, 0, 9, "a", "b"), TAB(9, 1, 2, "m", "n"), TAB(2, 1, 9, "a", "b"),
        RESERVE(15, 5) };
    static const edit_t log_twice[] = { { "", 'S', 0, 20, 0, 0, 9, 0, NULL, NULL, 0, 1 }, LOG(8), LOG(8) };
    static const edit_t state_over[] = { { "", 'S', 0, KV_NUM_MAX + 2, 0, 0, 9, 0, NULL, NULL, 0, 1 }, LOG(8), LOG(9) };
    static const edit_t l0_back[] = { { "", 'S', 0, 20, 0, 0, 9, 0, NULL, NULL, 0, 1 }, TAB(3, 0, 9, "a", "z"),
        TAB(5, 0, 6, "a", "b") };
    static const edit_t snap_bad[][2] = {
        { { "", 'S', 0, 20, 0, 0, 9, 0, NULL, NULL, 0, 1 }, TAB(20, 1, 9, "a", "b") },
        { { "", 'S', 0, 20, 0, 0, 9, 0, NULL, NULL, 0, 1 }, TAB(3, 1, 10, "a", "b") },
        { { "", 'S', 0, 20, 0, 0, 9, 0, NULL, NULL, 0, 1 }, LOG(20) },
        { { "", 'S', 0, 20, 0, 0, 9, 0, NULL, NULL, 0, 1 }, RESERVE(18, 3) },
        { { "", 'S', 0, 20, 0, 0, 9, 0, NULL, NULL, 0, 1 }, RETIRE(1) },
        { { "", 'S', 0, 20, 0, 0, 9, 0, NULL, NULL, 0, 1 }, DROP(1) },
        { LOG(1), { "", 'S', 0, 20, 0, 0, 9, 0, NULL, NULL, 0, 1 } },
    };
    kv_ver_t v, w;
    kv_batch_t b;
    size_t i;
    fk_case = "manifest rules";
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        int rc = batch_on(bad[i].after, &bad[i].e, 1);
        FK_CHECK(rc == KV_ECORRUPT, "%s: rc %d", bad[i].e.what, rc);
    }
    FK_CHECK(batch_on(7, move, 2) == KV_OK, "move down one level");
    FK_CHECK(batch_on(7, jump, 2) == KV_ECORRUPT, "move down two levels");
    FK_CHECK(batch_on(7, stay, 2) == KV_ECORRUPT, "move nowhere");
    FK_CHECK(batch_on(7, other_keys, 2) == KV_ECORRUPT, "move changing keys");
    FK_CHECK(batch_on(7, other_seq, 2) == KV_ECORRUPT, "move changing the sequence");
    FK_CHECK(batch_on(5, l0_old, 1) == KV_ECORRUPT, "a second table no newer than the first");
    FK_CHECK(batch_on(5, l0_new, 1) == KV_OK, "the next flush");
    FK_CHECK(batch_on(10, l0_old, 1) == KV_ECORRUPT, "a flush no newer than a table compacted away");
    FK_CHECK(batch_on(5, l0_wrong, 1) == KV_ECORRUPT, "a table of a log that is not the oldest");
    for (i = 0; i < sizeof snap_bad / sizeof snap_bad[0]; i++)
        FK_CHECK(batch_on(0, snap_bad[i], 2) == KV_ECORRUPT, "bad snapshot %zu", i);
    FK_CHECK(batch_on(0, l0_back, 3) == KV_ECORRUPT, "level 0 out of order in a snapshot");
    FK_CHECK(batch_on(0, log_twice, 3) == KV_ECORRUPT, "one log twice");
    FK_CHECK(batch_on(0, state_over, 3) == KV_ECORRUPT, "a file number over the limit");
    /* A snapshot is accepted, and a version written as one reads back the same. */
    FK_CHECK(batch_on(0, snap, sizeof snap / sizeof snap[0]) == KV_OK, "snapshot");
    memset(&v, 0, sizeof v);
    memset(&w, 0, sizeof w);
    kv_batch_init(&b);
    history_apply(&v, 8);
    FK_CHECK(kv_ver_snapshot(&v, &b) == KV_OK && kv_ver_apply(&w, b.p, b.len) == KV_OK && same_tables(&v, &w),
        "snapshot round trip");
    FK_CHECK(!w.ndead && !w.retired, "a snapshot names removed files");
    kv_batch_free(&b);
    kv_ver_free(&v);
    kv_ver_free(&w);
    /* The dead set is what the last removing batch removed, through later batches that remove nothing. */
    memset(&v, 0, sizeof v);
    history_apply(&v, 11);
    FK_CHECK(v.ndead == 1 && v.dead[0] == 1, "dead set %u", v.ndead);
    kv_ver_free(&v);
}

static void test_harness(void)
{
    static uint8_t in[1024];
    fk_rng_t r = { fk_seed };
    size_t i, iters = 2000u * (getenv("DYN_FUZZ_ITERS") ? (size_t)atoi(getenv("DYN_FUZZ_ITERS")) : 1);
    fk_case = "harness";
    for (i = 0; i < iters; i++) {
        size_t n = 4 + fk_size(&r, sizeof in - 4);
        fk_bytes(&r, in, n);
        LLVMFuzzerTestOneInput(in, n);
    }
}

static void test_snapshots_and_iter(const char* base)
{
    char dir[128];
    kv_store_opts_t o;
    kv_store_t* s = NULL;
    kv_snap_t *s0 = NULL, *s1 = NULL, *s2 = NULL;
    kv_batch_t b;
    kv_store_info_t info;
    kv_store_iter_t* it = NULL;
    kv_op_t op;
    const uint8_t* val = NULL;
    size_t vlen = 0;
    uint32_t i;
    int rc;
    fk_case = "snapshots_and_iter";
    snprintf(dir, sizeof dir, "%s/snaps", base);
    FK_CHECK(mkdir(dir, 0700) == 0, "mkdir snaps");
    memset(&o, 0, sizeof o);
    o.flush_bytes = 512;
    o.table_bytes = 256;
    o.level_bytes = 512;
    o.l0_trigger = 2;
    o.l0_stop = 6;
    o.cache_bytes = 8192;
    FK_CHECK(kv_store_open(dir, &o, &s) == KV_OK, "open");
    FK_CHECK(kv_store_snap(NULL, &s0) == KV_EINVAL, "snap null store");
    FK_CHECK(kv_store_snap(s, NULL) == KV_EINVAL, "snap null out");
    FK_CHECK(kv_store_snap(s, &s0) == KV_OK && kv_snap_seq(s0) == 0, "empty snap seq 0");
    kv_batch_init(&b);
    FK_CHECK(kv_batch_put(&b, "", 0, "empty", 5) == KV_OK, "put empty key");
    FK_CHECK(kv_batch_put(&b, "k1", 2, "v1", 2) == KV_OK, "put k1=v1");
    FK_CHECK(kv_batch_put(&b, "k2", 2, "a1", 2) == KV_OK, "put k2=a1");
    for (i = 0; i < 20; i++) {
        char kb[16], vb[40];
        int kn = snprintf(kb, sizeof kb, "p%02u", i);
        memset(vb, 'a' + (int)(i % 26), sizeof vb);
        FK_CHECK(kv_batch_put(&b, kb, (size_t)kn, vb, sizeof vb) == KV_OK, "put pad");
    }
    FK_CHECK(kv_store_write(s, &b, 0) == KV_OK, "write 1");
    FK_CHECK(kv_store_snap(s, &s1) == KV_OK && kv_snap_seq(s1) > 0, "snap 1");
    FK_CHECK(kv_store_flush(s) == KV_OK, "flush 1");

    kv_batch_clear(&b);
    FK_CHECK(kv_batch_put(&b, "k1", 2, "v2", 2) == KV_OK, "put k1=v2");
    FK_CHECK(kv_batch_del(&b, "k2", 2) == KV_OK, "del k2");
    FK_CHECK(kv_batch_put(&b, "k3", 2, "c2", 2) == KV_OK, "put k3=c2");
    FK_CHECK(kv_store_write(s, &b, 0) == KV_OK, "write 2");
    FK_CHECK(kv_store_snap(s, &s2) == KV_OK && kv_snap_seq(s2) > kv_snap_seq(s1), "snap 2");
    FK_CHECK(kv_store_flush(s) == KV_OK, "flush 2");

    kv_batch_clear(&b);
    FK_CHECK(kv_batch_del(&b, "k1", 2) == KV_OK, "del k1");
    FK_CHECK(kv_batch_put(&b, "k2", 2, "a3", 2) == KV_OK, "put k2=a3");
    FK_CHECK(kv_store_write(s, &b, 0) == KV_OK, "write 3");
    FK_CHECK(kv_store_compact(s) == KV_OK, "compact with 3 snaps");

    kv_store_info(s, &info);
    FK_CHECK(info.snapshots == 3, "snapshots count %llu", (unsigned long long)info.snapshots);

    FK_CHECK(kv_store_get_at(s, "k1", 2, kv_snap_seq(s0), &val, &vlen) == KV_NOTFOUND, "s0 k1 absent");
    FK_CHECK(kv_store_get_at(s, "k1", 2, kv_snap_seq(s1), &val, &vlen) == KV_OK && vlen == 2 && !memcmp(val, "v1", 2),
        "s1 k1=v1 after compact");
    FK_CHECK(kv_store_get_at(s, "k1", 2, kv_snap_seq(s2), &val, &vlen) == KV_OK && vlen == 2 && !memcmp(val, "v2", 2),
        "s2 k1=v2 after compact");
    FK_CHECK(kv_store_get(s, "k1", 2, &val, &vlen) == KV_NOTFOUND, "live k1 deleted");
    FK_CHECK(kv_store_get_at(s, "k2", 2, kv_snap_seq(s1), &val, &vlen) == KV_OK && vlen == 2 && !memcmp(val, "a1", 2),
        "s1 k2=a1");
    FK_CHECK(kv_store_get_at(s, "k2", 2, kv_snap_seq(s2), &val, &vlen) == KV_NOTFOUND, "s2 k2 deleted");
    FK_CHECK(kv_store_get(s, "k2", 2, &val, &vlen) == KV_OK && vlen == 2 && !memcmp(val, "a3", 2), "live k2=a3");

    FK_CHECK(kv_store_iter_new(NULL, UINT64_MAX, NULL, 0, &it) == KV_EINVAL, "iter null store");
    FK_CHECK(kv_store_iter_new(s, UINT64_MAX, NULL, 1, &it) == KV_EINVAL, "iter null start nonzero");
    FK_CHECK(kv_store_iter_new(s, kv_snap_seq(s0), NULL, 0, &it) == KV_OK, "iter s0");
    FK_CHECK(kv_store_iter_next(it, &op) == KV_NOTFOUND, "iter s0 empty");
    kv_store_iter_free(it);

    FK_CHECK(kv_store_iter_new(s, kv_snap_seq(s1), "k", 1, &it) == KV_OK, "iter s1 from k");
    FK_CHECK(kv_store_iter_next(it, &op) == KV_OK && op.klen == 2 && !memcmp(op.key, "k1", 2) && !memcmp(op.val, "v1", 2),
        "iter s1 k1");
    FK_CHECK(kv_store_iter_next(it, &op) == KV_OK && op.klen == 2 && !memcmp(op.key, "k2", 2) && !memcmp(op.val, "a1", 2),
        "iter s1 k2");
    FK_CHECK(kv_store_iter_next(it, &op) == KV_OK && op.klen == 3 && !memcmp(op.key, "p00", 3), "iter s1 skips k3");
    kv_store_iter_free(it);

    FK_CHECK(kv_store_iter_new(s, UINT64_MAX, NULL, 0, &it) == KV_OK, "iter live from start");
    FK_CHECK(kv_store_iter_next(it, &op) == KV_OK && op.klen == 0 && op.vlen == 5 && !memcmp(op.val, "empty", 5),
        "iter live empty key");
    FK_CHECK(kv_store_iter_next(it, &op) == KV_OK && op.klen == 2 && !memcmp(op.key, "k2", 2) && !memcmp(op.val, "a3", 2),
        "iter live skips deleted k1");
    FK_CHECK(kv_store_iter_next(it, &op) == KV_OK && op.klen == 2 && !memcmp(op.key, "k3", 2) && !memcmp(op.val, "c2", 2),
        "iter live k3");
    kv_store_iter_free(it);

    kv_store_unsnap(s, s0);
    kv_store_unsnap(s, s1);
    FK_CHECK(kv_store_compact(s) == KV_OK, "compact after unsnap s0,s1");
    FK_CHECK(kv_store_get_at(s, "k1", 2, kv_snap_seq(s2), &val, &vlen) == KV_OK && vlen == 2 && !memcmp(val, "v2", 2),
        "s2 k1=v2 still intact");
    kv_store_unsnap(s, s2);
    FK_CHECK(kv_store_compact(s) == KV_OK, "compact after unsnap s2");
    kv_store_info(s, &info);
    FK_CHECK(info.snapshots == 0, "snapshots back to 0");

    atomic_store(&oom_seen, 0);
    atomic_store(&oom_at, 0);
    rc = kv_store_snap(s, &s0);
    atomic_store(&oom_at, -1);
    FK_CHECK(rc == KV_ENOMEM && !s0, "snap oom");

    atomic_store(&oom_seen, 0);
    atomic_store(&oom_at, 0);
    rc = kv_store_iter_new(s, UINT64_MAX, NULL, 0, &it);
    atomic_store(&oom_at, -1);
    FK_CHECK(rc == KV_ENOMEM && !it, "iter oom");

    kv_batch_free(&b);
    FK_CHECK(kv_store_close(s) == KV_OK, "close snaps store");
    {
        DIR* d = opendir(dir);
        struct dirent* e;
        if (d) {
            while ((e = readdir(d)) != NULL) {
                if (e->d_name[0] == '.' && (!e->d_name[1] || (e->d_name[1] == '.' && !e->d_name[2])))
                    continue;
                char p[256];
                snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
                unlink(p);
            }
            closedir(d);
        }
        rmdir(dir);
    }
}

typedef struct {
    sim_t* sim;
    long pwrites;
    long syncs;
} count_ud_t;

static ptrdiff_t cnt_pwrite(void* ud, void* h, const void* buf, size_t n, uint64_t off)
{
    count_ud_t* c = (count_ud_t*)ud;
    c->pwrites++;
    return sim_pwrite(c->sim, h, buf, n, off);
}

static int cnt_sync(void* ud, void* h)
{
    count_ud_t* c = (count_ud_t*)ud;
    c->syncs++;
    return sim_sync(c->sim, h);
}

static void* cnt_open(void* ud, const char* path) { return sim_open(((count_ud_t*)ud)->sim, path); }
static int cnt_size(void* ud, void* h, uint64_t* out) { return sim_size(((count_ud_t*)ud)->sim, h, out); }
static ptrdiff_t cnt_pread(void* ud, void* h, void* buf, size_t n, uint64_t off)
{
    return sim_pread(((count_ud_t*)ud)->sim, h, buf, n, off);
}
static int cnt_truncate(void* ud, void* h, uint64_t len) { return sim_truncate(((count_ud_t*)ud)->sim, h, len); }
static void cnt_close(void* ud, void* h) { sim_close(((count_ud_t*)ud)->sim, h); }
static int cnt_sync_dir(void* ud, const char* path) { return sim_sync_dir(((count_ud_t*)ud)->sim, path); }
static void* cnt_open_read(void* ud, const char* path) { return sim_open_read(((count_ud_t*)ud)->sim, path); }
static int cnt_remove(void* ud, const char* path) { return sim_remove(((count_ud_t*)ud)->sim, path); }
static int cnt_rename(void* ud, const char* from, const char* to) { return sim_rename(((count_ud_t*)ud)->sim, from, to); }

static void test_group_commit_and_mmap(const char* root)
{
    sim_t sim;
    count_ud_t cud;
    kv_env_t cenv;
    kv_store_opts_t o;
    kv_store_t* s = NULL;
    kv_batch_t bs[8];
    const kv_batch_t* ptrs[8];
    int rcs[8];
    int i;
    char dir[128], sst_path[160];
    const uint8_t* val = NULL;
    size_t vlen = 0;

    sim_init(&sim, 0x5b01ULL);
    cud.sim = &sim;
    cud.pwrites = 0;
    cud.syncs = 0;
    cenv.ud = &cud;
    cenv.open = cnt_open;
    cenv.size = cnt_size;
    cenv.pread = cnt_pread;
    cenv.pwrite = cnt_pwrite;
    cenv.sync = cnt_sync;
    cenv.truncate = cnt_truncate;
    cenv.close = cnt_close;
    cenv.sync_dir = cnt_sync_dir;
    cenv.open_read = cnt_open_read;
    cenv.remove = cnt_remove;
    cenv.rename = cnt_rename;

    memset(&o, 0, sizeof o);
    o.env = &cenv;
    o.flush_bytes = 64u << 10;
    FK_CHECK(kv_store_open(DIR_, &o, &s) == KV_OK, "group commit open");
    for (i = 0; i < 8; i++) {
        char k[16], v[16];
        kv_batch_init(&bs[i]);
        snprintf(k, sizeof k, "gk%d", i);
        snprintf(v, sizeof v, "gv%d", i);
        FK_CHECK(kv_batch_put(&bs[i], k, strlen(k), v, strlen(v)) == KV_OK, "group batch put");
        ptrs[i] = &bs[i];
    }
    cud.pwrites = 0;
    cud.syncs = 0;
    FK_CHECK(kv_store_write_group(s, ptrs, 8, 1, rcs) == KV_OK, "group commit 8 batches");
    FK_CHECK(cud.pwrites == 1 && cud.syncs == 1, "coalesced into 1 pwrite + 1 sync");
    for (i = 0; i < 8; i++) {
        char k[16], v[16];
        snprintf(k, sizeof k, "gk%d", i);
        snprintf(v, sizeof v, "gv%d", i);
        FK_CHECK(rcs[i] == KV_OK, "group rc ok");
        FK_CHECK(kv_store_get(s, k, strlen(k), &val, &vlen) == KV_OK && vlen == strlen(v) && !memcmp(val, v, vlen),
            "group value present");
    }

    /* Inject sync failure on next group commit: all writers in group must receive KV_EIO. */
    sim.fail_at = sim.step + 1;
    FK_CHECK(kv_store_write_group(s, ptrs, 4, 1, rcs) == KV_EIO, "group commit sync error");
    for (i = 0; i < 4; i++)
        FK_CHECK(rcs[i] == KV_EIO, "every writer in failed group gets KV_EIO");
    FK_CHECK(kv_store_write_group(s, ptrs, 2, 1, rcs) == KV_EFAILED, "poisoned store returns KV_EFAILED");
    FK_CHECK(rcs[0] == KV_EFAILED && rcs[1] == KV_EFAILED, "poisoned rcs");
    (void)kv_store_close(s);
    for (i = 0; i < 8; i++)
        kv_batch_free(&bs[i]);
    sim_free(&sim);

    /* Real POSIX SSTable mmap + madvise + 256 KiB buffered writes + iterator refcount safety. */
    snprintf(dir, sizeof dir, "%s/mmap5b", root);
    FK_CHECK(mkdir(dir, 0700) == 0, "mkdir mmap5b");
    memset(&o, 0, sizeof o);
    o.flush_bytes = 64u << 10;
    o.cache_bytes = 0;
    o.l0_trigger = 2;
    FK_CHECK(kv_store_open(dir, &o, &s) == KV_OK, "open posix mmap store");
    {
        kv_batch_t b;
        uint8_t bigval[1024];
        kv_batch_init(&b);
        memset(bigval, 0x5a, sizeof bigval);
        for (i = 0; i < 320; i++) {
            char k[32];
            snprintf(k, sizeof k, "mk-%05d", i);
            bigval[0] = (uint8_t)(i & 0xff);
            bigval[1] = (uint8_t)((i >> 8) & 0xff);
            kv_batch_clear(&b);
            FK_CHECK(kv_batch_put(&b, k, strlen(k), bigval, sizeof bigval) == KV_OK, "posix put");
            FK_CHECK(kv_store_write(s, &b, 0) == KV_OK, "posix write");
        }
        kv_batch_free(&b);
    }
    FK_CHECK(kv_store_compact(s) == KV_OK, "posix compact >320 KiB");
    /* Point lookups (MADV_RANDOM), then full scan (MADV_SEQUENTIAL), then point lookup again. */
    for (i = 0; i < 320; i += 17) {
        char k[32];
        snprintf(k, sizeof k, "mk-%05d", i);
        FK_CHECK(kv_store_get(s, k, strlen(k), &val, &vlen) == KV_OK && vlen == 1024 && val[0] == (uint8_t)(i & 0xff)
                && val[1] == (uint8_t)((i >> 8) & 0xff),
            "posix mmap get");
    }
    {
        kv_store_iter_t* it = NULL;
        kv_op_t op;
        int seen = 0;
        FK_CHECK(kv_store_iter_new(s, UINT64_MAX, NULL, 0, &it) == KV_OK, "posix mmap iter");
        while (kv_store_iter_next(it, &op) == KV_OK)
            seen++;
        kv_store_iter_free(it);
        FK_CHECK(seen == 320, "posix mmap iter count");
    }
    FK_CHECK(kv_store_get(s, "mk-00042", 8, &val, &vlen) == KV_OK && vlen == 1024 && val[0] == 42,
        "posix mmap get after scan");
    FK_CHECK(kv_store_close(s) == KV_OK, "posix mmap close");

    /* Direct kv_sst_t refcount test: close kv_sst_t while iterator is still open, then iterate and free. */
    snprintf(sst_path, sizeof sst_path, "%s/direct.sst", dir);
    {
        kv_sstw_t* w = NULL;
        kv_sst_t* t = NULL;
        kv_sst_iter_t* it = NULL;
        kv_op_t op;
        uint64_t seq = 0;
        const uint8_t k1[] = "a", v1[] = "1", k2[] = "b", v2[] = "2";
        kv_op_t o1 = { KV_OP_PUT, k1, 1, v1, 1 };
        kv_op_t o2 = { KV_OP_PUT, k2, 1, v2, 1 };
        FK_CHECK(kv_sstw_open(NULL, sst_path, NULL, &w) == KV_OK, "direct sstw open");
        FK_CHECK(kv_sstw_add(w, &o1, 1) == KV_OK && kv_sstw_add(w, &o2, 2) == KV_OK, "direct sstw add");
        FK_CHECK(kv_sstw_finish(w) == KV_OK, "direct sstw finish");
        FK_CHECK(kv_sst_open(NULL, sst_path, &t) == KV_OK, "direct sst open mmap");
        FK_CHECK(kv_sst_iter_new(t, &it) == KV_OK, "direct sst iter new");
        kv_sst_close(t);
        FK_CHECK(kv_sst_iter_next(it, &op, &seq) == KV_OK && op.klen == 1 && op.key[0] == 'a', "iter lives after close 1");
        FK_CHECK(kv_sst_iter_next(it, &op, &seq) == KV_OK && op.klen == 1 && op.key[0] == 'b', "iter lives after close 2");
        FK_CHECK(kv_sst_iter_next(it, &op, &seq) == KV_NOTFOUND, "iter end after close");
        kv_sst_iter_free(it);
    }

    {
        DIR* d = opendir(dir);
        struct dirent* e;
        if (d) {
            while ((e = readdir(d)) != NULL) {
                if (e->d_name[0] == '.' && (!e->d_name[1] || (e->d_name[1] == '.' && !e->d_name[2])))
                    continue;
                char p[256];
                snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
                unlink(p);
            }
            closedir(d);
        }
        rmdir(dir);
    }
}

int main(void)
{
    char dir[64];
    fk_init("test_kv_store");
    snprintf(dir, sizeof dir, ".obj/kvstore.%d", (int)getpid());
    if (mkdir(dir, 0700) != 0) {
        printf("FAIL mkdir %s\n", dir);
        return 1;
    }
    test_compare();
    test_mem_filter();
    test_mem_filter_rate();
    test_args();
    test_manifest_rules();
    test_seeds();
    test_cache_readers();
    test_cache_pins_and_damage();
    test_damage();
    test_posix(dir);
    test_snapshots_and_iter(dir);
    test_group_commit_and_mmap(dir);
    test_frame_limit(dir);
    test_flush_in_flight();
    test_compaction_in_flight();
    test_stall_bounds();
    test_called_from_a_pool();
    test_drop();
    test_rewrite();
    test_differential();
    test_harness();
    test_crash();
    test_faults();
    test_oom();
    rmdir(dir);
    return fk_done("test_kv_store");
}
