#include "fstk-node.h"

#include <stdlib.h>

#define BAND (2 * FSTK_MAX_EDITS + 1)

typedef struct {
    uint32_t cp;
    uint8_t need, lo, hi;
} utf8_t;

typedef struct {
    utf8_t u;
    uint32_t ncp;
    uint32_t prev_cp;
    uint8_t row[BAND];
    uint8_t prev[BAND];
} lev_t;

typedef struct {
    fstk_node_t node;
    uint64_t out;
    lev_t lev;
    uint16_t next;
    uint8_t visited;
} frame_t;

struct fstk_iter {
    fstk_t f;
    frame_t* stack;
    uint8_t* key;
    uint32_t* q;
    size_t depth, base;
    uint32_t m;
    unsigned k;
    int fuzzy, trans, err;
};

static int utf8_feed(utf8_t* u, unsigned c)
{
    if (u->need) {
        if (c < u->lo || c > u->hi)
            return -1;
        u->cp = (u->cp << 6) | (c & 0x3Fu);
        u->lo = 0x80;
        u->hi = 0xBF;
        return --u->need == 0;
    }
    if (c < 0x80) {
        u->cp = c;
        return 1;
    }
    u->lo = 0x80;
    u->hi = 0xBF;
    if (c >= 0xC2 && c <= 0xDF) {
        u->need = 1;
        u->cp = c & 0x1Fu;
    } else if (c >= 0xE0 && c <= 0xEF) {
        u->need = 2;
        u->cp = c & 0x0Fu;
        if (c == 0xE0)
            u->lo = 0xA0;
        if (c == 0xED)
            u->hi = 0x9F;
    } else if (c >= 0xF0 && c <= 0xF4) {
        u->need = 3;
        u->cp = c & 0x07u;
        if (c == 0xF0)
            u->lo = 0x90;
        if (c == 0xF4)
            u->hi = 0x8F;
    } else {
        return -1;
    }
    return 0;
}

static void lev_start(const fstk_iter_t* it, lev_t* s)
{
    unsigned t, k = it->k;
    memset(s, 0, sizeof *s);
    memset(s->prev, (int)k + 1, sizeof s->prev);
    for (t = 0; t < BAND; t++)
        s->row[t] = (uint8_t)(t >= k && t <= 2 * k && t - k <= it->m ? t - k : k + 1);
}

static int lev_step(const fstk_iter_t* it, lev_t* s, uint32_t c)
{
    unsigned t, k = it->k, width = 2 * k + 1, cap = k + 1, alive = 0;
    uint8_t row[BAND];
    int64_t i1 = (int64_t)s->ncp + 1;

    memset(row, (int)cap, sizeof row);
    for (t = 0; t < width; t++) {
        int64_t j = i1 - (int64_t)k + t;
        unsigned v;
        if (j < 0 || j > it->m)
            continue;
        if (j == 0) {
            v = i1 < cap ? (unsigned)i1 : cap;
        } else {
            v = s->row[t] + (unsigned)(it->q[j - 1] != c);
            if (t + 1 < width && s->row[t + 1] + 1u < v)
                v = s->row[t + 1] + 1u;
            if (t > 0 && row[t - 1] + 1u < v)
                v = row[t - 1] + 1u;
            if (it->trans && s->ncp && j >= 2 && c == it->q[j - 2] && s->prev_cp == it->q[j - 1] && s->prev[t] + 1u < v)
                v = s->prev[t] + 1u;
            if (v > cap)
                v = cap;
        }
        row[t] = (uint8_t)v;
        alive |= v <= k;
    }
    memcpy(s->prev, s->row, sizeof s->prev);
    memcpy(s->row, row, sizeof s->row);
    s->prev_cp = c;
    s->ncp = (uint32_t)i1;
    return (int)alive;
}

static unsigned lev_distance(const fstk_iter_t* it, const lev_t* s)
{
    int64_t t = (int64_t)it->m - s->ncp + it->k;
    return t < 0 || t > 2 * (int64_t)it->k ? it->k + 1 : s->row[t];
}

static int push(fstk_iter_t* it, uint32_t addr, uint64_t out)
{
    frame_t* fr = &it->stack[it->depth];
    if (fstk_decode(it->f.body, addr, &fr->node))
        return -1;
    fr->out = out;
    fr->next = 0;
    fr->visited = 0;
    it->depth++;
    return 0;
}

/* One allocation holds the iterator, its frame stack, the decoded query and the key buffer. */
static fstk_iter_t* iter_new(const fstk_t* f, size_t base, size_t query_cap)
{
    size_t frames = base <= f->max_len ? f->max_len - base + 1 : 0;
    size_t bytes = sizeof(fstk_iter_t) + frames * sizeof(frame_t) + query_cap * sizeof(uint32_t) + f->max_len + 1;
    fstk_iter_t* it = calloc(1, bytes);
    if (!it)
        return NULL;
    it->f = *f;
    it->stack = (frame_t*)(void*)(it + 1);
    it->q = (uint32_t*)(void*)(it->stack + frames);
    it->key = (uint8_t*)(it->q + query_cap);
    it->base = base;
    return it;
}

