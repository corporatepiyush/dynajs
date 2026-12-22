#include "core/dyn-tensork.h"
#include "st_model.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
    const uint8_t* p;
    size_t n, i;
} byte_rng_t;

static unsigned byte_u(void* ctx, unsigned n)
{
    byte_rng_t* r = (byte_rng_t*)ctx;
    unsigned v = r->n ? r->p[r->i % r->n] : 0;
    r->i++;
    return n ? v % n : 0;
}

static void compare(const uint8_t* img, size_t len)
{
    stm_t m;
    tk_st_t* st = NULL;
    int rc;
    size_t i, cur = 0;
    stm_parse(img, len, &m);
    rc = tk_st_parse(img, len, &st);
    if ((rc == TK_OK) != (m.ok != 0))
        abort();
    if (rc != TK_OK) {
        if (st)
            abort();
        stm_free(&m);
        return;
    }
    if (tk_st_count(st) != m.n)
        abort();
    for (i = 0; i < tk_st_count(st); i++) {
        const tk_st_tensor_t* t = tk_st_at(st, i);
        if (t->begin != cur || t->end < t->begin || t->end > len || tk_st_find(st, t->name, t->name_len) == NULL)
            abort();
        cur = (size_t)t->end;
    }
    tk_st_free(st);
    stm_free(&m);
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    if (size < 2 || size > 65536)
        return 0;
    if ((data[0] & 3) == 0) {
        compare(data + 1, size - 1);
    } else if ((data[0] & 3) == 1) {
        size_t hl = size - 1;
        uint8_t* img = (uint8_t*)malloc(8 + hl + 64);
        if (!img)
            abort();
        size_t i, pad = data[0] >> 2;
        uint64_t v = hl;
        for (i = 0; i < 8; i++)
            img[i] = (uint8_t)(v >> (8 * i));
        memcpy(img + 8, data + 1, hl);
        memset(img + 8 + hl, 0, 64);
        compare(img, 8 + hl + (pad & 63));
        free(img);
    } else {
        byte_rng_t br;
        stg_rng_t g;
        stm_t tr;
        size_t len, i;
        uint8_t* img;
        tk_st_t* st = NULL;
        br.p = data + 1;
        br.n = size - 1;
        br.i = 0;
        g.u = byte_u;
        g.ctx = &br;
        img = stg_build(&g, &len, &tr);
        if (tk_st_parse(img, len, &st) != TK_OK || tk_st_count(st) != tr.n)
            abort();
        for (i = 0; i < tr.n; i++) {
            const tk_st_tensor_t* t = tk_st_find(st, tr.t[i].name, tr.t[i].nl);
            if (!t || t->begin != tr.t[i].b || t->end != tr.t[i].e || t->ndim != tr.t[i].ndim)
                abort();
        }
        tk_st_free(st);
        if ((data[0] & 3) == 3 && len > 9) {
            uint8_t at = byte_u(&br, (unsigned)(len > 255 ? 255 : len));
            img[at] ^= (uint8_t)(1u << byte_u(&br, 8));
            compare(img, len);
        }
        stm_free(&tr);
        free(img);
    }
    return 0;
}
