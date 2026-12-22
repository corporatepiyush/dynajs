// Spin-then-park hop (dyn-spin.h, dyn_pool_chan_spin, worker spin claims): no lost and no double completion under every wait strategy.
// Model: every job has ran/done counters; at the end of each round ran == (cancelled ? 0 : 1) and done == 1, and a blocking-only drain
// (timed condvar, no polling) finishes inside 10 s, so one lost notify (an elided kick whose spinner left) shows as a timeout.
// DYN_SPIN_STRICT=1 turns the loaded-machine skip of the serial perf asserts into a failure (mutation proofs).
// Cases: api edges, gate unit model, serial ping-pong with stats, seeded random scheduler (1-4 producers x 1-3 channels, io/cpu,
// cancel, free mid-flight, spin caps 0..huge). Replay: DYN_FUZZ_SEED=N; deep run: DYN_FUZZ_ITERS=20. Mutants (CLAUDE rule 6) are in the report.
#define _GNU_SOURCE
#include "dyn-pool.h"
#include "dyn-spin.h"
#include "../lib/dyn-fuzzkit.h"
#include "../lib/dyn-xalloc.h"
#include <errno.h>
#include <stdio.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <time.h>

#if defined(__SANITIZE_THREAD__)
#define SAN_TSAN 1
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define SAN_TSAN 1
#endif
#endif

static _Atomic int fails;
#define CHECK(c, ...)                                     \
    do {                                                  \
        if (!(c)) {                                       \
            if (atomic_fetch_add(&fails, 1) < 20) {       \
                printf("FAIL [%s seed %llu]: ", fk_case, (unsigned long long)fk_seed); \
                printf(__VA_ARGS__);                      \
                printf("\n");                             \
            }                                             \
        }                                                 \
    } while (0)

typedef struct {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    int signaled;
    _Atomic long notifies;
} mbox_t;

static void mbox_init(mbox_t* m)
{
    pthread_mutex_init(&m->mu, NULL);
    pthread_cond_init(&m->cv, NULL);
    m->signaled = 0;
    atomic_store(&m->notifies, 0);
}

static void mbox_destroy(mbox_t* m)
{
    pthread_cond_destroy(&m->cv);
    pthread_mutex_destroy(&m->mu);
}

static void mbox_notify(void* ctx)
{
    mbox_t* m = (mbox_t*)ctx;
    atomic_fetch_add(&m->notifies, 1);
    pthread_mutex_lock(&m->mu);
    m->signaled = 1;
    pthread_cond_signal(&m->cv);
    pthread_mutex_unlock(&m->mu);
}

static int mbox_wait(mbox_t* m, long ms)
{
    struct timespec ts;
    int rc = 0, got;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += ms / 1000;
    ts.tv_nsec += (ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec++;
        ts.tv_nsec -= 1000000000L;
    }
    pthread_mutex_lock(&m->mu);
    while (!m->signaled && rc == 0)
        rc = pthread_cond_timedwait(&m->cv, &m->mu, &ts);
    got = m->signaled;
    m->signaled = 0;
    pthread_mutex_unlock(&m->mu);
    return got;
}

enum { K_NOP, K_SPIN, K_SLEEP, K_YIELD, K_N };

struct lane;

typedef struct job {
    struct lane* l;
    _Atomic int ran;
    int done;
    int cancelled;
    int kind;
    int cls;
    _Atomic int dead;
    struct job* next;
} job_t;

typedef struct lane {
    dyn_pool_chan_t* ch;
    mbox_t mb;
    pthread_t owner;
    size_t pending;
    job_t* jobs;
    size_t njobs;
} lane_t;

static void w_job(void* a)
{
    job_t* j = (job_t*)a;
    CHECK(!atomic_load(&j->dead), "work runs after its channel was freed");
    CHECK(!j->cancelled, "work runs for a cancelled job");
    CHECK(atomic_fetch_add(&j->ran, 1) == 0, "work runs twice");
    if (j->kind == K_SPIN) {
        volatile unsigned k;
        for (k = 0; k < 3000; k++)
            ;
    } else if (j->kind == K_SLEEP)
        usleep(50 + (unsigned)((uintptr_t)j % 200u));
    else if (j->kind == K_YIELD)
        sched_yield();
}

