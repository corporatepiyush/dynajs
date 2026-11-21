#include "ds-internal.h"
#include "ds-topk.h"

typedef struct {
    const char* key;
    uint32_t klen;
    double count, err;
} ds_topk_cand;

typedef int (*ds_topk_cmp_fn)(const void* ctx, uint32_t a, uint32_t b);

static void dyn_topk_swap(dyn_topk_t* t, uint32_t a, uint32_t b)
{
    uint32_t x = t->heap[a];
    t->heap[a] = t->heap[b];
    t->heap[b] = x;
    t->s[t->heap[a]].hpos = a;
    t->s[t->heap[b]].hpos = b;
}

static int dyn_topk_keycmp(const char* a, uint32_t an, const char* b, uint32_t bn)
{
    uint32_t m = an < bn ? an : bn;
    int c = m ? memcmp(a, b, m) : 0;
    return c ? c : (an > bn) - (an < bn);
}

static int dyn_topk_less(const dyn_topk_t* t, uint32_t a, uint32_t b)
{
    const dyn_topk_slot *x = &t->s[t->heap[a]], *y = &t->s[t->heap[b]];
    if (x->count != y->count)
        return x->count < y->count;
    return dyn_topk_keycmp(x->key, x->klen, y->key, y->klen) < 0;
}

static void dyn_topk_down(dyn_topk_t* t, uint32_t i)
{
    for (;;) {
        uint32_t l = 2 * i + 1, r = l + 1, m = i;
        if (l < t->n && dyn_topk_less(t, l, m))
            m = l;
        if (r < t->n && dyn_topk_less(t, r, m))
            m = r;
        if (m == i)
            return;
        dyn_topk_swap(t, i, m);
        i = m;
    }
}

static void dyn_topk_up(dyn_topk_t* t, uint32_t i)
{
    while (i) {
        uint32_t p = (i - 1) / 2;
        if (!dyn_topk_less(t, i, p))
            return;
        dyn_topk_swap(t, i, p);
        i = p;
    }
}

static uint64_t dyn_topk_hash(const dyn_topk_t* t, const char* k, size_t n)
{
    return dyn_ds_xxh64(k, n, t->seed);
}

int dyn_topk_init(dyn_topk_t* t, uint32_t k, uint64_t seed)
{
    memset(t, 0, sizeof(*t));
    if (k == 0 || k > DYN_TOPK_MAX_K)
        return DYN_TOPK_EINVAL;
    t->k = k;
    t->seed = seed;
    t->s = (dyn_topk_slot*)DYN_DS_CALLOC(k, sizeof(dyn_topk_slot));
    t->heap = (uint32_t*)DYN_DS_CALLOC(k, sizeof(uint32_t));
    if (!t->s || !t->heap) {
        dyn_topk_free(t);
        return DYN_TOPK_ENOMEM;
    }
    return DYN_TOPK_OK;
}

void dyn_topk_free(dyn_topk_t* t)
{
    uint32_t i;
    for (i = 0; t->s && i < t->n; i++)
        DYN_DS_FREE(t->s[i].key);
    DYN_DS_FREE(t->s);
    DYN_DS_FREE(t->heap);
    dyn_ds_smap_free(&t->idx);
    t->s = NULL;
    t->heap = NULL;
    t->n = 0;
}

