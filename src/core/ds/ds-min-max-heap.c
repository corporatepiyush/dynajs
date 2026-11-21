#include "ds-internal.h"
#include "ds-heap.h"
#include "ds-min-max-heap.h"

typedef struct {
    double pri;
    dyn_cell_t val;
} ds_mmnode;

struct dyn_mmheap {
    ds_mmnode* v;
    uint32_t len, cap;
};

dyn_mmheap_t* dyn_mmheap_new(void)
{
    return (dyn_mmheap_t*)ds_calloc(1, sizeof(dyn_mmheap_t));
}

void dyn_mmheap_free(dyn_mmheap_t* h, dyn_cell_free_fn fn, void* ud)
{
    uint32_t i;
    if (!h)
        return;
    if (fn)
        for (i = 0; i < h->len; i++)
            fn(ud, &h->v[i].val);
    DYN_DS_FREE(h->v);
    DYN_DS_FREE(h);
}

uint32_t dyn_mmheap_size(const dyn_mmheap_t* h) { return h->len; }

const dyn_cell_t* dyn_mmheap_cell_at(const dyn_mmheap_t* h, uint32_t i)
{
    return i < h->len ? &h->v[i].val : NULL;
}

double dyn_mmheap_pri_at(const dyn_mmheap_t* h, uint32_t i)
{
    return i < h->len ? h->v[i].pri : 0.0;
}

static int ds_mm_is_min_level(uint32_t i)
{
#if defined(__GNUC__) || defined(__clang__)
    return (31 - __builtin_clz(i + 1)) % 2 == 0;
#else
    int d = 0;
    uint32_t n = i + 1;
    while (n > 1) {
        n >>= 1;
        d++;
    }
    return (d & 1) == 0;
#endif
}

static void ds_mm_swap(ds_mmnode* a, ds_mmnode* b)
{
    ds_mmnode t = *a;
    *a = *b;
    *b = t;
}

static void ds_mm_bubble_up_dir(dyn_mmheap_t* h, uint32_t i, int want_max)
{
    while (i >= 3) {
        uint32_t g = (i - 3) / 4;
        int better = want_max ? (h->v[i].pri > h->v[g].pri)
                              : (h->v[i].pri < h->v[g].pri);
        if (!better)
            return;
        ds_mm_swap(&h->v[i], &h->v[g]);
        i = g;
    }
}

static void ds_mm_bubble_up(dyn_mmheap_t* h, uint32_t i)
{
    uint32_t p;
    if (i == 0)
        return;
    p = (i - 1) / 2;
    if (ds_mm_is_min_level(i)) {
        if (h->v[i].pri > h->v[p].pri) {
            ds_mm_swap(&h->v[i], &h->v[p]);
            ds_mm_bubble_up_dir(h, p, 1);
        } else {
            ds_mm_bubble_up_dir(h, i, 0);
        }
    } else {
        if (h->v[i].pri < h->v[p].pri) {
            ds_mm_swap(&h->v[i], &h->v[p]);
            ds_mm_bubble_up_dir(h, p, 0);
        } else {
            ds_mm_bubble_up_dir(h, i, 1);
        }
    }
}

static uint32_t ds_mm_best_descendant(dyn_mmheap_t* h, uint32_t i, int want_max,
    int* is_gc)
{
    uint32_t best = UINT32_MAX, c, g;
    for (c = 2 * i + 1; c <= 2 * i + 2 && c < h->len; c++) {
        if (best == UINT32_MAX || (want_max ? h->v[c].pri > h->v[best].pri : h->v[c].pri < h->v[best].pri)) {
            best = c;
            *is_gc = 0;
        }
        for (g = 2 * c + 1; g <= 2 * c + 2 && g < h->len; g++)
            if (want_max ? h->v[g].pri > h->v[best].pri
                         : h->v[g].pri < h->v[best].pri) {
                best = g;
                *is_gc = 1;
            }
    }
    return best;
}

static void ds_mm_trickle_down_dir(dyn_mmheap_t* h, uint32_t i, int want_max)
{
    for (;;) {
        int is_gc = 0;
        uint32_t m = ds_mm_best_descendant(h, i, want_max, &is_gc);
        if (m == UINT32_MAX)
            return;
        if (!is_gc) {
            if (want_max ? h->v[m].pri > h->v[i].pri
                         : h->v[m].pri < h->v[i].pri)
                ds_mm_swap(&h->v[m], &h->v[i]);
            return;
        }
        if (!(want_max ? h->v[m].pri > h->v[i].pri
                       : h->v[m].pri < h->v[i].pri))
            return;
        ds_mm_swap(&h->v[m], &h->v[i]);
        {
            uint32_t p = (m - 1) / 2;
            if (want_max ? h->v[m].pri < h->v[p].pri
                         : h->v[m].pri > h->v[p].pri)
                ds_mm_swap(&h->v[m], &h->v[p]);
        }
        i = m;
    }
}