static void d_job(void* a)
{
    job_t* j = (job_t*)a;
    CHECK(j->done == 0, "done runs twice");
    CHECK(j->cancelled || atomic_load(&j->ran) == 1, "done before work for a job not cancelled");
    j->done++;
    j->l->pending--;
}

static void lane_init(lane_t* l, dyn_pool_t* p)
{
    memset(l, 0, sizeof(*l));
    mbox_init(&l->mb);
    l->ch = dyn_pool_chan_new_notify(p, mbox_notify, &l->mb);
    l->owner = pthread_self();
    CHECK(l->ch != NULL, "chan_new_notify");
}

static job_t* lane_submit(lane_t* l, fk_rng_t* g, int kind, int cls)
{
    job_t* j = xcalloc(1, sizeof(*j));
    int rc;
    (void)g;
    j->l = l;
    j->kind = kind;
    j->cls = cls;
    j->next = l->jobs;
    l->jobs = j;
    l->njobs++;
    rc = cls ? dyn_pool_submit_cpu(l->ch, w_job, d_job, j) : dyn_pool_submit(l->ch, w_job, d_job, j);
    CHECK(rc == 0, "submit rc %d errno %d", rc, errno);
    if (rc == 0)
        l->pending++;
    return j;
}

static int lane_wait_spin(lane_t* l, int64_t cap)
{
    if (dyn_pool_chan_spin(l->ch, cap)) {
        dyn_pool_drain(l->ch);
        return 1;
    }
    return 0;
}

static int lane_wait_block(lane_t* l, long ms)
{
    size_t before = l->pending;
    int got;
    got = mbox_wait(&l->mb, ms);
    dyn_pool_drain(l->ch);
    if (!got && ms >= 1000 && l->pending < before) {
        printf("FAIL [%s seed %llu]: lost notify: a completion was published but no notify arrived within %ld ms (pending %zu -> %zu)\n", fk_case, (unsigned long long)fk_seed, ms, before, l->pending);
        printf("test_pool_spin: FAILED (replay: DYN_FUZZ_SEED=%llu)\n", (unsigned long long)fk_seed);
        fflush(stdout);
        exit(1);
    }
    return got;
}

static int lane_finish(lane_t* l, long ms)
{
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    while (l->pending) {
        lane_wait_block(l, 1000);
        clock_gettime(CLOCK_MONOTONIC, &t1);
        if ((t1.tv_sec - t0.tv_sec) * 1000L + (t1.tv_nsec - t0.tv_nsec) / 1000000L >= ms)
            break;
    }
    return l->pending == 0;
}

static void lane_free(lane_t* l, int drain_first)
{
    job_t *j, *nx;
    if (drain_first)
        CHECK(lane_finish(l, 10000), "lane drains within 10 s by blocking waits only (pending %zu)", l->pending);
    dyn_pool_chan_free(l->ch);
    for (j = l->jobs; j; j = j->next) {
        if (j->done)
            CHECK(j->cancelled ? atomic_load(&j->ran) == 0 : atomic_load(&j->ran) == 1, "finished job ran %d times (cancelled %d)", atomic_load(&j->ran), j->cancelled);
        else
            CHECK(atomic_load(&j->ran) <= 1, "orphan ran more than once");
        atomic_store(&j->dead, 1);
    }
    for (j = l->jobs; j; j = nx) {
        nx = j->next;
        free(j);
    }
    mbox_destroy(&l->mb);
    memset(l, 0, sizeof(*l));
}

