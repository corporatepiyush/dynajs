#include "nn-internal.h"
#include "core/dyn-pool.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_NN)

#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>

typedef struct {
    tk_task_fn fn;
    void* arg;
    unsigned nw;
    _Atomic unsigned next;
    _Atomic int active;
    _Atomic int closed;
    _Atomic int refs;
    pthread_mutex_t mu;
    pthread_cond_t cv;
} nn_batch_t;

static pthread_mutex_t nn_pool_mu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic int nn_pool_busy = 0;
static dyn_pool_t* nn_pool = NULL;
static dyn_pool_chan_t* nn_chan = NULL;
static nn_batch_t* nn_batch_cache = NULL;
static int nn_pool_tried = 0;
static int nn_pool_atfork_done = 0;

static void nn_pool_noop(void* ctx)
{
    (void)ctx;
}

static void nn_pool_atfork_prepare(void)
{
    pthread_mutex_lock(&nn_pool_mu);
}

static void nn_pool_atfork_parent(void)
{
    pthread_mutex_unlock(&nn_pool_mu);
}

static void nn_pool_atfork_child(void)
{
    nn_pool = NULL;
    nn_chan = NULL;
    nn_batch_cache = NULL;
    nn_pool_tried = 0;
    atomic_store_explicit(&nn_pool_busy, 0, memory_order_relaxed);
    pthread_mutex_unlock(&nn_pool_mu);
}

static void nn_batch_release(nn_batch_t* b)
{
    if (atomic_fetch_sub_explicit(&b->refs, 1, memory_order_acq_rel) == 1) {
        pthread_mutex_lock(&nn_pool_mu);
        if (!nn_batch_cache) {
            nn_batch_cache = b;
            pthread_mutex_unlock(&nn_pool_mu);
            return;
        }
        pthread_mutex_unlock(&nn_pool_mu);
        pthread_cond_destroy(&b->cv);
        pthread_mutex_destroy(&b->mu);
        free(b);
    }
}

static nn_batch_t* nn_batch_acquire(dyn_pool_t** out_p, dyn_pool_chan_t** out_ch)
{
    pthread_mutex_lock(&nn_pool_mu);
    *out_p = nn_pool;
    *out_ch = nn_chan;
    nn_batch_t* b = (*out_p && *out_ch) ? nn_batch_cache : NULL;
    if (b)
        nn_batch_cache = NULL;
    pthread_mutex_unlock(&nn_pool_mu);
    if (!*out_p || !*out_ch)
        return NULL;
    if (b)
        return b;
    b = (nn_batch_t*)malloc(sizeof(*b));
    if (!b)
        return NULL;
    if (pthread_mutex_init(&b->mu, NULL) != 0) {
        free(b);
        return NULL;
    }
    if (pthread_cond_init(&b->cv, NULL) != 0) {
        pthread_mutex_destroy(&b->mu);
        free(b);
        return NULL;
    }
    atomic_init(&b->next, 1u);
    atomic_init(&b->active, 0);
    atomic_init(&b->closed, 0);
    atomic_init(&b->refs, 0);
    return b;
}

static void nn_pool_worker_fn(void* arg)
{
    nn_batch_t* b = (nn_batch_t*)arg;
    assert(b && b->fn && b->nw >= 1u);
    atomic_fetch_add_explicit(&b->active, 1, memory_order_seq_cst);
    if (!atomic_load_explicit(&b->closed, memory_order_seq_cst)) {
        for (;;) {
            unsigned id = atomic_fetch_add_explicit(&b->next, 1u, memory_order_relaxed);
            if (id >= b->nw)
                break;
            b->fn(b->arg, id, b->nw);
        }
    }
    if (atomic_fetch_sub_explicit(&b->active, 1, memory_order_seq_cst) == 1
        && atomic_load_explicit(&b->closed, memory_order_seq_cst)) {
        pthread_mutex_lock(&b->mu);
        pthread_cond_broadcast(&b->cv);
        pthread_mutex_unlock(&b->mu);
    }
    nn_batch_release(b);
}

