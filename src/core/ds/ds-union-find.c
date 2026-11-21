#include "ds-internal.h"
#include "ds-heap.h"
#include "ds-union-find.h"

uint32_t ds_uf_find(uint32_t* p, uint32_t x)
{
    while (p[x] != x) {
        p[x] = p[p[x]];
        x = p[x];
    }
    return x;
}

int dyn_uf_init(dyn_uf_t* u, uint32_t n)
{
    uint32_t i;
    u->n = n;
    u->size = NULL;
    u->parent = n ? (uint32_t*)DYN_DS_MALLOC((size_t)n * sizeof(uint32_t)) : NULL;
    u->rank = n ? (uint8_t*)DYN_DS_CALLOC(n, 1) : NULL;
    if (n && (!u->parent || !u->rank)) {
        dyn_uf_free(u);
        return -1;
    }
    for (i = 0; i < n; i++)
        u->parent[i] = i;
    u->sets = n;
    return 0;
}

void dyn_uf_free(dyn_uf_t* u)
{
    DYN_DS_FREE(u->parent);
    DYN_DS_FREE(u->rank);
    DYN_DS_FREE(u->size);
    u->parent = NULL;
    u->rank = NULL;
    u->size = NULL;
    u->n = u->sets = 0;
}

void dyn_uf_clear(dyn_uf_t* u)
{
    uint32_t i, n = u->n;
    uint32_t* restrict p = u->parent;
    dyn_uf_shrink(u);
    for (i = 0; i < n; i++)
        p[i] = i;
    if (n)
        memset(u->rank, 0, n);
    u->sets = n;
}

void dyn_uf_shrink(dyn_uf_t* u)
{
    DYN_DS_FREE(u->size);
    u->size = NULL;
}

int dyn_uf_union(dyn_uf_t* u, uint32_t x, uint32_t y)
{
    uint32_t rx = dyn_uf_find(u, x), ry = dyn_uf_find(u, y);
    if (rx == ry)
        return 0;
    if (u->rank[rx] < u->rank[ry]) {
        uint32_t t = rx;
        rx = ry;
        ry = t;
    }
    u->parent[ry] = rx;
    if (u->rank[rx] == u->rank[ry])
        u->rank[rx]++;
    if (u->size)
        u->size[rx] += u->size[ry];
    u->sets--;
    return 1;
}

int dyn_uf_clone(dyn_uf_t* dst, const dyn_uf_t* src)
{
    dst->n = src->n;
    dst->sets = src->sets;
    dst->size = NULL;
    dst->parent = src->n ? (uint32_t*)DYN_DS_MALLOC((size_t)src->n * sizeof(uint32_t)) : NULL;
    dst->rank = src->n ? (uint8_t*)DYN_DS_MALLOC(src->n) : NULL;
    if (src->n && (!dst->parent || !dst->rank)) {
        dyn_uf_free(dst);
        return -1;
    }
    if (src->n) {
        memcpy(dst->parent, src->parent, (size_t)src->n * sizeof(uint32_t));
        memcpy(dst->rank, src->rank, src->n);
    }
    return 0;
}

int dyn_uf_equal(dyn_uf_t* a, dyn_uf_t* b)
{
    uint32_t i, n = a->n;
    if (n != b->n || a->sets != b->sets)
        return 0;
    for (i = 0; i < n; i++)
        if (dyn_uf_find(b, i) != dyn_uf_find(b, dyn_uf_find(a, i)))
            return 0;
    return 1;
}

uint32_t dyn_uf_union_many(dyn_uf_t* u, const uint32_t* xs, const uint32_t* ys, uint32_t k)
{
    uint32_t i, merged = 0;
    for (i = 0; i < k; i++)
        merged += (uint32_t)dyn_uf_union(u, xs[i], ys[i]);
    return merged;
}