static void ds_mm_trickle_down(dyn_mmheap_t* h, uint32_t i)
{
    ds_mm_trickle_down_dir(h, i, !ds_mm_is_min_level(i));
}

int dyn_mmheap_push(dyn_mmheap_t* h, double pri, const dyn_cell_t* v)
{
    if (ds_reserve((void**)&h->v, &h->cap, h->len + 1, sizeof(*h->v)) < 0)
        return -1;
    h->v[h->len].pri = pri;
    h->v[h->len].val = *v;
    h->len++;
    ds_mm_bubble_up(h, h->len - 1);
    return 0;
}

static uint32_t ds_mm_max_index(const dyn_mmheap_t* h)
{
    if (h->len <= 1)
        return 0;
    if (h->len == 2)
        return 1;
    return h->v[1].pri >= h->v[2].pri ? 1 : 2;
}

static int ds_mm_pop_at(dyn_mmheap_t* h, uint32_t i, double* pri,
    dyn_cell_t* out)
{
    if (h->len == 0)
        return 0;
    *pri = h->v[i].pri;
    *out = h->v[i].val;
    h->len--;
    if (i != h->len) {
        h->v[i] = h->v[h->len];
        ds_mm_trickle_down(h, i);
    }
    return 1;
}

int dyn_mmheap_pop_min(dyn_mmheap_t* h, double* pri, dyn_cell_t* out)
{
    return ds_mm_pop_at(h, 0, pri, out);
}

int dyn_mmheap_pop_max(dyn_mmheap_t* h, double* pri, dyn_cell_t* out)
{
    return ds_mm_pop_at(h, ds_mm_max_index(h), pri, out);
}

int dyn_mmheap_peek_min(const dyn_mmheap_t* h, double* pri,
    const dyn_cell_t** v)
{
    if (h->len == 0)
        return 0;
    *pri = h->v[0].pri;
    *v = &h->v[0].val;
    return 1;
}

int dyn_mmheap_peek_max(const dyn_mmheap_t* h, double* pri,
    const dyn_cell_t** v)
{
    uint32_t i;
    if (h->len == 0)
        return 0;
    i = ds_mm_max_index(h);
    *pri = h->v[i].pri;
    *v = &h->v[i].val;
    return 1;
}

int dyn_mmheap_reserve(dyn_mmheap_t* h, uint32_t need)
{
    return ds_reserve((void**)&h->v, &h->cap, need, sizeof(*h->v));
}

int dyn_mmheap_push_many(dyn_mmheap_t* h, const double* pri, const dyn_cell_t* vals, uint32_t n)
{
    uint32_t i, start = h->len, lg = 0;
    if ((uint64_t)h->len + n > DYN_DS_MAX_ITEMS)
        return -1;
    if (ds_reserve((void**)&h->v, &h->cap, h->len + n, sizeof(*h->v)) < 0)
        return -1;
    for (i = 0; i < n; i++) {
        h->v[h->len + i].pri = pri[i];
        h->v[h->len + i].val = vals[i];
    }
    h->len += n;
    while (((uint64_t)1 << lg) < (uint64_t)h->len + 1)
        lg++;
    if (start && (uint64_t)n * lg < (uint64_t)h->len) {
        for (i = start; i < h->len; i++)
            ds_mm_bubble_up(h, i);
        return 0;
    }
    for (i = h->len / 2; i-- > 0;)
        ds_mm_trickle_down(h, i);
    return 0;
}

void dyn_mmheap_clear(dyn_mmheap_t* h, dyn_cell_free_fn fn, void* ud)
{
    uint32_t i;
    if (fn)
        for (i = 0; i < h->len; i++)
            fn(ud, &h->v[i].val);
    h->len = 0;
}

void dyn_mmheap_shrink(dyn_mmheap_t* h)
{
    void* np;
    if (h->cap == h->len)
        return;
    if (h->len == 0) {
        DYN_DS_FREE(h->v);
        h->v = NULL;
        h->cap = 0;
        return;
    }
    np = DYN_DS_REALLOC(h->v, (size_t)h->len * sizeof(*h->v));
    if (!np)
        return;
    h->v = (ds_mmnode*)np;
    h->cap = h->len;
}

size_t dyn_mmheap_bytes(const dyn_mmheap_t* h)
{
    return sizeof(*h) + (size_t)h->cap * sizeof(*h->v);
}

uint32_t dyn_mmheap_pop_many(dyn_mmheap_t* h, uint32_t want, int max, dyn_cell_t* vals, double* pri)
{
    uint32_t n = 0;
    double p;
    dyn_cell_t v;
    while (n < want && (max ? dyn_mmheap_pop_max(h, &p, &v) : dyn_mmheap_pop_min(h, &p, &v))) {
        if (vals)
            vals[n] = v;
        if (pri)
            pri[n] = p;
        n++;
    }
    return n;
}

