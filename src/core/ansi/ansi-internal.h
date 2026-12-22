#ifndef ANSI_INTERNAL_H
#define ANSI_INTERNAL_H

#include "../dyn-ansi.h"

typedef struct {
    char* p;
    size_t cap, n;
} aw_t;

static inline void aw_init(aw_t* w, char* p, size_t cap)
{
    w->p = p;
    w->cap = p ? cap : 0;
    w->n = 0;
}

static inline void aw_c(aw_t* w, char c)
{
    if (w->n < w->cap)
        w->p[w->n] = c;
    w->n++;
}

static inline void aw_mem(aw_t* w, const void* s, size_t n)
{
    if (w->n < w->cap)
        __builtin_memcpy(w->p + w->n, s, n < w->cap - w->n ? n : w->cap - w->n);
    w->n += n;
}

static inline void aw_str(aw_t* w, const char* s)
{
    aw_mem(w, s, __builtin_strlen(s));
}

static inline void aw_u(aw_t* w, unsigned v)
{
    char t[10];
    int k = 0;
    do {
        t[k++] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    while (k)
        aw_c(w, t[--k]);
}

static inline ptrdiff_t aw_done(const aw_t* w)
{
    return (ptrdiff_t)w->n;
}

int ansi_text_ok(const uint8_t* p, size_t n);
size_t ansi_u8len(const uint8_t* p, size_t avail, int* valid);

#endif
