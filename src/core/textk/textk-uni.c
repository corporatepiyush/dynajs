#include "textk-trie.h"

#define UNI_STACK 256u

struct dyn_tk_uni {
    tk_trie_t* t;
    double* score;
    uint32_t n;
    uint32_t* off;
    uint32_t* len;
    uint8_t* blob;
    double unk_score;
    uint32_t unk_id;
    int has_unk;
    int byte_fallback;
    uint32_t byte_id[256];
    uint32_t rd[256];
};

void dyn_tk_uni_free(dyn_tk_uni_t* u)
{
    if (!u)
        return;
    tk_trie_free(u->t);
    dyn_tk_free(u->score);
    dyn_tk_free(u->off);
    dyn_tk_free(u->len);
    dyn_tk_free(u->blob);
    dyn_tk_free(u);
}

size_t dyn_tk_uni_nodes(const dyn_tk_uni_t* u)
{
    return u->t->nnodes;
}

size_t dyn_tk_uni_bytes(const dyn_tk_uni_t* u)
{
    return tk_trie_bytes(u->t) + (size_t)u->n * (sizeof *u->score + sizeof *u->off + sizeof *u->len) + (u->n ? (size_t)u->off[u->n - 1] + u->len[u->n - 1] : 0);
}

dyn_tk_uni_t* dyn_tk_uni_adopt(uint8_t* blob, uint32_t* off, uint32_t* len, double* score, size_t n, int has_unk, uint32_t unk_id, int byte_fallback, size_t max_nodes, int* err)
{
    dyn_tk_uni_t* u = dyn_tk_malloc(sizeof *u);
    tk_sk_t* ord = NULL;
    size_t i, nk = 0;
    double mn = 0;
    int rc = DYN_TK_E_NOMEM;
    if (!u) {
        dyn_tk_free(blob);
        dyn_tk_free(off);
        dyn_tk_free(len);
        dyn_tk_free(score);
        goto out;
    }
    memset(u, 0, sizeof *u);
    u->blob = blob;
    u->off = off;
    u->len = len;
    u->score = score;
    if (n >= TK_NONE - 1 || (has_unk && unk_id >= n)) {
        rc = has_unk && n < TK_NONE ? DYN_TK_E_ID : DYN_TK_E_LIMIT;
        goto fail;
    }
    u->n = (uint32_t)n;
    u->has_unk = has_unk;
    u->unk_id = unk_id;
    u->byte_fallback = byte_fallback;
    memset(u->byte_id, 0xFF, sizeof u->byte_id);
    ord = dyn_tk_malloc((n + 1) * sizeof *ord);
    if (!ord)
        goto fail;
    for (i = 0; i < n; i++) {
        const uint8_t* p = u->blob + u->off[i];
        size_t pn = u->len[i];
        if (pn > DYN_TK_MAX_TOKEN_LEN) {
            rc = DYN_TK_E_LIMIT;
            goto fail;
        }
        if (i == 0 || u->score[i] < mn)
            mn = u->score[i];
        if (pn) {
            ord[nk].k.p = p;
            ord[nk].k.n = pn;
            ord[nk].k.root = 0;
            ord[nk].k.tok = (uint32_t)i;
            ord[nk].idx = nk;
            nk++;
        }
        if (pn == 6 && memcmp(p, "<0x", 3) == 0 && p[5] == '>') {
            int h1, h2;
            uint8_t a = p[3], b = p[4];
            h1 = a >= '0' && a <= '9' ? a - '0' : (a >= 'A' && a <= 'F' ? a - 'A' + 10 : -1);
            h2 = b >= '0' && b <= '9' ? b - '0' : (b >= 'A' && b <= 'F' ? b - 'A' + 10 : -1);
            if (h1 >= 0 && h2 >= 0)
                u->byte_id[h1 * 16 + h2] = (uint32_t)i;
        }
    }
    u->unk_score = mn - 10.0;
    u->t = tk_trie_build_ord(1, ord, nk, max_nodes, &rc);
    ord = NULL;
    if (!u->t)
        goto fail;
    for (i = 0; i < 256; i++)
        u->rd[i] = tk_trie_child(u->t, 0, (uint8_t)i);
    dyn_tk_free(u->t->parent);
    u->t->parent = NULL;
    if (err)
        *err = 0;
    return u;
fail:
    dyn_tk_free(ord);
    dyn_tk_uni_free(u);
out:
    if (err)
        *err = rc;
    return NULL;
}

dyn_tk_uni_t* dyn_tk_uni_new(const dyn_tk_piece_t* pieces, size_t n, int has_unk, uint32_t unk_id, int byte_fallback, size_t max_nodes, int* err)
{
    uint8_t* blob;
    uint32_t *off, *len;
    double* score;
    size_t i, total = 0;
    for (i = 0; i < n; i++) {
        total += pieces[i].n;
        if (pieces[i].n > DYN_TK_MAX_TOKEN_LEN || total > 0xFFFFFFF0u) {
            if (err)
                *err = DYN_TK_E_LIMIT;
            return NULL;
        }
    }
    blob = dyn_tk_malloc(total + 1);
    off = dyn_tk_malloc((n + 1) * 4);
    len = dyn_tk_malloc((n + 1) * 4);
    score = dyn_tk_malloc((n + 1) * sizeof *score);
    if (!blob || !off || !len || !score) {
        dyn_tk_free(blob);
        dyn_tk_free(off);
        dyn_tk_free(len);
        dyn_tk_free(score);
        if (err)
            *err = DYN_TK_E_NOMEM;
        return NULL;
    }
    total = 0;
    for (i = 0; i < n; i++) {
        off[i] = (uint32_t)total;
        len[i] = (uint32_t)pieces[i].n;
        score[i] = pieces[i].score;
        if (pieces[i].n)
            memcpy(blob + total, pieces[i].p, pieces[i].n);
        total += pieces[i].n;
    }
    return dyn_tk_uni_adopt(blob, off, len, score, n, has_unk, unk_id, byte_fallback, max_nodes, err);
}

