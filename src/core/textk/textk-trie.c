#include "textk-trie.h"

size_t tk_trie_bytes(const tk_trie_t* t)
{
    size_t i, big = 0;
    for (i = 0; i < t->nnodes; i++)
        big += t->nd[i].pad;
    return (size_t)t->nnodes * (sizeof *t->nd + sizeof *t->tok) + big * 256 * sizeof *t->dense;
}

static int tk_key_cmp(const void* a, const void* b)
{
    const tk_sk_t *ka = a, *kb = b;
    size_t m = ka->k.n < kb->k.n ? ka->k.n : kb->k.n;
    int c;
    if (ka->k.root != kb->k.root)
        return ka->k.root < kb->k.root ? -1 : 1;
    c = m ? memcmp(ka->k.p, kb->k.p, m) : 0;
    if (c)
        return c;
    if (ka->k.n != kb->k.n)
        return ka->k.n < kb->k.n ? -1 : 1;
    return ka->idx < kb->idx ? -1 : ka->idx > kb->idx ? 1 : 0;
}

void tk_trie_free(tk_trie_t* t)
{
    if (!t)
        return;
    dyn_tk_free(t->nd);
    dyn_tk_free(t->dense);
    dyn_tk_free(t->tok);
    dyn_tk_free(t->parent);
    dyn_tk_free(t);
}

typedef struct {
    uint32_t lo;
    uint32_t hi;
} tk_grp_t;

static void tk_trie_dense(tk_trie_t* out, int* rc)
{
    uint32_t v, nbig = 0;
    for (v = 0; v < out->nnodes; v++)
        nbig += out->nd[v].cnt >= TK_DENSE_MIN;
    if (nbig) {
        uint32_t id = 0, c;
        out->dense = dyn_tk_malloc((size_t)nbig * 256 * sizeof *out->dense);
        if (!out->dense) {
            *rc = DYN_TK_E_NOMEM;
            return;
        }
        for (v = 0; v < out->nnodes; v++) {
            if (out->nd[v].cnt < TK_DENSE_MIN)
                continue;
            for (c = 0; c < 256; c++)
                out->dense[((size_t)id << 8) | c] = TK_NONE;
            for (c = 0; c < out->nd[v].cnt; c++)
                out->dense[((size_t)id << 8) | out->nd[out->nd[v].first + c].byte] = out->nd[v].first + c;
            out->nd[v].first = id++;
            out->nd[v].pad = 1;
        }
    }
    *rc = 0;
}

tk_trie_t* tk_trie_build(uint32_t nroots, const tk_key_t* keys, size_t nkeys, size_t max_nodes, int* err)
{
    tk_sk_t* ord;
    size_t i;
    if (nkeys >= TK_NONE - 1) {
        if (err)
            *err = DYN_TK_E_LIMIT;
        return NULL;
    }
    ord = dyn_tk_malloc((nkeys + 1) * sizeof *ord);
    if (!ord) {
        if (err)
            *err = DYN_TK_E_NOMEM;
        return NULL;
    }
    for (i = 0; i < nkeys; i++) {
        ord[i].k = keys[i];
        ord[i].idx = i;
    }
    return tk_trie_build_ord(nroots, ord, nkeys, max_nodes, err);
}

tk_trie_t* tk_trie_build_ord(uint32_t nroots, tk_sk_t* ord, size_t nkeys, size_t max_nodes, int* err)
{
    tk_grp_t *cur = NULL, *nxt = NULL;
    tk_trie_t* out = NULL;
    size_t i, nn = nroots, ncur, nnxt, depth, width;
    uint32_t next, g;
    int rc = DYN_TK_E_NOMEM;
    qsort(ord, nkeys, sizeof *ord, tk_key_cmp);
    for (i = 0; i < nkeys; i++) {
        const tk_key_t *key = &ord[i].k, *prev = i ? &ord[i - 1].k : NULL;
        size_t lcp = 0, m;
        if (key->root >= nroots) {
            rc = DYN_TK_E_ARG;
            goto fail;
        }
        if (prev && prev->root == key->root) {
            m = prev->n < key->n ? prev->n : key->n;
            while (lcp < m && prev->p[lcp] == key->p[lcp])
                lcp++;
        }
        nn += key->n - lcp;
        if (nn > max_nodes || nn >= TK_NONE - 1) {
            rc = DYN_TK_E_LIMIT;
            goto fail;
        }
    }
    out = dyn_tk_malloc(sizeof *out);
    if (!out)
        goto fail;
    memset(out, 0, sizeof *out);
    out->nnodes = (uint32_t)nn;
    out->nroots = nroots;
    out->nd = dyn_tk_malloc(nn * sizeof *out->nd);
    out->tok = dyn_tk_malloc(nn * 4);
    out->parent = dyn_tk_malloc(nn * 4);
    width = (nkeys < nroots ? nroots : nkeys) + 1;
    cur = dyn_tk_malloc(width * sizeof *cur);
    nxt = dyn_tk_malloc(width * sizeof *nxt);
    if (!out->nd || !out->tok || !out->parent || !cur || !nxt)
        goto fail;
    {
        size_t k = 0;
        uint32_t r;
        for (r = 0; r < nroots; r++) {
            size_t lo = k;
            while (k < nkeys && ord[k].k.root == r)
                k++;
            cur[r].lo = (uint32_t)lo;
            cur[r].hi = (uint32_t)k;
            out->parent[r] = TK_NONE;
            out->nd[r].byte = 0;
        }
    }
    ncur = nroots;
    next = nroots;
    g = 0;
    for (depth = 0; ncur; depth++) {
        size_t gi;
        nnxt = 0;
        for (gi = 0; gi < ncur; gi++, g++) {
            uint32_t lo = cur[gi].lo, hi = cur[gi].hi, first = next, cnt = 0;
            out->tok[g] = TK_NONE;
            while (lo < hi && ord[lo].k.n == depth) {
                out->tok[g] = ord[lo].k.tok;
                lo++;
            }
            while (lo < hi) {
                uint8_t b = ord[lo].k.p[depth];
                uint32_t e = lo + 1;
                while (e < hi && ord[e].k.p[depth] == b)
                    e++;
                out->nd[next].byte = b;
                out->parent[next] = g;
                nxt[nnxt].lo = lo;
                nxt[nnxt].hi = e;
                nnxt++;
                next++;
                cnt++;
                lo = e;
            }
            out->nd[g].first = first;
            out->nd[g].cnt = (uint16_t)cnt;
            out->nd[g].pad = 0;
        }
        {
            tk_grp_t* tmp = cur;
            cur = nxt;
            nxt = tmp;
            ncur = nnxt;
        }
    }
    dyn_tk_free(cur);
    dyn_tk_free(nxt);
    dyn_tk_free(ord);
    cur = nxt = NULL;
    ord = NULL;
    tk_trie_dense(out, &rc);
    if (rc)
        goto fail;
    if (err)
        *err = 0;
    return out;
fail:
    dyn_tk_free(cur);
    dyn_tk_free(nxt);
    dyn_tk_free(ord);
    tk_trie_free(out);
    if (err)
        *err = rc ? rc : DYN_TK_E_NOMEM;
    return NULL;
}