int fstk_prefix(const fstk_t* f, const uint8_t* prefix, size_t len, fstk_iter_t** out)
{
    fstk_node_t n;
    fstk_iter_t* it;
    uint64_t sum = 0;
    uint32_t addr;
    size_t i;

    if (!out)
        return FSTK_E_ARG;
    *out = NULL;
    if (!f || !f->body || (!prefix && len))
        return FSTK_E_ARG;
    it = iter_new(f, len <= f->max_len ? len : (size_t)f->max_len + 1, 0);
    if (!it)
        return FSTK_E_NOMEM;
    *out = it;
    if (len > f->max_len)
        return FSTK_OK;
    if (len)
        memcpy(it->key, prefix, len);
    addr = (uint32_t)(f->body_len - 1);
    for (i = 0; i < len; i++) {
        int k;
        if (fstk_decode(f->body, addr, &n))
            goto bad;
        k = fstk_find(&n, prefix[i]);
        if (k < 0)
            return FSTK_OK;
        sum += fstk_out(&n, (unsigned)k);
        if (fstk_target(&n, (unsigned)k, &addr))
            goto bad;
    }
    if (push(it, addr, sum))
        goto bad;
    return FSTK_OK;
bad:
    fstk_iter_free(it);
    *out = NULL;
    return FSTK_E_FORMAT;
}

int fstk_fuzzy(const fstk_t* f, const uint8_t* query, size_t len, unsigned max_edits, int transpositions, fstk_iter_t** out)
{
    utf8_t u = { 0, 0, 0, 0 };
    fstk_iter_t* it;
    size_t i;

    if (!out)
        return FSTK_E_ARG;
    *out = NULL;
    if (!f || !f->body || (!query && len) || max_edits > FSTK_MAX_EDITS)
        return FSTK_E_ARG;
    if (len > FSTK_MAX_TERM)
        return FSTK_E_LIMIT;
    it = iter_new(f, 0, len);
    if (!it)
        return FSTK_E_NOMEM;
    for (i = 0; i < len; i++) {
        int r = utf8_feed(&u, query[i]);
        if (r < 0)
            break;
        if (r)
            it->q[it->m++] = u.cp;
    }
    if (i < len || u.need) {
        fstk_iter_free(it);
        return FSTK_E_UTF8;
    }
    it->fuzzy = 1;
    it->trans = transpositions != 0;
    it->k = max_edits;
    if (push(it, (uint32_t)(f->body_len - 1), 0)) {
        fstk_iter_free(it);
        return FSTK_E_FORMAT;
    }
    lev_start(it, &it->stack[0].lev);
    *out = it;
    return FSTK_OK;
}

int fstk_iter_next(fstk_iter_t* it, size_t max_steps, fstk_hit_t* hit)
{
    size_t steps = 0;

    if (!it || !hit)
        return FSTK_E_ARG;
    if (it->err)
        return it->err;
    while (it->depth) {
        frame_t* fr = &it->stack[it->depth - 1];
        size_t klen = it->base + it->depth - 1;
        lev_t lev;
        uint32_t target;
        unsigned i, c;

        if (!fr->visited) {
            fr->visited = 1;
            if (fr->node.final) {
                unsigned d = it->fuzzy ? lev_distance(it, &fr->lev) : 0;
                if (!it->fuzzy || (!fr->lev.u.need && d <= it->k)) {
                    hit->term = it->key;
                    hit->len = klen;
                    hit->value = fr->out + fr->node.fout;
                    hit->distance = d;
                    return FSTK_HIT;
                }
            }
        }
        if (fr->next >= fr->node.narcs) {
            it->depth--;
            continue;
        }
        if (max_steps && steps++ >= max_steps)
            return FSTK_MORE;
        i = fr->next++;
        c = fstk_label(&fr->node, i);
        if (it->fuzzy) {
            int r;
            lev = fr->lev;
            r = utf8_feed(&lev.u, c);
            if (r < 0 || (r && !lev_step(it, &lev, lev.u.cp)))
                continue;
        }
        if (klen >= it->f.max_len || fstk_target(&fr->node, i, &target)
            || push(it, target, fr->out + fstk_out(&fr->node, i)))
            return it->err = FSTK_E_FORMAT;
        it->key[klen] = (uint8_t)c;
        if (it->fuzzy)
            it->stack[it->depth - 1].lev = lev;
    }
    return FSTK_DONE;
}

void fstk_iter_free(fstk_iter_t* it)
{
    free(it);
}
