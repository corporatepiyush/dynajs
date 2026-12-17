#ifndef DYN_SPIN_H
#define DYN_SPIN_H

#include <stdint.h>
#include <stdatomic.h>
#include <time.h>
#include <unistd.h>

#ifndef DYN_SPIN_NS
#define DYN_SPIN_NS 8000u
#endif
#define DYN_SPIN_CHECK 16u
#define DYN_SPIN_SCORE_MAX 8u
#ifndef DYN_SPIN_MISS_COST
#define DYN_SPIN_MISS_COST 4u
#endif
#define DYN_SPIN_PROBE_MIN 8u
#define DYN_SPIN_PROBE_MAX 256u

/* Hit-rate gate for a bounded busy-wait before parking: one per waiter thread, never shared. */
typedef struct {
    unsigned score;
    unsigned gap;
    unsigned left;
} dyn_spin_t;

/* Monotonic nanoseconds; read once per DYN_SPIN_CHECK pause iterations. */
static inline uint64_t dyn_spin_now(void)
{
#if defined(__APPLE__)
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
#endif
}

/* All-zero is the cold state: no spinning except one probe per DYN_SPIN_PROBE_MIN waits, backing off to PROBE_MAX while probes miss. */
static inline void dyn_spin_init(dyn_spin_t* s)
{
    s->score = s->gap = s->left = 0;
}

/* CPU relax hint for the busy-wait loop. */
static inline void dyn_spin_pause(void)
{
#if defined(__aarch64__)
    __asm__ __volatile__("yield");
#elif defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#endif
}

/* Online cpus, at least 1; spinning is off on one cpu, where the waker cannot run while the waiter burns the core. */
static inline unsigned dyn_spin_ncpu(void)
{
#ifdef DYN_SPIN_NCPU
    return DYN_SPIN_NCPU;
#else
    static _Atomic unsigned n;
    unsigned c = atomic_load_explicit(&n, memory_order_relaxed);
    if (!c) {
        long v = sysconf(_SC_NPROCESSORS_ONLN);
        c = v > 1 ? (unsigned)v : 1u;
        atomic_store_explicit(&n, c, memory_order_relaxed);
    }
    return c;
#endif
}

/* Nonzero when this wait should spin: the score is positive or the probe countdown expired. */
static inline int dyn_spin_want(dyn_spin_t* s)
{
    if (dyn_spin_ncpu() < 2u)
        return 0;
    if (s->score)
        return 1;
    if (s->left > 1u) {
        s->left--;
        return 0;
    }
    s->left = s->gap ? s->gap : DYN_SPIN_PROBE_MIN;
    return 1;
}

/* A spin found its wakeup: +1 (cap 8) and probes return to the fastest rate. */
static inline void dyn_spin_hit(dyn_spin_t* s)
{
    if (s->score < DYN_SPIN_SCORE_MAX)
        s->score++;
    s->gap = DYN_SPIN_PROBE_MIN;
}

/* A spin ran out: -MISS_COST (4), so the gate closes below a 4/5 hit rate (a miss costs a full spin plus the park); probes back off x2. */
static inline void dyn_spin_miss(dyn_spin_t* s)
{
    s->score = s->score > DYN_SPIN_MISS_COST ? s->score - DYN_SPIN_MISS_COST : 0u;
    if (!s->score) {
        unsigned g = s->gap ? s->gap : DYN_SPIN_PROBE_MIN;
        s->gap = g * 2u > DYN_SPIN_PROBE_MAX ? DYN_SPIN_PROBE_MAX : g * 2u;
    }
}

#endif
