#include "ds-internal.h"
#include "ds-heap.h"
#include "ds-xarray.h"

#define DS_XA_SHIFT 6
#define DS_XA_FANOUT 64
#define DS_XA_MARKS 3

typedef struct ds_xanode {
    uint8_t shift;
    uint64_t present;
    uint64_t marks[DS_XA_MARKS];
    void* slot[DS_XA_FANOUT];
} ds_xanode;

struct dyn_xarray {
    dyn_ds_ops vops;
    size_t vstride;
    ds_xanode* root;
    uint8_t height;
    size_t count;
};

static uint8_t* ds_xa_leaf_vals(ds_xanode* n)
{
    return (uint8_t*)n->slot[0];
}

static ds_xanode* ds_xa_node_new(dyn_xarray_t* x, uint8_t shift)
{
    ds_xanode* n = (ds_xanode*)DYN_DS_CALLOC(1, sizeof(*n));
    if (!n)
        return NULL;
    n->shift = shift;
    if (shift == 0) {
        size_t leaf_bytes = x->vstride * DS_XA_FANOUT;
        n->slot[0] = DYN_DS_MALLOC(leaf_bytes ? leaf_bytes : 1);
        if (!n->slot[0]) {
            DYN_DS_FREE(n);
            return NULL;
        }
    }
    return n;
}

dyn_xarray_t* dyn_xarray_new(const dyn_ds_ops* val)
{
    dyn_xarray_t* x = (dyn_xarray_t*)DYN_DS_CALLOC(1, sizeof(*x));
    if (!x)
        return NULL;
    ds_ops_init(&x->vops, val);
    x->vstride = ds_align8(x->vops.size);
    return x;
}

static void ds_xa_free_rec(dyn_xarray_t* x, ds_xanode* n)
{
    unsigned i;
    if (!n)
        return;
    if (n->shift == 0) {
        uint8_t* vals = ds_xa_leaf_vals(n);
        uint64_t p = n->present;
        while (p) {
            unsigned b = (unsigned)__builtin_ctzll(p);
            ds_ops_release(&x->vops, vals + (size_t)b * x->vstride);
            p &= p - 1;
        }
        DYN_DS_FREE(vals);
    } else {
        for (i = 0; i < DS_XA_FANOUT; i++)
            ds_xa_free_rec(x, (ds_xanode*)n->slot[i]);
    }
    DYN_DS_FREE(n);
}

void dyn_xarray_free(dyn_xarray_t* x)
{
    if (!x)
        return;
    ds_xa_free_rec(x, x->root);
    DYN_DS_FREE(x);
}

size_t dyn_xarray_count(const dyn_xarray_t* x)
{
    return x->count;
}

static uint64_t ds_xa_span(uint8_t height)
{
    unsigned bits = (unsigned)height * DS_XA_SHIFT;
    return bits >= 64 ? 0 : (uint64_t)1 << bits;
}

void* dyn_xarray_load(const dyn_xarray_t* x, uint64_t index)
{
    ds_xanode* n = x->root;
    uint64_t span = ds_xa_span(x->height);
    if (!n || (span && index >= span))
        return NULL;
    while (n->shift) {
        n = (ds_xanode*)n->slot[(index >> n->shift) & (DS_XA_FANOUT - 1)];
        if (!n)
            return NULL;
    }
    if (!(n->present >> (index & (DS_XA_FANOUT - 1)) & 1))
        return NULL;
    return ds_xa_leaf_vals(n) + (size_t)(index & (DS_XA_FANOUT - 1)) * x->vstride;
}

