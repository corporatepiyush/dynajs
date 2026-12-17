#ifndef IMG_ALLOC_H
#define IMG_ALLOC_H

#include <stdio.h>
#include <stdlib.h>

static void ima_die(const char* what)
{
    fprintf(stderr, "img-alloc: %s\n", what);
    abort();
}

static size_t ima_mul(size_t a, size_t b)
{
    if (b && a > (size_t)-1 / b)
        ima_die("size overflow");
    return a * b;
}

static size_t ima_mul3(size_t a, size_t b, size_t c)
{
    return ima_mul(ima_mul(a, b), c);
}

static void* ima_malloc(size_t n)
{
    void* p = malloc(n ? n : 1);
    if (!p)
        ima_die("out of memory");
    return p;
}

static void* ima_calloc(size_t a, size_t b)
{
    void* p = calloc(a ? a : 1, b ? b : 1);
    if (!p)
        ima_die("out of memory");
    return p;
}

static void* ima_realloc(void* q, size_t n)
{
    void* p = realloc(q, n ? n : 1);
    if (!p)
        ima_die("out of memory");
    return p;
}

#endif