static void case_api_edges(void)
{
    dyn_pool_t* p = dyn_pool_new(2, 8);
    dyn_pool_chan_t* plain = p ? dyn_pool_chan_new(p) : NULL;
    lane_t l;
    fk_case = "api_edges";
    CHECK(p && plain, "pool and plain chan");
    CHECK(dyn_pool_chan_spin(NULL, 1000) == 0, "NULL chan");
    CHECK(dyn_pool_chan_spin(plain, 1000) == 0, "pipe-wake channel never spins");
    lane_init(&l, p);
    CHECK(dyn_pool_chan_spin(l.ch, 1000) == 0, "nothing in flight");
    {
        fk_rng_t g = fk_stream("edge");
        job_t* j = lane_submit(&l, &g, K_NOP, 0);
        CHECK(dyn_pool_chan_spin(l.ch, 0) == 0, "max_ns 0 never spins");
        CHECK(dyn_pool_chan_spin(l.ch, -5) == 0, "negative max_ns never spins");
        CHECK(lane_finish(&l, 10000), "job completes");
        CHECK(j->done == 1, "done once");
    }
    lane_free(&l, 1);
    dyn_pool_chan_free(plain);
    dyn_pool_free(p);
}

static _Atomic int gate_open;

static void w_gate(void* a)
{
    job_t* j = (job_t*)a;
    atomic_fetch_add(&j->ran, 1);
    while (!atomic_load(&gate_open))
        usleep(100);
}

static void case_cancel_ready(void)
{
    dyn_pool_t* p = dyn_pool_new(1, 8);
    lane_t l;
    job_t *gate, *last = NULL;
    fk_rng_t g = fk_stream("cancel_ready");
    unsigned i;
    struct timespec a, b;
    long us;
    int r;
    fk_case = "cancel_ready";
    CHECK(p != NULL, "pool_new");
    if (!p)
        return;
    lane_init(&l, p);
    atomic_store(&gate_open, 0);
    gate = xcalloc(1, sizeof(*gate));
    gate->l = &l;
    gate->next = l.jobs;
    l.jobs = gate;
    l.njobs++;
    CHECK(dyn_pool_submit(l.ch, w_gate, d_job, gate) == 0, "gate submit");
    l.pending++;
    for (i = 0; i < 64; i++)
        last = lane_submit(&l, &g, K_NOP, 0);
    CHECK(dyn_pool_cancel(l.ch, w_job, last) == 1, "cancel of an overflowed job succeeds");
    last->cancelled = 1;
    clock_gettime(CLOCK_MONOTONIC, &a);
    r = dyn_pool_chan_spin(l.ch, 50000000LL);
    clock_gettime(CLOCK_MONOTONIC, &b);
    us = (b.tv_sec - a.tv_sec) * 1000000L + (b.tv_nsec - a.tv_nsec) / 1000L;
    CHECK(r == 1 && us < 2000, "a cancelled-done completion is ready at once: spin returned %d after %ld us", r, us);
    dyn_pool_drain(l.ch);
    CHECK(last->done == 1, "the cancelled job's done ran");
    atomic_store(&gate_open, 1);
    CHECK(lane_finish(&l, 10000), "everything completes after the gate opens");
    lane_free(&l, 1);
    dyn_pool_free(p);
}

static void case_cap(void)
{
    dyn_pool_t* p = dyn_pool_new(1, 8);
    lane_t l;
    job_t* gate;
    struct timespec a, b;
    long us;
    int r;
    fk_case = "cap";
    CHECK(p != NULL, "pool_new");
    if (!p)
        return;
    lane_init(&l, p);
    atomic_store(&gate_open, 0);
    gate = xcalloc(1, sizeof(*gate));
    gate->l = &l;
    gate->next = l.jobs;
    l.jobs = gate;
    l.njobs++;
    CHECK(dyn_pool_submit(l.ch, w_gate, d_job, gate) == 0, "gate submit");
    l.pending++;
    clock_gettime(CLOCK_MONOTONIC, &a);
    r = dyn_pool_chan_spin(l.ch, 300000LL);
    clock_gettime(CLOCK_MONOTONIC, &b);
    us = (b.tv_sec - a.tv_sec) * 1000000L + (b.tv_nsec - a.tv_nsec) / 1000L;
    CHECK(r == 0 && us < 30000, "a spin never outlasts max_ns: returned %d after %ld us for a 300 us cap", r, us);
    atomic_store(&gate_open, 1);
    CHECK(lane_finish(&l, 10000), "gate job completes");
    lane_free(&l, 1);
    dyn_pool_free(p);
}