static int ds_xa_grow(dyn_xarray_t* x, uint64_t index)
{
    if (!x->root) {
        x->root = ds_xa_node_new(x, 0);
        if (!x->root)
            return -1;
        x->height = 1;
    }
    while (ds_xa_span(x->height) && index >= ds_xa_span(x->height)) {
        ds_xanode* r = ds_xa_node_new(x, (uint8_t)(x->height * DS_XA_SHIFT));
        unsigned m;
        if (!r)
            return -1;
        r->slot[0] = x->root;
        if (x->root->present)
            r->present = 1;
        for (m = 0; m < DS_XA_MARKS; m++)
            if (x->root->marks[m])
                r->marks[m] = 1;
        x->root = r;
        x->height++;
    }
    return 0;
}

int dyn_xarray_store(dyn_xarray_t* x, uint64_t index, const void* val)
{
    ds_xanode* path[11];
    ds_xanode* n;
    unsigned depth = 0, b;
    uint8_t* v;
    if (ds_xa_grow(x, index) < 0)
        return -1;
    n = x->root;
    while (n->shift) {
        unsigned i = (unsigned)((index >> n->shift) & (DS_XA_FANOUT - 1));
        path[depth++] = n;
        if (!n->slot[i]) {
            n->slot[i] = ds_xa_node_new(x, (uint8_t)(n->shift - DS_XA_SHIFT));
            if (!n->slot[i])
                return -1;
        }
        n = (ds_xanode*)n->slot[i];
    }
    b = (unsigned)(index & (DS_XA_FANOUT - 1));
    v = ds_xa_leaf_vals(n) + (size_t)b * x->vstride;
    if (n->present >> b & 1) {
        ds_ops_release(&x->vops, v);
        ds_ops_copy(&x->vops, v, val);
        return 0;
    }
    ds_ops_copy(&x->vops, v, val);
    n->present |= (uint64_t)1 << b;
    while (depth--) {
        ds_xanode* p = path[depth];
        p->present |= (uint64_t)1 << ((index >> p->shift) & (DS_XA_FANOUT - 1));
    }
    x->count++;
    return 1;
}

static void ds_xa_refresh(ds_xanode* p, unsigned i)
{
    ds_xanode* c = (ds_xanode*)p->slot[i];
    unsigned m;
    uint64_t bit = (uint64_t)1 << i;
    if (!c || !c->present)
        p->present &= ~bit;
    else
        p->present |= bit;
    for (m = 0; m < DS_XA_MARKS; m++) {
        if (c && c->marks[m])
            p->marks[m] |= bit;
        else
            p->marks[m] &= ~bit;
    }
}

int dyn_xarray_erase(dyn_xarray_t* x, uint64_t index)
{
    ds_xanode* path[11];
    unsigned idx[11];
    ds_xanode* n = x->root;
    unsigned depth = 0, b, m;
    uint64_t span = ds_xa_span(x->height);
    if (!n || (span && index >= span))
        return 0;
    while (n->shift) {
        unsigned i = (unsigned)((index >> n->shift) & (DS_XA_FANOUT - 1));
        path[depth] = n;
        idx[depth++] = i;
        n = (ds_xanode*)n->slot[i];
        if (!n)
            return 0;
    }
    b = (unsigned)(index & (DS_XA_FANOUT - 1));
    if (!(n->present >> b & 1))
        return 0;
    ds_ops_release(&x->vops, ds_xa_leaf_vals(n) + (size_t)b * x->vstride);
    n->present &= ~((uint64_t)1 << b);
    for (m = 0; m < DS_XA_MARKS; m++)
        n->marks[m] &= ~((uint64_t)1 << b);
    x->count--;
    while (depth--) {
        ds_xanode* p = path[depth];
        ds_xanode* c = (ds_xanode*)p->slot[idx[depth]];
        if (c && !c->present) {
            ds_xa_free_rec(x, c);
            p->slot[idx[depth]] = NULL;
        }
        ds_xa_refresh(p, idx[depth]);
    }
    if (x->count == 0) {
        ds_xa_free_rec(x, x->root);
        x->root = NULL;
        x->height = 0;
    }
    return 1;
}

