#ifndef DS_SA_BUF_H
#define DS_SA_BUF_H
#include "sa.h"

typedef struct {
    uint8_t* p;
    size_t n, cap, r;
    uint64_t budget;
} sa_buf;

static int sa_buf_put(void* ud, const uint8_t* p, size_t n)
{
    sa_buf* b = (sa_buf*)ud;
    if (b->n + n > b->cap) {
        size_t nc = b->cap ? b->cap : 64;
        uint8_t* q;
        while (nc < b->n + n)
            nc *= 2;
        q = (uint8_t*)realloc(b->p, nc);
        if (!q)
            return -1;
        b->p = q;
        b->cap = nc;
    }
    memcpy(b->p + b->n, p, n);
    b->n += n;
    return 0;
}

static int sa_buf_get(void* ud, uint8_t* p, size_t n)
{
    sa_buf* b = (sa_buf*)ud;
    if (n > b->n - b->r)
        return -1;
    memcpy(p, b->p + b->r, n);
    b->r += n;
    return 0;
}

static size_t sa_buf_left(void* ud)
{
    sa_buf* b = (sa_buf*)ud;
    return b->n - b->r;
}

static int sa_buf_charge(void* ud, uint64_t n)
{
    sa_buf* b = (sa_buf*)ud;
    if (n > b->budget)
        return -1;
    b->budget -= n;
    return 0;
}

static void sa_buf_rewind(sa_buf* b)
{
    b->r = 0;
    b->budget = (uint64_t)1 << 32;
}

static dyn_ds_sink sa_sink_mk(sa_buf* b)
{
    dyn_ds_sink s = { b, sa_buf_put };
    return s;
}

static dyn_ds_source sa_src_mk(sa_buf* b)
{
    dyn_ds_source s = { b, sa_buf_get, sa_buf_left, sa_buf_charge };
    sa_buf_rewind(b);
    return s;
}
#endif