static void case_gate_model(void)
{
#if defined(DYN_SPIN_NCPU) && DYN_SPIN_NCPU < 2
    dyn_spin_t z;
    unsigned i;
    fk_case = "gate_model_1cpu";
    dyn_spin_init(&z);
    for (i = 0; i < 1000; i++)
        CHECK(!dyn_spin_want(&z), "one cpu: the gate never opens, not even to probe");
    return;
#else
    dyn_spin_t s;
    unsigned i, probes = 0;
    fk_case = "gate_model";
    dyn_spin_init(&s);
    for (i = 0; i < 4096; i++)
        if (dyn_spin_want(&s)) {
            probes++;
            dyn_spin_miss(&s);
        }
    CHECK(probes >= 8 && probes <= 4096 / DYN_SPIN_PROBE_MIN + 2, "cold gate probes %u times in 4096 waits (back-off to %u)", probes, DYN_SPIN_PROBE_MAX);
    CHECK(s.score == 0, "misses keep the gate closed");
    for (i = 0; i < 4096 && !dyn_spin_want(&s); i++)
        ;
    dyn_spin_hit(&s);
    CHECK(s.score == 1 && s.gap == DYN_SPIN_PROBE_MIN, "a probe hit opens the gate and resets the probe gap");
    for (i = 0; i < 100; i++)
        dyn_spin_hit(&s);
    CHECK(s.score == DYN_SPIN_SCORE_MAX, "score caps at %u", DYN_SPIN_SCORE_MAX);
    dyn_spin_miss(&s);
    CHECK(s.score == DYN_SPIN_SCORE_MAX - DYN_SPIN_MISS_COST, "a miss costs %u (score %u)", DYN_SPIN_MISS_COST, s.score);
    dyn_spin_miss(&s);
    dyn_spin_miss(&s);
    CHECK(s.score == 0, "two misses close a full gate (score %u)", s.score);
    {
        unsigned hits = 0, tot = 0;
        fk_rng_t g = fk_stream("gate_rate");
        dyn_spin_init(&s);
        for (i = 0; i < 20000; i++) {
            if (!dyn_spin_want(&s))
                continue;
            tot++;
            if (fk_chance(&g, 30)) {
                dyn_spin_hit(&s);
                hits++;
            } else
                dyn_spin_miss(&s);
        }
        CHECK(tot < 20000 / 2, "a 30%% hit rate keeps the gate mostly closed (%u of 20000 waits spun)", tot);
        dyn_spin_init(&s);
        tot = 0;
        for (i = 0; i < 20000; i++) {
            if (!dyn_spin_want(&s))
                continue;
            tot++;
            if (fk_chance(&g, 95))
                dyn_spin_hit(&s);
            else
                dyn_spin_miss(&s);
        }
        CHECK(tot > 20000 * 9 / 10, "a 95%% hit rate keeps the gate open (%u of 20000 waits spun)", tot);
        (void)hits;
    }
#endif
}

static int serial_attempt(unsigned long n, char* why, size_t whylen)
{
    dyn_pool_t* p = dyn_pool_new(4, 8);
    lane_t l;
    fk_rng_t g = fk_stream("serial");
    dyn_pool_stats_t st;
    unsigned long i, spin_ret = 0;
    int ok = 1;
    long notifies;
    CHECK(p != NULL, "pool_new");
    if (!p)
        return 1;
    lane_init(&l, p);
    for (i = 0; i < n; i++) {
        job_t* j = lane_submit(&l, &g, K_NOP, (int)(i & 1u) && fk_chance(&g, 10));
        if (lane_wait_spin(&l, 1000000000LL))
            spin_ret++;
        else
            lane_wait_block(&l, 5000);
        if (!j->done) {
            CHECK(lane_finish(&l, 5000), "serial op %lu lost: no completion within 5 s of blocking waits", i);
            if (!j->done) {
                CHECK(0, "serial run aborted");
                break;
            }
        }
    }
    dyn_pool_stats(p, &st);
    notifies = atomic_load(&l.mb.notifies);
#if defined(DYN_SPIN_NCPU) && DYN_SPIN_NCPU < 2
    CHECK(st.spin_hits == 0 && st.spin_misses == 0 && st.spin_claims == 0, "one cpu: no worker may spin (hits %llu, misses %llu, claims %llu)", st.spin_hits, st.spin_misses, st.spin_claims);
#elif !defined(SAN_TSAN) && !defined(DYN_POOL_RACE_WIDEN)
    if (dyn_pool_max_threads() >= 3 && n >= 20000)
        ok = spin_ret > n / 20 && st.spin_claims > 0 && st.spin_hits > n / 20 && notifies < (long)(n / 2);
#endif
    snprintf(why, whylen, "n=%lu owner spin-ended waits %lu, worker spin hits %llu misses %llu claims %llu, parks %llu, notifies %ld", n, spin_ret, st.spin_hits, st.spin_misses, st.spin_claims, st.parks, notifies);
    lane_free(&l, 1);
    dyn_pool_free(p);
    return ok;
}

