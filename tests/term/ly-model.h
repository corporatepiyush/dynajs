#ifndef LY_MODEL_H
#define LY_MODEL_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dyn-layout.h"

typedef struct {
    uint32_t (*below)(void* ud, uint32_t n);
    void* ud;
} lym_src_t;

__extension__ typedef __int128 lym_i128;

static void* lym_calloc(size_t n, size_t sz)
{
    void* p;
    if (sz && n > (size_t)-1 / sz)
        abort();
    p = calloc(n ? n : 1, sz ? sz : 1);
    if (!p)
        abort();
    return p;
}


static uint32_t lym_r(lym_src_t* s, uint32_t n)
{
    return n ? s->below(s->ud, n) : 0;
}

static void lym_size(lym_src_t* s, ly_size_t* z, int big, int fillish)
{
    uint32_t k = lym_r(s, fillish ? 7 : 4);
    int32_t cap = big ? LY_SIZE_MAX : 40;
    memset(z, 0, sizeof *z);
    z->kind = (uint8_t)(k >= 4 ? LY_FILL : k);
    switch (z->kind) {
    case LY_FIXED:
        z->a = big && lym_r(s, 2) ? (int32_t)(LY_SIZE_MAX - lym_r(s, 3)) : (int32_t)lym_r(s, (uint32_t)cap + 1);
        break;
    case LY_PERCENT:
        z->a = (int32_t)lym_r(s, 101);
        break;
    case LY_RATIO:
        z->b = big && lym_r(s, 2) ? (int32_t)(LY_SIZE_MAX - lym_r(s, 3)) : (int32_t)(1 + lym_r(s, 12));
        z->a = (int32_t)lym_r(s, (uint32_t)z->b + 1);
        break;
    default:
        z->a = lym_r(s, 6) == 0 ? (int32_t)lym_r(s, LY_WEIGHT_MAX + 1) : lym_r(s, 5) == 0 ? 0 : (int32_t)(1 + lym_r(s, 4));
        break;
    }
    z->min = lym_r(s, 4) == 0 ? (int32_t)lym_r(s, (uint32_t)(big ? LY_SIZE_MAX : 12) + 1) : 0;
    z->max = LY_NO_MAX;
    if (lym_r(s, 4) == 0)
        z->max = z->min + (int32_t)lym_r(s, (uint32_t)(big ? 1000 : 30) + 1);
}

static size_t lym_gen(lym_src_t* s, ly_node_t* nd, size_t cap, int big)
{
    size_t n = 1 + lym_r(s, (uint32_t)cap), i;
    for (i = 0; i < n; i++) {
        ly_node_t* p = &nd[i];
        memset(p, 0, sizeof *p);
        p->parent = i == 0 ? -1 : lym_r(s, 2) ? (int32_t)(i - 1) : (int32_t)lym_r(s, (uint32_t)i);
        lym_size(s, &p->main, big, 1);
        lym_size(s, &p->cross, big, 1);
        p->dir = (uint8_t)lym_r(s, 2);
        p->justify = (uint8_t)lym_r(s, 6);
        p->align = (uint8_t)lym_r(s, 3);
        p->align_self = lym_r(s, 4) == 0 ? (uint8_t)lym_r(s, 3) : (uint8_t)LY_INHERIT;
        p->border = (uint8_t)(lym_r(s, 3) == 0 ? lym_r(s, 16) : 0);
        if (lym_r(s, 3) == 0) {
            int j;
            for (j = 0; j < 4; j++)
                p->pad[j] = (int32_t)lym_r(s, 4);
        }
        p->gap = lym_r(s, 3) == 0 ? (int32_t)lym_r(s, 4) : 0;
        if (big && lym_r(s, 8) == 0)
            p->gap = (int32_t)(LY_SIZE_MAX - lym_r(s, 3));
    }
    return n;
}

typedef struct {
    int64_t x, y, w, h;
} lym_rect_t;

static int64_t lym_clamp(int64_t v, int64_t lo, int64_t hi)
{
    if (hi >= 0 && v > hi)
        v = hi;
    return v < lo ? lo : v;
}

