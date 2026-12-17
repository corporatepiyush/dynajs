#ifndef JOBQK_OOM_H
#define JOBQK_OOM_H
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include <stdlib.h>
void* jq_t_malloc(size_t n);
void* jq_t_calloc(size_t a, size_t b);
void* jq_t_realloc(void* p, size_t n);
#define malloc jq_t_malloc
#define calloc jq_t_calloc
#define realloc jq_t_realloc
#endif
