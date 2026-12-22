#include "textk-trie.h"

#define WP_POOL_LIMIT ((size_t)1 << 26)

struct dyn_tk_wp {
    tk_trie_t* t;
    uint32_t* fail;
    uint32_t* pops;
    uint8_t* cont;
    uint32_t* pool;
    size_t poolN;
    size_t poolCap;
    uint32_t ntok;
    uint32_t* tid;
    uint32_t* tlen;
    uint32_t* toff;
    uint8_t* blob;
    uint32_t* rd;
    uint32_t* id2slot;
    uint32_t* by_id;
    uint32_t maxid;
    uint32_t plen;
    uint32_t max_chars;
    uint32_t unk_slot;
    uint32_t unk_id;
    int has_unk;
};

int dyn_tk_ebuf_push_sp(dyn_tk_ebuf_t* b, uint32_t id, size_t start, size_t end, int special)
{
    if (b->n == b->cap) {
        size_t nc = b->cap ? b->cap + b->cap / 2 + 16 : 64;
        uint32_t* ni = dyn_tk_realloc(b->ids, nc * sizeof *ni);
        if (!ni)
            return DYN_TK_E_NOMEM;
        b->ids = ni;
        if (b->want_off) {
            uint32_t* no = dyn_tk_realloc(b->off, nc * 2 * sizeof *no);
            if (!no)
                return DYN_TK_E_NOMEM;
            b->off = no;
        }
        if (b->want_spec) {
            uint8_t* ns = dyn_tk_realloc(b->spec, nc);
            if (!ns)
                return DYN_TK_E_NOMEM;
            b->spec = ns;
        }
        b->cap = nc;
    }
    b->ids[b->n] = id;
    if (b->want_off) {
        b->off[2 * b->n] = (uint32_t)start;
        b->off[2 * b->n + 1] = (uint32_t)end;
    }
    if (b->want_spec)
        b->spec[b->n] = (uint8_t)special;
    b->n++;
    return 0;
}

int dyn_tk_ebuf_push(dyn_tk_ebuf_t* b, uint32_t id, size_t start, size_t end)
{
    if (__builtin_expect(b->n < b->cap, 1)) {
        b->ids[b->n] = id;
        if (b->want_off) {
            b->off[2 * b->n] = (uint32_t)start;
            b->off[2 * b->n + 1] = (uint32_t)end;
        }
        if (b->want_spec)
            b->spec[b->n] = 0;
        b->n++;
        return 0;
    }
    return dyn_tk_ebuf_push_sp(b, id, start, end, 0);
}

void dyn_tk_ebuf_free(dyn_tk_ebuf_t* b)
{
    dyn_tk_free(b->ids);
    dyn_tk_free(b->off);
    dyn_tk_free(b->spec);
    b->ids = NULL;
    b->off = NULL;
    b->spec = NULL;
    b->n = b->cap = 0;
}

void dyn_tk_wp_free(dyn_tk_wp_t* w)
{
    if (!w)
        return;
    tk_trie_free(w->t);
    dyn_tk_free(w->fail);
    dyn_tk_free(w->pops);
    dyn_tk_free(w->cont);
    dyn_tk_free(w->pool);
    dyn_tk_free(w->tid);
    dyn_tk_free(w->tlen);
    dyn_tk_free(w->toff);
    dyn_tk_free(w->blob);
    dyn_tk_free(w->id2slot);
    dyn_tk_free(w->by_id);
    dyn_tk_free(w->rd);
    dyn_tk_free(w);
}

size_t dyn_tk_wp_nodes(const dyn_tk_wp_t* w)
{
    return w->t->nnodes;
}

size_t dyn_tk_wp_bytes(const dyn_tk_wp_t* w)
{
    size_t n = tk_trie_bytes(w->t);
    n += (size_t)w->t->nnodes * (sizeof *w->fail + sizeof *w->pops + sizeof *w->cont) + w->poolN * sizeof *w->pool + 512 * sizeof *w->rd;
    n += (size_t)w->ntok * (sizeof *w->tid + sizeof *w->tlen + sizeof *w->toff) + (w->ntok ? (size_t)w->toff[w->ntok - 1] + w->tlen[w->ntok - 1] : 0);
    if (w->id2slot)
        n += ((size_t)w->maxid + 1) * sizeof *w->id2slot;
    if (w->by_id)
        n += (size_t)w->ntok * sizeof *w->by_id;
    return n;
}