static void case_serial(unsigned long n)
{
    char why[256];
    int a, ok = 0;
    double ld[1] = { 0 };
    long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
    fk_case = "serial";
    for (a = 0; a < 4 && !ok && !atomic_load(&fails); a++) {
        ok = serial_attempt(n, why, sizeof(why));
        printf("  serial attempt %d: %s%s\n", a + 1, why, ok ? "" : " (spin did not engage)");
    }
    if (!ok && !atomic_load(&fails)) {
        if (getloadavg(ld, 1) == 1 && ld[0] > 0.7 * (double)ncpu && !getenv("DYN_SPIN_STRICT"))
            printf("SKIP serial perf asserts: machine loaded (load %.1f on %ld cpus), correctness asserted\n", ld[0], ncpu);
        else
            CHECK(0, "the serial no-op hop never engaged the spin in 4 attempts on a quiet machine (load %.1f): %s", ld[0], why);
    }
}

typedef struct {
    dyn_pool_t* p;
    uint64_t seed;
    unsigned ops;
    unsigned nlanes;
} prod_t;

static void* producer(void* arg)
{
    prod_t* pa = (prod_t*)arg;
    fk_rng_t g;
    lane_t lanes[3];
    unsigned op, i;
    static const int64_t caps[] = { 0, 1, 100, 1000, 20000, 1000000000LL };
    g.s = pa->seed | 1u;
    memset(lanes, 0, sizeof(lanes));
    for (op = 0; op < pa->ops; op++) {
        lane_t* l = &lanes[fk_below(&g, pa->nlanes)];
        unsigned a = fk_below(&g, 100);
        if (!l->ch) {
            lane_init(l, pa->p);
            if (!l->ch)
                continue;
        }
        if (a < 50) {
            int kind = (int)fk_below(&g, K_N);
            int cls = fk_chance(&g, 25);
            if (kind == K_SLEEP && fk_chance(&g, 75))
                kind = K_NOP;
            lane_submit(l, &g, kind, cls);
        } else if (a < 58) {
            if (l->njobs) {
                size_t pick = fk_below(&g, (uint32_t)l->njobs), k = 0;
                job_t* j = l->jobs;
                while (j && k++ < pick)
                    j = j->next;
                if (j && !j->done && !j->cancelled && dyn_pool_cancel(l->ch, w_job, j) == 1)
                    j->cancelled = 1;
            }
        } else if (a < 78) {
            lane_wait_spin(l, caps[fk_below(&g, 6)]);
        } else if (a < 88) {
            lane_wait_block(l, 1 + (long)fk_below(&g, 3));
        } else if (a < 93) {
            dyn_pool_drain(l->ch);
        } else if (a < 97) {
            CHECK(lane_finish(l, 10000), "mid-run finish: pending %zu", l->pending);
        } else {
            lane_free(l, fk_chance(&g, 90));
        }
    }
    for (i = 0; i < 3; i++)
        if (lanes[i].ch)
            lane_free(&lanes[i], 1);
    return NULL;
}

