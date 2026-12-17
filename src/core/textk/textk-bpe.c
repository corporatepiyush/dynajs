#include "textk-int.h"

#define TK_SMALL 64u
#define TK_KEYMAX 24u
#define TK_IDSMAX 8u
#define TK_BIGKEEP ((size_t)1 << 20)

static inline uint32_t tk_pair(const struct dyn_tk_vocab* v, const uint8_t* p, size_t a, size_t b)
{
    if (b - a > v->maxlen)
        return TK_NONE;
    return tk_lookup(v, p + a, b - a);
}

static size_t tk_merge_small(const struct dyn_tk_vocab* v, const uint8_t* p, size_t n, uint32_t* dst)
{
    uint32_t st[TK_SMALL + 1], rk[TK_SMALL + 1], idp[TK_SMALL + 1];
    size_t m = n, i;
    for (i = 0; i < n; i++) {
        st[i] = (uint32_t)i;
        idp[i] = v->byte_id[p[i]];
    }
    for (i = 0; i + 1 < n; i++)
        rk[i] = tk_pair(v, p, i, i + 2);
    rk[n - 1] = TK_NONE;
    for (;;) {
        uint32_t best = TK_NONE;
        size_t bi = 0, end;
        for (i = 0; i + 1 < m; i++) {
            if (rk[i] < best) {
                best = rk[i];
                bi = i;
            }
        }
        if (best == TK_NONE)
            break;
        i = bi;
        idp[i] = best;
        memmove(st + i + 1, st + i + 2, (m - i - 2) * sizeof st[0]);
        memmove(rk + i + 1, rk + i + 2, (m - i - 2) * sizeof rk[0]);
        memmove(idp + i + 1, idp + i + 2, (m - i - 2) * sizeof idp[0]);
        m--;
        if (i + 1 < m) {
            end = (i + 2 < m) ? st[i + 2] : n;
            rk[i] = tk_pair(v, p, st[i], end);
        } else {
            rk[i] = TK_NONE;
        }
        if (i > 0) {
            end = (i + 1 < m) ? st[i + 1] : n;
            rk[i - 1] = tk_pair(v, p, st[i - 1], end);
        }
    }
    memcpy(dst, idp, m * sizeof idp[0]);
    return m;
}

static void tk_heap_push(uint64_t* h, size_t* hn, uint64_t x)
{
    size_t i = (*hn)++;
    while (i > 0) {
        size_t par = (i - 1) >> 1;
        if (h[par] <= x)
            break;
        h[i] = h[par];
        i = par;
    }
    h[i] = x;
}

static void tk_heap_down(uint64_t* h, size_t hn, size_t i)
{
    uint64_t x = h[i];
    for (;;) {
        size_t c = 2 * i + 1;
        if (c >= hn)
            break;
        if (c + 1 < hn && h[c + 1] < h[c])
            c++;
        if (h[c] >= x)
            break;
        h[i] = h[c];
        i = c;
    }
    h[i] = x;
}

static uint64_t tk_heap_pop(uint64_t* h, size_t* hn)
{
    uint64_t top = h[0];
    h[0] = h[--(*hn)];
    if (*hn)
        tk_heap_down(h, *hn, 0);
    return top;
}

static int tk_scratch(dyn_tk_enc_t* e, size_t n)
{
    if (e->bigcap < 4 * n) {
        uint32_t* b = dyn_tk_realloc(e->big, 4 * n * sizeof *b);
        if (!b)
            return -1;
        e->big = b;
        e->bigcap = 4 * n;
    }
    if (e->heapcap < 3 * n) {
        uint64_t* h = dyn_tk_realloc(e->heap, 3 * n * sizeof *h);
        if (!h)
            return -1;
        e->heap = h;
        e->heapcap = 3 * n;
    }
    return 0;
}

static long tk_merge_large(dyn_tk_enc_t* e, const uint8_t* p, size_t n, uint32_t* dst)
{
    const struct dyn_tk_vocab* v = e->v;
    uint32_t *nxt, *prv, *rk, *idp;
    uint64_t* heap;
    size_t i, hn = 0, cnt = 0;
    if (tk_scratch(e, n) != 0)
        return -1;
    nxt = e->big;
    prv = nxt + n;
    rk = prv + n;
    idp = rk + n;
    heap = e->heap;
    for (i = 0; i < n; i++) {
        nxt[i] = (uint32_t)(i + 1);
        prv[i] = i ? (uint32_t)(i - 1) : TK_NONE;
        idp[i] = v->byte_id[p[i]];
    }
    rk[n - 1] = TK_NONE;
    for (i = 0; i + 1 < n; i++) {
        rk[i] = tk_pair(v, p, i, i + 2);
        if (rk[i] != TK_NONE)
            heap[hn++] = ((uint64_t)rk[i] << 32) | (uint64_t)i;
    }
    for (i = hn / 2; i > 0; i--)
        tk_heap_down(heap, hn, i - 1);
    while (hn) {
        uint64_t top = tk_heap_pop(heap, &hn);
        uint32_t l = (uint32_t)top, r = (uint32_t)(top >> 32), m, nx, pl;
        if (nxt[l] == TK_NONE || rk[l] != r)
            continue;
        m = nxt[l];
        nx = nxt[m];
        idp[l] = r;
        nxt[l] = nx;
        nxt[m] = TK_NONE;
        if (nx < n) {
            prv[nx] = l;
            rk[l] = tk_pair(v, p, l, nxt[nx]);
        } else {
            rk[l] = TK_NONE;
        }
        if (rk[l] != TK_NONE)
            tk_heap_push(heap, &hn, ((uint64_t)rk[l] << 32) | (uint64_t)l);
        pl = prv[l];
        if (pl != TK_NONE) {
            rk[pl] = tk_pair(v, p, pl, nxt[l]);
            if (rk[pl] != TK_NONE)
                tk_heap_push(heap, &hn, ((uint64_t)rk[pl] << 32) | (uint64_t)pl);
        }
    }
    for (i = 0; i < n; i = nxt[i])
        dst[cnt++] = idp[i];
    return (long)cnt;
}