static int wp_u64_cmp(const void* a, const void* b)
{
    uint64_t x = *(const uint64_t*)a, y = *(const uint64_t*)b;
    return x < y ? -1 : x > y;
}

static int wp_index_ids(dyn_tk_wp_t* w)
{
    uint64_t* key = dyn_tk_malloc((size_t)w->ntok * sizeof *key + 1);
    uint32_t i;
    w->by_id = dyn_tk_malloc((size_t)w->ntok * sizeof *w->by_id + 1);
    if (!key || !w->by_id) {
        dyn_tk_free(key);
        return DYN_TK_E_NOMEM;
    }
    for (i = 0; i < w->ntok; i++)
        key[i] = (uint64_t)w->tid[i] << 32 | i;
    qsort(key, w->ntok, sizeof *key, wp_u64_cmp);
    for (i = 0; i < w->ntok; i++)
        w->by_id[i] = (uint32_t)key[i];
    dyn_tk_free(key);
    return 0;
}

static int wp_pool_add(dyn_tk_wp_t* w, const uint32_t* items, size_t n, uint32_t* at)
{
    if (w->poolN + n + 1 > w->poolCap) {
        size_t nc = w->poolCap ? w->poolCap * 2 : 1024;
        uint32_t* np;
        while (nc < w->poolN + n + 1)
            nc *= 2;
        if (nc > WP_POOL_LIMIT + 1024)
            return DYN_TK_E_LIMIT;
        np = dyn_tk_realloc(w->pool, nc * sizeof *np);
        if (!np)
            return DYN_TK_E_NOMEM;
        w->pool = np;
        w->poolCap = nc;
    }
    *at = (uint32_t)w->poolN;
    w->pool[w->poolN++] = (uint32_t)n;
    if (n)
        memcpy(w->pool + w->poolN, items, n * sizeof *items);
    w->poolN += n;
    return 0;
}

static int wp_links(dyn_tk_wp_t* w)
{
    const tk_trie_t* t = w->t;
    uint32_t v, root_c = 1;
    uint32_t* tmp = NULL;
    size_t tmpcap = 0;
    int rc = 0;
    uint32_t zero;
    w->fail = dyn_tk_malloc((size_t)t->nnodes * 4);
    w->pops = dyn_tk_malloc((size_t)t->nnodes * 4);
    w->cont = dyn_tk_malloc(t->nnodes);
    if (!w->fail || !w->pops || !w->cont)
        return DYN_TK_E_NOMEM;
    if ((rc = wp_pool_add(w, NULL, 0, &zero)) != 0)
        return rc;
    for (v = 0; v < t->nnodes; v++) {
        uint32_t u = t->parent[v];
        w->fail[v] = TK_NONE;
        w->pops[v] = 0;
        w->cont[v] = v == 1 ? 1 : (u == TK_NONE ? 0 : w->cont[u]);
        if (u == TK_NONE)
            continue;
        if (t->tok[v] != TK_NONE) {
            uint32_t at, one = t->tok[v];
            if ((rc = wp_pool_add(w, &one, 1, &at)) != 0)
                goto done;
            w->fail[v] = root_c;
            w->pops[v] = at;
            continue;
        }
        if (t->parent[u] == TK_NONE || w->fail[u] == TK_NONE)
            continue;
        {
            uint32_t x = w->fail[u], c = t->nd[v].byte, cur = w->pops[u], at;
            size_t tn = 0, base = w->pool[cur];
            int grown = 0;
            for (;;) {
                uint32_t y = tk_trie_child(t, x, (uint8_t)c);
                if (y != TK_NONE) {
                    x = y;
                    break;
                }
                if (x == root_c || w->fail[x] == TK_NONE) {
                    x = TK_NONE;
                    break;
                }
                {
                    uint32_t ln = w->pool[w->pops[x]];
                    if (!grown) {
                        if (!tmp || tmpcap < base + ln + 8) {
                            uint32_t* np = dyn_tk_realloc(tmp, (base + ln + 64) * sizeof *np);
                            if (!np) {
                                rc = DYN_TK_E_NOMEM;
                                goto done;
                            }
                            tmp = np;
                            tmpcap = base + ln + 64;
                        }
                        memcpy(tmp, w->pool + cur + 1, base * sizeof *tmp);
                        tn = base;
                        grown = 1;
                    } else if (tmpcap < tn + ln) {
                        size_t nc = (tn + ln) * 2;
                        uint32_t* np = dyn_tk_realloc(tmp, nc * sizeof *np);
                        if (!np) {
                            rc = DYN_TK_E_NOMEM;
                            goto done;
                        }
                        tmp = np;
                        tmpcap = nc;
                    }
                    memcpy(tmp + tn, w->pool + w->pops[x] + 1, ln * sizeof *tmp);
                    tn += ln;
                }
                x = w->fail[x];
            }
            if (x == TK_NONE)
                continue;
            w->fail[v] = x;
            if (!grown) {
                w->pops[v] = cur;
            } else {
                if ((rc = wp_pool_add(w, tmp, tn, &at)) != 0)
                    goto done;
                w->pops[v] = at;
            }
        }
    }
done:
    dyn_tk_free(tmp);
    return rc;
}