static int dyn_topk_bump(dyn_topk_t* t, const char* k, size_t n, uint64_t h, double c, char** evicted, size_t* evn)
{
    dyn_ds_sent* e = dyn_ds_smap_find(&t->idx, k, n, h);
    *evicted = NULL;
    *evn = 0;
    if (e) {
        dyn_topk_slot* s = &t->s[e->v];
        s->count += c;
        t->total += c;
        dyn_topk_down(t, s->hpos);
        return DYN_TOPK_OK;
    }
    if (n > UINT32_MAX - 1)
        return DYN_TOPK_EINVAL;
    if (t->n < t->k) {
        uint32_t i = t->n;
        dyn_topk_slot* s = &t->s[i];
        char* nk = (char*)dyn_ds_bytes_dup(k, n);
        if (!nk)
            return DYN_TOPK_ENOMEM;
        if (!dyn_ds_smap_insert(&t->idx, nk, n, h, i)) {
            DYN_DS_FREE(nk);
            return DYN_TOPK_ENOMEM;
        }
        s->key = nk;
        s->klen = (uint32_t)n;
        s->count = c;
        s->err = 0;
        t->heap[i] = i;
        s->hpos = i;
        t->n++;
        t->total += c;
        dyn_topk_up(t, i);
        return DYN_TOPK_OK;
    }
    {
        uint32_t si = t->heap[0];
        dyn_topk_slot* s = &t->s[si];
        char* nk = (char*)dyn_ds_bytes_dup(k, n);
        dyn_ds_sent* old;
        if (!nk)
            return DYN_TOPK_ENOMEM;
        if (!dyn_ds_smap_insert(&t->idx, nk, n, h, si)) {
            DYN_DS_FREE(nk);
            return DYN_TOPK_ENOMEM;
        }
        old = dyn_ds_smap_find(&t->idx, s->key, s->klen, dyn_topk_hash(t, s->key, s->klen));
        if (old)
            dyn_ds_smap_remove(&t->idx, old);
        *evicted = s->key;
        *evn = s->klen;
        s->key = nk;
        s->klen = (uint32_t)n;
        s->err = s->count;
        s->count += c;
        t->total += c;
        dyn_topk_down(t, 0);
        return DYN_TOPK_OK;
    }
}

uint64_t dyn_topk_key_hash(const dyn_topk_t* t, const char* k, size_t n)
{
    return dyn_topk_hash(t, k, n);
}

int dyn_topk_add(dyn_topk_t* t, const char* k, size_t n, double c, char** evicted, size_t* evn)
{
    return dyn_topk_add_hashed(t, k, n, dyn_topk_hash(t, k, n), c, evicted, evn);
}

int dyn_topk_add_hashed(dyn_topk_t* t, const char* k, size_t n, uint64_t h, double c, char** evicted, size_t* evn)
{
    *evicted = NULL;
    *evn = 0;
    if (!(c > 0) || !isfinite(c))
        return DYN_TOPK_EINVAL;
    if (!isfinite(t->total + c))
        return DYN_TOPK_EOVERFLOW;
    return dyn_topk_bump(t, k, n, h, c, evicted, evn);
}

int dyn_topk_add_many(dyn_topk_t* t, const uint8_t* buf, const uint32_t* off, const double* counts, uint32_t n, uint32_t* done)
{
    uint32_t i;
    double total = t->total;
    for (i = 0; i < n; i++) {
        double c = counts ? counts[i] : 1;
        *done = i;
        if (!(c > 0) || !isfinite(c))
            return DYN_TOPK_EINVAL;
        total += c;
        if (!isfinite(total))
            return DYN_TOPK_EOVERFLOW;
    }
    for (i = 0; i < n; i++) {
        char* ev;
        size_t evn;
        int rc;
        const char* kp = (const char*)buf + off[i];
        size_t kn = off[i + 1] - off[i];
        *done = i;
        rc = dyn_topk_bump(t, kp, kn, dyn_topk_hash(t, kp, kn), counts ? counts[i] : 1, &ev, &evn);
        if (rc)
            return rc;
        DYN_DS_FREE(ev);
    }
    *done = n;
    return DYN_TOPK_OK;
}

const dyn_topk_slot* dyn_topk_find(const dyn_topk_t* t, const char* k, size_t n)
{
    dyn_ds_sent* e = dyn_ds_smap_find(&t->idx, k, n, dyn_topk_hash(t, k, n));
    return e ? &t->s[e->v] : NULL;
}

const dyn_topk_slot* dyn_topk_victim(const dyn_topk_t* t, const char* k, size_t n, uint64_t h)
{
    if (t->n < t->k || dyn_ds_smap_find(&t->idx, k, n, h))
        return NULL;
    return &t->s[t->heap[0]];
}

void dyn_topk_query_many(const dyn_topk_t* t, const uint8_t* buf, const uint32_t* off, uint32_t n, double* out, uint8_t* has)
{
    uint32_t i;
    for (i = 0; i < n; i++) {
        const dyn_topk_slot* s = dyn_topk_find(t, (const char*)buf + off[i], off[i + 1] - off[i]);
        if (out)
            out[i] = s ? s->count : 0;
        if (has)
            has[i] = s != NULL;
    }
}

