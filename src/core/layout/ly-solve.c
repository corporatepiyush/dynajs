#include "../dyn-layout.h"

#include <string.h>

typedef struct {
    uint32_t *start, *kids, *idx, *tmp, *slots;
    int64_t *sz, *rem, *ex;
} sc_t;

#define ALIGN8(v) (((v) + 7u) & ~(size_t)7u)

size_t ly_scratch_size(size_t n)
{
    if (n > LY_NODES_MAX)
        return 0;
    return ALIGN8((n + 2) * 4) * 2 + ALIGN8((2 * n + 2) * 4) * 2 + ALIGN8((n + 2) * 4) + ALIGN8((n + 2) * 8) * 3;
}

static void sc_init(sc_t* s, size_t n, void* mem)
{
    char* p = (char*)mem;
    s->start = (uint32_t*)(void*)p;
    p += ALIGN8((n + 2) * 4);
    s->kids = (uint32_t*)(void*)p;
    p += ALIGN8((n + 2) * 4);
    s->idx = (uint32_t*)(void*)p;
    p += ALIGN8((2 * n + 2) * 4);
    s->tmp = (uint32_t*)(void*)p;
    p += ALIGN8((2 * n + 2) * 4);
    s->slots = (uint32_t*)(void*)p;
    p += ALIGN8((n + 2) * 4);
    s->sz = (int64_t*)(void*)p;
    p += ALIGN8((n + 2) * 8);
    s->rem = (int64_t*)(void*)p;
    p += ALIGN8((n + 2) * 8);
    s->ex = (int64_t*)(void*)p;
}

typedef int (*cmp_fn)(const void* ctx, uint32_t a, uint32_t b);

static void msort(uint32_t* a, uint32_t* t, size_t n, cmp_fn cmp, const void* ctx)
{
    size_t w, i;
    uint32_t *src = a, *dst = t, *sw;
    for (w = 1; w < n; w *= 2) {
        for (i = 0; i < n; i += 2 * w) {
            size_t m = i + w < n ? i + w : n, e = i + 2 * w < n ? i + 2 * w : n, p = i, q = m, o = i;
            while (p < m && q < e)
                dst[o++] = cmp(ctx, src[q], src[p]) < 0 ? src[q++] : src[p++];
            while (p < m)
                dst[o++] = src[p++];
            while (q < e)
                dst[o++] = src[q++];
        }
        sw = src;
        src = dst;
        dst = sw;
    }
    if (src != a)
        memcpy(a, src, n * sizeof *a);
}

static int rem_cmp(const void* c, uint32_t a, uint32_t b)
{
    const int64_t* r = (const int64_t*)c;
    if (r[a] != r[b])
        return r[a] > r[b] ? -1 : 1;
    return a < b ? -1 : a > b ? 1 : 0;
}

static void give_units(sc_t* s, int64_t* val, size_t m, int64_t units)
{
    size_t i;
    if (units <= 0 || !m)
        return;
    memcpy(s->idx, s->slots, m * sizeof *s->slots);
    msort(s->idx, s->tmp, m, rem_cmp, s->rem);
    for (i = 0; i < m && (int64_t)i < units; i++)
        val[s->idx[i]] += 1;
}

typedef struct {
    const ly_node_t* nodes;
    const uint32_t* kids;
} evc_t;

static int64_t ev_num(const evc_t* c, uint32_t e)
{
    const ly_size_t* m = &c->nodes[c->kids[e >> 1]].main;
    return (e & 1) ? (int64_t)m->max : (int64_t)m->min;
}

static int64_t ev_den(const evc_t* c, uint32_t e)
{
    return c->nodes[c->kids[e >> 1]].main.a;
}

static int ev_cmp(const void* ctx, uint32_t a, uint32_t b)
{
    const evc_t* c = (const evc_t*)ctx;
    int64_t l = ev_num(c, a) * ev_den(c, b), r = ev_num(c, b) * ev_den(c, a);
    if (l != r)
        return l < r ? -1 : 1;
    return a < b ? -1 : a > b ? 1 : 0;
}

static int64_t muldiv(int64_t a, int64_t b, int64_t c, int64_t* rem)
{
    uint64_t q = 0, r = 0, uc, aq, ar;
    int i;
    if (c == 0) {
        *rem = 0;
        return 0;
    }
    uc = (uint64_t)c;
    aq = (uint64_t)a / uc;
    ar = (uint64_t)a % uc;
    if (b == 0 || a <= INT64_MAX / b) {
        *rem = a * b % c;
        return a * b / c;
    }
    for (i = 62; i >= 0; i--) {
        q <<= 1;
        r <<= 1;
        if (r >= uc) {
            r -= uc;
            q++;
        }
        if (((uint64_t)b >> i) & 1) {
            q += aq;
            r += ar;
            if (r >= uc) {
                r -= uc;
                q++;
            }
        }
    }
    *rem = (int64_t)r;
    return (int64_t)q;
}