dyn_tk_wp_t* dyn_tk_wp_adopt(uint8_t* blob, uint32_t* off, uint32_t* len, uint32_t* id, size_t n, const uint8_t* prefix, size_t plen, uint32_t max_chars, int has_unk,
    uint32_t unk_id, size_t max_nodes, int* err)
{
    dyn_tk_wp_t* w = dyn_tk_malloc(sizeof *w);
    tk_sk_t* ord = NULL;
    size_t i, nk = 0;
    int rc = DYN_TK_E_NOMEM;
    if (!w) {
        dyn_tk_free(blob);
        dyn_tk_free(off);
        dyn_tk_free(len);
        dyn_tk_free(id);
        goto fail0;
    }
    memset(w, 0, sizeof *w);
    w->blob = blob;
    w->toff = off;
    w->tlen = len;
    w->tid = id;
    if (n >= TK_NONE / 2 || plen > 255) {
        rc = DYN_TK_E_LIMIT;
        goto fail;
    }
    w->ntok = (uint32_t)n;
    w->plen = (uint32_t)plen;
    w->max_chars = max_chars;
    w->has_unk = has_unk;
    w->unk_id = unk_id;
    w->unk_slot = TK_NONE;
    ord = dyn_tk_malloc((2 * n + 1) * sizeof *ord);
    if (!ord)
        goto fail;
    for (i = 0; i < n; i++) {
        const uint8_t* p = w->blob + w->toff[i];
        size_t pn = w->tlen[i];
        if (pn > DYN_TK_MAX_TOKEN_LEN) {
            rc = DYN_TK_E_LIMIT;
            goto fail;
        }
        if (w->tid[i] > w->maxid)
            w->maxid = w->tid[i];
        if (has_unk && w->tid[i] == unk_id)
            w->unk_slot = (uint32_t)i;
        if (pn) {
            ord[nk].k.p = p;
            ord[nk].k.n = pn;
            ord[nk].k.root = 0;
            ord[nk].k.tok = (uint32_t)i;
            ord[nk].idx = nk;
            nk++;
        }
        if (pn > plen && (plen == 0 || memcmp(p, prefix, plen) == 0)) {
            ord[nk].k.p = p + plen;
            ord[nk].k.n = pn - plen;
            ord[nk].k.root = 1;
            ord[nk].k.tok = (uint32_t)i;
            ord[nk].idx = nk;
            nk++;
        }
    }
    if (has_unk && w->unk_slot == TK_NONE) {
        rc = DYN_TK_E_ID;
        goto fail;
    }
    if (w->maxid < 2 * n + 65536u) {
        w->id2slot = dyn_tk_malloc(((size_t)w->maxid + 1) * 4);
        if (!w->id2slot)
            goto fail;
        memset(w->id2slot, 0xFF, ((size_t)w->maxid + 1) * 4);
        for (i = 0; i < n; i++)
            w->id2slot[w->tid[i]] = (uint32_t)i;
    } else {
        rc = wp_index_ids(w);
        if (rc)
            goto fail;
    }
    w->t = tk_trie_build_ord(2, ord, nk, max_nodes, &rc);
    ord = NULL;
    if (!w->t)
        goto fail;
    rc = wp_links(w);
    if (rc)
        goto fail;
    dyn_tk_free(w->t->parent);
    w->t->parent = NULL;
    w->rd = dyn_tk_malloc(512 * sizeof *w->rd);
    if (!w->rd) {
        rc = DYN_TK_E_NOMEM;
        goto fail;
    }
    for (i = 0; i < 512; i++)
        w->rd[i] = tk_trie_child(w->t, (uint32_t)(i >> 8), (uint8_t)i);
    if (err)
        *err = 0;
    return w;
fail:
    dyn_tk_free(ord);
    dyn_tk_wp_free(w);
fail0:
    if (err)
        *err = rc;
    return NULL;
}