static int64_t lym_fdiv(lym_i128 a, lym_i128 b, int64_t* rem)
{
    lym_i128 q = a / b;
    *rem = (int64_t)(a - q * b);
    return (int64_t)q;
}

static void lym_units(int64_t* val, const int64_t* rem, int* eligible, size_t m, int64_t units)
{
    while (units-- > 0) {
        size_t i, best = m;
        for (i = 0; i < m; i++)
            if (eligible[i] && (best == m || rem[i] > rem[best]))
                best = i;
        if (best == m)
            return;
        val[best]++;
        eligible[best] = 0;
    }
}

static void lym_water(const ly_size_t* z, size_t k, int64_t R, int64_t* out)
{
    int frozen[64] = { 0 };
    int64_t used = 0, rem[64], tot = 0, num, den;
    int elig[64], changed = 1;
    size_t i;
    for (i = 0; i < k; i++) {
        out[i] = 0;
        rem[i] = 0;
        elig[i] = 0;
        if (z[i].kind != LY_FILL) {
            frozen[i] = 1;
            continue;
        }
        if (z[i].a == 0) {
            frozen[i] = 1;
            out[i] = z[i].min;
            used += out[i];
        }
    }
    num = 0;
    den = 0;
    while (changed) {
        lym_i128 adj = 0;
        int viol_lo = 0, viol_hi = 0;
        den = 0;
        changed = 0;
        for (i = 0; i < k; i++)
            if (z[i].kind == LY_FILL && !frozen[i])
                den += z[i].a;
        if (!den)
            break;
        num = R - used;
        for (i = 0; i < k; i++) {
            lym_i128 t, lo, hi;
            if (z[i].kind != LY_FILL || frozen[i])
                continue;
            t = (lym_i128)num * z[i].a;
            lo = (lym_i128)z[i].min * den;
            hi = (lym_i128)z[i].max * den;
            if (t < lo) {
                viol_lo = 1;
                adj += lo - t;
            } else if (z[i].max >= 0 && t > hi) {
                viol_hi = 1;
                adj -= t - hi;
            }
        }
        if (!viol_lo && !viol_hi)
            break;
        for (i = 0; i < k; i++) {
            lym_i128 t, lo, hi;
            if (z[i].kind != LY_FILL || frozen[i])
                continue;
            t = (lym_i128)num * z[i].a;
            lo = (lym_i128)z[i].min * den;
            hi = (lym_i128)z[i].max * den;
            if (t < lo && adj >= 0) {
                frozen[i] = 1;
                out[i] = z[i].min;
                used += out[i];
                changed = 1;
            } else if (z[i].max >= 0 && t > hi && adj <= 0) {
                frozen[i] = 1;
                out[i] = z[i].max;
                used += out[i];
                changed = 1;
            }
        }
    }
    if (!den) {
        for (i = 0; i < k; i++)
            if (z[i].kind == LY_FILL && !frozen[i])
                out[i] = 0;
        return;
    }
    for (i = 0; i < k; i++) {
        if (z[i].kind != LY_FILL || frozen[i])
            continue;
        out[i] = lym_fdiv((lym_i128)num * z[i].a, den, &rem[i]);
        elig[i] = rem[i] > 0;
    }
    for (i = 0; i < k; i++)
        if (z[i].kind == LY_FILL)
            tot += out[i];
    lym_units(out, rem, elig, k, R - tot);
}

static void lym_dist(int64_t L, size_t m, int around, int64_t* out)
{
    int64_t w[70], wt = 0, rem[70], used = 0;
    int elig[70];
    size_t i;
    for (i = 0; i < m; i++) {
        w[i] = around && i != 0 && i != m - 1 ? 2 : 1;
        wt += w[i];
    }
    for (i = 0; i < m; i++) {
        out[i] = lym_fdiv((lym_i128)L * w[i], wt, &rem[i]);
        elig[i] = rem[i] > 0;
        used += out[i];
    }
    lym_units(out, rem, elig, m, L - used);
}

