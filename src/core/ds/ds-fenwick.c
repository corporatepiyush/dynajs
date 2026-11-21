#include "ds-internal.h"
#include "ds-fenwick.h"

int dyn_fenwick_init(dyn_fenwick_t* f, uint32_t n)
{
    f->n = n;
    f->tree = (double*)DYN_DS_CALLOC((size_t)n + 1, sizeof(double));
    return f->tree ? 0 : -1;
}

void dyn_fenwick_free(dyn_fenwick_t* f)
{
    DYN_DS_FREE(f->tree);
    f->tree = NULL;
    f->n = 0;
}

double dyn_fenwick_range(const dyn_fenwick_t* f, uint32_t lo, uint32_t hi)
{
    uint32_t idx;
    double s = 0.0;
    if (lo > hi)
        return 0.0;
    for (idx = hi + 1; idx > 0; idx -= idx & (~idx + 1))
        s += f->tree[idx];
    for (idx = lo; idx > 0; idx -= idx & (~idx + 1))
        s -= f->tree[idx];
    return s;
}

int dyn_fenwick_from(dyn_fenwick_t* f, const double* v, uint32_t n)
{
    uint32_t i, j;
    double* tree;
    if (dyn_fenwick_init(f, n) < 0)
        return -1;
    tree = f->tree;
    if (n)
        memcpy(tree + 1, v, (size_t)n * sizeof(double));
    for (i = 1; i <= n; i++) {
        j = i + (i & (~i + 1));
        if (j <= n)
            tree[j] += tree[i];
    }
    return 0;
}

void dyn_fenwick_clear(dyn_fenwick_t* f)
{
    memset(f->tree, 0, ((size_t)f->n + 1) * sizeof(double));
}

int dyn_fenwick_clone(dyn_fenwick_t* dst, const dyn_fenwick_t* src)
{
    if (dyn_fenwick_init(dst, src->n) < 0)
        return -1;
    memcpy(dst->tree, src->tree, ((size_t)src->n + 1) * sizeof(double));
    return 0;
}

int dyn_fenwick_equal(const dyn_fenwick_t* a, const dyn_fenwick_t* b)
{
    uint32_t i, n = a->n;
    const double* p = a->tree;
    const double* q = b->tree;
    if (n != b->n)
        return 0;
    for (i = 1; i <= n; i++) {
        double x = p[i], y = q[i];
        if (x != y && !(x != x && y != y))
            return 0;
    }
    return 1;
}

void dyn_fenwick_add_many(dyn_fenwick_t* f, const uint32_t* idx, const double* delta, uint32_t k)
{
    uint32_t i;
    for (i = 0; i < k; i++)
        dyn_fenwick_add(f, idx[i], delta[i]);
}

void dyn_fenwick_prefix_many(const dyn_fenwick_t* f, const uint32_t* idx, uint32_t k, double* out)
{
    uint32_t i;
    for (i = 0; i < k; i++)
        out[i] = dyn_fenwick_prefix(f, idx[i]);
}

void dyn_fenwick_range_many(const dyn_fenwick_t* f, const uint32_t* lo, const uint32_t* hi, uint32_t k, double* out)
{
    uint32_t i;
    for (i = 0; i < k; i++)
        out[i] = dyn_fenwick_range(f, lo[i], hi[i]);
}

uint32_t dyn_fenwick_copy_into(const dyn_fenwick_t* f, uint32_t start, const dyn_tview_t* t)
{
    uint32_t i, j, m, left = start < f->n ? f->n - start : 0;
    uint32_t k = t->n < left ? (uint32_t)t->n : left;
    double buf[256];
    for (i = 0; i < k; i += m) {
        m = k - i < 256 ? k - i : 256;
        for (j = 0; j < m; j++)
            buf[j] = dyn_fenwick_get(f, start + i + j);
        dyn_tview_put_f64s(t, i, buf, m);
    }
    return k;
}

uint32_t dyn_fenwick_bound(const dyn_fenwick_t* f, double target, int strict)
{
    uint32_t pos = 0, step = 1, n = f->n;
    const double* tree = f->tree;
    double rem = target;
    while (step <= n / 2)
        step *= 2;
    for (; step && n; step /= 2) {
        if (step <= n - pos && (strict ? tree[pos + step] <= rem : tree[pos + step] < rem)) {
            pos += step;
            rem -= tree[pos];
        }
    }
    return pos;
}

size_t dyn_fenwick_bytes(const dyn_fenwick_t* f)
{
    return ((size_t)f->n + 1) * sizeof(double);
}
