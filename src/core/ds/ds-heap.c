#include "ds-internal.h"
#include "ds-heap.h"

void ds_heap_push(ds_heap_item* h, size_t* n, ds_heap_item it)
{
    size_t i = (*n)++;
    while (i > 0) {
        size_t p = (i - 1) / 2;
        if (h[p].d <= it.d)
            break;
        h[i] = h[p];
        i = p;
    }
    h[i] = it;
}

ds_heap_item ds_heap_pop(ds_heap_item* h, size_t* n)
{
    ds_heap_item top = h[0], last = h[--(*n)];
    size_t i = 0;
    for (;;) {
        size_t c = 2 * i + 1;
        if (c >= *n)
            break;
        if (c + 1 < *n && h[c + 1].d < h[c].d)
            c++;
        if (last.d <= h[c].d)
            break;
        h[i] = h[c];
        i = c;
    }
    if (*n)
        h[i] = last;
    return top;
}

void dyn_heap_init(dyn_heap_t* h)
{
    h->items = NULL;
    h->count = 0;
    h->cap = 0;
}

void dyn_heap_free(dyn_heap_t* h, dyn_cell_free_fn release, void* ud)
{
    uint32_t i;
    if (release)
        for (i = 0; i < h->count; i++)
            release(ud, &h->items[i]);
    DYN_DS_FREE(h->items);
    dyn_heap_init(h);
}

int dyn_heap_reserve(dyn_heap_t* h, uint32_t need)
{
    uint32_t ncap;
    dyn_cell_t* ni;
    if (need <= h->cap)
        return 0;
    if (need > UINT32_MAX / (uint32_t)sizeof(dyn_cell_t))
        return -1;
    ncap = h->cap ? h->cap : 8;
    while (ncap < need) {
        if (ncap > UINT32_MAX / 2 || ncap > UINT32_MAX / (uint32_t)sizeof(dyn_cell_t) / 2) {
            ncap = need;
            break;
        }
        ncap *= 2;
    }
    ni = (dyn_cell_t*)DYN_DS_REALLOC(h->items, (size_t)ncap * sizeof(dyn_cell_t));
    if (!ni)
        return -1;
    h->items = ni;
    h->cap = ncap;
    return 0;
}

int dyn_heap_heapify(dyn_heap_t* h, uint32_t start, dyn_heap_cmp_fn cmp, void* ud)
{
    uint32_t i, k = h->count - start, lg = 0;
    while (((uint64_t)1 << lg) < (uint64_t)h->count + 1)
        lg++;
    if (start && (uint64_t)k * lg < (uint64_t)h->count) {
        for (i = start; i < h->count; i++)
            if (dyn_heap_sift_up(h, i, cmp, ud) < 0)
                return -1;
        return 0;
    }
    for (i = h->count / 2; i-- > 0;)
        if (dyn_heap_sift_down(h, i, cmp, ud) < 0)
            return -1;
    return 0;
}

int dyn_heap_pop(dyn_heap_t* h, dyn_cell_t* out, dyn_heap_cmp_fn cmp, void* ud)
{
    dyn_cell_t top;
    if (h->count == 0)
        return 0;
    top = h->items[0];
    h->count--;
    if (h->count > 0) {
        h->items[0] = h->items[h->count];
        if (dyn_heap_sift_down(h, 0, cmp, ud) < 0) {
            h->items[h->count] = h->items[0];
            h->items[0] = top;
            h->count++;
            return -1;
        }
    }
    *out = top;
    return 1;
}

static int heap_sift_down_log(dyn_heap_t* h, dyn_heap_cmp_fn cmp, void* ud, uint64_t* log)
{
    uint32_t path[64], bits = 0;
    int depth = 0, m, c;
    dyn_cell_t x = h->items[0];
    path[0] = 0;
    while (2 * path[depth] + 1 < h->count && depth < 63) {
        uint32_t l = 2 * path[depth] + 1, r = l + 1, pick = l;
        if (r < h->count) {
            c = cmp(ud, &h->items[r], &h->items[l]);
            if (c == DYN_HEAP_ABORT)
                return -1;
            if (c < 0)
                pick = r;
        }
        path[++depth] = pick;
    }
    m = depth;
    while (m > 0) {
        c = cmp(ud, &x, &h->items[path[m]]);
        if (c == DYN_HEAP_ABORT)
            return -1;
        if (c >= 0)
            break;
        m--;
    }
    for (c = 0; c < m; c++) {
        h->items[path[c]] = h->items[path[c + 1]];
        if (path[c + 1] == 2 * path[c] + 2)
            bits |= 1u << c;
    }
    h->items[path[m]] = x;
    *log = ((uint64_t)(uint32_t)m << 32) | bits;
    return 0;
}