double dyn_topk_floor(const dyn_topk_t* t)
{
    return t->n == t->k && t->n ? t->s[t->heap[0]].count : 0;
}

static int ds_topk_slot_cmp(const void* ctx, uint32_t a, uint32_t b)
{
    const dyn_topk_t* t = (const dyn_topk_t*)ctx;
    const dyn_topk_slot *x = &t->s[a], *y = &t->s[b];
    if (x->count != y->count)
        return x->count < y->count ? 1 : -1;
    return dyn_topk_keycmp(x->key, x->klen, y->key, y->klen);
}

static int ds_topk_cand_cmp(const void* ctx, uint32_t a, uint32_t b)
{
    const ds_topk_cand *x = (const ds_topk_cand*)ctx + a, *y = (const ds_topk_cand*)ctx + b;
    if (x->count != y->count)
        return x->count < y->count ? 1 : -1;
    return dyn_topk_keycmp(x->key, x->klen, y->key, y->klen);
}

static int ds_topk_msort(uint32_t* v, uint32_t n, ds_topk_cmp_fn cmp, const void* ctx)
{
    uint32_t *tmp, *src = v, *dst, w, i;
    if (n < 2)
        return 0;
    tmp = (uint32_t*)DYN_DS_MALLOC(sizeof(uint32_t) * n);
    if (!tmp)
        return -1;
    dst = tmp;
    for (w = 1; w < n; w *= 2) {
        for (i = 0; i < n; i += 2 * w) {
            uint32_t m = n - i > w ? i + w : n, r = n - i > 2 * w ? i + 2 * w : n, a = i, b = m, o = i;
            while (a < m && b < r)
                dst[o++] = cmp(ctx, src[b], src[a]) < 0 ? src[b++] : src[a++];
            while (a < m)
                dst[o++] = src[a++];
            while (b < r)
                dst[o++] = src[b++];
        }
        {
            uint32_t* x = src;
            src = dst;
            dst = x;
        }
    }
    if (src != v)
        memcpy(v, src, sizeof(uint32_t) * n);
    DYN_DS_FREE(tmp);
    return 0;
}

int dyn_topk_sorted(const dyn_topk_t* t, uint32_t* ord)
{
    uint32_t i;
    for (i = 0; i < t->n; i++)
        ord[i] = i;
    return ds_topk_msort(ord, t->n, ds_topk_slot_cmp, t) < 0 ? DYN_TOPK_ENOMEM : DYN_TOPK_OK;
}

static int dyn_topk_place(dyn_topk_t* t, const char* key, uint32_t klen, double count, double err)
{
    uint32_t i = t->n;
    dyn_topk_slot* s = &t->s[i];
    s->key = (char*)dyn_ds_bytes_dup(key, klen);
    if (!s->key)
        return DYN_TOPK_ENOMEM;
    if (!dyn_ds_smap_insert(&t->idx, s->key, klen, dyn_topk_hash(t, key, klen), i)) {
        DYN_DS_FREE(s->key);
        s->key = NULL;
        return DYN_TOPK_ENOMEM;
    }
    s->klen = klen;
    s->count = count;
    s->err = err;
    t->heap[i] = i;
    s->hpos = i;
    t->n = i + 1;
    dyn_topk_up(t, i);
    return DYN_TOPK_OK;
}

