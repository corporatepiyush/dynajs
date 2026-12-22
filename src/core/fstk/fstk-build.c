#include "fstk-node.h"
#include "../dyn-hash.h"

#include <stdlib.h>

typedef struct {
    uint64_t out;
    uint32_t target;
    uint8_t label;
} barc_t;

typedef struct {
    uint64_t fout;
    uint32_t arc0;
    uint8_t final;
} bframe_t;

struct fstk_builder {
    uint8_t* img;
    size_t len, cap;
    barc_t* arcs;
    size_t narcs, arcs_cap;
    bframe_t* frames;
    size_t frames_cap;
    uint8_t* prev;
    size_t prev_len, prev_cap;
    uint64_t* slots;
    size_t nslots, used;
    uint64_t n_terms;
    uint32_t n_nodes, max_len;
    size_t max_term, max_image;
    int err, done;
};

static int reserve(void** p, size_t* cap, size_t need, size_t elem)
{
    size_t n = *cap ? *cap : 16, bytes;
    void* q;
    if (need <= *cap)
        return 0;
    while (n < need)
        n += n / 2;
    if (__builtin_mul_overflow(n, elem, &bytes))
        return -1;
    q = realloc(*p, bytes);
    if (!q)
        return -1;
    *p = q;
    *cap = n;
    return 0;
}

#define RESERVE(b, field, cap, need) reserve((void**)&(b)->field, &(b)->cap, (need), sizeof *(b)->field)

fstk_builder_t* fstk_builder_new(const fstk_limits_t* limits)
{
    fstk_builder_t* b = calloc(1, sizeof *b);
    if (!b)
        return NULL;
    b->max_term = limits && limits->max_term && limits->max_term < FSTK_MAX_TERM ? limits->max_term : FSTK_MAX_TERM;
    b->max_image = limits && limits->max_image && limits->max_image < FSTK_MAX_IMAGE ? limits->max_image : FSTK_MAX_IMAGE;
    b->nslots = 64;
    b->slots = calloc(b->nslots, sizeof *b->slots);
    if (!b->slots || RESERVE(b, img, cap, FSTK_HDR + 64) || RESERVE(b, frames, frames_cap, 16)
        || RESERVE(b, arcs, arcs_cap, 16) || RESERVE(b, prev, prev_cap, 16)) {
        fstk_builder_free(b);
        return NULL;
    }
    b->len = FSTK_HDR;
    memset(&b->frames[0], 0, sizeof b->frames[0]);
    return b;
}

void fstk_builder_free(fstk_builder_t* b)
{
    if (!b)
        return;
    free(b->img);
    free(b->arcs);
    free(b->frames);
    free(b->prev);
    free(b->slots);
    free(b);
}

static inline uint64_t mix(uint64_t h, uint64_t v)
{
    h = (h ^ v) * 0x9E3779B97F4A7C15ULL;
    return h ^ (h >> 29);
}

static int same_node(const fstk_builder_t* b, uint32_t addr, const bframe_t* f, const barc_t* a, size_t n)
{
    fstk_node_t node;
    size_t i;
    uint32_t t;
    if (fstk_decode(b->img + FSTK_HDR, addr, &node) || node.final != f->final || node.fout != f->fout || node.narcs != n)
        return 0;
    for (i = 0; i < n; i++) {
        if (fstk_label(&node, (unsigned)i) != a[i].label || fstk_out(&node, (unsigned)i) != a[i].out
            || fstk_target(&node, (unsigned)i, &t) || t != a[i].target)
            return 0;
    }
    return 1;
}

static unsigned width_of(uint64_t v)
{
    unsigned w = 0;
    for (; v; v >>= 8)
        w++;
    return w;
}

