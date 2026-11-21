#include "ds-internal.h"
#include "ds-heap.h"
#include "ds-segment-tree.h"

static inline double ds_seg_min(double a, double b)
{
    if (a < b)
        return a;
    if (b < a)
        return b;
    if (a == b)
        return signbit(a) ? a : b;
    return a + b;
}

static inline double ds_seg_max(double a, double b)
{
    if (a > b)
        return a;
    if (b > a)
        return b;
    if (a == b)
        return signbit(a) ? b : a;
    return a + b;
}

double dyn_segtree_identity(int op)
{
    if (op == DYN_SEG_MIN)
        return HUGE_VAL;
    if (op == DYN_SEG_MAX)
        return -HUGE_VAL;
    return 0.0;
}

static int ds_seg_alloc(dyn_segtree_t* s, uint32_t n, int op)
{
    s->n = n;
    s->op = op;
    s->tree = (double*)DYN_DS_MALLOC((size_t)2 * n * sizeof(double));
    return s->tree ? 0 : -1;
}

int dyn_segtree_init(dyn_segtree_t* s, uint32_t n, int op)
{
    if (ds_seg_alloc(s, n, op) < 0)
        return -1;
    dyn_segtree_clear(s);
    return 0;
}

void dyn_segtree_clear(dyn_segtree_t* s)
{
    size_t i, m = (size_t)2 * s->n;
    double* restrict tree = s->tree;
    double idv = dyn_segtree_identity(s->op);
    for (i = 0; i < m; i++)
        tree[i] = idv;
}

void dyn_segtree_free(dyn_segtree_t* s)
{
    DYN_DS_FREE(s->tree);
    s->tree = NULL;
    s->n = 0;
}

void dyn_segtree_rebuild(dyn_segtree_t* s)
{
    size_t pos;
    double* t = s->tree;
    switch (s->op) {
    case DYN_SEG_MIN:
        for (pos = s->n; pos-- > 1;)
            t[pos] = ds_seg_min(t[2 * pos], t[2 * pos + 1]);
        break;
    case DYN_SEG_MAX:
        for (pos = s->n; pos-- > 1;)
            t[pos] = ds_seg_max(t[2 * pos], t[2 * pos + 1]);
        break;
    default:
        for (pos = s->n; pos-- > 1;)
            t[pos] = t[2 * pos] + t[2 * pos + 1];
        break;
    }
}

void dyn_segtree_set(dyn_segtree_t* s, uint32_t i, double v)
{
    size_t pos = (size_t)i + s->n;
    double* t = s->tree;
    t[pos] = v;
    switch (s->op) {
    case DYN_SEG_MIN:
        for (pos >>= 1; pos >= 1; pos >>= 1)
            t[pos] = ds_seg_min(t[2 * pos], t[2 * pos + 1]);
        break;
    case DYN_SEG_MAX:
        for (pos >>= 1; pos >= 1; pos >>= 1)
            t[pos] = ds_seg_max(t[2 * pos], t[2 * pos + 1]);
        break;
    default:
        for (pos >>= 1; pos >= 1; pos >>= 1)
            t[pos] = t[2 * pos] + t[2 * pos + 1];
        break;
    }
}

double dyn_segtree_query(const dyn_segtree_t* s, uint32_t lo, uint32_t hi)
{
    double res = dyn_segtree_identity(s->op);
    size_t l, r;
    if (lo > hi)
        return res;
    l = (size_t)lo + s->n;
    r = (size_t)hi + 1 + s->n;
    switch (s->op) {
    case DYN_SEG_MIN:
        while (l < r) {
            if (l & 1)
                res = ds_seg_min(res, s->tree[l++]);
            if (r & 1)
                res = ds_seg_min(res, s->tree[--r]);
            l >>= 1;
            r >>= 1;
        }
        break;
    case DYN_SEG_MAX:
        while (l < r) {
            if (l & 1)
                res = ds_seg_max(res, s->tree[l++]);
            if (r & 1)
                res = ds_seg_max(res, s->tree[--r]);
            l >>= 1;
            r >>= 1;
        }
        break;
    default:
        while (l < r) {
            if (l & 1)
                res += s->tree[l++];
            if (r & 1)
                res += s->tree[--r];
            l >>= 1;
            r >>= 1;
        }
        break;
    }
    return res;
}

int dyn_segtree_from(dyn_segtree_t* s, const double* v, uint32_t n, int op)
{
    if (ds_seg_alloc(s, n, op) < 0)
        return -1;
    s->tree[0] = dyn_segtree_identity(op);
    memcpy(s->tree + n, v, (size_t)n * sizeof(double));
    dyn_segtree_rebuild(s);
    return 0;
}

int dyn_segtree_clone(dyn_segtree_t* dst, const dyn_segtree_t* src)
{
    if (ds_seg_alloc(dst, src->n, src->op) < 0)
        return -1;
    memcpy(dst->tree, src->tree, (size_t)2 * src->n * sizeof(double));
    return 0;
}

int dyn_segtree_equal(const dyn_segtree_t* a, const dyn_segtree_t* b)
{
    uint32_t i, n = a->n;
    if (n != b->n || a->op != b->op)
        return 0;
    for (i = 0; i < n; i++) {
        double x = dyn_segtree_get(a, i), y = dyn_segtree_get(b, i);
        if (x != y && !(x != x && y != y))
            return 0;
    }
    return 1;
}

void dyn_segtree_set_many(dyn_segtree_t* s, const uint32_t* idx, const double* v, uint32_t k)
{
    uint32_t i, depth = 1, m;
    for (m = s->n; m > 1; m >>= 1)
        depth++;
    if ((uint64_t)k * depth < s->n) {
        for (i = 0; i < k; i++)
            dyn_segtree_set(s, idx[i], v[i]);
        return;
    }
    {
        double* leaf = s->tree + s->n;
        for (i = 0; i < k; i++)
            leaf[idx[i]] = v[i];
    }
    dyn_segtree_rebuild(s);
}

void dyn_segtree_query_many(const dyn_segtree_t* s, const uint32_t* lo, const uint32_t* hi, uint32_t k, double* out)
{
    uint32_t i;
    for (i = 0; i < k; i++)
        out[i] = dyn_segtree_query(s, lo[i], hi[i]);
}

uint32_t dyn_segtree_copy_into(const dyn_segtree_t* s, uint32_t start, const dyn_tview_t* t)
{
    uint32_t left = start < s->n ? s->n - start : 0;
    uint32_t k = t->n < left ? (uint32_t)t->n : left;
    if (k)
        dyn_tview_put_f64s(t, 0, s->tree + s->n + start, k);
    return k;
}

size_t dyn_segtree_bytes(const dyn_segtree_t* s)
{
    return (size_t)2 * s->n * sizeof(double);
}
