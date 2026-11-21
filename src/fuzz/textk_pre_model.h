#ifndef TEXTK_PRE_MODEL_H
#define TEXTK_PRE_MODEL_H

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint8_t key[12];
    size_t kn;
    uint32_t val;
} fzk_t;

typedef struct {
    uint32_t* u;
    uint8_t* used;
    uint8_t* ubase;
    size_t cap;
    size_t hi;
} fzb_t;

static int fzk_cmp(const void* a, const void* b)
{
    const fzk_t *x = a, *y = b;
    size_t m = x->kn < y->kn ? x->kn : y->kn;
    int c = memcmp(x->key, y->key, m);
    return c ? c : (x->kn < y->kn ? -1 : x->kn > y->kn);
}

static int fzb_place(fzb_t* b, const fzk_t* k, size_t lo, size_t hi, size_t depth, size_t pos)
{
    uint8_t labels[257];
    size_t starts[258], nl = 0, i, base;
    int term = 0;
    for (i = lo; i < hi; i++) {
        if (k[i].kn == depth) {
            term = 1;
            continue;
        }
        if (nl == 0 || labels[nl - 1] != k[i].key[depth]) {
            labels[nl] = k[i].key[depth];
            starts[nl++] = i;
        }
    }
    starts[nl] = hi;
    for (base = 1;; base++) {
        int ok = 1;
        size_t q;
        if (base >= b->cap)
            return 0;
        if (b->ubase[base])
            continue;
        if (term && b->used[base])
            ok = 0;
        for (q = 0; ok && q < nl; q++) {
            size_t sl = base ^ labels[q];
            if (sl == 0 || sl >= b->cap || b->used[sl])
                ok = 0;
        }
        if (ok)
            break;
    }
    b->ubase[base] = 1;
    if (term) {
        b->used[base] = 1;
        for (i = lo; i < hi; i++)
            if (k[i].kn == depth) {
                b->u[base] = 0x80000000u | k[i].val;
                break;
            }
        b->u[pos] |= 1u << 8;
        if (base > b->hi)
            b->hi = base;
    }
    b->u[pos] |= (uint32_t)((pos ^ base) << 10);
    for (i = 0; i < nl; i++) {
        size_t sl = base ^ labels[i];
        b->used[sl] = 1;
        b->u[sl] = labels[i];
        if (sl > b->hi)
            b->hi = sl;
    }
    for (i = 0; i < nl; i++)
        if (!fzb_place(b, k, starts[i], starts[i + 1], depth + 1, base ^ labels[i]))
            return 0;
    return 1;
}

static uint8_t* fzp_build(const fzk_t* keys, size_t nk, const uint8_t* norm, size_t nn, size_t* outn)
{
    fzk_t* k;
    fzb_t b;
    uint8_t* out = NULL;
    size_t units, i;
    if (nk > 4096 || nn > 65536)
        return NULL;
    k = calloc(nk + 1, sizeof *k);
    if (!k)
        return NULL;
    memcpy(k, keys, nk * sizeof *k);
    qsort(k, nk, sizeof *k, fzk_cmp);
    b.cap = 8192;
    b.u = calloc(b.cap, 4);
    b.used = calloc(b.cap, 1);
    b.ubase = calloc(b.cap, 1);
    b.hi = 0;
    if (b.u && b.used && b.ubase) {
        b.used[0] = 1;
        if (fzb_place(&b, k, 0, nk, 0, 0)) {
            units = b.hi + 1;
            if (units <= (SIZE_MAX - nn - 8) / 4)
                out = malloc(4 + units * 4 + nn + 1);
            if (out) {
                out[0] = (uint8_t)(units * 4);
                out[1] = (uint8_t)((units * 4) >> 8);
                out[2] = (uint8_t)((units * 4) >> 16);
                out[3] = (uint8_t)((units * 4) >> 24);
                for (i = 0; i < units; i++) {
                    out[4 + 4 * i] = (uint8_t)b.u[i];
                    out[5 + 4 * i] = (uint8_t)(b.u[i] >> 8);
                    out[6 + 4 * i] = (uint8_t)(b.u[i] >> 16);
                    out[7 + 4 * i] = (uint8_t)(b.u[i] >> 24);
                }
                memcpy(out + 4 + units * 4, norm, nn);
                *outn = 4 + units * 4 + nn;
            }
        }
    }
    free(k);
    free(b.u);
    free(b.used);
    free(b.ubase);
    return out;
}

static int fzp_shortest(const fzk_t* keys, size_t nk, const uint8_t* in, size_t il, size_t* which)
{
    size_t i, best = (size_t)-1;
    int hit = 0;
    for (i = 0; i < nk; i++)
        if (keys[i].kn <= il && memcmp(keys[i].key, in, keys[i].kn) == 0 && keys[i].kn < best) {
            best = keys[i].kn;
            *which = i;
            hit = 1;
        }
    return hit;
}

static size_t fzp_clen(uint8_t b)
{
    return b < 0x80u ? 1 : b < 0xE0u ? 2 : b < 0xF0u ? 3 : 4;
}

static size_t fzp_model_normalize(const fzk_t* keys, size_t nk, const uint8_t* norm, const uint8_t* in, size_t il, uint8_t* out, uint32_t* os, uint32_t* oe, int* modified)
{
    uint32_t cs[256], rs[256], re[256];
    int32_t ch[256];
    uint8_t cb[256][4];
    size_t nc = 0, pos = 0, i, k, on = 0, cur = 0, src_n = 0, lastr = 0, lastre = 0;
    uint32_t srcs[256], srce[256];
    *modified = 0;
    while (pos < il && nc < 200) {
        size_t l = fzp_clen(in[pos]), which = 0, oldn = 1, newn = 0, q;
        srcs[src_n] = (uint32_t)pos;
        srce[src_n] = (uint32_t)(pos + l);
        src_n++;
        if (fzp_shortest(keys, nk, in + pos, l, &which) && keys[which].kn == l) {
            const uint8_t* r = norm + keys[which].val;
            size_t at = 0, first = nc;
            *modified = 1;
            while (r[at]) {
                size_t rl = fzp_clen(r[at]);
                memcpy(cb[nc], r + at, rl);
                cs[nc] = (uint32_t)rl;
                ch[nc] = 0;
                nc++;
                newn++;
                at += rl;
            }
            if (newn > oldn)
                for (q = 0; q < newn - oldn; q++)
                    ch[nc - 1 - q] = 1;
            else if (newn < oldn && first > 0)
                ch[first - 1] += (int32_t)newn - (int32_t)oldn;
        } else {
            memcpy(cb[nc], in + pos, l);
            cs[nc] = (uint32_t)l;
            ch[nc] = 0;
            nc++;
        }
        pos += l;
    }
    (void)rs;
    (void)re;
    for (i = 0; i < nc; i++) {
        uint32_t a, b;
        if (ch[i] > 0) {
            a = (uint32_t)lastr;
            b = (uint32_t)lastre;
        } else if (cur < src_n) {
            a = srcs[cur];
            b = srce[cur];
        } else {
            a = (uint32_t)lastr;
            b = (uint32_t)lastre;
        }
        if (ch[i] <= 0) {
            size_t cnt = 1 + (size_t)(-ch[i]);
            while (cnt-- && cur < src_n) {
                lastr = srcs[cur];
                lastre = srce[cur];
                cur++;
            }
        }
        for (k = 0; k < cs[i]; k++) {
            out[on] = cb[i][k];
            os[on] = a;
            oe[on] = b;
            on++;
        }
    }
    return on;
}

#endif