static int ds_xa_find_rec(const dyn_xarray_t* x, ds_xanode* n, uint64_t base, uint64_t from, uint64_t max, int mark, uint64_t* out)
{
    uint64_t width = (uint64_t)1 << n->shift;
    unsigned start = 0, i;
    uint64_t bits = mark < 0 ? n->present : n->marks[mark];
    if (from > base)
        start = (unsigned)((from - base) >> n->shift);
    if (start >= DS_XA_FANOUT)
        return 0;
    bits &= start ? ~(((uint64_t)1 << start) - 1) : ~(uint64_t)0;
    while (bits) {
        uint64_t child_base;
        i = (unsigned)__builtin_ctzll(bits);
        child_base = base + (uint64_t)i * width;
        if (child_base > max)
            return 0;
        if (n->shift == 0) {
            *out = child_base;
            return 1;
        }
        if (ds_xa_find_rec(x, (ds_xanode*)n->slot[i], child_base, from > child_base ? from : child_base, max, mark, out))
            return 1;
        bits &= bits - 1;
    }
    return 0;
}

static int ds_xa_find(const dyn_xarray_t* x, uint64_t* index, uint64_t max, int mark, void** val)
{
    uint64_t span = ds_xa_span(x->height), found;
    if (!x->root || (span && *index >= span) || *index > max)
        return 0;
    if (!ds_xa_find_rec(x, x->root, 0, *index, max, mark, &found))
        return 0;
    *index = found;
    if (val)
        *val = dyn_xarray_load(x, found);
    return 1;
}

int dyn_xarray_find(const dyn_xarray_t* x, uint64_t* index, uint64_t max, void** val)
{
    return ds_xa_find(x, index, max, -1, val);
}

int dyn_xarray_find_marked(const dyn_xarray_t* x, uint64_t* index, uint64_t max, unsigned mark, void** val)
{
    if (mark >= DS_XA_MARKS)
        return 0;
    return ds_xa_find(x, index, max, (int)mark, val);
}

int dyn_xarray_set_mark(dyn_xarray_t* x, uint64_t index, unsigned mark, int on)
{
    ds_xanode* path[11];
    unsigned idx[11];
    ds_xanode* n = x->root;
    unsigned depth = 0, b;
    uint64_t span = ds_xa_span(x->height);
    if (mark >= DS_XA_MARKS || !n || (span && index >= span))
        return -1;
    while (n->shift) {
        unsigned i = (unsigned)((index >> n->shift) & (DS_XA_FANOUT - 1));
        path[depth] = n;
        idx[depth++] = i;
        n = (ds_xanode*)n->slot[i];
        if (!n)
            return -1;
    }
    b = (unsigned)(index & (DS_XA_FANOUT - 1));
    if (!(n->present >> b & 1))
        return -1;
    if (on)
        n->marks[mark] |= (uint64_t)1 << b;
    else
        n->marks[mark] &= ~((uint64_t)1 << b);
    while (depth--)
        ds_xa_refresh(path[depth], idx[depth]);
    return 0;
}

int dyn_xarray_get_mark(const dyn_xarray_t* x, uint64_t index, unsigned mark)
{
    ds_xanode* n = x->root;
    uint64_t span = ds_xa_span(x->height);
    if (mark >= DS_XA_MARKS || !n || (span && index >= span))
        return 0;
    while (n->shift) {
        n = (ds_xanode*)n->slot[(index >> n->shift) & (DS_XA_FANOUT - 1)];
        if (!n)
            return 0;
    }
    return (int)(n->marks[mark] >> (index & (DS_XA_FANOUT - 1)) & 1);
}

uint64_t dyn_xarray_erase_range(dyn_xarray_t* x, uint64_t from, uint64_t max)
{
    uint64_t i = from, n = 0;
    while (i <= max && ds_xa_find(x, &i, max, -1, NULL)) {
        n += (uint64_t)dyn_xarray_erase(x, i);
        if (i == UINT64_MAX)
            break;
        i++;
    }
    return n;
}

