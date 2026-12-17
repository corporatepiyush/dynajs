#include "mk-base.h"

#include <stdlib.h>

int mk_ct_eq(const uint8_t* a, const uint8_t* b, size_t n)
{
    uint8_t d = 0;
    size_t i;
    for (i = 0; i < n; i++)
        d = (uint8_t)(d | (a[i] ^ b[i]));
    return d == 0;
}

void mk_wipe(void* p, size_t n)
{
    volatile uint8_t* v = (volatile uint8_t*)p;
    size_t i;
    for (i = 0; i < n; i++)
        v[i] = 0;
}

int mk_key_zero(const uint8_t k[32])
{
    uint8_t d = 0;
    size_t i;
    for (i = 0; i < 32; i++)
        d |= k[i];
    return d == 0;
}

void* mk_realloc_arr(void* old, size_t n, size_t esz)
{
    size_t bytes;
    if (esz && n > SIZE_MAX / esz)
        return NULL;
    bytes = n * esz;
    return realloc(old, bytes ? bytes : 1);
}

void* mk_calloc_arr(size_t n, size_t esz)
{
    if (esz && n > SIZE_MAX / esz)
        return NULL;
    return calloc(n ? n : 1, esz ? esz : 1);
}