static long tk_piece(dyn_tk_enc_t* e, const uint8_t* p, size_t n, uint32_t* dst)
{
    const struct dyn_tk_vocab* v = e->v;
    uint32_t id;
    uint64_t h = 0;
    tk_slot_t* slot = NULL;
    long cnt;
    if (n == 1) {
        dst[0] = v->byte_id[p[0]];
        return 1;
    }
    id = tk_lookup(v, p, n);
    if (id != TK_NONE) {
        dst[0] = id;
        return 1;
    }
    if (e->cache_mask && n <= TK_KEYMAX) {
        h = tk_hash(v->seed, p, n);
        if (e->cache) {
            slot = &e->cache[(uint32_t)h & e->cache_mask];
            if (slot->klen == n && slot->hash == (uint32_t)(h >> 32) && memcmp(slot->key, p, n) == 0) {
                memcpy(dst, slot->ids, slot->nt * sizeof slot->ids[0]);
                return slot->nt;
            }
        }
    }
    if (n < e->large_min) {
        cnt = (long)tk_merge_small(v, p, n, dst);
    } else {
        cnt = tk_merge_large(e, p, n, dst);
        if (cnt < 0)
            return -1;
    }
    if (e->cache_mask && n <= TK_KEYMAX && (size_t)cnt <= TK_IDSMAX) {
        if (!e->cache)
            e->cache = dyn_tk_malloc(((size_t)e->cache_mask + 1u) * sizeof *e->cache);
        if (e->cache) {
            if (slot == NULL) {
                memset(e->cache, 0, ((size_t)e->cache_mask + 1u) * sizeof *e->cache);
                slot = &e->cache[(uint32_t)h & e->cache_mask];
            }
            slot->hash = (uint32_t)(h >> 32);
            slot->klen = (uint8_t)n;
            slot->nt = (uint8_t)cnt;
            memcpy(slot->key, p, n);
            memcpy(slot->ids, dst, (size_t)cnt * sizeof slot->ids[0]);
        }
    }
    return cnt;
}

static size_t tk_find_special(const struct dyn_tk_vocab* v, const uint8_t* s, size_t n, size_t from, const uint8_t* mode, uint8_t want, size_t* idx)
{
    uint8_t fb[256];
    uint32_t j;
    int distinct = 0, single = -1;
    size_t p;
    if (!mode || v->nsp == 0)
        return n;
    memset(fb, 0, sizeof fb);
    for (j = 0; j < v->nsp; j++) {
        uint8_t b;
        if (mode[j] != want)
            continue;
        b = v->blob[v->sp_off[j]];
        if (!fb[b]) {
            fb[b] = 1;
            distinct++;
            single = b;
        }
    }
    if (distinct == 0)
        return n;
    for (p = from; p < n;) {
        size_t best = 0, bj = 0;
        if (distinct == 1) {
            const uint8_t* q = memchr(s + p, single, n - p);
            if (!q)
                return n;
            p = (size_t)(q - s);
        } else if (!fb[s[p]]) {
            p++;
            continue;
        }
        for (j = 0; j < v->nsp; j++) {
            size_t l = v->sp_len[j];
            if (mode[j] == want && l > best && l <= n - p && memcmp(v->blob + v->sp_off[j], s + p, l) == 0) {
                best = l;
                bj = j;
            }
        }
        if (best) {
            *idx = bj;
            return p;
        }
        p++;
    }
    return n;
}

static int tk_tmp(dyn_tk_enc_t* e, size_t n)
{
    if (e->tmpcap < n) {
        uint32_t* t = dyn_tk_realloc(e->tmp, n * sizeof *t);
        if (!t)
            return -1;
        e->tmp = t;
        e->tmpcap = n;
    }
    return 0;
}

