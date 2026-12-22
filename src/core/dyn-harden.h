#ifndef DYN_HARDEN_H
#define DYN_HARDEN_H

#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

#ifndef __has_attribute
#define __has_attribute(x) 0
#endif
#ifndef __has_include
#define __has_include(x) 0
#endif

#define DYN_MUST_USE __attribute__((warn_unused_result))

#if defined(__clang__) && __clang_major__ >= 20 && !defined(__apple_build_version__)
#define DYN_TSA(x) __attribute__((x))
#else
#define DYN_TSA(x)
#endif
#define DYN_CAPABILITY(name) DYN_TSA(capability(name))
#define DYN_GUARDED_BY(m) DYN_TSA(guarded_by(m))
#define DYN_PT_GUARDED_BY(m) DYN_TSA(pt_guarded_by(m))
#define DYN_REQUIRES(...) DYN_TSA(requires_capability(__VA_ARGS__))
#define DYN_ACQUIRE(...) DYN_TSA(acquire_capability(__VA_ARGS__))
#define DYN_RELEASE(...) DYN_TSA(release_capability(__VA_ARGS__))
#define DYN_TRY_ACQUIRE(...) DYN_TSA(try_acquire_capability(__VA_ARGS__))
#define DYN_EXCLUDES(...) DYN_TSA(locks_excluded(__VA_ARGS__))
#define DYN_NO_TSA DYN_TSA(no_thread_safety_analysis)

#if __has_attribute(counted_by)
#define DYN_COUNTED_BY(n) __attribute__((counted_by(n)))
#else
#define DYN_COUNTED_BY(n)
#endif

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 202311L && __has_include(<stdckdint.h>)
#include <stdckdint.h>
#define DYN_CKD_ADD(r, a, b) ckd_add((r), (a), (b))
#define DYN_CKD_SUB(r, a, b) ckd_sub((r), (a), (b))
#define DYN_CKD_MUL(r, a, b) ckd_mul((r), (a), (b))
#else
#define DYN_CKD_ADD(r, a, b) __builtin_add_overflow((a), (b), (r))
#define DYN_CKD_SUB(r, a, b) __builtin_sub_overflow((a), (b), (r))
#define DYN_CKD_MUL(r, a, b) __builtin_mul_overflow((a), (b), (r))
#endif

typedef struct DYN_CAPABILITY("mutex") DynMutex {
    pthread_mutex_t m;
} DynMutex;

#define DYN_MUTEX_INIT { PTHREAD_MUTEX_INITIALIZER }

static inline void* dyn_aligned(void* p, size_t align)
{
    return ((uintptr_t)p & (align - 1)) ? NULL : p;
}

static inline void dyn_mutex_lock(DynMutex* mu) DYN_ACQUIRE(mu);
static inline void dyn_mutex_unlock(DynMutex* mu) DYN_RELEASE(mu);

static inline void dyn_mutex_lock(DynMutex* mu) DYN_NO_TSA
{
    pthread_mutex_lock(&mu->m);
}

static inline void dyn_mutex_unlock(DynMutex* mu) DYN_NO_TSA
{
    pthread_mutex_unlock(&mu->m);
}

#endif
