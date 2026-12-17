#ifndef KV_OOM_H
#define KV_OOM_H
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#include <stdlib.h>
void* kv_t_malloc(size_t n);
void* kv_t_calloc(size_t a, size_t b);
void* kv_t_realloc(void* p, size_t n);
#define malloc kv_t_malloc
#define calloc kv_t_calloc
#define realloc kv_t_realloc
#endif