static int tk_room(dyn_tk_out_t* out, size_t need)
{
    size_t c;
    uint32_t* p;
    if (out->n + need <= out->cap)
        return 0;
    if (!out->grow)
        return 1;
    c = out->cap * 2;
    if (c < out->n + need)
        c = out->n + need;
    if (c < 256)
        c = 256;
    if (c > SIZE_MAX / sizeof *p)
        return -1;
    p = dyn_tk_realloc(out->ids, c * sizeof *p);
    if (!p)
        return -1;
    out->ids = p;
    out->cap = c;
    return 0;
}

static void tk_trim(dyn_tk_enc_t* e)
{
    if (e->tmpcap > TK_BIGKEEP) {
        dyn_tk_free(e->tmp);
        e->tmp = NULL;
        e->tmpcap = 0;
    }
    if (e->bigcap > 4 * TK_BIGKEEP) {
        dyn_tk_free(e->big);
        dyn_tk_free(e->heap);
        e->big = NULL;
        e->heap = NULL;
        e->bigcap = e->heapcap = 0;
    }
}

static int tk_emit(dyn_tk_enc_t* e, const uint8_t* p, size_t n, dyn_tk_out_t* out)
{
    long cnt;
    int r;
    if (out->ids || out->grow) {
        r = tk_room(out, n);
        if (r < 0)
            return DYN_TK_E_NOMEM;
        if (r == 0 && out->ids) {
            cnt = tk_piece(e, p, n, out->ids + out->n);
            if (cnt < 0)
                return DYN_TK_E_NOMEM;
            out->n += (size_t)cnt;
            return 0;
        }
    }
    if (tk_tmp(e, n) != 0)
        return DYN_TK_E_NOMEM;
    cnt = tk_piece(e, p, n, e->tmp);
    if (cnt < 0)
        return DYN_TK_E_NOMEM;
    if (out->ids) {
        if (out->n + (size_t)cnt > out->cap)
            return 1;
        memcpy(out->ids + out->n, e->tmp, (size_t)cnt * sizeof e->tmp[0]);
    }
    out->n += (size_t)cnt;
    return 0;
}

int dyn_tk_encode(dyn_tk_enc_t* e, const uint8_t* s, size_t n, const uint8_t* mode, dyn_tk_out_t* out, size_t* read)
{
    const struct dyn_tk_vocab* v = e->v;
    size_t pos = 0, sp_at, sp_idx = 0;
    int rc = 0;
    if (read)
        *read = 0;
    if (out->grow && !out->ids && out->cap == 0 && n >= 256 && tk_room(out, n / 3 + 256) < 0)
        return DYN_TK_E_NOMEM;
    if (mode && v->nsp) {
        size_t hi = 0;
        size_t at = tk_find_special(v, s, n, 0, mode, DYN_TK_MODE_DENY, &hi);
        if (at < n) {
            e->hit_off = at;
            e->hit_idx = hi;
            return DYN_TK_E_SPECIAL;
        }
    }
    for (;;) {
        sp_at = tk_find_special(v, s, n, pos, mode, DYN_TK_MODE_ALLOW, &sp_idx);
        while (pos < sp_at) {
            size_t end = dyn_tk_split_next(v->pattern, s, sp_at, pos);
            rc = tk_emit(e, s + pos, end - pos, out);
            if (rc != 0)
                goto done;
            pos = end;
        }
        if (sp_at >= n)
            break;
        if (out->ids || out->grow) {
            int r = tk_room(out, 1);
            if (r < 0) {
                rc = DYN_TK_E_NOMEM;
                goto done;
            }
            if (r > 0) {
                rc = 1;
                goto done;
            }
            if (out->ids)
                out->ids[out->n] = v->sp_id[sp_idx];
        }
        out->n++;
        pos = sp_at + v->sp_len[sp_idx];
    }
done:
    tk_trim(e);
    if (read)
        *read = pos;
    return rc > 0 ? 0 : rc;
}

void dyn_tk_enc_set_large_min(dyn_tk_enc_t* e, size_t n)
{
    e->large_min = n < 2 ? 2u : n > TK_SMALL + 1u ? TK_SMALL + 1u : (uint32_t)n;
}

size_t dyn_tk_enc_hit_offset(const dyn_tk_enc_t* e)
{
    return e->hit_off;
}

size_t dyn_tk_enc_hit_index(const dyn_tk_enc_t* e)
{
    return e->hit_idx;
}

dyn_tk_enc_t* dyn_tk_enc_new(const dyn_tk_vocab_t* v, size_t cache_slots)
{
    dyn_tk_enc_t* e = dyn_tk_malloc(sizeof *e);
    size_t c = 1;
    if (!e)
        return NULL;
    memset(e, 0, sizeof *e);
    e->v = v;
    e->large_min = TK_SMALL + 1u;
    if (cache_slots) {
        while (c < cache_slots && c < ((size_t)1 << 20))
            c <<= 1;
        e->cache_mask = (uint32_t)(c - 1);
    }
    return e;
}

void dyn_tk_enc_free(dyn_tk_enc_t* e)
{
    if (!e)
        return;
    dyn_tk_free(e->cache);
    dyn_tk_free(e->tmp);
    dyn_tk_free(e->big);
    dyn_tk_free(e->heap);
    dyn_tk_free(e);
}