static int64_t clampv(int64_t v, int64_t lo, int64_t hi)
{
    if (hi >= 0 && v > hi)
        v = hi;
    return v < lo ? lo : v;
}

static int64_t base_size(const ly_size_t* z, int64_t total)
{
    int64_t v = 0;
    if (z->kind == LY_FIXED)
        v = z->a;
    else if (z->kind == LY_PERCENT)
        v = total * z->a / 100;
    else if (z->kind == LY_RATIO)
        v = total * z->a / z->b;
    return clampv(v, z->min, z->max);
}

static void share_fill(sc_t* s, const ly_node_t* nodes, const uint32_t* kk, size_t k, int64_t R)
{
    evc_t ec;
    size_t i, ne = 0, nu = 0;
    int64_t cs = 0, aw = 0, num = 0, den = 0, tot = 0;
    int have = 0;
    ec.nodes = nodes;
    ec.kids = kk;
    for (i = 0; i < k; i++) {
        const ly_size_t* m = &nodes[kk[i]].main;
        if (m->kind != LY_FILL)
            continue;
        s->sz[i] = m->min;
        cs += m->min;
        if (m->a > 0) {
            s->idx[ne++] = (uint32_t)(i << 1);
            if (m->max >= 0)
                s->idx[ne++] = (uint32_t)(i << 1 | 1);
        }
    }
    if (cs >= R)
        return;
    msort(s->idx, s->tmp, ne, ev_cmp, &ec);
    for (i = 0; i < ne && !have; i++) {
        uint32_t e = s->idx[i];
        int64_t p = ev_num(&ec, e), q = ev_den(&ec, e);
        const ly_size_t* m = &nodes[kk[e >> 1]].main;
        if (aw > 0 && cs * q + aw * p >= R * q) {
            num = R - cs;
            den = aw;
            have = 1;
        } else if (e & 1) {
            aw -= m->a;
            cs += m->max;
        } else {
            aw += m->a;
            cs -= m->min;
        }
    }
    if (!have && aw > 0) {
        num = R - cs;
        den = aw;
        have = 1;
    }
    if (!have) {
        for (i = 0; i < k; i++) {
            const ly_size_t* m = &nodes[kk[i]].main;
            if (m->kind == LY_FILL && m->a > 0 && m->max >= 0)
                s->sz[i] = m->max;
        }
        return;
    }
    for (i = 0; i < k; i++) {
        const ly_size_t* m = &nodes[kk[i]].main;
        if (m->kind != LY_FILL)
            continue;
        if (m->a == 0 || num * m->a <= (int64_t)m->min * den)
            s->sz[i] = m->min;
        else if (m->max >= 0 && num * m->a >= (int64_t)m->max * den)
            s->sz[i] = m->max;
        else {
            s->sz[i] = num * m->a / den;
            s->rem[i] = num * m->a % den;
            s->slots[nu++] = (uint32_t)i;
        }
        tot += s->sz[i];
    }
    give_units(s, s->sz, nu, R - tot);
}

static int64_t slot_w(int around, size_t i, size_t m)
{
    return around && i != 0 && i != m - 1 ? 2 : 1;
}

static void distribute(sc_t* s, int64_t L, size_t m, int around, int64_t* out)
{
    int64_t wt = 0, used = 0;
    size_t i;
    for (i = 0; i < m; i++)
        wt += slot_w(around, i, m);
    for (i = 0; i < m; i++) {
        int64_t w = slot_w(around, i, m);
        out[i] = L * w / wt;
        s->rem[i] = L * w % wt;
        s->slots[i] = (uint32_t)i;
        used += out[i];
    }
    give_units(s, out, m, L - used);
}