int dyn_topk_merge(dyn_topk_t* a, const dyn_topk_t* b)
{
    double total = a->total + b->total, fa = dyn_topk_floor(a), fb = dyn_topk_floor(b);
    uint32_t i, m = 0, keep;
    ds_topk_cand* cand;
    uint32_t* ord;
    dyn_topk_t out;
    int rc = DYN_TOPK_OK;
    if (a == b)
        return DYN_TOPK_ESELF;
    if (a->k != b->k)
        return DYN_TOPK_EK;
    if (!isfinite(total))
        return DYN_TOPK_EOVERFLOW;
    cand = (ds_topk_cand*)DYN_DS_MALLOC(sizeof(ds_topk_cand) * ((size_t)a->n + b->n + 1));
    ord = (uint32_t*)DYN_DS_MALLOC(sizeof(uint32_t) * ((size_t)a->n + b->n + 1));
    if (!cand || !ord) {
        DYN_DS_FREE(cand);
        DYN_DS_FREE(ord);
        return DYN_TOPK_ENOMEM;
    }
    for (i = 0; i < a->n; i++) {
        const dyn_topk_slot* s = &a->s[i];
        const dyn_topk_slot* o = dyn_topk_find(b, s->key, s->klen);
        cand[m].key = s->key;
        cand[m].klen = s->klen;
        cand[m].count = s->count + (o ? o->count : fb);
        cand[m].err = s->err + (o ? o->err : fb);
        m++;
    }
    for (i = 0; i < b->n; i++) {
        const dyn_topk_slot* s = &b->s[i];
        if (dyn_topk_find(a, s->key, s->klen))
            continue;
        cand[m].key = s->key;
        cand[m].klen = s->klen;
        cand[m].count = s->count + fa;
        cand[m].err = s->err + fa;
        m++;
    }
    for (i = 0; i < m; i++) {
        ord[i] = i;
        if (!isfinite(cand[i].count))
            rc = DYN_TOPK_EOVERFLOW;
    }
    if (!rc && ds_topk_msort(ord, m, ds_topk_cand_cmp, cand) < 0)
        rc = DYN_TOPK_ENOMEM;
    if (!rc && (rc = dyn_topk_init(&out, a->k, a->seed)) == DYN_TOPK_OK) {
        keep = m < a->k ? m : a->k;
        for (i = 0; i < keep && !rc; i++)
            rc = dyn_topk_place(&out, cand[ord[i]].key, cand[ord[i]].klen, cand[ord[i]].count, cand[ord[i]].err);
        if (rc) {
            dyn_topk_free(&out);
        } else {
            dyn_topk_free(a);
            *a = out;
            a->total = total;
        }
    }
    DYN_DS_FREE(cand);
    DYN_DS_FREE(ord);
    return rc;
}

int dyn_topk_clone(dyn_topk_t* dst, const dyn_topk_t* src, uint64_t seed)
{
    uint32_t i;
    int rc = dyn_topk_init(dst, src->k, seed);
    for (i = 0; !rc && i < src->n; i++)
        rc = dyn_topk_place(dst, src->s[i].key, src->s[i].klen, src->s[i].count, src->s[i].err);
    if (rc) {
        dyn_topk_free(dst);
        return rc;
    }
    dst->total = src->total;
    return DYN_TOPK_OK;
}

static int dyn_topk_same(double a, double b)
{
    return memcmp(&a, &b, sizeof(a)) == 0;
}

int dyn_topk_equals(const dyn_topk_t* a, const dyn_topk_t* b)
{
    uint32_t i;
    if (a->k != b->k || a->n != b->n || !dyn_topk_same(a->total, b->total))
        return 0;
    for (i = 0; i < a->n; i++) {
        const dyn_topk_slot* o = dyn_topk_find(b, a->s[i].key, a->s[i].klen);
        if (!o || !dyn_topk_same(o->count, a->s[i].count) || !dyn_topk_same(o->err, a->s[i].err))
            return 0;
    }
    return 1;
}

void dyn_topk_clear(dyn_topk_t* t)
{
    uint32_t i;
    for (i = 0; i < t->n; i++) {
        DYN_DS_FREE(t->s[i].key);
        t->s[i].key = NULL;
    }
    t->n = 0;
    t->total = 0;
    dyn_ds_smap_free(&t->idx);
}

uint64_t dyn_topk_bytes(const dyn_topk_t* t)
{
    uint64_t b = (uint64_t)sizeof(*t) + (uint64_t)t->k * (sizeof(dyn_topk_slot) + sizeof(uint32_t)) + (uint64_t)t->idx.cap * sizeof(dyn_ds_sent);
    uint32_t i;
    for (i = 0; i < t->n; i++)
        b += (uint64_t)t->s[i].klen + 1;
    return b;
}