static void lym_inner(const ly_node_t* nd, const lym_rect_t* b, lym_rect_t* in)
{
    int64_t l = (nd->border & LY_B_LEFT ? 1 : 0) + nd->pad[3], r = (nd->border & LY_B_RIGHT ? 1 : 0) + nd->pad[1];
    int64_t t = (nd->border & LY_B_TOP ? 1 : 0) + nd->pad[0], bo = (nd->border & LY_B_BOTTOM ? 1 : 0) + nd->pad[2];
    in->x = b->x + (l < b->w ? l : b->w);
    in->y = b->y + (t < b->h ? t : b->h);
    in->w = b->w - l - r > 0 ? b->w - l - r : 0;
    in->h = b->h - t - bo > 0 ? b->h - t - bo : 0;
}

static int64_t lym_base(const ly_size_t* z, int64_t total)
{
    int64_t v = 0;
    if (z->kind == LY_FIXED)
        v = z->a;
    else if (z->kind == LY_PERCENT)
        v = total * z->a / 100;
    else if (z->kind == LY_RATIO)
        v = total * z->a / z->b;
    return lym_clamp(v, z->min, z->max);
}

static void lym_solve_model(const ly_node_t* nd, size_t n, lym_rect_t area, lym_rect_t* box, lym_rect_t* inner)
{
    size_t i;
    box[0] = area;
    for (i = 0; i < n; i++) {
        size_t kid[64], k = 0, j;
        ly_size_t zs[64];
        int64_t sz[64], pos[64], tm, tc, gt, avail, S = 0, fm = 0, L, used = 0;
        const ly_node_t* p = &nd[i];
        int row = p->dir == LY_ROW;
        lym_inner(p, &box[i], &inner[i]);
        for (j = i + 1; j < n; j++)
            if ((size_t)nd[j].parent == i && k < 64)
                kid[k++] = j;
        if (!k)
            continue;
        tm = row ? inner[i].w : inner[i].h;
        tc = row ? inner[i].h : inner[i].w;
        gt = (int64_t)p->gap * (int64_t)(k - 1);
        avail = tm - gt > 0 ? tm - gt : 0;
        for (j = 0; j < k; j++) {
            zs[j] = nd[kid[j]].main;
            if (zs[j].kind == LY_FILL) {
                sz[j] = zs[j].min;
                fm += sz[j];
            } else {
                sz[j] = lym_base(&zs[j], tm);
                S += sz[j];
            }
        }
        if (S + fm <= avail) {
            int64_t fs[64];
            lym_water(zs, k, avail - S, fs);
            for (j = 0; j < k; j++)
                if (zs[j].kind == LY_FILL)
                    sz[j] = fs[j];
        } else {
            int64_t D = S + fm - avail, room = 0, r[64], ex[64], rm[64], done = 0;
            int el[64];
            for (j = 0; j < k; j++) {
                r[j] = zs[j].kind == LY_FILL ? 0 : sz[j] - zs[j].min;
                room += r[j];
            }
            if (D >= room) {
                for (j = 0; j < k; j++)
                    if (zs[j].kind != LY_FILL)
                        sz[j] = zs[j].min;
            } else {
                for (j = 0; j < k; j++) {
                    ex[j] = lym_fdiv((lym_i128)D * r[j], room, &rm[j]);
                    el[j] = rm[j] > 0;
                    done += ex[j];
                }
                lym_units(ex, rm, el, k, D - done);
                for (j = 0; j < k; j++)
                    sz[j] -= ex[j];
            }
        }
        for (j = 0; j < k; j++)
            used += sz[j];
        L = tm - gt - used;
        if (L < 0) {
            int64_t cur = 0;
            for (j = 0; j < k; j++) {
                int64_t g = j ? (p->gap < tm - cur ? p->gap : tm - cur) : 0;
                cur += g;
                if (sz[j] > tm - cur)
                    sz[j] = tm - cur;
                pos[j] = cur;
                cur += sz[j];
            }
        } else {
            int64_t ex[70] = { 0 }, cur = 0;
            size_t slots = k + 1;
            if (p->justify == LY_END)
                cur = L;
            else if (p->justify == LY_CENTER)
                cur = L / 2;
            else if (p->justify == LY_BETWEEN && k >= 2)
                lym_dist(L, k - 1, 0, ex + 1);
            else if (p->justify == LY_AROUND)
                lym_dist(L, slots, 1, ex);
            else if (p->justify == LY_EVENLY)
                lym_dist(L, slots, 0, ex);
            if (p->justify == LY_AROUND || p->justify == LY_EVENLY)
                cur = ex[0];
            for (j = 0; j < k; j++) {
                if (j)
                    cur += p->gap + ex[j];
                pos[j] = cur;
                cur += sz[j];
            }
        }
        for (j = 0; j < k; j++) {
            const ly_node_t* c = &nd[kid[j]];
            int64_t cs = c->cross.kind == LY_FILL ? lym_clamp(tc, c->cross.min, c->cross.max) : lym_base(&c->cross, tc), co = 0;
            uint8_t al = c->align_self == LY_INHERIT ? p->align : c->align_self;
            lym_rect_t* b = &box[kid[j]];
            if (cs > tc)
                cs = tc;
            if (al == LY_END)
                co = tc - cs;
            else if (al == LY_CENTER)
                co = (tc - cs) / 2;
            if (row) {
                b->x = inner[i].x + pos[j];
                b->y = inner[i].y + co;
                b->w = sz[j];
                b->h = cs;
            } else {
                b->x = inner[i].x + co;
                b->y = inner[i].y + pos[j];
                b->w = cs;
                b->h = sz[j];
            }
        }
    }
}

