#ifndef TEXTK_HF_MODEL_H
#define TEXTK_HF_MODEL_H

#include "../core/textk/textk.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static inline void* xm(size_t n)
{
    void* p = malloc(n);
    if (!p)
        abort();
    return p;
}

static inline void* xc(size_t n, size_t m)
{
    void* p = calloc(n, m);
    if (!p)
        abort();
    return p;
}

static inline void* xr(void* q, size_t n)
{
    void* p = realloc(q, n);
    if (!p)
        abort();
    return p;
}

typedef struct {
    uint8_t text[40];
    size_t n;
    uint32_t id;
} wpm_tok_t;

typedef struct {
    wpm_tok_t* t;
    size_t n;
    size_t plen;
    uint8_t prefix[8];
    uint32_t max_chars;
    int has_unk;
    uint32_t unk_id;
} wpm_t;

static inline long wpm_find(const wpm_t* m, const uint8_t* s, size_t n)
{
    size_t i;
    long hit = -1;
    for (i = 0; i < m->n; i++)
        if (m->t[i].n == n && memcmp(m->t[i].text, s, n) == 0)
            hit = (long)i;
    return hit;
}

static inline size_t tkh_clen(uint8_t b)
{
    return b < 0x80 ? 1 : b < 0xE0 ? 2 : b < 0xF0 ? 3 : 4;
}

static inline int wpm_word(const wpm_t* m, const uint8_t* s, size_t n, uint32_t* ids, uint32_t* off, size_t* cnt)
{
    size_t chars = 0, i, k = 0, start = 0;
    for (i = 0; i < n; i += tkh_clen(s[i]))
        chars++;
    *cnt = 0;
    if (chars > m->max_chars)
        goto unk;
    while (start < n) {
        size_t end = n;
        long hit = -1;
        while (start < end) {
            uint8_t buf[96];
            size_t bl = 0, e2;
            if (start > 0) {
                memcpy(buf, m->prefix, m->plen);
                bl = m->plen;
            }
            memcpy(buf + bl, s + start, end - start);
            bl += end - start;
            hit = wpm_find(m, buf, bl);
            if (hit >= 0)
                break;
            e2 = end - 1;
            while (e2 > start && (s[e2] & 0xC0u) == 0x80u)
                e2--;
            end = e2;
        }
        if (hit < 0)
            goto unk;
        ids[k] = m->t[hit].id;
        off[2 * k] = (uint32_t)start;
        off[2 * k + 1] = (uint32_t)end;
        k++;
        start = end;
    }
    *cnt = k;
    return 0;
unk:
    if (!m->has_unk)
        return DYN_TK_E_UNK;
    ids[0] = m->unk_id;
    off[0] = 0;
    off[1] = (uint32_t)n;
    *cnt = 1;
    return 0;
}


typedef struct {
    uint8_t text[16];
    size_t n;
    double score;
} unm_piece_t;

typedef struct {
    unm_piece_t* p;
    size_t n;
    int has_unk;
    uint32_t unk_id;
    int bf;
    double min_score;
} unm_t;

typedef struct {
    size_t id, pos, len;
    double score, back;
    long prev;
} unm_node_t;

static inline long unm_find(const unm_t* m, const uint8_t* s, size_t n)
{
    size_t i;
    long hit = -1;
    for (i = 0; i < m->n; i++)
        if (m->p[i].n == n && memcmp(m->p[i].text, s, n) == 0)
            hit = (long)i;
    return hit;
}