dyn_tk_wp_t* dyn_tk_wp_new(const dyn_tk_tok_t* toks, size_t n, const uint8_t* prefix, size_t plen, uint32_t max_chars, int has_unk, uint32_t unk_id,
    size_t max_nodes, int* err)
{
    uint8_t* blob;
    uint32_t *off, *len, *id;
    size_t i, total = 0;
    for (i = 0; i < n; i++) {
        total += toks[i].n;
        if (toks[i].n > DYN_TK_MAX_TOKEN_LEN || total > 0xFFFFFFF0u) {
            if (err)
                *err = DYN_TK_E_LIMIT;
            return NULL;
        }
    }
    blob = dyn_tk_malloc(total + 1);
    off = dyn_tk_malloc((n + 1) * 4);
    len = dyn_tk_malloc((n + 1) * 4);
    id = dyn_tk_malloc((n + 1) * 4);
    if (!blob || !off || !len || !id) {
        dyn_tk_free(blob);
        dyn_tk_free(off);
        dyn_tk_free(len);
        dyn_tk_free(id);
        if (err)
            *err = DYN_TK_E_NOMEM;
        return NULL;
    }
    total = 0;
    for (i = 0; i < n; i++) {
        off[i] = (uint32_t)total;
        len[i] = (uint32_t)toks[i].n;
        id[i] = toks[i].id;
        if (toks[i].n)
            memcpy(blob + total, toks[i].p, toks[i].n);
        total += toks[i].n;
    }
    return dyn_tk_wp_adopt(blob, off, len, id, n, prefix, plen, max_chars, has_unk, unk_id, max_nodes, err);
}

int dyn_tk_wp_token(const dyn_tk_wp_t* w, uint32_t id, const uint8_t** p, size_t* n)
{
    uint32_t slot = TK_NONE;
    if (w->id2slot) {
        if (id <= w->maxid)
            slot = w->id2slot[id];
    } else {
        uint32_t lo = 0, hi = w->ntok;
        while (lo < hi) {
            uint32_t mid = lo + (hi - lo) / 2;
            if (w->tid[w->by_id[mid]] <= id)
                lo = mid + 1;
            else
                hi = mid;
        }
        if (lo && w->tid[w->by_id[lo - 1]] == id)
            slot = w->by_id[lo - 1];
    }
    if (slot == TK_NONE)
        return DYN_TK_E_ID;
    *p = w->blob + w->toff[slot];
    *n = w->tlen[slot];
    return 0;
}

static size_t wp_chars(const uint8_t* s, size_t n)
{
    size_t i, c = 0;
    for (i = 0; i < n; i++)
        c += (s[i] & 0xC0u) != 0x80u;
    return c;
}

static int wp_unk(const dyn_tk_wp_t* w, size_t n, size_t base, size_t mark, dyn_tk_ebuf_t* out)
{
    if (!w->has_unk)
        return DYN_TK_E_UNK;
    out->n = mark;
    return dyn_tk_ebuf_push(out, w->unk_id, base, base + n);
}

