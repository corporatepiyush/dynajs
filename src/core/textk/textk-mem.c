#include "textk-int.h"

static _Atomic(void* (*)(size_t)) tk_malloc_fn = malloc;
static _Atomic(void* (*)(void*, size_t)) tk_realloc_fn = realloc;
static _Atomic(void (*)(void*)) tk_free_fn = free;

void dyn_tk_set_allocator(void* (*malloc_fn)(size_t), void* (*realloc_fn)(void*, size_t), void (*free_fn)(void*))
{
    atomic_store(&tk_malloc_fn, malloc_fn ? malloc_fn : malloc);
    atomic_store(&tk_realloc_fn, realloc_fn ? realloc_fn : realloc);
    atomic_store(&tk_free_fn, free_fn ? free_fn : free);
}

void* dyn_tk_malloc(size_t n)
{
    return atomic_load_explicit(&tk_malloc_fn, memory_order_relaxed)(n ? n : 1);
}

void* dyn_tk_realloc(void* p, size_t n)
{
    return atomic_load_explicit(&tk_realloc_fn, memory_order_relaxed)(p, n ? n : 1);
}

void dyn_tk_free(void* p)
{
    atomic_load_explicit(&tk_free_fn, memory_order_relaxed)(p);
}