static int emit_node(fstk_builder_t* b, const bframe_t* f, const barc_t* a, size_t n, uint32_t* addr)
{
    uint32_t start = (uint32_t)(b->len - FSTK_HDR);
    uint64_t maxd = 0, maxo = f->fout;
    unsigned tw, ow, has_fout = f->fout != 0, has_w = n || has_fout, chain;
    size_t i, size;
    uint8_t* p;

    for (i = 0; i < n; i++) {
        if (start - a[i].target > maxd)
            maxd = start - a[i].target;
        if (a[i].out > maxo)
            maxo = a[i].out;
    }
    tw = width_of(maxd);
    ow = width_of(maxo);
    chain = n == 1 && !f->final && !a[0].out && a[0].label < 0x80 && maxd == 1;
    size = chain ? 1 : 1 + (n >= FSTK_COUNT_EXT) + has_w + (has_fout ? ow : 0) + n * (1 + tw + ow);
    if (b->len + size > b->max_image)
        return FSTK_E_LIMIT;
    if (RESERVE(b, img, cap, b->len + size))
        return FSTK_E_NOMEM;
    p = b->img + b->len;
    if (chain) {
        *p++ = (uint8_t)(FSTK_CHAIN | a[0].label);
    } else {
        for (i = 0; i < n; i++, p += ow)
            fstk_wr(p, a[i].out, ow);
        for (i = 0; i < n; i++, p += tw)
            fstk_wr(p, start - a[i].target, tw);
        for (i = 0; i < n; i++)
            *p++ = a[i].label;
        if (has_fout) {
            fstk_wr(p, f->fout, ow);
            p += ow;
        }
        if (has_w)
            *p++ = (uint8_t)((tw << 4) | ow);
        if (n >= FSTK_COUNT_EXT)
            *p++ = (uint8_t)(n - FSTK_COUNT_EXT);
        *p++ = (uint8_t)((f->final ? FSTK_FINAL : 0) | (has_fout ? FSTK_HAS_FOUT : 0)
            | (n < FSTK_COUNT_EXT ? n : FSTK_COUNT_EXT));
    }
    b->len += size;
    b->n_nodes++;
    *addr = start + (uint32_t)size - 1;
    return FSTK_OK;
}

static int grow_register(fstk_builder_t* b)
{
    size_t n, i, j;
    uint64_t* s;
    if (__builtin_mul_overflow(b->nslots, (size_t)2, &n))
        return -1;
    s = calloc(n, sizeof(uint64_t));
    if (!s)
        return -1;
    for (i = 0; i < b->nslots; i++) {
        if (!b->slots[i])
            continue;
        for (j = (size_t)(b->slots[i] >> 32) & (n - 1); s[j]; j = (j + 1) & (n - 1))
            ;
        s[j] = b->slots[i];
    }
    free(b->slots);
    b->slots = s;
    b->nslots = n;
    return 0;
}

static int freeze(fstk_builder_t* b, size_t depth, uint32_t* addr)
{
    const bframe_t* f = &b->frames[depth];
    const barc_t* a = b->arcs + f->arc0;
    size_t n = b->narcs - f->arc0, i, j = 0;
    uint64_t h = mix(f->fout, ((uint64_t)n << 1) | f->final);
    uint32_t tag;
    int rc;

    if (depth) {
        for (i = 0; i < n; i++)
            h = mix(mix(h, ((uint64_t)a[i].target << 8) | a[i].label), a[i].out);
        tag = (uint32_t)(h >> 32);
        if ((b->used + 1) * 4 > b->nslots * 3 && grow_register(b))
            return FSTK_E_NOMEM;
        for (j = tag & (b->nslots - 1); b->slots[j]; j = (j + 1) & (b->nslots - 1)) {
            if ((uint32_t)(b->slots[j] >> 32) != tag)
                continue;
            *addr = (uint32_t)b->slots[j] - 1;
            if (same_node(b, *addr, f, a, n)) {
                b->narcs = f->arc0;
                return FSTK_OK;
            }
        }
    }
    rc = emit_node(b, f, a, n, addr);
    if (rc)
        return rc;
    if (depth) {
        b->slots[j] = (h & 0xFFFFFFFF00000000ULL) | ((uint64_t)*addr + 1);
        b->used++;
    }
    b->narcs = f->arc0;
    return FSTK_OK;
}