static inline int unm_text(const unm_t* m, const uint8_t* s, size_t n, uint32_t* ids, uint32_t* off, size_t* cnt)
{
    unm_node_t* nodes = xc(n * (m->n + 2) + 8, sizeof *nodes);
    size_t nn = 0, pos, i, k = 0;
    size_t* seq;
    size_t ns = 0;
    double unk_score = m->min_score - 10.0;
    long* path;
    size_t np = 0;
    *cnt = 0;
    if (n == 0) {
        free(nodes);
        return 0;
    }
    nodes[nn++] = (unm_node_t){ (size_t)-2, 0, 0, 0.0, 0.0, -1 };
    for (pos = 0; pos < n; pos += tkh_clen(s[pos])) {
        size_t mb = tkh_clen(s[pos]);
        int single = 0;
        for (i = 0; i < m->n; i++) {
            size_t l = m->p[i].n;
            if (l && pos + l <= n && memcmp(s + pos, m->p[i].text, l) == 0) {
                size_t id = (size_t)unm_find(m, m->p[i].text, l);
                nodes[nn++] = (unm_node_t){ id, pos, l, m->p[id].score, 0.0, -1 };
                if (l == mb)
                    single = 1;
            }
        }
        if (!single && m->has_unk)
            nodes[nn++] = (unm_node_t){ m->unk_id, pos, mb, unk_score, 0.0, -1 };
        if (!single && !m->has_unk) {
            free(nodes);
            return DYN_TK_E_UNK;
        }
    }
    nodes[nn++] = (unm_node_t){ (size_t)-3, n, 0, 0.0, 0.0, -1 };
    {
        size_t eos = nn - 1;
        for (pos = 0; pos <= n; pos += (pos < n ? tkh_clen(s[pos]) : 1)) {
            for (i = 1; i < nn; i++) {
                double bs = 0;
                long bn = -1;
                size_t j;
                if (nodes[i].pos != pos)
                    continue;
                if (i == eos && pos != n)
                    continue;
                for (j = 0; j < nn; j++) {
                    double sc;
                    if (nodes[j].pos + nodes[j].len != pos || j == eos || (j != 0 && nodes[j].len == 0))
                        continue;
                    if (j == i)
                        continue;
                    sc = nodes[j].back + nodes[i].score;
                    if (bn < 0 || sc > bs) {
                        bn = (long)j;
                        bs = sc;
                    }
                }
                nodes[i].prev = bn;
                nodes[i].back = bs;
            }
            if (pos == n)
                break;
        }
        path = xc(nn + 1, sizeof *path);
        {
            long cur = nodes[eos].prev;
            while (cur > 0) {
                path[np++] = cur;
                cur = nodes[cur].prev;
            }
        }
        seq = xc(2 * (np + 1), sizeof *seq);
        {
            size_t a;
            int in_unk = 0;
            size_t us = 0, ue = 0;
            for (a = np; a-- > 0;) {
                unm_node_t* nd = &nodes[path[a]];
                if (m->has_unk && nd->id == m->unk_id) {
                    if (!in_unk) {
                        in_unk = 1;
                        us = nd->pos;
                    }
                    ue = nd->pos + nd->len;
                } else {
                    if (in_unk) {
                        seq[2 * ns] = us;
                        seq[2 * ns + 1] = ue;
                        ns++;
                        in_unk = 0;
                    }
                    seq[2 * ns] = nd->pos;
                    seq[2 * ns + 1] = nd->pos + nd->len;
                    ns++;
                }
            }
            if (in_unk) {
                seq[2 * ns] = us;
                seq[2 * ns + 1] = ue;
                ns++;
            }
        }
        for (i = 0; i < ns; i++) {
            size_t a = seq[2 * i], b = seq[2 * i + 1];
            long id = unm_find(m, s + a, b - a);
            if (id >= 0) {
                ids[k] = (uint32_t)id;
                off[2 * k] = (uint32_t)a;
                off[2 * k + 1] = (uint32_t)b;
                k++;
                continue;
            }
            if (m->bf) {
                int all = 1;
                size_t j;
                uint32_t bid[64];
                for (j = a; j < b && all; j++) {
                    char nm[8];
                    long h;
                    snprintf(nm, sizeof nm, "<0x%02X>", s[j]);
                    h = unm_find(m, (const uint8_t*)nm, 6);
                    if (h < 0)
                        all = 0;
                    else
                        bid[j - a] = (uint32_t)h;
                }
                if (all) {
                    for (j = a; j < b; j++) {
                        ids[k] = bid[j - a];
                        off[2 * k] = (uint32_t)a;
                        off[2 * k + 1] = (uint32_t)b;
                        k++;
                    }
                    continue;
                }
            }
            if (!m->has_unk) {
                free(nodes);
                free(path);
                free(seq);
                return DYN_TK_E_UNK;
            }
            ids[k] = m->unk_id;
            off[2 * k] = (uint32_t)a;
            off[2 * k + 1] = (uint32_t)b;
            k++;
        }
    }
    *cnt = k;
    free(nodes);
    free(path);
    free(seq);
    return 0;
}



#endif