void dyn_uf_connected_many(dyn_uf_t* u, const uint32_t* xs, const uint32_t* ys, uint32_t k, uint8_t* restrict out)
{
    uint32_t i;
    for (i = 0; i < k; i++)
        out[i] = dyn_uf_find(u, xs[i]) == dyn_uf_find(u, ys[i]);
}

void dyn_uf_find_many(dyn_uf_t* u, const uint32_t* xs, uint32_t k, uint32_t* out)
{
    uint32_t i;
    for (i = 0; i < k; i++)
        out[i] = dyn_uf_find(u, xs[i]);
}

void dyn_uf_labels(dyn_uf_t* u, uint32_t first, uint32_t count, uint32_t* out)
{
    uint32_t i;
    for (i = 0; i < count; i++)
        out[i] = dyn_uf_find(u, first + i);
}

uint32_t dyn_uf_copy_into(dyn_uf_t* u, uint32_t start, const dyn_tview_t* t)
{
    uint32_t i, m, left = start < u->n ? u->n - start : 0;
    uint32_t k = t->n < left ? (uint32_t)t->n : left;
    uint32_t buf[256];
    for (i = 0; i < k; i += m) {
        m = k - i < 256 ? k - i : 256;
        dyn_uf_labels(u, start + i, m, buf);
        dyn_tview_put_u32s(t, i, buf, m);
    }
    return k;
}

void dyn_uf_union_labels(dyn_uf_t* u, const uint32_t* labels)
{
    uint32_t i, n = u->n;
    for (i = 0; i < n; i++)
        dyn_uf_union(u, i, labels[i]);
}

uint32_t dyn_uf_set_size(dyn_uf_t* u, uint32_t x)
{
    if (!u->size) {
        uint32_t i, n = u->n;
        uint32_t* restrict size = (uint32_t*)DYN_DS_CALLOC(n ? n : 1, sizeof(uint32_t));
        if (!size)
            return 0;
        for (i = 0; i < n; i++)
            size[dyn_uf_find(u, i)]++;
        u->size = size;
    }
    return u->size[dyn_uf_find(u, x)];
}

int dyn_uf_components(dyn_uf_t* u, uint32_t* restrict order, uint32_t* restrict off)
{
    uint32_t i, g = 0, sum = 0, n = u->n;
    uint32_t* restrict id = (uint32_t*)DYN_DS_MALLOC((size_t)(n ? n : 1) * sizeof(uint32_t));
    if (!id)
        return -1;
    memset(id, 0xFF, (size_t)n * sizeof(uint32_t));
    memset(off, 0, ((size_t)u->sets + 1) * sizeof(uint32_t));
    for (i = 0; i < n; i++) {
        uint32_t r = dyn_uf_find(u, i);
        if (id[r] == UINT32_MAX)
            id[r] = g++;
        off[id[r]]++;
    }
    for (i = 0; i < g; i++) {
        uint32_t c = off[i];
        off[i] = sum;
        sum += c;
    }
    off[g] = sum;
    for (i = 0; i < n; i++)
        order[off[id[dyn_uf_find(u, i)]]++] = i;
    for (i = g; i > 0; i--)
        off[i] = off[i - 1];
    off[0] = 0;
    DYN_DS_FREE(id);
    return 0;
}

size_t dyn_uf_bytes(const dyn_uf_t* u)
{
    return (size_t)u->n * (sizeof(uint32_t) + 1) + (u->size ? (size_t)u->n * sizeof(uint32_t) : 0);
}

dyn_uf_rec_kind dyn_uf_record_kind(const dyn_uf_t* u, uint32_t identity_max)
{
    uint32_t i, n = u->n;
    const uint32_t* p = u->parent;
    const uint8_t* rank = u->rank;
    if (n > identity_max)
        return DYN_UF_REC_DELTA;
    for (i = 0; i < n; i++)
        if (p[i] != i || rank[i])
            return DYN_UF_REC_DELTA;
    return DYN_UF_REC_IDENTITY;
}