int dyn_heap_pop_log(dyn_heap_t* h, dyn_cell_t* out, uint64_t* log, dyn_heap_cmp_fn cmp, void* ud)
{
    dyn_cell_t top;
    if (h->count == 0)
        return 0;
    top = h->items[0];
    h->count--;
    *log = 0;
    if (h->count > 0) {
        h->items[0] = h->items[h->count];
        if (heap_sift_down_log(h, cmp, ud, log) < 0) {
            h->items[h->count] = h->items[0];
            h->items[0] = top;
            h->count++;
            return -1;
        }
    }
    *out = top;
    return 1;
}

void dyn_heap_unpop(dyn_heap_t* h, const dyn_cell_t* v, uint64_t log)
{
    uint32_t m = (uint32_t)(log >> 32), bits = (uint32_t)log, p[33], c;
    if (h->count > 0) {
        dyn_cell_t x;
        if (m > 32)
            m = 32;
        p[0] = 0;
        for (c = 0; c < m; c++)
            p[c + 1] = 2 * p[c] + 1 + ((bits >> c) & 1u);
        x = h->items[p[m]];
        for (c = m; c > 0; c--)
            h->items[p[c]] = h->items[p[c - 1]];
        h->items[h->count] = x;
    }
    h->items[0] = *v;
    h->count++;
}

int dyn_heap_replace_top(dyn_heap_t* h, const dyn_cell_t* in, dyn_cell_t* out, dyn_heap_cmp_fn cmp, void* ud)
{
    dyn_cell_t top = h->items[0];
    h->items[0] = *in;
    if (dyn_heap_sift_down(h, 0, cmp, ud) < 0) {
        h->items[0] = top;
        return -1;
    }
    *out = top;
    return 0;
}

void dyn_heap_shrink(dyn_heap_t* h)
{
    dyn_cell_t* ni;
    if (h->cap == h->count)
        return;
    if (h->count == 0) {
        DYN_DS_FREE(h->items);
        h->items = NULL;
        h->cap = 0;
        return;
    }
    ni = (dyn_cell_t*)DYN_DS_REALLOC(h->items, (size_t)h->count * sizeof(dyn_cell_t));
    if (!ni)
        return;
    h->items = ni;
    h->cap = h->count;
}

size_t dyn_heap_bytes(const dyn_heap_t* h)
{
    return (size_t)h->cap * sizeof(dyn_cell_t);
}

int dyn_heap_push(dyn_heap_t* h, const dyn_cell_t* v, dyn_heap_cmp_fn cmp, void* ud)
{
    if (h->count >= DYN_DS_MAX_ITEMS || dyn_heap_reserve(h, h->count + 1))
        return -1;
    h->items[h->count++] = *v;
    if (dyn_heap_sift_up(h, h->count - 1, cmp, ud) < 0) {
        h->count--;
        return -2;
    }
    return 0;
}

int dyn_heap_push_many(dyn_heap_t* h, const dyn_cell_t* v, uint32_t n, dyn_cell_num_fn accept, void* accept_ud,
    uint32_t* bad, int exact, dyn_heap_cmp_fn cmp, void* ud)
{
    dyn_cell_t* backup = NULL;
    uint32_t old = h->count, i;
    double x;
    if (accept)
        for (i = 0; i < n; i++)
            if (!accept(accept_ud, &v[i], &x)) {
                *bad = i;
                return -3;
            }
    if ((uint64_t)old + n > DYN_DS_MAX_ITEMS || dyn_heap_reserve(h, old + n))
        return -1;
    if (exact && old) {
        backup = (dyn_cell_t*)DYN_DS_MALLOC(sizeof(dyn_cell_t) * old);
        if (!backup)
            return -1;
        memcpy(backup, h->items, sizeof(dyn_cell_t) * old);
    }
    if (n)
        memcpy(h->items + old, v, sizeof(dyn_cell_t) * n);
    h->count = old + n;
    if (dyn_heap_heapify(h, old, cmp, ud) < 0) {
        if (backup)
            memcpy(h->items, backup, sizeof(dyn_cell_t) * old);
        h->count = old;
        DYN_DS_FREE(backup);
        return -2;
    }
    DYN_DS_FREE(backup);
    return 0;
}

void dyn_heap_untake(dyn_heap_t* h, const dyn_cell_t* out, const uint64_t* log, uint32_t n)
{
    while (n > 0) {
        n--;
        dyn_heap_unpop(h, &out[n], log[n]);
    }
}

