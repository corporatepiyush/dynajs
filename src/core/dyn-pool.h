#ifndef DYN_POOL_H
#define DYN_POOL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct dyn_pool dyn_pool_t;

typedef struct dyn_pool_chan dyn_pool_chan_t;

typedef void (*dyn_pool_fn)(void* arg);

typedef void (*dyn_pool_notify_fn)(void* ctx);

unsigned dyn_pool_max_threads(void);

unsigned dyn_pool_default_threads(void);

unsigned dyn_pool_thread_override(void);

void dyn_pool_set_default_threads(unsigned n);

int dyn_pool_is_inline_only(void);

/* 1 while the current thread is executing a pool worker job (guards nested-parallelism deadlocks). */
int dyn_pool_in_worker(void);

/* In a fork child (fork after the first pool call) that has not exec'd: NULL with errno ECHILD, as is
   dyn_pool_shared_acquire; freeing a parent pool or channel there only releases memory (no wait, join or lock). */
dyn_pool_t* dyn_pool_new(unsigned nthreads, unsigned queue_cap);

void dyn_pool_free(dyn_pool_t* p);

dyn_pool_t* dyn_pool_shared_acquire(void);

void dyn_pool_shared_release(dyn_pool_t* p);

unsigned dyn_pool_shared_refs(void);

/* 1 when the shared pool holds a job no thread has started; creates no pool. */
int dyn_pool_shared_backlog(void);

unsigned dyn_pool_threads(const dyn_pool_t* p);
unsigned dyn_pool_capacity(const dyn_pool_t* p);

typedef struct {
    unsigned long long parks;
    unsigned threads;
    unsigned blocking_live;
    unsigned blocking_peak;
    unsigned long long blocking_spawned;
    unsigned long long blocking_retired;
    unsigned long long overflowed;
    unsigned long long overflow_peak;
    unsigned long long cancelled;
    unsigned long long spare_kicks;
    unsigned long long spare_parks;
    unsigned io_running;
    unsigned cpu_running;
    unsigned long long spin_hits;
    unsigned long long spin_misses;
    unsigned long long spin_claims;
} dyn_pool_stats_t;

void dyn_pool_stats(const dyn_pool_t* p, dyn_pool_stats_t* st);

dyn_pool_chan_t* dyn_pool_chan_new(dyn_pool_t* p);

dyn_pool_chan_t* dyn_pool_chan_new_notify(dyn_pool_t* p, dyn_pool_notify_fn fn, void* ctx);

void dyn_pool_chan_free(dyn_pool_chan_t* ch);

typedef void (*dyn_pool_drop_fn)(dyn_pool_fn done, void* arg);

void dyn_pool_chan_free_drop(dyn_pool_chan_t* ch, dyn_pool_drop_fn drop);

int dyn_pool_wake_fd(const dyn_pool_chan_t* ch);

int dyn_pool_submit(dyn_pool_chan_t* ch, dyn_pool_fn work, dyn_pool_fn done,
    void* arg);

int dyn_pool_submit_cpu(dyn_pool_chan_t* ch, dyn_pool_fn work, dyn_pool_fn done,
    void* arg);

int dyn_pool_cpu_room(const dyn_pool_chan_t* ch);

int dyn_pool_cancel(dyn_pool_chan_t* ch, dyn_pool_fn work, void* arg);

int dyn_pool_drain(dyn_pool_chan_t* ch);

/* Owner thread, notify channels: busy-waits up to min(adaptive budget, max_ns) for a completion; 1 means drain now. */
int dyn_pool_chan_spin(dyn_pool_chan_t* ch, int64_t max_ns);

size_t dyn_pool_inflight(const dyn_pool_chan_t* ch);

/* Owner thread: jobs waiting behind a full ring. Only dyn_pool_drain submits them, so while this is
   not 0 the owner of a notify channel must drain on every notify. */
size_t dyn_pool_backlog(const dyn_pool_chan_t* ch);

#ifdef __cplusplus
}
#endif

#endif