static int node_ok(const ly_node_t* nd, size_t i)
{
    const ly_size_t* z[2];
    int k, j;
    z[0] = &nd->main;
    z[1] = &nd->cross;
    if (i == 0 ? nd->parent != -1 : (nd->parent < 0 || (size_t)nd->parent >= i))
        return 0;
    for (k = 0; k < 2; k++) {
        const ly_size_t* m = z[k];
        if (m->min < 0 || m->min > LY_SIZE_MAX || (m->max != LY_NO_MAX && (m->max < m->min || m->max > LY_SIZE_MAX)))
            return 0;
        switch (m->kind) {
        case LY_FIXED:
            if (m->a < 0 || m->a > LY_SIZE_MAX)
                return 0;
            break;
        case LY_PERCENT:
            if (m->a < 0 || m->a > 100)
                return 0;
            break;
        case LY_RATIO:
            if (m->b < 1 || m->b > LY_SIZE_MAX || m->a < 0 || m->a > m->b)
                return 0;
            break;
        case LY_FILL:
            if (m->a < 0 || m->a > LY_WEIGHT_MAX)
                return 0;
            break;
        default:
            return 0;
        }
    }
    if (nd->dir > LY_COLUMN || nd->justify > LY_EVENLY || nd->align > LY_CENTER || (nd->align_self > LY_CENTER && nd->align_self != LY_INHERIT) || nd->border > 15 || nd->gap < 0 || nd->gap > LY_SIZE_MAX)
        return 0;
    for (j = 0; j < 4; j++)
        if (nd->pad[j] < 0 || nd->pad[j] > LY_SIZE_MAX)
            return 0;
    return 1;
}

static void inner_of(const ly_node_t* nd, const ly_rect_t* b, ly_rect_t* in)
{
    int64_t l = (nd->border & LY_B_LEFT ? 1 : 0) + (int64_t)nd->pad[3], r = (nd->border & LY_B_RIGHT ? 1 : 0) + (int64_t)nd->pad[1];
    int64_t t = (nd->border & LY_B_TOP ? 1 : 0) + (int64_t)nd->pad[0], bt = (nd->border & LY_B_BOTTOM ? 1 : 0) + (int64_t)nd->pad[2];
    int64_t w = (int64_t)b->w - l - r, h = (int64_t)b->h - t - bt;
    in->x = (int32_t)(b->x + (l < b->w ? l : b->w));
    in->y = (int32_t)(b->y + (t < b->h ? t : b->h));
    in->w = (int32_t)(w < 0 ? 0 : w);
    in->h = (int32_t)(h < 0 ? 0 : h);
}

