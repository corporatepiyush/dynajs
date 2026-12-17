#ifndef FSTK_OOM_H
#define FSTK_OOM_H
#include <stdlib.h>
void* fstk_t_malloc(size_t n);
void* fstk_t_calloc(size_t a, size_t b);
void* fstk_t_realloc(void* p, size_t n);
void fstk_t_free(void* p);
#define malloc fstk_t_malloc
#define calloc fstk_t_calloc
#define realloc fstk_t_realloc
#define free fstk_t_free
#endif