uint32_t dyn_mmheap_drain_typed(dyn_mmheap_t* h, const dyn_tview_t* t, int max, dyn_cell_free_fn release, void* ud)
{
    uint32_t n = 0;
    double p;
    dyn_cell_t v;
    while (n < t->n && (max ? dyn_mmheap_pop_max(h, &p, &v) : dyn_mmheap_pop_min(h, &p, &v))) {
        if (release)
            release(ud, &v);
        dyn_tview_put(t, n++, p);
    }
    return n;
}

typedef struct {
    double p;
    uint32_t i;
} ds_mm_ord;

static int ds_mm_ord_cmp(const void* a, const void* b)
{
    const ds_mm_ord *x = (const ds_mm_ord*)a, *y = (const ds_mm_ord*)b;
    if (x->p != y->p)
        return x->p < y->p ? -1 : 1;
    return x->i < y->i ? -1 : (x->i > y->i);
}

static ds_mm_ord* ds_mm_order(const dyn_mmheap_t* h)
{
    uint32_t i;
    ds_mm_ord* o = (ds_mm_ord*)DYN_DS_MALLOC(sizeof(*o) * ((size_t)h->len + 1));
    if (!o)
        return NULL;
    for (i = 0; i < h->len; i++) {
        o[i].p = h->v[i].pri;
        o[i].i = i;
    }
    qsort(o, h->len, sizeof(*o), ds_mm_ord_cmp);
    return o;
}

int64_t dyn_mmheap_copy(const dyn_mmheap_t* h, int sorted, int reverse, dyn_cell_t* vals, double* pri,
    dyn_cell_dup_fn dup, void* ud)
{
    ds_mm_ord* o = NULL;
    uint32_t n = h->len, i;
    if (sorted && !(o = ds_mm_order(h)))
        return -1;
    for (i = 0; i < n; i++) {
        uint32_t k = o ? o[reverse ? n - 1 - i : i].i : (reverse ? n - 1 - i : i);
        if (pri)
            pri[i] = h->v[k].pri;
        if (vals) {
            if (dup)
                dup(ud, &h->v[k].val, &vals[i]);
            else
                vals[i] = h->v[k].val;
        }
    }
    DYN_DS_FREE(o);
    return n;
}

void dyn_mmheap_each(const dyn_mmheap_t* h, dyn_cell_visit_fn fn, void* ud)
{
    uint32_t i;
    for (i = 0; i < h->len; i++)
        fn(ud, &h->v[i].val);
}

int dyn_mmheap_clone(dyn_mmheap_t* dst, const dyn_mmheap_t* src, dyn_cell_dup_fn dup, void* ud)
{
    uint32_t i;
    if (dst->len || dyn_mmheap_reserve(dst, src->len) < 0)
        return -1;
    for (i = 0; i < src->len; i++) {
        dst->v[i].pri = src->v[i].pri;
        if (dup)
            dup(ud, &src->v[i].val, &dst->v[i].val);
        else
            dst->v[i].val = src->v[i].val;
    }
    dst->len = src->len;
    return 0;
}

int dyn_mmheap_equal(const dyn_mmheap_t* x, const dyn_mmheap_t* y, dyn_cell_eq_fn eq, void* ud)
{
    ds_mm_ord *a, *b;
    uint8_t* used;
    uint32_t n = x->len, s, j, i, k;
    int res = 1;
    if (x->len != y->len)
        return 0;
    a = ds_mm_order(x);
    b = a ? ds_mm_order(y) : NULL;
    used = b ? (uint8_t*)DYN_DS_CALLOC(n ? n : 1, 1) : NULL;
    if (!used) {
        DYN_DS_FREE(a);
        DYN_DS_FREE(b);
        return -1;
    }
    for (s = 0; s < n && res == 1; s = j) {
        for (j = s + 1; j < n && a[j].p == a[s].p; j++)
            ;
        for (i = s; i < j && res == 1; i++)
            if (b[i].p != a[s].p)
                res = 0;
        for (i = s; i < j && res == 1; i++) {
            for (k = s; k < j; k++)
                if (!used[k]) {
                    int e = eq(ud, &x->v[a[i].i].val, &y->v[b[k].i].val);
                    if (e < 0) {
                        res = e;
                        break;
                    }
                    if (e)
                        break;
                }
            if (res < 0)
                break;
            if (k == j)
                res = 0;
            else
                used[k] = 1;
        }
    }
    DYN_DS_FREE(a);
    DYN_DS_FREE(b);
    DYN_DS_FREE(used);
    return res;
}