static int wp_emit(const dyn_tk_wp_t* w, uint32_t list, int first_start, size_t* at, size_t base, dyn_tk_ebuf_t* out)
{
    uint32_t cnt = w->pool[list], k;
    for (k = 0; k < cnt; k++) {
        uint32_t slot = w->pool[list + 1 + k];
        size_t len = w->tlen[slot] - ((k == 0 && first_start) ? 0 : w->plen);
        int rc = dyn_tk_ebuf_push(out, w->tid[slot], base + *at, base + *at + len);
        if (rc)
            return rc;
        *at += len;
    }
    return 0;
}

int dyn_tk_wp_word(const dyn_tk_wp_t* w, const uint8_t* s, size_t n, size_t base, dyn_tk_ebuf_t* out)
{
    const tk_trie_t* t = w->t;
    uint32_t v = 0;
    size_t i, at = 0, mark = out->n;
    int rc;
    if (n == 0)
        return 0;
    if (n > w->max_chars && wp_chars(s, n) > w->max_chars)
        return wp_unk(w, n, base, mark, out);
    for (i = 0; i < n; i++) {
        uint32_t x;
        for (;;) {
            x = v < 2 ? w->rd[((size_t)v << 8) | s[i]] : tk_trie_child(t, v, s[i]);
            if (x != TK_NONE)
                break;
            if (v < 2 || w->fail[v] == TK_NONE)
                return wp_unk(w, n, base, mark, out);
            rc = wp_emit(w, w->pops[v], !w->cont[v], &at, base, out);
            if (rc)
                return rc;
            v = w->fail[v];
        }
        v = x;
    }
    for (;;) {
        if (v != 0 && t->tok[v] != TK_NONE) {
            uint32_t one = t->tok[v];
            size_t len = w->tlen[one] - (w->cont[v] ? w->plen : 0);
            rc = dyn_tk_ebuf_push(out, w->tid[one], base + at, base + at + len);
            if (rc)
                return rc;
            at += len;
            break;
        }
        if (v < 2 || w->fail[v] == TK_NONE)
            return wp_unk(w, n, base, mark, out);
        rc = wp_emit(w, w->pops[v], !w->cont[v], &at, base, out);
        if (rc)
            return rc;
        v = w->fail[v];
    }
    return at == n ? 0 : wp_unk(w, n, base, mark, out);
}

int dyn_tk_wp_word_naive(const dyn_tk_wp_t* w, const uint8_t* s, size_t n, size_t base, dyn_tk_ebuf_t* out)
{
    const tk_trie_t* t = w->t;
    size_t start = 0, mark = out->n;
    if (n == 0)
        return 0;
    if (wp_chars(s, n) > w->max_chars)
        return wp_unk(w, n, base, mark, out);
    while (start < n) {
        uint32_t v = start == 0 ? 0 : 1, best = TK_NONE;
        size_t k, bestlen = 0;
        for (k = start; k < n; k++) {
            v = tk_trie_child(t, v, s[k]);
            if (v == TK_NONE)
                break;
            if (t->tok[v] != TK_NONE) {
                best = t->tok[v];
                bestlen = k + 1 - start;
            }
        }
        if (best == TK_NONE)
            return wp_unk(w, n, base, mark, out);
        if (dyn_tk_ebuf_push(out, w->tid[best], base + start, base + start + bestlen))
            return DYN_TK_E_NOMEM;
        start += bestlen;
    }
    return 0;
}

int dyn_tk_wp_lookup(const dyn_tk_wp_t* w, const uint8_t* s, size_t n, uint32_t* id)
{
    uint32_t v = 0;
    size_t i;
    for (i = 0; i < n; i++) {
        v = tk_trie_child(w->t, v, s[i]);
        if (v == TK_NONE)
            return DYN_TK_E_ID;
    }
    if (n == 0 || w->t->tok[v] == TK_NONE)
        return DYN_TK_E_ID;
    *id = w->tid[w->t->tok[v]];
    return 0;
}
