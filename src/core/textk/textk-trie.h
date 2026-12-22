#ifndef DYN_TEXTK_TRIE_H
#define DYN_TEXTK_TRIE_H

#include "textk-int.h"

typedef struct {
    const uint8_t* p;
    size_t n;
    uint32_t root;
    uint32_t tok;
} tk_key_t;

typedef struct {
    uint32_t first;
    uint16_t cnt;
    uint8_t byte;
    uint8_t pad;
} tk_node_t;

typedef struct {
    uint32_t nnodes;
    uint32_t nroots;
    tk_node_t* nd;
    uint32_t* tok;
    uint32_t* parent;
    uint32_t* dense;
} tk_trie_t;

typedef struct {
    tk_key_t k;
    size_t idx;
} tk_sk_t;

tk_trie_t* tk_trie_build_ord(uint32_t nroots, tk_sk_t* ord, size_t nkeys, size_t max_nodes, int* err);
tk_trie_t* tk_trie_build(uint32_t nroots, const tk_key_t* keys, size_t nkeys, size_t max_nodes, int* err);
void tk_trie_free(tk_trie_t* t);
size_t tk_trie_bytes(const tk_trie_t* t);

static inline uint32_t tk_trie_child(const tk_trie_t* t, uint32_t v, uint8_t c)
{
    uint32_t f = t->nd[v].first, n = t->nd[v].cnt, i;
    if (t->nd[v].pad)
        return t->dense[((size_t)f << 8) | c];
    if (n <= 8) {
        for (i = 0; i < n; i++)
            if (t->nd[f + i].byte == c)
                return f + i;
        return TK_NONE;
    }
    {
        uint32_t lo = 0, hi = n;
        while (lo < hi) {
            uint32_t mid = (lo + hi) >> 1;
            if (t->nd[f + mid].byte < c)
                lo = mid + 1;
            else
                hi = mid;
        }
        return lo < n && t->nd[f + lo].byte == c ? f + lo : TK_NONE;
    }
}

#endif
