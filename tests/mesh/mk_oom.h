#ifndef MK_OOM_H
#define MK_OOM_H
/* routes every allocation of the meshk sources through the counting shim in test_meshk_oom.c */
#include <stdlib.h>
#include <string.h>
void* mo_malloc(size_t n);
void* mo_calloc(size_t n, size_t m);
void* mo_realloc(void* p, size_t n);
void mo_free(void* p);
#define malloc mo_malloc
#define calloc mo_calloc
#define realloc mo_realloc
#define free mo_free
#endif