static void place(sc_t* s, const ly_node_t* nodes, size_t i, size_t k, ly_box_t* out)
{
    const ly_node_t* p = &nodes[i];
    const uint32_t* kk = s->kids + s->start[i];
    const ly_rect_t* in = &out[i].inner;
    int row = p->dir == LY_ROW;
    int64_t tm = row ? in->w : in->h, tc = row ? in->h : in->w;
    int64_t gt = (int64_t)p->gap * (int64_t)(k - 1), avail = tm - gt > 0 ? tm - gt : 0, S = 0, fm = 0, used = 0, L, pos;
    size_t j;
    for (j = 0; j < k; j++) {
        const ly_size_t* m = &nodes[kk[j]].main;
        if (m->kind == LY_FILL) {
            s->sz[j] = m->min;
            fm += m->min;
        } else {
            s->sz[j] = base_size(m, tm);
            S += s->sz[j];
        }
    }
    if (S + fm <= avail)
        share_fill(s, nodes, kk, k, avail - S);
    else {
        int64_t D = S + fm - avail, room = 0;
        size_t nu = 0;
        for (j = 0; j < k; j++) {
            const ly_size_t* m = &nodes[kk[j]].main;
            if (m->kind != LY_FILL)
                room += s->sz[j] - m->min;
        }
        if (D >= room) {
            for (j = 0; j < k; j++) {
                const ly_size_t* m = &nodes[kk[j]].main;
                if (m->kind != LY_FILL)
                    s->sz[j] = m->min;
            }
        } else {
            int64_t done = 0;
            for (j = 0; j < k; j++) {
                const ly_size_t* m = &nodes[kk[j]].main;
                int64_t rj = m->kind != LY_FILL ? s->sz[j] - m->min : 0;
                s->ex[j] = muldiv(D, rj, room, &s->rem[j]);
                done += s->ex[j];
                if (rj)
                    s->slots[nu++] = (uint32_t)j;
            }
            give_units(s, s->ex, nu, D - done);
            for (j = 0; j < k; j++)
                s->sz[j] -= s->ex[j];
        }
    }
    for (j = 0; j < k; j++)
        used += s->sz[j];
    L = tm - gt - used;
    {
        int64_t off = 0;
        int mode = p->justify;
        pos = 0;
        if (L < 0) {
            int64_t cur = 0;
            for (j = 0; j < k; j++) {
                int64_t g = j ? (p->gap < tm - cur ? p->gap : tm - cur) : 0, sz;
                cur += g;
                sz = s->sz[j] < tm - cur ? s->sz[j] : tm - cur;
                s->sz[j] = sz;
                s->ex[j] = cur;
                cur += sz;
            }
        } else {
            if (mode == LY_END)
                off = L;
            else if (mode == LY_CENTER)
                off = L / 2;
            for (j = 0; j <= k; j++)
                s->ex[j] = 0;
            if (mode == LY_BETWEEN && k >= 2)
                distribute(s, L, k - 1, 0, s->ex + 1);
            else if (mode == LY_AROUND)
                distribute(s, L, k + 1, 1, s->ex);
            else if (mode == LY_EVENLY)
                distribute(s, L, k + 1, 0, s->ex);
            if (mode == LY_AROUND || mode == LY_EVENLY)
                off = s->ex[0];
            pos = off;
            for (j = 0; j < k; j++) {
                int64_t e = j ? s->ex[j] : 0;
                if (j)
                    pos += p->gap + e;
                s->rem[j] = pos;
                pos += s->sz[j];
            }
            for (j = 0; j < k; j++)
                s->ex[j] = s->rem[j];
        }
    }
    for (j = 0; j < k; j++) {
        const ly_node_t* c = &nodes[kk[j]];
        int64_t cs = c->cross.kind == LY_FILL ? tc : base_size(&c->cross, tc), co = 0;
        uint8_t al = c->align_self == LY_INHERIT ? p->align : c->align_self;
        ly_rect_t* b = &out[kk[j]].box;
        if (c->cross.kind == LY_FILL)
            cs = clampv(cs, c->cross.min, c->cross.max);
        if (cs > tc)
            cs = tc;
        if (al == LY_END)
            co = tc - cs;
        else if (al == LY_CENTER)
            co = (tc - cs) / 2;
        if (row) {
            b->x = (int32_t)(in->x + s->ex[j]);
            b->y = (int32_t)(in->y + co);
            b->w = (int32_t)s->sz[j];
            b->h = (int32_t)cs;
        } else {
            b->x = (int32_t)(in->x + co);
            b->y = (int32_t)(in->y + s->ex[j]);
            b->w = (int32_t)cs;
            b->h = (int32_t)s->sz[j];
        }
    }
}

int ly_solve(const ly_node_t* nodes, size_t n, ly_rect_t area, ly_box_t* out, void* scratch, size_t scratch_len)
{
    return ly_solve_poll(nodes, n, area, out, scratch, scratch_len, NULL, NULL);
}

int ly_solve_poll(const ly_node_t* nodes, size_t n, ly_rect_t area, ly_box_t* out, void* scratch, size_t scratch_len, int (*poll)(void* ud), void* ud)
{
    sc_t s;
    size_t i, work = 0;
    if (n > LY_NODES_MAX)
        return LY_E_RANGE;
    if (area.w < 0 || area.h < 0 || area.w > LY_SIZE_MAX || area.h > LY_SIZE_MAX || area.x < -LY_SIZE_MAX || area.x > LY_SIZE_MAX || area.y < -LY_SIZE_MAX || area.y > LY_SIZE_MAX)
        return LY_E_RANGE;
    if (!n)
        return 0;
    if (scratch_len < ly_scratch_size(n))
        return LY_E_SIZE;
    for (i = 0; i < n; i++)
        if (!node_ok(&nodes[i], i))
            return LY_E_INVAL;
    sc_init(&s, n, scratch);
    memset(s.start, 0, (n + 2) * sizeof *s.start);
    for (i = 1; i < n; i++)
        s.start[nodes[i].parent + 1]++;
    for (i = 0; i < n; i++)
        s.start[i + 1] += s.start[i];
    for (i = 0; i < n; i++)
        s.idx[i] = s.start[i];
    for (i = 1; i < n; i++)
        s.kids[s.idx[nodes[i].parent]++] = (uint32_t)i;
    out[0].box = area;
    for (i = 0; i < n; i++) {
        size_t k = s.start[i + 1] - s.start[i];
        inner_of(&nodes[i], &out[i].box, &out[i].inner);
        if (k)
            place(&s, nodes, i, k, out);
        work += k + 1;
        if (work >= (size_t)1 << 14) {
            work = 0;
            if (poll && poll(ud))
                return LY_E_INTR;
        }
    }
    return 0;
}