static size_t ds_xa_bytes_rec(const dyn_xarray_t* x, const ds_xanode* n)
{
    size_t b = sizeof(*n);
    unsigned i;
    if (!n)
        return 0;
    if (n->shift == 0)
        return b + ((x->vstride * DS_XA_FANOUT) != 0 ? x->vstride * DS_XA_FANOUT : 1);
    for (i = 0; i < DS_XA_FANOUT; i++)
        b += ds_xa_bytes_rec(x, (const ds_xanode*)n->slot[i]);
    return b;
}

size_t dyn_xarray_bytes(const dyn_xarray_t* x)
{
    return sizeof(*x) + ds_xa_bytes_rec(x, x->root);
}

static void ds_xa_prune(dyn_xarray_t* x, ds_xanode* n)
{
    unsigned i;
    if (!n || n->shift == 0)
        return;
    for (i = 0; i < DS_XA_FANOUT; i++) {
        ds_xanode* c = (ds_xanode*)n->slot[i];
        if (!c)
            continue;
        if (!c->present) {
            ds_xa_free_rec(x, c);
            n->slot[i] = NULL;
        } else {
            ds_xa_prune(x, c);
        }
    }
}

void dyn_xarray_shrink(dyn_xarray_t* x)
{
    if (!x->root)
        return;
    if (!x->root->present) {
        ds_xa_free_rec(x, x->root);
        x->root = NULL;
        x->height = 0;
        return;
    }
    ds_xa_prune(x, x->root);
    while (x->height > 1 && x->root->present == 1) {
        ds_xanode* r = x->root;
        unsigned i;
        for (i = 1; i < DS_XA_FANOUT; i++)
            if (r->slot[i])
                break;
        if (i < DS_XA_FANOUT)
            break;
        x->root = (ds_xanode*)r->slot[0];
        x->height--;
        DYN_DS_FREE(r);
    }
}

void dyn_xarray_each(const dyn_xarray_t* x, dyn_xarray_visit_fn fn, void* ud)
{
    uint64_t i = 0;
    void* v;
    while (dyn_xarray_find(x, &i, UINT64_MAX, &v)) {
        fn(ud, i, v);
        if (i == UINT64_MAX)
            break;
        i++;
    }
}

unsigned dyn_xarray_marks(const dyn_xarray_t* x, uint64_t index)
{
    unsigned m, bits = 0;
    for (m = 0; m < DS_XA_MARKS; m++)
        bits |= (unsigned)(dyn_xarray_get_mark(x, index, m) != 0) << m;
    return bits;
}

uint32_t dyn_xarray_collect(const dyn_xarray_t* x, uint64_t from, uint64_t max, uint32_t limit, int reverse,
    uint64_t* idx, const void** vals, uint8_t* marks)
{
    uint32_t k = 0, i;
    void* v;
    while (k < limit && from <= max && dyn_xarray_find(x, &from, max, &v)) {
        if (idx)
            idx[k] = from;
        if (vals)
            vals[k] = v;
        if (marks)
            marks[k] = (uint8_t)dyn_xarray_marks(x, from);
        k++;
        if (from == UINT64_MAX)
            break;
        from++;
    }
    for (i = 0; reverse && i < k / 2; i++) {
        uint32_t j = k - 1 - i;
        if (idx) {
            uint64_t t = idx[i];
            idx[i] = idx[j];
            idx[j] = t;
        }
        if (vals) {
            const void* t = vals[i];
            vals[i] = vals[j];
            vals[j] = t;
        }
        if (marks) {
            uint8_t t = marks[i];
            marks[i] = marks[j];
            marks[j] = t;
        }
    }
    return k;
}

void dyn_xarray_load_many(const dyn_xarray_t* x, const uint64_t* ix, uint32_t n, const void** out)
{
    uint32_t i;
    for (i = 0; i < n; i++)
        out[i] = dyn_xarray_load(x, ix[i]);
}