int64_t dyn_heap_take(dyn_heap_t* h, uint32_t want, dyn_cell_t* out, uint64_t* log,
    dyn_cell_num_fn accept, void* accept_ud, dyn_heap_cmp_fn cmp, void* ud)
{
    uint32_t n = 0;
    double x;
    while (n < want && h->count) {
        if (accept && !accept(accept_ud, &h->items[0], &x))
            break;
        if (dyn_heap_pop_log(h, &out[n], &log[n], cmp, ud) < 0) {
            dyn_heap_untake(h, out, log, n);
            return -2;
        }
        n++;
    }
    return n;
}

int dyn_heap_push_pop(dyn_heap_t* h, const dyn_cell_t* in, dyn_cell_t* out, int replace,
    dyn_heap_cmp_fn cmp, void* ud)
{
    int rc;
    if (h->count == 0) {
        if (!replace)
            return DYN_HEAP_REJECTED;
        if (dyn_heap_reserve(h, 1))
            return -1;
        h->items[0] = *in;
        h->count = 1;
        return DYN_HEAP_INSERTED;
    }
    if (!replace) {
        rc = cmp(ud, in, &h->items[0]);
        if (rc == DYN_HEAP_ABORT)
            return -2;
        if (rc <= 0)
            return DYN_HEAP_REJECTED;
    }
    return dyn_heap_replace_top(h, in, out, cmp, ud) < 0 ? -2 : DYN_HEAP_SWAPPED;
}

uint32_t dyn_heap_copy(const dyn_heap_t* h, dyn_cell_t* out, dyn_cell_dup_fn dup, void* ud)
{
    uint32_t i;
    if (!dup) {
        if (h->count)
            memcpy(out, h->items, sizeof(dyn_cell_t) * h->count);
        return h->count;
    }
    for (i = 0; i < h->count; i++)
        dup(ud, &h->items[i], &out[i]);
    return h->count;
}

void dyn_heap_each(const dyn_heap_t* h, dyn_cell_visit_fn fn, void* ud)
{
    uint32_t i;
    for (i = 0; i < h->count; i++)
        fn(ud, &h->items[i]);
}

int dyn_heap_clone(dyn_heap_t* dst, const dyn_heap_t* src, dyn_cell_dup_fn dup, void* ud)
{
    if (dst->count || dyn_heap_reserve(dst, src->count))
        return -1;
    dst->count = dyn_heap_copy(src, dst->items, dup, ud);
    return 0;
}

int64_t dyn_heap_sorted(const dyn_heap_t* h, uint32_t k, int reverse, dyn_cell_t* out, dyn_cell_dup_fn dup,
    dyn_cell_free_fn release, void* cell_ud, dyn_heap_cmp_fn cmp, void* ud)
{
    dyn_heap_t tmp;
    uint32_t n = 0, i;
    dyn_heap_init(&tmp);
    if (dyn_heap_reserve(&tmp, h->count ? h->count : 1))
        return -1;
    tmp.count = dyn_heap_copy(h, tmp.items, dup, cell_ud);
    if (k > h->count)
        k = h->count;
    while (n < k) {
        int r = dyn_heap_pop(&tmp, &out[n], cmp, ud);
        if (r < 0) {
            dyn_heap_free(&tmp, release, cell_ud);
            if (release)
                while (n > 0)
                    release(cell_ud, &out[--n]);
            return -2;
        }
        if (!r)
            break;
        n++;
    }
    dyn_heap_free(&tmp, release, cell_ud);
    for (i = 0; reverse && i < n / 2; i++) {
        dyn_cell_t s = out[i];
        out[i] = out[n - 1 - i];
        out[n - 1 - i] = s;
    }
    return n;
}

int dyn_heap_sorted_equal(const dyn_cell_t* a, const dyn_cell_t* b, uint32_t n,
    dyn_heap_cmp_fn group, void* ud, dyn_cell_eq_fn eq, void* eq_ud)
{
    uint8_t* used = (uint8_t*)DYN_DS_CALLOC(n ? n : 1, 1);
    uint32_t s, j, i, k;
    int res = 1;
    if (!used)
        return -1;
    for (s = 0; s < n && res == 1; s = j) {
        j = s + 1;
        if (group)
            while (j < n) {
                int r = group(ud, &a[s], &a[j]);
                if (r == DYN_HEAP_ABORT) {
                    res = -2;
                    goto done;
                }
                if (r != 0)
                    break;
                j++;
            }
        for (i = s; i < j && res == 1; i++) {
            for (k = s; k < j; k++)
                if (!used[k]) {
                    int e = eq(eq_ud, &a[i], &b[k]);
                    if (e < 0) {
                        res = e;
                        goto done;
                    }
                    if (e)
                        break;
                }
            if (k == j)
                res = 0;
            else
                used[k] = 1;
        }
    }
done:
    DYN_DS_FREE(used);
    return res;
}