int dyn_uf_encode(const dyn_uf_t* u, dyn_uf_rec_kind kind, const dyn_uf_sink* s)
{
    uint32_t i, j, n = u->n;
    const uint32_t* p = u->parent;
    const uint8_t* rank = u->rank;
    const dyn_uf_sink k = *s;
    if (kind != DYN_UF_REC_DELTA)
        return 0;
    for (i = 0; i < n; i++) {
        int64_t d = (int64_t)p[i] - (int64_t)i;
        if (k.put_uvarint(k.ud, ((uint64_t)d << 1) ^ (uint64_t)(d >> 63)) < 0)
            return -1;
    }
    for (i = 0; i < n; i = j) {
        uint8_t rk = rank[i];
        for (j = i + 1; j < n && rank[j] == rk; j++) { }
        if (k.put_uvarint(k.ud, j - i) < 0 || k.put_u8(k.ud, rk) < 0)
            return -1;
    }
    return 0;
}

static int dyn_uf_decode_delta(dyn_uf_t* u, const dyn_uf_source* s)
{
    uint32_t i, n = u->n;
    uint32_t* restrict p = u->parent;
    uint8_t* rank = u->rank;
    const dyn_uf_source k = *s;
    for (i = 0; i < n; i++) {
        uint64_t z;
        int64_t d;
        if (k.get_uvarint(k.ud, &z) < 0)
            return -1;
        d = (int64_t)(z >> 1) ^ -(int64_t)(z & 1);
        if (d < -(int64_t)i || d >= (int64_t)n - (int64_t)i)
            return -1;
        p[i] = (uint32_t)((int64_t)i + d);
    }
    i = 0;
    while (i < n) {
        uint64_t run;
        uint8_t rk;
        if (k.get_uvarint(k.ud, &run) < 0 || k.get_u8(k.ud, &rk) < 0 || !run || run > (uint64_t)(n - i))
            return -1;
        memset(rank + i, rk, (size_t)run);
        i += (uint32_t)run;
    }
    return 0;
}

int dyn_uf_decode(dyn_uf_t* u, dyn_uf_rec_kind kind, uint32_t sets, const dyn_uf_source* s)
{
    uint32_t i, roots;
    int rc;
    if (sets > u->n)
        return -1;
    if (kind == DYN_UF_REC_IDENTITY)
        return 0;
    if (kind == DYN_UF_REC_DELTA) {
        if (dyn_uf_decode_delta(u, s) < 0)
            return -1;
    } else {
        uint32_t n = u->n;
        uint32_t* restrict parent = u->parent;
        uint8_t* rank = u->rank;
        const dyn_uf_source k = *s;
        for (i = 0; i < n; i++) {
            uint32_t p;
            if (k.get_u32(k.ud, &p) < 0 || k.get_u8(k.ud, &rank[i]) < 0 || p >= n)
                return -1;
            parent[i] = p;
        }
    }
    rc = dyn_uf_validate(u, &roots);
    if (rc)
        return rc < 0 ? -2 : -1;
    u->sets = roots;
    return 0;
}

int dyn_uf_validate(const dyn_uf_t* u, uint32_t* nroots)
{
    uint32_t n = u->n, i, roots = 0;
    uint8_t* st = (uint8_t*)DYN_DS_CALLOC(n ? n : 1, 1);
    if (!st)
        return -1;
    for (i = 0; i < n; i++) {
        uint32_t x = i, y;
        int cyc = 0;
        while (st[x] == 0 && u->parent[x] != x) {
            st[x] = 1;
            x = u->parent[x];
        }
        if (st[x] == 1 && u->parent[x] != x)
            cyc = 1;
        y = i;
        while (st[y] == 1) {
            st[y] = cyc ? 0 : 2;
            y = u->parent[y];
        }
        if (cyc) {
            DYN_DS_FREE(st);
            return 1;
        }
    }
    for (i = 0; i < n; i++)
        if (u->parent[i] == i)
            roots++;
    DYN_DS_FREE(st);
    *nroots = roots;
    return 0;
}
