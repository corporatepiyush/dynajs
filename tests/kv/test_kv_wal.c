/* dyna:kv K1: memtable + WAL against a history model, with simulated crashes, power loss, bit flips, faults and OOM. */
#include <signal.h>
#include <stdint.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../lib/dyn-fuzzkit.h"
#include "core/dyn-hash.h"

#undef malloc
#undef calloc
#undef realloc

#include "kv_sim.h"

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

static long oom_at = -1, oom_seen;

static int oom_hit(void)
{
    return oom_seen++ == oom_at;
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

#define LOG "w/kv.log"
#define NKEYS 12
#define MAXB 96
#define MAXOPS 5

static const struct {
    const char* p;
    size_t n;
} KEYS[NKEYS] = { { "", 0 }, { "a", 1 }, { "a\0", 2 }, { "a\0b", 3 }, { "ab", 2 }, { "b", 1 }, { "\xff", 1 },
    { "\xff\xff", 2 }, { "key-0001", 8 }, { "key-0002", 8 }, { "K", 1 }, { "zzzzzzzzzzzzzzzzzzzzzzzz", 24 } };

typedef struct {
    int type, key;
    uint32_t vlen, vseed;
} mop_t;

typedef struct {
    int n;
    mop_t op[MAXOPS];
} mbatch_t;

typedef struct {
    int n, acked, durable;
    uint32_t big;
    mbatch_t b[MAXB];
} hist_t;

static uint8_t vbuf[1 << 17];

static const uint8_t* val_of(const mop_t* o)
{
    uint32_t i;
    for (i = 0; i < o->vlen; i++)
        vbuf[i] = (uint8_t)(o->vseed + i * 31u + (i >> 8));
    return vbuf;
}

static uint64_t cum(const hist_t* h, int p)
{
    uint64_t s = 0;
    int i;
    for (i = 0; i < p; i++)
        s += (uint64_t)h->b[i].n;
    return s;
}

static void gen_batch(fk_rng_t* r, hist_t* h, kv_batch_t* out)
{
    mbatch_t* b = &h->b[h->n];
    int i;
    b->n = 1 + (int)fk_below(r, MAXOPS);
    kv_batch_clear(out);
    for (i = 0; i < b->n; i++) {
        mop_t* o = &b->op[i];
        uint32_t k = fk_below(r, 40);
        o->type = fk_chance(r, 25) ? KV_OP_DEL : KV_OP_PUT;
        o->key = (int)fk_below(r, NKEYS);
        o->vlen = k == 0 ? 0 : k == 1 && h->big ? fk_below(r, h->big) : fk_below(r, 40);
        o->vseed = (uint32_t)fk_next(r);
        if (o->type == KV_OP_DEL)
            o->vlen = 0;
    }
}

/* Encodes history batch i; 0 or the failing code. */
static int fill_batch(const hist_t* h, int i, kv_batch_t* out)
{
    const mbatch_t* b = &h->b[i];
    int j, rc = 0;
    kv_batch_clear(out);
    for (j = 0; !rc && j < b->n; j++) {
        const mop_t* o = &b->op[j];
        rc = o->type == KV_OP_PUT ? kv_batch_put(out, KEYS[o->key].p, KEYS[o->key].n, val_of(o), o->vlen)
                                  : kv_batch_del(out, KEYS[o->key].p, KEYS[o->key].n);
    }
    return rc;
}

static void check_order(const kv_db_t* db, uint64_t want)
{
    const kv_node_t* n;
    kv_op_t prev, op;
    uint64_t pseq = 0, seq, count = 0;
    memset(&prev, 0, sizeof prev);
    for (n = kv_mem_first(kv_db_mem(db)); n; n = kv_node_next(kv_db_mem(db), n)) {
        kv_node_read(n, &op, &seq);
        if (count) {
            size_t min = prev.klen < op.klen ? prev.klen : op.klen;
            int c = min ? memcmp(prev.key, op.key, min) : 0;
            if (!c)
                c = (prev.klen > op.klen) - (prev.klen < op.klen);
            FK_CHECK(c < 0 || (!c && pseq > seq), "memtable order broken at seq %llu", (unsigned long long)seq);
        }
        prev = op;
        pseq = seq;
        count++;
    }
    FK_CHECK(count == want, "memtable holds %llu entries, want %llu", (unsigned long long)count,
        (unsigned long long)want);
}

/* The db must equal the first p batches for one p in [lo, hi]; returns p or -1. */
static int check_db(const kv_db_t* db, const hist_t* h, int lo, int hi)
{
    uint64_t seq = kv_db_last_seq(db);
    int p, k, i, j;
    for (p = lo; p <= hi && cum(h, p) != seq; p++)
        ;
    if (p > hi) {
        FK_CHECK(0, "last_seq %llu is no batch boundary in [%d,%d] (%llu..%llu)", (unsigned long long)seq, lo, hi,
            (unsigned long long)cum(h, lo), (unsigned long long)cum(h, hi));
        return -1;
    }
    for (k = 0; k < NKEYS; k++) {
        const mop_t* last = NULL;
        const uint8_t* v = NULL;
        size_t vn = 0;
        int rc;
        for (i = 0; i < p; i++)
            for (j = 0; j < h->b[i].n; j++)
                if (h->b[i].op[j].key == k)
                    last = &h->b[i].op[j];
        rc = kv_db_get(db, KEYS[k].p, KEYS[k].n, &v, &vn);
        if (!last || last->type == KV_OP_DEL)
            FK_CHECK(rc == KV_NOTFOUND, "key %d: rc %d, want not found (p %d)", k, rc, p);
        else
            FK_CHECK(rc == KV_OK && vn == last->vlen && (!vn || !memcmp(v, val_of(last), vn)),
                "key %d: rc %d len %zu want %u (p %d)", k, rc, vn, last->vlen, p);
    }
    check_order(db, seq);
    return p;
}

static int open_sim(sim_t* s, kv_db_t** db, kv_recovery_t* info)
{
    kv_opts_t o = { &s->env, 0x1122334455667788ULL };
    return kv_db_open(LOG, &o, db, info);
}

/* Random writes, group commits, syncs and reopens until done or the first failure; tracks acked and durable. */
static int workload(sim_t* s, hist_t* h, uint64_t seed, int steps)
{
    fk_rng_t r = { seed };
    kv_db_t* db = NULL;
    kv_batch_t b;
    int i, j, rc;
    kv_batch_init(&b);
    h->n = h->acked = h->durable = 0;
    rc = open_sim(s, &db, NULL);
    for (i = 0; rc == KV_OK && i < steps && h->n + 4 < MAXB; i++) {
        uint32_t c = fk_below(&r, 10);
        int sync = fk_chance(&r, 45), group = c < 5 ? 1 : c < 8 ? 2 + (int)fk_below(&r, 2) : 0;
        if (group) {
            for (j = 0; rc == KV_OK && j < group; j++) {
                gen_batch(&r, h, &b);
                rc = fill_batch(h, h->n, &b);
                if (rc == KV_OK)
                    rc = group == 1 ? kv_db_write(db, &b, sync) : kv_db_stage(db, &b);
                if (rc != KV_ENOMEM)
                    h->n++;
            }
            if (rc == KV_OK && group > 1) {
                FK_CHECK(kv_db_last_seq(db) == cum(h, h->acked), "staged batches visible before commit");
                rc = kv_db_commit(db, sync);
            }
            if (rc == KV_OK) {
                h->acked = h->n;
                if (sync)
                    h->durable = h->acked;
            }
        } else if (c == 8) {
            rc = kv_db_sync(db);
            if (rc == KV_OK)
                h->durable = h->acked;
        } else {
            rc = kv_db_close(db);
            db = NULL;
            if (rc == KV_OK) {
                h->durable = h->acked;
                rc = open_sim(s, &db, NULL);
                if (rc == KV_OK)
                    check_db(db, h, h->acked, h->acked);
            }
        }
    }
    if (db && rc == KV_OK)
        check_db(db, h, h->acked, h->acked);
    if (db) {
        int crc = kv_db_close(db);
        if (rc == KV_OK)
            rc = crc;
        if (crc == KV_OK)
            h->durable = h->acked;
    }
    kv_batch_free(&b);
    return rc;
}

/* Drops the handle as a dead process would. */
static void abandon(sim_t* s, kv_db_t* db)
{
    s->dead = 1;
    kv_db_close(db);
    s->dead = 0;
}

/* Recover, add one synced batch, lose power at once: exactly the recovered prefix plus that batch must be there. */
static void after_recovery(sim_t* s, const hist_t* h0, int lo, int hi)
{
    static hist_t h;
    fk_rng_t r = { 99 };
    kv_db_t* db = NULL;
    kv_batch_t b;
    int p, rc;
    kv_batch_init(&b);
    rc = open_sim(s, &db, NULL);
    FK_CHECK(rc == KV_OK, "recovery failed rc %d (bounds %d..%d)", rc, lo, hi);
    if (rc != KV_OK)
        return;
    h = *h0;
    p = check_db(db, &h, lo, hi);
    if (p >= 0) {
        h.n = p;
        gen_batch(&r, &h, &b);
        fill_batch(&h, h.n, &b);
        h.n++;
        FK_CHECK(kv_db_write(db, &b, 1) == KV_OK, "write after recovery");
        abandon(s, db);
        sim_reboot(s, SIM_LOSE_ALL);
        db = NULL;
        rc = open_sim(s, &db, NULL);
        FK_CHECK(rc == KV_OK, "second recovery failed rc %d", rc);
        if (rc == KV_OK)
            check_db(db, &h, h.n, h.n);
    }
    if (db)
        FK_CHECK(kv_db_close(db) == KV_OK, "close after recovery");
    kv_batch_free(&b);
}

static const int MODES[] = { SIM_KILL, SIM_LOSE_ALL, SIM_KEEP_ALL, SIM_LAST_ONLY, SIM_RANDOM, SIM_RANDOM,
    SIM_RANDOM };

/* Kill the process or cut power during every single environment call of a workload, also during recovery. */
static void crash_sweep(uint64_t seed, int steps, uint32_t big)
{
    static hist_t h;
    static sim_t s, c, c2;
    long total, k, j;
    size_t m;
    h.big = big;
    sim_init(&s, seed);
    FK_CHECK(workload(&s, &h, seed, steps) == KV_OK, "clean workload");
    total = s.step;
    sim_free(&s);
    for (k = 0; k < total; k++) {
        sim_init(&s, seed + (uint64_t)k);
        s.crash_at = k;
        workload(&s, &h, seed, steps);
        for (m = 0; m < sizeof MODES / sizeof *MODES; m++) {
            int lo = MODES[m] == SIM_KILL ? h.acked : h.durable;
            sim_clone(&c, &s);
            c.rng.s = seed ^ ((uint64_t)k << 16) ^ m;
            { static char tag[64]; snprintf(tag, sizeof tag, "crash k=%ld/%ld mode %d", k, total, MODES[m]); fk_case = tag; }
            sim_reboot(&c, MODES[m]);
            after_recovery(&c, &h, lo, h.n);
            sim_free(&c);
        }
        if (k % 7 == 0) {
            int mode = MODES[(k / 7) % 7], lo = mode == SIM_KILL ? h.acked : h.durable;
            for (j = 0; j < 12; j++) {
                kv_db_t* db = NULL;
                int rc;
                sim_clone(&c, &s);
                sim_reboot(&c, mode);
                c.crash_at = c.step + j;
                rc = open_sim(&c, &db, NULL);
                if (rc == KV_OK)
                    abandon(&c, db);
                for (m = 0; m < 3; m++) {
                    sim_clone(&c2, &c);
                    c2.rng.s = (uint64_t)(k * 131 + j * 7) + m;
                    sim_reboot(&c2, mode == SIM_KILL && m == 0 ? SIM_KILL : (int)(m == 0 ? SIM_LOSE_ALL : SIM_RANDOM));
                    { static char tag[64]; snprintf(tag, sizeof tag, "nested k=%ld j=%ld mode %d m %d", k, j, mode, (int)m); fk_case = tag; }
                    after_recovery(&c2, &h, rc == KV_OK || (mode == SIM_KILL && m == 0) ? lo : h.durable, h.n);
                    sim_free(&c2);
                }
                sim_free(&c);
                if (rc == KV_OK)
                    break;
            }
        }
        sim_free(&s);
    }
}

/* One environment call fails: the call reports it, the writer stays poisoned, nothing acked is lost. */
static void fault_sweep(uint64_t seed, int steps)
{
    static hist_t h;
    static sim_t s, c;
    long total, k;
    h.big = 3000;
    sim_init(&s, seed);
    FK_CHECK(workload(&s, &h, seed, steps) == KV_OK, "clean workload");
    total = s.step;
    sim_free(&s);
    for (k = 0; k < total; k++) {
        int rc, m;
        sim_init(&s, seed + (uint64_t)k);
        s.fail_at = k;
        rc = workload(&s, &h, seed, steps);
        FK_CHECK(s.injected == 1 && (rc == KV_EIO || rc == KV_ENOMEM), "fault %ld: rc %d", k, rc);
        for (m = 0; m < 3; m++) {
            int mode = m == 0 ? SIM_KILL : m == 1 ? SIM_LOSE_ALL : SIM_RANDOM;
            sim_clone(&c, &s);
            sim_reboot(&c, mode);
            after_recovery(&c, &h, mode == SIM_KILL ? h.acked : h.durable, h.n);
            sim_free(&c);
        }
        sim_free(&s);
    }
}

static void test_poison(void)
{
    static sim_t s;
    kv_db_t* db = NULL;
    kv_batch_t b;
    const uint8_t* v;
    size_t vn;
    fk_case = "poison";
    sim_init(&s, 1);
    kv_batch_init(&b);
    kv_batch_put(&b, "a", 1, "1", 1);
    FK_CHECK(open_sim(&s, &db, NULL) == KV_OK, "open");
    FK_CHECK(kv_db_write(db, &b, 1) == KV_OK, "write");
    s.fail_at = s.step + 1;
    kv_batch_clear(&b);
    kv_batch_put(&b, "b", 1, "2", 1);
    FK_CHECK(kv_db_write(db, &b, 1) == KV_EIO, "failed sync is reported");
    FK_CHECK(kv_db_get(db, "b", 1, &v, &vn) == KV_NOTFOUND && kv_db_last_seq(db) == 1, "unacked batch is invisible");
    FK_CHECK(kv_db_write(db, &b, 0) == KV_EFAILED, "stage after failure");
    FK_CHECK(kv_db_commit(db, 1) == KV_EFAILED, "commit after failure");
    FK_CHECK(kv_db_sync(db) == KV_EFAILED, "sync is never retried");
    FK_CHECK(kv_db_get(db, "a", 1, &v, &vn) == KV_OK && vn == 1 && *v == '1', "reads still work");
    FK_CHECK(kv_db_close(db) == KV_EFAILED, "close reports the failure");
    kv_batch_free(&b);
    sim_free(&s);
}

typedef struct {
    size_t off, len;
    uint64_t durable;
    int batches_before;
} frame_t;

static uint64_t le64(const uint8_t* p)
{
    uint64_t v = 0;
    int i;
    for (i = 7; i >= 0; i--)
        v = v << 8 | p[i];
    return v;
}

static int parse_frames(const sim_buf_t* img, frame_t* f, int max)
{
    size_t off = 24;
    int n = 0, batches = 0;
    while (off < img->len && n < max) {
        size_t len = (size_t)(le64(img->p + off + 4) & 0xffffffffu);
        f[n].off = off;
        f[n].len = len;
        f[n].durable = le64(img->p + off + 16);
        f[n].batches_before = batches;
        batches += len != 0;
        off += 28 + len;
        n++;
    }
    FK_CHECK(off == img->len, "test frame parser disagrees with the writer");
    return n;
}

static void build_log(sim_t* s, hist_t* h, int close_it, uint64_t seed)
{
    fk_rng_t r = { seed };
    kv_db_t* db = NULL;
    kv_batch_t b;
    int i;
    kv_batch_init(&b);
    h->n = 0;
    h->big = 0;
    FK_CHECK(open_sim(s, &db, NULL) == KV_OK, "open");
    for (i = 0; i < 7; i++) {
        gen_batch(&r, h, &b);
        h->b[h->n].n = 1 + i % 2;
        fill_batch(h, h->n, &b);
        h->n++;
        FK_CHECK(kv_db_write(db, &b, i == 1 || i == 4) == KV_OK, "write");
    }
    if (close_it)
        FK_CHECK(kv_db_close(db) == KV_OK, "close");
    else
        abandon(s, db);
    kv_batch_free(&b);
}

/* Every single-bit flip: corrupt when a later intact frame vouches for the damaged one, else a clean prefix. */
static void flip_sweep(int close_it)
{
    static hist_t h;
    static sim_t s, c;
    static uint8_t img[1 << 14];
    frame_t f[32];
    size_t n, i;
    int nf, bit, corrupt_seen = 0, prefix_seen = 0;
    fk_case = close_it ? "flips-closed" : "flips-open";
    sim_init(&s, 7);
    build_log(&s, &h, close_it, 5);
    n = s.f[0].cur.len;
    FK_CHECK(n < sizeof img, "log too large for the flip sweep");
    nf = parse_frames(&s.f[0].cur, f, 32);
    FK_CHECK(nf == 7 + close_it, "frames %d", nf);
    {
        /* The watermarks the writer must have stamped: syncs after the 2nd and 5th write, then at close. */
        static const int synced_to[7] = { 0, 0, 2, 2, 2, 5, 5 };
        for (bit = 0; bit < 7; bit++)
            FK_CHECK(f[bit].durable == f[synced_to[bit]].off, "frame %d durable %llu", bit,
                (unsigned long long)f[bit].durable);
        FK_CHECK(!close_it || f[7].durable == f[7].off, "marker durable");
    }
    for (i = 0; i < n; i++)
        for (bit = 0; bit < 8; bit++) {
            kv_db_t* db = NULL;
            kv_recovery_t info;
            int x, g, want = 0, rc;
            memcpy(img, s.f[0].cur.p, n);
            img[i] ^= (uint8_t)(1u << bit);
            for (x = nf - 1; x > 0 && f[x].off > i; x--)
                ;
            for (g = x + 1; g < nf; g++)
                want |= f[g].durable > f[x].off;
            want |= i < 24;
            sim_init(&c, 1);
            sim_load(&c, LOG, img, n);
            rc = open_sim(&c, &db, &info);
            if (want) {
                corrupt_seen += i >= 24;
                FK_CHECK(rc == KV_ECORRUPT, "byte %zu bit %d: rc %d, want corrupt", i, bit, rc);
                FK_CHECK(c.f[0].cur.len == n && !memcmp(c.f[0].cur.p, img, n), "corrupt log was modified");
            } else {
                prefix_seen++;
                FK_CHECK(rc == KV_OK, "byte %zu bit %d: rc %d, want a prefix", i, bit, rc);
                if (rc == KV_OK) {
                    check_db(db, &h, f[x].batches_before, f[x].batches_before);
                    FK_CHECK(info.dropped == n - f[x].off, "dropped %llu", (unsigned long long)info.dropped);
                }
            }
            if (rc == KV_OK)
                abandon(&c, db);
            sim_free(&c);
        }
    FK_CHECK(corrupt_seen > 100 && prefix_seen > 100, "sweep is one sided: %d corrupt, %d prefix", corrupt_seen,
        prefix_seen);
    fk_case = close_it ? "cuts-closed" : "cuts-open";
    for (i = 0; i <= n; i++) {
        kv_db_t* db = NULL;
        int x, p = 0, rc;
        for (x = 0; x < nf; x++)
            if (f[x].off + 28 + f[x].len <= i)
                p = f[x].batches_before + (f[x].len != 0);
        sim_init(&c, 1);
        sim_load(&c, LOG, s.f[0].cur.p, i);
        rc = open_sim(&c, &db, NULL);
        FK_CHECK(rc == KV_OK, "cut at %zu: rc %d", i, rc);
        if (rc == KV_OK) {
            check_db(db, &h, p, p);
            abandon(&c, db);
        }
        sim_free(&c);
    }
    sim_free(&s);
}

static void expect_open(const uint8_t* p, size_t n, int want, const char* what)
{
    static sim_t c;
    kv_db_t* db = NULL;
    int rc;
    sim_init(&c, 1);
    sim_load(&c, LOG, p, n);
    rc = open_sim(&c, &db, NULL);
    FK_CHECK(rc == want, "%s: rc %d want %d", what, rc, want);
    if (rc == KV_OK)
        abandon(&c, db);
    else
        FK_CHECK(c.f[0].cur.len == n && !memcmp(c.f[0].cur.p, p, n), "%s: foreign file modified", what);
    sim_free(&c);
}

static void seal(uint8_t* img, size_t off, uint32_t len)
{
    uint8_t s[16];
    uint32_t crc;
    int i;
    for (i = 0; i < 8; i++) {
        s[i] = img[8 + i];
        s[8 + i] = (uint8_t)((uint64_t)off >> (8 * i));
    }
    crc = dyn_crc32c(img + off + 28, len);
    for (i = 0; i < 4; i++) {
        img[off + 4 + i] = (uint8_t)(len >> (8 * i));
        img[off + 24 + i] = (uint8_t)(crc >> (8 * i));
    }
    crc = dyn_crc32c_update(dyn_crc32c_update(0, s, 16), img + off + 4, 24);
    for (i = 0; i < 4; i++)
        img[off + i] = (uint8_t)(crc >> (8 * i));
}

/* Frames with valid checksums and invalid meaning are corruption, not a torn tail. */
static void test_hostile_frames(void)
{
    static hist_t h;
    static sim_t s;
    static uint8_t img[1 << 12], m[1 << 12];
    frame_t f[32];
    size_t n, o;
    uint32_t len;
    int i;
    static const char junk[40] = "hello, I am not a log file at all.....";
    fk_case = "hostile-frames";
    expect_open((const uint8_t*)junk, 10, KV_ECORRUPT, "short foreign file");
    expect_open((const uint8_t*)junk, 40, KV_ECORRUPT, "long foreign file");
    sim_init(&s, 3);
    build_log(&s, &h, 0, 9);
    n = s.f[0].cur.len;
    memcpy(img, s.f[0].cur.p, n);
    sim_free(&s);
    parse_frames(&(sim_buf_t){ img, n, n }, f, 32);
    o = f[2].off;
    len = (uint32_t)f[2].len;
    for (i = 0; i < 8; i++) {
        memcpy(m, img, n);
        switch (i) {
        case 0:
            m[o + 8] ^= 1;
            break;
        case 1:
            memset(m + o + 8, 0, 8);
            break;
        case 2:
            m[o + 16] = (uint8_t)(o + 1);
            m[o + 17] = (uint8_t)((o + 1) >> 8);
            break;
        case 3:
            m[o + 16] = 3;
            m[o + 17] = 0;
            break;
        case 4:
            m[o + 28] += 1;
            break;
        case 5:
            memset(m + o + 28, 0, 4);
            break;
        case 6:
            m[o + 32] = 9;
            break;
        default:
            m[o + 33] = 0xff;
            m[o + 34] = 0xff;
            break;
        }
        seal(m, o, len);
        expect_open(m, n, KV_ECORRUPT, "sealed but invalid frame");
    }
    memcpy(m, img, n);
    seal(m, o, len);
    FK_CHECK(!memcmp(m, img, n), "the test's sealer disagrees with the writer");
}

/* A value holding frames of another log with the same salt must not count as evidence after a torn write. */
static void test_embedded_frames(void)
{
    static sim_t a, other;
    static uint8_t inner[8192], big[600];
    kv_db_t* db = NULL;
    kv_batch_t b;
    size_t inner_n, mark;
    int i;
    fk_case = "embedded";
    kv_batch_init(&b);
    memset(big, 'x', sizeof big);
    sim_init(&other, 1);
    FK_CHECK(open_sim(&other, &db, NULL) == KV_OK, "open");
    for (i = 0; i < 8; i++) {
        kv_batch_clear(&b);
        kv_batch_put(&b, "k", 1, big, sizeof big);
        kv_db_write(db, &b, 1);
    }
    abandon(&other, db);
    inner_n = other.f[0].cur.len;
    FK_CHECK(inner_n < sizeof inner, "inner log too large");
    memcpy(inner, other.f[0].cur.p, inner_n);
    sim_free(&other);
    sim_init(&a, 1);
    FK_CHECK(open_sim(&a, &db, NULL) == KV_OK, "open");
    kv_batch_clear(&b);
    kv_batch_put(&b, "k", 1, "v", 1);
    kv_db_write(db, &b, 1);
    mark = a.f[0].cur.len;
    kv_batch_clear(&b);
    kv_batch_put(&b, "v", 1, inner, inner_n);
    kv_db_write(db, &b, 0);
    abandon(&a, db);
    a.f[0].cur.len -= 1;
    db = NULL;
    {
        kv_recovery_t info;
        size_t cut = a.f[0].cur.len;
        int rc = open_sim(&a, &db, &info);
        FK_CHECK(rc == KV_OK, "torn batch with embedded frames: rc %d", rc);
        if (rc == KV_OK) {
            FK_CHECK(info.batches == 1 && info.dropped == cut - mark, "recovered %llu",
                (unsigned long long)info.batches);
            abandon(&a, db);
        }
    }
    kv_batch_free(&b);
    sim_free(&a);
}

/* Truncated and damaged op lists in exact-size buffers: every op handed out lies inside the list. */
static void test_decoder(void)
{
    fk_rng_t r = fk_stream("decoder");
    static uint8_t val[300];
    unsigned i, n = 4000 * (unsigned)fk_env("DYN_FUZZ_ITERS", 1);
    kv_batch_t b;
    kv_batch_init(&b);
    kv_batch_put(&b, "key", 3, val, 40);
    kv_batch_del(&b, "a\0b", 3);
    kv_batch_put(&b, "", 0, val, 0);
    kv_batch_put(&b, val, 200, val, 2);
    for (i = 0; i < n; i++) {
        size_t len = i <= b.len ? i : fk_below(&r, (uint32_t)b.len + 1), at = 0;
        uint8_t* p = (uint8_t*)malloc(len ? len : 1);
        kv_op_t op;
        int rc;
        if (!p)
            abort();
        memcpy(p, b.p, len);
        if (i > b.len)
            fk_mutate(&r, p, len, 1 + fk_below(&r, 3));
        while ((rc = kv_batch_next(p, len, &at, &op)) == 1)
            FK_CHECK(at <= len && op.key + op.klen == op.val && op.val + op.vlen == p + at, "op outside the list (cut %zu)", len);
        FK_CHECK(rc == -1 || at == len, "end before the list end");
        free(p);
    }
    kv_batch_free(&b);
}

static void test_oom(void)
{
    static hist_t h;
    static sim_t s;
    long k;
    int reached = 1, enomem = 0;
    fk_case = "oom";
    h.big = 30000;
    for (k = 0; reached && k < 4000; k++) {
        int rc;
        kv_db_t* db = NULL;
        sim_init(&s, 4);
        oom_seen = 0;
        oom_at = k;
        rc = workload(&s, &h, 12345, 30);
        reached = oom_seen > k;
        oom_at = -1;
        FK_CHECK(rc == KV_OK || rc == KV_ENOMEM, "alloc %ld: rc %d", k, rc);
        enomem += rc == KV_ENOMEM;
        sim_reboot(&s, SIM_KILL);
        rc = open_sim(&s, &db, NULL);
        FK_CHECK(rc == KV_OK, "reopen after alloc %ld: rc %d", k, rc);
        if (rc == KV_OK) {
            check_db(db, &h, h.acked, h.n);
            kv_db_close(db);
        }
        sim_free(&s);
    }
    FK_CHECK(!reached && enomem > 30, "oom sweep: %ld sites, %d reported", k, enomem);
}

/* A batch refused for memory leaves the queue and the memtable as they were, and the db stays usable. */
static void test_oom_stage(void)
{
    static sim_t s;
    static uint8_t big[20000];
    long k;
    int reached = 1, refused = 0;
    fk_case = "oom-stage";
    for (k = 0; reached && k < 100; k++) {
        kv_db_t* db = NULL;
        kv_batch_t b1, b2;
        const uint8_t* v;
        size_t vn, bytes;
        int rc, i;
        sim_init(&s, 4);
        kv_batch_init(&b1);
        kv_batch_init(&b2);
        kv_batch_put(&b1, "one", 3, "1", 1);
        for (i = 0; i < 6; i++)
            kv_batch_put(&b2, KEYS[i + 1].p, KEYS[i + 1].n, big, i & 1 ? sizeof big : 900);
        FK_CHECK(open_sim(&s, &db, NULL) == KV_OK, "open");
        FK_CHECK(kv_db_stage(db, &b1) == KV_OK, "first stage");
        bytes = kv_mem_bytes(kv_db_mem(db));
        oom_seen = 0;
        oom_at = k;
        rc = kv_db_stage(db, &b2);
        reached = oom_seen > k;
        oom_at = -1;
        if (rc == KV_ENOMEM) {
            refused++;
            FK_CHECK(kv_mem_bytes(kv_db_mem(db)) == bytes, "arena not rewound: %zu vs %zu",
                kv_mem_bytes(kv_db_mem(db)), bytes);
        } else {
            FK_CHECK(rc == KV_OK, "stage rc %d", rc);
        }
        FK_CHECK(kv_db_commit(db, 1) == KV_OK, "commit after a refused stage");
        FK_CHECK(kv_db_last_seq(db) == (rc == KV_OK ? 7u : 1u), "seq %llu", (unsigned long long)kv_db_last_seq(db));
        FK_CHECK(kv_db_write(db, &b1, 1) == KV_OK, "write after a refused stage");
        abandon(&s, db);
        sim_reboot(&s, SIM_LOSE_ALL);
        db = NULL;
        rc = open_sim(&s, &db, NULL);
        FK_CHECK(rc == KV_OK, "reopen rc %d", rc);
        if (rc == KV_OK) {
            FK_CHECK(kv_db_get(db, "one", 3, &v, &vn) == KV_OK && vn == 1, "first batch lost");
            kv_db_close(db);
        }
        kv_batch_free(&b1);
        kv_batch_free(&b2);
        sim_free(&s);
    }
    FK_CHECK(!reached && refused >= 3, "stage oom sweep: %ld sites, %d refused", k, refused);
    fk_case = "oom-batch";
    {
        kv_batch_t b;
        kv_batch_init(&b);
        kv_batch_put(&b, "a", 1, "b", 1);
        oom_seen = 0;
        oom_at = 0;
        FK_CHECK(kv_batch_put(&b, "c", 1, big, sizeof big) == KV_ENOMEM && b.count == 1 && b.len == 9,
            "batch changed by a failed put");
        oom_at = -1;
        kv_batch_free(&b);
    }
}

/* Random ops with short reads and writes and EINTR, several reopens, against the history model. */
static void test_differential(void)
{
    static hist_t h;
    static sim_t s;
    unsigned i, n = 60 * (unsigned)fk_env("DYN_FUZZ_ITERS", 1);
    fk_case = "differential";
    for (i = 0; i < n; i++) {
        int rc;
        sim_init(&s, fk_seed + i);
        s.chaos = i & 1;
        h.big = i % 5 == 0 ? 100000 : 2000;
        rc = workload(&s, &h, fk_seed + i, 40);
        FK_CHECK(rc == KV_OK, "case %u rc %d", i, rc);
        sim_free(&s);
    }
}

/* A hand-damaged batch struct is refused and leaves nothing in the queue or the log. */
static void test_bad_batch(void)
{
    static sim_t s;
    kv_db_t* db = NULL;
    kv_batch_t b;
    const uint8_t* v;
    size_t vn, bytes;
    int i;
    fk_case = "bad-batch";
    sim_init(&s, 1);
    kv_batch_init(&b);
    kv_batch_put(&b, "a", 1, "1", 1);
    kv_batch_put(&b, "b", 1, "2", 1);
    FK_CHECK(open_sim(&s, &db, NULL) == KV_OK, "open");
    bytes = kv_mem_bytes(kv_db_mem(db));
    for (i = 0; i < 4; i++) {
        kv_batch_t bad = b;
        bad.count = i == 0 ? 1 : i == 1 ? 3 : 2;
        bad.len -= i == 2 ? 1 : 0;
        if (i == 3)
            bad.len = 0;
        FK_CHECK(kv_db_stage(db, &bad) == KV_EINVAL, "inconsistent batch %d accepted", i);
        FK_CHECK(kv_mem_bytes(kv_db_mem(db)) <= bytes + 4096 + 64 * sizeof(void*), "arena kept");
    }
    FK_CHECK(kv_db_write(db, &b, 1) == KV_OK && kv_db_last_seq(db) == 2, "good batch after bad ones");
    FK_CHECK(kv_db_close(db) == KV_OK, "close");
    db = NULL;
    FK_CHECK(open_sim(&s, &db, NULL) == KV_OK, "a refused batch reached the log");
    if (db) {
        FK_CHECK(kv_db_get(db, "b", 1, &v, &vn) == KV_OK && vn == 1, "value");
        kv_db_close(db);
    }
    kv_batch_free(&b);
    sim_free(&s);
}

static void test_limits(const char* dir)
{
    char path[512];
    kv_db_t* db = NULL;
    kv_batch_t b;
    uint8_t* big = (uint8_t*)malloc((size_t)KV_VAL_MAX + 1);
    uint8_t* key = (uint8_t*)malloc((size_t)KV_KEY_MAX + 1);
    const uint8_t* v = NULL;
    size_t vn = 0, last;
    fk_case = "limits";
    if (!big || !key)
        abort();
    memset(big, 7, (size_t)KV_VAL_MAX + 1);
    memset(key, 'k', (size_t)KV_KEY_MAX + 1);
    snprintf(path, sizeof path, "%s/limits.log", dir);
    kv_batch_init(&b);
    FK_CHECK(kv_batch_put(&b, key, (size_t)KV_KEY_MAX + 1, "", 0) == KV_EINVAL, "key max+1");
    FK_CHECK(kv_batch_del(&b, key, (size_t)KV_KEY_MAX + 1) == KV_EINVAL, "del key max+1");
    FK_CHECK(kv_batch_put(&b, "k", 1, big, (size_t)KV_VAL_MAX + 1) == KV_EINVAL, "value max+1");
    FK_CHECK(kv_batch_put(&b, NULL, 1, "", 0) == KV_EINVAL, "null key");
    FK_CHECK(kv_batch_put(&b, "k", 1, NULL, 1) == KV_EINVAL, "null value");
    FK_CHECK(!b.count && !b.len, "refused ops were added");
    FK_CHECK(kv_db_open(path, NULL, &db, NULL) == KV_OK, "open");
    FK_CHECK(kv_db_write(db, &b, 1) == KV_OK && kv_db_last_seq(db) == 0, "empty batch is a no-op");
    FK_CHECK(kv_batch_put(&b, key, KV_KEY_MAX, big, KV_VAL_MAX) == KV_OK, "key and value at max");
    last = KV_BATCH_MAX - 4u - b.len - 7u - 1u;
    FK_CHECK(kv_batch_put(&b, "z", 1, big, last + 1) == KV_EINVAL, "batch max+1");
    FK_CHECK(kv_batch_put(&b, "z", 1, big, last) == KV_OK && b.len == KV_BATCH_MAX - 4u, "batch at max");
    FK_CHECK(kv_batch_del(&b, "", 0) == KV_EINVAL, "full batch");
    FK_CHECK(kv_db_write(db, &b, 1) == KV_OK, "max batch");
    FK_CHECK(kv_db_close(db) == KV_OK, "close");
    db = NULL;
    FK_CHECK(kv_db_open(path, NULL, &db, NULL) == KV_OK, "reopen max batch");
    FK_CHECK(kv_db_get(db, key, KV_KEY_MAX, &v, &vn) == KV_OK && vn == KV_VAL_MAX && v[vn - 1] == 7, "max entry");
    FK_CHECK(kv_db_get(db, "z", 1, &v, &vn) == KV_OK && vn == last, "second entry");
    FK_CHECK(kv_db_get(db, key, (size_t)KV_KEY_MAX + 1, &v, &vn) == KV_NOTFOUND, "lookup beyond key max");
    kv_db_close(db);
    unlink(path);
    kv_batch_free(&b);
    free(big);
    free(key);
}

static void test_posix(const char* dir)
{
    char path[512], fifo[512];
    kv_db_t *db = NULL, *db2 = NULL;
    kv_batch_t b;
    kv_recovery_t info;
    const uint8_t* v;
    size_t vn;
    struct stat st;
    off_t size1;
    fk_case = "posix";
    kv_batch_init(&b);
    snprintf(path, sizeof path, "%s/a.log", dir);
    snprintf(fifo, sizeof fifo, "%s/fifo", dir);
    FK_CHECK(kv_db_open(path, NULL, &db, &info) == KV_OK && info.created, "create");
    FK_CHECK(kv_db_open(path, NULL, &db2, NULL) == KV_EBUSY && !db2, "second writer is locked out");
    kv_batch_put(&b, "k", 1, "v", 1);
    FK_CHECK(kv_db_write(db, &b, 1) == KV_OK, "write");
    FK_CHECK(kv_db_close(db) == KV_OK, "close");
    FK_CHECK(!stat(path, &st) && (st.st_mode & 0777) == 0600, "log mode");
    size1 = st.st_size;
    db = NULL;
    FK_CHECK(kv_db_open(path, NULL, &db, &info) == KV_OK && !info.created && info.batches == 1 && !info.dropped,
        "reopen");
    FK_CHECK(kv_db_get(db, "k", 1, &v, &vn) == KV_OK && vn == 1 && *v == 'v', "get");
    FK_CHECK(kv_db_close(db) == KV_OK, "close");
    FK_CHECK(!stat(path, &st) && st.st_size == size1, "open and close alone grew the log");
    db = NULL;
    FK_CHECK(kv_db_open(dir, NULL, &db, NULL) == KV_EIO && !db, "a directory");
    FK_CHECK(mkfifo(fifo, 0600) == 0, "mkfifo");
    FK_CHECK(kv_db_open(fifo, NULL, &db, NULL) == KV_EIO && !db, "a fifo");
    FK_CHECK(kv_db_open("", NULL, &db, NULL) == KV_EINVAL, "empty path");
    FK_CHECK(kv_db_open(NULL, NULL, &db, NULL) == KV_EINVAL, "null path");
    FK_CHECK(chdir(dir) == 0, "chdir");
    db = NULL;
    FK_CHECK(kv_db_open("bare.log", NULL, &db, NULL) == KV_OK, "relative path without a slash");
    kv_db_close(db);
    {
        long k;
        int rc = KV_ENOMEM, refused = 0;
        for (k = 0; rc == KV_ENOMEM && k < 50; k++) {
            db = NULL;
            oom_seen = 0;
            oom_at = k;
            rc = kv_db_open("bare.log", NULL, &db, NULL);
            oom_at = -1;
            refused += rc == KV_ENOMEM;
            FK_CHECK(rc == KV_OK || rc == KV_ENOMEM, "posix alloc %ld: rc %d", k, rc);
        }
        FK_CHECK(rc == KV_OK && refused >= 4, "posix oom: rc %d after %d refusals", rc, refused);
        kv_db_close(db);
    }
    unlink("bare.log");
    unlink("a.log");
    unlink("fifo");
    FK_CHECK(chdir("../..") == 0, "chdir back");
    kv_batch_free(&b);
}

/* kill -9 at a random moment: every acknowledged batch, synced or not, is there on reopen. */
static void test_kill9(const char* dir)
{
    static uint8_t val[20000];
    char path[512], key[16];
    fk_rng_t r = fk_stream("kill9");
    int round, rounds = 10 * (int)fk_env("DYN_FUZZ_ITERS", 1);
    fk_case = "kill9";
    snprintf(path, sizeof path, "%s/kill.log", dir);
    for (round = 0; round < rounds; round++) {
        int fd[2], i, acked = 0, target = (int)fk_below(&r, 300);
        uint32_t big = fk_below(&r, sizeof val);
        kv_db_t* db = NULL;
        kv_recovery_t info;
        uint64_t seq;
        pid_t pid;
        unlink(path);
        FK_CHECK(pipe(fd) == 0, "pipe");
        fflush(stdout);
        pid = fork();
        FK_CHECK(pid >= 0, "fork");
        if (pid == 0) {
            kv_batch_t b;
            close(fd[0]);
            kv_batch_init(&b);
            if (kv_db_open(path, NULL, &db, NULL) != KV_OK)
                _exit(3);
            for (i = 0; i < 2000; i++) {
                int n = snprintf(key, sizeof key, "k%06d", i);
                kv_batch_clear(&b);
                kv_batch_put(&b, key, (size_t)n, val, i % 17 ? 10 : big);
                if (kv_db_write(db, &b, i % 97 == 0) != KV_OK || write(fd[1], &i, sizeof i) != sizeof i)
                    _exit(4);
            }
            _exit(0);
        }
        close(fd[1]);
        while (acked < target && read(fd[0], &i, sizeof i) == sizeof i)
            acked = i + 1;
        kill(pid, SIGKILL);
        while (read(fd[0], &i, sizeof i) == sizeof i)
            acked = i + 1;
        close(fd[0]);
        waitpid(pid, NULL, 0);
        FK_CHECK(kv_db_open(path, NULL, &db, &info) == KV_OK, "reopen after kill (round %d)", round);
        if (!db)
            continue;
        seq = kv_db_last_seq(db);
        FK_CHECK(seq >= (uint64_t)acked, "round %d: %d acked, %llu recovered", round, acked, (unsigned long long)seq);
        for (i = 0; i < (int)seq; i++) {
            const uint8_t* v;
            size_t vn = 0;
            int n = snprintf(key, sizeof key, "k%06d", i);
            FK_CHECK(kv_db_get(db, key, (size_t)n, &v, &vn) == KV_OK && vn == (i % 17 ? 10 : big), "key %d", i);
        }
        kv_db_close(db);
    }
    unlink(path);
}

/* The fuzz harness also runs here on random and mutated inputs, so its oracles run in every ctest. */
static void test_harness(void)
{
    static uint8_t in[600];
    unsigned i, n = 8000 * (unsigned)fk_env("DYN_FUZZ_ITERS", 1);
    fk_rng_t r = fk_stream("harness");
    for (i = 0; i < n; i++) {
        size_t len = fk_below(&r, sizeof in);
        fk_bytes(&r, in, len);
        if (len)
            in[0] = (uint8_t)(i % 4);
        LLVMFuzzerTestOneInput(in, len);
    }
}

int main(void)
{
    char dir[64];
    fk_init("test_kv_wal");
    snprintf(dir, sizeof dir, ".obj/kvtest.%d", (int)getpid());
    if (mkdir(dir, 0700) != 0) {
        printf("FAIL mkdir %s\n", dir);
        return 1;
    }
    test_poison();
    test_bad_batch();
    flip_sweep(0);
    flip_sweep(1);
    test_hostile_frames();
    test_embedded_frames();
    fk_case = "crash-sweep";
    crash_sweep(11, 22, 0);
    crash_sweep(29, 16, 6000);
    crash_sweep(fk_seed, 14, 300);
    fk_case = "fault-sweep";
    fault_sweep(11, 22);
    fault_sweep(fk_seed, 14);
    test_decoder();
    test_oom();
    test_oom_stage();
    test_differential();
    test_posix(dir);
    test_kill9(dir);
    test_limits(dir);
    test_harness();
    rmdir(dir);
    return fk_done("test_kv_wal");
}