void dyn_xarray_has_many(const dyn_xarray_t* x, const uint64_t* ix, uint32_t n, uint8_t* out)
{
    uint32_t i;
    for (i = 0; i < n; i++)
        out[i] = dyn_xarray_load(x, ix[i]) != NULL;
}

uint64_t dyn_xarray_erase_many(dyn_xarray_t* x, const uint64_t* ix, uint32_t n)
{
    uint32_t i;
    uint64_t c = 0;
    for (i = 0; i < n; i++)
        c += (uint64_t)dyn_xarray_erase(x, ix[i]);
    return c;
}

int dyn_xarray_store_many(dyn_xarray_t* x, const uint64_t* ix, const void* vals, size_t stride, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++)
        if (dyn_xarray_store(x, ix[i], (const uint8_t*)vals + (size_t)i * stride) < 0)
            return -1;
    return 0;
}

int64_t dyn_xarray_find_marked_many(const dyn_xarray_t* x, unsigned mark, uint64_t from, uint64_t max,
    uint32_t limit, uint64_t max_index, double** out)
{
    uint32_t n = 0, cap = 0;
    double* buf = NULL;
    *out = NULL;
    while (n < limit && from <= max && dyn_xarray_find_marked(x, &from, max, mark, NULL)) {
        if (from > max_index) {
            DYN_DS_FREE(buf);
            return -2;
        }
        if (n == cap) {
            uint32_t nc = cap ? cap * 2 : 16;
            double* nb = (double*)DYN_DS_REALLOC(buf, sizeof(double) * nc);
            if (!nb) {
                DYN_DS_FREE(buf);
                return -1;
            }
            buf = nb;
            cap = nc;
        }
        buf[n++] = (double)from;
        if (from == UINT64_MAX)
            break;
        from++;
    }
    *out = buf;
    return n;
}

int64_t dyn_xarray_find_marked_into(const dyn_xarray_t* x, unsigned mark, uint64_t from, uint64_t max,
    const dyn_tview_t* t, uint64_t max_index)
{
    uint32_t n = 0, limit = t->n > UINT32_MAX ? UINT32_MAX : (uint32_t)t->n;
    int raw = t->kind == DYN_ELEM_U64 || t->kind == DYN_ELEM_I64;
    while (n < limit && from <= max && dyn_xarray_find_marked(x, &from, max, mark, NULL)) {
        if (from > max_index)
            return -2;
        if (raw)
            memcpy(t->p + (size_t)n * 8, &from, 8);
        else
            dyn_tview_put(t, n, (double)from);
        n++;
        if (from == UINT64_MAX)
            break;
        from++;
    }
    return n;
}

int dyn_xarray_clone(dyn_xarray_t* dst, const dyn_xarray_t* src)
{
    uint64_t i = 0;
    void* v;
    unsigned m;
    if (dst->count)
        return -1;
    while (dyn_xarray_find(src, &i, UINT64_MAX, &v)) {
        if (dyn_xarray_store(dst, i, v) < 0)
            return -1;
        for (m = 0; m < DS_XA_MARKS; m++)
            if (dyn_xarray_get_mark(src, i, m))
                dyn_xarray_set_mark(dst, i, m, 1);
        if (i == UINT64_MAX)
            break;
        i++;
    }
    return 0;
}

int dyn_xarray_equal(const dyn_xarray_t* a, const dyn_xarray_t* b, dyn_xarray_eq_fn eq, void* ud)
{
    uint64_t i = 0;
    void *v, *w;
    int r;
    if (a->count != b->count)
        return 0;
    while (dyn_xarray_find(a, &i, UINT64_MAX, &v)) {
        w = dyn_xarray_load(b, i);
        if (!w)
            return 0;
        if ((r = eq(ud, v, w)) != 1)
            return r;
        if (dyn_xarray_marks(a, i) != dyn_xarray_marks(b, i))
            return 0;
        if (i == UINT64_MAX)
            break;
        i++;
    }
    return 1;
}