int dyn_topk_copy_into(const dyn_topk_t* t, uint64_t start, const dyn_tview_t* d, uint32_t* written)
{
    uint32_t* ord;
    uint32_t k = 0;
    uint64_t i;
    *written = 0;
    if (start >= t->n || d->n == 0)
        return DYN_TOPK_OK;
    ord = (uint32_t*)DYN_DS_MALLOC(sizeof(uint32_t) * t->n);
    if (!ord || dyn_topk_sorted(t, ord) < 0) {
        DYN_DS_FREE(ord);
        return DYN_TOPK_ENOMEM;
    }
    {
        double chunk[64];
        uint32_t m = 0;
        for (i = start; i < t->n && k + m < d->n; i++) {
            chunk[m++] = t->s[ord[i]].count;
            if (m == 64) {
                dyn_tview_put_f64s(d, k, chunk, m);
                k += m;
                m = 0;
            }
        }
        dyn_tview_put_f64s(d, k, chunk, m);
        k += m;
    }
    DYN_DS_FREE(ord);
    *written = k;
    return DYN_TOPK_OK;
}

static void dyn_topk_put_f64(dyn_ds_wbuf* w, double v)
{
    uint64_t u;
    memcpy(&u, &v, sizeof(u));
    dyn_ds_wbuf_put(w, u, 8);
}

int dyn_topk_encode(const dyn_topk_t* t, const dyn_ds_sink* s)
{
    dyn_ds_wbuf w;
    uint32_t i;
    dyn_ds_wbuf_init(&w, s);
    dyn_ds_wbuf_put(&w, t->k, 4);
    dyn_ds_wbuf_put(&w, t->n, 4);
    dyn_topk_put_f64(&w, t->total);
    for (i = 0; i < t->n; i++) {
        const dyn_topk_slot* x = &t->s[i];
        dyn_ds_wbuf_put(&w, x->klen, 4);
        dyn_ds_wbuf_bytes(&w, (const uint8_t*)x->key, x->klen);
        dyn_topk_put_f64(&w, x->count);
        dyn_topk_put_f64(&w, x->err);
    }
    return dyn_ds_wbuf_end(&w);
}

static int dyn_topk_get_f64(const dyn_ds_source* s, double* out)
{
    uint64_t u;
    if (dyn_ds_src_le(s, 8, &u) < 0)
        return -1;
    memcpy(out, &u, sizeof(u));
    return 0;
}

int dyn_topk_decode(dyn_topk_t* t, const dyn_ds_source* s, uint64_t seed)
{
    uint64_t k, n, len;
    double total;
    uint32_t i;
    char* key;
    memset(t, 0, sizeof(*t));
    if (dyn_ds_src_le(s, 4, &k) < 0 || dyn_ds_src_le(s, 4, &n) < 0 || dyn_topk_get_f64(s, &total) < 0)
        return -1;
    if (k == 0 || k > DYN_TOPK_MAX_K || n > k || n * 20 > s->left(s->ud) || !(total >= 0) || !isfinite(total))
        return -1;
    if (s->charge(s->ud, k * 48) < 0)
        return -1;
    if (dyn_topk_init(t, (uint32_t)k, seed) < 0)
        return -2;
    for (i = 0; i < n; i++) {
        double c, e;
        int rc;
        if (dyn_ds_src_le(s, 4, &len) < 0 || len > s->left(s->ud) || len > UINT32_MAX - 1 || s->charge(s->ud, len + 1) < 0)
            goto bad;
        key = (char*)DYN_DS_MALLOC(len + 1);
        if (!key) {
            dyn_topk_free(t);
            return -2;
        }
        if ((len && s->get(s->ud, (uint8_t*)key, len) < 0) || dyn_topk_get_f64(s, &c) < 0 || dyn_topk_get_f64(s, &e) < 0
            || !(c > 0) || !isfinite(c) || c > total || !(e >= 0) || e > c || dyn_topk_find(t, key, len)) {
            DYN_DS_FREE(key);
            goto bad;
        }
        rc = dyn_topk_place(t, key, (uint32_t)len, c, e);
        DYN_DS_FREE(key);
        if (rc) {
            dyn_topk_free(t);
            return -2;
        }
    }
    t->total = total;
    return 0;
bad:
    dyn_topk_free(t);
    return -1;
}