int dyn_tk_uni_piece(const dyn_tk_uni_t* u, uint32_t id, const uint8_t** p, size_t* n)
{
    if (id >= u->n)
        return DYN_TK_E_ID;
    *p = u->blob + u->off[id];
    *n = u->len[id];
    return 0;
}

static uint32_t uni_exact(const dyn_tk_uni_t* u, const uint8_t* s, size_t n)
{
    uint32_t v = 0;
    size_t i;
    for (i = 0; i < n; i++) {
        v = tk_trie_child(u->t, v, s[i]);
        if (v == TK_NONE)
            return TK_NONE;
    }
    return n ? u->t->tok[v] : TK_NONE;
}

static size_t uni_mblen(uint8_t b, size_t left)
{
    size_t l = b < 0x80u ? 1 : b < 0xE0u ? 2 : b < 0xF0u ? 3 : 4;
    return l > left ? left : l;
}

int dyn_tk_uni_text(const dyn_tk_uni_t* u, const uint8_t* s, size_t n, size_t base, dyn_tk_ebuf_t* out)
{
    const tk_trie_t* t = u->t;
    double sbest[UNI_STACK + 1];
    uint32_t sfrom[UNI_STACK + 1], sid[UNI_STACK + 1], sseg[2 * UNI_STACK + 2];
    double* best = sbest;
    uint32_t *from = sfrom, *pid = sid, *seg = sseg, *heap = NULL;
    size_t pos, nseg = 0, e, k;
    int rc = 0;
    size_t mark = out->n;
    if (n == 0)
        return 0;
    if (n > UNI_STACK) {
        heap = dyn_tk_malloc((n + 1) * (sizeof(double) + 8) + (2 * n + 2) * 4);
        if (!heap)
            return DYN_TK_E_NOMEM;
        best = (double*)(void*)heap;
        from = (uint32_t*)(void*)(best + n + 1);
        pid = from + n + 1;
        seg = pid + n + 1;
    }
    for (pos = 0; pos <= n; pos++)
        from[pos] = TK_NONE;
    best[0] = 0;
    pos = 0;
    while (pos < n) {
        size_t mb = uni_mblen(s[pos], n - pos);
        double here = best[pos];
        uint32_t v = 0;
        int single = 0;
        for (k = pos; k < n; k++) {
            v = k == pos ? u->rd[s[k]] : tk_trie_child(t, v, s[k]);
            if (v == TK_NONE)
                break;
            if (t->tok[v] != TK_NONE) {
                uint32_t id = t->tok[v];
                double cand = here + u->score[id];
                size_t end = k + 1;
                if (from[end] == TK_NONE || cand > best[end]) {
                    best[end] = cand;
                    from[end] = (uint32_t)pos;
                    pid[end] = id;
                }
                if (end - pos == mb)
                    single = 1;
            }
        }
        if (!single) {
            double cand;
            size_t end = pos + mb;
            if (!u->has_unk) {
                rc = DYN_TK_E_UNK;
                goto done;
            }
            cand = here + u->unk_score;
            if (from[end] == TK_NONE || cand > best[end]) {
                best[end] = cand;
                from[end] = (uint32_t)pos;
                pid[end] = u->unk_id;
            }
        }
        pos += mb;
    }
    e = n;
    {
        size_t unk_end = 0;
        int in_unk = 0;
        while (e > 0) {
            uint32_t st = from[e];
            int is_unk = u->has_unk && pid[e] == u->unk_id;
            if (is_unk) {
                if (!in_unk) {
                    in_unk = 1;
                    unk_end = e;
                }
            } else {
                if (in_unk) {
                    seg[2 * nseg] = (uint32_t)e;
                    seg[2 * nseg + 1] = (uint32_t)unk_end;
                    nseg++;
                    in_unk = 0;
                }
                seg[2 * nseg] = st;
                seg[2 * nseg + 1] = (uint32_t)e;
                nseg++;
            }
            e = st;
        }
        if (in_unk) {
            seg[2 * nseg] = 0;
            seg[2 * nseg + 1] = (uint32_t)unk_end;
            nseg++;
        }
    }
    while (nseg > 0) {
        size_t a, b, j;
        uint32_t id;
        nseg--;
        a = seg[2 * nseg];
        b = seg[2 * nseg + 1];
        id = uni_exact(u, s + a, b - a);
        if (id != TK_NONE) {
            rc = dyn_tk_ebuf_push(out, id, base + a, base + b);
            if (rc)
                goto done;
            continue;
        }
        if (u->byte_fallback) {
            int all = 1;
            for (j = a; j < b; j++)
                if (u->byte_id[s[j]] == TK_NONE)
                    all = 0;
            if (all) {
                for (j = a; j < b; j++) {
                    rc = dyn_tk_ebuf_push(out, u->byte_id[s[j]], base + a, base + b);
                    if (rc)
                        goto done;
                }
                continue;
            }
        }
        if (!u->has_unk) {
            rc = DYN_TK_E_UNK;
            goto done;
        }
        rc = dyn_tk_ebuf_push(out, u->unk_id, base + a, base + b);
        if (rc)
            goto done;
    }
done:
    if (rc)
        out->n = mark;
    dyn_tk_free(heap);
    return rc;
}

int dyn_tk_uni_lookup(const dyn_tk_uni_t* u, const uint8_t* s, size_t n, uint32_t* id)
{
    uint32_t r = uni_exact(u, s, n);
    if (r == TK_NONE)
        return DYN_TK_E_ID;
    *id = r;
    return 0;
}