static int lym_same(const ly_box_t* got, const lym_rect_t* box, const lym_rect_t* inner, size_t n, char* why, size_t cap)
{
    size_t i;
    for (i = 0; i < n; i++) {
        if (got[i].box.x != box[i].x || got[i].box.y != box[i].y || got[i].box.w != box[i].w || got[i].box.h != box[i].h) {
            snprintf(why, cap, "node %zu box got (%d,%d,%d,%d) model (%lld,%lld,%lld,%lld)", i, got[i].box.x, got[i].box.y, got[i].box.w, got[i].box.h, (long long)box[i].x, (long long)box[i].y, (long long)box[i].w, (long long)box[i].h);
            return 0;
        }
        if (got[i].inner.x != inner[i].x || got[i].inner.y != inner[i].y || got[i].inner.w != inner[i].w || got[i].inner.h != inner[i].h) {
            snprintf(why, cap, "node %zu inner got (%d,%d,%d,%d) model (%lld,%lld,%lld,%lld)", i, got[i].inner.x, got[i].inner.y, got[i].inner.w, got[i].inner.h, (long long)inner[i].x, (long long)inner[i].y, (long long)inner[i].w, (long long)inner[i].h);
            return 0;
        }
    }
    return 1;
}

static int lym_props(const ly_node_t* nd, size_t n, const ly_box_t* out, char* why, size_t cap)
{
    size_t i, j;
    for (i = 1; i < n; i++) {
        const ly_rect_t *c = &out[i].box, *pi = &out[nd[i].parent].inner;
        if (c->w < 0 || c->h < 0) {
            snprintf(why, cap, "node %zu negative size", i);
            return 0;
        }
        if ((int64_t)c->x < pi->x || (int64_t)c->y < pi->y || (int64_t)c->x + c->w > (int64_t)pi->x + pi->w || (int64_t)c->y + c->h > (int64_t)pi->y + pi->h) {
            snprintf(why, cap, "node %zu box (%d,%d,%d,%d) outside parent inner (%d,%d,%d,%d)", i, c->x, c->y, c->w, c->h, pi->x, pi->y, pi->w, pi->h);
            return 0;
        }
        for (j = i + 1; j < n; j++) {
            const ly_rect_t* d = &out[j].box;
            if (nd[j].parent != nd[i].parent || !c->w || !c->h || !d->w || !d->h)
                continue;
            if (c->x < d->x + d->w && d->x < c->x + c->w && c->y < d->y + d->h && d->y < c->y + c->h) {
                snprintf(why, cap, "siblings %zu and %zu overlap", i, j);
                return 0;
            }
        }
    }
    return 1;
}

#endif