static int freeze_below(fstk_builder_t* b, size_t keep)
{
    size_t d;
    uint32_t addr = 0;
    for (d = b->prev_len; d > keep; d--) {
        int rc = freeze(b, d, &addr);
        if (rc)
            return rc;
        b->arcs[b->narcs - 1].target = addr;
    }
    return FSTK_OK;
}

static uint64_t push_outputs(fstk_builder_t* b, size_t p, uint64_t value)
{
    size_t d, i, end;
    for (d = 0; d < p; d++) {
        barc_t* a = &b->arcs[b->frames[d + 1].arc0 - 1];
        uint64_t common = a->out < value ? a->out : value, rest = a->out - common;
        a->out = common;
        value -= common;
        if (!rest)
            continue;
        end = d + 1 < p ? b->frames[d + 2].arc0 : b->narcs;
        for (i = b->frames[d + 1].arc0; i < end; i++)
            b->arcs[i].out += rest;
        if (b->frames[d + 1].final)
            b->frames[d + 1].fout += rest;
    }
    return value;
}

int fstk_builder_add(fstk_builder_t* b, const uint8_t* term, size_t len, uint64_t value)
{
    size_t p = 0, d, lim;
    int rc;

    if (b->err)
        return b->err;
    if (b->done || (!term && len))
        return FSTK_E_ARG;
    if (len > b->max_term || b->n_terms >= UINT32_MAX - 1)
        return FSTK_E_LIMIT;
    if (b->n_terms) {
        lim = len < b->prev_len ? len : b->prev_len;
        while (p < lim && term[p] == b->prev[p])
            p++;
        if (p == len || (p < b->prev_len && term[p] < b->prev[p]))
            return FSTK_E_ORDER;
    }
    if (RESERVE(b, frames, frames_cap, len + 1) || RESERVE(b, prev, prev_cap, len)
        || RESERVE(b, arcs, arcs_cap, b->narcs + (len - p)))
        return b->err = FSTK_E_NOMEM;
    rc = freeze_below(b, p);
    if (rc)
        return b->err = rc;
    value = push_outputs(b, p, value);
    if (len == p) {
        b->frames[0].final = 1;
        b->frames[0].fout = value;
    } else {
        for (d = p; d < len; d++) {
            barc_t* a = &b->arcs[b->narcs++];
            a->label = term[d];
            a->out = d == p ? value : 0;
            a->target = 0;
            b->frames[d + 1].arc0 = (uint32_t)b->narcs;
            b->frames[d + 1].fout = 0;
            b->frames[d + 1].final = d + 1 == len;
        }
        memcpy(b->prev + p, term + p, len - p);
    }
    b->prev_len = len;
    b->n_terms++;
    if (len > b->max_len)
        b->max_len = (uint32_t)len;
    return FSTK_OK;
}

int fstk_builder_finish(fstk_builder_t* b, uint8_t** image, size_t* image_len)
{
    uint32_t addr = 0, crc;
    uint8_t* shrunk;
    int rc;

    if (b->err)
        return b->err;
    if (b->done || !image || !image_len)
        return FSTK_E_ARG;
    rc = freeze_below(b, 0);
    if (!rc)
        rc = freeze(b, 0, &addr);
    if (rc)
        return b->err = rc;
    memcpy(b->img, FSTK_MAGIC, 8);
    fstk_wr(b->img + 8, b->n_terms, 8);
    fstk_wr(b->img + 16, b->n_nodes, 4);
    fstk_wr(b->img + 20, b->max_len, 4);
    fstk_wr(b->img + 24, b->len - FSTK_HDR, 8);
    crc = dyn_crc32c(b->img, 32);
    crc = dyn_crc32c_update(crc, b->img + FSTK_HDR, b->len - FSTK_HDR);
    fstk_wr(b->img + 32, crc, 4);
    fstk_wr(b->img + 36, 0, 4);
    shrunk = realloc(b->img, b->len);
    if (shrunk)
        b->img = shrunk;
    *image = b->img;
    *image_len = b->len;
    b->img = NULL;
    b->done = 1;
    return FSTK_OK;
}