static unsigned nn_pool_run(void* ctx, unsigned nworkers, tk_task_fn fn, void* arg)
{
    unsigned avail = (unsigned)(uintptr_t)ctx;
    unsigned nw = nworkers;
    assert(fn != NULL);
    if (nw == 0u || nw > avail)
        nw = avail;
    if (nw <= 1u || dyn_pool_in_worker() || dyn_pool_is_inline_only()) {
        fn(arg, 0u, 1u);
        return 1u;
    }
    if (atomic_exchange_explicit(&nn_pool_busy, 1, memory_order_acquire)) {
        fn(arg, 0u, 1u);
        return 1u;
    }
    dyn_pool_t* p = NULL;
    dyn_pool_chan_t* ch = NULL;
    nn_batch_t* b = nn_batch_acquire(&p, &ch);
    if (!p || !ch || !b) {
        atomic_store_explicit(&nn_pool_busy, 0, memory_order_release);
        fn(arg, 0u, 1u);
        return 1u;
    }
    (void)dyn_pool_drain(ch);
    size_t inflight = dyn_pool_inflight(ch);
    size_t cap = (size_t)dyn_pool_capacity(p);
    if (inflight + (size_t)(nw - 1u) >= cap) {
        atomic_store_explicit(&b->refs, 1, memory_order_relaxed);
        nn_batch_release(b);
        atomic_store_explicit(&nn_pool_busy, 0, memory_order_release);
        fn(arg, 0u, 1u);
        return 1u;
    }
    assert(nw >= 2u && nw <= NN_MAX_THREADS);
    b->fn = fn;
    b->arg = arg;
    b->nw = nw;
    atomic_store_explicit(&b->next, 1u, memory_order_relaxed);
    atomic_store_explicit(&b->active, 0, memory_order_relaxed);
    atomic_store_explicit(&b->closed, 0, memory_order_relaxed);
    atomic_store_explicit(&b->refs, (int)nw, memory_order_relaxed);

    unsigned submitted = 0u;
    for (unsigned i = 1u; i < nw; i++) {
        if (dyn_pool_submit_cpu(ch, nn_pool_worker_fn, NULL, b) != 0)
            break;
        submitted++;
    }
    if (submitted < nw - 1u)
        atomic_fetch_sub_explicit(&b->refs, (int)((nw - 1u) - submitted), memory_order_relaxed);

    // Worker 0 always runs on the calling thread so o->stop stays thread-safe.
    fn(arg, 0u, nw);
    for (;;) {
        unsigned id = atomic_fetch_add_explicit(&b->next, 1u, memory_order_relaxed);
        if (id >= nw)
            break;
        fn(arg, id, nw);
    }

    atomic_store_explicit(&b->closed, 1, memory_order_seq_cst);
    pthread_mutex_lock(&b->mu);
    while (atomic_load_explicit(&b->active, memory_order_seq_cst) > 0)
        pthread_cond_wait(&b->cv, &b->mu);
    pthread_mutex_unlock(&b->mu);

    (void)dyn_pool_drain(ch);
    nn_batch_release(b);
    atomic_store_explicit(&nn_pool_busy, 0, memory_order_release);
    return submitted + 1u;
}

int nn_runner(tk_runner_t* out, unsigned want, unsigned* nthreads)
{
    assert(out && nthreads);
    if (dyn_pool_is_inline_only() || dyn_pool_in_worker() || want == 1u)
        return 0;
    pthread_mutex_lock(&nn_pool_mu);
    if (!nn_pool && !nn_pool_tried) {
        nn_pool_tried = 1;
        if (!nn_pool_atfork_done) {
            nn_pool_atfork_done = 1;
            pthread_atfork(nn_pool_atfork_prepare, nn_pool_atfork_parent, nn_pool_atfork_child);
        }
        dyn_pool_t* p = dyn_pool_shared_acquire();
        if (p) {
            dyn_pool_chan_t* ch = dyn_pool_chan_new_notify(p, nn_pool_noop, NULL);
            if (ch) {
                nn_pool = p;
                nn_chan = ch;
            } else {
                dyn_pool_shared_release(p);
            }
        }
    }
    unsigned avail = 0u;
    if (nn_pool && nn_chan) {
        avail = dyn_pool_threads(nn_pool);
        if (avail > NN_MAX_THREADS)
            avail = NN_MAX_THREADS;
    }
    pthread_mutex_unlock(&nn_pool_mu);
    if (avail <= 1u)
        return 0;
    out->run = nn_pool_run;
    out->ctx = (void*)(uintptr_t)avail;
    out->max_workers = avail;
    *nthreads = want && want < avail ? want : avail;
    return 1;
}

#endif