static void case_random(unsigned rounds, unsigned ops)
{
    static const unsigned threads[] = { 1, 2, 3, 4, 8, 9 };
    static const unsigned caps[] = { 2, 8, 64 };
    fk_rng_t g = fk_stream("random");
    unsigned r;
    for (r = 0; r < rounds && !atomic_load(&fails); r++) {
        prod_t pa[4];
        pthread_t th[4];
        dyn_pool_t* p = dyn_pool_new(threads[fk_below(&g, 6)], caps[fk_below(&g, 3)]);
        unsigned np = 1 + fk_below(&g, 4), i;
        dyn_pool_stats_t st;
        CHECK(p != NULL, "pool_new");
        if (!p)
            return;
        for (i = 0; i < np; i++) {
            pa[i].p = p;
            pa[i].seed = fk_next(&g);
            pa[i].ops = ops;
            pa[i].nlanes = 1 + fk_below(&g, 3);
            if (pthread_create(&th[i], NULL, producer, &pa[i]) != 0)
                abort();
        }
        for (i = 0; i < np; i++)
            pthread_join(th[i], NULL);
        dyn_pool_stats(p, &st);
        CHECK(st.io_running == 0 && st.cpu_running == 0, "idle pool holds io_running %u cpu_running %u", st.io_running, st.cpu_running);
        dyn_pool_free(p);
    }
}

static void case_out_of_order(unsigned rounds)
{
    fk_rng_t g = fk_stream("out_of_order");
    dyn_pool_t* p = dyn_pool_new(4, 8);
    unsigned r;
    fk_case = "out_of_order";
    CHECK(p != NULL, "pool_new");
    if (!p)
        return;
    for (r = 0; r < rounds; r++) {
        lane_t l;
        unsigned i, k = 2 + fk_below(&g, 3);
        lane_init(&l, p);
        for (i = 0; i < k; i++)
            lane_submit(&l, &g, fk_below(&g, 3) ? K_NOP : fk_below(&g, 2) ? K_SPIN : K_YIELD, fk_below(&g, 2));
        if (lane_wait_spin(&l, 1000 + (int64_t)fk_below(&g, 20000)) && fk_chance(&g, 50))
            lane_wait_spin(&l, 3000);
        CHECK(lane_finish(&l, 5000), "round %u: %zu of %u completions never delivered by blocking waits", r, l.pending, k);
        lane_free(&l, 0);
    }
    dyn_pool_free(p);
}

static void case_free_while_spinning(unsigned rounds)
{
    fk_rng_t g = fk_stream("free_spin");
    unsigned r;
    fk_case = "free_spin";
    for (r = 0; r < rounds; r++) {
        dyn_pool_t* p = dyn_pool_new(1 + fk_below(&g, 4), 8);
        lane_t l;
        unsigned i, k = 1 + fk_below(&g, 6);
        CHECK(p != NULL, "pool_new");
        if (!p)
            return;
        lane_init(&l, p);
        for (i = 0; i < k; i++)
            lane_submit(&l, &g, fk_below(&g, 2) ? K_NOP : K_SPIN, 0);
        lane_wait_spin(&l, 100000);
        lane_free(&l, fk_chance(&g, 50));
        dyn_pool_free(p);
    }
}

int main(void)
{
    unsigned long iters;
    setvbuf(stdout, NULL, _IOLBF, 0);
    fk_init("test_pool_spin");
    iters = fk_iters(1);
    if (fk_only("api_edges"))
        case_api_edges();
    if (fk_only("gate_model"))
        case_gate_model();
    if (fk_only("cancel_ready"))
        case_cancel_ready();
    if (fk_only("cap"))
        case_cap();
    if (fk_only("serial") && !atomic_load(&fails))
#ifdef DYN_POOL_RACE_WIDEN
        case_serial(6000ul * iters);
#else
        case_serial(60000ul * iters);
#endif
    if (fk_only("random") && !atomic_load(&fails))
        case_random((unsigned)(10 * iters), 3000);
    if (fk_only("out_of_order") && !atomic_load(&fails))
        case_out_of_order((unsigned)(2000 * iters));
    if (fk_only("free_spin") && !atomic_load(&fails))
        case_free_while_spinning((unsigned)(40 * iters));
    if (atomic_load(&fails))
        printf("test_pool_spin: %d FAILED (replay: DYN_FUZZ_SEED=%llu)\n", atomic_load(&fails), (unsigned long long)fk_seed);
    else
        printf("test_pool_spin: all passed (seed %llu)\n", (unsigned long long)fk_seed);
    return atomic_load(&fails) != 0;
}
